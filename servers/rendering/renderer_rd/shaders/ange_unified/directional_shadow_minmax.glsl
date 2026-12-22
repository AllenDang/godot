#[compute]

#version 450

#VERSION_DEFINES

layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 0) uniform sampler2D source;
layout(set = 0, binding = 1, rg32f) uniform writeonly image2D target;

layout(push_constant, std430) uniform Params {
	ivec2 atlas_last;
	ivec2 tile_size;
	ivec2 quadrant_tiles;
}
pc;

vec2 merge_bounds(vec2 a, vec2 b) {
	return vec2(min(a.x, b.x), max(a.y, b.y));
}

#ifdef DILATE
void main() {
	ivec2 tile = ivec2(gl_GlobalInvocationID.xy);
	if (any(greaterThanEqual(tile, pc.tile_size))) {
		return;
	}
	ivec2 first = (tile / pc.quadrant_tiles) * pc.quadrant_tiles;
	ivec2 last = first + pc.quadrant_tiles - 1;
	vec2 bounds = vec2(1.0, 0.0);
	for (int y = -1; y <= 1; y++) {
		for (int x = -1; x <= 1; x++) {
			ivec2 neighbor = clamp(tile + ivec2(x, y), first, last);
			bounds = merge_bounds(bounds, texelFetch(source, neighbor, 0).rg);
		}
	}
	imageStore(target, tile, vec4(bounds, 0.0, 0.0));
}
#else
shared vec2 ranges[64];

void main() {
	// One group per 8x8 tile. Replicate edge texels in partial tiles.
	ivec2 p = min(ivec2(gl_GlobalInvocationID.xy), pc.atlas_last);
	uint lane = gl_LocalInvocationIndex;
	ranges[lane] = vec2(texelFetch(source, p, 0).r);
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
