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
	vec4 sky_ground_and_frame; // rgb = ground bounce base, w = frame_index
	ivec4 slice_update_range; // x = z_slice_begin, y = z_slice_end, z = full_refresh, w = pad
}
params;

float gi_hash13(vec3 p3) {
	p3 = fract(p3 * 0.1031);
	p3 += dot(p3, p3.zyx + 31.32);
	return fract((p3.x + p3.y) * p3.z);
}

vec2 gi_hammersley(uint i, uint n, float rot) {
	uint bits = (i << 16u) | (i >> 16u);
	bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
	bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
	bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
	bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
	float v = float(bits) * 2.3283064365386963e-10;
	return vec2(fract(float(i) / float(n) + rot), fract(v + rot * 0.618034));
}

vec3 sample_prev_world_gi(vec3 world_p, int cascade) {
	vec3 rel = (world_p - params.prev_cascade_origin_inv_step[cascade].xyz) * params.prev_cascade_origin_inv_step[cascade].w;
	if (any(lessThan(rel, vec3(0.5))) || any(greaterThan(rel, vec3(31.5, 15.5, 31.5)))) {
		return vec3(0.0);
	}
	vec3 uvw = vec3(rel.x / 32.0, rel.y / 16.0, (rel.z + float(cascade) * 32.0) / 96.0);
	return textureLod(prev_irradiance_l0, uvw, 0.0).rgb;
}

void main() {
	ivec3 gid = ivec3(gl_GlobalInvocationID.xyz);
	gid.z += params.slice_update_range.x;
	if (gid.x >= 32 || gid.y >= 16 || gid.z >= params.slice_update_range.y || gid.z >= 96) {
		return;
	}

	int cascade = gid.z / 32;
	int local_z = gid.z - cascade * 32;
	vec4 orig_step = params.cascade_origin_step[cascade];
	float spacing = orig_step.w;
	vec3 probe_pos = orig_step.xyz + (vec3(float(gid.x), float(gid.y), float(local_z)) + vec3(0.5)) * spacing;

	float rot = gi_hash13(vec3(gid) + vec3(params.sky_ground_and_frame.w * 0.173));

	float sky_visibility = 1.0;
	vec3 accum_irradiance = vec3(0.0);
	vec3 accum_dir = vec3(0.0, 0.35, 0.0);

	// 1. Gather multi-bounce sunlit surfels & sky enclosure from the 256x256 Directional RSM (64m x 64m):
	if (params.sun_dir_and_rsm_valid.w > 0.5) {
		vec4 probe_rsm_clip = params.rsm_world_to_uv * vec4(probe_pos, 1.0);
		vec3 probe_rsm_uv = probe_rsm_clip.xyz / max(probe_rsm_clip.w, 1e-6);

		// Multi-point overhead roof/tower/cliff sky enclosure check:
		if (all(greaterThan(probe_rsm_uv.xy, vec2(0.02))) && all(lessThan(probe_rsm_uv.xy, vec2(0.98)))) {
			const vec2 kOccOfs[5] = vec2[5](vec2(0.0), vec2(0.015, 0.0), vec2(-0.015, 0.0), vec2(0.0, 0.015), vec2(0.0, -0.015));
			float occ_acc = 0.0;
			for (int k = 0; k < 5; k++) {
				vec2 ouv = clamp(probe_rsm_uv.xy + kOccOfs[k], vec2(0.01), vec2(0.99));
				float caster_d = textureLod(rsm_depth_tex, ouv, 0.0).r;
				if (caster_d > 1e-5) {
					vec4 caster_w = params.rsm_uv_to_world * vec4(ouv * 2.0 - 1.0, caster_d, 1.0);
					vec3 caster_pos = caster_w.xyz / max(caster_w.w, 1e-6);
					float height_above = caster_pos.y - probe_pos.y;
					if (height_above > spacing * 0.45) {
						occ_acc += clamp(1.0 - exp(-height_above * 0.18), 0.0, 0.85);
					}
				}
			}
			sky_visibility = clamp(1.0 - occ_acc * 0.22, 0.22, 1.0);
		}

		// Sample 16 stratified RSM surfels around probe's projected neighborhood for rich diffuse color bleeding:
		float search_uv_rad = clamp(spacing * 0.045 + 0.065, 0.06, 0.34);
		vec3 rsm_bounce = vec3(0.0);
		for (uint s = 0u; s < 16u; s++) {
			vec2 xi = gi_hammersley(s, 16u, rot);
			float r = sqrt(xi.x) * search_uv_rad;
			float phi = xi.y * 6.2831853;
			vec2 suv = probe_rsm_uv.xy + vec2(cos(phi), sin(phi)) * r;
			if (any(lessThan(suv, vec2(0.01))) || any(greaterThan(suv, vec2(0.99)))) {
				continue;
			}
			float sd = textureLod(rsm_depth_tex, suv, 0.0).r;
			if (sd <= 1e-5) {
				continue;
			}
			vec4 sw = params.rsm_uv_to_world * vec4(suv * 2.0 - 1.0, sd, 1.0);
			vec3 surfel_pos = sw.xyz / max(sw.w, 1e-6);
			vec3 surfel_albedo = textureLod(rsm_flux_tex, suv, 0.0).rgb;
			vec3 surfel_normal = normalize(textureLod(rsm_normal_tex, suv, 0.0).xyz * 2.0 - 1.0);

			vec3 to_probe = probe_pos - surfel_pos;
			float dist2 = dot(to_probe, to_probe) + spacing * spacing * 0.45;
			float dist = sqrt(dist2);
			vec3 dir_from_surfel = to_probe / max(dist, 1e-4);

			float cos_emit = max(dot(surfel_normal, dir_from_surfel), 0.0);
			if (cos_emit > 0.02) {
				float ndotl = max(dot(surfel_normal, params.sun_dir_and_rsm_valid.xyz), 0.0);
				vec3 multi_bounce = sample_prev_world_gi(surfel_pos + surfel_normal * spacing * 0.5, cascade);
				float albedo_sat = max(max(surfel_albedo.r, surfel_albedo.g), surfel_albedo.b) - min(min(surfel_albedo.r, surfel_albedo.g), surfel_albedo.b);
				float color_gain = mix(0.38, 1.45, clamp(albedo_sat * 1.45, 0.0, 1.0));
				vec3 surfel_radiance = surfel_albedo * color_gain * (params.sun_color_and_hysteresis.rgb * ndotl + multi_bounce * 0.18) * (1.0 / 3.14159265);
				float search_r_m = search_uv_rad * 64.0;
				float disk_area = 3.14159265 * search_r_m * search_r_m;
				// Strictly energy-conserving hemispherical form factor (16 * 0.022 = 0.352 <= 0.36):
				float form_factor = min((cos_emit * disk_area) / (16.0 * 3.14159265 * max(dist2, spacing * spacing * 0.85)), 0.022);
				vec3 contrib = surfel_radiance * form_factor;
				rsm_bounce += contrib;
				// Note: incident light arrives FROM surfel (`-dir_from_surfel` points from probe toward bright surfel!):
				accum_dir += (-dir_from_surfel) * dot(contrib, vec3(0.2126, 0.7152, 0.0722));
			}
		}
		accum_irradiance += rsm_bounce;
	}

	// 2. Gather Local Colored & Lit Screen Surfels in Near Cascade (handles roofed alcoves & local lights without cross-zone wash!):
	if (params.sky_top_and_prev_valid.w > 0.01 && cascade == 0) {
		float lum_mult = params.sky_top_and_prev_valid.w;
		vec4 pclip = params.prev_view_proj * vec4(probe_pos, 1.0);
		if (pclip.w > 0.15) {
			vec2 center_uv = (pclip.xy / pclip.w) * 0.5 + 0.5;
			if (all(greaterThan(center_uv, vec2(-0.35))) && all(lessThan(center_uv, vec2(1.35)))) {
				vec3 screen_bounce = vec3(0.0);
				for (uint k = 0u; k < 12u; k++) {
					vec2 xi = gi_hammersley(k, 12u, rot + 0.37);
					float ang = xi.y * 6.2831853;
					vec2 suv = clamp(center_uv + vec2(cos(ang), sin(ang)) * (0.34 * sqrt(xi.x)), vec2(0.01), vec2(0.99));
					float sd = textureLod(prev_scene_depth_tex, suv, 0.0).r;
					if (sd <= 1e-5) {
						continue;
					}
					vec4 wh = params.prev_inv_view_proj * vec4(suv * 2.0 - 1.0, sd, 1.0);
					vec3 spos = wh.xyz / max(wh.w, 1e-6);
					vec3 diff = spos - probe_pos;
					float d2 = dot(diff, diff);
					float max_r = spacing * 4.4;
					if (d2 < max_r * max_r && d2 > 0.04) {
						vec3 raw_scol = min(textureLod(prev_scene_color_tex, suv, 0.0).rgb * lum_mult, vec3(6.0));
						float max_c = max(max(raw_scol.r, raw_scol.g), raw_scol.b);
						float min_c = min(min(raw_scol.r, raw_scol.g), raw_scol.b);
						float rel_sat = (max_c - min_c) / max(max_c, 1e-3);
						// Pure chrominance color-bleed + high-intensity local-light bounce (zero neutral sky feedback!):
						vec3 chroma_col = (raw_scol - vec3(min_c * 0.85)) * clamp(rel_sat * 1.45, 0.0, 1.15);
						vec3 bright_col = max(raw_scol - vec3(1.35), vec3(0.0)) * 0.22;
						float atten = 1.0 / (1.0 + d2 / (spacing * spacing * 2.0));
						vec3 c = (chroma_col + bright_col) * atten * (1.0 / 12.0) * 0.92;
						screen_bounce += c;
						accum_dir += normalize(diff) * dot(c, vec3(0.2126, 0.7152, 0.0722)) * 1.6;
					}
				}
				accum_irradiance += min(screen_bounce, vec3(1.25));
			}
		}
	}

	// 3. Combine Sky Dome & Ground Hemisphere Irradiance gated by real-time Sky Visibility:
	vec3 sky_irr = params.sky_top_and_prev_valid.rgb * sky_visibility;
	vec3 gnd_irr = params.sky_ground_and_frame.rgb * mix(0.35, 1.0, sky_visibility);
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
			vec3 prev_uvw = vec3(rel.x / 32.0, rel.y / 16.0, (rel.z + float(cascade) * 32.0) / 96.0);
			vec4 prev_val = textureLod(prev_irradiance_l0, prev_uvw, 0.0);
			total_l0 = mix(total_l0, prev_val.rgb, hysteresis);
			sky_visibility = mix(sky_visibility, prev_val.a, hysteresis);
		}
	}

	imageStore(dst_irradiance_l0, gid, vec4(max(total_l0, vec3(0.0)), clamp(sky_visibility, 0.0, 1.0)));
	imageStore(dst_direction_l1, gid, vec4(norm_dir, aniso));
}
