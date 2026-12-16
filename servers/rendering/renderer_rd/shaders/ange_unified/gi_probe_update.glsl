#[compute]

#version 450

#VERSION_DEFINES

layout(local_size_x = 4, local_size_y = 4, local_size_z = 4) in;

layout(rgba16f, set = 0, binding = 0) uniform restrict writeonly image3D dst_irradiance_l0;
layout(rgba8_snorm, set = 0, binding = 1) uniform restrict writeonly image3D dst_direction_l1;

layout(set = 0, binding = 2) uniform sampler3D prev_irradiance_l0;
layout(set = 0, binding = 3) uniform sampler2D rsm_flux_tex;
layout(set = 0, binding = 4) uniform sampler2D rsm_normal_tex;
layout(set = 0, binding = 5) uniform sampler2D rsm_depth_tex;
layout(set = 0, binding = 6) uniform sampler2D prev_scene_color_tex;
layout(set = 0, binding = 7) uniform sampler2D prev_scene_depth_tex;

layout(set = 0, binding = 8, std140) uniform GiUpdateParams {
	mat4 rsm_world_to_uv;
	mat4 rsm_uv_to_world;
	mat4 prev_view_proj;
	mat4 prev_inv_view_proj;
	vec4 cascade_origin_step[3]; // xyz = world min corner, w = probe spacing
	vec4 prev_cascade_origin_inv_step[3]; // xyz = prev world min corner, w = 1 / spacing
	vec4 sun_dir_and_rsm_valid; // xyz = sun dir toward light, w = rsm_valid (1/0)
	vec4 sun_color_and_hysteresis; // rgb = sun illuminance, w = temporal hysteresis
	vec4 sky_top_and_prev_valid; // rgb = sky zenith irradiance, w = prev_screen_valid (1/0)
	vec4 sky_ground; // rgb = ground bounce base
	ivec4 slice_update_range; // x = z_slice_begin, y = z_slice_end, z = full_refresh, w = perspective_view_z_check
}
params;

float gi_hash13(vec3 p3) {
	p3 = fract(p3 * 0.1031);
	p3 += dot(p3, p3.zyx + 31.32);
	return fract((p3.x + p3.y) * p3.z);
}

// Precomputed (cos(2*pi*v_i), sin(2*pi*v_i)) for Van der Corput base-2 sequence i = 0..15.
const vec2 kVdcDir16[16] = vec2[16](
		vec2(1.0000000, 0.0000000), vec2(-1.0000000, 0.0000000),
		vec2(0.0000000, 1.0000000), vec2(0.0000000, -1.0000000),
		vec2(0.7071068, 0.7071068), vec2(-0.7071068, -0.7071068),
		vec2(-0.7071068, 0.7071068), vec2(0.7071068, -0.7071068),
		vec2(0.9238795, 0.3826834), vec2(-0.9238795, -0.3826834),
		vec2(-0.3826834, 0.9238795), vec2(0.3826834, -0.9238795),
		vec2(0.3826834, 0.9238795), vec2(-0.3826834, -0.9238795),
		vec2(-0.9238795, 0.3826834), vec2(0.9238795, -0.3826834));

vec3 sample_prev_world_gi(vec3 world_p, int cascade) {
	vec3 rel = (world_p - params.prev_cascade_origin_inv_step[cascade].xyz) * params.prev_cascade_origin_inv_step[cascade].w;
	if (any(lessThan(rel, vec3(0.5))) || any(greaterThan(rel, vec3(31.5, 15.5, 31.5)))) {
		return vec3(0.0);
	}
	vec3 uvw = vec3(rel.x * (1.0 / 32.0), rel.y * (1.0 / 16.0), (rel.z + float(cascade) * 32.0) * (1.0 / 96.0));
	return textureLod(prev_irradiance_l0, uvw, 0.0).rgb;
}

void main() {
	ivec3 gid = ivec3(gl_GlobalInvocationID.xyz);
	gid.z += params.slice_update_range.x;
	if (gid.x >= 32 || gid.y >= 16 || gid.z >= params.slice_update_range.y || gid.z >= 96) {
		return;
	}

	int cascade = gid.z >> 5;
	int local_z = gid.z & 31;
	vec4 orig_step = params.cascade_origin_step[cascade];
	float spacing = orig_step.w;
	float inv_spacing = 1.0 / spacing;
	vec3 probe_pos = orig_step.xyz + (vec3(float(gid.x), float(gid.y), float(local_z)) + vec3(0.5)) * spacing;

	float rot = gi_hash13(floor(probe_pos * inv_spacing) + float(cascade));

	float sky_visibility = 1.0;
	vec3 accum_irradiance = vec3(0.0);
	vec3 accum_dir = vec3(0.0, 0.35, 0.0);

	// 1. Gather multi-bounce sunlit surfels & sky enclosure from the Directional RSM (64m x 64m):
	if (params.sun_dir_and_rsm_valid.w > 0.5) {
		// Directional RSM projection is strictly orthographic (w == 1.0).
		vec2 probe_rsm_uv = (params.rsm_world_to_uv * vec4(probe_pos, 1.0)).xy;

		// Multi-point overhead roof/tower/cliff sky enclosure check (batch all 5 RSM depth reads for TP overlap):
		if (all(greaterThan(probe_rsm_uv, vec2(0.02))) && all(lessThan(probe_rsm_uv, vec2(0.98)))) {
			const vec2 kOccOfs[5] = vec2[5](vec2(0.0), vec2(0.015, 0.0), vec2(-0.015, 0.0), vec2(0.0, 0.015), vec2(0.0, -0.015));
			vec2 ouv0 = clamp(probe_rsm_uv + kOccOfs[0], vec2(0.01), vec2(0.99));
			vec2 ouv1 = clamp(probe_rsm_uv + kOccOfs[1], vec2(0.01), vec2(0.99));
			vec2 ouv2 = clamp(probe_rsm_uv + kOccOfs[2], vec2(0.01), vec2(0.99));
			vec2 ouv3 = clamp(probe_rsm_uv + kOccOfs[3], vec2(0.01), vec2(0.99));
			vec2 ouv4 = clamp(probe_rsm_uv + kOccOfs[4], vec2(0.01), vec2(0.99));
			float cd[5];
			cd[0] = textureLod(rsm_depth_tex, ouv0, 0.0).r;
			cd[1] = textureLod(rsm_depth_tex, ouv1, 0.0).r;
			cd[2] = textureLod(rsm_depth_tex, ouv2, 0.0).r;
			cd[3] = textureLod(rsm_depth_tex, ouv3, 0.0).r;
			cd[4] = textureLod(rsm_depth_tex, ouv4, 0.0).r;
			vec2 ouvs[5] = vec2[5](ouv0, ouv1, ouv2, ouv3, ouv4);
			vec4 rsm_y_row = vec4(params.rsm_uv_to_world[0][1], params.rsm_uv_to_world[1][1], params.rsm_uv_to_world[2][1], params.rsm_uv_to_world[3][1]);
			float occ_acc = 0.0;
			float height_thresh = spacing * 0.45;
			for (int k = 0; k < 5; k++) {
				float caster_d = cd[k];
				if (caster_d > 1e-5) {
					vec4 clip_c = vec4(ouvs[k] * 2.0 - 1.0, caster_d, 1.0);
					float caster_y = dot(rsm_y_row, clip_c);
					float height_above = caster_y - probe_pos.y;
					if (height_above > height_thresh) {
						occ_acc += clamp(1.0 - exp2(height_above * (-0.18 * 1.44269504089)), 0.0, 1.0);
					}
				}
			}
			sky_visibility = clamp(1.0 - occ_acc * 0.22, 0.04, 1.0);
		}

		// AABB guard: skip the entire 16-tap RSM loop when probe search disk cannot intersect [0.01, 0.99]^2.
		float search_uv_rad = clamp(spacing * 0.045 + 0.065, 0.06, 0.34);
		if (all(greaterThan(probe_rsm_uv, vec2(0.01 - search_uv_rad))) && all(lessThan(probe_rsm_uv, vec2(0.99 + search_uv_rad)))) {
			float rot_ang = (rot * 0.618034) * 6.2831853;
			float rc = cos(rot_ang);
			float rs = sin(rot_ang);
			float sp2 = spacing * spacing;
			float sp2_045 = sp2 * 0.45;
			float sp2_085 = sp2 * 0.85;
			float search_r_m = search_uv_rad * 64.0;
			float ff_scale = (search_r_m * search_r_m) * (1.0 / 16.0);
			// Hoist orthographic rsm_uv_to_world * 2D rotation and UV step vectors out of the 16-tap loop.
			vec2 rsm_rx = vec2(rc, rs) * search_uv_rad;
			vec2 rsm_ry = vec2(-rs, rc) * search_uv_rad;
			vec3 rsm_c0 = params.rsm_uv_to_world[0].xyz * (2.0 * search_uv_rad);
			vec3 rsm_c1 = params.rsm_uv_to_world[1].xyz * (2.0 * search_uv_rad);
			vec3 rot_u = rsm_c0 * rc + rsm_c1 * rs;
			vec3 rot_v = -rsm_c0 * rs + rsm_c1 * rc;
			vec3 rsm_cz = params.rsm_uv_to_world[2].xyz;
			vec3 base_to_probe = probe_pos - (params.rsm_uv_to_world * vec4(probe_rsm_uv * 2.0 - 1.0, 0.0, 1.0)).xyz;
			vec3 rsm_bounce = vec3(0.0);
			// Batch 16 RSM depth reads in 4 branchless groups of 4 to guarantee TP overlap on Adreno.
			for (uint s_base = 0u; s_base < 16u; s_base += 4u) {
				vec2 b0 = kVdcDir16[s_base] * sqrt(fract(float(s_base) * (1.0 / 16.0) + rot));
				vec2 b1 = kVdcDir16[s_base + 1u] * sqrt(fract(float(s_base + 1u) * (1.0 / 16.0) + rot));
				vec2 b2 = kVdcDir16[s_base + 2u] * sqrt(fract(float(s_base + 2u) * (1.0 / 16.0) + rot));
				vec2 b3 = kVdcDir16[s_base + 3u] * sqrt(fract(float(s_base + 3u) * (1.0 / 16.0) + rot));
				vec2 suv0 = probe_rsm_uv + rsm_rx * b0.x + rsm_ry * b0.y;
				vec2 suv1 = probe_rsm_uv + rsm_rx * b1.x + rsm_ry * b1.y;
				vec2 suv2 = probe_rsm_uv + rsm_rx * b2.x + rsm_ry * b2.y;
				vec2 suv3 = probe_rsm_uv + rsm_rx * b3.x + rsm_ry * b3.y;
				vec4 sd4 = vec4(
						textureLod(rsm_depth_tex, suv0, 0.0).r,
						textureLod(rsm_depth_tex, suv1, 0.0).r,
						textureLod(rsm_depth_tex, suv2, 0.0).r,
						textureLod(rsm_depth_tex, suv3, 0.0).r);
				bvec4 ok4 = bvec4(
						sd4.x > 1e-5 && all(greaterThan(suv0, vec2(0.01))) && all(lessThan(suv0, vec2(0.99))),
						sd4.y > 1e-5 && all(greaterThan(suv1, vec2(0.01))) && all(lessThan(suv1, vec2(0.99))),
						sd4.z > 1e-5 && all(greaterThan(suv2, vec2(0.01))) && all(lessThan(suv2, vec2(0.99))),
						sd4.w > 1e-5 && all(greaterThan(suv3, vec2(0.01))) && all(lessThan(suv3, vec2(0.99))));
				if (!any(ok4)) {
					continue;
				}
				vec2 bs[4] = vec2[4](b0, b1, b2, b3);
				vec2 suvs[4] = vec2[4](suv0, suv1, suv2, suv3);
				for (uint j = 0u; j < 4u; j++) {
					if (!ok4[j]) {
						continue;
					}
					float sd = sd4[j];
					vec2 b_scaled = bs[j];
					vec2 suv = suvs[j];
					vec3 to_probe = base_to_probe - rot_u * b_scaled.x - rot_v * b_scaled.y - rsm_cz * sd;
					vec3 raw_n = textureLod(rsm_normal_tex, suv, 0.0).xyz * 2.0 - 1.0;
					float raw_emit_unnorm = dot(raw_n, to_probe);
					if (raw_emit_unnorm > 0.0) {
						float nlen2 = max(dot(raw_n, raw_n), 1e-10);
						float dist2 = dot(to_probe, to_probe) + sp2_045;
						if (raw_emit_unnorm * raw_emit_unnorm > 0.0004 * nlen2 * max(dist2, 1e-8)) {
							vec3 surfel_normal = raw_n * inversesqrt(nlen2);
							float inv_dist = inversesqrt(max(dist2, 1e-8));
							vec3 dir_from_surfel = to_probe * inv_dist;
							float cos_emit = dot(surfel_normal, dir_from_surfel);
							vec3 surfel_pos = probe_pos - to_probe;
							// Issue rsm_flux_tex and prev_irradiance_l0 back-to-back for TP overlap.
							vec3 surfel_albedo = textureLod(rsm_flux_tex, suv, 0.0).rgb;
							vec3 multi_bounce = sample_prev_world_gi(surfel_pos + surfel_normal * (spacing * 0.5), cascade);
							float ndotl = max(dot(surfel_normal, params.sun_dir_and_rsm_valid.xyz), 0.0);
							float albedo_sat = max(max(surfel_albedo.r, surfel_albedo.g), surfel_albedo.b) - min(min(surfel_albedo.r, surfel_albedo.g), surfel_albedo.b);
							float color_gain = mix(0.38, 1.45, clamp(albedo_sat * 1.45, 0.0, 1.0));
							vec3 surfel_radiance = surfel_albedo * color_gain * (params.sun_color_and_hysteresis.rgb * ndotl + multi_bounce * 0.18) * (1.0 / 3.14159265);
							// Strictly energy-conserving hemispherical form factor (16 * 0.022 = 0.352 <= 0.36):
							float form_factor = min((cos_emit * ff_scale) / max(dist2, sp2_085), 0.022);
							vec3 contrib = surfel_radiance * form_factor;
							rsm_bounce += contrib;
							// Incident light arrives FROM surfel (-dir_from_surfel points toward bright surfel):
							accum_dir += (-dir_from_surfel) * dot(contrib, vec3(0.2126, 0.7152, 0.0722));
						}
					}
				}
			}
			accum_irradiance += rsm_bounce;
		}
	}

	// 2. Gather Local Colored & Lit Screen Surfels in Near Cascade (handles roofed alcoves & local lights without cross-zone wash!):
	if (params.sky_top_and_prev_valid.w > 0.01 && cascade == 0) {
		float lum_mult = params.sky_top_and_prev_valid.w;
		vec4 pclip = params.prev_view_proj * vec4(probe_pos, 1.0);
		if (pclip.w > 0.15) {
			vec2 center_uv = (pclip.xy / pclip.w) * 0.5 + 0.5;
			if (all(greaterThan(center_uv, vec2(-0.35))) && all(lessThan(center_uv, vec2(1.35)))) {
				float rot_scr = rot + 0.37;
				float ang0 = (rot_scr * 0.618034) * 6.2831853;
				float rc = cos(ang0);
				float rs = sin(ang0);
				float max_r = spacing * 4.4;
				float max_r2 = max_r * max_r;
				float max_r_slab = spacing * 4.41;
				bool use_view_z_precheck = params.slice_update_range.w != 0;
				float inv_2sp2 = 1.0 / (spacing * spacing * 2.0);
				vec4 inv_m0 = params.prev_inv_view_proj[0];
				vec4 inv_m1 = params.prev_inv_view_proj[1];
				vec4 inv_m2 = params.prev_inv_view_proj[2];
				vec4 inv_m3 = params.prev_inv_view_proj[3];
				vec2 scr_rx = vec2(rc, rs) * 0.34;
				vec2 scr_ry = vec2(-rs, rc) * 0.34;
				// Precompute exact perspective depth-slab [sd_lo, sd_hi] once per probe:
				// when use_view_z_precheck is active, inv_m0.w == inv_m1.w == 0 so wh_w = inv_m2.w*sd + inv_m3.w
				// depends solely on sd, turning per-tap view-Z slab math into one scalar range check.
				float sd_lo = 1e-5;
				float sd_hi = 1e30;
				if (use_view_z_precheck) {
					float w_lo = max(1.0 / (pclip.w + max_r_slab), 1e-6);
					bool has_w_hi = pclip.w > max_r_slab;
					float inv_w2 = 1.0 / inv_m2.w;
					float s_lo_b = (w_lo - inv_m3.w) * inv_w2;
					if (inv_m2.w > 0.0) {
						sd_lo = max(1e-5, s_lo_b);
						if (has_w_hi) {
							sd_hi = ((1.0 / (pclip.w - max_r_slab)) - inv_m3.w) * inv_w2;
						}
					} else {
						sd_hi = s_lo_b;
						if (has_w_hi) {
							sd_lo = max(1e-5, ((1.0 / (pclip.w - max_r_slab)) - inv_m3.w) * inv_w2);
						}
					}
				}
				vec3 screen_bounce = vec3(0.0);
				// Batch 12 screen depth reads in 3 groups of 4 to overlap TP latency and fast-skip empty slabs.
				for (uint k_base = 0u; k_base < 12u; k_base += 4u) {
					vec2 suv0 = clamp(center_uv + (scr_rx * kVdcDir16[k_base].x + scr_ry * kVdcDir16[k_base].y) * sqrt(fract(float(k_base) * (1.0 / 12.0) + rot_scr)), vec2(0.01), vec2(0.99));
					vec2 suv1 = clamp(center_uv + (scr_rx * kVdcDir16[k_base + 1u].x + scr_ry * kVdcDir16[k_base + 1u].y) * sqrt(fract(float(k_base + 1u) * (1.0 / 12.0) + rot_scr)), vec2(0.01), vec2(0.99));
					vec2 suv2 = clamp(center_uv + (scr_rx * kVdcDir16[k_base + 2u].x + scr_ry * kVdcDir16[k_base + 2u].y) * sqrt(fract(float(k_base + 2u) * (1.0 / 12.0) + rot_scr)), vec2(0.01), vec2(0.99));
					vec2 suv3 = clamp(center_uv + (scr_rx * kVdcDir16[k_base + 3u].x + scr_ry * kVdcDir16[k_base + 3u].y) * sqrt(fract(float(k_base + 3u) * (1.0 / 12.0) + rot_scr)), vec2(0.01), vec2(0.99));
					vec4 sd4 = vec4(
							textureLod(prev_scene_depth_tex, suv0, 0.0).r,
							textureLod(prev_scene_depth_tex, suv1, 0.0).r,
							textureLod(prev_scene_depth_tex, suv2, 0.0).r,
							textureLod(prev_scene_depth_tex, suv3, 0.0).r);
					bvec4 in_slab = bvec4(
							sd4.x > sd_lo && sd4.x < sd_hi,
							sd4.y > sd_lo && sd4.y < sd_hi,
							sd4.z > sd_lo && sd4.z < sd_hi,
							sd4.w > sd_lo && sd4.w < sd_hi);
					if (!any(in_slab)) {
						continue;
					}
					vec2 suvs[4] = vec2[4](suv0, suv1, suv2, suv3);
					for (uint j = 0u; j < 4u; j++) {
						if (!in_slab[j]) {
							continue;
						}
						vec2 suv = suvs[j];
						float sd = sd4[j];
						float wh_w = use_view_z_precheck
								? (inv_m2.w * sd + inv_m3.w)
								: max(inv_m0.w * suv.x + inv_m1.w * suv.y + inv_m2.w * sd + inv_m3.w, 1e-6);
						vec3 wh_xyz = inv_m0.xyz * suv.x + inv_m1.xyz * suv.y + inv_m2.xyz * sd + inv_m3.xyz;
						vec3 spos = wh_xyz / wh_w;
						vec3 diff = spos - probe_pos;
						float d2 = dot(diff, diff);
						if (d2 < max_r2 && d2 > 0.04) {
							vec3 raw_scol = min(textureLod(prev_scene_color_tex, suv, 0.0).rgb * lum_mult, vec3(6.0));
							float max_c = max(max(raw_scol.r, raw_scol.g), raw_scol.b);
							float min_c = min(min(raw_scol.r, raw_scol.g), raw_scol.b);
							float rel_sat = (max_c - min_c) / max(max_c, 1e-3);
							// Pure chrominance color-bleed + high-intensity local-light bounce (zero neutral sky feedback!):
							vec3 chroma_col = (raw_scol - vec3(min_c * 0.85)) * clamp(rel_sat * 1.45, 0.0, 1.15);
							vec3 bright_col = max(raw_scol - vec3(1.35), vec3(0.0)) * 0.22;
							float atten = (0.92 / 12.0) / (1.0 + d2 * inv_2sp2);
							vec3 c = (chroma_col + bright_col) * atten;
							screen_bounce += c;
							accum_dir += (diff * inversesqrt(d2)) * (dot(c, vec3(0.2126, 0.7152, 0.0722)) * 1.6);
						}
					}
				}
				accum_irradiance += min(screen_bounce, vec3(1.25));
			}
		}
	}

	// 3. Combine Sky Dome & Ground Hemisphere Irradiance gated by real-time Sky Visibility:
	vec3 sky_irr = params.sky_top_and_prev_valid.rgb * sky_visibility;
	vec3 gnd_irr = params.sky_ground.rgb * mix(0.35, 1.0, sky_visibility);
	vec3 total_l0 = sky_irr * 0.62 + gnd_irr * 0.28 + accum_irradiance;
	accum_dir += vec3(0.0, 1.0, 0.0) * (dot(sky_irr, vec3(0.2126, 0.7152, 0.0722)) * 0.65 + 0.04 * sky_visibility);

	float dir_len = length(accum_dir);
	vec3 norm_dir = (dir_len > 1e-4) ? (accum_dir / dir_len) : vec3(0.0, 1.0, 0.0);
	float aniso = clamp(dir_len / max(dot(total_l0, vec3(0.3333)) + 0.04, 1e-3), 0.0, 1.0);

	// 4. Temporal Hysteresis Reprojection:
	float hysteresis = params.sun_color_and_hysteresis.w;
	if (hysteresis > 0.01 && params.slice_update_range.z == 0) {
		if (all(equal(orig_step.xyz, params.prev_cascade_origin_inv_step[cascade].xyz))) {
			// Exact texel-center match when cascade origin did not snap: 1 texelFetch vs 8-texel 3D trilinear.
			if (gid.x >= 1 && gid.x <= 30 && gid.y >= 1 && gid.y <= 14 && local_z >= 1 && local_z <= 30) {
				vec4 prev_val = texelFetch(prev_irradiance_l0, gid, 0);
				total_l0 = mix(total_l0, prev_val.rgb, hysteresis);
				sky_visibility = mix(sky_visibility, prev_val.a, hysteresis);
			}
		} else {
			vec3 rel = (probe_pos - params.prev_cascade_origin_inv_step[cascade].xyz) * params.prev_cascade_origin_inv_step[cascade].w;
			if (all(greaterThan(rel, vec3(0.5))) && all(lessThan(rel, vec3(31.5, 15.5, 31.5)))) {
				vec3 prev_uvw = vec3(rel.x * (1.0 / 32.0), rel.y * (1.0 / 16.0), (rel.z + float(cascade) * 32.0) * (1.0 / 96.0));
				vec4 prev_val = textureLod(prev_irradiance_l0, prev_uvw, 0.0);
				total_l0 = mix(total_l0, prev_val.rgb, hysteresis);
				sky_visibility = mix(sky_visibility, prev_val.a, hysteresis);
			}
		}
	}

	imageStore(dst_irradiance_l0, gid, vec4(max(total_l0, vec3(0.0)), clamp(sky_visibility, 0.0, 1.0)));
	imageStore(dst_direction_l1, gid, vec4(norm_dir, aniso));
}
