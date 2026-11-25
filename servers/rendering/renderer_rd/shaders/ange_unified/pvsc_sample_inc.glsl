// PVSC Unified Multi-Scale Shadow Evaluation Include:
//   1. Character Close-Up 3mm D32_SFLOAT Slice + 4 Seamless 1024x1024 World-Snapped Clipmap Rings
//   2. PCSS-Lite Contact-Hardening Blocker Search + 8-Tap Per-Pixel IGN-Rotated Golden-Angle Vogel Disk PCF
//   3. 6-Step Jittered Screen-Space Reprojected Depth Contact Micro-Shadows
//   4. Grounded Analytical Capsule Ambient Occlusion (with fallback capsule shadow beyond shadow map range)
//   5. 1-Tap Dynamic Cloud Transmittance

float pvsc_ign_noise(vec2 frag_xy) {
	float taa_phase = scene_data_block.data.taa_frame_count * 5.588238;
	return fract(52.9829189 * fract(dot(frag_xy + vec2(taa_phase), vec2(0.06711056, 0.00583715))));
}

// Golden-Angle 8-tap unit Vogel disk (2^3 samples, isotropic coverage, temporally converges to 64 taps under TAAU).
const vec2 kPvscVogel8[8] = vec2[8](
		vec2(0.250000, 0.000000),
		vec2(-0.319305, 0.295163),
		vec2(0.049308, -0.556834),
		vec2(0.415823, 0.525695),
		vec2(-0.742996, -0.106635),
		vec2(0.587742, -0.566664),
		vec2(-0.045745, 0.900150),
		vec2(-0.692954, -0.695124));

float pvsc_sample_pcss_vogel8(
		vec2 suv_xy,
		float slice_f,
		float compare_z,
		float min_radius_texels,
		float max_radius_texels,
		float texel_world_m,
		float inv_z_extent,
		float sun_tan,
		float inv_page_res,
		float ign) {
	float guard = (max_radius_texels + 1.5) * inv_page_res;
	vec2 uv = clamp(suv_xy, vec2(guard), vec2(1.0 - guard));

	float ang = ign * 6.2831853;
	float sa = sin(ang);
	float ca = cos(ang);
	mat2 rot = mat2(vec2(ca, -sa), vec2(sa, ca));

	// Step 1: Fast 5-point Reversed-Z Blocker Search (larger Z = closer to sun).
	float search_r = max_radius_texels * inv_page_res;
	float d_center = textureLod(sampler2DArray(pvsc_page_pool, SAMPLER_NEAREST_CLAMP), vec3(uv, slice_f), 0.0).r;
	float blocker_sum = 0.0;
	float blocker_cnt = 0.0;
	if (d_center > compare_z) {
		blocker_sum += d_center;
		blocker_cnt += 1.0;
	}
	for (int b = 0; b < 4; b++) {
		vec2 bofs = (rot * kPvscVogel8[b * 2 + 1]) * search_r;
		float db = textureLod(sampler2DArray(pvsc_page_pool, SAMPLER_NEAREST_CLAMP), vec3(uv + bofs, slice_f), 0.0).r;
		if (db > compare_z) {
			blocker_sum += db;
			blocker_cnt += 1.0;
		}
	}

	// 100% sunlit early-out: zero shadow casters anywhere inside max penumbra neighborhood!
	if (blocker_cnt < 0.5) {
		return 1.0;
	}

	// Step 2: Physical Contact-Hardening Penumbra Radius (crisp at contact, smooth soft penumbra away from caster).
	float avg_blocker_dz = max((blocker_sum / blocker_cnt) - compare_z, 0.0);
	float blocker_dist_m = avg_blocker_dz / max(inv_z_extent, 1e-5);
	float penumbra_world_m = 0.008 + blocker_dist_m * sun_tan;
	float dynamic_rad_texels = clamp(penumbra_world_m / max(texel_world_m, 1e-4), min_radius_texels, max_radius_texels);
	float filter_r = dynamic_rad_texels * inv_page_res;

	// Step 3: 8-Tap Per-Pixel IGN-Rotated Hardware Bilinear PCF (32 depth comparisons).
	float sum = 0.0;
	for (int i = 0; i < 8; i++) {
		vec2 ofs = (rot * kPvscVogel8[i]) * filter_r;
		sum += texture(sampler2DArrayShadow(pvsc_page_pool, shadow_sampler), vec4(uv + ofs, slice_f, compare_z));
	}
	return sum * 0.125;
}

float pvsc_compute_receiver_z_bias(float texel_world_m, float inv_z_extent, float ndotl, float max_filter_texels) {
	float sin_t = sqrt(max(1.0 - ndotl * ndotl, 0.0));
	float slope_tan = min(sin_t / max(ndotl, 0.16), 2.8);
	// Covers both single-texel raster footprint and outer PCF tap slope elevation on curved terrain dunes:
	float world_z_bias = texel_world_m * (0.75 + 0.62 * max_filter_texels * slope_tan) + ange_unified.cloud_shadow_origin_inv_span.z * 0.12;
	return world_z_bias * inv_z_extent;
}

float pvsc_eval_ring(int ring, vec3 world_pos, vec3 n_perp, float ndotl, float base_soft_rad, float ign) {
	vec4 rmeta = ange_unified.pvsc_ring_center_inv_span[ring];
	float slice_f = rmeta.w;
	if (slice_f < 0.0) {
		return -1.0;
	}
	float texel_m = rmeta.y;
	float inv_z_ext = rmeta.z;
	float nbias_scale = ange_unified.pvsc_params1.z;

	vec3 bpos = world_pos + n_perp * (texel_m * nbias_scale * (1.25 - 0.85 * ndotl));
	vec4 clip = ange_unified.pvsc_ring_matrices[ring] * vec4(bpos, 1.0);
	vec3 suv = clip.xyz / max(clip.w, 1e-6);
	if (any(lessThan(suv.xy, vec2(0.012))) || any(greaterThan(suv.xy, vec2(0.988))) || suv.z <= 0.0002 || suv.z >= 0.9998) {
		return -1.0;
	}

	float min_rad = (ring == 0) ? 1.15 : 1.05;
	float max_rad = (ring == 0) ? (base_soft_rad * 2.6) : ((ring == 1) ? (base_soft_rad * 2.0) : (base_soft_rad * 1.45));
	float compare_z = min(suv.z + pvsc_compute_receiver_z_bias(texel_m, inv_z_ext, ndotl, max_rad), 0.99995);
	float inv_res = ange_unified.pvsc_params0.x;
	float sun_tan = ange_unified.cloud_shadow_origin_inv_span.w;
	return pvsc_sample_pcss_vogel8(suv.xy, slice_f, compare_z, min_rad, max_rad, texel_m, inv_z_ext, sun_tan, inv_res, ign);
}

float pvsc_linear_view_depth(float ndc_z) {
	float denom = inv_projection_matrix[2][3] * ndc_z + inv_projection_matrix[3][3];
	return 1.0 / max(abs(denom), 1e-6);
}

float pvsc_eval_contact_shadow(vec3 world_pos, vec3 sun_dir, float view_dist, mat4 view_proj_mat, texture2D prev_depth_pyramid, float ign) {
	float contact_len = ange_unified.pvsc_params1.y;
	if (contact_len <= 0.001 || view_dist > 28.0) {
		return 1.0;
	}
	float dist_fade = 1.0 - smoothstep(16.0, 28.0, view_dist);
	float step_len = contact_len * (1.0 + view_dist * 0.025) * (1.0 / 6.0);
	float max_thickness = contact_len * (1.1 + view_dist * 0.015);
	float min_bias = 0.022 + 0.0035 * view_dist;

	for (int i = 1; i <= 6; i++) {
		float t_step = (float(i) - 0.5 + ign * 0.85) * step_len;
		vec3 ray_p = world_pos + sun_dir * t_step;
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
		float ray_lin_z = pvsc_linear_view_depth(ray_ndc_z);
		float scene_lin_z = pvsc_linear_view_depth(scene_ndc_z);
		float lin_dz = ray_lin_z - scene_lin_z;
		if (lin_dz > min_bias && lin_dz < max_thickness) {
			float hit_soft = smoothstep(0.0, max_thickness * 0.35, max_thickness - lin_dz);
			return mix(1.0, 0.25, dist_fade * hit_soft);
		}
	}
	return 1.0;
}

// Analytical capsule ambient contact occlusion (plus distant fallback shadow beyond PVSC range).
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

		// Tight shoe/foot ambient contact occlusion:
		float t_amb = clamp(dot(world_pos - a, seg) / seg_len2, 0.0, 1.0);
		vec3 closest = a + seg * t_amb;
		vec3 to_cap = closest - world_pos;
		float dist = length(to_cap);
		if (dist > rad * 4.5) {
			continue;
		}
		if (dist > 1e-4) {
			float ndotc = clamp(dot(world_normal, to_cap / dist), 0.0, 1.0);
			float ratio = rad / max(dist, rad);
			float cap_ao = 1.0 - strength * 0.45 * ndotc * ratio * ratio * ratio;
			r_amb_ao = min(r_amb_ao, clamp(cap_ao, 0.42, 1.0));
		}

		// Soft directional cone-capsule fallback (used ONLY when real PVSC shadow map is inactive):
		vec3 w0 = world_pos - a;
		float b_dot = dot(light_dir, seg);
		float denom = max(seg_len2 - b_dot * b_dot, 1e-5);
		float s_ray = max(0.0, (b_dot * dot(seg, w0) - seg_len2 * dot(light_dir, w0)) / denom);
		float t_cap = clamp((dot(seg, w0) + s_ray * b_dot) / seg_len2, 0.0, 1.0);
		s_ray = max(0.0, dot(a + seg * t_cap - world_pos, light_dir));
		if (s_ray > 0.02) {
			vec3 p_ray = world_pos + light_dir * s_ray;
			vec3 p_cap = a + seg * t_cap;
			float d_axis = length(p_ray - p_cap);
			float penumbra = rad + s_ray * 0.14;
			float occ = smoothstep(rad * 0.60, penumbra, d_axis);
			r_dir_shadow = min(r_dir_shadow, mix(1.0 - strength * 0.85, 1.0, occ));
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
	// Project normal bias strictly perpendicular to sun_dir (prevents Peter-Panning at shoe/tire contacts!):
	vec3 n_perp = world_geo_normal - sun_dir * dot(sun_dir, world_geo_normal);
	float base_soft_rad = ange_unified.pvsc_params1.x;
	float inv_res = ange_unified.pvsc_params0.x;
	float ign = pvsc_ign_noise(gl_FragCoord.xy);

	float shadow = 1.0;
	bool resolved = false;

	// 1. Check Character 3.1mm Close-Up 1024x1024 D32_SFLOAT Slice first:
	float char_slice = ange_unified.pvsc_params0.z;
	if (char_slice >= 0.0 && view_dist < 22.0) {
		float char_texel = ange_unified.cloud_shadow_origin_inv_span.x;
		float char_inv_z = ange_unified.cloud_shadow_origin_inv_span.y;
		float sun_tan = ange_unified.cloud_shadow_origin_inv_span.w;
		vec3 char_bpos = world_pos + n_perp * (char_texel * ange_unified.pvsc_params1.z * (1.15 - 0.80 * ndotl));
		vec4 cclip = ange_unified.pvsc_char_matrix * vec4(char_bpos, 1.0);
		vec3 cuv = cclip.xyz / max(cclip.w, 1e-6);
		vec2 cdist = abs(cuv.xy - vec2(0.5));
		float cm = max(cdist.x, cdist.y);
		if (cm < 0.46 && cuv.z > 0.0002 && cuv.z < 0.9998) {
			float max_crad = base_soft_rad * 4.2;
			float c_cmp_z = min(cuv.z + pvsc_compute_receiver_z_bias(char_texel, char_inv_z, ndotl, max_crad), 0.99995);
			float c_shadow = pvsc_sample_pcss_vogel8(cuv.xy, char_slice, c_cmp_z, 1.6, max_crad, char_texel, char_inv_z, sun_tan, inv_res, ign);
			if (cm < 0.36) {
				shadow = c_shadow;
			} else {
				float r0 = pvsc_eval_ring(0, world_pos, n_perp, ndotl, base_soft_rad, ign);
				shadow = (r0 >= 0.0) ? mix(c_shadow, r0, smoothstep(0.36, 0.46, cm)) : c_shadow;
			}
			resolved = true;
		}
	}

	// 2. Evaluate 4 Concentric Seamless 1024x1024 D32_SFLOAT Rings with cross-cascade blending:
	if (!resolved) {
		for (int r = 0; r < ring_count; r++) {
			vec4 clip0 = ange_unified.pvsc_ring_matrices[r] * vec4(world_pos, 1.0);
			vec3 suv0 = clip0.xyz / max(clip0.w, 1e-6);
			vec2 uv_dist = abs(suv0.xy - vec2(0.5));
			float cheb = max(uv_dist.x, uv_dist.y);
			if (cheb < 0.47 && suv0.z > 0.0005 && suv0.z < 0.9995) {
				float s0 = pvsc_eval_ring(r, world_pos, n_perp, ndotl, base_soft_rad, ign);
				if (s0 >= 0.0) {
					if (cheb > 0.37 && (r + 1) < ring_count) {
						float s1 = pvsc_eval_ring(r + 1, world_pos, n_perp, ndotl, base_soft_rad, ign);
						if (s1 >= 0.0) {
							s0 = mix(s0, s1, smoothstep(0.37, 0.47, cheb));
						}
					}
					shadow = s0;
					resolved = true;
					break;
				}
			}
		}
	}

	// 3. Jittered 6-Step Screen-Space Depth Contact Micro-Shadows (pebbles, grass roots, grill bars & soles):
	if (shadow > 0.05) {
		float contact = pvsc_eval_contact_shadow(world_pos, sun_dir, view_dist, view_proj_mat, prev_depth_pyramid, ign);
		shadow = min(shadow, contact);
	}

	// Smooth horizon fade & combine (apply capsule direct shadow ONLY as far-distance fallback when !resolved!):
	float dist_fade = smoothstep(max_dist * 0.85, max_dist, view_dist);
	if (!resolved) {
		shadow = dir_cap_shadow;
	} else {
		shadow = mix(shadow, dir_cap_shadow, dist_fade);
	}
	shadow *= pvsc_eval_cloud_transmittance(world_pos);
	return shadow;
}
