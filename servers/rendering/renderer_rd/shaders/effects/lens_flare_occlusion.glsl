#[compute]
#version 450
#VERSION_DEFINES

layout(local_size_x = 16, local_size_y = 1) in;

layout(set = 0, binding = 0, std140) uniform OcclusionParams {
	mat4 inv_projection;
	vec4 pos_uv_z_radius[16]; // xy = screen UV, z = linear view Z (0 for directional sun), w = probe UV radius
	vec4 color_type[16];      // rgb = linear color * energy, w < 0.5 ? directional sun : local light
	uint count;
	float ema_alpha;
	float z_near;
	float z_far;
	uint orthogonal;
	uint reset;
	float aspect;
	uint pad;
	vec2 depth_uv_scale;
	vec2 depth_uv_max;
} params;

layout(set = 0, binding = 1) uniform sampler2D depth_tex;
layout(set = 0, binding = 2) uniform sampler2D vis_prev;
layout(set = 0, binding = 3, r16f) uniform writeonly image2D vis_curr;

void main() {
	uint idx = gl_GlobalInvocationID.x;
	if (idx >= 16u) {
		return;
	}
	if (idx >= params.count) {
		imageStore(vis_curr, ivec2(int(idx), 0), vec4(0.0));
		return;
	}

	vec2 center_uv = params.pos_uv_z_radius[idx].xy;
	float light_z = params.pos_uv_z_radius[idx].z;
	float radius_uv = max(params.pos_uv_z_radius[idx].w, 0.002);
	bool is_sun = params.color_type[idx].w < 0.5;
	float inv_aspect = 1.0 / max(params.aspect, 1e-3);

	float unoccluded = 0.0;
	float valid_taps = 0.0;
	for (int i = 0; i < 16; ++i) {
		float r = sqrt((float(i) + 0.5) / 16.0) * radius_uv;
		float theta = float(i) * 2.39996323;
		vec2 tap_uv = center_uv + vec2(cos(theta) * inv_aspect, sin(theta)) * r;
		if (any(lessThan(tap_uv, vec2(0.0))) || any(greaterThan(tap_uv, vec2(1.0)))) {
			continue;
		}
		valid_taps += 1.0;
		vec2 depth_uv = min(tap_uv * params.depth_uv_scale, params.depth_uv_max);
		float raw_d = textureLod(depth_tex, depth_uv, 0.0).r;
		if (is_sun) {
			unoccluded += (raw_d <= 1e-5) ? 1.0 : 0.0;
		} else {
			if (raw_d <= 1e-5) {
				unoccluded += 1.0;
			} else {
				vec4 clip = vec4(tap_uv * 2.0 - 1.0, raw_d, 1.0);
				vec4 view = params.inv_projection * clip;
				float scene_z = params.orthogonal != 0u ? mix(params.z_far, params.z_near, raw_d) : -view.z / max(view.w, 1e-8);
				unoccluded += (scene_z >= light_z - 0.15) ? 1.0 : 0.0;
			}
		}
	}

	float raw_vis = valid_taps > 0.0 ? (unoccluded / valid_taps) : 0.0;
	float prev_vis = params.reset != 0u ? raw_vis : texelFetch(vis_prev, ivec2(int(idx), 0), 0).r;
	float smooth_vis = mix(prev_vis, raw_vis, clamp(params.ema_alpha, 0.0, 1.0));
	if (raw_vis <= 0.0 && smooth_vis < 5e-4) {
		smooth_vis = 0.0;
	}
	imageStore(vis_curr, ivec2(int(idx), 0), vec4(smooth_vis, 0.0, 0.0, 0.0));
}
