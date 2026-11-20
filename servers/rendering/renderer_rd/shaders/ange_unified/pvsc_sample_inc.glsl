// PVSC Unified Multi-Scale Shadow Evaluation Include:
//   1. Character Close-Up 2-4mm Slice + 4-Ring Paged Virtual Shadow Clipmaps (D16 Pool + Jimenez 4-Tap Tent PCF)
//   2. 4-Step Screen-Space Reprojected Depth Contact Micro-Shadows
//   3. Analytical Character/Entity Capsule Direct & Ambient Soft Shadows
//   4. 1-Tap Dynamic Cloud Transmittance

float pvsc_sample_slice_tent4(vec2 page_uv, float slice_f, float compare_z, float filter_radius_texels, float inv_page_res) {
	// Clamp inside physical page with 1.5-texel guard band to prevent cross-tile bleed.
	float guard = 1.5 * inv_page_res;
	vec2 uv = clamp(page_uv, vec2(guard), vec2(1.0 - guard));
	float r = filter_radius_texels * inv_page_res;

	// Jimenez rotated 4-tap bilinear tent kernel (16 hardware depth samples via 4 sampler2DArrayShadow taps).
	vec2 o0 = vec2(-0.612, 0.254) * r;
	vec2 o1 = vec2(0.254, 0.612) * r;
	float s = 0.0;
	s += texture(sampler2DArrayShadow(pvsc_page_pool, shadow_sampler), vec4(uv + o0, slice_f, compare_z));
	s += texture(sampler2DArrayShadow(pvsc_page_pool, shadow_sampler), vec4(uv - o0, slice_f, compare_z));
	s += texture(sampler2DArrayShadow(pvsc_page_pool, shadow_sampler), vec4(uv + o1, slice_f, compare_z));
	s += texture(sampler2DArrayShadow(pvsc_page_pool, shadow_sampler), vec4(uv - o1, slice_f, compare_z));
	return s * 0.25;
}

float pvsc_eval_ring_suv(int ring, vec3 suv, float filter_radius) {
	if (any(lessThan(suv.xy, vec2(0.01))) || any(greaterThan(suv.xy, vec2(0.99))) || suv.z <= 0.0002 || suv.z >= 0.9998) {
		return -1.0;
	}

	float grid = ange_unified.pvsc_params0.y;
	vec2 grid_coord = suv.xy * grid;
	ivec2 page_xy = clamp(ivec2(floor(grid_coord)), ivec2(0), ivec2(int(grid) - 1));
	uint phys_slice = texelFetch(usampler2DArray(pvsc_page_table, SAMPLER_NEAREST_CLAMP), ivec3(page_xy, ring), 0).r;
	if (phys_slice >= 0xFFFEu) {
		return -1.0;
	}

	vec2 in_page_uv = fract(grid_coord);
	float inv_res = ange_unified.pvsc_params0.x;
	return pvsc_sample_slice_tent4(in_page_uv, float(phys_slice), suv.z, filter_radius, inv_res);
}

float pvsc_eval_ring(int ring, vec3 biased_world_pos, float filter_radius) {
	vec4 clip = ange_unified.pvsc_ring_matrices[ring] * vec4(biased_world_pos, 1.0);
	vec3 suv = clip.xyz / max(clip.w, 1e-6);
	return pvsc_eval_ring_suv(ring, suv, filter_radius);
}

float pvsc_linear_view_depth(float ndc_z) {
	float denom = inv_projection_matrix[2][3] * ndc_z + inv_projection_matrix[3][3];
	return 1.0 / max(abs(denom), 1e-6);
}

float pvsc_eval_contact_shadow(vec3 world_pos, vec3 sun_dir, float view_dist, mat4 view_proj_mat, texture2D prev_depth_pyramid) {
	float contact_len = ange_unified.pvsc_params1.y;
	if (contact_len <= 0.001 || view_dist > 32.0) {
		return 1.0;
	}
	float dist_fade = 1.0 - smoothstep(18.0, 32.0, view_dist);
	float step_len = contact_len * (1.0 + view_dist * 0.03) * 0.25;
	float max_thickness = contact_len * (1.2 + view_dist * 0.02);
	float min_bias = 0.02 + 0.003 * view_dist;

	for (int i = 1; i <= 4; i++) {
		vec3 ray_p = world_pos + sun_dir * (step_len * float(i));
		vec4 clip = view_proj_mat * vec4(ray_p, 1.0);
		if (clip.w <= 0.05) {
			break;
		}
		vec2 uv = (clip.xy / clip.w) * 0.5 + 0.5;
		if (any(lessThan(uv, vec2(0.002))) || any(greaterThan(uv, vec2(0.998)))) {
			break;
		}
		float ray_ndc_z = clip.z / clip.w;
		float scene_ndc_z = textureLod(sampler2D(prev_depth_pyramid, SAMPLER_NEAREST_CLAMP), uv, 0.0).r;
		if (scene_ndc_z <= 1e-6) {
			continue;
		}
		// Compare true metric linear view depth so foreground silhouettes never cast false halos onto distant surfaces!
		float ray_lin_z = pvsc_linear_view_depth(ray_ndc_z);
		float scene_lin_z = pvsc_linear_view_depth(scene_ndc_z);
		float lin_dz = ray_lin_z - scene_lin_z;
		if (lin_dz > min_bias && lin_dz < max_thickness) {
			return mix(1.0, 0.18, dist_fade);
		}
	}
	return 1.0;
}

// Analytical capsule directional & ambient soft occlusion (grounded characters in shade/indoors/overcast).
void pvsc_eval_capsule_shadows(vec3 world_pos, vec3 world_normal, vec3 light_dir, out float r_dir_shadow, out float r_amb_ao) {
	r_dir_shadow = 1.0;
	r_amb_ao = 1.0;
	uint count = min(ange_unified.capsule_and_zbin_counts.x, 16u);
	if (count == 0u) {
		return;
	}

	for (uint i = 0u; i < count; i++) {
		vec4 p0r = ange_unified.capsule_p0_radius[i];
		vec4 p1s = ange_unified.capsule_p1_strength[i];
		vec3 a = p0r.xyz;
		vec3 b = p1s.xyz;
		float rad = max(p0r.w, 0.02);
		float strength = p1s.w;

		vec3 seg = b - a;
		float seg_len2 = max(dot(seg, seg), 1e-5);

		// Ambient capsule occlusion against closest point on segment:
		float t_amb = clamp(dot(world_pos - a, seg) / seg_len2, 0.0, 1.0);
		vec3 closest = a + seg * t_amb;
		vec3 to_cap = closest - world_pos;
		float dist = length(to_cap);
		if (dist > rad * 6.0) {
			continue;
		}
		if (dist > 1e-4) {
			float ndotc = clamp(dot(world_normal, to_cap / dist), 0.0, 1.0);
			float ratio = rad / max(dist, rad);
			float cap_ao = 1.0 - strength * 0.75 * ndotc * ratio * ratio;
			r_amb_ao = min(r_amb_ao, clamp(cap_ao, 0.2, 1.0));
		}

		// Soft directional cone-capsule intersection along light_dir:
		vec3 w0 = world_pos - a;
		float b_dot = dot(light_dir, seg);
		float denom = max(seg_len2 - b_dot * b_dot, 1e-5);
		float s_ray = max(0.0, (b_dot * dot(seg, w0) - seg_len2 * dot(light_dir, w0)) / denom);
		float t_cap = clamp((dot(seg, w0) + s_ray * b_dot) / seg_len2, 0.0, 1.0);
		s_ray = max(0.0, dot(a + seg * t_cap - world_pos, light_dir));
		if (s_ray > 0.01) {
			vec3 p_ray = world_pos + light_dir * s_ray;
			vec3 p_cap = a + seg * t_cap;
			float d_axis = length(p_ray - p_cap);
			float penumbra = rad + s_ray * 0.12;
			float occ = smoothstep(rad * 0.65, penumbra, d_axis);
			r_dir_shadow = min(r_dir_shadow, mix(1.0 - strength, 1.0, occ));
		}
	}
}

float pvsc_eval_cloud_transmittance(vec3 world_pos) {
	if (ange_unified.pvsc_sun_dir_pad.w <= 0.5) {
		return 1.0;
	}
	float strength = ange_unified.cloud_shadow_dir_strength.w;
	if (strength <= 0.001) {
		return 1.0;
	}
	// Smooth procedural multi-octave drifting stratocumulus transmittance across km-scale vistas
	vec3 sun_d = ange_unified.cloud_shadow_dir_strength.xyz;
	float proj_scale = (260.0 - world_pos.y) / max(abs(sun_d.y), 0.18);
	vec2 cloud_xz = world_pos.xz + sun_d.xz * clamp(proj_scale, -800.0, 1600.0);
	vec2 wind_uv = cloud_xz * 0.0022 + vec2(scene_data_block.data.time * 0.011, scene_data_block.data.time * 0.0045);
	float n0 = sin(wind_uv.x * 6.28318) * cos(wind_uv.y * 6.28318);
	float n1 = sin((wind_uv.x * 2.13 + wind_uv.y * 1.71) * 6.28318) * 0.5;
	float cover = smoothstep(0.15, 0.78, (n0 + n1) * 0.35 + 0.5);
	return mix(1.0, 1.0 - clamp(strength, 0.0, 0.85), cover);
}

float pvsc_sample_sun_shadow(vec3 world_pos, vec3 world_geo_normal, float view_dist, mat4 view_proj_mat, texture2D prev_depth_pyramid, out float r_capsule_ambient_ao) {
	vec3 sun_dir = ange_unified.pvsc_sun_dir_pad.xyz;
	float dir_cap_shadow = 1.0;
	pvsc_eval_capsule_shadows(world_pos, world_geo_normal, sun_dir, dir_cap_shadow, r_capsule_ambient_ao);

	int ring_count = int(ange_unified.pvsc_params0.w + 0.5);
	float max_dist = ange_unified.pvsc_params1.w;
	if (ring_count <= 0 || view_dist >= max_dist) {
		return dir_cap_shadow * pvsc_eval_cloud_transmittance(world_pos);
	}

	float ndotl = clamp(dot(world_geo_normal, sun_dir), 0.0, 1.0);
	float normal_bias_base = ange_unified.pvsc_params1.z * (1.2 - 0.8 * ndotl);
	float filter_rad = ange_unified.pvsc_params1.x;
	float inv_res = ange_unified.pvsc_params0.x;

	float shadow = 1.0;
	bool resolved = false;

	// 1. Check Character 2-4mm Close-Up Slice first:
	float char_slice = ange_unified.pvsc_params0.z;
	if (char_slice >= 0.0 && view_dist < 18.0) {
		vec3 char_biased = world_pos + world_geo_normal * (normal_bias_base * 0.25);
		vec4 cclip = ange_unified.pvsc_char_matrix * vec4(char_biased, 1.0);
		vec3 cuv = cclip.xyz / max(cclip.w, 1e-6);
		vec2 cdist = abs(cuv.xy - vec2(0.5));
		float cm = max(cdist.x, cdist.y);
		if (cm < 0.46 && cuv.z > 0.0 && cuv.z < 1.0) {
			float c_shadow = pvsc_sample_slice_tent4(cuv.xy, char_slice, cuv.z, filter_rad * 0.85, inv_res);
			if (cm < 0.38) {
				shadow = c_shadow;
				resolved = true;
			} else {
				// Blend smoothly into Ring 0 at character box edge
				float r0 = pvsc_eval_ring(0, world_pos + world_geo_normal * normal_bias_base, filter_rad);
				shadow = (r0 >= 0.0) ? mix(c_shadow, r0, smoothstep(0.38, 0.46, cm)) : c_shadow;
				resolved = true;
			}
		}
	}

	// 2. Evaluate 4 Concentric Light-Space Snapped PVSC Rings:
	if (!resolved) {
		for (int r = 0; r < ring_count; r++) {
			float ring_scale = exp2(float(r) * 1.25);
			vec3 bpos = world_pos + world_geo_normal * (normal_bias_base * ring_scale);
			vec4 clip0 = ange_unified.pvsc_ring_matrices[r] * vec4(bpos, 1.0);
			vec3 suv0 = clip0.xyz / max(clip0.w, 1e-6);
			vec2 uv_dist = abs(suv0.xy - vec2(0.5));
			float cheb = max(uv_dist.x, uv_dist.y);
			if (cheb < 0.47 && suv0.z > 0.0002 && suv0.z < 0.9998) {
				float s0 = pvsc_eval_ring_suv(r, suv0, filter_rad);
				if (s0 >= 0.0) {
					if (cheb > 0.38 && (r + 1) < ring_count) {
						vec3 bpos1 = world_pos + world_geo_normal * (normal_bias_base * exp2(float(r + 1) * 1.25));
						float s1 = pvsc_eval_ring(r + 1, bpos1, filter_rad * 0.85);
						if (s1 >= 0.0) {
							s0 = mix(s0, s1, smoothstep(0.38, 0.47, cheb));
						}
					}
					shadow = s0;
					resolved = true;
					break;
				}
			}
		}
	}

	// 3. Screen-Space Reprojected Depth Contact Micro-Shadows (grounds grass roots, pebbles & shoes):
	if (shadow > 0.05) {
		float contact = pvsc_eval_contact_shadow(world_pos, sun_dir, view_dist, view_proj_mat, prev_depth_pyramid);
		shadow = min(shadow, contact);
	}

	// Distance fade & combine with analytical capsule + cloud transmittance:
	float dist_fade = smoothstep(max_dist * 0.88, max_dist, view_dist);
	shadow = mix(shadow, 1.0, dist_fade);
	shadow = min(shadow, dir_cap_shadow);
	shadow *= pvsc_eval_cloud_transmittance(world_pos);
	return shadow;
}
