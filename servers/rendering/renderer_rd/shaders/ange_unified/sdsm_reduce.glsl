#[compute]

#version 450

#VERSION_DEFINES

layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 0) uniform sampler2D receiver_depth;
layout(set = 0, binding = 1, std430) writeonly buffer ReceiverRanges {
	vec2 tiles[];
};
layout(push_constant, std430) uniform Params {
	vec4 inverse_z;
}
params;

shared vec2 bounds[64];

void main() {
	ivec2 size = textureSize(receiver_depth, 0);
	ivec2 p = (ivec2(gl_GlobalInvocationID.xy) * 2 + 1) * size / 64;
	float z = texelFetch(receiver_depth, p, 0).r;
	vec2 range = vec2(3.402823e38, 0.0);
	if (z > 1e-5) {
		float depth = -(params.inverse_z.x * z + params.inverse_z.y) / (params.inverse_z.z * z + params.inverse_z.w);
		if (depth > 0.0 && !isinf(depth)) {
			range = vec2(depth);
		}
	}
	uint lane = gl_LocalInvocationIndex;
	bounds[lane] = range;
	barrier();
	for (uint stride = 32u; stride > 0u; stride >>= 1u) {
		if (lane < stride) {
			vec2 other = bounds[lane + stride];
			bounds[lane] = vec2(min(bounds[lane].x, other.x), max(bounds[lane].y, other.y));
		}
		barrier();
	}
	if (lane == 0u) {
		tiles[gl_WorkGroupID.y * 4u + gl_WorkGroupID.x] = bounds[0];
	}
}
