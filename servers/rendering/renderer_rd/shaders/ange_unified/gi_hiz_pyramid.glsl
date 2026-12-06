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

#ifndef DEPTH_ONLY
void accum_first(ivec2 q, float z, float ndc_limit, vec2 inv_src_size, inout vec3 sum, inout float weight) {
	if (z <= 1e-5 || z < ndc_limit) {
		return;
	}
	vec2 uv = (vec2(q) + 0.5) * inv_src_size + params.resolved_uv_offset;
	vec3 color = max(textureLod(src_color, uv, 0.0).rgb * params.luminance_multiplier, vec3(0.0));
	float luma = dot(color, vec3(0.2126, 0.7152, 0.0722));
	// Identity up to 8, continuous unit slope at the knee, asymptote 16.
	float excess = max(luma - 8.0, 0.0);
	float new_luma = min(luma, 8.0) + 8.0 * excess / (8.0 + excess);
	color *= new_luma / max(luma, 1e-8);
	float w = 1.0 / (1.0 + new_luma);
	sum += color * w;
	weight += w;
}

void accum_mip(ivec2 q, float z, float depth_limit, inout vec3 sum, inout float weight) {
	if (z > depth_limit) {
		return;
	}
	vec3 color = texelFetch(src_color, q, 0).rgb;
	float w = 1.0 / (1.0 + dot(color, vec3(0.2126, 0.7152, 0.0722)));
	sum += color * w;
	weight += w;
}
#endif

void main() {
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	ivec2 size = imageSize(dst_depth);
	if (any(greaterThanEqual(p, size))) {
		return;
	}
	ivec2 src_size = textureSize(src_depth, 0);
	// Partition the full extent, including the final row/column on odd mips.
	ivec2 lo = 2 * p;
	ivec2 hi = mix(lo + 2, src_size, equal(p + 1, size));
	if (any(notEqual(size, max(src_size / 2, ivec2(1))))) {
		lo = p * src_size / size;
		hi = (p + 1) * src_size / size;
	}
	bool first = pc.level.x == 0;
	float closest = first ? 0.0 : SKY_DEPTH;
	bool quad = all(equal(hi - lo, ivec2(2)));
	vec4 depths = vec4(0.0);
	vec2 inv_src_size = 1.0 / vec2(src_size);
	if (quad) {
		// Gather returns offsets (0,1), (1,1), (1,0), (0,0).
		// Store row-major to reuse the exact source depths in the radiance loop.
		vec2 uv = vec2(lo + 1) * inv_src_size;
		depths = textureGather(src_depth, uv).wzxy;
		closest = first ? max(max(depths.x, depths.y), max(depths.z, depths.w)) :
				min(min(depths.x, depths.y), min(depths.z, depths.w));
	} else {
		for (int y = lo.y; y < hi.y; y++) {
			for (int x = lo.x; x < hi.x; x++) {
				float z = texelFetch(src_depth, ivec2(x, y), 0).r;
				closest = first ? max(closest, z) : min(closest, z);
			}
		}
	}
	if (first ? closest <= 1e-5 : closest >= SKY_DEPTH) {
		imageStore(dst_depth, p, vec4(SKY_DEPTH));
#ifndef DEPTH_ONLY
		imageStore(dst_color, p, vec4(0.0));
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
	vec3 sum = vec3(0.0);
	float weight = 0.0;
	if (quad) {
		if (first) {
			float ndc_limit = (params.proj[3][2] - depth_limit * params.proj[2][2]) /
					(params.proj[3][3] - depth_limit * params.proj[2][3]);
			accum_first(lo + ivec2(0, 0), depths.x, ndc_limit, inv_src_size, sum, weight);
			accum_first(lo + ivec2(1, 0), depths.y, ndc_limit, inv_src_size, sum, weight);
			accum_first(lo + ivec2(0, 1), depths.z, ndc_limit, inv_src_size, sum, weight);
			accum_first(lo + ivec2(1, 1), depths.w, ndc_limit, inv_src_size, sum, weight);
		} else {
			accum_mip(lo + ivec2(0, 0), depths.x, depth_limit, sum, weight);
			accum_mip(lo + ivec2(1, 0), depths.y, depth_limit, sum, weight);
			accum_mip(lo + ivec2(0, 1), depths.z, depth_limit, sum, weight);
			accum_mip(lo + ivec2(1, 1), depths.w, depth_limit, sum, weight);
		}
	} else {
		float ndc_limit = first ? ((params.proj[3][2] - depth_limit * params.proj[2][2]) /
				(params.proj[3][3] - depth_limit * params.proj[2][3])) : 0.0;
		for (int y = lo.y; y < hi.y; y++) {
			for (int x = lo.x; x < hi.x; x++) {
				ivec2 q = ivec2(x, y);
				float z = texelFetch(src_depth, q, 0).r;
				if (first) {
					accum_first(q, z, ndc_limit, inv_src_size, sum, weight);
				} else {
					accum_mip(q, z, depth_limit, sum, weight);
				}
			}
		}
	}
	imageStore(dst_color, p, vec4(sum / max(weight, 1e-8), 1.0));
#endif
}
