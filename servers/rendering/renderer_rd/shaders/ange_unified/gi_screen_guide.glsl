#[compute]

#version 450

#VERSION_DEFINES

#include "gi_screen_common_inc.glsl"

layout(local_size_x = 16, local_size_y = 8) in;
layout(rg32ui, set = 0, binding = 0) uniform writeonly uimage2D guide;
layout(set = 0, binding = 1) uniform sampler2D depth_level;

void main() {
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	ivec2 size = imageSize(guide);
	if (any(greaterThanEqual(p, size))) {
		return;
	}
	float z = texelFetch(depth_level, p, 0).r;
	if (z >= SKY_DEPTH) {
		imageStore(guide, p, uvec4(0u, floatBitsToUint(z), 0u, 0u));
		return;
	}
	ivec2 hi = size - 1;
	ivec2 l = max(p - ivec2(1, 0), ivec2(0));
	ivec2 r = min(p + ivec2(1, 0), hi);
	ivec2 u_c = max(p - ivec2(0, 1), ivec2(0));
	ivec2 d_c = min(p + ivec2(0, 1), hi);
	float dl = texelFetch(depth_level, l, 0).r;
	float dr = texelFetch(depth_level, r, 0).r;
	float du = texelFetch(depth_level, u_c, 0).r;
	float dd = texelFetch(depth_level, d_c, 0).r;

	vec2 inv_size = 1.0 / vec2(size);
	vec2 step_xy = params.uv_to_view_sb.xy * inv_size;
	vec2 u = fma((vec2(p) + 0.5) * inv_size, params.uv_to_view_sb.xy, params.uv_to_view_sb.zw);
	float p23 = params.proj[2][3];
	float p33 = params.proj[3][3];
	float cw = fma(-z, p23, p33);
	vec3 center = vec3(u * cw, -z);

	bool left = l.x != p.x && (r.x == p.x || abs(dl - z) < abs(dr - z));
	bool up = u_c.y != p.y && (d_c.y == p.y || abs(du - z) < abs(dd - z));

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
	vec3 res;
	if (len2 > 1e-16) {
		float facing = p23 == 0.0 ? n.z : -dot(n, center);
		res = n * ((facing < 0.0 ? -1.0 : 1.0) * inversesqrt(len2));
	} else {
		res = p23 == 0.0 ? vec3(0.0, 0.0, 1.0) : normalize(-center);
	}
	imageStore(guide, p, uvec4(pack_surface_guide(res, z), 0u, 0u));
}
