#[compute]

#version 450

#VERSION_DEFINES

// Quarter-Res Screen-Space Short-Range GI (0..1.5m Ray-Splitting) + Horizon Contact AO
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

layout(rgba16f, set = 0, binding = 0) uniform restrict writeonly image2D dst_short_range_gi;
layout(set = 0, binding = 1) uniform sampler2D prev_color_tex;
layout(set = 0, binding = 2) uniform sampler2D prev_depth_tex;
layout(set = 0, binding = 3) uniform sampler2D history_short_range_tex;

layout(set = 0, binding = 4, std140) uniform ScreenGiParams {
	mat4 proj_mat;
	mat4 inv_proj_mat;
	ivec4 out_size_and_valid; // xy = quarter_size, z = prev_valid, w = frame_idx
	vec4 radius_and_intensity; // x = world_radius_m (1.5), y = ao_intensity, z = bounce_intensity, w = hysteresis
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
	float view_dist = max(-p_center.z, 0.25);

	// Reconstruct geometric view normal from neighboring depth samples:
	vec3 p_right = reconstruct_view_pos(uv + vec2(inv_size.x, 0.0), textureLod(prev_depth_tex, uv + vec2(inv_size.x, 0.0), 0.0).r);
	vec3 p_up = reconstruct_view_pos(uv + vec2(0.0, inv_size.y), textureLod(prev_depth_tex, uv + vec2(0.0, inv_size.y), 0.0).r);
	vec3 view_n = normalize(cross(p_right - p_center, p_up - p_center));
	if (dot(view_n, -p_center) < 0.0) {
		view_n = -view_n;
	}

	// Interleaved Gradient Noise per-pixel rotation
	float ign = fract(52.9829189 * fract(dot(vec2(gid) + float(params.out_size_and_valid.w & 7) * vec2(11.3, 7.1), vec2(0.06711056, 0.00583715))));
	float base_angle = ign * 6.2831853;

	float world_rad = params.radius_and_intensity.x;
	float uv_rad = clamp((world_rad * abs(params.proj_mat[0][0]) * 0.5) / view_dist, 0.008, 0.14);

	float occlusion = 0.0;
	vec3 short_bounce = vec3(0.0);

	// 4 directions x 2 steps = 8 fast cache-friendly taps in [0..1.5m] short-range interval
	for (int d = 0; d < 4; d++) {
		float ang = base_angle + float(d) * 1.5707963;
		vec2 dir_uv = vec2(cos(ang), sin(ang));
		for (int s = 1; s <= 2; s++) {
			float frac_s = (float(s) - 0.35) * 0.5;
			vec2 suv = uv + dir_uv * (uv_rad * frac_s);
			if (any(lessThan(suv, vec2(0.005))) || any(greaterThan(suv, vec2(0.995)))) {
				continue;
			}
			float sd = textureLod(prev_depth_tex, suv, 0.0).r;
			if (sd <= 1e-5) {
				continue;
			}
			vec3 sp = reconstruct_view_pos(suv, sd);
			vec3 delta = sp - p_center;
			float dist = length(delta);
			if (dist > 0.02 && dist < world_rad * 1.35) {
				vec3 dir_v = delta / dist;
				float horizon = clamp(dot(view_n, dir_v) - 0.08, 0.0, 1.0);
				float falloff = 1.0 - clamp(dist / (world_rad * 1.35), 0.0, 1.0);
				float w = horizon * falloff;
				occlusion += w;
				if (w > 0.02) {
					vec3 hit_radiance = min(textureLod(prev_color_tex, suv, 0.0).rgb, vec3(6.0));
					short_bounce += hit_radiance * w;
				}
			}
		}
	}

	float ao = clamp(1.0 - (occlusion * 0.22) * params.radius_and_intensity.y, 0.18, 1.0);
	vec3 bounce = short_bounce * (0.055 * params.radius_and_intensity.z);

	vec4 result = vec4(bounce, ao);
	if (params.radius_and_intensity.w > 0.01) {
		vec4 hist = textureLod(history_short_range_tex, uv, 0.0);
		result = mix(result, hist, params.radius_and_intensity.w);
	}
	imageStore(dst_short_range_gi, gid, result);
}
