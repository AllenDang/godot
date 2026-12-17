#[compute]
#version 450
#VERSION_DEFINES

layout(local_size_x = 16, local_size_y = 16) in;
layout(set = 0, binding = 0) uniform sampler2D velocity_flat;
layout(set = 0, binding = 1, rgba16f) uniform writeonly image2D dst;
shared vec4 tile[256];

void main() {
	// Duplicating the edge leaves both extrema unchanged for partial tiles.
	ivec2 p = min(ivec2(gl_GlobalInvocationID.xy), textureSize(velocity_flat, 0) - 1);
	uint i = gl_LocalInvocationIndex;
	tile[i] = texelFetch(velocity_flat, p, 0).xyww;
	barrier();
	for (uint stride = 128u; stride > 0u; stride >>= 1u) {
		if (i < stride) {
			vec4 a = tile[i], b = tile[i + stride];
			tile[i] = vec4(a.w >= b.w ? a.xy : b.xy, min(a.z, b.z), max(a.w, b.w));
		}
		barrier();
	}
	if (i == 0u) {
		imageStore(dst, ivec2(gl_WorkGroupID.xy), vec4(tile[0].xyz, length(tile[0].xy)));
	}
}
