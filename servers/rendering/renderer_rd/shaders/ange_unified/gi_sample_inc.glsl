// Zero-Bake Real-Time Hybrid GI + Multi-Bounce Colored AO + Bent-Normal Specular Occlusion + Kulla-Conty GGX

// Activision Multi-Bounce Colored Ambient Occlusion (Jimenez et al., SIGGRAPH 2016):
// Prevents muddy grey/black creases by simulating warm inter-reflection tinted by surface Albedo.
vec3 ange_multi_bounce_ao(float visibility, vec3 surface_albedo) {
	vec3 a = 2.0404 * surface_albedo - 0.3324;
	vec3 b = -4.7951 * surface_albedo + 0.6417;
	vec3 c = 2.7552 * surface_albedo + 0.6903;
	float x = clamp(visibility, 0.0, 1.0);
	return max(vec3(x), ((x * a + b) * x + c) * x);
}

// Lagarde / Ground-Truth Specular Occlusion with Bent-Normal Cone Alignment:
float ange_compute_specular_occlusion(float ndotv, float ao, float roughness, vec3 world_reflect, vec3 world_bent_normal, float sky_vis, float strength) {
	float base_so = clamp(pow(ndotv + ao, exp2(-16.0 * roughness - 1.0)) - 1.0 + ao, 0.0, 1.0);
	float cone_align = clamp(dot(world_reflect, world_bent_normal) * 0.5 + 0.5, 0.25, 1.0);
	float indoor_sky_gate = mix(1.0, mix(0.35, 1.0, sky_vis) * cone_align, clamp(strength, 0.0, 1.0));
	return clamp(base_so * indoor_sky_gate, 0.05, 1.0);
}

// Kulla-Conty Multi-Scattering GGX Energy Compensation Factor:
vec3 ange_kulla_conty_multiscatter(texture2D kc_lut, sampler lin_clamp, float ndotv, float ndotl, float roughness, vec3 f0) {
	vec2 e_v = textureLod(sampler2D(kc_lut, lin_clamp), vec2(clamp(ndotv, 0.01, 0.99), clamp(roughness, 0.01, 0.99)), 0.0).rg;
	float e_l = textureLod(sampler2D(kc_lut, lin_clamp), vec2(clamp(ndotl, 0.01, 0.99), clamp(roughness, 0.01, 0.99)), 0.0).r;
	float e_avg = max(e_v.g, 0.02);
	float f_ms = ((1.0 - e_v.r) * (1.0 - e_l)) / max(3.14159265 * (1.0 - e_avg), 1e-4);
	vec3 f_avg = f0 + (vec3(1.0) - f0) * (1.0 / 21.0);
	vec3 f_add = (f_avg * f_avg * e_avg) / max(vec3(1.0) - f_avg * (1.0 - e_avg), vec3(1e-4));
	return f_add * f_ms;
}

bool ange_sample_gi_cascade(int cascade, vec3 world_pos, vec3 world_normal, out vec3 r_irradiance, out vec3 r_bent_normal, out float r_sky_vis, out float r_edge_fade) {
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

	vec3 norm_dist = abs(grid_coord / vec3(32.0, 16.0, 32.0) - vec3(0.5)) * 2.0;
	float max_axis = max(max(norm_dist.x, norm_dist.y), norm_dist.z);
	r_edge_fade = 1.0 - smoothstep(0.72, 0.94, max_axis);

	vec3 uvw = vec3(grid_coord.x / 32.0, grid_coord.y / 16.0, (grid_coord.z + float(cascade) * 32.0) / 96.0);
	vec4 l0_vis = textureLod(sampler3D(gi_irradiance_l0, SAMPLER_LINEAR_CLAMP), uvw, 0.0);
	vec4 l1_aniso = textureLod(sampler3D(gi_direction_l1, SAMPLER_LINEAR_CLAMP), uvw, 0.0);

	vec3 dom_dir = l1_aniso.xyz;
	float len_d = length(dom_dir);
	dom_dir = (len_d > 1e-4) ? (dom_dir / len_d) : vec3(0.0, 1.0, 0.0);
	float aniso = clamp(l1_aniso.w, 0.0, 1.0);

	float dir_response = mix(1.0, 0.52 + 0.78 * clamp(dot(world_normal, dom_dir) * 0.5 + 0.5, 0.0, 1.0), aniso);
	r_irradiance = l0_vis.rgb * dir_response;
	r_bent_normal = normalize(mix(world_normal, dom_dir, aniso * 0.52));
	r_sky_vis = l0_vis.a;
	return true;
}

// Reprojected & Depth-Guided Bilateral Upsample of Quarter-Res Screen-Space GI + GTAO:
// Eliminates foreground silhouette dark halos and camera-motion disocclusion lag!
vec4 ange_sample_screen_gi_bilateral(vec3 world_pos) {
	if (ange_unified.gi_params0.z <= 0.001 || ange_unified.gi_sky_ambient_ground.w <= 0.5) {
		return vec4(0.0, 0.0, 0.0, 1.0);
	}
	vec4 pclip = ange_unified.prev_view_proj * vec4(world_pos, 1.0);
	if (pclip.w <= 0.05) {
		return vec4(0.0, 0.0, 0.0, 1.0);
	}
	vec2 prev_uv = (pclip.xy / pclip.w) * 0.5 + 0.5;
	if (any(lessThan(prev_uv, vec2(0.004))) || any(greaterThan(prev_uv, vec2(0.996)))) {
		return vec4(0.0, 0.0, 0.0, 1.0);
	}
	float exp_ndc_z = max(pclip.z / pclip.w, 1e-6);

	vec2 qsize = vec2(textureSize(sampler2D(gi_screen_short_range, SAMPLER_NEAREST_CLAMP), 0));
	vec2 inv_qsize = 1.0 / max(qsize, vec2(1.0));
	vec2 center_tc = floor(prev_uv * qsize);

	// 3x3 Gaussian-Tent Depth-Guided Bilateral Filter (completely dissolves quarter-res 2x2 Bayer phase with sharp edges!):
	const float kTentW[3] = float[3](0.25, 0.50, 0.25);
	vec4 accum = vec4(0.0);
	float w_sum = 0.0;
	for (int dy = -1; dy <= 1; dy++) {
		float wy = kTentW[dy + 1];
		for (int dx = -1; dx <= 1; dx++) {
			vec2 suv = clamp((center_tc + vec2(float(dx), float(dy)) + vec2(0.5)) * inv_qsize, vec2(0.002), vec2(0.998));
			float bw = kTentW[dx + 1] * wy;
			float tap_ndc_z = textureLod(sampler2D(prev_depth_pyramid, SAMPLER_NEAREST_CLAMP), suv, 0.0).r;
			if (tap_ndc_z > 1e-6) {
				float rel_err = abs(tap_ndc_z - exp_ndc_z) / max(max(tap_ndc_z, exp_ndc_z), 1e-5);
				float dw = exp(-rel_err * 22.0) * step(rel_err, 0.12);
				float w = bw * dw;
				if (w > 1e-4) {
					accum += textureLod(sampler2D(gi_screen_short_range, SAMPLER_NEAREST_CLAMP), suv, 0.0) * w;
					w_sum += w;
				}
			}
		}
	}
	if (w_sum <= 1e-4) {
		return vec4(0.0, 0.0, 0.0, 1.0);
	}
	return accum / w_sum;
}

void ange_evaluate_hybrid_gi(
		vec3 world_pos,
		vec3 world_normal,
		vec2 screen_uv,
		float material_ao,
		float capsule_ao,
		vec3 surface_albedo,
		out vec3 r_diffuse_gi_irradiance,
		out vec3 r_world_bent_normal,
		out float r_sky_visibility,
		out float r_combined_scalar_ao) {
	vec4 sr = ange_sample_screen_gi_bilateral(world_pos);
	vec3 screen_bounce = sr.rgb;
	float screen_ao = sr.a;

	r_combined_scalar_ao = clamp(material_ao * screen_ao * capsule_ao, 0.04, 1.0);
	vec3 colored_ao = mix(vec3(r_combined_scalar_ao), ange_multi_bounce_ao(r_combined_scalar_ao, surface_albedo), ange_unified.gi_params0.y);

	if (ange_unified.gi_sky_ambient_top.w <= 0.5) {
		float hemi = world_normal.y * 0.5 + 0.5;
		vec3 fallback_irr = mix(ange_unified.gi_sky_ambient_ground.rgb, ange_unified.gi_sky_ambient_top.rgb, hemi);
		r_diffuse_gi_irradiance = (fallback_irr + screen_bounce) * colored_ao;
		r_world_bent_normal = world_normal;
		r_sky_visibility = 1.0;
		return;
	}

	vec3 world_irr = vec3(0.0);
	vec3 bent_n = world_normal;
	float sky_vis = 1.0;
	bool hit = false;

	for (int c = 0; c < 3; c++) {
		vec3 c_irr;
		vec3 c_bn;
		float c_vis;
		float c_fade;
		if (ange_sample_gi_cascade(c, world_pos, world_normal, c_irr, c_bn, c_vis, c_fade)) {
			world_irr = c_irr;
			bent_n = c_bn;
			sky_vis = c_vis;
			hit = true;
			if (c_fade < 0.99 && (c + 1) < 3) {
				vec3 n_irr;
				vec3 n_bn;
				float n_vis;
				float n_fade;
				if (ange_sample_gi_cascade(c + 1, world_pos, world_normal, n_irr, n_bn, n_vis, n_fade)) {
					world_irr = mix(n_irr, c_irr, c_fade);
					bent_n = normalize(mix(n_bn, c_bn, c_fade));
					sky_vis = mix(n_vis, c_vis, c_fade);
				}
			}
			break;
		}
	}

	if (!hit) {
		float hemi = world_normal.y * 0.5 + 0.5;
		world_irr = mix(ange_unified.gi_sky_ambient_ground.rgb, ange_unified.gi_sky_ambient_top.rgb, hemi);
	}

	r_diffuse_gi_irradiance = (world_irr * ange_unified.gi_params0.x + screen_bounce) * colored_ao;
	r_world_bent_normal = bent_n;
	r_sky_visibility = sky_vis;
}
