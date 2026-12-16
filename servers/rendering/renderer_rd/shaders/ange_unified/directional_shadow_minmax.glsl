#[compute]

#version 450

#VERSION_DEFINES

layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 0) uniform sampler2D source;
layout(set = 0, binding = 1, rg32f) uniform writeonly image2D target;

vec2 merge_bounds(vec2 a, vec2 b) {
	return vec2(min(a.x, b.x), max(a.y, b.y));
}

#ifdef DILATE
void main() {
	ivec2 tile = ivec2(gl_GlobalInvocationID.xy);
	ivec2 size = textureSize(source, 0);
	if (any(greaterThanEqual(tile, size))) {
		return;
	}
	vec2 bounds = vec2(1.0, 0.0);
	for (int y = -1; y <= 1; y++) {
		for (int x = -1; x <= 1; x++) {
			ivec2 neighbor = clamp(tile + ivec2(x, y), ivec2(0), size - 1);
			bounds = merge_bounds(bounds, texelFetch(source, neighbor, 0).rg);
		}
	}
	imageStore(target, tile, vec4(bounds, 0.0, 0.0));
}
#else
shared vec2 ranges[64];

void main() {
	// One group per 16x16 tile. Use exact texel loads even on compressed depth attachments.
	ivec2 last = textureSize(source, 0) - 1;
	ivec2 p = ivec2(gl_GlobalInvocationID.xy) * 2;
	float a = texelFetch(source, min(p, last), 0).r;
	float b = texelFetch(source, min(p + ivec2(1, 0), last), 0).r;
	float c = texelFetch(source, min(p + ivec2(0, 1), last), 0).r;
	float d = texelFetch(source, min(p + ivec2(1, 1), last), 0).r;
	uint lane = gl_LocalInvocationIndex;
	ranges[lane] = vec2(min(min(a, b), min(c, d)), max(max(a, b), max(c, d)));
	for (uint stride = 16u; stride > 0u; stride >>= 2u) {
		barrier();
		if (lane < stride) {
			vec2 lo = merge_bounds(ranges[lane], ranges[lane + stride]);
			vec2 hi = merge_bounds(ranges[lane + 2u * stride], ranges[lane + 3u * stride]);
			ranges[lane] = merge_bounds(lo, hi);
		}
	}
	if (lane == 0u) {
		imageStore(target, ivec2(gl_WorkGroupID.xy), vec4(ranges[0], 0.0, 0.0));
	}
}
#endif
