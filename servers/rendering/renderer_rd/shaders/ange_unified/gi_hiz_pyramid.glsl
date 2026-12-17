#[compute]

#version 450

#VERSION_DEFINES

#extension GL_EXT_control_flow_attributes : require

#include "gi_screen_common_inc.glsl"

#ifdef FUSED_2MIP
layout(local_size_x = 16, local_size_y = 16) in;
#else
layout(local_size_x = 8, local_size_y = 8) in;
#endif
layout(set = 0, binding = 0, r32f) uniform writeonly image2D dst_depth;
#ifndef DEPTH_ONLY
#ifdef RADIANCE_R11G11B10F
layout(set = 0, binding = 1, r11f_g11f_b10f) uniform writeonly image2D dst_color;
#else
layout(set = 0, binding = 1, rgba16f) uniform writeonly image2D dst_color;
#endif
#endif
layout(set = 0, binding = 2) uniform sampler2D src_depth;
#ifndef DEPTH_ONLY
layout(set = 0, binding = 3) uniform sampler2D src_color;
#endif
#ifdef FUSED_2MIP
layout(set = 0, binding = 5, r32f) uniform writeonly image2D dst_depth_1;
#ifndef DEPTH_ONLY
#ifdef RADIANCE_R11G11B10F
layout(set = 0, binding = 6, r11f_g11f_b10f) uniform writeonly image2D dst_color_1;
#else
layout(set = 0, binding = 6, rgba16f) uniform writeonly image2D dst_color_1;
#endif
#endif
shared float s_z[17 * 17];
#ifndef DEPTH_ONLY
// Packed FP16 color in LDS halves shared memory (2.3 KB vs 4.6 KB) and matches rgba16f dst_color.
shared uvec2 s_col[17 * 17];
#endif
#endif
#ifdef FUSED_GUIDE
layout(set = 0, binding = 7, rg32ui) uniform writeonly uimage2D dst_guide;
shared float s_d4[100];
#endif
layout(constant_id = 0) const uint sc_hiz_flags = 0u;
const bool SC_FIRST_FAST = (sc_hiz_flags & 1u) != 0u;
const bool SC_NOT_FIRST = (sc_hiz_flags & 2u) != 0u;
layout(push_constant, std430) uniform PyramidPush {
	ivec4 level;
}
pc;

#ifndef DEPTH_ONLY
bool color_is_finite(vec3 c) {
	return !any(equal(floatBitsToUint(c) & uvec3(0x7F800000u), uvec3(0x7F800000u)));
}

vec3 tone_compress_first(vec3 raw_rgb, out float out_w) {
	if (!color_is_finite(raw_rgb)) {
		out_w = 0.0;
		return vec3(0.0);
	}
	vec3 color = SC_FIRST_FAST ? clamp(raw_rgb, vec3(0.0), vec3(65000.0)) : (clamp(raw_rgb, vec3(0.0), vec3(65000.0)) * params.luminance_multiplier);
	float luma = dot(color, vec3(0.2126, 0.7152, 0.0722));
	// Identity up to 8, continuous unit slope at the knee, asymptote 16.
	// Skip both SFU divisions on the >99% of texels below the knee.
	if (luma > 8.0) {
		float excess = luma - 8.0;
		float new_luma = 8.0 + 8.0 * excess / (8.0 + excess);
		color *= new_luma / luma;
		luma = new_luma;
	}
	out_w = 1.0 / (1.0 + luma);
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
	if (!color_is_finite(color)) {
		return;
	}
	color = clamp(color, vec3(0.0), vec3(65000.0));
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
	ivec2 hi = SC_FIRST_FAST ? (lo + 2) : mix(lo + 2, src_size, equal(p + 1, size));
	float closest = first ? 0.0 : SKY_DEPTH;
	bool quad = SC_FIRST_FAST ? true : all(equal(hi - lo, ivec2(2)));
	vec4 depths = vec4(0.0);
#ifndef DEPTH_ONLY
	vec3 c0 = vec3(0.0), c1 = vec3(0.0), c2 = vec3(0.0), c3 = vec3(0.0);
#endif
	if (quad) {
		// Gather returns offsets (0,1), (1,1), (1,0), (0,0).
		// Store row-major to reuse the exact source depths in the radiance loop.
		vec2 uv = vec2(lo + 1) * inv_src_size;
		depths = textureGather(src_depth, uv).wzxy;
#ifndef DEPTH_ONLY
		// Hoist all 4 src_color fetches alongside src_depth textureGather so opaque
		// quads pay one TP round-trip instead of stalling across the sky early-return.
		if (!first || zero_uv_off) {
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
#endif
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
		nearest_depth = SC_FIRST_FAST
				? (1.0 / fma(params.inv_proj[2][3], closest, params.inv_proj[3][3]))
				: (-(params.inv_proj[2][2] * closest + params.inv_proj[3][2]) /
						(params.inv_proj[2][3] * closest + params.inv_proj[3][3]));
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
		if (first) {
			float ndc_limit = SC_FIRST_FAST
					? fma(closest, 1.0 / 1.04, -params.proj[2][2] * (0.04 / 1.04))
					: ((params.proj[3][2] - depth_limit * params.proj[2][2]) /
							(params.proj[3][3] - depth_limit * params.proj[2][3]));
			float d_min = max(ndc_limit, 1e-5);
			float w0 = 0.0, w1 = 0.0, w2 = 0.0, w3 = 0.0;
			if (depths.x >= d_min) {
				c0 = tone_compress_first(c0, w0);
				sum += c0 * w0;
				weight += w0;
			}
			if (depths.y >= d_min) {
				c1 = tone_compress_first(c1, w1);
				sum += c1 * w1;
				weight += w1;
			}
			if (depths.z >= d_min) {
				c2 = tone_compress_first(c2, w2);
				sum += c2 * w2;
				weight += w2;
			}
			if (depths.w >= d_min) {
				c3 = tone_compress_first(c3, w3);
				sum += c3 * w3;
				weight += w3;
			}
		} else {
			// Mip 0 (tone_compress_first) already outputs finite non-negative radiance in [0, 16].
			float w0 = float(depths.x <= depth_limit) / (1.0 + dot(c0, vec3(0.2126, 0.7152, 0.0722)));
			float w1 = float(depths.y <= depth_limit) / (1.0 + dot(c1, vec3(0.2126, 0.7152, 0.0722)));
			float w2 = float(depths.z <= depth_limit) / (1.0 + dot(c2, vec3(0.2126, 0.7152, 0.0722)));
			float w3 = float(depths.w <= depth_limit) / (1.0 + dot(c3, vec3(0.2126, 0.7152, 0.0722)));
			sum = c0 * w0 + c1 * w1 + c2 * w2 + c3 * w3;
			weight = w0 + w1 + w2 + w3;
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

#ifdef FUSED_GUIDE
float reduce_mip0_depth_only(ivec2 p, ivec2 size, ivec2 src_size, vec2 inv_src_size, bool first) {
	ivec2 lo = 2 * p;
	ivec2 hi = mix(lo + 2, src_size, equal(p + 1, size));
	float closest = first ? 0.0 : SKY_DEPTH;
	if (all(equal(hi - lo, ivec2(2)))) {
		vec2 uv = vec2(lo + 1) * inv_src_size;
		vec4 depths = textureGather(src_depth, uv).wzxy;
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
		return SKY_DEPTH;
	}
	if (first) {
		return -(params.inv_proj[2][2] * closest + params.inv_proj[3][2]) /
				(params.inv_proj[2][3] * closest + params.inv_proj[3][3]);
	}
	return closest;
}
#endif

void main() {
	ivec2 size = imageSize(dst_depth);
	ivec2 src_size = textureSize(src_depth, 0);
	vec2 inv_src_size = 1.0 / vec2(src_size);
#ifdef FIRST_MIP
	const bool first = true;
#else
	bool first = SC_NOT_FIRST ? false : (pc.level.x == 0);
#endif
	bool zero_uv_off = SC_FIRST_FAST ? true : all(equal(params.resolved_uv_offset, vec2(0.0)));

#if defined(FUSED_GUIDE)
	ivec2 wg0 = ivec2(gl_WorkGroupID.xy) * 8;
	ivec2 local = ivec2(gl_LocalInvocationID.xy);
	ivec2 p = wg0 + local;
	float z0 = SKY_DEPTH;
	vec3 c0 = vec3(0.0);
	if (all(lessThan(p, size))) {
		reduce_mip0_pixel(p, size, src_size, inv_src_size, first, zero_uv_off, z0, c0);
	}
	int ci = (local.y + 1) * 10 + (local.x + 1);
	s_d4[ci] = z0;

	// Load the 36 perimeter halo depths using the first 36 lanes (depth-only, no dst writes).
	uint lid = gl_LocalInvocationIndex;
	if (lid < 36u) {
		int hx, hy;
		if (lid < 10u) {
			hx = int(lid);
			hy = 0;
		} else if (lid < 20u) {
			hx = int(lid - 10u);
			hy = 9;
		} else if (lid < 28u) {
			hx = 0;
			hy = int(lid - 19u);
		} else {
			hx = 9;
			hy = int(lid - 27u);
		}
		ivec2 hp = clamp(wg0 + ivec2(hx - 1, hy - 1), ivec2(0), size - 1);
		s_d4[hy * 10 + hx] = reduce_mip0_depth_only(hp, size, src_size, inv_src_size, first);
	}
	barrier();

	if (any(greaterThanEqual(p, size))) {
		return;
	}
	if (z0 >= SKY_DEPTH) {
		imageStore(dst_guide, p, uvec4(0u, floatBitsToUint(z0), 0u, 0u));
		return;
	}
	ivec2 hi = size - 1;
	float dl = (p.x > 0) ? s_d4[ci - 1] : z0;
	float dr = (p.x < hi.x) ? s_d4[ci + 1] : z0;
	float du = (p.y > 0) ? s_d4[ci - 10] : z0;
	float dd = (p.y < hi.y) ? s_d4[ci + 10] : z0;

	vec2 inv_size = 1.0 / vec2(size);
	vec2 step_xy = params.uv_to_view_sb.xy * inv_size;
	vec2 u = fma((vec2(p) + 0.5) * inv_size, params.uv_to_view_sb.xy, params.uv_to_view_sb.zw);
	float p23 = params.proj[2][3];
	float p33 = params.proj[3][3];
	float cw = fma(-z0, p23, p33);
	vec3 center = vec3(u * cw, -z0);

	bool left = p.x > 0 && (p.x == hi.x || abs(dl - z0) < abs(dr - z0));
	bool up = p.y > 0 && (p.y == hi.y || abs(du - z0) < abs(dd - z0));

	float zx = left ? dl : dr;
	float cwx = fma(-zx, p23, p33);
	float ux = u.x + (left ? -step_xy.x : (p.x < hi.x ? step_xy.x : 0.0));
	vec3 dx = vec3(ux * cwx, u.y * cwx, -zx) - center;

	float zy = up ? du : dd;
	float cwy = fma(-zy, p23, p33);
	float uy = u.y + (up ? -step_xy.y : (p.y < hi.y ? step_xy.y : 0.0));
	vec3 dy = vec3(u.x * cwy, uy * cwy, -zy) - center;

	vec3 n = cross(left ? -dx : dx, up ? dy : -dy);
	float len2 = dot(n, n);
	vec3 res;
	if (len2 > 1e-16) {
		float facing = p23 == 0.0 ? n.z : -dot(n, center);
		res = n * ((facing < 0.0 ? -1.0 : 1.0) * inversesqrt(len2));
	} else {
		res = p23 == 0.0 ? vec3(0.0, 0.0, 1.0) : normalize(-center);
	}
	imageStore(dst_guide, p, uvec4(pack_surface_guide(res, z0), 0u, 0u));
#elif !defined(FUSED_2MIP)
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
	// Single call site for reduce_mip0_pixel (main pixel + optional odd-sized tail)
	// avoids 4x inlining bloat and cuts FUSED_2MIP instruction footprint by ~70%.
	if (SC_FIRST_FAST) {
		float zt = SKY_DEPTH;
		vec3 ct = vec3(0.0);
		if (all(lessThan(p0, size))) {
			reduce_mip0_pixel(p0, size, src_size, inv_src_size, first, zero_uv_off, zt, ct);
		}
		int slot = local.y * 17 + local.x;
		s_z[slot] = zt;
#ifndef DEPTH_ONLY
		s_col[slot] = uvec2(packHalf2x16(ct.xy), packHalf2x16(vec2(ct.z, 0.0)));
#endif
	} else {
		bool extra_x = (wg0.x + 16 == size.x - 1);
		bool extra_y = (wg0.y + 16 == size.y - 1);
		bool do_x = extra_x && local.x == 0 && wg0.y + local.y < size.y;
		bool do_y = extra_y && local.y == 0 && wg0.x + local.x < size.x;
		bool do_xy = extra_x && extra_y && local.x == 0 && local.y == 0;
		int passes = 1 + int(do_x) + int(do_y) + int(do_xy);
		[[dont_unroll]] for (int pass = 0; pass < passes; pass++) {
			ivec2 tp;
			int slot;
			if (pass == 0) {
				tp = p0;
				slot = local.y * 17 + local.x;
			} else if (pass == 1 && do_x) {
				tp = ivec2(wg0.x + 16, wg0.y + local.y);
				slot = local.y * 17 + 16;
			} else if ((pass == 1 && !do_x && do_y) || (pass == 2 && do_x && do_y)) {
				tp = ivec2(wg0.x + local.x, wg0.y + 16);
				slot = 16 * 17 + local.x;
			} else {
				tp = ivec2(wg0.x + 16, wg0.y + 16);
				slot = 16 * 17 + 16;
			}
			float zt = SKY_DEPTH;
			vec3 ct = vec3(0.0);
			if (all(lessThan(tp, size))) {
				reduce_mip0_pixel(tp, size, src_size, inv_src_size, first, zero_uv_off, zt, ct);
			}
			s_z[slot] = zt;
#ifndef DEPTH_ONLY
			s_col[slot] = uvec2(packHalf2x16(ct.xy), packHalf2x16(vec2(ct.z, 0.0)));
#endif
		}
	}
	barrier();

	// Compact 8x8 Mip-1 reduction into Wave 0 (lanes 0..63) for 100% lane utilization
	// instead of 32/64 active lanes across Waves 0 and 1.
	uint tid = gl_LocalInvocationIndex;
	if (tid >= 64u) {
		return;
	}
	ivec2 m1 = ivec2(tid & 7u, tid >> 3u);
	ivec2 p1 = ivec2(gl_WorkGroupID.xy) * 8 + m1;
	if (any(greaterThanEqual(p1, size1))) {
		return;
	}
	ivec2 lo_l = 2 * m1;
	ivec2 hi_l = SC_FIRST_FAST ? (lo_l + 2) : mix(lo_l + 2, size - wg0, equal(p1 + 1, size1));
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
				uvec2 pc_c = s_col[idx];
				vec3 col = vec3(unpackHalf2x16(pc_c.x), unpackHalf2x16(pc_c.y).x);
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
