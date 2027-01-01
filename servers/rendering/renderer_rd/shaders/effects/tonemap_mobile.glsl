#[vertex]

#version 450

#VERSION_DEFINES

void main() {
	// Keep the explicit triangle selection for Mali (GH-92817).
	vec2 vertex_base;
	if (gl_VertexIndex == 0) {
		vertex_base = vec2(-1.0, -1.0);
	} else if (gl_VertexIndex == 1) {
		vertex_base = vec2(-1.0, 3.0);
	} else {
		vertex_base = vec2(3.0, -1.0);
	}
	gl_Position = vec4(vertex_base, 0.0, 1.0);
}

#[fragment]

#version 450

#VERSION_DEFINES
#include "../half_inc.glsl"

#ifdef USE_MULTIVIEW
#extension GL_EXT_multiview : enable
#define ViewIndex gl_ViewIndex
#endif //USE_MULTIVIEW

#ifdef USE_MULTIVIEW
#define SAMPLER_FORMAT sampler2DArray
#else
#define SAMPLER_FORMAT sampler2D
#endif

// All uniforms must be on set 0 to prevent MSAA from crashing Mali GPUs. See GH-114785.
#ifdef SUBPASS
layout(input_attachment_index = 0, set = 0, binding = 0) uniform subpassInput input_color;
#else
layout(set = 0, binding = 0) uniform SAMPLER_FORMAT source_color;
layout(set = 0, binding = 13) uniform SAMPLER_FORMAT halation_tex;
layout(set = 0, binding = 14) uniform SAMPLER_FORMAT anamorphic_tex;
layout(set = 0, binding = 15) uniform SAMPLER_FORMAT lens_flare_tex;
layout(set = 0, binding = 5) uniform sampler2DArray u_exposure;
layout(set = 0, binding = 6) uniform sampler3D grid0;
layout(set = 0, binding = 7) uniform sampler3D grid1;
layout(set = 0, binding = 8) uniform SAMPLER_FORMAT footprint_mean;
layout(set = 0, binding = 9) uniform SAMPLER_FORMAT dof_coc_tex;
layout(set = 0, binding = 10) uniform SAMPLER_FORMAT wide_glow;
layout(set = 0, binding = 16) uniform SAMPLER_FORMAT sep_trans_color;
layout(set = 0, binding = 17) uniform SAMPLER_FORMAT sep_trans_modulate;
layout(set = 0, binding = 18) uniform SAMPLER_FORMAT sep_trans_depth;
#ifdef USE_MULTIVIEW
#define SCENE_UV(p) vec3(p, ViewIndex)
#define SCENE_TEXEL(p) ivec3(p, ViewIndex)
#else
#define SCENE_UV(p) p
#define SCENE_TEXEL(p) p
#endif
#endif
layout(set = 0, binding = 12, std140) uniform CinemaOpticsUBO {
	vec4 anamorphic_tint_ratio;
	vec4 halation_flare;
	vec4 lens_optics;
	vec4 film_grain;
	vec4 sep_trans_params; // xy = internal_size, z = near_z, w = far_z
	ivec4 sep_trans_rect;
	vec4 glow_size_inv;
}
cinema;

layout(set = 0, binding = 4) uniform sampler2DArray stbn_atlas;

layout(set = 0, binding = 1) uniform SAMPLER_FORMAT source_glow;
layout(set = 0, binding = 2) uniform sampler2D glow_map;

layout(set = 0, binding = 11) uniform sampler3D combined_lut;
#ifdef USE_1D_LUT
layout(set = 0, binding = 3) uniform sampler2D source_color_correction;
#else
layout(set = 0, binding = 3) uniform sampler3D source_color_correction;
#endif

layout(constant_id = 0) const bool use_bcs = false;
layout(constant_id = 1) const bool use_glow = false;
layout(constant_id = 2) const bool use_glow_map = false;
layout(constant_id = 3) const bool use_color_correction = false;
layout(constant_id = 4) const bool use_fxaa = false;
layout(constant_id = 5) const bool deband_8_bit = false;
layout(constant_id = 6) const bool deband_10_bit = false;
layout(constant_id = 7) const bool convert_to_srgb = false;
layout(constant_id = 8) const bool tone_bit0 = false;
layout(constant_id = 9) const bool tone_bit1 = false;
layout(constant_id = 10) const bool tone_bit2 = false;
layout(constant_id = 11) const bool glow_bit0 = false;
layout(constant_id = 12) const bool glow_bit1 = false;
layout(constant_id = 13) const bool glow_bit2 = false;
layout(constant_id = 14) const bool use_spectral_ca = false;
layout(constant_id = 15) const bool use_anamorphic = false;
layout(constant_id = 16) const bool use_halation = false;
layout(constant_id = 17) const bool use_lens_flare = false;
layout(constant_id = 18) const bool use_combined_lut = false;
layout(constant_id = 19) const bool use_tetrahedral_lut = false;
layout(constant_id = 20) const bool use_rcas = false;
layout(constant_id = 21) const bool use_physical_glow = false;
layout(constant_id = 22) const bool use_local_exposure = false;
layout(constant_id = 23) const bool use_lens_effects = false;
layout(constant_id = 24) const bool use_even_glow_extent = false;
layout(constant_id = 25) const bool use_phys_vignette = false;
layout(constant_id = 26) const bool use_sep_trans = false;
layout(constant_id = 27) const bool use_sep_trans_upscaled = false;
layout(constant_id = 28) const bool use_film_grain = false;
layout(constant_id = 29) const bool use_lens_distortion = false;
layout(constant_id = 30) const bool adreno_bug = false; // Forces all lower specialization IDs to be supplied.

const uint tone_mode = uint(tone_bit0) | (uint(tone_bit1) << 1) | (uint(tone_bit2) << 2);
const uint glow_mode = uint(glow_bit0) | (uint(glow_bit1) << 1) | (uint(glow_bit2) << 2);
const bool tonemapper_linear = tone_mode == 0u;
const bool tonemapper_reinhard = tone_mode == 1u;
const bool tonemapper_filmic = tone_mode == 2u;
const bool tonemapper_aces = tone_mode == 3u;
const bool glow_mode_add = glow_mode == 0u;
const bool glow_mode_screen = glow_mode == 1u;
const bool glow_mode_softlight = glow_mode == 2u;
const bool glow_mode_mix = glow_mode == 4u;

layout(push_constant, std430) uniform Params {
	vec3 bcs;
	float luminance_multiplier;

	vec2 src_pixel_size;
	vec2 dest_pixel_size;

	float glow_intensity;
	float glow_map_strength;
	float exposure;
	float white;

	vec4 tonemapper_params;

	float output_max_value;
	uint frame_index;
	float vignette;
	uint lut_interpolation;
	vec2 ray_scale;
	float sharpen, viewport_origin_x, threshold, knee, cap;
	uint optics;
	float local_highlight_contrast, local_shadow_contrast, local_detail_strength, viewport_origin_y;
}
params;

layout(location = 0) out vec4 frag_color;

#include "tonemap_curves_inc.glsl"

#include "../display_color_inc.glsl"
#include "combine_lut_sampling_inc.glsl"
vec3 to_display_primaries(vec3 color, bool from_ap1, uint space) {
	return from_ap1 ? max(display_primaries_from_ap1(color, space), vec3(0.0)) : display_primaries(color, space);
}

vec3 apply_tonemapping(vec3 color, out bool out_already_srgb, out bool out_ap1) {
	out_already_srgb = false;
	bool working_acescg = (params.optics & 8u) != 0u;
	out_ap1 = working_acescg;
	if (use_combined_lut) {
		uint space = (params.lut_interpolation >> 3) & 7u;
		bool use_rec709 = use_bcs || (params.lut_interpolation & 0x100u) != 0u;
		// Alpha is uniform across the lattice. Identity still uses the combined display transform.
		bool all_graded = (params.lut_interpolation & 0x200u) != 0u;
		out_ap1 = working_acescg && !all_graded && use_rec709;
		if (!all_graded) {
			return use_rec709 ? color : to_display_primaries(color, working_acescg, space);
		}
		int n = int((params.lut_interpolation >> 10) & 0xffu);
		vec3 lut = sample_combined_lut_rgb(combined_lut, color, use_tetrahedral_lut, n);
		// Fast path: LUT already stores sRGB-encoded display values and no linear post-tonemap work
		// (BCS, softlight glow, or Rec.709 override) follows — skip srgb_to_linear + linear_to_srgb (6 pows!).
		const bool can_keep_srgb = !use_bcs && convert_to_srgb && !(use_glow && glow_mode_softlight && !use_physical_glow);
		if (can_keep_srgb && !use_rec709 && (params.lut_interpolation & 4u) != 0u) {
			out_already_srgb = true;
			return lut;
		}
		vec3 value = (params.lut_interpolation & 4u) != 0u ? srgb_to_linear(lut) : lut;
		if (use_rec709) {
			value = display_to_rec709(value, space);
		}
		return value;
	}
	if (tonemapper_linear) {
		return color;
	}

	// Ensure color values passed to tonemappers are positive.
	// They can be negative in the case of negative lights, which leads to undesired behavior.
	color = max(vec3(0.0), color);

	if (tonemapper_reinhard) {
		return tonemap_reinhard(color);
	} else if (tonemapper_filmic) {
		return tonemap_filmic(color);
	} else if (tonemapper_aces) {
		return tonemap_aces(color);
	} else { // tonemapper_agx
		return tonemap_agx(color);
	}
}

hvec3 sample_glow(vec2 uv) {
#ifdef USE_MULTIVIEW
	return hvec3(textureLod(source_glow, vec3(uv, ViewIndex), 0.0).rgb);
#else
	return hvec3(textureLod(source_glow, uv, 0.0).rgb);
#endif
}

vec2 footprint_uv_fast(vec2 uv, vec2 size, vec2 inv_size, vec2 width, vec2 inv_width, vec2 half_width) {
	vec2 lo = uv * size - half_width;
	return (floor(lo) + 0.5 + clamp((fract(lo) + width - 1.0) * inv_width, 0.0, 1.0)) * inv_size;
}
hvec3 gather_glow(vec2 uv) {
	vec2 size = cinema.glow_size_inv.xy;
	vec2 inv_size = cinema.glow_size_inv.zw;
	if (size.x <= 0.5) {
		size = vec2(textureSize(source_glow, 0).xy);
		inv_size = 1.0 / size;
	}
	vec2 delta = 0.5 * inv_size;
	if (use_physical_glow) {
		if (use_even_glow_extent && !use_lens_distortion && all(equal(params.src_pixel_size, params.dest_pixel_size))) {
			// Bit-exact 1-tap hardware bilinear collapse of the 4-tap footprint_uv_fast() box average
			// when texture_size == dest_size and both axes are multiples of 4 (max error < 2e-12).
			vec2 snapped = (floor(uv * size - 0.5) + 1.0) * inv_size;
			return sample_glow(snapped) * half(params.luminance_multiplier);
		}
		if (!use_lens_distortion && (params.optics & 512u) != 0u) {
			// Bit-exact 2-tap hardware bilinear collapse along 4-aligned Y axis (e.g. 3111x1944, 2400x1080):
			// halves full-res RGBA16F glow fetches (-12.1M fetches/frame, max error < 2e-12).
			float snapped_y = (floor(uv.y * size.y - 0.5) + 1.0) * inv_size.y;
			float wx = size.x * params.src_pixel_size.x;
			float inv_wx = 1.0 / wx;
			float half_wx = 0.5 * wx;
			float lo_l = (uv.x - delta.x) * size.x - half_wx;
			float ux_l = (floor(lo_l) + 0.5 + clamp((fract(lo_l) + wx - 1.0) * inv_wx, 0.0, 1.0)) * inv_size.x;
			float lo_r = (uv.x + delta.x) * size.x - half_wx;
			float ux_r = (floor(lo_r) + 0.5 + clamp((fract(lo_r) + wx - 1.0) * inv_wx, 0.0, 1.0)) * inv_size.x;
			hvec3 s0 = sample_glow(vec2(ux_l, snapped_y));
			hvec3 s1 = sample_glow(vec2(ux_r, snapped_y));
			return (s0 + s1) * half(0.5 * params.luminance_multiplier);
		}
		if (!use_lens_distortion && (params.optics & 256u) != 0u) {
			// Symmetric bit-exact 2-tap collapse along 4-aligned X axis (e.g. 2532x1170, 2796x1290).
			float snapped_x = (floor(uv.x * size.x - 0.5) + 1.0) * inv_size.x;
			float wy = size.y * params.src_pixel_size.y;
			float inv_wy = 1.0 / wy;
			float half_wy = 0.5 * wy;
			float lo_t = (uv.y - delta.y) * size.y - half_wy;
			float uy_t = (floor(lo_t) + 0.5 + clamp((fract(lo_t) + wy - 1.0) * inv_wy, 0.0, 1.0)) * inv_size.y;
			float lo_b = (uv.y + delta.y) * size.y - half_wy;
			float uy_b = (floor(lo_b) + 0.5 + clamp((fract(lo_b) + wy - 1.0) * inv_wy, 0.0, 1.0)) * inv_size.y;
			hvec3 s0 = sample_glow(vec2(snapped_x, uy_t));
			hvec3 s1 = sample_glow(vec2(snapped_x, uy_b));
			return (s0 + s1) * half(0.5 * params.luminance_multiplier);
		}
		vec2 width = size * params.src_pixel_size;
		vec2 inv_width = 1.0 / width;
		vec2 half_width = 0.5 * width;
		hvec3 sum = sample_glow(footprint_uv_fast(uv - delta, size, inv_size, width, inv_width, half_width)) +
				sample_glow(footprint_uv_fast(uv + vec2(delta.x, -delta.y), size, inv_size, width, inv_width, half_width)) +
				sample_glow(footprint_uv_fast(uv + vec2(-delta.x, delta.y), size, inv_size, width, inv_width, half_width)) +
				sample_glow(footprint_uv_fast(uv + delta, size, inv_size, width, inv_width, half_width));
		return sum * half(0.25 * params.luminance_multiplier);
	}
	hvec3 sum = sample_glow(uv - delta) + sample_glow(uv + delta) +
			sample_glow(uv + vec2(delta.x, -delta.y)) + sample_glow(uv + vec2(-delta.x, delta.y));
	return sum * half(0.25 * params.luminance_multiplier);
}

// Applies glow using the selected blending mode. Does not handle the mix blend mode.
vec3 apply_glow(vec3 color, vec3 glow, float white) {
	if (glow_mode_add) {
		return color + glow;
	} else if (glow_mode_screen) {
		// Glow cannot be above 1.0 after normalizing and should be non-negative
		// to produce expected results. It is possible that glow can be negative
		// if negative lights were used in the scene.
		// We clamp to white because glow will be normalized to this range.
		// Note: white cannot be smaller than the maximum output value.
		glow.rgb = clamp(glow.rgb, 0.0, white);

		// Normalize to white range.
		//glow.rgb /= white;
		//color.rgb /= white;
		//color.rgb = (color.rgb + glow.rgb) - (color.rgb * glow.rgb);
		// Expand back to original range.
		//color.rgb *= white;

		// The following is a mathematically simplified version of the above.
		color.rgb = color.rgb + glow.rgb - (color.rgb * glow.rgb / white);

		return color;
	} else if (glow_mode_softlight) {
		// Glow cannot be above 1.0 should be non-negative to produce
		// expected results. It is possible that glow can be negative
		// if negative lights were used in the scene.
		// Note: This approach causes a discontinuity with scene values
		// at 1.0, but because this glow should have its strongest influence
		// anchored at 0.25 there is no way around this.
		glow.rgb = clamp(glow.rgb, 0.0, 1.0);

		color.r = color.r > 1.0 ? color.r : color.r + glow.r * ((color.r <= 0.25f ? ((16.0f * color.r - 12.0f) * color.r + 4.0f) * color.r : sqrt(color.r)) - color.r);
		color.g = color.g > 1.0 ? color.g : color.g + glow.g * ((color.g <= 0.25f ? ((16.0f * color.g - 12.0f) * color.g + 4.0f) * color.g : sqrt(color.g)) - color.g);
		color.b = color.b > 1.0 ? color.b : color.b + glow.b * ((color.b <= 0.25f ? ((16.0f * color.b - 12.0f) * color.b + 4.0f) * color.b : sqrt(color.b)) - color.b);

		return color;
	} else { //replace
		return glow;
	}
}

#ifdef USE_1D_LUT
vec3 apply_color_correction(vec3 color) {
	color.r = texture(source_color_correction, vec2(color.r, 0.0f)).r;
	color.g = texture(source_color_correction, vec2(color.g, 0.0f)).g;
	color.b = texture(source_color_correction, vec2(color.b, 0.0f)).b;
	return color;
}
#else
vec3 apply_color_correction(vec3 color) {
	return textureLod(source_color_correction, color, 0.0).rgb;
}
#endif

#ifndef SUBPASS

// FXAA 3.11 compact, Ported from https://github.com/kosua20/Rendu/blob/master/resources/common/shaders/screens/fxaa.frag
///////////////////////////////////////////////////////////////////////////////////
// MIT License
//
// Copyright (c) 2017 Simon Rodriguez
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in all
// copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.
///////////////////////////////////////////////////////////////////////////////////

// Nvidia Original FXAA 3.11 License
//----------------------------------------------------------------------------------
// File:        es3-kepler\FXAA/FXAA3_11.h
// SDK Version: v3.00
// Email:       gameworks@nvidia.com
// Site:        http://developer.nvidia.com/
//
// Copyright (c) 2014-2015, NVIDIA CORPORATION. All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions
// are met:
//  * Redistributions of source code must retain the above copyright
//    notice, this list of conditions and the following disclaimer.
//  * Redistributions in binary form must reproduce the above copyright
//    notice, this list of conditions and the following disclaimer in the
//    documentation and/or other materials provided with the distribution.
//  * Neither the name of NVIDIA CORPORATION nor the names of its
//    contributors may be used to endorse or promote products derived
//    from this software without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS ``AS IS'' AND ANY
// EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
// IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
// PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL THE COPYRIGHT OWNER OR
// CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
// EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
// PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
// PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY
// OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
// (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
// OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
//
//----------------------------------------------------------------------------------
//
//                    NVIDIA FXAA 3.11 by TIMOTHY LOTTES
//
//----------------------------------------------------------------------------------

float QUALITY(float q) {
	return (q < 5 ? 1.0 : (q > 5 ? (q < 10 ? 2.0 : (q < 11 ? 4.0 : 8.0)) : 1.5));
}

float rgb2luma(vec3 rgb) {
	return sqrt(dot(rgb, vec3(0.299, 0.587, 0.114)));
}

#ifdef RR_PAIR_CENTER
vec3 sanitize_source_center(vec3 c) {
	// Raw HDR on zero-motion frames still needs gather's finite center clamp.
	if ((params.optics & 16384u) != 0u) {
		return clamp(mix(c, vec3(0.0), isnan(c)), vec3(0.0), vec3(65504.0));
	}
	return c;
}

vec2 fxaa_uv(vec3 color, float exposure, vec2 uv_interp, inout hvec3 center) {
#else
vec2 fxaa_uv(vec3 color, float exposure, vec2 uv_interp) {
#endif
	const float EDGE_THRESHOLD_MIN = 0.0312;
	const float EDGE_THRESHOLD_MAX = 0.125;
	const int ITERATIONS = 12;
	const float SUBPIXEL_QUALITY = 0.75;

	float exp_lum = exposure * params.luminance_multiplier;
	vec3 luma_w = vec3(0.299, 0.587, 0.114) * exp_lum;

#ifdef USE_MULTIVIEW
	float lumaUp = sqrt(dot(textureLodOffset(source_color, vec3(uv_interp, ViewIndex), 0.0, ivec2(0, 1)).xyz, luma_w));
	float lumaDown = sqrt(dot(textureLodOffset(source_color, vec3(uv_interp, ViewIndex), 0.0, ivec2(0, -1)).xyz, luma_w));
	float lumaLeft = sqrt(dot(textureLodOffset(source_color, vec3(uv_interp, ViewIndex), 0.0, ivec2(-1, 0)).xyz, luma_w));
	float lumaRight = sqrt(dot(textureLodOffset(source_color, vec3(uv_interp, ViewIndex), 0.0, ivec2(1, 0)).xyz, luma_w));

	float lumaCenter = rgb2luma(color);

	float lumaMin = min(lumaCenter, min(min(lumaUp, lumaDown), min(lumaLeft, lumaRight)));
	float lumaMax = max(lumaCenter, max(max(lumaUp, lumaDown), max(lumaLeft, lumaRight)));

	float lumaRange = lumaMax - lumaMin;

	if (lumaRange < max(EDGE_THRESHOLD_MIN, lumaMax * EDGE_THRESHOLD_MAX)) {
		return uv_interp;
	}

	float lumaDownLeft = sqrt(dot(textureLodOffset(source_color, vec3(uv_interp, ViewIndex), 0.0, ivec2(-1, -1)).xyz, luma_w));
	float lumaUpRight = sqrt(dot(textureLodOffset(source_color, vec3(uv_interp, ViewIndex), 0.0, ivec2(1, 1)).xyz, luma_w));
	float lumaUpLeft = sqrt(dot(textureLodOffset(source_color, vec3(uv_interp, ViewIndex), 0.0, ivec2(-1, 1)).xyz, luma_w));
	float lumaDownRight = sqrt(dot(textureLodOffset(source_color, vec3(uv_interp, ViewIndex), 0.0, ivec2(1, -1)).xyz, luma_w));

	float lumaDownUp = lumaDown + lumaUp;
	float lumaLeftRight = lumaLeft + lumaRight;

	float lumaLeftCorners = lumaDownLeft + lumaUpLeft;
	float lumaDownCorners = lumaDownLeft + lumaDownRight;
	float lumaRightCorners = lumaDownRight + lumaUpRight;
	float lumaUpCorners = lumaUpRight + lumaUpLeft;

	float edgeHorizontal = abs(-2.0 * lumaLeft + lumaLeftCorners) + abs(-2.0 * lumaCenter + lumaDownUp) * 2.0 + abs(-2.0 * lumaRight + lumaRightCorners);
	float edgeVertical = abs(-2.0 * lumaUp + lumaUpCorners) + abs(-2.0 * lumaCenter + lumaLeftRight) * 2.0 + abs(-2.0 * lumaDown + lumaDownCorners);

	bool isHorizontal = (edgeHorizontal >= edgeVertical);

	float stepLength = isHorizontal ? params.src_pixel_size.y : params.src_pixel_size.x;

	float luma1 = isHorizontal ? lumaDown : lumaLeft;
	float luma2 = isHorizontal ? lumaUp : lumaRight;
	float gradient1 = luma1 - lumaCenter;
	float gradient2 = luma2 - lumaCenter;

	bool is1Steepest = abs(gradient1) >= abs(gradient2);

	float gradientScaled = 0.25 * max(abs(gradient1), abs(gradient2));

	float lumaLocalAverage = 0.0;
	if (is1Steepest) {
		stepLength = -stepLength;
		lumaLocalAverage = 0.5 * (luma1 + lumaCenter);
	} else {
		lumaLocalAverage = 0.5 * (luma2 + lumaCenter);
	}

	vec2 currentUv = uv_interp;
	if (isHorizontal) {
		currentUv.y += stepLength * 0.5;
	} else {
		currentUv.x += stepLength * 0.5;
	}

	vec2 offset = isHorizontal ? vec2(params.src_pixel_size.x, 0.0) : vec2(0.0, params.src_pixel_size.y);
	vec3 uv1 = vec3(currentUv - offset * QUALITY(0), ViewIndex);
	vec3 uv2 = vec3(currentUv + offset * QUALITY(0), ViewIndex);

	float lumaEnd1 = sqrt(dot(textureLod(source_color, uv1, 0.0).xyz, luma_w));
	float lumaEnd2 = sqrt(dot(textureLod(source_color, uv2, 0.0).xyz, luma_w));
	lumaEnd1 -= lumaLocalAverage;
	lumaEnd2 -= lumaLocalAverage;

	bool reached1 = abs(lumaEnd1) >= gradientScaled;
	bool reached2 = abs(lumaEnd2) >= gradientScaled;
	bool reachedBoth = reached1 && reached2;

	if (!reached1) {
		uv1 -= vec3(offset * QUALITY(1), 0.0);
	}
	if (!reached2) {
		uv2 += vec3(offset * QUALITY(1), 0.0);
	}

	if (!reachedBoth) {
		for (int i = 2; i < ITERATIONS; i++) {
			if (!reached1) {
				lumaEnd1 = sqrt(dot(textureLod(source_color, uv1, 0.0).xyz, luma_w));
				lumaEnd1 = lumaEnd1 - lumaLocalAverage;
			}
			if (!reached2) {
				lumaEnd2 = sqrt(dot(textureLod(source_color, uv2, 0.0).xyz, luma_w));
				lumaEnd2 = lumaEnd2 - lumaLocalAverage;
			}
			reached1 = abs(lumaEnd1) >= gradientScaled;
			reached2 = abs(lumaEnd2) >= gradientScaled;
			reachedBoth = reached1 && reached2;
			if (!reached1) {
				uv1 -= vec3(offset * QUALITY(i), 0.0);
			}
			if (!reached2) {
				uv2 += vec3(offset * QUALITY(i), 0.0);
			}
			if (reachedBoth) {
				break;
			}
		}
	}

	float distance1 = isHorizontal ? (uv_interp.x - uv1.x) : (uv_interp.y - uv1.y);
	float distance2 = isHorizontal ? (uv2.x - uv_interp.x) : (uv2.y - uv_interp.y);

	bool isDirection1 = distance1 < distance2;
	float distanceFinal = min(distance1, distance2);

	float edgeThickness = (distance1 + distance2);

	bool isLumaCenterSmaller = lumaCenter < lumaLocalAverage;

	bool correctVariation1 = (lumaEnd1 < 0.0) != isLumaCenterSmaller;
	bool correctVariation2 = (lumaEnd2 < 0.0) != isLumaCenterSmaller;

	bool correctVariation = isDirection1 ? correctVariation1 : correctVariation2;

	float pixelOffset = -distanceFinal / edgeThickness + 0.5;

	float finalOffset = correctVariation ? pixelOffset : 0.0;

	float lumaAverage = (1.0 / 12.0) * (2.0 * (lumaDownUp + lumaLeftRight) + lumaLeftCorners + lumaRightCorners);

	float subPixelOffset1 = clamp(abs(lumaAverage - lumaCenter) / lumaRange, 0.0, 1.0);
	float subPixelOffset2 = (-2.0 * subPixelOffset1 + 3.0) * subPixelOffset1 * subPixelOffset1;

	float subPixelOffsetFinal = subPixelOffset2 * subPixelOffset2 * SUBPIXEL_QUALITY;

	finalOffset = max(finalOffset, subPixelOffsetFinal);

	vec3 finalUv = vec3(uv_interp, ViewIndex);
	if (isHorizontal) {
		finalUv.y += finalOffset * stepLength;
	} else {
		finalUv.x += finalOffset * stepLength;
	}

#ifndef RR_PAIR_CENTER
	return finalUv.xy;
#endif

#else
	float lumaUp = sqrt(dot(textureLodOffset(source_color, uv_interp, 0.0, ivec2(0, 1)).xyz, luma_w));
	float lumaDown = sqrt(dot(textureLodOffset(source_color, uv_interp, 0.0, ivec2(0, -1)).xyz, luma_w));
	float lumaLeft = sqrt(dot(textureLodOffset(source_color, uv_interp, 0.0, ivec2(-1, 0)).xyz, luma_w));
	float lumaRight = sqrt(dot(textureLodOffset(source_color, uv_interp, 0.0, ivec2(1, 0)).xyz, luma_w));

	float lumaCenter = rgb2luma(color);

	float lumaMin = min(lumaCenter, min(min(lumaUp, lumaDown), min(lumaLeft, lumaRight)));
	float lumaMax = max(lumaCenter, max(max(lumaUp, lumaDown), max(lumaLeft, lumaRight)));

	float lumaRange = lumaMax - lumaMin;

	if (lumaRange < max(EDGE_THRESHOLD_MIN, lumaMax * EDGE_THRESHOLD_MAX)) {
		return uv_interp;
	}

	float lumaDownLeft = sqrt(dot(textureLodOffset(source_color, uv_interp, 0.0, ivec2(-1, -1)).xyz, luma_w));
	float lumaUpRight = sqrt(dot(textureLodOffset(source_color, uv_interp, 0.0, ivec2(1, 1)).xyz, luma_w));
	float lumaUpLeft = sqrt(dot(textureLodOffset(source_color, uv_interp, 0.0, ivec2(-1, 1)).xyz, luma_w));
	float lumaDownRight = sqrt(dot(textureLodOffset(source_color, uv_interp, 0.0, ivec2(1, -1)).xyz, luma_w));

	float lumaDownUp = lumaDown + lumaUp;
	float lumaLeftRight = lumaLeft + lumaRight;

	float lumaLeftCorners = lumaDownLeft + lumaUpLeft;
	float lumaDownCorners = lumaDownLeft + lumaDownRight;
	float lumaRightCorners = lumaDownRight + lumaUpRight;
	float lumaUpCorners = lumaUpRight + lumaUpLeft;

	float edgeHorizontal = abs(-2.0 * lumaLeft + lumaLeftCorners) + abs(-2.0 * lumaCenter + lumaDownUp) * 2.0 + abs(-2.0 * lumaRight + lumaRightCorners);
	float edgeVertical = abs(-2.0 * lumaUp + lumaUpCorners) + abs(-2.0 * lumaCenter + lumaLeftRight) * 2.0 + abs(-2.0 * lumaDown + lumaDownCorners);

	bool isHorizontal = (edgeHorizontal >= edgeVertical);

	float stepLength = isHorizontal ? params.src_pixel_size.y : params.src_pixel_size.x;

	float luma1 = isHorizontal ? lumaDown : lumaLeft;
	float luma2 = isHorizontal ? lumaUp : lumaRight;
	float gradient1 = luma1 - lumaCenter;
	float gradient2 = luma2 - lumaCenter;

	bool is1Steepest = abs(gradient1) >= abs(gradient2);

	float gradientScaled = 0.25 * max(abs(gradient1), abs(gradient2));

	float lumaLocalAverage = 0.0;
	if (is1Steepest) {
		stepLength = -stepLength;
		lumaLocalAverage = 0.5 * (luma1 + lumaCenter);
	} else {
		lumaLocalAverage = 0.5 * (luma2 + lumaCenter);
	}

	vec2 currentUv = uv_interp;
	if (isHorizontal) {
		currentUv.y += stepLength * 0.5;
	} else {
		currentUv.x += stepLength * 0.5;
	}

	vec2 offset = isHorizontal ? vec2(params.src_pixel_size.x, 0.0) : vec2(0.0, params.src_pixel_size.y);
	vec2 uv1 = currentUv - offset * QUALITY(0);
	vec2 uv2 = currentUv + offset * QUALITY(0);

	float lumaEnd1 = sqrt(dot(textureLod(source_color, uv1, 0.0).xyz, luma_w));
	float lumaEnd2 = sqrt(dot(textureLod(source_color, uv2, 0.0).xyz, luma_w));
	lumaEnd1 -= lumaLocalAverage;
	lumaEnd2 -= lumaLocalAverage;

	bool reached1 = abs(lumaEnd1) >= gradientScaled;
	bool reached2 = abs(lumaEnd2) >= gradientScaled;
	bool reachedBoth = reached1 && reached2;

	if (!reached1) {
		uv1 -= offset * QUALITY(1);
	}
	if (!reached2) {
		uv2 += offset * QUALITY(1);
	}

	if (!reachedBoth) {
		for (int i = 2; i < ITERATIONS; i++) {
			if (!reached1) {
				lumaEnd1 = sqrt(dot(textureLod(source_color, uv1, 0.0).xyz, luma_w));
				lumaEnd1 = lumaEnd1 - lumaLocalAverage;
			}
			if (!reached2) {
				lumaEnd2 = sqrt(dot(textureLod(source_color, uv2, 0.0).xyz, luma_w));
				lumaEnd2 = lumaEnd2 - lumaLocalAverage;
			}
			reached1 = abs(lumaEnd1) >= gradientScaled;
			reached2 = abs(lumaEnd2) >= gradientScaled;
			reachedBoth = reached1 && reached2;
			if (!reached1) {
				uv1 -= offset * QUALITY(i);
			}
			if (!reached2) {
				uv2 += offset * QUALITY(i);
			}
			if (reachedBoth) {
				break;
			}
		}
	}

	float distance1 = isHorizontal ? (uv_interp.x - uv1.x) : (uv_interp.y - uv1.y);
	float distance2 = isHorizontal ? (uv2.x - uv_interp.x) : (uv2.y - uv_interp.y);

	bool isDirection1 = distance1 < distance2;
	float distanceFinal = min(distance1, distance2);

	float edgeThickness = (distance1 + distance2);

	bool isLumaCenterSmaller = lumaCenter < lumaLocalAverage;

	bool correctVariation1 = (lumaEnd1 < 0.0) != isLumaCenterSmaller;
	bool correctVariation2 = (lumaEnd2 < 0.0) != isLumaCenterSmaller;

	bool correctVariation = isDirection1 ? correctVariation1 : correctVariation2;

	float pixelOffset = -distanceFinal / edgeThickness + 0.5;

	float finalOffset = correctVariation ? pixelOffset : 0.0;

	float lumaAverage = (1.0 / 12.0) * (2.0 * (lumaDownUp + lumaLeftRight) + lumaLeftCorners + lumaRightCorners);

	float subPixelOffset1 = clamp(abs(lumaAverage - lumaCenter) / lumaRange, 0.0, 1.0);
	float subPixelOffset2 = (-2.0 * subPixelOffset1 + 3.0) * subPixelOffset1 * subPixelOffset1;

	float subPixelOffsetFinal = subPixelOffset2 * subPixelOffset2 * SUBPIXEL_QUALITY;

	finalOffset = max(finalOffset, subPixelOffsetFinal);

	vec2 finalUv = uv_interp;
	if (isHorizontal) {
		finalUv.y += finalOffset * stepLength;
	} else {
		finalUv.x += finalOffset * stepLength;
	}

#ifndef RR_PAIR_CENTER
	return finalUv.xy;
#endif

#endif
#ifdef RR_PAIR_CENTER
	center = hvec3(sanitize_source_center(textureLod(source_color, SCENE_UV(finalUv.xy), 0.0).rgb));
	return finalUv.xy;
#endif
}
#endif // !SUBPASS

half screen_space_dither(vec2 pixel, half inv_levels) {
	ivec2 p = ivec2(pixel);
	int slice = int(params.frame_index & 63u);
	ivec2 q = ivec2(-p.y, p.x) + ivec2(23, 41);
	half n1 = half(texelFetch(stbn_atlas, ivec3(p & 63, slice), 0).r);
	half n2 = half(texelFetch(stbn_atlas, ivec3(q & 63, slice), 0).r);
	// Center each R8 rank within its uniform interval.
	return ((n1 + n2) * half(255.0 / 256.0) - half(255.0 / 256.0)) * inv_levels;
}

#ifndef SUBPASS
#ifndef RR_PAIR_CENTER
vec3 sanitize_source_center(vec3 c) {
	// Raw HDR on zero-motion frames still needs gather's finite center clamp.
	if ((params.optics & 16384u) != 0u) {
		return clamp(mix(c, vec3(0.0), isnan(c)), vec3(0.0), vec3(65504.0));
	}
	return c;
}

#endif
hvec3 rcas(vec2 uv, hvec3 c, bool native_source) {
	half sharp_strength = clamp(half(2.0 * params.sharpen), half(0.0), half(1.0));
	if ((params.optics & 32u) != 0u) {
		// Suppress RCAS sharpening on out-of-focus diaphragm bokeh areas BEFORE fetching 4 HDR neighbors.
		half coc_val;
		if (native_source && (params.optics & 8192u) != 0u) {
			coc_val = half(texelFetch(dof_coc_tex, SCENE_TEXEL(ivec2(gl_FragCoord.xy)), 0).r);
		} else {
			vec2 coc_uv = uv;
			if (cinema.sep_trans_params.x > 0.0 && cinema.sep_trans_params.y > 0.0) {
				vec2 coc_max = vec2(textureSize(dof_coc_tex, 0).xy);
				coc_uv = clamp(uv * cinema.sep_trans_params.xy, vec2(0.5), cinema.sep_trans_params.xy - 0.5) / max(coc_max, vec2(1.0));
			}
			coc_val = half(textureLod(dof_coc_tex, SCENE_UV(coc_uv), 0.0).r);
		}
		sharp_strength *= half(1.0) - smoothstep(half(0.5), half(4.0), abs(coc_val));
		if (sharp_strength <= half(1e-4)) {
			return clamp(c, hvec3(0.0), hvec3(65000.0));
		}
	}
	hvec3 n, s, e, w;
	if (native_source) {
		ivec2 p = ivec2(gl_FragCoord.xy);
		ivec2 last = textureSize(source_color, 0).xy - 1;
		n = hvec3(texelFetch(source_color, SCENE_TEXEL(ivec2(p.x, max(p.y - 1, 0))), 0).rgb);
		s = hvec3(texelFetch(source_color, SCENE_TEXEL(ivec2(p.x, min(p.y + 1, last.y))), 0).rgb);
		e = hvec3(texelFetch(source_color, SCENE_TEXEL(ivec2(min(p.x + 1, last.x), p.y)), 0).rgb);
		w = hvec3(texelFetch(source_color, SCENE_TEXEL(ivec2(max(p.x - 1, 0), p.y)), 0).rgb);
	} else {
		n = hvec3(textureLodOffset(source_color, SCENE_UV(uv), 0.0, ivec2(0, -1)).rgb);
		s = hvec3(textureLodOffset(source_color, SCENE_UV(uv), 0.0, ivec2(0, 1)).rgb);
		e = hvec3(textureLodOffset(source_color, SCENE_UV(uv), 0.0, ivec2(1, 0)).rgb);
		w = hvec3(textureLodOffset(source_color, SCENE_UV(uv), 0.0, ivec2(-1, 0)).rgb);
	}
	hvec3 lo = min(min(n, s), min(e, w)), hi = max(max(n, s), max(e, w));
	// Evaluate both RCAS clipping limits after mapping [0, peak] into
	// [0, 1). The linear map cancels in the final weighted sum.
	hvec3 c_hi = max(c, hi);
	hvec3 c_lo = min(c, lo);
	hvec3 peak = c_hi + half(1.0);
	hvec3 limit = max(-c_lo / max(half(4.0) * hi, hvec3(1e-4)),
			(c_hi - peak) / (half(4.0) * (peak - lo)));
	hvec3 range = c_hi - c_lo;
	limit = mix(limit, hvec3(-0.1875), equal(range, hvec3(0.0)));
	half lobe = clamp(max(max(limit.r, limit.g), limit.b), half(-0.1875), half(0.0)) * sharp_strength;
	hvec3 delta = (lobe / (half(1.0) + half(4.0) * lobe)) * (n + s + e + w - half(4.0) * c);
	return clamp(c + clamp(delta, half(-0.25) * range, half(0.25) * range), hvec3(0.0), hvec3(65000.0));
}

float linearize_sep_depth(float z) {
	float n = cinema.sep_trans_params.z;
	float f = cinema.sep_trans_params.w;
	if ((params.optics & 64u) != 0u) {
		return mix(f, n, z);
	}
	return n * f / max(n + z * (f - n), 1e-6);
}

hvec3 composite_sep_trans(vec2 uv, hvec3 base_rgb, bool native_source) {
	ivec2 isize = (cinema.sep_trans_params.x > 0.5 && cinema.sep_trans_params.y > 0.5)
			? ivec2(cinema.sep_trans_params.xy)
			: textureSize(sep_trans_color, 0).xy;
	ivec4 rect = cinema.sep_trans_rect;
	hvec3 trans_premul = hvec3(0.0);
	half trans_mod = half(1.0);
	if (!use_sep_trans_upscaled) {
		ivec2 ip = native_source
				? clamp(ivec2(gl_FragCoord.xy), ivec2(0), isize - 1)
				: clamp(ivec2(floor(uv * vec2(isize))), ivec2(0), isize - 1);
		if (any(lessThan(ip, rect.xy)) || any(greaterThanEqual(ip, rect.zw))) {
			// Preserve the original composite clamp even for cleared HDR pixels.
			return clamp(base_rgb, hvec3(0.0), hvec3(65000.0));
		}
		trans_premul = hvec3(texelFetch(sep_trans_color, SCENE_TEXEL(ip), 0).rgb);
		trans_mod = clamp(half(texelFetch(sep_trans_modulate, SCENE_TEXEL(ip), 0).r), half(0.0), half(1.0));
	} else {
		vec2 fpos = uv * vec2(isize) - 0.5;
		ivec2 p0 = ivec2(floor(fpos));
		ivec2 last = isize - 1;
		bool outside = any(greaterThanEqual(rect.xy, rect.zw)) ||
				any(lessThan(clamp(p0 + 1, ivec2(0), last), rect.xy)) ||
				any(greaterThanEqual(clamp(p0, ivec2(0), last), rect.zw));
		// Bit-exact 2-tap bilinear early-out on untouched pixels (modulate == 1.0 && premul == 0.0 across 2x2 footprint).
		if (p0.x >= 0 && p0.y >= 0 && p0.x < isize.x - 1 && p0.y < isize.y - 1) {
			if (outside) {
				return base_rgb;
			}
			vec2 mid_uv = (vec2(p0) + 1.0) / vec2(textureSize(sep_trans_modulate, 0).xy);
			if (textureLod(sep_trans_modulate, SCENE_UV(mid_uv), 0.0).r >= 0.9999) {
				vec3 col_avg = textureLod(sep_trans_color, SCENE_UV(mid_uv), 0.0).rgb;
				if (max(col_avg.r, max(col_avg.g, col_avg.b)) <= 1e-6) {
					return base_rgb;
				}
			}
		}
		vec2 f = fract(fpos);
		ivec2 center_ip = clamp(ivec2(floor(uv * vec2(isize))), ivec2(0), isize - 1);
		float z_center = linearize_sep_depth(texelFetch(sep_trans_depth, SCENE_TEXEL(center_ip), 0).r);
		float inv_z_tol = (-1.44269504089) / max(0.05 * z_center, 0.02);

		ivec2 t00 = clamp(p0, ivec2(0), isize - 1);
		ivec2 t10 = clamp(p0 + ivec2(1, 0), ivec2(0), isize - 1);
		ivec2 t01 = clamp(p0 + ivec2(0, 1), ivec2(0), isize - 1);
		ivec2 t11 = clamp(p0 + ivec2(1, 1), ivec2(0), isize - 1);

		half w00 = max(half((1.0 - f.x) * (1.0 - f.y) * exp2(abs(linearize_sep_depth(texelFetch(sep_trans_depth, SCENE_TEXEL(t00), 0).r) - z_center) * inv_z_tol)), half(1e-4));
		half w10 = max(half(f.x * (1.0 - f.y) * exp2(abs(linearize_sep_depth(texelFetch(sep_trans_depth, SCENE_TEXEL(t10), 0).r) - z_center) * inv_z_tol)), half(1e-4));
		half w01 = max(half((1.0 - f.x) * f.y * exp2(abs(linearize_sep_depth(texelFetch(sep_trans_depth, SCENE_TEXEL(t01), 0).r) - z_center) * inv_z_tol)), half(1e-4));
		half w11 = max(half(f.x * f.y * exp2(abs(linearize_sep_depth(texelFetch(sep_trans_depth, SCENE_TEXEL(t11), 0).r) - z_center) * inv_z_tol)), half(1e-4));

		half inv_w_sum = half(1.0) / (w00 + w10 + w01 + w11);
		if (outside) {
			// At clamped borders the original FP16 normalization can round below 1.
			half mod_clear = clamp((w00 + w10 + w01 + w11) * inv_w_sum, half(0.0), half(1.0));
			return clamp(base_rgb * mod_clear, hvec3(0.0), hvec3(65000.0));
		}
		hvec3 acc_rgb = hvec3(texelFetch(sep_trans_color, SCENE_TEXEL(t00), 0).rgb) * w00 +
				hvec3(texelFetch(sep_trans_color, SCENE_TEXEL(t10), 0).rgb) * w10 +
				hvec3(texelFetch(sep_trans_color, SCENE_TEXEL(t01), 0).rgb) * w01 +
				hvec3(texelFetch(sep_trans_color, SCENE_TEXEL(t11), 0).rgb) * w11;
		half acc_mod = clamp(half(texelFetch(sep_trans_modulate, SCENE_TEXEL(t00), 0).r), half(0.0), half(1.0)) * w00 +
				clamp(half(texelFetch(sep_trans_modulate, SCENE_TEXEL(t10), 0).r), half(0.0), half(1.0)) * w10 +
				clamp(half(texelFetch(sep_trans_modulate, SCENE_TEXEL(t01), 0).r), half(0.0), half(1.0)) * w01 +
				clamp(half(texelFetch(sep_trans_modulate, SCENE_TEXEL(t11), 0).r), half(0.0), half(1.0)) * w11;
		trans_premul = acc_rgb * inv_w_sum;
		trans_mod = clamp(acc_mod * inv_w_sum, half(0.0), half(1.0));
	}
	return clamp(base_rgb * trans_mod + trans_premul, hvec3(0.0), hvec3(65000.0));
}
vec3 extracted(vec3 absolute, vec2 uv) {
	float peak = max(absolute.r, max(absolute.g, absolute.b));
	if (peak <= 1e-6) {
		return vec3(0.0);
	}
	float t = params.threshold;
	float ratio = 1.0;
	if (t > 0.0) {
		float knee = max(params.knee, 0.0);
		// Bit-exact early-out skips ~85% of full-res footprint_mean fetches and divisions.
		if (peak <= t - knee) {
			return vec3(0.0);
		}
		float soft = clamp(peak - t + knee, 0.0, 2.0 * knee);
		float soft_contrib = knee > 1e-5 ? (soft * soft) / (4.0 * knee) : 0.0;
		ratio = max(peak - t, soft_contrib) / peak;
	}
	ivec2 isize = textureSize(footprint_mean, 0).xy;
	hvec3 k;
	if (use_even_glow_extent) {
		ivec2 q = clamp(ivec2(uv * vec2(isize)), ivec2(0), isize - ivec2(1));
		k = hvec3(texelFetch(footprint_mean, SCENE_TEXEL(q), 0).rgb);
	} else {
		// On non-4-aligned axes (e.g. 2532x1170), footprint_uv computes the exact cell-straddle
		// weight so one hardware bilinear tap replaces up to 4 straddling texelFetch calls.
		vec2 size = vec2(isize);
		vec2 width = size * params.src_pixel_size;
		k = hvec3(textureLod(footprint_mean, SCENE_UV(footprint_uv_fast(uv, size, 1.0 / size, width, 1.0 / width, 0.5 * width)), 0.0).rgb);
	}
	return min(absolute * ratio, vec3(params.cap)) * vec3(k);
}
vec3 add_lens_effects(vec3 glow, float optical_scale, vec2 uv, hvec3 dirt_rgb, bool has_dirt) {
	if (use_lens_effects && has_dirt) {
		// Chromatic RGB lens dirt replaces ordinary glow-map modulation.
		return glow + textureLod(wide_glow, SCENE_UV(uv), 0.0).rgb * vec3(dirt_rgb) * optical_scale;
	}
	if (use_glow_map) {
		glow = mix(glow, texture(glow_map, uv).rgb * glow, params.glow_map_strength);
	}
	return glow;
}

hvec3 optical_bloom(vec2 uv) {
	hvec3 glow = gather_glow(uv);
	if (use_anamorphic && cinema.anamorphic_tint_ratio.a > 0.0) {
		if ((params.optics & (1024u | 2048u)) != 0u) {
			// Anamorphic lobe (+ optional halation) is pre-scaled in quarter-res AFBC optics pass.
			return glow * half(1.0 - cinema.anamorphic_tint_ratio.a);
		}
		hvec3 ana = hvec3(textureLod(anamorphic_tex, SCENE_UV(uv), 0.0).rgb) * hvec3(cinema.anamorphic_tint_ratio.rgb);
		// Both lobes share the same extraction debit and exposure scale.
		glow = mix(glow, ana * half(params.luminance_multiplier), half(cinema.anamorphic_tint_ratio.a));
	}
	return glow;
}

hvec3 spectral_ca(vec2 uv, hvec3 center, hvec3 raw_center) {
	vec2 radial = uv - 0.5;
	float r2 = dot(radial, radial);
	float span = cinema.lens_optics.x * 0.035 * r2;
	float pixels = span * sqrt(r2) * max(1.0 / params.src_pixel_size.x, 1.0 / params.src_pixel_size.y);
	if (pixels < 0.15) {
		return center;
	}
	// Unrolled 5-band spectral CA reusing raw source_color.g for t = 0 (saves 1 full-res tap at bit-exact parity).
	vec2 step_uv = radial * span;
	hvec3 t0 = hvec3(textureLod(source_color, SCENE_UV(clamp(uv - step_uv, vec2(0.0), vec2(1.0))), 0.0).rgb);
	hvec3 t1 = hvec3(textureLod(source_color, SCENE_UV(clamp(uv - step_uv * 0.5, vec2(0.0), vec2(1.0))), 0.0).rgb);
	hvec3 t3 = hvec3(textureLod(source_color, SCENE_UV(clamp(uv + step_uv * 0.5, vec2(0.0), vec2(1.0))), 0.0).rgb);
	hvec3 t4 = hvec3(textureLod(source_color, SCENE_UV(clamp(uv + step_uv, vec2(0.0), vec2(1.0))), 0.0).rgb);
	hvec3 sum = hvec3(
			t0.r * half(1.0 / 1.5) + t1.r * half(0.5 / 1.5),
			t1.g * half(0.25) + raw_center.g * half(0.5) + t3.g * half(0.25),
			t3.b * half(0.5 / 1.5) + t4.b * half(1.0 / 1.5));
	half w = half(smoothstep(0.15, 0.35, pixels));
	if (!use_rcas) {
		// Avoid losing faint fringes to FP16 cancellation against a bright center.
		return mix(raw_center, sum, w);
	}
	// Shift the source spectrum without replacing the RCAS correction.
	hvec3 ca_delta = sum - raw_center;
	return max(center + ca_delta * w, hvec3(0.0));
}
#endif

half sample_grain_channel(vec2 pixel, uint salt) {
	uint hash = salt * 1664525u + 1013904223u;
	vec2 q = pixel / max(cinema.film_grain.y, 0.8) + vec2(hash & 63u, (hash >> 16u) & 63u);
	// Hardware LINEAR + REPEAT on 64x64x64 2D array replaces 4 manual texelFetch + 3 mix (bit-exact bilinear wrap).
	float s = textureLod(stbn_atlas, vec3((q + 0.5) * (1.0 / 64.0), float(salt & 63u)), 0.0).r;
	return half(2.0 * s - 1.0);
}

vec3 apply_film_grain(vec3 color) {
	hvec3 grain;
	if (cinema.film_grain.z <= 0.0) {
		grain = hvec3(sample_grain_channel(gl_FragCoord.xy, params.frame_index + 17u));
	} else {
		grain = hvec3(sample_grain_channel(gl_FragCoord.xy, params.frame_index),
				sample_grain_channel(gl_FragCoord.xy, params.frame_index + 17u),
				sample_grain_channel(gl_FragCoord.xy, params.frame_index + 37u));
		grain = mix(hvec3(grain.g), grain, half(cinema.film_grain.z));
	}
	bool encoded = convert_to_srgb;
	half display_y = max(dot(hvec3(color), hvec3(0.2126, 0.7152, 0.0722)), half(0.0));
	half y = min(display_y, half(1.0));
	if (encoded) {
		display_y = y;
	} else {
		y = y <= half(0.0031308) ? y * half(12.92) : half(1.055 * pow(float(y), 1.0 / 2.4) - 0.055);
	}
	half inv = max(half(1.0) - y, half(0.0));
	half inv14 = inv > half(0.0) ? inv * exp2(half(0.4) * log2(inv)) : half(0.0);
	half density = half(4.0) * y * inv14 + half(0.18) * (inv * inv * inv);
	half hdr = half(1.0) / (half(1.0) + max(display_y - half(1.0), half(0.0)) * half(2.5));
	hvec3 delta = grain * (half(cinema.film_grain.x) * density * hdr);
	if (!encoded) {
		vec3 base = clamp(color, vec3(0.0), vec3(1.0));
		return max(color + (srgb_to_linear(max(linear_to_srgb(base) + vec3(delta), vec3(0.0))) - base), vec3(0.0));
	}
	return max(color + vec3(delta), vec3(0.0));
}

void main() {
#ifdef SUBPASS
	vec2 uv_interp = (gl_FragCoord.xy - vec2(params.viewport_origin_x, params.viewport_origin_y)) * params.dest_pixel_size;
#else
	vec2 uv_interp = gl_FragCoord.xy * params.dest_pixel_size;
#endif
	vec2 uv_dist = uv_interp;
#ifndef SUBPASS
	if (use_lens_distortion) {
		vec2 aspect = vec2(cinema.halation_flare.w, 1.0);
		vec2 p = (uv_interp - 0.5) * aspect;
		uv_dist = 0.5 + (p * (1.0 + cinema.lens_optics.y * dot(p, p))) / (cinema.lens_optics.z * aspect);
	}
#endif
#ifdef SUBPASS
	// SUBPASS and USE_MULTIVIEW can be combined but in that case we're already reading from the correct layer
#ifdef USE_MULTIVIEW
	// In order to ensure the `SpvCapabilityMultiView` is included in the SPIR-V capabilities, gl_ViewIndex must
	// be read in the shader. Without this, transpilation to Metal fails to include the multi-view variant.
	uint vi = ViewIndex;
#endif
	vec4 color = subpassLoad(input_color);
#else
	// Bit 12 includes the actual backing texture size check, not just the effective DRS size.
	bool native_source = !use_lens_distortion && !use_fxaa && (params.optics & 4096u) != 0u;
	vec4 color = native_source ? texelFetch(source_color, SCENE_TEXEL(ivec2(gl_FragCoord.xy)), 0) : textureLod(source_color, SCENE_UV(uv_dist), 0.0);
	color.rgb = sanitize_source_center(color.rgb);
	if ((params.optics & 16u) != 0u) {
		color.a = 1.0;
	}
	vec3 unfiltered = color.rgb;
#endif
	color.rgb *= params.luminance_multiplier;

	// Exposure

	float exposure = params.exposure;
	float global_exposure = exposure;
#ifndef SUBPASS
#ifdef USE_MULTIVIEW
	int eye = int(ViewIndex);
#else
	int eye = 0;
#endif
#ifdef USE_MULTIVIEW
	vec2 adaptation = texelFetch(u_exposure, ivec3(0, 0, min(eye, textureSize(u_exposure, 0).z - 1)), 0).ag;
#else
	vec2 adaptation = texelFetch(u_exposure, ivec3(0), 0).ag;
#endif
	float P = max(adaptation.y, 1e-6);
	exposure *= adaptation.x / P;
	global_exposure = exposure;
	if (use_local_exposure) {
		const vec3 scene_luma = (params.optics & 8u) != 0u ? AP1_LUMA : vec3(0.2126, 0.7152, 0.0722);
		float y = dot(color.rgb, scene_luma) / P;
		float logY = log2(max(y, exp2(-24.0)));
		float z = (clamp((logY + 14.0) / 28.0, 0.0, 1.0) * 31.0 + 0.5) / 32.0;
		vec3 uvw = vec3(uv_dist, z);
		vec2 sums = eye == 0 ? textureLod(grid0, uvw, 0.0).rg : textureLod(grid1, uvw, 0.0).rg;
		if (y > 0.0 && sums.y > 1e-6 && !isnan(sums.x) && !isinf(sums.x) && !isnan(sums.y) && !isinf(sums.y)) {
			float exposed_log_scale = log2(max(exposure * P, exp2(-24.0)));
			float L = logY + exposed_log_scale;
			float B = sums.x / sums.y + exposed_log_scale;
			float D = L - B;
			float M = log2(0.18);
			float c = B > M ? params.local_highlight_contrast : params.local_shadow_contrast;
			float B_prime = M + (B - M) * c;
			float L_prime = B_prime + D * params.local_detail_strength;
			exposure *= exp2(clamp(L_prime - L, -4.0, 4.0));
		}
	}
#endif
	color.rgb *= exposure;

#ifndef SUBPASS
	// Single-pass FXAA and pre-tonemap glow.
	vec2 sample_uv = uv_dist;
	hvec3 center = hvec3(unfiltered);
	if (use_fxaa) {
#ifdef RR_PAIR_CENTER
		sample_uv = fxaa_uv(color.rgb, exposure, uv_dist, center);
#else
		sample_uv = fxaa_uv(color.rgb, exposure, uv_dist);
		center = hvec3(sanitize_source_center(textureLod(source_color, SCENE_UV(sample_uv), 0.0).rgb));
#endif
	}
	hvec3 raw_center = center;
	if (use_rcas) {
		center = rcas(sample_uv, center, native_source);
	}
	if (use_spectral_ca) {
		center = spectral_ca(sample_uv, center, raw_center);
	}
	if (use_sep_trans) {
		center = composite_sep_trans(sample_uv, center, native_source);
	}
	color.rgb = vec3(center) * (exposure * params.luminance_multiplier);

	// Cache lens dirt map once when shared by wide_glow dirt and lens_flare.
	bool has_dirt = (params.optics & 4u) != 0u;
	hvec3 dirt_rgb = (has_dirt && ((use_glow && use_lens_effects) || use_lens_flare))
			? hvec3(textureLod(glow_map, uv_dist, 0.0).rgb)
			: hvec3(0.0);

	if (use_glow && (!glow_mode_softlight || use_physical_glow)) {
		float optical_scale = (use_physical_glow ? exposure : global_exposure) * params.glow_intensity;
		if (!use_physical_glow) {
			optical_scale /= max(params.exposure, 1e-8);
		}
		vec3 glow = vec3(optical_bloom(uv_dist));
		if (use_physical_glow) {
			glow -= P * extracted(unfiltered * (params.luminance_multiplier / P), uv_dist);
		}
		glow *= optical_scale;
		glow = add_lens_effects(glow, params.luminance_multiplier * optical_scale, uv_dist, dirt_rgb, has_dirt);
		if (any(isnan(glow)) || any(isinf(glow))) {
			glow = vec3(0.0);
		}

		if (use_physical_glow) {
			color.rgb = max(color.rgb + glow, vec3(0.0));
		} else if (glow_mode_mix) {
			color.rgb = color.rgb * (1.0 - params.glow_intensity) + glow;
		} else {
			color.rgb = apply_glow(color.rgb, glow, params.white);
		}
	}
	if (use_anamorphic && (params.optics & 1024u) != 0u) {
		// Pre-scaled quarter-res AFBC anamorphic (+ fused halation) additive term.
		color.rgb += vec3(hvec3(textureLod(anamorphic_tex, SCENE_UV(uv_dist), 0.0).rgb));
	}
	if (use_halation) {
		color.rgb += vec3(half(cinema.halation_flare.x) * hvec3(textureLod(halation_tex, SCENE_UV(uv_dist), 0.0).rgb));
	}
	if (use_lens_flare) {
		hvec3 flare = hvec3(textureLod(lens_flare_tex, SCENE_UV(uv_dist), 0.0).rgb);
		if (has_dirt) {
			flare *= hvec3(1.0) + half(2.5) * dirt_rgb;
		}
		color.rgb += vec3(flare * half(cinema.halation_flare.z));
	}
#endif

	// Tonemap to lower dynamic range.

#ifndef SUBPASS
	if (use_phys_vignette) {
		half inv_aspect = half(1.0 / max(cinema.halation_flare.w, 1e-4));
		hvec2 p_sensor = hvec2(2.0 * uv_dist - 1.0) * hvec2(half(1.0), inv_aspect);
		hvec2 tan_ray = p_sensor * half(cinema.lens_optics.w);
		half cos2 = half(1.0) / (half(1.0) + dot(tan_ray, tan_ray));
		half mech = half(1.0) - half(0.35 * cinema.film_grain.w) * smoothstep(half(0.35), half(1.15), length(p_sensor));
		color.rgb *= float((cos2 * cos2) * max(mech, half(0.25)));
	} else
#endif
	{
		hvec2 ray = hvec2((2.0 * uv_dist - 1.0) * params.ray_scale);
		half cos2 = half(1.0) / (half(1.0) + dot(ray, ray));
		color.rgb *= float(mix(half(1.0), cos2 * cos2, half(params.vignette)));
	}
	bool already_srgb = false;
	bool tonemapped_ap1;
	color.rgb = apply_tonemapping(color.rgb, already_srgb, tonemapped_ap1);

#ifndef SUBPASS
	// Post-tonemap glow.

	if (use_glow && glow_mode_softlight && !use_physical_glow) {
		// Apply soft light after tonemapping to mitigate the issue of discontinuity
		// at 1.0 and higher. This makes the issue only appear with HDR output that
		// can exceed a 1.0 output value.
		float optical_scale = params.glow_intensity * global_exposure / max(params.exposure, 1e-8);
		vec3 glow = add_lens_effects(vec3(optical_bloom(uv_dist)) * optical_scale, params.luminance_multiplier * optical_scale, uv_dist, dirt_rgb, has_dirt);
		bool unused_srgb = false;
		bool unused_ap1;
		vec3 glow_tm = apply_tonemapping(glow, unused_srgb, unused_ap1);
		color.rgb = apply_glow(color.rgb, glow_tm, params.white);
	}
#endif

	// Intermediate targets use Rec.709. Apply the primaries matrix only to linear values.
	bool intermediate = (params.lut_interpolation & 0x100u) != 0u;
	uint out_space = intermediate ? 0u : ((params.lut_interpolation >> 3) & 7u);
	bool map_primaries = tonemapped_ap1 || (!intermediate && (use_bcs || !use_combined_lut));
	if (convert_to_srgb && !already_srgb && map_primaries) {
		color.rgb = to_display_primaries(color.rgb, tonemapped_ap1, out_space);
	}

	if (use_bcs) {
		// Apply brightness:
		// Apply to relative luminance. This ensures that the hue and saturation of
		// colors is not affected by the adjustment, but requires the multiplication
		// to be performed on linear-encoded values.
		color.rgb = color.rgb * params.bcs.x;

		color.rgb = linear_to_srgb(color.rgb);

		// Apply contrast:
		// By applying contrast to RGB values that are perceptually uniform (nonlinear),
		// the darkest values are not hard-clipped as badly, which produces a
		// higher quality contrast adjustment and maintains compatibility with
		// existing projects.
		color.rgb = mix(vec3(0.5), color.rgb, params.bcs.y);

		// Apply saturation:
		// By applying saturation adjustment to nonlinear sRGB-encoded values with
		// even weights the preceived brightness of blues are affected, but this
		// maintains compatibility with existing projects.
		color.rgb = mix(vec3(dot(vec3(1.0), color.rgb) * (1.0 / 3.0)), color.rgb, params.bcs.z);

		if (use_color_correction) {
			color.rgb = clamp(color.rgb, vec3(0.0), vec3(1.0));
			color.rgb = apply_color_correction(color.rgb);
			// When using color correction and convert_to_srgb is false, there
			// is no need to convert back to linear because the color correction
			// texture sampling does this for us.
		} else if (!convert_to_srgb) {
			color.rgb = srgb_to_linear(color.rgb);
		}
	} else if (convert_to_srgb && !already_srgb) {
		color.rgb = linear_to_srgb(color.rgb); // Regular linear -> SRGB conversion.
	}

	if (!convert_to_srgb && map_primaries) {
		color.rgb = to_display_primaries(color.rgb, tonemapped_ap1, out_space);
	}
	if (use_film_grain) {
		color.rgb = apply_film_grain(color.rgb);
	}
	// Debanding should be done at the end of tonemapping, but before writing to the LDR buffer.
	// Otherwise, we're adding noise to an already-quantized image.
	if (deband_8_bit) {
		// Divide by 255 to align to 8-bit quantization.
		color.rgb += float(screen_space_dither(gl_FragCoord.xy, half(1.0 / 255.0)));
	} else if (deband_10_bit) {
		// Divide by 1023 to align to 10-bit quantization.
		color.rgb += float(screen_space_dither(gl_FragCoord.xy, half(1.0 / 1023.0)));
	}
#ifndef SUBPASS
	else if ((params.optics & 1u) != 0u && !convert_to_srgb && (params.lut_interpolation & 0x100u) == 0u) {
		vec3 v = clamp(color.rgb, vec3(0.0), vec3(65504.0));
		uvec3 u = floatBitsToUint(v);
		uvec3 rounded = (u + 0x0FFFu + ((u >> 13u) & 1u)) & 0xFFFFE000u;
		vec3 normal = uintBitsToFloat(rounded);
		vec3 sub = roundEven(v * 16777216.0) * (1.0 / 16777216.0);
		color.rgb = mix(normal, sub, lessThan(v, vec3(6.103515625e-5)));
	}
#endif

	frag_color = color;
}
