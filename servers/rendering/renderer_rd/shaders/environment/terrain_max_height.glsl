#[compute]

#version 450
#VERSION_DEFINES

layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 0) uniform sampler2D heights;
layout(r32f, set = 0, binding = 1) uniform writeonly image2D level_out;

void main() {
	ivec2 id = ivec2(gl_GlobalInvocationID.xy);
	ivec2 dst = imageSize(level_out);
	if (any(greaterThanEqual(id, dst))) {
		return;
	}
	ivec2 src = textureSize(heights, 0);
	// Copy mip 0. Include both overlapping footprints for odd terrain sizes.
	ivec2 lo = id * src / dst;
	ivec2 hi = ((id + 1) * src + dst - 1) / dst;
	float h = texelFetch(heights, lo, 0).r;
	for (int y = lo.y; y < hi.y; ++y) {
		for (int x = lo.x; x < hi.x; ++x) {
			h = max(h, texelFetch(heights, ivec2(x, y), 0).r);
		}
	}
	imageStore(level_out, id, vec4(h));
}
