#[compute]

#version 450

#VERSION_DEFINES

#include "gi_screen_common_inc.glsl"

layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba32f, set = 0, binding = 0) uniform writeonly image2D guide;
layout(set = 0, binding = 1) uniform sampler2D depth_level;

void main() {
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	ivec2 size = imageSize(guide);
	if (any(greaterThanEqual(p, size))) {
		return;
	}
	// The depth view exposes one mip with clamp-to-edge sampling. Gather at
	// opposite texel corners to cover the five-point stencil without filtering.
	vec2 inv_size = 1.0 / vec2(size);
	vec4 upper_left = textureGather(depth_level, vec2(p) * inv_size);
	float z = upper_left.y;
	if (z >= SKY_DEPTH) {
		imageStore(guide, p, vec4(0.0, 0.0, 0.0, z));
		return;
	}
	ivec2 hi = size - 1;
	vec4 lower_right = textureGather(depth_level, vec2(p + 1) * inv_size);
	float dl = upper_left.x, dr = lower_right.z;
	float du = upper_left.z, dd = lower_right.x;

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
	imageStore(guide, p, vec4(res, z));
}
