#[vertex]

#version 450

#VERSION_DEFINES

void main() {
	vec2 pos;
	if (gl_VertexIndex == 0) {
		pos = vec2(-1.0, -1.0);
	} else if (gl_VertexIndex == 1) {
		pos = vec2(-1.0, 3.0);
	} else {
		pos = vec2(3.0, -1.0);
	}
	gl_Position = vec4(pos, 0.0, 1.0);
}

#[fragment]

#version 450

#VERSION_DEFINES

#include "gi_screen_common_inc.glsl"

layout(location = 0) out uvec2 out_guide;
layout(set = 0, binding = 1) uniform sampler2D depth_level;

void main() {
	ivec2 size = textureSize(depth_level, 0);
	ivec2 hi = size - 1;
	ivec2 p = min(ivec2(gl_FragCoord.xy), hi);
	float z = texelFetch(depth_level, p, 0).r;
	if (z >= SKY_DEPTH) {
		out_guide = uvec2(0u, floatBitsToUint(z));
		return;
	}
	float dl = (p.x > 0) ? texelFetch(depth_level, ivec2(p.x - 1, p.y), 0).r : z;
	float dr = (p.x < hi.x) ? texelFetch(depth_level, ivec2(p.x + 1, p.y), 0).r : z;
	float du = (p.y > 0) ? texelFetch(depth_level, ivec2(p.x, p.y - 1), 0).r : z;
	float dd = (p.y < hi.y) ? texelFetch(depth_level, ivec2(p.x, p.y + 1), 0).r : z;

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
	out_guide = uvec2(pack_guide_normal(res), floatBitsToUint(z));
}
