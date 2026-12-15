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
	vec4 uv_to_view_sb;
	vec4 mip_sb[5];
	ivec4 mip_size_hi[5];
}
params;

const float SKY_DEPTH = 1e6;

// Pack a unit normal (10-10-10 symmetric: -1/0/+1 exact, <= 0.056 deg error) + bit-exact FP32 depth
// into RG32_UINT (8 B/texel vs 16 B/texel RGBA32F -> -50% VRAM & bandwidth across Screen GI passes).
uvec2 pack_surface_guide(vec3 n, float z) {
	uvec3 q = uvec3(round(clamp(n * 0.5 + 0.5, vec3(0.0), vec3(1.0)) * 1022.0));
	return uvec2(q.x | (q.y << 10u) | (q.z << 20u), floatBitsToUint(z));
}

vec3 view_position(vec2 uv, float depth) {
	// Affine unprojection exact for perspective, asymmetric frustum, and orthogonal projections.
	float clip_w = fma(-depth, params.proj[2][3], params.proj[3][3]);
	return vec3(fma(uv, params.uv_to_view_sb.xy, params.uv_to_view_sb.zw) * clip_w, -depth);
}

vec3 view_position_mip(ivec2 texel, int lod, float depth) {
	vec4 sb = params.mip_sb[lod];
	float clip_w = fma(-depth, params.proj[2][3], params.proj[3][3]);
	return vec3(fma(vec2(texel), sb.xy, sb.zw) * clip_w, -depth);
}

vec3 depth_normal(sampler2D depths, ivec2 p, int lod, vec3 center) {
	ivec2 size = textureSize(depths, lod);
	ivec2 hi = size - 1;
	ivec2 l = max(p - ivec2(1, 0), ivec2(0)), r = min(p + ivec2(1, 0), hi);
	ivec2 u_c = max(p - ivec2(0, 1), ivec2(0)), d_c = min(p + ivec2(0, 1), hi);
	float dl = texelFetch(depths, l, lod).r, dr = texelFetch(depths, r, lod).r;
	float du = texelFetch(depths, u_c, lod).r, dd = texelFetch(depths, d_c, lod).r;
	float z = -center.z;
	bool left = l.x != p.x && (r.x == p.x || abs(dl - z) < abs(dr - z));
	bool up = u_c.y != p.y && (d_c.y == p.y || abs(du - z) < abs(dd - z));
	vec2 inv_size = 1.0 / vec2(size);
	vec2 step_xy = params.uv_to_view_sb.xy * inv_size;
	vec2 u = fma((vec2(p) + 0.5) * inv_size, params.uv_to_view_sb.xy, params.uv_to_view_sb.zw);
	float p23 = params.proj[2][3];
	float p33 = params.proj[3][3];
	float zx = left ? dl : dr;
	float cwx = fma(-zx, p23, p33);
	float ux = u.x + (left ? -step_xy.x : (r.x != p.x ? step_xy.x : 0.0));
	vec3 dx = vec3(ux * cwx, u.y * cwx, -zx) - center;
	float zy = up ? du : dd;
	float cwy = fma(-zy, p23, p33);
	float uy = u.y + (up ? -step_xy.y : (d_c.y != p.y ? step_xy.y : 0.0));
	vec3 dy = vec3(u.x * cwy, uy * cwy, -zy) - center;
	vec3 n = cross(left ? -dx : dx, up ? dy : -dy);
	float len2 = dot(n, n);
	if (len2 > 1e-16) {
		float facing = p23 == 0.0 ? n.z : -dot(n, center);
		return n * ((facing < 0.0 ? -1.0 : 1.0) * inversesqrt(len2));
	}
	return p23 == 0.0 ? vec3(0.0, 0.0, 1.0) : normalize(-center);
}
