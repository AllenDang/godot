#[compute]

#version 450

#VERSION_DEFINES

#include "gi_screen_common_inc.glsl"

layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 0, r32f) uniform writeonly image2D dst_depth;
#ifndef DEPTH_ONLY
layout(set = 0, binding = 1, rgba16f) uniform writeonly image2D dst_color;
#endif
layout(set = 0, binding = 2) uniform sampler2D src_depth;
#ifndef DEPTH_ONLY
layout(set = 0, binding = 3) uniform sampler2D src_color;
#endif
layout(push_constant, std430) uniform PyramidPush { ivec4 level; } pc;

void main() {
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	ivec2 size = imageSize(dst_depth);
	if (any(greaterThanEqual(p, size))) {
		return;
	}
	ivec2 src_size = textureSize(src_depth, 0);
	// Partition the full extent, including the final row/column on odd mips.
	ivec2 lo = p * src_size / size;
	ivec2 hi = (p + 1) * src_size / size;
	bool first = pc.level.x == 0;
	float closest = first ? 0.0 : SKY_DEPTH;
	for (int y = lo.y; y < hi.y; y++) {
		for (int x = lo.x; x < hi.x; x++) {
			float z = texelFetch(src_depth, ivec2(x, y), 0).r;
			closest = first ? max(closest, z) : min(closest, z);
		}
	}
	if (first ? closest <= 1e-5 : closest >= SKY_DEPTH) {
		imageStore(dst_depth, p, vec4(SKY_DEPTH));
#ifndef DEPTH_ONLY
		imageStore(dst_color, p, vec4(0));
#endif
		return;
	}
	float nearest_depth = closest;
	if (first) {
		nearest_depth = -(params.inv_proj[2][2] * closest + params.inv_proj[3][2]) /
				(params.inv_proj[2][3] * closest + params.inv_proj[3][3]);
	}
	imageStore(dst_depth, p, vec4(nearest_depth));
#ifndef DEPTH_ONLY
	// Keep radiance on the same depth layer as the conservative hit. A bright
	// background must not be averaged into a foreground column at coarse LODs.
	float depth_limit = nearest_depth * 1.04;
	float ndc_limit = (params.proj[3][2] - depth_limit * params.proj[2][2]) /
			(params.proj[3][3] - depth_limit * params.proj[2][3]);
	vec3 sum = vec3(0);
	float weight = 0.0;
	for (int y = lo.y; y < hi.y; y++) {
		for (int x = lo.x; x < hi.x; x++) {
			ivec2 q = ivec2(x, y);
			float z = texelFetch(src_depth, q, 0).r;
			if (first ? (z <= 1e-5 || z < ndc_limit) : z > depth_limit) {
				continue;
			}
			vec3 color;
			if (first) {
				vec2 uv = (vec2(q) + 0.5) / vec2(src_size) + params.resolved_uv_offset;
				color = max(textureLod(src_color, uv, 0.0).rgb * params.luminance_multiplier, vec3(0));
				float luma = dot(color, vec3(0.2126, 0.7152, 0.0722));
				// Identity up to 8, continuous unit slope at the knee, asymptote 16.
				float excess = max(luma - 8.0, 0.0);
				color *= (min(luma, 8.0) + 8.0 * excess / (8.0 + excess)) / max(luma, 1e-8);
			} else {
				color = texelFetch(src_color, q, 0).rgb;
			}
			float w = 1.0 / (1.0 + dot(color, vec3(0.2126, 0.7152, 0.0722)));
			sum += color * w;
			weight += w;
		}
	}
	imageStore(dst_color, p, vec4(sum / max(weight, 1e-8), 1));
#endif
}
