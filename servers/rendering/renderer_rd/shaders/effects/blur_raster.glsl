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
vec4 area_sample(sampler2D tex, vec2 center, vec2 width, vec2 shift) {
	vec2 lo=center-.5*width, hi=center+.5*width, first=floor(lo);
	vec4 sum=vec4(0);
	for (int y=0;y<4;y+=2) for (int x=0;x<4;x+=2) {
		vec2 p=first+vec2(x,y);
		vec2 a=max(vec2(0),min(hi,p+1.0)-max(lo,p));
		vec2 b=max(vec2(0),min(hi,p+2.0)-max(lo,p+1.0));
		vec2 w=a+b;
		if (w.x*w.y>0.0) sum+=textureLod(tex,(p+.5+b/w+shift)*blur.source_pixel_size,0.0)*(w.x*w.y);
	}
	return sum/(width.x*width.y);
}
vec4 BloomDownKernel5(sampler2D tex, vec2 uv) {
	ivec2 dims=textureSize(tex,0);
	vec2 width=vec2(dims)/vec2(max(dims/2,ivec2(1)));
	if (any(greaterThan(width,vec2(2.0)))) {
		vec2 center=uv*vec2(dims);
		vec4 c=area_sample(tex,center,width,vec2(0))*.5;
		for(int y=-1;y<=1;y+=2) for(int x=-1;x<=1;x+=2)
			c+=area_sample(tex,center,width,vec2(x,y))*.125;
		return c;
	}
	vec2 d = blur.source_pixel_size;
	vec4 corners = textureLod(tex, uv - d, 0.0) + textureLod(tex, uv + d, 0.0)
			+ textureLod(tex, uv + vec2(d.x,-d.y), 0.0) + textureLod(tex, uv + vec2(-d.x,d.y), 0.0);
	return textureLod(tex, uv, 0.0) * 0.5 + corners * 0.125;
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
vec3 scatter_source_fast(vec3 c, float t, float k, float t_minus_k, float two_k, float inv_4k, vec3 cap) {
	float peak = max(c.r, max(c.g, c.b));
	if (t > 0.0) {
		// Branchless hoisted threshold/knee avoids wave64 divergence inside the 16-tap gather loop.
		float soft = clamp(peak - t_minus_k, 0.0, two_k);
		float ratio = max(peak - t, (soft * soft) * inv_4k) / max(peak, 1e-6);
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
	float sc_t = blur.glow_hdr_threshold;
	float sc_k = max(blur.glow_hdr_scale, 0.0);
	float sc_t_minus_k = sc_t - sc_k;
	float sc_two_k = 2.0 * sc_k;
	float sc_inv_4k = sc_k > 1e-5 ? (0.25 / sc_k) : 0.0;
	vec3 sc_cap = vec3(blur.glow_luminance_cap);
#endif
	vec3 footprint = vec3(0), selected = vec3(0);
	float log_sum = 0.0;
	ivec2 cell = ivec2(gl_FragCoord.xy);
	vec3 groups[5] = vec3[](vec3(0), vec3(0), vec3(0), vec3(0), vec3(0));
	vec2 extent;
	if (aligned_4x4) {
		// Both source axes are exact multiples of 4, so count == size / 4 and
		// extent == 4 exactly: iterate the four 2x2 quadrants directly with zero inner branching.
		extent = vec2(4.0);
		ivec2 base = cell * 4;
		for (int qy = 0; qy < 2; ++qy) {
			for (int qx = 0; qx < 2; ++qx) {
				vec3 q_sum = vec3(0.0);
				for (int ly = 0; ly < 2; ++ly) {
					int y = qy * 2 + ly;
					for (int lx = 0; lx < 2; ++lx) {
						int x = qx * 2 + lx;
						vec3 c = texelFetch(source_color, base + ivec2(x, y), 0).rgb * scale;
						q_sum += c;
						log_sum += log2(max(dot(c, luma_weights), exp2(-24.0)));
#ifdef PHYSICAL
						selected += scatter_source_fast(c, sc_t, sc_k, sc_t_minus_k, sc_two_k, sc_inv_4k, sc_cap);
#endif
#ifndef METER_ONLY
						if (lx != qx && ly != qy) {
							groups[4] += c;
						}
#endif
					}
				}
				footprint += q_sum;
#ifndef METER_ONLY
				if (qy == 0) {
					if (qx == 0) groups[0] = q_sum;
					else groups[1] = q_sum;
				} else {
					if (qx == 0) groups[2] = q_sum;
					else groups[3] = q_sum;
				}
#endif
			}
		}
	} else {
		ivec2 size = textureSize(source_color, 0);
		ivec2 count = (size + 3) / 4;
		extent = vec2(size) / vec2(count);
		vec2 lo = vec2(cell * size) / vec2(count), hi = vec2((cell + 1) * size) / vec2(count);
		vec2 mid = (hi + lo) * 0.5;
		for (int y = int(lo.y); y < int(ceil(hi.y)); ++y) {
			for (int x = int(lo.x); x < int(ceil(hi.x)); ++x) {
				vec2 a = max(lo, vec2(x,y)), b = min(hi, vec2(x+1,y+1));
				vec2 span = b - a;
				float area = span.x * span.y;
				vec3 c = texelFetch(source_color, ivec2(x,y), 0).rgb * scale;
				footprint += c * area;
				log_sum += log2(max(dot(c, luma_weights), exp2(-24.0))) * area;
#ifdef PHYSICAL
				selected += scatter_source_fast(c, sc_t, sc_k, sc_t_minus_k, sc_two_k, sc_inv_4k, sc_cap) * area;
#endif
#ifndef METER_ONLY
				// Four quarter-cell groups and a centered group of the same area.
				// A boundary texel contributes to each intersected group exactly once.
				vec2 lower = clamp(mid - a, vec2(0), span), upper = span - lower;
				vec2 center = max(min(b, mid + extent * .25) - max(a, mid - extent * .25), vec2(0));
				groups[0] += c * (lower.x * lower.y);
				groups[1] += c * (upper.x * lower.y);
				groups[2] += c * (lower.x * upper.y);
				groups[3] += c * (upper.x * upper.y);
				groups[4] += c * (center.x * center.y);
#endif
			}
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
	vec3 M = selected / (extent.x * extent.y);
	vec3 K = min(scatter_source_fast(frag_color.rgb * scale, sc_t, sc_k, sc_t_minus_k, sc_two_k, sc_inv_4k, sc_cap), M);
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
	hvec3 down_rgb = hvec3(BloomDownKernel5(source_color, uv_interp).rgb) * half(blur.glow_strength);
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
