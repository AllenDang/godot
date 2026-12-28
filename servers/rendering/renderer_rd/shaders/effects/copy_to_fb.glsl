/**************************************************************************/
/*  copy_to_fb.glsl                                                       */
/**************************************************************************/
/*                         This file is part of:                          */
/*                             GODOT ENGINE                               */
/*                        https://godotengine.org                         */
/**************************************************************************/
/* Copyright (c) 2014-present Godot Engine contributors (see AUTHORS.md). */
/* Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.                  */
/*                                                                        */
/* Permission is hereby granted, free of charge, to any person obtaining  */
/* a copy of this software and associated documentation files (the        */
/* "Software"), to deal in the Software without restriction, including    */
/* without limitation the rights to use, copy, modify, merge, publish,    */
/* distribute, sublicense, and/or sell copies of the Software, and to     */
/* permit persons to whom the Software is furnished to do so, subject to  */
/* the following conditions:                                              */
/*                                                                        */
/* The above copyright notice and this permission notice shall be         */
/* included in all copies or substantial portions of the Software.        */
/*                                                                        */
/* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,        */
/* EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF     */
/* MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. */
/* IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY   */
/* CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,   */
/* TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE      */
/* SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.                 */
/**************************************************************************/

#[vertex]

#version 450

#VERSION_DEFINES

#ifdef USE_MULTIVIEW
#extension GL_EXT_multiview : enable
#define ViewIndex gl_ViewIndex
#endif // USE_MULTIVIEW

#define FLAG_FLIP_Y (1 << 0)
#define FLAG_USE_SECTION (1 << 1)
#define FLAG_FORCE_LUMINANCE (1 << 2)
#define FLAG_ALPHA_TO_ZERO (1 << 3)
#define FLAG_SRGB (1 << 4)
#define FLAG_ALPHA_TO_ONE (1 << 5)
#define FLAG_LINEAR (1 << 6)
#define FLAG_NORMAL (1 << 7)
#define FLAG_USE_SRC_SECTION (1 << 8)

#ifdef USE_MULTIVIEW
layout(location = 0) out vec3 uv_interp;
#else
layout(location = 0) out vec2 uv_interp;
#endif

layout(push_constant, std430) uniform Params {
	vec4 section;
	vec2 pixel_size;
	float luminance_multiplier;
	uint flags;

	vec4 color;
	uint frame_index;
	uint dither_levels;
	uvec2 pad;
}
params;

void main() {
	vec2 base_arr[4] = vec2[](vec2(0.0, 0.0), vec2(0.0, 1.0), vec2(1.0, 1.0), vec2(1.0, 0.0));
	uv_interp.xy = base_arr[gl_VertexIndex];
#ifdef USE_MULTIVIEW
	uv_interp.z = ViewIndex;
#endif
	vec2 vpos = uv_interp.xy;
	if (bool(params.flags & FLAG_USE_SECTION)) {
		vpos = params.section.xy + vpos * params.section.zw;
	}

	gl_Position = vec4(vpos * 2.0 - 1.0, 0.0, 1.0);

	if (bool(params.flags & FLAG_FLIP_Y)) {
		uv_interp.y = 1.0 - uv_interp.y;
	}

	if (bool(params.flags & FLAG_USE_SRC_SECTION)) {
		uv_interp.xy = params.section.xy + uv_interp.xy * params.section.zw;
	}
}

#[fragment]

#version 450

#VERSION_DEFINES

#ifdef MODE_BILATERAL_UPSAMPLE
void bilateral_accum_tap(vec4 c_k, float raw_h, float bil_w_k, bool is_ortho, float z_near, float z_far, float z_mul, float z_diff, float lin_full, float inv_sigma_sq16, inout vec4 accum, inout float w_sum, inout vec4 best_col, inout float best_diff, inout float best_lin_h) {
	float lin_h = is_ortho
			? mix(z_far, z_near, raw_h)
			: z_mul / max(z_near + raw_h * z_diff, 1e-6);
	float abs_diff = abs(lin_full - lin_h);
	if (abs_diff < best_diff) {
		best_diff = abs_diff;
		best_col = c_k;
		best_lin_h = lin_h;
	}
	float rel_diff = abs_diff / max(min(lin_full, lin_h), 0.1);
	float w_depth = 1.0 / (1.0 + rel_diff * rel_diff * inv_sigma_sq16);
	float w = bil_w_k * w_depth;
	accum += c_k * w;
	w_sum += w;
}
#endif

#define FLAG_FLIP_Y (1 << 0)
#define FLAG_USE_SECTION (1 << 1)
#define FLAG_FORCE_LUMINANCE (1 << 2)
#define FLAG_ALPHA_TO_ZERO (1 << 3)
#define FLAG_SRGB (1 << 4)
#define FLAG_ALPHA_TO_ONE (1 << 5)
#define FLAG_LINEAR (1 << 6)
#define FLAG_NORMAL (1 << 7)

layout(push_constant, std430) uniform Params {
	vec4 section;
	vec2 pixel_size;
	float luminance_multiplier;
	uint flags;

	vec4 color;
	uint frame_index;
	uint dither_levels;
	uvec2 pad;
}
params;

#ifndef MODE_SET_COLOR
#ifdef USE_MULTIVIEW
layout(location = 0) in vec3 uv_interp;
#else
layout(location = 0) in vec2 uv_interp;
#endif

#ifdef USE_MULTIVIEW
layout(set = 0, binding = 0) uniform sampler2DArray source_color;
#ifdef MODE_TWO_SOURCES
layout(set = 1, binding = 0) uniform sampler2DArray source_depth;
layout(location = 1) out float depth;
#endif /* MODE_TWO_SOURCES */
#else /* USE_MULTIVIEW */
layout(set = 0, binding = 0) uniform sampler2D source_color;
#ifdef MODE_TWO_SOURCES
layout(set = 1, binding = 0) uniform sampler2D source_color2;
#endif /* MODE_TWO_SOURCES */
#ifdef MODE_BILATERAL_UPSAMPLE
layout(set = 0, binding = 1) uniform sampler2D source_half_depth;
layout(set = 0, binding = 2) uniform sampler2D source_full_depth;
#endif /* MODE_BILATERAL_UPSAMPLE */
#endif /* USE_MULTIVIEW */
#endif /* !SET_COLOR */

#include "animated_dither_inc.glsl"
layout(constant_id = 0) const bool final_dither = false;

#ifdef MODE_DEPTH_PAIR
layout(set = 0, binding = 1) uniform sampler2D nearest_depth;
layout(location = 1) out float opaque_depth;
#endif

#ifndef MODE_COPY_DEPTH
layout(location = 0) out vec4 frag_color;
#endif

vec3 linear_to_srgb(vec3 color) {
	const vec3 a = vec3(0.055f);
	return mix((vec3(1.0f) + a) * pow(color.rgb, vec3(1.0f / 2.4f)) - a, 12.92f * color.rgb, lessThan(color.rgb, vec3(0.0031308f)));
}

vec3 srgb_to_linear(vec3 color) {
	return mix(pow((color.rgb + vec3(0.055)) * (1.0 / (1.0 + 0.055)), vec3(2.4)), color.rgb * (1.0 / 12.92), lessThan(color.rgb, vec3(0.04045)));
}

void main() {
#ifdef MODE_SET_COLOR
	frag_color = params.color;
#elif defined(MODE_DEPTH_PAIR)
	frag_color = textureLod(source_color, uv_interp, 0.0);
	opaque_depth = textureLod(nearest_depth, uv_interp, 0.0).r;
#else

#ifdef USE_MULTIVIEW
	vec3 uv = uv_interp;
#else
	vec2 uv = uv_interp;
#endif

#ifdef MODE_PANORAMA_TO_DP
	// Note, multiview and panorama should not be mixed at this time

	//obtain normal from dual paraboloid uv
#define M_PI 3.14159265359

	float side;
	uv.y = modf(uv.y * 2.0, side);
	side = side * 2.0 - 1.0;
	vec3 normal = vec3(uv * 2.0 - 1.0, 0.0);
	normal.z = 0.5 - 0.5 * ((normal.x * normal.x) + (normal.y * normal.y));
	normal *= -side;
	normal = normalize(normal);

	//now convert normal to panorama uv

	vec2 st = vec2(atan(normal.x, normal.z), acos(normal.y));

	if (st.x < 0.0) {
		st.x += M_PI * 2.0;
	}

	uv = st / vec2(M_PI * 2.0, M_PI);

	if (side < 0.0) {
		//uv.y = 1.0 - uv.y;
		uv = 1.0 - uv;
	}
#endif /* MODE_PANORAMA_TO_DP */

#ifdef MODE_COPY_DEPTH
	vec4 d_quad = textureGather(source_color, uv, 0);
	bool use_min_d = ((int(gl_FragCoord.x) ^ int(gl_FragCoord.y)) & 1) != 0;
	float d_min = min(min(d_quad.x, d_quad.y), min(d_quad.z, d_quad.w));
	float d_max = max(max(d_quad.x, d_quad.y), max(d_quad.z, d_quad.w));
	gl_FragDepth = use_min_d ? d_min : d_max;
#else
#ifdef USE_MULTIVIEW
	vec4 color = textureLod(source_color, uv, 0.0);
#ifdef MODE_TWO_SOURCES
	// In multiview our 2nd input will be our depth map
	depth = textureLod(source_depth, uv, 0.0).r;
#endif /* MODE_TWO_SOURCES */

#else /* USE_MULTIVIEW */
#ifdef MODE_BILATERAL_UPSAMPLE
	// 4-tap depth-aware bilateral upsample for half-res premultiplied translucent particles.
	// params.section = (half_inv_x, half_inv_y, z_near, z_far);
	// params.pixel_size = (is_orthogonal, depth_sigma).
	vec2 half_inv = max(params.section.xy, vec2(1e-6));
	vec2 half_coord = uv / half_inv - vec2(0.5);
	vec2 base_cell = floor(half_coord);
	vec2 frac = clamp(half_coord - base_cell, vec2(0.0), vec2(1.0));
	vec2 uv_min = half_inv * 0.5;
	vec2 uv_max = vec2(1.0) - uv_min;

	vec2 tap_uv0 = clamp((base_cell + vec2(0.5, 0.5)) * half_inv, uv_min, uv_max);
	vec2 tap_uv1 = clamp((base_cell + vec2(1.5, 0.5)) * half_inv, uv_min, uv_max);
	vec2 tap_uv2 = clamp((base_cell + vec2(0.5, 1.5)) * half_inv, uv_min, uv_max);
	vec2 tap_uv3 = clamp((base_cell + vec2(1.5, 1.5)) * half_inv, uv_min, uv_max);

	// Fetch the 4 half-res color taps first and discard empty sky/arena pixels before touching
	// full-res 2K depth, half-res depth, or ROP premul blend (skips 50-75% of 2K pixels on mobile).
	const vec4 HALF_RES_MAX = vec4(65504.0, 65504.0, 65504.0, 1.0);
	vec4 c_tap0 = clamp(textureLod(source_color, tap_uv0, 0.0), vec4(0.0), HALF_RES_MAX);
	vec4 c_tap1 = clamp(textureLod(source_color, tap_uv1, 0.0), vec4(0.0), HALF_RES_MAX);
	vec4 c_tap2 = clamp(textureLod(source_color, tap_uv2, 0.0), vec4(0.0), HALF_RES_MAX);
	vec4 c_tap3 = clamp(textureLod(source_color, tap_uv3, 0.0), vec4(0.0), HALF_RES_MAX);
	vec4 c_sum = c_tap0 + c_tap1 + c_tap2 + c_tap3;
	if (dot(c_sum, vec4(1.0)) <= 1.0e-5) {
		discard;
	}

	float z_near = max(params.section.z, 1e-4);
	float z_far = max(params.section.w, z_near + 1e-3);
	float z_mul = z_near * z_far;
	float z_diff = z_far - z_near;
	bool is_ortho = params.pixel_size.x > 0.5;
	float inv_sigma_sq16 = 16.0 / max(params.pixel_size.y * params.pixel_size.y, 1e-6);

	float raw_full_d = clamp(textureLod(source_full_depth, uv, 0.0).r, 0.0, 1.0);
	float lin_full = is_ortho
			? mix(z_far, z_near, raw_full_d)
			: z_mul / max(z_near + raw_full_d * z_diff, 1e-6);

	// Single 4-texel textureGather collapses 4 scalar half-depth fetches into 1 texture instruction.
	// Gather component order: .w=(i0,j0), .z=(i1,j0), .x=(i0,j1), .y=(i1,j1).
	vec2 gather_uv = clamp((base_cell + vec2(1.0, 1.0)) * half_inv, uv_min, uv_max);
	vec4 raw_h_gather = clamp(textureGather(source_half_depth, gather_uv, 0), vec4(0.0), vec4(1.0));

	float bil_w0 = (1.0 - frac.x) * (1.0 - frac.y);
	float bil_w1 = frac.x * (1.0 - frac.y);
	float bil_w2 = (1.0 - frac.x) * frac.y;
	float bil_w3 = frac.x * frac.y;

	vec4 accum = vec4(0.0);
	float w_sum = 0.0;
	vec4 best_col = vec4(0.0);
	float best_diff = 1e30;
	float best_lin_h = lin_full;
	bilateral_accum_tap(c_tap0, raw_h_gather.w, bil_w0, is_ortho, z_near, z_far, z_mul, z_diff, lin_full, inv_sigma_sq16, accum, w_sum, best_col, best_diff, best_lin_h);
	bilateral_accum_tap(c_tap1, raw_h_gather.z, bil_w1, is_ortho, z_near, z_far, z_mul, z_diff, lin_full, inv_sigma_sq16, accum, w_sum, best_col, best_diff, best_lin_h);
	bilateral_accum_tap(c_tap2, raw_h_gather.x, bil_w2, is_ortho, z_near, z_far, z_mul, z_diff, lin_full, inv_sigma_sq16, accum, w_sum, best_col, best_diff, best_lin_h);
	bilateral_accum_tap(c_tap3, raw_h_gather.y, bil_w3, is_ortho, z_near, z_far, z_mul, z_diff, lin_full, inv_sigma_sq16, accum, w_sum, best_col, best_diff, best_lin_h);
	bool fg_occluder_only_bg = (w_sum <= 1e-4) && (lin_full < best_lin_h) && (best_diff > max(lin_full, 0.1) * 0.5);
	vec4 color = (w_sum > 1e-4) ? (accum / w_sum) : (fg_occluder_only_bg ? vec4(0.0) : best_col);
	if (any(isnan(color)) || any(isinf(color))) {
		color = vec4(0.0);
	}
	color = clamp(color, vec4(0.0), HALF_RES_MAX);
#else /* MODE_BILATERAL_UPSAMPLE */
	vec4 color = textureLod(source_color, uv, 0.0);
#ifdef MODE_TWO_SOURCES
	color += textureLod(source_color2, uv, 0.0);
#endif /* MODE_TWO_SOURCES */
#endif /* MODE_BILATERAL_UPSAMPLE */
#endif /* USE_MULTIVIEW */

	if (bool(params.flags & FLAG_FORCE_LUMINANCE)) {
		color.rgb = vec3(max(max(color.r, color.g), color.b));
	}
	if (bool(params.flags & FLAG_ALPHA_TO_ZERO)) {
		color.rgb *= color.a;
	}
	if (bool(params.flags & FLAG_SRGB)) {
		color.rgb = linear_to_srgb(color.rgb);
		color.rgb = clamp(color.rgb, vec3(0.0), vec3(1.0));
	}
	if (bool(params.flags & FLAG_ALPHA_TO_ONE)) {
		color.a = 1.0;
	}
	if (bool(params.flags & FLAG_LINEAR)) {
		color.rgb = srgb_to_linear(color.rgb);
	}
	if (bool(params.flags & FLAG_NORMAL)) {
		color.rgb = normalize(color.rgb * 2.0 - 1.0) * 0.5 + 0.5;
	}

	frag_color = color / params.luminance_multiplier;
	if (final_dither) {
		frag_color.rgb += animated_ign_tpdf(gl_FragCoord.xy, params.frame_index) / float(params.dither_levels);
	}
#endif // MODE_COPY_DEPTH
#endif // MODE_SET_COLOR
}
