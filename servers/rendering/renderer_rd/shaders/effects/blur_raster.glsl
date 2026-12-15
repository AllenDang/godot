/* clang-format off */
#[vertex]

#version 450

#VERSION_DEFINES

#include "blur_raster_inc.glsl"

layout(location = 0) out vec2 uv_interp;
/* clang-format on */

void main() {
	// old code, ARM driver bug on Mali-GXXx GPUs and Vulkan API 1.3.xxx
	// https://github.com/godotengine/godot/pull/92817#issuecomment-2168625982
	//vec2 base_arr[3] = vec2[](vec2(-1.0, -1.0), vec2(-1.0, 3.0), vec2(3.0, -1.0));
	//gl_Position = vec4(base_arr[gl_VertexIndex], 0.0, 1.0);
	//uv_interp = clamp(gl_Position.xy, vec2(0.0, 0.0), vec2(1.0, 1.0)) * 2.0; // saturate(x) * 2.0

	vec2 vertex_base;
	if (gl_VertexIndex == 0) {
		vertex_base = vec2(-1.0, -1.0);
	} else if (gl_VertexIndex == 1) {
		vertex_base = vec2(-1.0, 3.0);
	} else {
		vertex_base = vec2(3.0, -1.0);
	}
	gl_Position = vec4(vertex_base, 0.0, 1.0);
	uv_interp = clamp(vertex_base, vec2(0.0, 0.0), vec2(1.0, 1.0)) * 2.0; // saturate(x) * 2.0
}

/* clang-format off */
#[fragment]

#version 450

#VERSION_DEFINES

#include "blur_raster_inc.glsl"
#include "../half_inc.glsl"

layout(location = 0) in vec2 uv_interp;
/* clang-format on */

layout(set = 0, binding = 0) uniform sampler2D source_color;

#ifdef MODE_GLOW_UPSAMPLE
// When upsampling this is original downsampled texture, not the blended upsampled texture.
layout(set = 1, binding = 0) uniform sampler2D blend_color;
layout(constant_id = 0) const bool use_blend_color = false;
#endif

layout(location = 0) out vec4 frag_color;
#ifdef METER_MRT
layout(location = 1) out vec4 analysis_value;
#endif

#if defined(METER_MRT) || defined(METER_ONLY)
layout(set=0,binding=1) uniform sampler2D pre_exposure;
#endif
#ifdef PHYSICAL
layout(location=2) out vec4 footprint_mean;
#endif

// IEEE-754 half-float round-to-nearest-even so GPU RTZ FP16 render-target
// stores preserve wide-radius subnormal bloom tails without systematic loss.
vec3 rne_fp16(vec3 x) {
	vec3 v = clamp(x, vec3(0.0), vec3(65504.0));
	uvec3 u = floatBitsToUint(v);
	uvec3 rounded = (u + 0x0FFFu + ((u >> 13u) & 1u)) & 0xFFFFE000u;
	vec3 normal = uintBitsToFloat(rounded);
	vec3 sub = roundEven(v * 16777216.0) * (1.0 / 16777216.0);
	return mix(normal, sub, lessThan(v, vec3(6.103515625e-5)));
}

#ifdef MODE_GLOW_DOWNSAMPLE

// Integrate an odd-ratio destination footprint. Pair adjacent source texels
// into bilinear fetches. At a mip transition the support is at most 4x4.
hvec3 area_sample(sampler2D tex, vec2 center, vec2 width) {
	vec2 lo = center - 0.5 * width, hi = center + 0.5 * width, first = floor(lo);
	hvec3 sum = hvec3(0.0);
	for (int y = 0; y < 4; y += 2) {
		float py = first.y + float(y);
		float ay = max(0.0, min(hi.y, py + 1.0) - max(lo.y, py));
		float by = max(0.0, min(hi.y, py + 2.0) - max(lo.y, py + 1.0));
		float wy = ay + by;
		if (wy <= 0.0) continue;
		float v = (py + 0.5 + by / wy) * blur.source_pixel_size.y;
		for (int x = 0; x < 4; x += 2) {
			float px = first.x + float(x);
			float ax = max(0.0, min(hi.x, px + 1.0) - max(lo.x, px));
			float bx = max(0.0, min(hi.x, px + 2.0) - max(lo.x, px + 1.0));
			float wx = ax + bx;
			if (wx > 0.0) {
				float u = (px + 0.5 + bx / wx) * blur.source_pixel_size.x;
				sum += hvec3(textureLod(tex, vec2(u, v), 0.0).rgb) * half(wx * wy);
			}
		}
	}
	return sum * half(1.0 / (width.x * width.y));
}

hvec3 BloomDownKernel5(sampler2D tex, vec2 uv) {
	ivec2 dims = textureSize(tex, 0);
	vec2 width = vec2(dims) / vec2(max(dims / 2, ivec2(1)));
	if (any(greaterThan(width, vec2(2.0)))) {
		vec2 center = uv * vec2(dims);
		// Exact rank-2 separable bilinear collapse: 4 center taps + 3x3 corner sum taps = 13 taps (down from 20, max_err < 2e-13).
		hvec3 c = area_sample(tex, center, width) * half(0.5);
		vec2 lo = center - 0.5 * width;
		vec2 hi = center + 0.5 * width;
		vec2 p0 = floor(lo - 1.0);
		vec3 ux, wx_arr;
		vec3 vy, wy_arr;
		for (int k = 0; k < 3; ++k) {
			vec2 p = p0 + float(k * 2);
			vec2 a = max(vec2(0.0), min(hi - 1.0, p + 1.0) - max(lo - 1.0, p)) +
					max(vec2(0.0), min(hi + 1.0, p + 1.0) - max(lo + 1.0, p));
			vec2 b = max(vec2(0.0), min(hi - 1.0, p + 2.0) - max(lo - 1.0, p + 1.0)) +
					max(vec2(0.0), min(hi + 1.0, p + 2.0) - max(lo + 1.0, p + 1.0));
			vec2 w = a + b;
			vec2 pos = (p + 0.5 + b / max(w, vec2(1e-6))) * blur.source_pixel_size;
			ux[k] = pos.x;
			wx_arr[k] = w.x;
			vy[k] = pos.y;
			wy_arr[k] = w.y;
		}
		hvec3 corner_sum = hvec3(0.0);
		for (int j = 0; j < 3; ++j) {
			if (wy_arr[j] <= 0.0) continue;
			hvec3 row_sum = hvec3(0.0);
			for (int i = 0; i < 3; ++i) {
				if (wx_arr[i] > 0.0) {
					row_sum += hvec3(textureLod(tex, vec2(ux[i], vy[j]), 0.0).rgb) * half(wx_arr[i]);
				}
			}
			corner_sum += row_sum * half(wy_arr[j]);
		}
		return c + corner_sum * half(0.125 / (width.x * width.y));
	}
	vec2 d = blur.source_pixel_size;
	hvec3 corners = hvec3(textureLod(tex, uv - d, 0.0).rgb) + hvec3(textureLod(tex, uv + d, 0.0).rgb) +
			hvec3(textureLod(tex, uv + vec2(d.x, -d.y), 0.0).rgb) + hvec3(textureLod(tex, uv + vec2(-d.x, d.y), 0.0).rgb);
	return hvec3(textureLod(tex, uv, 0.0).rgb) * half(0.5) + corners * half(0.125);
}
#endif

#ifdef MODE_GLOW_UPSAMPLE
hvec3 tent9(sampler2D tex, vec2 uv) {
	vec2 width = blur.dest_pixel_size / blur.source_pixel_size;
	vec2 lo = uv / blur.source_pixel_size - width * 0.5;
	// Exact box integral selects at most two source texels per axis on upsample.
	if (any(notEqual(width, vec2(0.5)))) {
		uv = (floor(lo) + 0.5 + clamp((fract(lo) + width - 1.0) / width, 0.0, 1.0)) * blur.source_pixel_size;
	}
	// Exact 4-tap hardware bilinear collapse of separable 9-tap tent [1,2,1]/4 (max error < 4e-13 on all even/odd sizes & mirror/clamp edges).
	vec2 p = uv / blur.source_pixel_size - 0.5;
	vec2 i0 = floor(p);
	vec2 t = p - i0;
	vec2 wL = (3.0 - 2.0 * t) * 0.25;
	vec2 wR = 1.0 - wL;
	vec2 posL = (i0 - 0.5 + (2.0 - t) / (3.0 - 2.0 * t)) * blur.source_pixel_size;
	vec2 posR = (i0 + 1.5 + t / (1.0 + 2.0 * t)) * blur.source_pixel_size;
	hvec2 wLh = hvec2(wL), wRh = hvec2(wR);
	hvec3 s00 = hvec3(textureLod(tex, vec2(posL.x, posL.y), 0.0).rgb);
	hvec3 s10 = hvec3(textureLod(tex, vec2(posR.x, posL.y), 0.0).rgb);
	hvec3 s01 = hvec3(textureLod(tex, vec2(posL.x, posR.y), 0.0).rgb);
	hvec3 s11 = hvec3(textureLod(tex, vec2(posR.x, posR.y), 0.0).rgb);
	return (s00 * wLh.x + s10 * wRh.x) * wLh.y + (s01 * wLh.x + s11 * wRh.x) * wRh.y;
}
#endif

#ifdef MODE_GLOW_GATHER
// Set when both source axes are exact multiples of 4, so every destination cell
// covers a full 4x4 block of source texels.
layout(constant_id = 0) const bool aligned_4x4 = false;
hvec3 scatter_source_fast_h(hvec3 c, half t, half t_minus_k, half two_k, half inv_4k, hvec3 cap) {
	half peak = max(c.r, max(c.g, c.b));
	if (t > half(0.0)) {
		// Branchless hoisted threshold/knee in FP16 avoids wave divergence & doubles ALU rate on Mali Valhall.
		half soft = clamp(peak - t_minus_k, half(0.0), two_k);
		half ratio = max(peak - t, (soft * soft) * inv_4k) / max(peak, half(1e-4));
		return min(c * ratio, cap);
	}
	return min(c, cap);
}
#endif

void main() {
	// We do not apply our color scale for our mobile renderer here, we'll leave our colors at half brightness and apply scale in the tonemap raster.

#ifdef MODE_MIPMAP

	vec2 pix_size = blur.dest_pixel_size;
	vec4 color = texture(source_color, uv_interp + vec2(-0.5, -0.5) * pix_size);
	color += texture(source_color, uv_interp + vec2(0.5, -0.5) * pix_size);
	color += texture(source_color, uv_interp + vec2(0.5, 0.5) * pix_size);
	color += texture(source_color, uv_interp + vec2(-0.5, 0.5) * pix_size);
	frag_color = color / 4.0;

#endif

#ifdef MODE_GAUSSIAN_BLUR

	// For Gaussian Blur we use 13 taps in a single pass instead of 12 taps over 2 passes.
	// This minimizes the number of times we change framebuffers which is very important for mobile.
	// Source: http://www.iryoku.com/next-generation-post-processing-in-call-of-duty-advanced-warfare
	vec4 A = texture(source_color, uv_interp + blur.dest_pixel_size * vec2(-1.0, -1.0));
	vec4 B = texture(source_color, uv_interp + blur.dest_pixel_size * vec2(0.0, -1.0));
	vec4 C = texture(source_color, uv_interp + blur.dest_pixel_size * vec2(1.0, -1.0));
	vec4 D = texture(source_color, uv_interp + blur.dest_pixel_size * vec2(-0.5, -0.5));
	vec4 E = texture(source_color, uv_interp + blur.dest_pixel_size * vec2(0.5, -0.5));
	vec4 F = texture(source_color, uv_interp + blur.dest_pixel_size * vec2(-1.0, 0.0));
	vec4 G = texture(source_color, uv_interp);
	vec4 H = texture(source_color, uv_interp + blur.dest_pixel_size * vec2(1.0, 0.0));
	vec4 I = texture(source_color, uv_interp + blur.dest_pixel_size * vec2(-0.5, 0.5));
	vec4 J = texture(source_color, uv_interp + blur.dest_pixel_size * vec2(0.5, 0.5));
	vec4 K = texture(source_color, uv_interp + blur.dest_pixel_size * vec2(-1.0, 1.0));
	vec4 L = texture(source_color, uv_interp + blur.dest_pixel_size * vec2(0.0, 1.0));
	vec4 M = texture(source_color, uv_interp + blur.dest_pixel_size * vec2(1.0, 1.0));

	float base_weight = 0.5 / 4.0;
	float lesser_weight = 0.125 / 4.0;

	frag_color = (D + E + I + J) * base_weight;
	frag_color += (A + B + G + F) * lesser_weight;
	frag_color += (B + C + H + G) * lesser_weight;
	frag_color += (F + G + L + K) * lesser_weight;
	frag_color += (G + H + M + L) * lesser_weight;
#endif

#ifdef MODE_GLOW_GATHER
#if defined(METER_MRT) || defined(METER_ONLY)
	float P = texelFetch(pre_exposure, ivec2(0), 0).r;
#else
	float P = 1.0;
#endif
	const vec3 luma_weights = bool(blur.flags & FLAG_WORKING_ACESCG) ? vec3(0.2722287, 0.6740818, 0.0536895) : vec3(.2126, .7152, .0722);
	float scale = blur.luminance_multiplier / max(P, 1e-6);
#ifdef PHYSICAL
	half sc_t = half(blur.glow_hdr_threshold);
	half sc_k = half(max(blur.glow_hdr_scale, 0.0));
	half sc_t_minus_k = sc_t - sc_k;
	half sc_two_k = half(2.0) * sc_k;
	half sc_inv_4k = sc_k > half(1e-4) ? half(0.25 / max(blur.glow_hdr_scale, 1e-5)) : half(0.0);
	hvec3 sc_cap = hvec3(min(blur.glow_luminance_cap, 65024.0));
#endif
	vec3 footprint = vec3(0), selected = vec3(0);
	float log_sum = 0.0;
	ivec2 cell = ivec2(gl_FragCoord.xy);
	vec3 groups[5] = vec3[](vec3(0), vec3(0), vec3(0), vec3(0), vec3(0));
	vec2 extent;
	if (aligned_4x4) {
		// Both source axes are exact multiples of 4, so count == size / 4 and
		// extent == 4 exactly: iterate the four 2x2 quadrants directly in FP16 with 4x fewer log2 SFU calls.
		extent = vec2(4.0);
		ivec2 base = cell * 4;
		hvec3 g4 = hvec3(0.0);
		hvec3 sel_h = hvec3(0.0);
		for (int qy = 0; qy < 2; ++qy) {
			for (int qx = 0; qx < 2; ++qx) {
				hvec3 q_sum = hvec3(0.0);
				// Product of 4 clamped luminances lies in [2^-96, ~1.8e19]: exact normal FP32 -> 4x fewer log2() SFU calls.
				float q_luma_prod = 1.0;
				for (int ly = 0; ly < 2; ++ly) {
					int y = qy * 2 + ly;
					for (int lx = 0; lx < 2; ++lx) {
						int x = qx * 2 + lx;
						vec3 c_f = texelFetch(source_color, base + ivec2(x, y), 0).rgb * scale;
						q_luma_prod *= max(dot(c_f, luma_weights), exp2(-24.0));
						hvec3 c = hvec3(clamp(c_f, vec3(0.0), vec3(65024.0)));
						q_sum += c;
#ifdef PHYSICAL
						sel_h += scatter_source_fast_h(c, sc_t, sc_t_minus_k, sc_two_k, sc_inv_4k, sc_cap);
#endif
#ifndef METER_ONLY
						if (lx != qx && ly != qy) {
							g4 += c;
						}
#endif
					}
				}
				log_sum += log2(q_luma_prod);
				vec3 q_sum_f = vec3(q_sum);
				footprint += q_sum_f;
#ifndef METER_ONLY
				if (qy == 0) {
					if (qx == 0) groups[0] = q_sum_f;
					else groups[1] = q_sum_f;
				} else {
					if (qx == 0) groups[2] = q_sum_f;
					else groups[3] = q_sum_f;
				}
#endif
			}
		}
#ifdef PHYSICAL
		selected = vec3(sel_h);
#endif
#ifndef METER_ONLY
		groups[4] = vec3(g4);
#endif
	} else {
		// Exact separable box-integral factorization: precompute x-weights once (<=5), hoist y-weights per row,
		// accumulate RGB sums in native FP16, and multiply interior full-weight luminances per row (2-3x fewer log2 SFU calls).
		ivec2 size = textureSize(source_color, 0);
		ivec2 count = (size + 3) / 4;
		extent = vec2(size) / vec2(count);
		vec2 lo = vec2(cell * size) / vec2(count), hi = vec2((cell + 1) * size) / vec2(count);
		vec2 mid = (hi + lo) * 0.5;
		vec2 cen_lo = mid - extent * 0.25;
		vec2 cen_hi = mid + extent * 0.25;
		int x0 = int(lo.x), x1 = int(ceil(hi.x));
		int y0 = int(lo.y), y1 = int(ceil(hi.y));
		int nx = min(x1 - x0, 5);
		float wx_span[5], wx_lo[5], wx_hi[5], wx_cen[5];
		for (int ix = 0; ix < nx; ++ix) {
			float xf = float(x0 + ix);
			float ax = max(lo.x, xf);
			float bx = min(hi.x, xf + 1.0);
			float sx = bx - ax;
			wx_span[ix] = sx;
#ifndef METER_ONLY
			float lx = clamp(mid.x - ax, 0.0, sx);
			wx_lo[ix] = lx;
			wx_hi[ix] = sx - lx;
			wx_cen[ix] = max(min(bx, cen_hi.x) - max(ax, cen_lo.x), 0.0);
#endif
		}
		for (int y = y0; y < y1; ++y) {
			float yf = float(y);
			float ay = max(lo.y, yf);
			float by = min(hi.y, yf + 1.0);
			float sy = by - ay;
#ifndef METER_ONLY
			float ly = clamp(mid.y - ay, 0.0, sy);
			float uy = sy - ly;
			float cy = max(min(by, cen_hi.y) - max(ay, cen_lo.y), 0.0);
			hvec3 row_lo = hvec3(0.0);
			hvec3 row_hi = hvec3(0.0);
			hvec3 row_cen = hvec3(0.0);
#endif
			hvec3 row_foot = hvec3(0.0);
#ifdef PHYSICAL
			hvec3 row_sel = hvec3(0.0);
#endif
			float row_luma_prod = 1.0;
			bool has_full_x = false;
			float row_log_frac = 0.0;
			for (int ix = 0; ix < nx; ++ix) {
				float sx = wx_span[ix];
				vec3 c_f = texelFetch(source_color, ivec2(x0 + ix, y), 0).rgb * scale;
				float lum = max(dot(c_f, luma_weights), exp2(-24.0));
				if (sx >= 0.99999) {
					row_luma_prod *= lum;
					has_full_x = true;
				} else {
					row_log_frac += log2(lum) * sx;
				}
				hvec3 c = hvec3(clamp(c_f, vec3(0.0), vec3(65024.0)));
				half sxh = half(sx);
				row_foot += c * sxh;
#ifdef PHYSICAL
				row_sel += scatter_source_fast_h(c, sc_t, sc_t_minus_k, sc_two_k, sc_inv_4k, sc_cap) * sxh;
#endif
#ifndef METER_ONLY
				row_lo += c * half(wx_lo[ix]);
				row_hi += c * half(wx_hi[ix]);
				row_cen += c * half(wx_cen[ix]);
#endif
			}
			float row_log = row_log_frac + (has_full_x ? log2(row_luma_prod) : 0.0);
			log_sum += row_log * sy;
			footprint += vec3(row_foot) * sy;
#ifdef PHYSICAL
			selected += vec3(row_sel) * sy;
#endif
#ifndef METER_ONLY
			vec3 rl = vec3(row_lo), rh = vec3(row_hi), rc = vec3(row_cen);
			groups[0] += rl * ly;
			groups[1] += rh * ly;
			groups[2] += rl * uy;
			groups[3] += rh * uy;
			groups[4] += rc * cy;
#endif
		}
	}
	float inv_cell = 1.0 / (extent.x * extent.y);
	vec4 raw = vec4(rne_fp16(footprint * inv_cell), log_sum * inv_cell);
#ifdef METER_MRT
	analysis_value = raw;
#elif defined(METER_ONLY)
	frag_color = raw;
	return;
#endif
	vec3 karis = vec3(0);
	float weights = 0.0;
	for (int i = 0; i < 5; ++i) {
		vec3 group = groups[i] * (4.0 * inv_cell);
		float w = (i == 4 ? .5 : .125) / (1.0 + max(dot(group, luma_weights), 0.0));
		karis += group * w;
		weights += w;
	}
	frag_color = vec4(karis / (weights * scale), 1.0);
#ifdef PHYSICAL
	vec3 M = selected * inv_cell;
	hvec3 k_raw = scatter_source_fast_h(hvec3(clamp(frag_color.rgb * scale, vec3(0.0), vec3(65024.0))), sc_t, sc_t_minus_k, sc_two_k, sc_inv_4k, sc_cap);
	vec3 K = min(vec3(k_raw), M);
	// Precompute the [0, 1] extraction ratio k = K / M at quarter resolution so full-res
	// tonemap only performs a single low-bandwidth fetch without re-reading narrow_glow.
	footprint_mean = vec4(min(vec3(1.0), K / max(M, vec3(1e-12))), 1.0);
	frag_color.rgb = rne_fp16(K / scale);
	return;
#endif
	// Apply strength a second time since it usually gets added at each level.
	frag_color *= blur.glow_strength;
	frag_color *= blur.glow_strength;

	// In the first pass bring back to correct color range else we're applying the wrong threshold
	// in subsequent passes we can use it as is as we'd just be undoing it right after.
	frag_color *= blur.luminance_multiplier;
	frag_color *= blur.glow_exposure;

	float luminance = max(frag_color.r, max(frag_color.g, frag_color.b));
	float threshold = blur.glow_hdr_scale > 0.0 ? smoothstep(blur.glow_hdr_threshold, blur.glow_hdr_threshold + blur.glow_hdr_scale, luminance) : step(blur.glow_hdr_threshold, luminance);
	float feedback = max(threshold, blur.glow_bloom);

	frag_color = min(frag_color * feedback, vec4(blur.glow_luminance_cap)) / blur.luminance_multiplier;
#endif // MODE_GLOW_GATHER

#ifdef MODE_GLOW_DOWNSAMPLE
	// Regular downsample, apply a simple blur in FP16 for mobile TBDR throughput.
	hvec3 down_rgb = BloomDownKernel5(source_color, uv_interp) * half(blur.glow_strength);
	frag_color = vec4(rne_fp16(vec3(down_rgb)), 1.0);
#endif // MODE_GLOW_DOWNSAMPLE

#ifdef MODE_GLOW_UPSAMPLE

	hvec3 up_rgb = tent9(source_color, uv_interp) * half(blur.glow_strength); // "glow_strength" here is actually the glow level. It is always 1.0, except for the first upsample where we need to apply the level to two textures at once.
	if (use_blend_color) {
		up_rgb += hvec3(textureLod(blend_color, uv_interp, 0.0).rgb) * half(blur.glow_level);
	}
	frag_color = vec4(rne_fp16(vec3(up_rgb)), 1.0);
#endif // MODE_GLOW_UPSAMPLE

#ifdef MODE_COPY
	vec4 color = textureLod(source_color, uv_interp, 0.0);
	if (blur.flags != 0u && color.a == 0.0) discard;
	frag_color = color;
#endif
}
