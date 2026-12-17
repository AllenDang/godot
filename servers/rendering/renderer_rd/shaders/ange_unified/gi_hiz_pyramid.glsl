#[compute]

#version 450

#VERSION_DEFINES

#include "../half_inc.glsl"
#include "gi_screen_common_inc.glsl"

#ifdef FUSED_2MIP
layout(local_size_x = 16, local_size_y = 16) in;
#else
layout(local_size_x = 8, local_size_y = 8) in;
#endif
layout(set = 0, binding = 0, r32f) uniform writeonly image2D dst_depth;
#ifndef DEPTH_ONLY
layout(set = 0, binding = 1, RADIANCE_FORMAT) uniform writeonly image2D dst_color;
#endif
layout(set = 0, binding = 2) uniform sampler2D src_depth;
#ifndef DEPTH_ONLY
layout(set = 0, binding = 3) uniform sampler2D src_color;
layout(set = 0, binding = 8) uniform sampler2D history_exposure;
#endif
#ifdef FUSED_2MIP
layout(set = 0, binding = 5, r32f) uniform writeonly image2D dst_depth_1;
#ifndef DEPTH_ONLY
layout(set = 0, binding = 6, RADIANCE_FORMAT) uniform writeonly image2D dst_color_1;
#endif
shared float s_z[17 * 17];
#ifndef DEPTH_ONLY
shared hvec3 s_col[17 * 17];
#endif
#endif
layout(push_constant, std430) uniform PyramidPush {
	ivec4 level;
}
pc;

#ifndef DEPTH_ONLY
hvec3 tone_compress_first(vec3 raw_rgb, float inv_exp, out half out_w) {
	if (any(isnan(raw_rgb)) || any(isinf(raw_rgb))) {
		out_w = half(0.0);
		return hvec3(0.0);
	}
	vec3 color = clamp(raw_rgb, vec3(0.0), vec3(65000.0)) * inv_exp;
	float luma = dot(color, vec3(0.2126, 0.7152, 0.0722));
	// Identity up to 8, continuous unit slope at the knee, asymptote 16.
	float excess = max(luma - 8.0, 0.0);
	float new_luma = min(luma, 8.0) + 8.0 * excess / (8.0 + excess);
	color *= new_luma / max(luma, 1e-8);
	out_w = half(1.0 / (1.0 + new_luma));
	return hvec3(color);
}

void accum_first(ivec2 q, float z, float ndc_limit, vec2 inv_src_size, bool zero_uv_off, float inv_exp, inout hvec3 sum, inout half weight) {
	if (z <= 1e-5 || z < ndc_limit) {
		return;
	}
	vec3 raw_rgb = zero_uv_off ? texelFetch(src_color, q, 0).rgb
							   : textureLod(src_color, (vec2(q) + 0.5) * inv_src_size + params.resolved_uv_offset, 0.0).rgb;
	half w;
	hvec3 color = tone_compress_first(raw_rgb, inv_exp, w);
	sum += color * w;
	weight += w;
}

void accum_mip(ivec2 q, float z, float depth_limit, inout hvec3 sum, inout half weight) {
	if (z > depth_limit) {
		return;
	}
	hvec3 color = hvec3(texelFetch(src_color, q, 0).rgb);
	if (any(isnan(color)) || any(isinf(color))) {
		return;
	}
	color = clamp(color, hvec3(0.0), hvec3(65000.0));
	half w = half(1.0) / (half(1.0) + dot(color, hvec3(0.2126, 0.7152, 0.0722)));
	sum += color * w;
	weight += w;
}
#endif

void reduce_mip0_pixel(ivec2 p, ivec2 size, ivec2 src_size, vec2 inv_src_size, vec2 inv_tex_src_size, bool first, bool zero_uv_off, float inv_exp, out float out_z, out hvec3 out_col) {
	out_z = SKY_DEPTH;
	out_col = hvec3(0.0);
	// Partition the full extent, including the final row/column on odd mips.
	ivec2 lo = 2 * p;
	ivec2 hi = mix(lo + 2, src_size, equal(p + 1, size));
	if (any(notEqual(size, max(src_size / 2, ivec2(1))))) {
		lo = p * src_size / size;
		// Below half resolution, adjacent output pixels can share a source texel.
		hi = min(src_size, max((p + 1) * src_size / size, lo + 1));
	}
	float closest = first ? 0.0 : SKY_DEPTH;
	bool quad = all(equal(hi - lo, ivec2(2)));
	vec4 depths = vec4(0.0);
	if (quad) {
		// Gather returns offsets (0,1), (1,1), (1,0), (0,0).
		// Store row-major to reuse the exact source depths in the radiance loop.
		vec2 uv = vec2(lo + 1) * inv_tex_src_size;
		depths = textureGather(src_depth, uv).wzxy;
		closest = first ? max(max(depths.x, depths.y), max(depths.z, depths.w)) : min(min(depths.x, depths.y), min(depths.z, depths.w));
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
	hvec3 sum = hvec3(0.0);
	half weight = half(0.0);
	if (quad) {
		// Issue all 4 src_color fetches unconditionally in one basic block so mobile GPUs pipeline TP requests.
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
			half w0, w1, w2, w3;
			hvec3 h0 = tone_compress_first(c0, inv_exp, w0);
			w0 *= half(depths.x > 1e-5 && depths.x >= ndc_limit);
			hvec3 h1 = tone_compress_first(c1, inv_exp, w1);
			w1 *= half(depths.y > 1e-5 && depths.y >= ndc_limit);
			hvec3 h2 = tone_compress_first(c2, inv_exp, w2);
			w2 *= half(depths.z > 1e-5 && depths.z >= ndc_limit);
			hvec3 h3 = tone_compress_first(c3, inv_exp, w3);
			w3 *= half(depths.w > 1e-5 && depths.w >= ndc_limit);
			sum = h0 * w0 + h1 * w1 + h2 * w2 + h3 * w3;
			weight = (w0 + w1) + (w2 + w3);
		} else {
			hvec3 c0 = hvec3(texelFetch(src_color, lo + ivec2(0, 0), 0).rgb);
			hvec3 c1 = hvec3(texelFetch(src_color, lo + ivec2(1, 0), 0).rgb);
			hvec3 c2 = hvec3(texelFetch(src_color, lo + ivec2(0, 1), 0).rgb);
			hvec3 c3 = hvec3(texelFetch(src_color, lo + ivec2(1, 1), 0).rgb);
			bool ok0 = !(any(isnan(c0)) || any(isinf(c0)));
			bool ok1 = !(any(isnan(c1)) || any(isinf(c1)));
			bool ok2 = !(any(isnan(c2)) || any(isinf(c2)));
			bool ok3 = !(any(isnan(c3)) || any(isinf(c3)));
			c0 = ok0 ? clamp(c0, hvec3(0.0), hvec3(65000.0)) : hvec3(0.0);
			c1 = ok1 ? clamp(c1, hvec3(0.0), hvec3(65000.0)) : hvec3(0.0);
			c2 = ok2 ? clamp(c2, hvec3(0.0), hvec3(65000.0)) : hvec3(0.0);
			c3 = ok3 ? clamp(c3, hvec3(0.0), hvec3(65000.0)) : hvec3(0.0);
			const hvec3 luma_k = hvec3(0.2126, 0.7152, 0.0722);
			half w0 = half(ok0 && depths.x <= depth_limit) / (half(1.0) + dot(c0, luma_k));
			half w1 = half(ok1 && depths.y <= depth_limit) / (half(1.0) + dot(c1, luma_k));
			half w2 = half(ok2 && depths.z <= depth_limit) / (half(1.0) + dot(c2, luma_k));
			half w3 = half(ok3 && depths.w <= depth_limit) / (half(1.0) + dot(c3, luma_k));
			sum = c0 * w0 + c1 * w1 + c2 * w2 + c3 * w3;
			weight = (w0 + w1) + (w2 + w3);
		}
	} else {
		float ndc_limit = first ? ((params.proj[3][2] - depth_limit * params.proj[2][2]) /
										  (params.proj[3][3] - depth_limit * params.proj[2][3]))
								: 0.0;
		for (int y = lo.y; y < hi.y; y++) {
			for (int x = lo.x; x < hi.x; x++) {
				ivec2 q = ivec2(x, y);
				float z = texelFetch(src_depth, q, 0).r;
				if (first) {
					accum_first(q, z, ndc_limit, inv_src_size, zero_uv_off, inv_exp, sum, weight);
				} else {
					accum_mip(q, z, depth_limit, sum, weight);
				}
			}
		}
	}
	out_col = hvec3(vec3(sum) / max(float(weight), 1e-8));
	imageStore(dst_color, p, vec4(vec3(out_col), 1.0));
#endif
}

void main() {
	ivec2 size = imageSize(dst_depth);
	bool first = pc.level.x == 0;
	ivec2 tex_src_size = textureSize(src_depth, 0);
	vec2 inv_tex_src_size = 1.0 / vec2(tex_src_size);
	ivec2 src_size = (first && pc.level.y > 0 && pc.level.z > 0) ? pc.level.yz : tex_src_size;
	vec2 inv_src_size = 1.0 / vec2(src_size);
	bool zero_uv_off = all(equal(params.resolved_uv_offset, vec2(0.0)));
	float inv_exp = 1.0;
#ifndef DEPTH_ONLY
	zero_uv_off = zero_uv_off && all(equal(src_size, tex_src_size)) && all(equal(textureSize(src_color, 0), tex_src_size));
	if (first) {
		inv_exp = params.luminance_multiplier / max(texelFetch(history_exposure, ivec2(0), 0).r, 1e-6);
	}
#endif

#if !defined(FUSED_2MIP)
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	if (any(greaterThanEqual(p, size))) {
		return;
	}
	float z0;
	hvec3 c0;
	reduce_mip0_pixel(p, size, src_size, inv_src_size, inv_tex_src_size, first, zero_uv_off, inv_exp, z0, c0);
#else
	ivec2 size1 = imageSize(dst_depth_1);
	ivec2 wg0 = ivec2(gl_WorkGroupID.xy) * 16;
	ivec2 local = ivec2(gl_LocalInvocationID.xy);
	ivec2 p0 = wg0 + local;
	float z0 = SKY_DEPTH;
	hvec3 c0 = hvec3(0.0);
	if (all(lessThan(p0, size))) {
		reduce_mip0_pixel(p0, size, src_size, inv_src_size, inv_tex_src_size, first, zero_uv_off, inv_exp, z0, c0);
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
		hvec3 cx;
		reduce_mip0_pixel(ivec2(wg0.x + 16, wg0.y + local.y), size, src_size, inv_src_size, inv_tex_src_size, first, zero_uv_off, inv_exp, zx, cx);
		s_z[local.y * 17 + 16] = zx;
#ifndef DEPTH_ONLY
		s_col[local.y * 17 + 16] = cx;
#endif
	}
	if (extra_y && local.y == 0 && wg0.x + local.x < size.x) {
		float zy;
		hvec3 cy;
		reduce_mip0_pixel(ivec2(wg0.x + local.x, wg0.y + 16), size, src_size, inv_src_size, inv_tex_src_size, first, zero_uv_off, inv_exp, zy, cy);
		s_z[16 * 17 + local.x] = zy;
#ifndef DEPTH_ONLY
		s_col[16 * 17 + local.x] = cy;
#endif
	}
	if (extra_x && extra_y && local.x == 0 && local.y == 0) {
		float zxy;
		hvec3 cxy;
		reduce_mip0_pixel(ivec2(wg0.x + 16, wg0.y + 16), size, src_size, inv_src_size, inv_tex_src_size, first, zero_uv_off, inv_exp, zxy, cxy);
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
	hvec3 sum1 = hvec3(0.0);
	half weight1 = half(0.0);
	const hvec3 luma_k1 = hvec3(0.2126, 0.7152, 0.0722);
	for (int y = lo_l.y; y < hi_l.y; y++) {
		for (int x = lo_l.x; x < hi_l.x; x++) {
			int idx = y * 17 + x;
			if (s_z[idx] <= depth_limit1) {
				hvec3 col = s_col[idx];
				half w = half(1.0) / (half(1.0) + dot(col, luma_k1));
				sum1 += col * w;
				weight1 += w;
			}
		}
	}
	imageStore(dst_color_1, p1, vec4(vec3(sum1) / max(float(weight1), 1e-8), 1.0));
#endif
#endif
}
