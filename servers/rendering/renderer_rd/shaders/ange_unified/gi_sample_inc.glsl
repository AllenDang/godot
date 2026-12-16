// Zero-Bake Real-Time Hybrid GI + Multi-Bounce Colored AO + Bent-Normal Specular Occlusion + Kulla-Conty GGX

// Activision Multi-Bounce Colored Ambient Occlusion (Jimenez et al., SIGGRAPH 2016):
// Prevents muddy gray/black creases by simulating warm inter-reflection tinted by surface Albedo.
vec3 ange_multi_bounce_ao(float visibility, vec3 surface_albedo) {
	vec3 a = 2.0404 * surface_albedo - 0.3324;
	vec3 b = -4.7951 * surface_albedo + 0.6417;
	vec3 c = 2.7552 * surface_albedo + 0.6903;
	float x = clamp(visibility, 0.0, 1.0);
	return max(vec3(x), ((x * a + b) * x + c) * x);
}

// Lagarde / Ground-Truth Specular Occlusion with Bent-Normal Cone Alignment:
float ange_contact_specular_occlusion(float ndotv, float ao, float roughness) {
	if (ao >= 0.9999) {
		return 1.0;
	}
	return clamp(pow(ndotv + ao, exp2(-16.0 * roughness - 1.0)) - 1.0 + ao, 0.0, 1.0);
}

float ange_compute_specular_occlusion(float ndotv, float ao, float roughness, vec3 world_reflect, vec3 world_bent_normal, float sky_vis, float strength) {
	float base_so = ange_contact_specular_occlusion(ndotv, ao, roughness);
	float cone_align = clamp(dot(world_reflect, world_bent_normal) * 0.5 + 0.5, 0.25, 1.0);
	float indoor_sky_gate = mix(1.0, mix(0.35, 1.0, sky_vis) * cone_align, clamp(strength, 0.0, 1.0));
	return clamp(base_so * indoor_sky_gate, 0.05, 1.0);
}

// Kulla-Conty Multi-Scattering GGX Energy Compensation Factor (with pre-fetched e_v):
vec3 ange_kulla_conty_multiscatter_ev(texture2D kc_lut, sampler lin_clamp, vec2 e_v, float ndotl, float roughness, vec3 f0) {
	float e_l = textureLod(sampler2D(kc_lut, lin_clamp), vec2(clamp(ndotl, 0.01, 0.99), clamp(roughness, 0.01, 0.99)), 0.0).r;
	float e_avg = max(e_v.g, 0.02);
	float f_ms = ((1.0 - e_v.r) * (1.0 - e_l)) / max(3.14159265 * (1.0 - e_avg), 1e-4);
	vec3 f_avg = f0 + (vec3(1.0) - f0) * (1.0 / 21.0);
	vec3 f_add = (f_avg * f_avg * e_avg) / max(vec3(1.0) - f_avg * (1.0 - e_avg), vec3(1e-4));
	return f_add * f_ms;
}

vec3 ange_kulla_conty_multiscatter(texture2D kc_lut, sampler lin_clamp, float ndotv, float ndotl, float roughness, vec3 f0) {
	vec2 e_v = textureLod(sampler2D(kc_lut, lin_clamp), vec2(clamp(ndotv, 0.01, 0.99), clamp(roughness, 0.01, 0.99)), 0.0).rg;
	return ange_kulla_conty_multiscatter_ev(kc_lut, lin_clamp, e_v, ndotl, roughness, f0);
}

void ange_sample_voxel_lobes(vec3 world_pos, vec3 world_normal, vec4 origin, out vec4 incoming, out vec4 aperture) {
	vec3 q = clamp((world_pos + world_normal * 0.6 - origin.xyz) * origin.w, vec3(0.5), vec3(31.5, 15.5, 31.5));
	vec2 uv_xy = q.xy * vec2(1.0 / 64.0, 1.0 / 16.0);
	float qz_s = q.z * (1.0 / 192.0);
	vec3 n2 = world_normal * world_normal;

	// Issue all three (surf, env) 3D trilinear lobe pairs branchlessly in one basic block so
	// Adreno TP pipelines fetches without branch barriers and trims 2 BBs from ver=20.
	vec3 uv_y = vec3(uv_xy, qz_s + (world_normal.y < 0.0 ? (96.0 / 192.0) : (64.0 / 192.0)));
	vec4 surf_y = textureLod(sampler3D(gi_world_lobes, SAMPLER_LINEAR_CLAMP), uv_y, 0.0);
	vec4 env_y = textureLod(sampler3D(gi_world_lobes, SAMPLER_LINEAR_CLAMP), uv_y + vec3(0.5, 0.0, 0.0), 0.0);
	float confidence = surf_y.a;
	surf_y.a = world_normal.y >= 0.0 ? env_y.a : 0.0;
	incoming = surf_y * n2.y;
	aperture = env_y * n2.y;

	vec3 uv_x = vec3(uv_xy, qz_s + (world_normal.x < 0.0 ? (32.0 / 192.0) : 0.0));
	vec4 surf_x = textureLod(sampler3D(gi_world_lobes, SAMPLER_LINEAR_CLAMP), uv_x, 0.0);
	vec4 env_x = textureLod(sampler3D(gi_world_lobes, SAMPLER_LINEAR_CLAMP), uv_x + vec3(0.5, 0.0, 0.0), 0.0);
	incoming += surf_x * n2.x;
	aperture += env_x * n2.x;

	vec3 uv_z = vec3(uv_xy, qz_s + (world_normal.z < 0.0 ? (160.0 / 192.0) : (128.0 / 192.0)));
	vec4 surf_z = textureLod(sampler3D(gi_world_lobes, SAMPLER_LINEAR_CLAMP), uv_z, 0.0);
	vec4 env_z = textureLod(sampler3D(gi_world_lobes, SAMPLER_LINEAR_CLAMP), uv_z + vec3(0.5, 0.0, 0.0), 0.0);
	incoming += surf_z * n2.z;
	aperture += env_z * n2.z;

	float inv_weight = 1.0 / max(confidence, 1.0 / 64.0);
	incoming *= inv_weight;
	aperture *= inv_weight;
}

#ifdef UBERSHADER
bool ange_sample_gi_cascade(int cascade, vec3 world_pos, vec3 world_normal, bool need_bent, out vec3 r_irradiance, out vec3 r_bent_normal, out float r_sky_vis, out float r_edge_fade, out vec4 r_aperture) {
	r_aperture = vec4(0.0);
	vec4 orig_inv = ange_unified.gi_cascade_origin_inv_step[cascade];
	// orig_inv.w == 1.0 / spacing, so spacing cancels algebraically (drops UBO load + mul).
	vec3 grid_coord = fma(world_pos - orig_inv.xyz, vec3(orig_inv.w), world_normal * 0.42);

	if (any(lessThan(grid_coord, vec3(1.0))) || any(greaterThan(grid_coord, vec3(31.0, 15.0, 31.0)))) {
		r_irradiance = vec3(0.0);
		r_bent_normal = world_normal;
		r_sky_vis = 1.0;
		r_edge_fade = 0.0;
		return false;
	}

	vec3 norm_dist = abs(fma(grid_coord, vec3(1.0 / 16.0, 1.0 / 8.0, 1.0 / 16.0), vec3(-1.0)));
	float max_axis = max(max(norm_dist.x, norm_dist.y), norm_dist.z);
	r_edge_fade = 1.0 - smoothstep(0.72, 0.94, max_axis);

	if (!sc_skip_gi_cascade0() && cascade == 0 && ange_voxel_lobe_c0_enabled()) {
		// Six cosine-integrated irradiance/sky lobes. Sample inside the receiver's
		// hemisphere so probes across a one-cell wall do not dominate the gather.
		vec4 incoming;
		ange_sample_voxel_lobes(world_pos, world_normal, orig_inv, incoming, r_aperture);
		r_sky_vis = incoming.a;
		r_irradiance = incoming.rgb;
		if (need_bent) {
			vec3 uvw = vec3(grid_coord.x * (1.0 / 32.0), grid_coord.y * (1.0 / 16.0), grid_coord.z * (1.0 / 96.0));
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
		vec4 l0_vis = textureLod(sampler3D(gi_irradiance_l0, SAMPLER_LINEAR_CLAMP), uvw, 0.0);

		vec3 dom_dir = l1_aniso.xyz;
		float len2_d = dot(dom_dir, dom_dir);
		dom_dir = (len2_d > 1e-8) ? (dom_dir * inversesqrt(len2_d)) : vec3(0.0, 1.0, 0.0);
		float aniso = clamp(l1_aniso.w, 0.0, 1.0);

		r_bent_normal = need_bent ? normalize(mix(world_normal, dom_dir, aniso * 0.52)) : world_normal;
		float dir_response = mix(1.0, 0.22 + 1.08 * clamp(dot(world_normal, dom_dir) * 0.5 + 0.5, 0.0, 1.0), aniso);
		r_irradiance = l0_vis.rgb * dir_response;
		r_sky_vis = l0_vis.a;
	}
	return true;
}
#else
bool ange_sample_gi_cascade_c0_lobes(vec3 world_pos, vec3 world_normal, bool need_bent, out vec3 r_irradiance, out vec3 r_bent_normal, out float r_sky_vis, out float r_edge_fade, out vec4 r_aperture) {
	r_aperture = vec4(0.0);
	vec4 orig_inv = ange_unified.gi_cascade_origin_inv_step[0];
	// orig_inv.w == 1.0 / spacing, so spacing cancels algebraically (drops UBO load + mul).
	vec3 grid_coord = fma(world_pos - orig_inv.xyz, vec3(orig_inv.w), world_normal * 0.42);

	if (any(lessThan(grid_coord, vec3(1.0))) || any(greaterThan(grid_coord, vec3(31.0, 15.0, 31.0)))) {
		r_irradiance = vec3(0.0);
		r_bent_normal = world_normal;
		r_sky_vis = 1.0;
		r_edge_fade = 0.0;
		return false;
	}

	// grid_coord in [1, 31]x[1, 15]x[1, 31] guarantees max_axis <= 15/16 = 0.9375 < 0.94.
	vec3 norm_dist = abs(fma(grid_coord, vec3(1.0 / 16.0, 1.0 / 8.0, 1.0 / 16.0), vec3(-1.0)));
	float max_axis = max(max(norm_dist.x, norm_dist.y), norm_dist.z);
	r_edge_fade = 1.0 - smoothstep(0.72, 0.94, max_axis);

	// Six cosine-integrated irradiance/sky lobes. Sample inside the receiver's
	// hemisphere so probes across a one-cell wall do not dominate the gather.
	vec4 incoming;
	ange_sample_voxel_lobes(world_pos, world_normal, orig_inv, incoming, r_aperture);
	r_sky_vis = incoming.a;
	r_irradiance = incoming.rgb;
	if (need_bent) {
		vec3 uvw = vec3(grid_coord.x * (1.0 / 32.0), grid_coord.y * (1.0 / 16.0), grid_coord.z * (1.0 / 96.0));
		vec4 l1_aniso = textureLod(sampler3D(gi_direction_l1, SAMPLER_LINEAR_CLAMP), uvw, 0.0);
		vec3 dom_dir = l1_aniso.xyz;
		float len2_d = dot(dom_dir, dom_dir);
		dom_dir = (len2_d > 1e-8) ? (dom_dir * inversesqrt(len2_d)) : vec3(0.0, 1.0, 0.0);
		float aniso = clamp(l1_aniso.w, 0.0, 1.0);
		r_bent_normal = normalize(mix(world_normal, dom_dir, aniso * 0.52));
	} else {
		r_bent_normal = world_normal;
	}
	return true;
}

bool ange_sample_gi_cascade_l01(int cascade, vec3 world_pos, vec3 world_normal, bool need_bent, out vec3 r_irradiance, out vec3 r_bent_normal, out float r_sky_vis, out float r_edge_fade) {
	vec4 orig_inv = ange_unified.gi_cascade_origin_inv_step[cascade];
	// orig_inv.w == 1.0 / spacing, so spacing cancels algebraically (drops UBO load + mul).
	vec3 grid_coord = fma(world_pos - orig_inv.xyz, vec3(orig_inv.w), world_normal * 0.42);

	if (any(lessThan(grid_coord, vec3(1.0))) || any(greaterThan(grid_coord, vec3(31.0, 15.0, 31.0)))) {
		r_irradiance = vec3(0.0);
		r_bent_normal = world_normal;
		r_sky_vis = 1.0;
		r_edge_fade = 0.0;
		return false;
	}

	vec3 norm_dist = abs(fma(grid_coord, vec3(1.0 / 16.0, 1.0 / 8.0, 1.0 / 16.0), vec3(-1.0)));
	float max_axis = max(max(norm_dist.x, norm_dist.y), norm_dist.z);
	r_edge_fade = 1.0 - smoothstep(0.72, 0.94, max_axis);

	// Issue both 3D trilinear fetches back-to-back so Adreno TP overlaps L1 & L0 latency.
	vec3 uvw = vec3(grid_coord.x * (1.0 / 32.0), grid_coord.y * (1.0 / 16.0), (grid_coord.z + float(cascade) * 32.0) * (1.0 / 96.0));
	vec4 l1_aniso = textureLod(sampler3D(gi_direction_l1, SAMPLER_LINEAR_CLAMP), uvw, 0.0);
	vec4 l0_vis = textureLod(sampler3D(gi_irradiance_l0, SAMPLER_LINEAR_CLAMP), uvw, 0.0);

	vec3 dom_dir = l1_aniso.xyz;
	float len2_d = dot(dom_dir, dom_dir);
	dom_dir = (len2_d > 1e-8) ? (dom_dir * inversesqrt(len2_d)) : vec3(0.0, 1.0, 0.0);
	float aniso = clamp(l1_aniso.w, 0.0, 1.0);

	r_bent_normal = need_bent ? normalize(mix(world_normal, dom_dir, aniso * 0.52)) : world_normal;
	float dir_response = mix(1.0, 0.22 + 1.08 * clamp(dot(world_normal, dom_dir) * 0.5 + 0.5, 0.0, 1.0), aniso);
	r_irradiance = l0_vis.rgb * dir_response;
	r_sky_vis = l0_vis.a;
	return true;
}

#ifndef ANGE_FORWARD_WORLD_REFLECTIONS
bool ange_sample_gi_cascade_c1(vec3 world_pos, vec3 world_normal, bool need_bent, out vec3 r_irradiance, out vec3 r_bent_normal, out float r_sky_vis, out float r_edge_fade) {
	vec4 orig_inv = ange_unified.gi_cascade_origin_inv_step[1];
	vec3 grid_coord = fma(world_pos - orig_inv.xyz, vec3(orig_inv.w), world_normal * 0.42);

	if (any(lessThan(grid_coord, vec3(1.0))) || any(greaterThan(grid_coord, vec3(31.0, 15.0, 31.0)))) {
		r_irradiance = vec3(0.0);
		r_bent_normal = world_normal;
		r_sky_vis = 1.0;
		r_edge_fade = 0.0;
		return false;
	}

	vec3 norm_dist = abs(grid_coord * vec3(1.0 / 32.0, 1.0 / 16.0, 1.0 / 32.0) - vec3(0.5)) * 2.0;
	float max_axis = max(max(norm_dist.x, norm_dist.y), norm_dist.z);
	if (max_axis >= 0.94) {
		r_irradiance = vec3(0.0);
		r_bent_normal = world_normal;
		r_sky_vis = 1.0;
		r_edge_fade = 0.0;
		return false;
	}
	r_edge_fade = 1.0 - smoothstep(0.72, 0.94, max_axis);

	vec3 uvw = vec3(grid_coord.x * (1.0 / 32.0), grid_coord.y * (1.0 / 16.0), (grid_coord.z + 32.0) * (1.0 / 96.0));
	vec4 l1_aniso = textureLod(sampler3D(gi_direction_l1, SAMPLER_LINEAR_CLAMP), uvw, 0.0);
	vec4 l0_vis = textureLod(sampler3D(gi_irradiance_l0, SAMPLER_LINEAR_CLAMP), uvw, 0.0);

	vec3 dom_dir = l1_aniso.xyz;
	float len2_d = dot(dom_dir, dom_dir);
	dom_dir = (len2_d > 1e-8) ? (dom_dir * inversesqrt(len2_d)) : vec3(0.0, 1.0, 0.0);
	float aniso = clamp(l1_aniso.w, 0.0, 1.0);

	r_bent_normal = need_bent ? normalize(mix(world_normal, dom_dir, aniso * 0.52)) : world_normal;
	float dir_response = mix(1.0, 0.22 + 1.08 * clamp(dot(world_normal, dom_dir) * 0.5 + 0.5, 0.0, 1.0), aniso);
	r_irradiance = l0_vis.rgb * dir_response;
	r_sky_vis = l0_vis.a;
	return true;
}

bool ange_sample_gi_cascade_c2(vec3 world_pos, vec3 world_normal, bool need_bent, out vec3 r_irradiance, out vec3 r_bent_normal, out float r_sky_vis) {
	vec4 orig_inv = ange_unified.gi_cascade_origin_inv_step[2];
	vec3 grid_coord = fma(world_pos - orig_inv.xyz, vec3(orig_inv.w), world_normal * 0.42);

	if (any(lessThan(grid_coord, vec3(1.0))) || any(greaterThan(grid_coord, vec3(31.0, 15.0, 31.0)))) {
		r_irradiance = vec3(0.0);
		r_bent_normal = world_normal;
		r_sky_vis = 1.0;
		return false;
	}

	vec3 uvw = vec3(grid_coord.x * (1.0 / 32.0), grid_coord.y * (1.0 / 16.0), (grid_coord.z + 64.0) * (1.0 / 96.0));
	vec4 l1_aniso = textureLod(sampler3D(gi_direction_l1, SAMPLER_LINEAR_CLAMP), uvw, 0.0);
	vec4 l0_vis = textureLod(sampler3D(gi_irradiance_l0, SAMPLER_LINEAR_CLAMP), uvw, 0.0);

	vec3 dom_dir = l1_aniso.xyz;
	float len2_d = dot(dom_dir, dom_dir);
	dom_dir = (len2_d > 1e-8) ? (dom_dir * inversesqrt(len2_d)) : vec3(0.0, 1.0, 0.0);
	float aniso = clamp(l1_aniso.w, 0.0, 1.0);

	r_bent_normal = need_bent ? normalize(mix(world_normal, dom_dir, aniso * 0.52)) : world_normal;
	float dir_response = mix(1.0, 0.22 + 1.08 * clamp(dot(world_normal, dom_dir) * 0.5 + 0.5, 0.0, 1.0), aniso);
	r_irradiance = l0_vis.rgb * dir_response;
	r_sky_vis = l0_vis.a;
	return true;
}
#endif
#endif

// Reproject into the source raster. All channels use the same bilinear/depth
// weights, with confidence falling continuously at disocclusions and screen edges.
vec4 ange_sample_screen_gi_bilateral_clip(vec3 world_pos, vec4 clip, out vec4 bent, out float confidence) {
	vec4 neutral = vec4(0.0, 0.0, 0.0, 1.0);
	bent = vec4(0.0, 1.0, 0.0, 1.0);
	confidence = 0.0;
	if (!ange_screen_gi_enabled()) {
		return neutral;
	}
#ifdef ANGE_UNIFIED_FORWARD_SPEC_FLAGS
	float expected = (!sc_camera_perspective() && ange_unified.prev_camera_origin_ortho.w > 0.5) ? dot(ange_unified.prev_view_depth_row, vec4(world_pos, 1.0)) : clip.w;
#else
	float expected = (ange_unified.prev_camera_origin_ortho.w > 0.5) ? dot(ange_unified.prev_view_depth_row, vec4(world_pos, 1.0)) : clip.w;
#endif
	if (clip.w <= 0.0 || expected <= 0.0 || clip.z < 0.0 || clip.z > clip.w) {
		return neutral;
	}
	vec2 uv = clip.xy / clip.w * 0.5 + 0.5;
	vec2 edge = min(uv, 1.0 - uv);
	if (min(edge.x, edge.y) <= 0.0) {
		return neutral;
	}
	vec2 fsize = ange_unified.gi_cascade_scroll_offset[1].xy;
	vec2 inv_fsize = vec2(ange_unified.gi_cascade_scroll_offset[1].z, ange_unified.gi_cascade_scroll_offset[2].x);
	vec2 pos = uv * fsize - 0.5;
	ivec2 base = ivec2(floor(pos));
	bool ao_only = ange_lighting_disabled(ANGE_NO_SCREEN_BOUNCE | ANGE_NO_SCREEN_BENT);
	bool need_screen_bent = !ange_lighting_disabled(ANGE_NO_SCREEN_BENT);
	// Fetch the same clamped 2x2 footprint as four texelFetch calls; the address
	// is between texel centers so hardware subtexel rounding cannot select the next block.
	vec4 depths = textureGather(sampler2D(gi_screen_linear_depth, SAMPLER_NEAREST_CLAMP),
			(vec2(base) + 1.0) * inv_fsize, 0)
						  .wzxy;
	// Issue the fast-path bilinear half-res fetches alongside the depth gather so
	// flat-depth pixels (>95%) pay one TP round-trip instead of two; on the rare
	// bilateral slow path the same 2x2 texels stay warm in L1.
	vec4 sig_fast = textureLod(sampler2D(gi_screen_short_range, SAMPLER_LINEAR_CLAMP), uv, 0.0);
	vec4 bn_fast = need_screen_bent ? textureLod(sampler2D(gi_screen_bent_normal, SAMPLER_LINEAR_CLAMP), uv, 0.0) : vec4(0.0);
	vec4 dz_abs = abs(depths - expected);
	float edge_conf = smoothstep(0.0, 2.0, min(edge.x * fsize.x, edge.y * fsize.y));

	// Fast path: when all 4 depth taps are within the 1% flat tolerance, all depth weights
	// equal 1.0 and total == 1.0, so hardware bilinear filtering is mathematically exact
	// (2 textureLod fetches instead of 8 texelFetch + manual weighted sum).
	if (all(lessThanEqual(dz_abs, vec4(0.01 * expected)))) {
		vec4 gi_val = ao_only ? vec4(0.0, 0.0, 0.0, sig_fast.r) : sig_fast;
		if (need_screen_bent) {
			float blen2 = dot(bn_fast.xyz, bn_fast.xyz);
			if (blen2 < 1e-10) {
				return neutral;
			}
			confidence = edge_conf;
			bent = vec4(bn_fast.xyz * inversesqrt(blen2), mix(1.0, bn_fast.w, confidence));
		} else {
			confidence = edge_conf;
		}
		return mix(neutral, gi_val, confidence);
	}

	float inv_exp = 1.0 / max(expected, 1e-5);
	vec2 f = fract(pos);
	vec4 weights = vec4(1.0 - f.x, f.x, 1.0 - f.x, f.x) * vec4(vec2(1.0 - f.y), vec2(f.y));
	weights *= 1.0 - smoothstep(vec4(0.01), vec4(0.04), dz_abs * inv_exp);
	float total = ((weights.x + weights.y) + weights.z) + weights.w;
	if (total < 1e-5) {
		return neutral;
	}
#if !defined(ANGE_FORWARD_WORLD_REFLECTIONS) && !defined(UBERSHADER)
	// Exact 2-row hardware bilinear collapse: halves 8 texelFetch (4 BBs) to 4 overlapped
	// textureLod (0 BBs). CLAMP_TO_EDGE matches clamp(q, 0, size-1) and sources are finite.
	float wy0 = weights.x + weights.y;
	float wy1 = weights.z + weights.w;
	vec2 fbase = vec2(base) + vec2(0.5);
	vec2 uv0 = (fbase + vec2(wy0 > 0.0 ? weights.y / wy0 : 0.0, 0.0)) * inv_fsize;
	vec2 uv1 = (fbase + vec2(wy1 > 0.0 ? weights.w / wy1 : 0.0, 1.0)) * inv_fsize;
	vec4 s0 = textureLod(sampler2D(gi_screen_short_range, SAMPLER_LINEAR_CLAMP), uv0, 0.0);
	vec4 s1 = textureLod(sampler2D(gi_screen_short_range, SAMPLER_LINEAR_CLAMP), uv1, 0.0);
	vec4 b0 = need_screen_bent ? textureLod(sampler2D(gi_screen_bent_normal, SAMPLER_LINEAR_CLAMP), uv0, 0.0) : vec4(0.0);
	vec4 b1 = need_screen_bent ? textureLod(sampler2D(gi_screen_bent_normal, SAMPLER_LINEAR_CLAMP), uv1, 0.0) : vec4(0.0);
	vec4 gi_sum = s0 * wy0 + s1 * wy1;
	vec4 bent_sum = b0 * wy0 + b1 * wy1;
	if (ao_only) {
		gi_sum = vec4(0.0, 0.0, 0.0, gi_sum.r);
	}
#else
	// Guarded 2-row bilinear collapse: keeps only 1 row live at a time and skips empty rows.
	float wy0 = weights.x + weights.y;
	float wy1 = weights.z + weights.w;
	vec2 fbase = vec2(base) + vec2(0.5);
	vec4 gi_sum = vec4(0.0), bent_sum = vec4(0.0);
	if (wy0 > 0.0) {
		vec2 uv0 = (fbase + vec2(weights.y / wy0, 0.0)) * inv_fsize;
		gi_sum = textureLod(sampler2D(gi_screen_short_range, SAMPLER_LINEAR_CLAMP), uv0, 0.0) * wy0;
		if (need_screen_bent) {
			bent_sum = textureLod(sampler2D(gi_screen_bent_normal, SAMPLER_LINEAR_CLAMP), uv0, 0.0) * wy0;
		}
	}
	if (wy1 > 0.0) {
		vec2 uv1 = (fbase + vec2(weights.w / wy1, 1.0)) * inv_fsize;
		gi_sum += textureLod(sampler2D(gi_screen_short_range, SAMPLER_LINEAR_CLAMP), uv1, 0.0) * wy1;
		if (need_screen_bent) {
			bent_sum += textureLod(sampler2D(gi_screen_bent_normal, SAMPLER_LINEAR_CLAMP), uv1, 0.0) * wy1;
		}
	}
	if (ao_only) {
		gi_sum = vec4(0.0, 0.0, 0.0, gi_sum.r);
	}
#endif
	float blen2 = need_screen_bent ? dot(bent_sum.xyz, bent_sum.xyz) : 1.0;
	if (need_screen_bent && blen2 < 1e-10) {
		return neutral;
	}
	float inv_total = 1.0 / total;
	confidence = smoothstep(0.0, 0.5, total) * edge_conf;
	if (need_screen_bent) {
		bent = vec4(bent_sum.xyz * inversesqrt(blen2), mix(1.0, bent_sum.w * inv_total, confidence));
	}
	return mix(neutral, gi_sum * inv_total, confidence);
}

vec4 ange_sample_screen_gi_bilateral(vec3 world_pos, out vec4 bent, out float confidence) {
	if (!ange_screen_gi_enabled()) {
		bent = vec4(0.0, 1.0, 0.0, 1.0);
		confidence = 0.0;
		return vec4(0.0, 0.0, 0.0, 1.0);
	}
	return ange_sample_screen_gi_bilateral_clip(world_pos, ange_unified.prev_view_proj * vec4(world_pos, 1.0), bent, confidence);
}

void ange_evaluate_hybrid_gi_clip(
		vec3 world_pos,
		bool have_prev_clip,
		vec4 prev_clip_pos,
		vec3 world_normal,
		float material_ao,
		float capsule_ao,
		vec3 surface_albedo,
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
	if (!sc_main_camera_world_gi() && !ange_world_gi_enabled()) {
		r_diffuse_gi_irradiance = screen_bounce;
		if (!sc_skip_gi_cascade0() && ange_voxel_lobe_c0_enabled()) {
			vec3 origin = ange_unified.gi_cascade_origin_inv_step[0].xyz;
			vec3 cell = world_pos - origin;
			if (all(greaterThanEqual(cell, vec3(1.0))) && all(lessThan(cell, vec3(31.0, 15.0, 31.0)))) {
				vec4 incoming, aperture;
				ange_sample_voxel_lobes(world_pos, world_normal, ange_unified.gi_cascade_origin_inv_step[0], incoming, aperture);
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

	if (!sc_skip_gi_all_cascades()) {
#ifdef UBERSHADER
#ifdef GL_EXT_control_flow_attributes
		[[dont_unroll]]
#endif
		for (int c = sc_skip_gi_cascade0() ? 1 : 0; c < 3; c++) {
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
				if (!sc_skip_gi_cascade0() && c == 0 && ange_voxel_lobe_c0_enabled()) {
					// The local cosine integral includes radiance only on hit directions.
					// Keep escaped directions available to the material's reflection source.
					r_rough_surface = vec4(c_irr, clamp(1.0 - aperture.a, 0.0, 1.0)) * c_fade;
					if (!sc_scene_use_ambient_cubemap()) {
						// The flat ambient boundary also includes rays below the horizon.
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
#else
#ifndef ANGE_FORWARD_WORLD_REFLECTIONS
		if (sc_skip_gi_cascade0()) {
			// Mid/far chunks outside Cascade 0: literal C1 then C2 removes the runtime loop
			// back-edge, eliminates LDC.U indirect UBO loads, and omits dead C2 edge fade.
			vec3 c1_irr;
			vec3 c1_bn;
			float c1_vis;
			float c1_fade;
			if (ange_sample_gi_cascade_c1(world_pos, world_normal, need_bent, c1_irr, c1_bn, c1_vis, c1_fade)) {
				if (ange_lighting_disabled(ANGE_NO_VOXEL_VISIBILITY)) {
					c1_vis = 1.0;
				}
				world_irr = c1_irr;
				bent_n = c1_bn;
				sky_vis = c1_vis;
				first_fade = c1_fade;
				hit = true;
			}
			if (!hit || first_fade < 0.99) {
				vec3 c2_irr;
				vec3 c2_bn;
				float c2_vis;
				if (ange_sample_gi_cascade_c2(world_pos, world_normal, need_bent, c2_irr, c2_bn, c2_vis)) {
					if (!hit) {
						if (ange_lighting_disabled(ANGE_NO_VOXEL_VISIBILITY)) {
							c2_vis = 1.0;
						}
						world_irr = c2_irr;
						bent_n = c2_bn;
						sky_vis = c2_vis;
						hit = true;
					} else {
						world_irr = mix(c2_irr, world_irr, first_fade);
						if (need_bent) {
							bent_n = normalize(mix(c2_bn, bent_n, first_fade));
						}
						sky_vis = mix(c2_vis, sky_vis, first_fade);
					}
				}
			}
		} else
#endif
		{
			int c_start = sc_skip_gi_cascade0() ? 1 : 0;
			// Peel Cascade 0 voxel lobes outside the C1/C2 L0+L1 loop (excluded only from
			// UBERSHADER): removes voxel-lobe/aperture/rough_surface state from the loop body
			// and skips the C1/C2 loop completely on Cascade 0 interior pixels.
			if (!sc_skip_gi_cascade0() && ange_voxel_lobe_c0_enabled()) {
				c_start = 1;
				vec3 c_irr;
				vec3 c_bn;
				float c_vis;
				float c_fade;
				vec4 aperture;
				if (ange_sample_gi_cascade_c0_lobes(world_pos, world_normal, need_bent, c_irr, c_bn, c_vis, c_fade, aperture)) {
					// The local cosine integral includes radiance only on hit directions.
					// Keep escaped directions available to the material's reflection source.
					r_rough_surface = vec4(c_irr, clamp(1.0 - aperture.a, 0.0, 1.0)) * c_fade;
					if (!sc_scene_use_ambient_cubemap()) {
						// The flat ambient boundary also includes rays below the horizon.
						c_irr += aperture.rgb;
					}
					r_aperture = vec4(aperture.rgb * min(1.0, screen_sky / max(aperture.a, 1e-5)), 1.0);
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
						c_start = 3;
					}
				}
			}
#ifdef GL_EXT_control_flow_attributes
			[[dont_unroll]]
#endif
			for (int c = c_start; c < 3; c++) {
				vec3 c_irr;
				vec3 c_bn;
				float c_vis;
				float c_fade;
				if (!ange_sample_gi_cascade_l01(c, world_pos, world_normal, need_bent, c_irr, c_bn, c_vis, c_fade)) {
					if (hit) {
						break;
					}
					continue;
				}
				if (!hit) {
					if (ange_lighting_disabled(ANGE_NO_VOXEL_VISIBILITY)) {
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
#endif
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
		vec3 world_pos,
		vec3 world_normal,
		float material_ao,
		float capsule_ao,
		vec3 surface_albedo,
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
		vec3 world_pos,
		vec3 world_normal,
		float material_ao,
		float capsule_ao,
		vec3 surface_albedo,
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
vec3 ange_sky_irradiance(vec3 native_ambient, float sky_visibility, vec4 aperture) {
	vec3 directional = mix(native_ambient * sky_visibility, aperture.rgb, aperture.a);
	return 0.04 * native_ambient + 0.96 * directional;
}
