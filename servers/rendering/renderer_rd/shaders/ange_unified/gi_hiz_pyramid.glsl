#[compute]

#version 450

#VERSION_DEFINES

#include "gi_screen_common_inc.glsl"

#ifdef FUSED_2MIP
layout(local_size_x = 16, local_size_y = 16) in;
#else
layout(local_size_x = 8, local_size_y = 8) in;
#endif
layout(set = 0, binding = 0, r32f) uniform writeonly image2D dst_depth;
#ifndef DEPTH_ONLY
layout(set = 0, binding = 1, rgba16f) uniform writeonly image2D dst_color;
#endif
layout(set = 0, binding = 2) uniform sampler2D src_depth;
#ifndef DEPTH_ONLY
layout(set = 0, binding = 3) uniform sampler2D src_color;
#endif
#ifdef FUSED_2MIP
layout(set = 0, binding = 5, r32f) uniform writeonly image2D dst_depth_1;
#ifndef DEPTH_ONLY
layout(set = 0, binding = 6, rgba16f) uniform writeonly image2D dst_color_1;
#endif
shared float s_z[17 * 17];
#ifndef DEPTH_ONLY
shared vec3 s_col[17 * 17];
#endif
#endif
layout(push_constant, std430) uniform PyramidPush { ivec4 level; } pc;

#ifndef DEPTH_ONLY
vec3 tone_compress_first(vec3 raw_rgb, out float out_w) {
	vec3 color = max(raw_rgb * params.luminance_multiplier, vec3(0.0));
	float luma = dot(color, vec3(0.2126, 0.7152, 0.0722));
	// Identity up to 8, continuous unit slope at the knee, asymptote 16.
	float excess = max(luma - 8.0, 0.0);
	float new_luma = min(luma, 8.0) + 8.0 * excess / (8.0 + excess);
	color *= new_luma / max(luma, 1e-8);
	out_w = 1.0 / (1.0 + new_luma);
	return color;
}

void accum_first(ivec2 q, float z, float ndc_limit, vec2 inv_src_size, bool zero_uv_off, inout vec3 sum, inout float weight) {
	if (z <= 1e-5 || z < ndc_limit) {
		return;
	}
	vec3 raw_rgb = zero_uv_off ? texelFetch(src_color, q, 0).rgb
			: textureLod(src_color, (vec2(q) + 0.5) * inv_src_size + params.resolved_uv_offset, 0.0).rgb;
	float w;
	vec3 color = tone_compress_first(raw_rgb, w);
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

void reduce_mip0_pixel(ivec2 p, ivec2 size, ivec2 src_size, vec2 inv_src_size, bool first, bool zero_uv_off, out float out_z, out vec3 out_col) {
	out_z = SKY_DEPTH;
	out_col = vec3(0.0);
	// Partition the full extent, including the final row/column on odd mips.
	ivec2 lo = 2 * p;
	ivec2 hi = mix(lo + 2, src_size, equal(p + 1, size));
	if (any(notEqual(size, max(src_size / 2, ivec2(1))))) {
		lo = p * src_size / size;
		hi = (p + 1) * src_size / size;
	}
	float closest = first ? 0.0 : SKY_DEPTH;
	bool quad = all(equal(hi - lo, ivec2(2)));
	vec4 depths = vec4(0.0);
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
	out_z = nearest_depth;
	imageStore(dst_depth, p, vec4(nearest_depth));
#ifndef DEPTH_ONLY
	// Keep radiance on the same depth layer as the conservative hit. A bright
	// background must not be averaged into a foreground column at coarse LODs.
	float depth_limit = nearest_depth * 1.04;
	vec3 sum = vec3(0.0);
	float weight = 0.0;
	if (quad) {
		// Issue all 4 src_color fetches unconditionally in one basic block so Adreno pipelines TP requests.
		if (first) {
			float ndc_limit = (params.proj[3][2] - depth_limit * params.proj[2][2]) /
					(params.proj[3][3] - depth_limit * params.proj[2][3]);
			vec3 c0, c1, c2, c3;
			if (zero_uv_off) {
				c0 = texelFetch(src_color, lo + ivec2(0, 0), 0).rgb;
				c1 = texelFetch(src_color, lo + ivec2(1, 0), 0).rgb;
				c2 = texelFetch(src_color, lo + ivec2(0, 1), 0).rgb;
				c3 = texelFetch(src_color, lo + ivec2(1, 1), 0).rgb;
			} else {
				vec2 uv00 = (vec2(lo) + 0.5) * inv_src_size + params.resolved_uv_offset;
				c0 = textureLod(src_color, uv00, 0.0).rgb;
				c1 = textureLod(src_color, uv00 + vec2(inv_src_size.x, 0.0), 0.0).rgb;
				c2 = textureLod(src_color, uv00 + vec2(0.0, inv_src_size.y), 0.0).rgb;
				c3 = textureLod(src_color, uv00 + inv_src_size, 0.0).rgb;
			}
			float w0, w1, w2, w3;
			c0 = tone_compress_first(c0, w0); w0 *= float(depths.x > 1e-5 && depths.x >= ndc_limit);
			c1 = tone_compress_first(c1, w1); w1 *= float(depths.y > 1e-5 && depths.y >= ndc_limit);
			c2 = tone_compress_first(c2, w2); w2 *= float(depths.z > 1e-5 && depths.z >= ndc_limit);
			c3 = tone_compress_first(c3, w3); w3 *= float(depths.w > 1e-5 && depths.w >= ndc_limit);
			sum = c0 * w0 + c1 * w1 + c2 * w2 + c3 * w3;
			weight = w0 + w1 + w2 + w3;
		} else {
			vec3 c0 = texelFetch(src_color, lo + ivec2(0, 0), 0).rgb;
			vec3 c1 = texelFetch(src_color, lo + ivec2(1, 0), 0).rgb;
			vec3 c2 = texelFetch(src_color, lo + ivec2(0, 1), 0).rgb;
			vec3 c3 = texelFetch(src_color, lo + ivec2(1, 1), 0).rgb;
			float w0 = float(depths.x <= depth_limit) / (1.0 + dot(c0, vec3(0.2126, 0.7152, 0.0722)));
			float w1 = float(depths.y <= depth_limit) / (1.0 + dot(c1, vec3(0.2126, 0.7152, 0.0722)));
			float w2 = float(depths.z <= depth_limit) / (1.0 + dot(c2, vec3(0.2126, 0.7152, 0.0722)));
			float w3 = float(depths.w <= depth_limit) / (1.0 + dot(c3, vec3(0.2126, 0.7152, 0.0722)));
			sum = c0 * w0 + c1 * w1 + c2 * w2 + c3 * w3;
			weight = w0 + w1 + w2 + w3;
		}
	} else {
		float ndc_limit = first ? ((params.proj[3][2] - depth_limit * params.proj[2][2]) /
				(params.proj[3][3] - depth_limit * params.proj[2][3])) : 0.0;
		for (int y = lo.y; y < hi.y; y++) {
			for (int x = lo.x; x < hi.x; x++) {
				ivec2 q = ivec2(x, y);
				float z = texelFetch(src_depth, q, 0).r;
				if (first) {
					accum_first(q, z, ndc_limit, inv_src_size, zero_uv_off, sum, weight);
				} else {
					accum_mip(q, z, depth_limit, sum, weight);
				}
			}
		}
	}
	out_col = sum / max(weight, 1e-8);
	imageStore(dst_color, p, vec4(out_col, 1.0));
#endif
}

void main() {
	ivec2 size = imageSize(dst_depth);
	ivec2 src_size = textureSize(src_depth, 0);
	vec2 inv_src_size = 1.0 / vec2(src_size);
	bool first = pc.level.x == 0;
	bool zero_uv_off = all(equal(params.resolved_uv_offset, vec2(0.0)));

#ifndef FUSED_2MIP
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	if (any(greaterThanEqual(p, size))) {
		return;
	}
	float z0;
	vec3 c0;
	reduce_mip0_pixel(p, size, src_size, inv_src_size, first, zero_uv_off, z0, c0);
#else
	ivec2 size1 = imageSize(dst_depth_1);
	ivec2 wg0 = ivec2(gl_WorkGroupID.xy) * 16;
	ivec2 local = ivec2(gl_LocalInvocationID.xy);
	ivec2 p0 = wg0 + local;
	float z0 = SKY_DEPTH;
	vec3 c0 = vec3(0.0);
	if (all(lessThan(p0, size))) {
		reduce_mip0_pixel(p0, size, src_size, inv_src_size, first, zero_uv_off, z0, c0);
	}
	s_z[local.y * 17 + local.x] = z0;
#ifndef DEPTH_ONLY
	s_col[local.y * 17 + local.x] = c0;
#endif
	// Handle odd-sized mip 0 tail row/column when size1 is a multiple of 8.
	bool extra_x = (wg0.x + 16 == size.x - 1);
	bool extra_y = (wg0.y + 16 == size.y - 1);
	if (extra_x && local.x == 0 && wg0.y + local.y < size.y) {
		float zx;
		vec3 cx;
		reduce_mip0_pixel(ivec2(wg0.x + 16, wg0.y + local.y), size, src_size, inv_src_size, first, zero_uv_off, zx, cx);
		s_z[local.y * 17 + 16] = zx;
#ifndef DEPTH_ONLY
		s_col[local.y * 17 + 16] = cx;
#endif
	}
	if (extra_y && local.y == 0 && wg0.x + local.x < size.x) {
		float zy;
		vec3 cy;
		reduce_mip0_pixel(ivec2(wg0.x + local.x, wg0.y + 16), size, src_size, inv_src_size, first, zero_uv_off, zy, cy);
		s_z[16 * 17 + local.x] = zy;
#ifndef DEPTH_ONLY
		s_col[16 * 17 + local.x] = cy;
#endif
	}
	if (extra_x && extra_y && local.x == 0 && local.y == 0) {
		float zxy;
		vec3 cxy;
		reduce_mip0_pixel(ivec2(wg0.x + 16, wg0.y + 16), size, src_size, inv_src_size, first, zero_uv_off, zxy, cxy);
		s_z[16 * 17 + 16] = zxy;
#ifndef DEPTH_ONLY
		s_col[16 * 17 + 16] = cxy;
#endif
	}
	barrier();

	if (local.x >= 8 || local.y >= 8) {
		return;
	}
	ivec2 p1 = ivec2(gl_WorkGroupID.xy) * 8 + local;
	if (any(greaterThanEqual(p1, size1))) {
		return;
	}
	ivec2 lo_l = 2 * local;
	ivec2 hi_l = mix(lo_l + 2, size - wg0, equal(p1 + 1, size1));
	float closest1 = SKY_DEPTH;
	for (int y = lo_l.y; y < hi_l.y; y++) {
		for (int x = lo_l.x; x < hi_l.x; x++) {
			closest1 = min(closest1, s_z[y * 17 + x]);
		}
	}
	if (closest1 >= SKY_DEPTH) {
		imageStore(dst_depth_1, p1, vec4(SKY_DEPTH));
#ifndef DEPTH_ONLY
		imageStore(dst_color_1, p1, vec4(0.0));
#endif
		return;
	}
	imageStore(dst_depth_1, p1, vec4(closest1));
#ifndef DEPTH_ONLY
	float depth_limit1 = closest1 * 1.04;
	vec3 sum1 = vec3(0.0);
	float weight1 = 0.0;
	for (int y = lo_l.y; y < hi_l.y; y++) {
		for (int x = lo_l.x; x < hi_l.x; x++) {
			int idx = y * 17 + x;
			if (s_z[idx] <= depth_limit1) {
				vec3 col = s_col[idx];
				float w = 1.0 / (1.0 + dot(col, vec3(0.2126, 0.7152, 0.0722)));
				sum1 += col * w;
				weight1 += w;
			}
		}
	}
	imageStore(dst_color_1, p1, vec4(sum1 / max(weight1, 1e-8), 1.0));
#endif
#endif
}
