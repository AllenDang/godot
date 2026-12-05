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
	float z = texelFetch(depth_level, p, 0).r;
	vec3 pos = view_position((vec2(p) + 0.5) / vec2(size), z);
	imageStore(guide, p, vec4(z < SKY_DEPTH ? depth_normal(depth_level, p, 0, pos) : vec3(0), z));
}
