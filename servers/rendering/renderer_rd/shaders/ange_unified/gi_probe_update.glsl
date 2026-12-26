#[compute]

#version 450

#VERSION_DEFINES

layout(local_size_x = 4, local_size_y = 4, local_size_z = 4) in;

#ifdef CHECK_CONVERGENCE
// Compare stored FP16 values after format conversion. A decay estimate alone
// cannot prove convergence, especially with multi-bounce feedback.
layout(set = 0, binding = 0) uniform sampler3D ping_a;
layout(set = 0, binding = 1) uniform sampler3D ping_b;
layout(set = 0, binding = 2, std430) restrict buffer ProbeChanges {
	uint changed;
}
changes;

void main() {
	ivec3 p = ivec3(gl_GlobalInvocationID) + ivec3(0, 0, 32);
	vec4 a = texelFetch(ping_a, p, 0);
	vec4 b = texelFetch(ping_b, p, 0);
	if (any(notEqual(floatBitsToUint(a), floatBitsToUint(b))) || any(isnan(a)) || any(isinf(a))) {
		atomicOr(changes.changed, 1u);
	}
}
#else
layout(rgba16f, set = 0, binding = 0) uniform restrict writeonly image3D dst_irradiance_l0;
layout(rgba8_snorm, set = 0, binding = 1) uniform restrict writeonly image3D dst_direction_l1;

layout(set = 0, binding = 2) uniform sampler3D prev_irradiance_l0;
layout(set = 0, binding = 3) uniform sampler2D rsm_flux_tex;
layout(set = 0, binding = 4) uniform sampler2D rsm_normal_tex;
layout(set = 0, binding = 5) uniform sampler2D rsm_depth_tex;
layout(set = 0, binding = 6) uniform sampler2D prev_scene_color_tex;
layout(set = 0, binding = 9) uniform sampler2D history_exposure;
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
	vec4 sky_top_and_prev_valid; // rgb = sky zenith irradiance, w = scene-to-linear multiplier (1 for water radiance, 0 if invalid)
	vec4 sky_ground; // rgb = ground bounce base
	ivec4 slice_update_range; // x = z_slice_begin, y = z_slice_end, z = full_refresh, w = perspective_view_z_check
	vec2 prev_depth_uv_scale;
	vec2 color_uv_offset;
	vec4 cloud_params;
	vec4 cloud_origin;
}
params;

layout(set = 0, binding = 10) uniform sampler2D cloud_plate;
#define CLOUD_CONTROL params.cloud_params
#define CLOUD_ORIGIN params.cloud_origin
#define CLOUD_SAMPLE(uv) textureLod(cloud_plate, uv, 0.0)
#define CLOUD_SIZE textureSize(cloud_plate, 0)
#include "../directional_cloud_shadow_inc.glsl"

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

float rsm_enclosure_tap(vec2 ouv, float cd, vec4 rsm_y_row, float probe_y, float height_thresh) {
	if (cd > 1e-5) {
		vec4 clip_c = vec4(ouv * 2.0 - 1.0, cd, 1.0);
		float height_above = dot(rsm_y_row, clip_c) - probe_y;
		if (height_above > height_thresh) {
			return clamp(1.0 - exp2(height_above * (-0.18 * 1.44269504089)), 0.0, 1.0);
		}
	}
	return 0.0;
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
	vec3 probe_pos = orig_step.xyz + (vec3(float(gid.x), float(gid.y), float(local_z)) + vec3(0.5)) * spacing;

	float rot = gi_hash13(floor(probe_pos / spacing) + float(cascade));

	float sky_visibility = 1.0;
	vec3 accum_irradiance = vec3(0.0);
	vec3 accum_dir = vec3(0.0, 0.35, 0.0);

	// 1. Gather multi-bounce sunlit surfels & sky enclosure from the Directional RSM (64m x 64m):
	if (params.sun_dir_and_rsm_valid.w > 0.5) {
		// Directional RSM projection is strictly orthographic (w == 1.0).
		vec2 probe_rsm_uv = (params.rsm_world_to_uv * vec4(probe_pos, 1.0)).xy;

		// Multi-point overhead roof/tower/cliff sky enclosure check (batch all 5 depth fetches for TP overlap):
		if (all(greaterThan(probe_rsm_uv, vec2(0.02))) && all(lessThan(probe_rsm_uv, vec2(0.98)))) {
			vec2 ouv0 = probe_rsm_uv;
			vec2 ouv1 = min(probe_rsm_uv + vec2(0.015, 0.0), vec2(0.99));
			vec2 ouv2 = max(probe_rsm_uv - vec2(0.015, 0.0), vec2(0.01));
			vec2 ouv3 = min(probe_rsm_uv + vec2(0.0, 0.015), vec2(0.99));
			vec2 ouv4 = max(probe_rsm_uv - vec2(0.0, 0.015), vec2(0.01));
			float cd0 = textureLod(rsm_depth_tex, ouv0, 0.0).r;
			float cd1 = textureLod(rsm_depth_tex, ouv1, 0.0).r;
			float cd2 = textureLod(rsm_depth_tex, ouv2, 0.0).r;
			float cd3 = textureLod(rsm_depth_tex, ouv3, 0.0).r;
			float cd4 = textureLod(rsm_depth_tex, ouv4, 0.0).r;
			vec4 rsm_y_row = vec4(params.rsm_uv_to_world[0][1], params.rsm_uv_to_world[1][1], params.rsm_uv_to_world[2][1], params.rsm_uv_to_world[3][1]);
			float height_thresh = spacing * 0.45;
			float occ_acc = rsm_enclosure_tap(ouv0, cd0, rsm_y_row, probe_pos.y, height_thresh);
			occ_acc += rsm_enclosure_tap(ouv1, cd1, rsm_y_row, probe_pos.y, height_thresh);
			occ_acc += rsm_enclosure_tap(ouv2, cd2, rsm_y_row, probe_pos.y, height_thresh);
			occ_acc += rsm_enclosure_tap(ouv3, cd3, rsm_y_row, probe_pos.y, height_thresh);
			occ_acc += rsm_enclosure_tap(ouv4, cd4, rsm_y_row, probe_pos.y, height_thresh);
			sky_visibility = clamp(1.0 - occ_acc * 0.22, 0.04, 1.0);
		}

		// AABB guard: skip the entire 16-tap RSM loop when probe search disk cannot intersect [0.01, 0.99]^2.
		// RSM covers 128m x 128m (Cascade 0 + Cascade 1 full coverage, 0.5m/texel @ 256x256).
		float search_uv_rad = clamp(spacing * 0.025 + 0.045, 0.04, 0.34);
		if (all(greaterThan(probe_rsm_uv, vec2(0.01 - search_uv_rad))) && all(lessThan(probe_rsm_uv, vec2(0.99 + search_uv_rad)))) {
			float rot_ang = (rot * 0.618034) * 6.2831853;
			float rc = cos(rot_ang);
			float rs = sin(rot_ang);
			float sp2 = spacing * spacing;
			float sp2_045 = sp2 * 0.45;
			float sp2_085 = sp2 * 0.85;
			float search_r_m = search_uv_rad * 128.0;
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
			for (uint s = 0u; s < 16u; s++) {
				float unit_r = sqrt(fract(float(s) * (1.0 / 16.0) + rot));
				vec2 b_scaled = kVdcDir16[s] * unit_r;
				vec2 suv = probe_rsm_uv + rsm_rx * b_scaled.x + rsm_ry * b_scaled.y;
				if (any(lessThan(suv, vec2(0.01))) || any(greaterThan(suv, vec2(0.99)))) {
					continue;
				}
				float sd = textureLod(rsm_depth_tex, suv, 0.0).r;
				if (sd <= 1e-5) {
					continue;
				}
				vec3 to_probe = base_to_probe - rot_u * b_scaled.x - rot_v * b_scaled.y - rsm_cz * sd;
				vec3 raw_n = textureLod(rsm_normal_tex, suv, 0.0).xyz * 2.0 - 1.0;
				float raw_emit_unnorm = dot(raw_n, to_probe);
				if (raw_emit_unnorm > 0.0) {
					float nlen2 = max(dot(raw_n, raw_n), 1e-10);
					float dist2 = dot(to_probe, to_probe) + sp2_045;
					if (raw_emit_unnorm * raw_emit_unnorm > 0.0004 * nlen2 * max(dist2, 1e-8)) {
						float inv_nlen = inversesqrt(nlen2);
						vec3 surfel_normal = raw_n * inv_nlen;
						float inv_dist = inversesqrt(max(dist2, 1e-8));
						vec3 dir_from_surfel = to_probe * inv_dist;
						float cos_emit = raw_emit_unnorm * inv_nlen * inv_dist;
						vec3 surfel_pos = probe_pos - to_probe;
						vec3 surfel_albedo = textureLod(rsm_flux_tex, suv, 0.0).rgb;
						float ndotl = max(dot(surfel_normal, params.sun_dir_and_rsm_valid.xyz), 0.0);
						vec3 multi_bounce = sample_prev_world_gi(surfel_pos + surfel_normal * (spacing * 0.5), cascade);
						float albedo_sat = max(max(surfel_albedo.r, surfel_albedo.g), surfel_albedo.b) - min(min(surfel_albedo.r, surfel_albedo.g), surfel_albedo.b);
						float color_gain = mix(0.38, 1.45, clamp(albedo_sat * 1.45, 0.0, 1.0));
						float sun_vis = (ndotl > 0.0)
								? (ndotl * (params.cloud_params.x == 2.0 ? 1.0 : sample_unified_cloud_transmittance(surfel_pos, params.sun_dir_and_rsm_valid.xyz)))
								: 0.0;
						vec3 surfel_radiance = surfel_albedo * color_gain * (params.sun_color_and_hysteresis.rgb * sun_vis + multi_bounce * 0.18) * (1.0 / 3.14159265);
						// Strictly energy-conserving hemispherical form factor (16 * 0.022 = 0.352 <= 0.36):
						float form_factor = min((cos_emit * ff_scale) / max(dist2, sp2_085), 0.022);
						vec3 contrib = surfel_radiance * form_factor;
						rsm_bounce += contrib;
						// Incident light arrives FROM surfel (-dir_from_surfel points toward bright surfel):
						accum_dir += (-dir_from_surfel) * dot(contrib, vec3(0.2126, 0.7152, 0.0722));
					}
				}
			}
			accum_irradiance += rsm_bounce;
		}
	}

	// 2. Gather Local Colored & Lit Screen Surfels (Cascade 0 full 12 taps; Cascade 1/2 6 taps
	// for distant valley/architecture continuity beyond the 128m RSM footprint without brightness pops):
	if (params.sky_top_and_prev_valid.w > 0.01) {
		float lum_mult = params.sky_top_and_prev_valid.w / max(texelFetch(history_exposure, ivec2(0), 0).r, 1e-6);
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
				float uv_span = cascade == 0 ? 0.34 : (cascade == 1 ? 0.22 : 0.14);
				vec2 scr_rx = vec2(rc, rs) * uv_span;
				vec2 scr_ry = vec2(-rs, rc) * uv_span;
				uint tap_count = cascade == 0 ? 12u : 6u;
				float inv_tap_count = 1.0 / float(tap_count);
				float scr_occ = 0.0;
				vec3 screen_bounce = vec3(0.0);
				for (uint k = 0u; k < tap_count; k++) {
					float ur = sqrt(fract(float(k) * inv_tap_count + rot_scr));
					vec2 bdir = kVdcDir16[k];
					vec2 suv = clamp(center_uv + (scr_rx * bdir.x + scr_ry * bdir.y) * ur, vec2(0.01), vec2(0.99));
					float sd = textureLod(prev_scene_depth_tex, suv * params.prev_depth_uv_scale, 0.0).r;
					if (sd <= 1e-5) {
						continue;
					}
					// For rigid perspective cameras, 1/wh.w == sample view-Z and pclip.w == probe view-Z;
					// reject surfels outside the view-Z slab without a full 3D unproject or division.
					float wh_w = max(inv_m0.w * suv.x + inv_m1.w * suv.y + inv_m2.w * sd + inv_m3.w, 1e-6);
					if (use_view_z_precheck && abs(1.0 - pclip.w * wh_w) >= max_r_slab * wh_w) {
						continue;
					}
					vec3 wh_xyz = inv_m0.xyz * suv.x + inv_m1.xyz * suv.y + inv_m2.xyz * sd + inv_m3.xyz;
					vec3 spos = wh_xyz * (1.0 / wh_w);
					vec3 diff = spos - probe_pos;
					float d2 = dot(diff, diff);
					if (d2 < max_r2 && d2 > 0.04) {
						// For outer cascades beyond the 128m RSM footprint, elevated screen geometry
						// above the probe contributes approximate overhead sky enclosure (valleys/alcoves).
						if (cascade > 0 && diff.y > spacing * 0.4) {
							scr_occ += clamp(diff.y * inversesqrt(d2), 0.0, 1.0);
						}
						vec3 raw = textureLod(prev_scene_color_tex, suv + params.color_uv_offset, 0.0).rgb * lum_mult;
						if (any(isnan(raw)) || any(isinf(raw))) {
							continue;
						}
						vec3 raw_scol = min(raw, vec3(6.0));
						float max_c = max(max(raw_scol.r, raw_scol.g), raw_scol.b);
						float min_c = min(min(raw_scol.r, raw_scol.g), raw_scol.b);
						float rel_sat = (max_c - min_c) / max(max_c, 1e-3);
						// Pure chrominance color-bleed + high-intensity local-light bounce (zero neutral sky feedback!):
						vec3 chroma_col = (raw_scol - vec3(min_c * 0.85)) * clamp(rel_sat * 1.45, 0.0, 1.15);
						vec3 bright_col = max(raw_scol - vec3(1.35), vec3(0.0)) * 0.22;
						float atten = (0.92 * inv_tap_count) / (1.0 + d2 * inv_2sp2);
						vec3 c = (chroma_col + bright_col) * atten;
						screen_bounce += c;
						accum_dir += (diff * inversesqrt(d2)) * (dot(c, vec3(0.2126, 0.7152, 0.0722)) * 1.6);
					}
				}
				if (cascade > 0 && scr_occ > 0.0) {
					float far_sky_vis = clamp(1.0 - scr_occ * (0.55 * inv_tap_count), 0.22, 1.0);
					sky_visibility = min(sky_visibility, far_sky_vis);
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
		vec3 rel = (probe_pos - params.prev_cascade_origin_inv_step[cascade].xyz) * params.prev_cascade_origin_inv_step[cascade].w;
		if (all(greaterThan(rel, vec3(0.5))) && all(lessThan(rel, vec3(31.5, 15.5, 31.5)))) {
			vec3 prev_uvw = vec3(rel.x * (1.0 / 32.0), rel.y * (1.0 / 16.0), (rel.z + float(cascade) * 32.0) * (1.0 / 96.0));
			vec4 prev_val = textureLod(prev_irradiance_l0, prev_uvw, 0.0);
			if (!any(isnan(prev_val)) && !any(isinf(prev_val))) {
				total_l0 = mix(total_l0, prev_val.rgb, hysteresis);
				sky_visibility = mix(sky_visibility, prev_val.a, hysteresis);
			}
		}
	}

	imageStore(dst_irradiance_l0, gid, vec4(max(total_l0, vec3(0.0)), clamp(sky_visibility, 0.0, 1.0)));
	imageStore(dst_direction_l1, gid, vec4(norm_dir, aniso));
}
#endif
