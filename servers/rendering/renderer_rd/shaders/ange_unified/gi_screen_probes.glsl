#[compute]

#version 450

#VERSION_DEFINES

// Quarter-Res Screen-Space Short-Range GI + Dual-Scale Horizon GTAO (Micro-Crevice + Macro Contact)
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

layout(rgba16f, set = 0, binding = 0) uniform restrict writeonly image2D dst_short_range_gi;
layout(set = 0, binding = 1) uniform sampler2D prev_color_tex;
layout(set = 0, binding = 2) uniform sampler2D prev_depth_tex;
layout(set = 0, binding = 3) uniform sampler2D history_short_range_tex;

layout(set = 0, binding = 4, std140) uniform ScreenGiParams {
	mat4 proj_mat;
	mat4 inv_proj_mat;
	ivec4 out_size_and_valid; // xy = quarter_size, z = prev_valid, w = frame_idx
	vec4 radius_and_intensity; // x = world_radius_m, y = ao_intensity, z = bounce_intensity, w = hysteresis
}
params;

vec3 reconstruct_view_pos(vec2 uv, float ndc_z) {
	vec4 h = params.inv_proj_mat * vec4(uv * 2.0 - 1.0, ndc_z, 1.0);
	return h.xyz / max(h.w, 1e-6);
}

void main() {
	ivec2 gid = ivec2(gl_GlobalInvocationID.xy);
	if (gid.x >= params.out_size_and_valid.x || gid.y >= params.out_size_and_valid.y) {
		return;
	}

	if (params.out_size_and_valid.z == 0) {
		imageStore(dst_short_range_gi, gid, vec4(0.0, 0.0, 0.0, 1.0));
		return;
	}

	vec2 inv_size = 1.0 / vec2(params.out_size_and_valid.xy);
	vec2 uv = (vec2(gid) + vec2(0.5)) * inv_size;
	float center_d = textureLod(prev_depth_tex, uv, 0.0).r;
	if (center_d <= 1e-5) {
		imageStore(dst_short_range_gi, gid, vec4(0.0, 0.0, 0.0, 1.0));
		return;
	}

	vec3 p_center = reconstruct_view_pos(uv, center_d);
	float view_dist = max(-p_center.z, 0.2);

	// Silhouette-safe min-depth-delta view normal reconstruction (eliminates edge halos!):
	vec2 uv_r = min(uv + vec2(inv_size.x, 0.0), vec2(0.999));
	vec2 uv_l = max(uv - vec2(inv_size.x, 0.0), vec2(0.001));
	vec2 uv_d = min(uv + vec2(0.0, inv_size.y), vec2(0.999));
	vec2 uv_u = max(uv - vec2(0.0, inv_size.y), vec2(0.001));

	float d_r = textureLod(prev_depth_tex, uv_r, 0.0).r;
	float d_l = textureLod(prev_depth_tex, uv_l, 0.0).r;
	float d_d = textureLod(prev_depth_tex, uv_d, 0.0).r;
	float d_u = textureLod(prev_depth_tex, uv_u, 0.0).r;

	vec3 dp_dx = (abs(d_r - center_d) < abs(center_d - d_l))
			? (reconstruct_view_pos(uv_r, d_r) - p_center)
			: (p_center - reconstruct_view_pos(uv_l, d_l));
	// Note: +uv.y moves downward on screen (-Y in Godot view space), so (p_u - p_c) points +Y up:
	vec3 dp_dy_up = (abs(d_u - center_d) < abs(center_d - d_d))
			? (reconstruct_view_pos(uv_u, d_u) - p_center)
			: (p_center - reconstruct_view_pos(uv_d, d_d));

	vec3 n_raw = cross(dp_dx, dp_dy_up);
	float n_len = length(n_raw);
	vec3 view_n = (n_len > 1e-6) ? (n_raw / n_len) : vec3(0.0, 0.0, 1.0);
	if (dot(view_n, -p_center) < 0.0) {
		view_n = -view_n;
	}

	// Matched 2x2 Bayer angular + radial stratification (integrated seamlessly by the 3x3 bilateral tent filter!):
	int bx = gid.x & 1;
	int by = gid.y & 1;
	float bayer_ang = float((bx + (by << 1)) ^ (params.out_size_and_valid.w & 3)) * 0.25;
	float bayer_rad = float(((bx << 1) + (by ^ bx) + params.out_size_and_valid.w) & 3) * 0.25 + 0.125;
	float base_angle = bayer_ang * 1.5707963;

	float world_rad = params.radius_and_intensity.x * 0.68;
	float uv_rad = clamp((world_rad * abs(params.proj_mat[0][0]) * 0.5) / view_dist, 0.005, 0.10);

	float micro_occ = 0.0;
	float macro_occ = 0.0;
	vec3 short_bounce = vec3(0.0);

	// 4 directions x 4 radially-stratified steps (zero concentric ruler banding on flat walls!):
	for (int d = 0; d < 4; d++) {
		float ang = base_angle + float(d) * 1.5707963;
		vec2 dir_uv = vec2(cos(ang), sin(ang));
		float dir_max_h = 0.0;
		float dir_micro_h = 0.0;
		for (int s = 0; s < 4; s++) {
			float lin_t = (float(s) + bayer_rad) * 0.25;
			float step_frac = mix(0.06, 1.0, lin_t * lin_t);
			vec2 suv = uv + dir_uv * (uv_rad * step_frac);
			if (any(lessThan(suv, vec2(0.004))) || any(greaterThan(suv, vec2(0.996)))) {
				continue;
			}
			float sd = textureLod(prev_depth_tex, suv, 0.0).r;
			if (sd <= 1e-5) {
				continue;
			}
			vec3 sp = reconstruct_view_pos(suv, sd);
			vec3 delta = sp - p_center;
			float dist = length(delta);
			float max_range = (s <= 1) ? (world_rad * 0.55) : (world_rad * 1.35);
			if (dist > 0.015 && dist < max_range) {
				vec3 dir_v = delta / dist;
				float h_cos = clamp(dot(view_n, dir_v) - 0.06, 0.0, 1.0);
				float dist_falloff = 1.0 - clamp(dist / max_range, 0.0, 1.0);
				float h_eff = h_cos * dist_falloff * dist_falloff;
				if (s <= 1) {
					dir_micro_h = max(dir_micro_h, h_eff);
				}
				dir_max_h = max(dir_max_h, h_eff);

				if (h_eff > 0.02) {
					vec3 hit_rad = min(textureLod(prev_color_tex, suv, 0.0).rgb * params.radius_and_intensity.z, vec3(5.0));
					float hit_sat = max(max(hit_rad.r, hit_rad.g), hit_rad.b) - min(min(hit_rad.r, hit_rad.g), hit_rad.b);
					vec3 bounce_src = hit_rad * clamp(hit_sat * 1.25, 0.0, 0.75);
					short_bounce += bounce_src * h_eff * (1.0 / (1.0 + dist * 1.1));
				}
			}
		}
		micro_occ += dir_micro_h;
		macro_occ += dir_max_h;
	}

	float combined_occ = (micro_occ * 0.22 + macro_occ * 0.28) * params.radius_and_intensity.y;
	float ao = clamp(1.0 - combined_occ, 0.18, 1.0);
	vec3 bounce = short_bounce * (1.0 / 12.0);

	vec4 result = vec4(bounce, ao);
	if (params.radius_and_intensity.w > 0.01) {
		vec4 hist = textureLod(history_short_range_tex, uv, 0.0);
		float ao_diff = abs(hist.a - ao);
		float eff_hyst = params.radius_and_intensity.w * exp(-ao_diff * 4.5);
		result = mix(result, hist, eff_hyst);
	}
	imageStore(dst_short_range_gi, gid, result);
}
