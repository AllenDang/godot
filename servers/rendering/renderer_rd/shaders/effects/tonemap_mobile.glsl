#[vertex]

#version 450

#VERSION_DEFINES

layout(location = 0) out vec2 uv_interp;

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

#[fragment]

#version 450

#VERSION_DEFINES
#include "../half_inc.glsl"

#ifdef USE_MULTIVIEW
#extension GL_EXT_multiview : enable
#define ViewIndex gl_ViewIndex
#endif //USE_MULTIVIEW

layout(location = 0) in vec2 uv_interp;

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
layout(set=0,binding=6) uniform sampler3D grid0;
layout(set=0,binding=7) uniform sampler3D grid1;
layout(set=0,binding=8) uniform SAMPLER_FORMAT footprint_mean;
layout(set=0,binding=9) uniform SAMPLER_FORMAT dof_coc_tex;
layout(set=0,binding=10) uniform SAMPLER_FORMAT wide_glow;
layout(set = 0, binding = 16) uniform SAMPLER_FORMAT sep_trans_color;
layout(set = 0, binding = 17) uniform SAMPLER_FORMAT sep_trans_modulate;
layout(set = 0, binding = 18) uniform SAMPLER_FORMAT sep_trans_depth;
#ifdef USE_MULTIVIEW
#define SCENE_UV(p) vec3(p,ViewIndex)
#define SCENE_TEXEL(p) ivec3(p,ViewIndex)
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
} cinema;

layout(set = 0, binding = 4) uniform sampler2D stbn_atlas;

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
layout(constant_id = 8) const bool tonemapper_linear = false;
layout(constant_id = 9) const bool tonemapper_reinhard = false;
layout(constant_id = 10) const bool tonemapper_filmic = false;
layout(constant_id = 11) const bool tonemapper_aces = false;
layout(constant_id = 12) const bool tonemapper_agx = false;
layout(constant_id = 13) const bool glow_mode_add = false;
layout(constant_id = 14) const bool glow_mode_screen = false;
layout(constant_id = 15) const bool glow_mode_softlight = false;
layout(constant_id = 16) const bool glow_mode_replace = false;
layout(constant_id = 17) const bool glow_mode_mix = false;
layout(constant_id = 18) const bool use_combined_lut = false;
layout(constant_id = 19) const bool use_tetrahedral_lut = false;
layout(constant_id = 20) const bool use_rcas = false;
layout(constant_id = 21) const bool use_physical_glow = false;
layout(constant_id = 22) const bool use_local_exposure = false;
layout(constant_id = 23) const bool use_lens_effects = false;
layout(constant_id = 24) const bool use_even_glow_extent = false;
layout(constant_id = 25) const bool use_cinema_optics = false;
layout(constant_id = 26) const bool use_sep_trans = false;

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
	float sharpen, padding, threshold, knee, cap;
	uint optics;
	float local_highlight_contrast, local_shadow_contrast, local_detail_strength, local_pad;
}
params;

layout(location = 0) out vec4 frag_color;

#include "tonemap_curves_inc.glsl"

#include "../display_color_inc.glsl"
#include "combine_lut_sampling_inc.glsl"
vec3 apply_tonemapping(vec3 color) {
	if (use_combined_lut) {
		vec4 lut = sample_combined_lut(combined_lut, color, use_tetrahedral_lut);
		uint space = (params.lut_interpolation >> 3) & 7u;
		bool use_rec709 = use_bcs || (params.lut_interpolation & 0x100u) != 0u;
		if (lut.a == 0.0) return use_rec709 ? color : display_primaries(color, space);
		vec3 value = (params.lut_interpolation & 4u) != 0u ? srgb_to_linear(lut.rgb) : lut.rgb;
		if (use_rec709) value = display_to_rec709(value, space);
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

vec3 sample_glow(vec2 uv) {
#ifdef USE_MULTIVIEW
	return textureLod(source_glow, vec3(uv, ViewIndex), 0.0).rgb;
#else
	return textureLod(source_glow, uv, 0.0).rgb;
#endif
}

vec2 footprint_uv(vec2 uv, vec2 size, vec2 width) {
	vec2 lo=uv*size-width*.5;
	return (floor(lo)+.5+clamp((fract(lo)+width-1.0)/width,0.0,1.0))/size;
}
vec3 gather_glow(vec2 uv) {
	vec2 delta = 0.5 / vec2(textureSize(source_glow, 0).xy);
	if (use_physical_glow) {
		vec2 size=vec2(textureSize(source_glow,0).xy), width=size*params.src_pixel_size;
		hvec3 sum=hvec3(0.0);
		for (int y=-1;y<=1;y+=2) for (int x=-1;x<=1;x+=2)
			sum+=hvec3(sample_glow(footprint_uv(uv+vec2(x,y)*delta,size,width)));
		return vec3(sum) * (0.25 * params.luminance_multiplier);
	}
	hvec3 sum = hvec3(sample_glow(uv - delta)) + hvec3(sample_glow(uv + delta));
	sum += hvec3(sample_glow(uv + vec2(delta.x, -delta.y))) + hvec3(sample_glow(uv + vec2(-delta.x, delta.y)));
	return vec3(sum) * (0.25 * params.luminance_multiplier);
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

vec2 fxaa_uv(vec3 color, float exposure, vec2 uv_interp) {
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

	return finalUv.xy;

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

	return finalUv.xy;

#endif
}
#endif // !SUBPASS

float screen_space_dither(vec2 pixel, float levels) {
	ivec2 p = ivec2(pixel);
	int row = int(params.frame_index & 63u) * 64;
	ivec2 q = ivec2(-p.y, p.x) + ivec2(23, 41);
	float n1 = texelFetch(stbn_atlas, (p & 63) + ivec2(0, row), 0).r;
	float n2 = texelFetch(stbn_atlas, (q & 63) + ivec2(0, row), 0).r;
	// Center each R8 rank within its uniform interval.
	n1 = (n1 * 255.0 + 0.5) / 256.0;
	n2 = (n2 * 255.0 + 0.5) / 256.0;
	return (n1 + n2 - 1.0) / levels;
}

#ifndef SUBPASS
vec3 rcas(vec2 uv, vec3 c) {
	vec3 n = textureLodOffset(source_color, SCENE_UV(uv), 0.0, ivec2(0, -1)).rgb;
	vec3 s = textureLodOffset(source_color, SCENE_UV(uv), 0.0, ivec2(0, 1)).rgb;
	vec3 e = textureLodOffset(source_color, SCENE_UV(uv), 0.0, ivec2(1, 0)).rgb;
	vec3 w = textureLodOffset(source_color, SCENE_UV(uv), 0.0, ivec2(-1, 0)).rgb;
	vec3 lo = min(min(n, s), min(e, w)), hi = max(max(n, s), max(e, w));
	// Evaluate both RCAS clipping limits after mapping [0, peak] into
	// [0, 1). The linear map cancels in the final weighted sum.
	vec3 peak = max(c, hi) + 1.0;
	vec3 limit = max(-min(c, lo) / max(4.0 * hi, vec3(1e-6)),
			(max(c, hi) - peak) / (4.0 * (peak - lo)));
	vec3 range = max(c, hi) - min(c, lo);
	limit = mix(limit, vec3(-0.1875), equal(range, vec3(0.0)));
	float sharp_strength = clamp(2.0 * params.sharpen, 0.0, 1.0);
	if ((params.optics & 32u) != 0u) {
		// Suppress RCAS sharpening on out-of-focus diaphragm bokeh areas (matches PUBLISH_DOF).
		vec2 coc_uv = uv;
		if (cinema.sep_trans_params.x > 0.0 && cinema.sep_trans_params.y > 0.0) {
			vec2 coc_max = vec2(textureSize(dof_coc_tex, 0).xy);
			coc_uv = clamp(uv * cinema.sep_trans_params.xy, vec2(0.5), cinema.sep_trans_params.xy - 0.5) / max(coc_max, vec2(1.0));
		}
		float coc_val = textureLod(dof_coc_tex, SCENE_UV(coc_uv), 0.0).r;
		sharp_strength *= 1.0 - smoothstep(0.5, 4.0, abs(coc_val));
	}
	float lobe = clamp(max(max(limit.r, limit.g), limit.b), -0.1875, 0.0) * sharp_strength;
	vec3 delta = lobe * (n + s + e + w - 4.0 * c) / (1.0 + 4.0 * lobe);
	return clamp(c + clamp(delta, -0.25 * range, 0.25 * range), vec3(0.0), vec3(65000.0));
}

float linearize_sep_depth(float z) {
	float n = cinema.sep_trans_params.z;
	float f = cinema.sep_trans_params.w;
	if ((params.optics & 64u) != 0u) {
		return mix(f, n, z);
	}
	return n * f / max(n + z * (f - n), 1e-6);
}

vec3 composite_sep_trans(vec2 uv, vec3 base_rgb) {
	ivec2 isize = (cinema.sep_trans_params.x > 0.5 && cinema.sep_trans_params.y > 0.5)
			? ivec2(cinema.sep_trans_params.xy)
			: textureSize(sep_trans_color, 0).xy;
	vec3 trans_premul = vec3(0.0);
	float trans_mod = 1.0;
	if ((params.optics & 128u) == 0u) {
		ivec2 ip = clamp(ivec2(floor(uv * vec2(isize))), ivec2(0), isize - 1);
		trans_premul = texelFetch(sep_trans_color, SCENE_TEXEL(ip), 0).rgb;
		trans_mod = clamp(texelFetch(sep_trans_modulate, SCENE_TEXEL(ip), 0).r, 0.0, 1.0);
	} else {
		vec2 fpos = uv * vec2(isize) - 0.5;
		ivec2 p0 = ivec2(floor(fpos));
		vec2 f = fract(fpos);
		ivec2 center_ip = clamp(ivec2(floor(uv * vec2(isize))), ivec2(0), isize - 1);
		float z_center = linearize_sep_depth(texelFetch(sep_trans_depth, SCENE_TEXEL(center_ip), 0).r);
		float z_tol = max(0.05 * z_center, 0.02);

		ivec2 t00 = clamp(p0, ivec2(0), isize - 1);
		ivec2 t10 = clamp(p0 + ivec2(1, 0), ivec2(0), isize - 1);
		ivec2 t01 = clamp(p0 + ivec2(0, 1), ivec2(0), isize - 1);
		ivec2 t11 = clamp(p0 + ivec2(1, 1), ivec2(0), isize - 1);

		float w00 = max((1.0 - f.x) * (1.0 - f.y) * exp(-abs(linearize_sep_depth(texelFetch(sep_trans_depth, SCENE_TEXEL(t00), 0).r) - z_center) / z_tol), 1e-5);
		float w10 = max(f.x * (1.0 - f.y) * exp(-abs(linearize_sep_depth(texelFetch(sep_trans_depth, SCENE_TEXEL(t10), 0).r) - z_center) / z_tol), 1e-5);
		float w01 = max((1.0 - f.x) * f.y * exp(-abs(linearize_sep_depth(texelFetch(sep_trans_depth, SCENE_TEXEL(t01), 0).r) - z_center) / z_tol), 1e-5);
		float w11 = max(f.x * f.y * exp(-abs(linearize_sep_depth(texelFetch(sep_trans_depth, SCENE_TEXEL(t11), 0).r) - z_center) / z_tol), 1e-5);

		float w_sum = w00 + w10 + w01 + w11;
		vec3 acc_rgb = texelFetch(sep_trans_color, SCENE_TEXEL(t00), 0).rgb * w00 +
				texelFetch(sep_trans_color, SCENE_TEXEL(t10), 0).rgb * w10 +
				texelFetch(sep_trans_color, SCENE_TEXEL(t01), 0).rgb * w01 +
				texelFetch(sep_trans_color, SCENE_TEXEL(t11), 0).rgb * w11;
		float acc_mod = clamp(texelFetch(sep_trans_modulate, SCENE_TEXEL(t00), 0).r, 0.0, 1.0) * w00 +
				clamp(texelFetch(sep_trans_modulate, SCENE_TEXEL(t10), 0).r, 0.0, 1.0) * w10 +
				clamp(texelFetch(sep_trans_modulate, SCENE_TEXEL(t01), 0).r, 0.0, 1.0) * w01 +
				clamp(texelFetch(sep_trans_modulate, SCENE_TEXEL(t11), 0).r, 0.0, 1.0) * w11;
		trans_premul = acc_rgb / w_sum;
		trans_mod = clamp(acc_mod / w_sum, 0.0, 1.0);
	}
	return clamp(base_rgb * trans_mod + trans_premul, vec3(0.0), vec3(65000.0));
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
		float soft = clamp(peak - t + knee, 0.0, 2.0 * knee);
		float soft_contrib = knee > 1e-5 ? (soft * soft) / (4.0 * knee) : 0.0;
		ratio = max(peak - t, soft_contrib) / peak;
	}
	ivec2 isize = textureSize(footprint_mean, 0).xy;
	vec3 k;
	if (use_even_glow_extent) {
		ivec2 q = clamp(ivec2(uv * vec2(isize)), ivec2(0), isize - ivec2(1));
		k = texelFetch(footprint_mean, SCENE_TEXEL(q), 0).rgb;
	} else {
		// On non-4-aligned axes (e.g. 2532x1170), footprint_uv computes the exact cell-straddle
		// weight so one hardware bilinear tap replaces up to 4 straddling texelFetch calls.
		vec2 size = vec2(isize);
		k = textureLod(footprint_mean, SCENE_UV(footprint_uv(uv, size, size * params.src_pixel_size)), 0.0).rgb;
	}
	return min(absolute * ratio, vec3(params.cap)) * k;
}
vec3 add_lens_effects(vec3 glow, float optical_scale, vec2 uv) {
	if (use_lens_effects && (params.optics & 4u) != 0u) {
		// Chromatic RGB lens dirt replaces ordinary glow-map modulation.
		return glow + textureLod(wide_glow, SCENE_UV(uv), 0.0).rgb * textureLod(glow_map, uv, 0.0).rgb * optical_scale;
	}
	if (use_glow_map) {
		glow = mix(glow, texture(glow_map, uv).rgb * glow, params.glow_map_strength);
	}
	return glow;
}

vec3 optical_bloom(vec2 uv) {
	vec3 glow = gather_glow(uv);
	if (use_cinema_optics && cinema.anamorphic_tint_ratio.a > 0.0) {
		vec3 ana = textureLod(anamorphic_tex, SCENE_UV(uv), 0.0).rgb * cinema.anamorphic_tint_ratio.rgb;
		// Both lobes share the same extraction debit and exposure scale.
		glow = mix(glow, ana * params.luminance_multiplier, cinema.anamorphic_tint_ratio.a);
	}
	return glow;
}

vec3 spectral_ca(vec2 uv, vec3 center) {
	vec2 radial = uv - 0.5;
	float span = cinema.lens_optics.x * 0.035 * dot(radial, radial);
	float pixels = span * length(radial) * max(1.0 / params.src_pixel_size.x, 1.0 / params.src_pixel_size.y);
	if (pixels < 0.15) return center;
	const vec3 W[5] = vec3[](vec3(1, 0, 0), vec3(0.5, 0.5, 0), vec3(0, 1, 0), vec3(0, 0.5, 0.5), vec3(0, 0, 1));
	vec3 sum = vec3(0.0);
	for (int i = 0; i < 5; ++i) {
		float t = float(i) * 0.5 - 1.0;
		vec2 tap = clamp(uv + radial * (span * t), vec2(0.0), vec2(1.0));
		sum += (W[i] / vec3(1.5, 2.0, 1.5)) * textureLod(source_color, SCENE_UV(tap), 0.0).rgb;
	}
	return mix(center, sum, smoothstep(0.15, 0.35, pixels));
}
#endif

float sample_grain_channel(vec2 pixel, uint salt) {
	uint hash = salt * 1664525u + 1013904223u;
	vec2 q = pixel / max(cinema.film_grain.y, 0.8) + vec2(hash & 63u, (hash >> 16u) & 63u);
	ivec2 p = ivec2(floor(q));
	vec2 f = fract(q);
	ivec2 slice = ivec2(0, int(salt & 63u) * 64);
	float a = texelFetch(stbn_atlas, (p & 63) + slice, 0).r;
	float b = texelFetch(stbn_atlas, ((p + ivec2(1, 0)) & 63) + slice, 0).r;
	float c = texelFetch(stbn_atlas, ((p + ivec2(0, 1)) & 63) + slice, 0).r;
	float d = texelFetch(stbn_atlas, ((p + ivec2(1, 1)) & 63) + slice, 0).r;
	return 2.0 * mix(mix(a, b, f.x), mix(c, d, f.x), f.y) - 1.0;
}

vec3 apply_film_grain(vec3 color) {
	vec3 grain = vec3(sample_grain_channel(gl_FragCoord.xy, params.frame_index),
			sample_grain_channel(gl_FragCoord.xy, params.frame_index + 17u),
			sample_grain_channel(gl_FragCoord.xy, params.frame_index + 37u));
	grain = mix(vec3(grain.g), grain, cinema.film_grain.z);
	bool encoded = convert_to_srgb;
	float display_y = max(dot(color, vec3(0.2126, 0.7152, 0.0722)), 0.0);
	float y = min(display_y, 1.0);
	if (encoded) {
		display_y = y;
	} else {
		y = y <= 0.0031308 ? y * 12.92 : 1.055 * pow(y, 1.0 / 2.4) - 0.055;
	}
	float inv = max(1.0 - y, 0.0);
	float density = 4.0 * y * pow(inv, 1.4) + 0.18 * pow(inv, 3.0);
	float hdr = 1.0 / (1.0 + max(display_y - 1.0, 0.0) * 2.5);
	vec3 delta = grain * (cinema.film_grain.x * density * hdr);
	if (!encoded) {
		vec3 base = clamp(color, vec3(0.0), vec3(1.0));
		delta = srgb_to_linear(max(linear_to_srgb(base) + delta, vec3(0.0))) - base;
	}
	return max(color + delta, vec3(0.0));
}

void main() {
	vec2 uv_dist = uv_interp;
#ifndef SUBPASS
	if (use_cinema_optics && abs(cinema.lens_optics.y) > 1e-6) {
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
	vec4 color = textureLod(source_color, SCENE_UV(uv_dist), 0.0f);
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
	vec2 adaptation = texelFetch(u_exposure, ivec3(0, 0, min(eye, textureSize(u_exposure, 0).z - 1)), 0).ag;
	exposure *= adaptation.x / adaptation.y;
	global_exposure = exposure;
	float P = adaptation.y;
	if (use_local_exposure) {
		const vec3 scene_luma = (params.optics & 8u) != 0u ? AP1_LUMA : vec3(0.2126, 0.7152, 0.0722);
		float y = dot(color.rgb, scene_luma) / P;
		float logY = log2(max(y, exp2(-24.0)));
		float z = (clamp((logY + 14.0) / 28.0, 0.0, 1.0) * 31.0 + 0.5) / 32.0;
		vec3 uvw = vec3(uv_dist, z);
		vec2 sums = eye == 0 ? textureLod(grid0, uvw, 0.0).rg : textureLod(grid1, uvw, 0.0).rg;
		if (y > 0.0 && sums.y > 1e-6) {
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
	vec3 center = unfiltered;
	if (use_fxaa) {
		sample_uv = fxaa_uv(color.rgb, exposure, uv_dist);
		center = textureLod(source_color, SCENE_UV(sample_uv), 0.0).rgb;
	}
	if (use_rcas) center = rcas(sample_uv, center);
	if (use_sep_trans) center = composite_sep_trans(sample_uv, center);
	if (use_cinema_optics && cinema.lens_optics.x > 0.0) center = spectral_ca(sample_uv, center);
	color.rgb = center * (exposure * params.luminance_multiplier);

	if (use_glow && (!glow_mode_softlight || use_physical_glow)) {
		float optical_scale = global_exposure * params.glow_intensity;
		if (!use_physical_glow) optical_scale /= max(params.exposure, 1e-8);
		vec3 glow = optical_bloom(uv_dist);
		if (use_physical_glow) glow -= P * extracted(unfiltered * params.luminance_multiplier / P, uv_dist);
		glow *= optical_scale;
		glow = add_lens_effects(glow, params.luminance_multiplier * optical_scale, uv_dist);

		if (use_physical_glow) color.rgb += glow;
		else if (glow_mode_mix) {
			color.rgb = color.rgb * (1.0 - params.glow_intensity) + glow;
		} else {
			color.rgb = apply_glow(color.rgb, glow, params.white);
		}
	}
	if (use_cinema_optics) {
		if (cinema.halation_flare.x > 0.0) {
			color.rgb += cinema.halation_flare.x * textureLod(halation_tex, SCENE_UV(uv_dist), 0.0).rgb;
		}
		if (cinema.halation_flare.z > 0.0) {
			vec3 flare = textureLod(lens_flare_tex, SCENE_UV(uv_dist), 0.0).rgb;
			if ((params.optics & 4u) != 0u) flare *= vec3(1.0) + 2.5 * textureLod(glow_map, uv_dist, 0.0).rgb;
			color.rgb += flare * cinema.halation_flare.z;
		}
	}
#endif

	// Tonemap to lower dynamic range.

#ifndef SUBPASS
	if (use_cinema_optics && cinema.lens_optics.w > 0.0) {
		float inv_aspect = 1.0 / max(cinema.halation_flare.w, 1e-4);
		vec2 p_sensor = (2.0 * uv_dist - 1.0) * vec2(1.0, inv_aspect);
		vec2 tan_ray = p_sensor * cinema.lens_optics.w;
		float cos2 = 1.0 / (1.0 + dot(tan_ray, tan_ray));
		float mech = 1.0 - 0.35 * cinema.film_grain.w * smoothstep(0.35, 1.15, length(p_sensor));
		color.rgb *= (cos2 * cos2) * max(mech, 0.25);
	} else
#endif
	{
		vec2 ray = (2.0 * uv_dist - 1.0) * params.ray_scale;
		float cos2 = 1.0 / (1.0 + dot(ray, ray));
		color.rgb *= mix(1.0, cos2 * cos2, params.vignette);
	}
	color.rgb = apply_tonemapping(color.rgb);

#ifndef SUBPASS
	// Post-tonemap glow.

	if (use_glow && glow_mode_softlight && !use_physical_glow) {
		// Apply soft light after tonemapping to mitigate the issue of discontinuity
		// at 1.0 and higher. This makes the issue only appear with HDR output that
		// can exceed a 1.0 output value.
		float optical_scale = params.glow_intensity * global_exposure / max(params.exposure, 1e-8);
		vec3 glow = add_lens_effects(optical_bloom(uv_dist)*optical_scale, params.luminance_multiplier*optical_scale, uv_dist);
		glow = apply_tonemapping(glow);
		color.rgb = apply_glow(color.rgb, glow, params.white);
	}
#endif

	// Additional effects.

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
	} else if (convert_to_srgb) {
		color.rgb = linear_to_srgb(color.rgb); // Regular linear -> SRGB conversion.
	}

	if ((params.lut_interpolation & 0x100u) == 0u && (use_bcs || (params.lut_interpolation & 3u) == 0u)) {
		uint out_space = params.lut_interpolation >> 3;
		color.rgb = (params.optics & 8u) != 0u ? max(display_primaries_from_ap1(color.rgb, out_space), vec3(0.0)) : display_primaries(color.rgb, out_space);
	}
	if (use_cinema_optics && cinema.film_grain.x > 0.0) {
		color.rgb = apply_film_grain(color.rgb);
	}
	// Debanding should be done at the end of tonemapping, but before writing to the LDR buffer.
	// Otherwise, we're adding noise to an already-quantized image.
	if (deband_8_bit) {
		// Divide by 255 to align to 8-bit quantization.
		color.rgb += screen_space_dither(gl_FragCoord.xy, 255.0);
	} else if (deband_10_bit) {
		// Divide by 1023 to align to 10-bit quantization.
		color.rgb += screen_space_dither(gl_FragCoord.xy, 1023.0);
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
