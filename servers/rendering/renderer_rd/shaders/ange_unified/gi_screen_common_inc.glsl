// All positions here use the camera which produced the input depth.
layout(set = 0, binding = 4, std140) uniform ScreenGiParams {
	mat4 proj;
	mat4 inv_proj;
	mat4 camera_to_world;
	mat4 view_to_history_clip;
	vec4 history_depth_row;
	float radius;
	float feedback_gain;
	float luminance_multiplier;
	int max_lod;
	vec2 resolved_uv_offset;
	int history_valid;
	int slice_count;
	int step_count;
	int use_bent;
	int use_spatial_filter;
	int padding;
} params;

const float SKY_DEPTH = 1e6;

vec3 view_position(vec2 uv, float depth) {
	// Project -depth first, so inverse projection works for asymmetric frusta and ortho.
	float clip_w = params.proj[3][3] - depth * params.proj[2][3];
	vec4 h = params.inv_proj * vec4((uv * 2.0 - 1.0) * clip_w,
			params.proj[3][2] - depth * params.proj[2][2], clip_w);
	return vec3(h.xy, -depth);
}

vec3 depth_normal(sampler2D depths, ivec2 p, int lod, vec3 center) {
	ivec2 size = textureSize(depths, lod);
	ivec2 hi = size - 1;
	ivec2 l = max(p - ivec2(1, 0), ivec2(0)), r = min(p + ivec2(1, 0), hi);
	ivec2 u = max(p - ivec2(0, 1), ivec2(0)), d = min(p + ivec2(0, 1), hi);
	float dl = texelFetch(depths, l, lod).r, dr = texelFetch(depths, r, lod).r;
	float du = texelFetch(depths, u, lod).r, dd = texelFetch(depths, d, lod).r;
	bool left = l.x != p.x && (r.x == p.x || abs(dl + center.z) < abs(dr + center.z));
	bool up = u.y != p.y && (d.y == p.y || abs(du + center.z) < abs(dd + center.z));
	vec3 dx = view_position((vec2(left ? l : r) + 0.5) / vec2(size), left ? dl : dr) - center;
	vec3 dy = view_position((vec2(up ? u : d) + 0.5) / vec2(size), up ? du : dd) - center;
	vec3 n = cross(left ? -dx : dx, up ? dy : -dy);
	vec3 v = params.proj[2][3] == 0.0 ? vec3(0, 0, 1) : normalize(-center);
	float len = length(n);
	return len > 1e-8 ? n * ((dot(n, v) < 0.0 ? -1.0 : 1.0) / len) : v;
}
