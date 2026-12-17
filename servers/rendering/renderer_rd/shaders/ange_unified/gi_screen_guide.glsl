#[compute]

#version 450

#VERSION_DEFINES

#include "gi_screen_common_inc.glsl"

layout(local_size_x = 16, local_size_y = 8) in;
layout(constant_id = 0) const uint sc_guide_flags = 0u;
const bool SC_G_PERSP_STD = (sc_guide_flags & 1u) != 0u;
layout(rg32ui, set = 0, binding = 0) uniform writeonly uimage2D guide;
layout(set = 0, binding = 1) uniform sampler2D depth_level;

void main() {
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	ivec2 size = imageSize(guide);
	if (any(greaterThanEqual(p, size))) {
		return;
	}
	vec2 inv_size = 1.0 / vec2(size);
	// Two textureGather taps (CLAMP_TO_EDGE nearest sampler) fetch all 5 cross depths bit-exactly:
	// g0 at vec2(p)*inv_size -> .x=(p.x-1,p.y), .y=(p.x,p.y), .z=(p.x,p.y-1);
	// g1 at vec2(p+1)*inv_size -> .x=(p.x,p.y+1), .z=(p.x+1,p.y). Sky exits before g1.
	vec4 g0 = textureGather(depth_level, vec2(p) * inv_size, 0);
	float z = g0.y;
	if (z >= SKY_DEPTH) {
		imageStore(guide, p, uvec4(0u, floatBitsToUint(z), 0u, 0u));
		return;
	}
	vec4 g1 = textureGather(depth_level, vec2(p + 1) * inv_size, 0);
	float dl = g0.x;
	float dr = g1.z;
	float du = g0.z;
	float dd = g1.x;

	ivec2 hi = size - 1;
	vec2 step_xy = params.uv_to_view_sb.xy * inv_size;
	vec2 u = fma((vec2(p) + 0.5) * inv_size, params.uv_to_view_sb.xy, params.uv_to_view_sb.zw);
	bool left = p.x > 0 && (p.x == hi.x || abs(dl - z) < abs(dr - z));
	bool up = p.y > 0 && (p.y == hi.y || abs(du - z) < abs(dd - z));
	float zx = left ? dl : dr;
	float zy = up ? du : dd;
	float sx = left ? -step_xy.x : (p.x < hi.x ? step_xy.x : 0.0);
	float sy = up ? -step_xy.y : (p.y < hi.y ? step_xy.y : 0.0);
	vec3 res;
	if (SC_G_PERSP_STD) {
		// Exact cross(dx, dy) for center = vec3(u * z, -z); flip to face camera (z * px * py >= 0).
		float dzx = zx - z;
		float dzy = zy - z;
		float px = sx * zx;
		float py = sy * zy;
		float nx = dzx * py;
		float ny = dzy * px;
		float nz = u.x * nx + u.y * ny + px * py;
		vec3 c = vec3(nx, ny, nz);
		float len2 = dot(c, c);
		if (len2 > 1e-16) {
			float sgn = (px * py < 0.0) ? -1.0 : 1.0;
			res = c * (sgn * inversesqrt(len2));
		} else {
			res = normalize(vec3(-u, 1.0));
		}
	} else {
		float p23 = params.proj[2][3];
		float p33 = params.proj[3][3];
		float cw = fma(-z, p23, p33);
		vec3 center = vec3(u * cw, -z);
		float cwx = fma(-zx, p23, p33);
		vec3 dx = vec3((u.x + sx) * cwx, u.y * cwx, -zx) - center;
		float cwy = fma(-zy, p23, p33);
		vec3 dy = vec3(u.x * cwy, (u.y + sy) * cwy, -zy) - center;
		vec3 n = cross(left ? -dx : dx, up ? dy : -dy);
		float len2 = dot(n, n);
		if (len2 > 1e-16) {
			float facing = (p23 == 0.0) ? n.z : -dot(n, center);
			res = n * ((facing < 0.0 ? -1.0 : 1.0) * inversesqrt(len2));
		} else {
			res = (p23 == 0.0) ? vec3(0.0, 0.0, 1.0) : normalize(-center);
		}
	}
	imageStore(guide, p, uvec4(pack_surface_guide(res, z), 0u, 0u));
}
