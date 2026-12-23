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

layout(push_constant, std430) uniform GuidePush {
	ivec4 pc_level;
}
pc;

void main() {
	ivec2 hi = params.mip_size_hi[pc.pc_level.x].zw;
	ivec2 p = min(ivec2(gl_FragCoord.xy), hi);
	vec2 inv_size = intBitsToFloat(pc.pc_level.yz);
	// Gather order is bottom-left, bottom-right, top-right, top-left.
	// Center the two footprints at opposite corners of p. The sampler clamps at the edges.
	vec4 g_tl = textureGather(depth_level, vec2(p) * inv_size, 0);
	float z = g_tl.y;
	if (z >= SKY_DEPTH) {
		out_guide = uvec2(0u, floatBitsToUint(z));
		return;
	}
	vec4 g_br = textureGather(depth_level, vec2(p + 1) * inv_size, 0);
	float dl = g_tl.x;
	float dr = g_br.z;
	float du = g_tl.z;
	float dd = g_br.x;

	// Preserve the original UV rounding before the FMA. Reassociating with mip_sb
	// can move a reconstructed normal across a packSnorm4x8 quantization boundary.
	vec2 step_xy = params.uv_to_view_sb.xy * inv_size;
	vec2 u = fma((vec2(p) + 0.5) * inv_size, params.uv_to_view_sb.xy, params.uv_to_view_sb.zw);
	bool left = p.x > 0 && (p.x == hi.x || abs(dl - z) < abs(dr - z));
	bool up = p.y > 0 && (p.y == hi.y || abs(du - z) < abs(dd - z));
	float zx = left ? dl : dr;
	float zy = up ? du : dd;
	float sx = left ? -step_xy.x : (p.x < hi.x ? step_xy.x : 0.0);
	float sy = up ? -step_xy.y : (p.y < hi.y ? step_xy.y : 0.0);
	vec3 res;
	if (params.proj[2][3] == -1.0 && params.proj[3][3] == 0.0) {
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
	out_guide = uvec2(pack_guide_normal(res), floatBitsToUint(z));
}
