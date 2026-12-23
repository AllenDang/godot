#[compute]

#version 450

#VERSION_DEFINES

layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

layout(set = 0, binding = 0) uniform sampler2D src_depth;
layout(set = 0, binding = 1, rg32f) uniform writeonly image2D dst_4;
layout(set = 0, binding = 2, rg32f) uniform writeonly image2D dst_8;
layout(set = 0, binding = 3, rg32f) uniform writeonly image2D dst_16;
layout(set = 0, binding = 4, rg32f) uniform writeonly image2D dst_32;

shared vec2 s_minmax[8][8];

vec2 combine(vec2 a, vec2 b) {
	return vec2(min(a.x, b.x), max(a.y, b.y));
}

vec2 reduce_quad(ivec2 p, int stride) {
	return combine(combine(s_minmax[p.y][p.x], s_minmax[p.y][p.x + stride]),
			combine(s_minmax[p.y + stride][p.x], s_minmax[p.y + stride][p.x + stride]));
}

void main() {
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	ivec2 local = ivec2(gl_LocalInvocationID.xy);
	ivec2 limit = textureSize(src_depth, 0) - 1;
	vec2 mm = vec2(1.0, 0.0);
	for (int y = 0; y < 4; y++) {
		for (int x = 0; x < 4; x++) {
			ivec2 q = min(p * 4 + ivec2(x, y), limit);
			mm = combine(mm, vec2(texelFetch(src_depth, q, 0).r));
		}
	}
	imageStore(dst_4, p, vec4(mm, 0.0, 0.0));
	s_minmax[local.y][local.x] = mm;
	barrier();

	// Each disjoint quad writes back only to its own top-left slot.
	if ((local & 1) == ivec2(0)) {
		mm = reduce_quad(local, 1);
		imageStore(dst_8, p >> 1, vec4(mm, 0.0, 0.0));
		s_minmax[local.y][local.x] = mm;
	}
	barrier();

	if ((local & 3) == ivec2(0)) {
		mm = reduce_quad(local, 2);
		imageStore(dst_16, p >> 2, vec4(mm, 0.0, 0.0));
		s_minmax[local.y][local.x] = mm;
	}
	barrier();

	if (local == ivec2(0)) {
		imageStore(dst_32, p >> 3, vec4(reduce_quad(local, 4), 0.0, 0.0));
	}
}
