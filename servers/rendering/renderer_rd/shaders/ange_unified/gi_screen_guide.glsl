#[compute]

#version 450

#VERSION_DEFINES

#include "gi_screen_common_inc.glsl"

layout(local_size_x = 16, local_size_y = 8) in;
layout(rgba32f, set = 0, binding = 0) uniform writeonly image2D guide;
layout(set = 0, binding = 1) uniform sampler2D depth_level;

// 16x8 tile + 1-texel border = 18x10 LDS tile (720 B); cuts global depth fetches from 5.0 -> 1.41/pixel.
shared float s_z[180];

void main() {
	ivec2 size = imageSize(guide);
	ivec2 hi = size - 1;
	ivec2 origin = ivec2(gl_WorkGroupID.xy) * ivec2(16, 8);
	int lane = int(gl_LocalInvocationIndex);
	for (int i = lane; i < 180; i += 128) {
		ivec2 q = clamp(origin + ivec2(i % 18, i / 18) - 1, ivec2(0), hi);
		s_z[i] = texelFetch(depth_level, q, 0).r;
	}
	barrier();

	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	if (any(greaterThanEqual(p, size))) {
		return;
	}
	ivec2 local = ivec2(gl_LocalInvocationID.xy);
	int c = (local.y + 1) * 18 + (local.x + 1);
	float z = s_z[c];
	if (z >= SKY_DEPTH) {
		imageStore(guide, p, vec4(0.0, 0.0, 0.0, z));
		return;
	}
	float dl = s_z[c - 1], dr = s_z[c + 1];
	float du = s_z[c - 18], dd = s_z[c + 18];

	vec2 inv_size = 1.0 / vec2(size);
	vec2 step_xy = params.uv_to_view_sb.xy * inv_size;
	vec2 u = fma((vec2(p) + 0.5) * inv_size, params.uv_to_view_sb.xy, params.uv_to_view_sb.zw);
	float p23 = params.proj[2][3];
	float p33 = params.proj[3][3];
	float cw = fma(-z, p23, p33);
	vec3 center = vec3(u * cw, -z);

	bool has_l = p.x > 0;
	bool has_r = p.x < hi.x;
	bool has_u = p.y > 0;
	bool has_d = p.y < hi.y;
	bool left = has_l && (!has_r || abs(dl - z) < abs(dr - z));
	bool up = has_u && (!has_d || abs(du - z) < abs(dd - z));

	float zx = left ? dl : dr;
	float cwx = fma(-zx, p23, p33);
	float ux = u.x + (left ? -step_xy.x : (has_r ? step_xy.x : 0.0));
	vec3 dx = vec3(ux * cwx, u.y * cwx, -zx) - center;

	float zy = up ? du : dd;
	float cwy = fma(-zy, p23, p33);
	float uy = u.y + (up ? -step_xy.y : (has_d ? step_xy.y : 0.0));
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
	imageStore(guide, p, vec4(res, z));
}
