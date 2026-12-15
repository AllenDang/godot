#[compute]

#version 450

#VERSION_DEFINES

#include "gi_screen_common_inc.glsl"

layout(local_size_x = 8, local_size_y = 8) in;
layout(rg32ui, set = 0, binding = 0) uniform writeonly uimage2D guide;
layout(set = 0, binding = 1) uniform sampler2D depth_level;

shared float s_d[100];

void main() {
	ivec2 wg0 = ivec2(gl_WorkGroupID.xy) * 8;
	ivec2 local = ivec2(gl_LocalInvocationID.xy);
	ivec2 p = wg0 + local;
	ivec2 size = imageSize(guide);
	ivec2 hi = size - 1;
	float z = texelFetch(depth_level, clamp(p, ivec2(0), hi), 0).r;
	int ci = (local.y + 1) * 10 + (local.x + 1);
	s_d[ci] = z;

	uint lid = gl_LocalInvocationIndex;
	if (lid < 36u) {
		int hx, hy;
		if (lid < 10u) {
			hx = int(lid);
			hy = 0;
		} else if (lid < 20u) {
			hx = int(lid - 10u);
			hy = 9;
		} else if (lid < 28u) {
			hx = 0;
			hy = int(lid - 19u);
		} else {
			hx = 9;
			hy = int(lid - 27u);
		}
		ivec2 hp = clamp(wg0 + ivec2(hx - 1, hy - 1), ivec2(0), hi);
		s_d[hy * 10 + hx] = texelFetch(depth_level, hp, 0).r;
	}
	barrier();

	if (any(greaterThanEqual(p, size))) {
		return;
	}
	if (z >= SKY_DEPTH) {
		imageStore(guide, p, uvec4(0u, floatBitsToUint(z), 0u, 0u));
		return;
	}
	float dl = (p.x > 0) ? s_d[ci - 1] : z;
	float dr = (p.x < hi.x) ? s_d[ci + 1] : z;
	float du = (p.y > 0) ? s_d[ci - 10] : z;
	float dd = (p.y < hi.y) ? s_d[ci + 10] : z;

	vec2 inv_size = 1.0 / vec2(size);
	vec2 step_xy = params.uv_to_view_sb.xy * inv_size;
	vec2 u = fma((vec2(p) + 0.5) * inv_size, params.uv_to_view_sb.xy, params.uv_to_view_sb.zw);
	float p23 = params.proj[2][3];
	float p33 = params.proj[3][3];
	float cw = fma(-z, p23, p33);
	vec3 center = vec3(u * cw, -z);

	bool left = p.x > 0 && (p.x == hi.x || abs(dl - z) < abs(dr - z));
	bool up = p.y > 0 && (p.y == hi.y || abs(du - z) < abs(dd - z));

	float zx = left ? dl : dr;
	float cwx = fma(-zx, p23, p33);
	float ux = u.x + (left ? -step_xy.x : (p.x < hi.x ? step_xy.x : 0.0));
	vec3 dx = vec3(ux * cwx, u.y * cwx, -zx) - center;

	float zy = up ? du : dd;
	float cwy = fma(-zy, p23, p33);
	float uy = u.y + (up ? -step_xy.y : (p.y < hi.y ? step_xy.y : 0.0));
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
	imageStore(guide, p, uvec4(pack_guide_normal(res), floatBitsToUint(z), 0u, 0u));
}
