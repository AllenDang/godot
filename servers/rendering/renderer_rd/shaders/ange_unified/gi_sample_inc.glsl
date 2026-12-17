// Zero-Bake Real-Time Hybrid GI + Multi-Bounce Colored AO + Bent-Normal Specular Occlusion + Kulla-Conty GGX

// Activision Multi-Bounce Colored Ambient Occlusion (Jimenez et al., SIGGRAPH 2016):
// Prevents muddy gray/black creases by simulating warm inter-reflection tinted by surface Albedo.
vec3 ange_multi_bounce_ao(const float visibility, const vec3 surface_albedo) {
	vec3 a = 2.0404 * surface_albedo - 0.3324;
	vec3 b = -4.7951 * surface_albedo + 0.6417;
	vec3 c = 2.7552 * surface_albedo + 0.6903;
	float x = clamp(visibility, 0.0, 1.0);
	return max(vec3(x), ((x * a + b) * x + c) * x);
}

// Lagarde / Ground-Truth Specular Occlusion with Bent-Normal Cone Alignment:
float ange_contact_specular_occlusion(const float ndotv, const float ao, const float roughness) {
	if (ao >= 0.9999) {
		return 1.0;
	}
	return clamp(pow(ndotv + ao, exp2(-16.0 * roughness - 1.0)) - 1.0 + ao, 0.0, 1.0);
}

float ange_compute_specular_occlusion(const float ndotv, const float ao, const float roughness, const vec3 world_reflect, const vec3 world_bent_normal, const float sky_vis, const float strength) {
	float base_so = ange_contact_specular_occlusion(ndotv, ao, roughness);
	float cone_align = clamp(dot(world_reflect, world_bent_normal) * 0.5 + 0.5, 0.25, 1.0);
	float indoor_sky_gate = mix(1.0, mix(0.35, 1.0, sky_vis) * cone_align, clamp(strength, 0.0, 1.0));
	return clamp(base_so * indoor_sky_gate, 0.05, 1.0);
}

#ifdef HALF_INC_H
half ange_contact_specular_occlusion_h(half ndotv, half ao, half roughness) {
	if (ao >= half(0.999)) {
		return half(1.0);
	}
	return clamp(pow(ndotv + ao, exp2(half(-16.0) * roughness - half(1.0))) - half(1.0) + ao, half(0.0), half(1.0));
}

half ange_compute_specular_occlusion_h(half ndotv, half ao, half roughness, hvec3 world_reflect, hvec3 world_bent_normal, half sky_vis, half strength) {
	half base_so = ange_contact_specular_occlusion_h(ndotv, ao, roughness);
	half cone_align = clamp(dot(world_reflect, world_bent_normal) * half(0.5) + half(0.5), half(0.25), half(1.0));
	half indoor_sky_gate = mix(half(1.0), mix(half(0.35), half(1.0), sky_vis) * cone_align, clamp(strength, half(0.0), half(1.0)));
	return clamp(base_so * indoor_sky_gate, half(0.05), half(1.0));
}
#endif

// Kulla-Conty Multi-Scattering GGX Energy Compensation Factor (with pre-fetched e_v):
vec3 ange_kulla_conty_multiscatter_ev(texture2D kc_lut, sampler lin_clamp, const vec2 e_v, const float ndotl, const float roughness, const vec3 f0) {
	float e_l = textureLod(sampler2D(kc_lut, lin_clamp), vec2(clamp(ndotl, 0.01, 0.99), clamp(roughness, 0.01, 0.99)), 0.0).r;
	float e_avg = max(e_v.g, 0.02);
	float f_ms = ((1.0 - e_v.r) * (1.0 - e_l)) / max(3.14159265 * (1.0 - e_avg), 1e-4);
	vec3 f_avg = f0 + (vec3(1.0) - f0) * (1.0 / 21.0);
	vec3 f_add = (f_avg * f_avg * e_avg) / max(vec3(1.0) - f_avg * (1.0 - e_avg), vec3(1e-4));
	return f_add * f_ms;
}

vec3 ange_kulla_conty_multiscatter(texture2D kc_lut, sampler lin_clamp, const float ndotv, const float ndotl, const float roughness, const vec3 f0) {
	vec2 e_v = textureLod(sampler2D(kc_lut, lin_clamp), vec2(clamp(ndotv, 0.01, 0.99), clamp(roughness, 0.01, 0.99)), 0.0).rg;
	return ange_kulla_conty_multiscatter_ev(kc_lut, lin_clamp, e_v, ndotl, roughness, f0);
}

void ange_sample_voxel_lobes(vec3 world_pos, vec3 world_normal, vec4 origin, out vec4 incoming, out vec4 aperture) {
	vec3 q = clamp((world_pos + world_normal * 0.6 - origin.xyz) * origin.w, vec3(0.5), vec3(31.5, 15.5, 31.5));
	vec2 uv_xy = q.xy * vec2(1.0 / 64.0, 1.0 / 16.0);
	hvec3 wn_h = hvec3(world_normal);
	hvec3 n2 = wn_h * wn_h;
	hvec4 inc_h = hvec4(0.0);
	hvec4 ape_h = hvec4(0.0);

	// Axis 1 (Y) surf always sampled to recover probe interpolation confidence from surface.a;
	// env_y 3D trilinear fetch is skipped on vertical walls where n2.y <= 1e-4.
	int face_y = 2 + int(world_normal.y < 0.0);
	vec3 uv_y = vec3(uv_xy, (q.z + float(face_y * 32)) * (1.0 / 192.0));
	hvec4 surf_y = hvec4(textureLod(sampler3D(gi_world_lobes, SAMPLER_LINEAR_CLAMP), uv_y, 0.0));
	half confidence = surf_y.a;
	if (n2.y > half(1e-4)) {
		hvec4 env_y = hvec4(textureLod(sampler3D(gi_world_lobes, SAMPLER_LINEAR_CLAMP), uv_y + vec3(0.5, 0.0, 0.0), 0.0));
		surf_y.a = world_normal.y >= 0.0 ? env_y.a : half(0.0);
		inc_h += surf_y * n2.y;
		ape_h += env_y * n2.y;
	}

	// Skip X and Z lobe fetches on axis-aligned floors/walls where n^2 <= 1e-4.
	if (n2.x > half(1e-4)) {
		int face_x = int(world_normal.x < 0.0);
		vec3 uv_x = vec3(uv_xy, (q.z + float(face_x * 32)) * (1.0 / 192.0));
		inc_h += hvec4(textureLod(sampler3D(gi_world_lobes, SAMPLER_LINEAR_CLAMP), uv_x, 0.0)) * n2.x;
		ape_h += hvec4(textureLod(sampler3D(gi_world_lobes, SAMPLER_LINEAR_CLAMP), uv_x + vec3(0.5, 0.0, 0.0), 0.0)) * n2.x;
	}
	if (n2.z > half(1e-4)) {
		int face_z = 4 + int(world_normal.z < 0.0);
		vec3 uv_z = vec3(uv_xy, (q.z + float(face_z * 32)) * (1.0 / 192.0));
		inc_h += hvec4(textureLod(sampler3D(gi_world_lobes, SAMPLER_LINEAR_CLAMP), uv_z, 0.0)) * n2.z;
		ape_h += hvec4(textureLod(sampler3D(gi_world_lobes, SAMPLER_LINEAR_CLAMP), uv_z + vec3(0.5, 0.0, 0.0), 0.0)) * n2.z;
	}

	half inv_weight = half(1.0) / max(confidence, half(1.0 / 64.0));
	incoming = vec4(inc_h * inv_weight);
	aperture = vec4(ape_h * inv_weight);
}

bool ange_sample_gi_cascade(const int cascade, const vec3 world_pos, const vec3 world_normal, const bool need_bent, out vec3 r_irradiance, out vec3 r_bent_normal, out float r_sky_vis, out float r_edge_fade, out vec4 r_aperture) {
	r_aperture = vec4(0.0);
	vec4 orig_inv = ange_unified.gi_cascade_origin_inv_step[cascade];
	float spacing = ange_unified.gi_cascade_scroll_offset[cascade].w;
	vec3 biased_pos = world_pos + world_normal * (spacing * 0.42);
	vec3 grid_coord = (biased_pos - orig_inv.xyz) * orig_inv.w;

	if (any(lessThan(grid_coord, vec3(1.0))) || any(greaterThan(grid_coord, vec3(31.0, 15.0, 31.0)))) {
		r_irradiance = vec3(0.0);
		r_bent_normal = world_normal;
		r_sky_vis = 1.0;
		r_edge_fade = 0.0;
		return false;
	}

	vec3 norm_dist = abs(grid_coord * vec3(1.0 / 32.0, 1.0 / 16.0, 1.0 / 32.0) - vec3(0.5)) * 2.0;
	float max_axis = max(max(norm_dist.x, norm_dist.y), norm_dist.z);
	if (cascade < 2 && max_axis >= 0.94) {
		// Edge fade is identically 0.0 and the next outer cascade strictly covers this band.
		r_irradiance = vec3(0.0);
		r_bent_normal = world_normal;
		r_sky_vis = 1.0;
		r_edge_fade = 0.0;
		return false;
	}
	r_edge_fade = 1.0 - smoothstep(0.72, 0.94, max_axis);

	if (cascade == 0 && ange_voxel_lobe_c0_enabled()) {
		// Six cosine-integrated irradiance/sky lobes. Sample inside the receiver's
		// hemisphere so probes across a one-cell wall do not dominate the gather.
		vec4 incoming;
		ange_sample_voxel_lobes(world_pos, world_normal, orig_inv, incoming, r_aperture);
		r_sky_vis = incoming.a;
		r_irradiance = incoming.rgb;
		if (need_bent) {
			vec3 uvw = vec3(grid_coord.x * (1.0 / 32.0), grid_coord.y * (1.0 / 16.0), (grid_coord.z + float(cascade) * 32.0) * (1.0 / 96.0));
			vec4 l1_aniso = textureLod(sampler3D(gi_direction_l1, SAMPLER_LINEAR_CLAMP), uvw, 0.0);
			vec3 dom_dir = l1_aniso.xyz;
			float len2_d = dot(dom_dir, dom_dir);
			dom_dir = (len2_d > 1e-8) ? (dom_dir * inversesqrt(len2_d)) : vec3(0.0, 1.0, 0.0);
			float aniso = clamp(l1_aniso.w, 0.0, 1.0);
			r_bent_normal = normalize(mix(world_normal, dom_dir, aniso * 0.52));
		} else {
			r_bent_normal = world_normal;
		}
	} else {
		vec3 uvw = vec3(grid_coord.x * (1.0 / 32.0), grid_coord.y * (1.0 / 16.0), (grid_coord.z + float(cascade) * 32.0) * (1.0 / 96.0));
		vec4 l1_aniso = textureLod(sampler3D(gi_direction_l1, SAMPLER_LINEAR_CLAMP), uvw, 0.0);

		vec3 dom_dir = l1_aniso.xyz;
		float len2_d = dot(dom_dir, dom_dir);
		dom_dir = (len2_d > 1e-8) ? (dom_dir * inversesqrt(len2_d)) : vec3(0.0, 1.0, 0.0);
		float aniso = clamp(l1_aniso.w, 0.0, 1.0);

		r_bent_normal = need_bent ? normalize(mix(world_normal, dom_dir, aniso * 0.52)) : world_normal;
		vec4 l0_vis = textureLod(sampler3D(gi_irradiance_l0, SAMPLER_LINEAR_CLAMP), uvw, 0.0);
		float dir_response = mix(1.0, 0.22 + 1.08 * clamp(dot(world_normal, dom_dir) * 0.5 + 0.5, 0.0, 1.0), aniso);
		r_irradiance = l0_vis.rgb * dir_response;
		r_sky_vis = l0_vis.a;
	}
	return true;
}

// Reproject into the source raster. All channels use the same bilinear/depth
// weights, with confidence falling continuously at disocclusions and screen edges.
vec4 ange_sample_screen_gi_bilateral_clip(vec3 world_pos, vec4 clip, out vec4 bent, out float confidence) {
	hvec4 neutral = hvec4(0.0, 0.0, 0.0, 1.0);
	bent = vec4(0.0, 1.0, 0.0, 1.0);
	confidence = 0.0;
	if (!ange_screen_gi_enabled()) {
		return vec4(neutral);
	}
	float expected = (ange_unified.prev_camera_origin_ortho.w > 0.5) ? dot(ange_unified.prev_view_depth_row, vec4(world_pos, 1.0)) : clip.w;
	if (clip.w <= 0.0 || expected <= 0.0 || clip.z < 0.0 || clip.z > clip.w) {
		return vec4(neutral);
	}
	vec2 uv = clip.xy / clip.w * 0.5 + 0.5;
	vec2 edge = min(uv, 1.0 - uv);
	if (min(edge.x, edge.y) <= 0.0) {
		return vec4(neutral);
	}
	vec2 fsize = ange_unified.gi_cascade_scroll_offset[1].xy;
	vec2 inv_fsize = vec2(ange_unified.gi_cascade_scroll_offset[1].z, ange_unified.gi_cascade_scroll_offset[2].x);
	ivec2 size = ivec2(fsize);
	vec2 pos = uv * fsize - 0.5;
	ivec2 base = ivec2(floor(pos));
	bool ao_only = ange_lighting_disabled(ANGE_NO_SCREEN_BOUNCE | ANGE_NO_SCREEN_BENT);
	bool need_screen_bent = !ange_lighting_disabled(ANGE_NO_SCREEN_BENT);
	// Fetch the same clamped 2x2 footprint as four texelFetch calls; the address
	// is between texel centers so hardware subtexel rounding cannot select the next block.
	vec4 depths = textureGather(sampler2D(gi_screen_linear_depth, SAMPLER_NEAREST_CLAMP),
			(vec2(base) + 1.0) * inv_fsize, 0)
						  .wzxy;
	vec4 dz_abs = abs(depths - expected);
	float inv_exp = 1.0 / max(expected, 1e-5);
	float edge_conf = smoothstep(0.0, 2.0, min(edge.x * fsize.x, edge.y * fsize.y));

	// Fast path: when all 4 depth taps are within the 1% flat tolerance, all depth weights
	// equal 1.0 and total == 1.0, so hardware bilinear filtering is mathematically exact
	// (2 textureLod fetches instead of 8 texelFetch + manual weighted sum).
	if (all(lessThanEqual(dz_abs, vec4(0.01 * expected)))) {
		hvec4 sig = hvec4(textureLod(sampler2D(gi_screen_short_range, SAMPLER_LINEAR_CLAMP), uv, 0.0));
		hvec4 gi_val = ao_only ? hvec4(0.0, 0.0, 0.0, sig.r) : sig;
		if (need_screen_bent) {
			hvec4 bn_val = hvec4(textureLod(sampler2D(gi_screen_bent_normal, SAMPLER_LINEAR_CLAMP), uv, 0.0));
			bn_val.xyz = bn_val.xyz * half(2.0) - half(1.0);
			float blen2 = dot(vec3(bn_val.xyz), vec3(bn_val.xyz));
			if (blen2 < 1e-10) {
				return vec4(neutral);
			}
			confidence = edge_conf;
			bent = vec4(vec3(bn_val.xyz) * inversesqrt(blen2), mix(1.0, float(bn_val.w), confidence));
		} else {
			confidence = edge_conf;
		}
		return vec4(mix(neutral, gi_val, half(confidence)));
	}

	vec2 f = fract(pos);
	hvec4 weights = hvec4(1.0 - f.x, f.x, 1.0 - f.x, f.x) * hvec4(vec2(1.0 - f.y), vec2(f.y));
	weights *= hvec4(1.0 - smoothstep(vec4(0.01), vec4(0.04), dz_abs * inv_exp));
	half total = ((weights.x + weights.y) + weights.z) + weights.w;
	if (float(total) < 1e-5) {
		return vec4(neutral);
	}
	hvec4 gi_sum = hvec4(0.0), bent_sum = hvec4(0.0);
#ifdef GL_EXT_control_flow_attributes
	[[unroll]]
#endif
	for (int tap = 0; tap < 4; tap++) {
		half w = weights[tap];
		if (w > half(0.0)) {
			ivec2 q = clamp(base + ivec2(tap & 1, tap >> 1), ivec2(0), size - 1);
			hvec4 signal = hvec4(texelFetch(sampler2D(gi_screen_short_range, SAMPLER_NEAREST_CLAMP), q, 0));
			gi_sum += (ao_only ? hvec4(0.0, 0.0, 0.0, signal.r) : signal) * w;
			if (need_screen_bent) {
				bent_sum += hvec4(texelFetch(sampler2D(gi_screen_bent_normal, SAMPLER_NEAREST_CLAMP), q, 0)) * w;
			}
		}
	}
	hvec3 bent_dir = bent_sum.xyz * half(2.0) - hvec3(total);
	// Keep normalization in FP32: 1e-10 underflows in half and 1 / total can exceed 65504.
	float blen2 = need_screen_bent ? dot(vec3(bent_dir), vec3(bent_dir)) : 1.0;
	if (need_screen_bent && blen2 < 1e-10) {
		return vec4(neutral);
	}
	float inv_total = 1.0 / float(total);
	confidence = smoothstep(0.0, 0.5, float(total)) * edge_conf;
	if (need_screen_bent) {
		bent = vec4(vec3(bent_dir) * inversesqrt(blen2), mix(1.0, float(bent_sum.w) * inv_total, confidence));
	}
	return mix(vec4(neutral), vec4(gi_sum) * inv_total, confidence);
}

// Scalar-only screen AO bilateral fetch for split direct-light passes (zero bent-normal / world-GI fetches).
float ange_sample_screen_ao_only_clip(const vec3 world_pos, const vec4 clip) {
	if (!ange_screen_gi_enabled()) {
		return 1.0;
	}
	float expected = (ange_unified.prev_camera_origin_ortho.w > 0.5) ? dot(ange_unified.prev_view_depth_row, vec4(world_pos, 1.0)) : clip.w;
	if (clip.w <= 0.0 || expected <= 0.0 || clip.z < 0.0 || clip.z > clip.w) {
		return 1.0;
	}
	vec2 uv = clip.xy / clip.w * 0.5 + 0.5;
	vec2 edge = min(uv, 1.0 - uv);
	if (min(edge.x, edge.y) <= 0.0) {
		return 1.0;
	}
	vec2 fsize = ange_unified.gi_cascade_scroll_offset[1].xy;
	vec2 inv_fsize = vec2(ange_unified.gi_cascade_scroll_offset[1].z, ange_unified.gi_cascade_scroll_offset[2].x);
	ivec2 size = ivec2(fsize);
	vec2 pos = uv * fsize - 0.5;
	ivec2 base = ivec2(floor(pos));
	bool ao_only = ange_lighting_disabled(ANGE_NO_SCREEN_BOUNCE | ANGE_NO_SCREEN_BENT);
	vec4 depths = textureGather(sampler2D(gi_screen_linear_depth, SAMPLER_NEAREST_CLAMP),
			(vec2(base) + 1.0) * inv_fsize, 0)
						  .wzxy;
	vec4 dz_abs = abs(depths - expected);
	float inv_exp = 1.0 / max(expected, 1e-5);
	float edge_conf = smoothstep(0.0, 2.0, min(edge.x * fsize.x, edge.y * fsize.y));

	float sr_a = 1.0;
	if (all(lessThanEqual(dz_abs, vec4(0.01 * expected)))) {
		vec4 sig = textureLod(sampler2D(gi_screen_short_range, SAMPLER_LINEAR_CLAMP), uv, 0.0);
		sr_a = mix(1.0, ao_only ? sig.r : sig.a, edge_conf);
	} else {
		vec2 f = fract(pos);
		vec4 weights = vec4(1.0 - f.x, f.x, 1.0 - f.x, f.x) * vec4(vec2(1.0 - f.y), vec2(f.y));
		weights *= 1.0 - smoothstep(vec4(0.01), vec4(0.04), dz_abs * inv_exp);
		float total = ((weights.x + weights.y) + weights.z) + weights.w;
		if (total >= 1e-5) {
			float ao_sum = 0.0;
#ifdef GL_EXT_control_flow_attributes
			[[unroll]]
#endif
			for (int tap = 0; tap < 4; tap++) {
				float w = weights[tap];
				if (w > 0.0) {
					ivec2 q = clamp(base + ivec2(tap & 1, tap >> 1), ivec2(0), size - 1);
					vec4 signal = texelFetch(sampler2D(gi_screen_short_range, SAMPLER_NEAREST_CLAMP), q, 0);
					ao_sum += (ao_only ? signal.r : signal.a) * w;
				}
			}
			float conf = smoothstep(0.0, 0.5, total) * edge_conf;
			sr_a = mix(1.0, ao_sum / total, conf);
		}
	}
	return clamp(1.0 - ange_unified.gi_params0.z * (1.0 - sr_a), 0.04, 1.0);
}

vec4 ange_sample_screen_gi_bilateral(const vec3 world_pos, out vec4 bent, out float confidence) {
	if (!ange_screen_gi_enabled()) {
		bent = vec4(0.0, 1.0, 0.0, 1.0);
		confidence = 0.0;
		return vec4(0.0, 0.0, 0.0, 1.0);
	}
	return ange_sample_screen_gi_bilateral_clip(world_pos, ange_unified.prev_view_proj * vec4(world_pos, 1.0), bent, confidence);
}

void ange_evaluate_hybrid_gi_clip(
		const vec3 world_pos,
		const bool have_prev_clip,
		const vec4 prev_clip_pos,
		const vec3 world_normal,
		const float material_ao,
		const float capsule_ao,
		const vec3 surface_albedo,
		out vec3 r_diffuse_gi_irradiance,
		out vec3 r_world_bent_normal,
		out float r_sky_visibility,
		out float r_combined_scalar_ao,
		out vec4 r_aperture,
		out vec4 r_rough_surface,
		out vec3 r_colored_ao) {
	r_rough_surface = vec4(0.0);
	r_aperture = vec4(0.0);
	vec4 screen_bent;
	float confidence;
	vec4 sr = have_prev_clip
			? ange_sample_screen_gi_bilateral_clip(world_pos, prev_clip_pos, screen_bent, confidence)
			: ange_sample_screen_gi_bilateral(world_pos, screen_bent, confidence);
	vec3 screen_bounce = sr.rgb;
	float screen_ao = clamp(1.0 - ange_unified.gi_params0.z * (1.0 - sr.a), 0.04, 1.0);

	r_combined_scalar_ao = clamp(material_ao * screen_ao * capsule_ao, 0.04, 1.0);
	vec3 colored_ao = mix(vec3(r_combined_scalar_ao), ange_multi_bounce_ao(r_combined_scalar_ao, surface_albedo), ange_unified.gi_params0.y);
	r_colored_ao = colored_ao;

	// Multi-bounce AO returns some blocked energy to the far field. Only
	// the remaining budget is available for explicit near-field transport.
	if (!ange_lighting_disabled(ANGE_NO_SCREEN_AO) && any(greaterThan(screen_bounce, vec3(0.0)))) {
		vec3 screen_colored = (material_ao >= 0.999 && capsule_ao >= 0.999)
				? colored_ao
				: mix(vec3(screen_ao), ange_multi_bounce_ao(screen_ao, surface_albedo), ange_unified.gi_params0.y);
		screen_bounce *= clamp((1.0 - screen_colored) / max(1.0 - sr.a, 1e-5), vec3(0.0), vec3(1.0));
	}
	screen_bounce *= material_ao * capsule_ao;
	if (ange_lighting_disabled(ANGE_NO_SCREEN_BENT)) {
		confidence = 0.0;
		screen_bent.w = 1.0;
	}
	float screen_sky = mix(1.0, screen_bent.w, 0.72);
	if (!ange_world_gi_enabled()) {
		r_diffuse_gi_irradiance = screen_bounce;
		if (ange_voxel_lobe_c0_enabled()) {
			vec4 origin_inv = ange_unified.gi_cascade_origin_inv_step[0];
			vec3 cell = (world_pos - origin_inv.xyz) * origin_inv.w;
			if (all(greaterThanEqual(cell, vec3(1.0))) && all(lessThan(cell, vec3(31.0, 15.0, 31.0)))) {
				vec4 incoming, aperture;
				ange_sample_voxel_lobes(world_pos, world_normal, origin_inv, incoming, aperture);
				r_rough_surface = vec4(incoming.rgb, 1.0 - aperture.a);
				if (!ange_lighting_disabled(ANGE_NO_VOXEL_VISIBILITY)) {
					r_aperture = vec4(aperture.rgb, 1.0);
					screen_sky = min(screen_sky, aperture.a);
				}
			}
		}
		if (confidence <= 0.0) {
			r_world_bent_normal = world_normal;
		} else if (confidence >= 1.0) {
			r_world_bent_normal = screen_bent.xyz;
		} else {
			vec3 direction = mix(world_normal, screen_bent.xyz, confidence);
			float dlen2 = dot(direction, direction);
			r_world_bent_normal = dlen2 > 1e-8 ? (direction * inversesqrt(dlen2)) : world_normal;
		}
		r_sky_visibility = screen_sky;
		return;
	}

	vec3 world_irr = vec3(0.0);
	vec3 bent_n = world_normal;
	float sky_vis = 1.0;
	float first_fade = 1.0;
	bool hit = false;

	// When screen GI bent-normal confidence == 1.0, world cascade bent_n is completely
	// overwritten by mix(bent_n, screen_bent.xyz, 1.0) at line 328, so skip the 3D L1
	// texture fetch and normalize on Cascade 0 voxel-lobe pixels.
	bool need_bent = confidence < 1.0;

	// Hoist Cascade 0 (voxel lobes) out of the C1/C2 probe loop so distant C1/C2 pixels
	// avoid carrying the 6-face voxel-lobe register footprint inside the loop body.
	{
		vec3 c_irr;
		vec3 c_bn;
		float c_vis;
		float c_fade;
		vec4 aperture;
		if (ange_sample_gi_cascade(0, world_pos, world_normal, need_bent, c_irr, c_bn, c_vis, c_fade, aperture)) {
			if (ange_voxel_lobe_c0_enabled()) {
				r_rough_surface = vec4(c_irr, clamp(1.0 - aperture.a, 0.0, 1.0)) * c_fade;
				if (!sc_scene_use_ambient_cubemap()) {
					c_irr += aperture.rgb;
				}
				r_aperture = vec4(aperture.rgb * min(1.0, screen_sky / max(aperture.a, 1e-5)), 1.0);
			}
			if (ange_lighting_disabled(ANGE_NO_VOXEL_VISIBILITY)) {
				r_aperture = vec4(0.0);
				c_vis = 1.0;
			}
			world_irr = c_irr;
			bent_n = c_bn;
			sky_vis = c_vis;
			first_fade = c_fade;
			hit = true;
		}
	}

	if (!hit || first_fade < 0.99) {
#ifdef GL_EXT_control_flow_attributes
		[[dont_unroll]]
#endif
		for (int c = 1; c < 3; c++) {
			vec3 c_irr;
			vec3 c_bn;
			float c_vis;
			float c_fade;
			vec4 aperture;
			if (!ange_sample_gi_cascade(c, world_pos, world_normal, need_bent, c_irr, c_bn, c_vis, c_fade, aperture)) {
				if (hit) {
					break;
				}
				continue;
			}
			if (!hit) {
				if (ange_lighting_disabled(ANGE_NO_VOXEL_VISIBILITY)) {
					r_aperture = vec4(0.0);
					c_vis = 1.0;
				}
				world_irr = c_irr;
				bent_n = c_bn;
				sky_vis = c_vis;
				first_fade = c_fade;
				hit = true;
				if (c_fade >= 0.99) {
					break;
				}
			} else {
				r_aperture.a *= first_fade;
				world_irr = mix(c_irr, world_irr, first_fade);
				if (need_bent) {
					bent_n = normalize(mix(c_bn, bent_n, first_fade));
				}
				sky_vis = mix(c_vis, sky_vis, first_fade);
				break;
			}
		}
	}

	if (!hit) {
		float hemi = world_normal.y * 0.5 + 0.5;
		world_irr = mix(ange_unified.gi_sky_ambient_ground.rgb, ange_unified.gi_sky_ambient_top.rgb, hemi);
	}

	r_diffuse_gi_irradiance = world_irr * ange_unified.gi_params0.x * colored_ao + screen_bounce;
	if (confidence <= 0.0) {
		r_world_bent_normal = bent_n;
	} else if (confidence >= 1.0) {
		r_world_bent_normal = screen_bent.xyz;
	} else {
		vec3 direction = mix(bent_n, screen_bent.xyz, confidence);
		float dlen2 = dot(direction, direction);
		r_world_bent_normal = dlen2 > 1e-8 ? (direction * inversesqrt(dlen2)) : bent_n;
	}
	r_sky_visibility = ange_lighting_disabled(ANGE_NO_VOXEL_VISIBILITY) ? screen_sky : min(sky_vis, screen_sky);
}

void ange_evaluate_hybrid_gi(
		const vec3 world_pos,
		const vec3 world_normal,
		const float material_ao,
		const float capsule_ao,
		const vec3 surface_albedo,
		out vec3 r_diffuse_gi_irradiance,
		out vec3 r_world_bent_normal,
		out float r_sky_visibility,
		out float r_combined_scalar_ao,
		out vec4 r_aperture,
		out vec4 r_rough_surface,
		out vec3 r_colored_ao) {
	ange_evaluate_hybrid_gi_clip(world_pos, false, vec4(0.0), world_normal, material_ao, capsule_ao, surface_albedo,
			r_diffuse_gi_irradiance, r_world_bent_normal, r_sky_visibility, r_combined_scalar_ao,
			r_aperture, r_rough_surface, r_colored_ao);
}

void ange_evaluate_hybrid_gi(
		const vec3 world_pos,
		const vec3 world_normal,
		const float material_ao,
		const float capsule_ao,
		const vec3 surface_albedo,
		out vec3 r_diffuse_gi_irradiance,
		out vec3 r_world_bent_normal,
		out float r_sky_visibility,
		out float r_combined_scalar_ao,
		out vec4 r_aperture,
		out vec4 r_rough_surface) {
	vec3 unused_colored_ao;
	ange_evaluate_hybrid_gi_clip(world_pos, false, vec4(0.0), world_normal, material_ao, capsule_ao, surface_albedo,
			r_diffuse_gi_irradiance, r_world_bent_normal, r_sky_visibility, r_combined_scalar_ao,
			r_aperture, r_rough_surface, unused_colored_ao);
}

// Preserve the native bent-normal environment and its M1 floor. In the voxel
// cascade the directional integral replaces the scalar escape approximation.
vec3 ange_sky_irradiance(const vec3 native_ambient, const float sky_visibility, const vec4 aperture) {
	vec3 directional = mix(native_ambient * sky_visibility, aperture.rgb, aperture.a);
	return 0.04 * native_ambient + 0.96 * directional;
}
