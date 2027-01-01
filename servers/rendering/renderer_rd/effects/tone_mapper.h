/**************************************************************************/
/*  tone_mapper.h                                                         */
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

#pragma once

#include "servers/rendering/renderer_rd/pipeline_cache_rd.h"
#include "servers/rendering/renderer_rd/shaders/effects/tonemap.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/effects/tonemap_mobile.glsl.gen.h"

namespace RendererRD {

class ToneMapper {
private:
	bool using_mobile_version = false;
	enum TonemapMode {
		TONEMAP_MODE_NORMAL,
		TONEMAP_MODE_BICUBIC_GLOW_FILTER,
		TONEMAP_MODE_1D_LUT,
		TONEMAP_MODE_BICUBIC_GLOW_FILTER_1D_LUT,

		TONEMAP_MODE_NORMAL_MULTIVIEW,
		TONEMAP_MODE_BICUBIC_GLOW_FILTER_MULTIVIEW,
		TONEMAP_MODE_1D_LUT_MULTIVIEW,
		TONEMAP_MODE_BICUBIC_GLOW_FILTER_1D_LUT_MULTIVIEW,

		TONEMAP_MODE_MAX
	};

	enum TonemapModeMobile {
		TONEMAP_MOBILE_MODE_NORMAL,
		TONEMAP_MOBILE_MODE_1D_LUT,
		TONEMAP_MOBILE_MODE_SUBPASS,
		TONEMAP_MOBILE_MODE_SUBPASS_1D_LUT,

		TONEMAP_MOBILE_MODE_NORMAL_MULTIVIEW,
		TONEMAP_MOBILE_MODE_1D_LUT_MULTIVIEW,
		TONEMAP_MOBILE_MODE_SUBPASS_MULTIVIEW,
		TONEMAP_MOBILE_MODE_SUBPASS_1D_LUT_MULTIVIEW,

#ifdef ANDROID_ENABLED
		TONEMAP_MOBILE_MODE_PAIR,
		TONEMAP_MOBILE_MODE_PAIR_LUT,
#endif
		TONEMAP_MOBILE_MODE_MAX
	};

	enum Flags {
		TONEMAP_FLAG_USE_BCS = (1 << 0),
		TONEMAP_FLAG_USE_GLOW = (1 << 1),
		TONEMAP_FLAG_USE_AUTO_EXPOSURE = (1 << 2),
		TONEMAP_FLAG_USE_COLOR_CORRECTION = (1 << 3),
		TONEMAP_FLAG_USE_FXAA = (1 << 4),
		TONEMAP_FLAG_USE_8_BIT_DEBANDING = (1 << 5),
		TONEMAP_FLAG_CONVERT_TO_SRGB = (1 << 6),
	};

	enum FlagsMobile {
		TONEMAP_MOBILE_FLAG_USE_BCS = (1 << 0),
		TONEMAP_MOBILE_FLAG_USE_GLOW = (1 << 1),
		TONEMAP_MOBILE_FLAG_USE_GLOW_MAP = (1 << 2),
		TONEMAP_MOBILE_FLAG_USE_COLOR_CORRECTION = (1 << 3),
		TONEMAP_MOBILE_FLAG_USE_FXAA = (1 << 4),
		TONEMAP_MOBILE_FLAG_USE_8_BIT_DEBANDING = (1 << 5),
		TONEMAP_MOBILE_FLAG_USE_10_BIT_DEBANDING = (1 << 6),
		TONEMAP_MOBILE_FLAG_CONVERT_TO_SRGB = (1 << 7),

		// Bits 8..10 and 11..13 encode the tone mapper and glow mode.
		TONEMAP_MOBILE_FLAG_USE_SPECTRAL_CA = (1 << 14),
		TONEMAP_MOBILE_FLAG_USE_ANAMORPHIC = (1 << 15),
		TONEMAP_MOBILE_FLAG_USE_HALATION = (1 << 16),
		TONEMAP_MOBILE_FLAG_USE_LENS_FLARE = (1 << 17),
		TONEMAP_MOBILE_FLAG_USE_COMBINED_LUT = (1 << 18),
		TONEMAP_MOBILE_FLAG_USE_TETRAHEDRAL_LUT = (1 << 19),
		TONEMAP_MOBILE_FLAG_USE_RCAS = (1 << 20),
		TONEMAP_MOBILE_FLAG_USE_PHYSICAL_GLOW = (1 << 21),
		TONEMAP_MOBILE_FLAG_USE_LOCAL_EXPOSURE = (1 << 22),
		TONEMAP_MOBILE_FLAG_USE_LENS_EFFECTS = (1 << 23),
		TONEMAP_MOBILE_FLAG_USE_EVEN_GLOW_EXTENT = (1 << 24),
		TONEMAP_MOBILE_FLAG_USE_PHYS_VIGNETTE = (1 << 25),
		TONEMAP_MOBILE_FLAG_USE_SEP_TRANS = (1 << 26),
		TONEMAP_MOBILE_FLAG_USE_SEP_TRANS_UPSCALED = (1 << 27),
		TONEMAP_MOBILE_FLAG_USE_FILM_GRAIN = (1 << 28),
		TONEMAP_MOBILE_FLAG_USE_LENS_DISTORTION = (1 << 29),
		TONEMAP_MOBILE_ADRENO_BUG = (1 << 30), // Needs to be last so we force the pipeline cache to specify specializations for all variants.
	};

	struct TonemapPushConstant {
		float bcs[3]; // 12 - 12
		uint32_t flags; //  4 - 16

		float pixel_size[2]; //  8 - 24
		uint32_t tonemapper; //  4 - 28
		float output_max_value; //  4 - 32

		uint32_t glow_texture_size[2]; //  8 - 40
		float glow_intensity; //  4 - 44
		float glow_map_strength; //  4 - 48

		uint32_t glow_mode; //  4 - 52
		float glow_levels[7]; // 28 - 80

		float exposure; //  4 - 84
		float white; //  4 - 88
		float auto_exposure_scale; //  4 - 92
		float luminance_multiplier; //  4 - 96

		float tonemapper_params[4]; //  16 - 112
		uint32_t frame_index; //  4 - 116
		uint32_t stbn_pad[3]; // 12 - 128
	};

	struct TonemapPushConstantMobile {
		float bcs[3]; // 12 - 12
		float luminance_multiplier; //  4 - 16

		float src_pixel_size[2]; //  8 - 24
		float dest_pixel_size[2]; //  8 - 32

		float glow_intensity; //  4 - 36
		float glow_map_strength; //  4 - 40
		float exposure; //  4 - 44
		float white; //  4 - 48

		float tonemapper_params[4]; //  16 - 64
		float output_max_value; //  4 - 68
		uint32_t frame_index;
		float vignette;
		uint32_t lut_interpolation;
		float ray_scale[2];
		float sharpen, viewport_origin_x, threshold, knee, cap;
		uint32_t optics; // 112
		float local_highlight_contrast, local_shadow_contrast, local_detail_strength, viewport_origin_y; // 128
	};

	/* tonemap actually writes to a framebuffer, which is
	 * better to do using the raster pipeline rather than
	 * compute, as that framebuffer might be in different formats
	 */
	struct Tonemap {
		TonemapPushConstant push_constant;
		TonemapShaderRD shader;
		RID shader_version;
		PipelineCacheRD pipelines[TONEMAP_MODE_MAX];
	} tonemap;

	struct CinemaOpticsUBOData {
		float anamorphic_tint_ratio[4];
		float halation_flare[4];
		float lens_optics[4];
		float film_grain[4];
		float sep_trans_params[4]; // xy = internal_size, z = near_z, w = far_z
		int32_t sep_trans_rect[4];
		float glow_size_inv[4];
	};
	static_assert(sizeof(CinemaOpticsUBOData) == 112);
	CinemaOpticsUBOData cached_cinema_ubo{};
	bool cinema_ubo_valid = false;
	RID cinema_ubo;

	struct TonemapMobile {
		TonemapPushConstantMobile push_constant;
		TonemapMobileShaderRD shader;
		RID shader_version;
		PipelineCacheRD pipelines[TONEMAP_MOBILE_MODE_MAX];
	} tonemap_mobile;

public:
	ToneMapper(bool p_use_mobile_version);
	~ToneMapper();

	struct TonemapSettings {
		bool use_glow = false;
		RSE::EnvironmentGlowBlendMode glow_mode = RSE::ENV_GLOW_BLEND_MODE_SCREEN;
		float glow_intensity = 0.3;
		float glow_map_strength = 0.0f;
		float glow_levels[7] = { 1.0, 0.8, 0.4, 0.1, 0.0, 0.0, 0.0 };
		Vector2i glow_texture_size;
		bool glow_use_bicubic_upscale = false;
		RID glow_texture;
		RID glow_map;

		RSE::EnvironmentToneMapper tonemap_mode = RSE::ENV_TONE_MAPPER_LINEAR;
		float tonemapper_params[4] = { 0.0, 0.0, 0.0, 0.0 };
		float exposure = 1.0;
		float white = 1.0;
		float max_value = 1.0;

		bool use_auto_exposure = false;
		float auto_exposure_scale = 0.5;
		RID exposure_texture;
		float luminance_multiplier = 1.0;

		bool use_bcs = false;
		float brightness = 1.0;
		float contrast = 1.0;
		float saturation = 1.0;

		float vignette = 0;
		float sharpen = 0, halation = 0, threshold = 0, knee = 0, cap = 0;
		bool lens_dirt = false;
		float anamorphic_ratio = 0;
		Vector3 anamorphic_tint = Vector3(0.45f, 0.72f, 1.0f);
		float halation_threshold = 2;
		float lens_flare_intensity = 0, lens_flare_threshold = 4, ghost_dispersion = 0.5f, halo_radius = 0.55f;
		float lens_flare_starburst_intensity = 0.0f;
		bool lens_flare_occlusion_enabled = false;
		int aperture_blades = 7;
		float blade_rotation_rad = 0.0f;
		bool vignette_physical = false;
		float vignette_tan_half_fov = 0.0f;
		float vignette_cats_eye = 0.0f;
		float chromatic_aberration = 0, lens_distortion = 0;
		float film_grain_intensity = 0, film_grain_size_px = 1.25f, film_grain_color_amount = 0.35f;
		RID halation_tex, anamorphic_tex, lens_flare_tex;
		bool anamorphic_premultiplied = false;
		bool anamorphic_folded_into_flare = false;
		RID dof_coc_tex;
		bool force_opaque_alpha = false;
		bool sanitize_source = false;
		bool use_sep_trans = false;
		bool sep_trans_ortho = false;
		bool sep_trans_upscaled = false;
		Vector2i sep_trans_internal_size;
		Rect2i sep_trans_rect;
		float sep_trans_near_z = 0.05f;
		float sep_trans_far_z = 4000.0f;
		RID sep_trans_color, sep_trans_modulate, sep_trans_depth;
		bool needs_optical_textures() const {
			return halation > 0 || anamorphic_ratio > 0 || lens_flare_intensity > 0 || anamorphic_premultiplied || anamorphic_folded_into_flare;
		}
		RID mean, narrow, wide, local_grid[2];
		float local_highlight_contrast = 0.60f;
		float local_shadow_contrast = 0.60f;
		float local_detail_strength = 1.00f;
		Vector2 ray_scale;
		RID combined_lut;
		uint32_t lut_size = 0;
		bool lut_all_graded = false;
		uint32_t display_space = RD::COLOR_SPACE_REC709_NONLINEAR_SRGB;
		bool intermediate = false;
		bool encoded_lut = false;
		bool tetrahedral = false;
		uint32_t get_lut_flags() const {
			uint32_t flags = (display_space << 3) | (intermediate ? 0x100u : 0u);
			if (combined_lut.is_valid()) {
				flags |= (tetrahedral ? 2u : 1u) | (encoded_lut ? 4u : 0u);
				flags |= (lut_all_graded ? 0x200u : 0u) | ((lut_size & 0xffu) << 10);
			}
			return flags;
		}
		RID histogram_exposure;
		bool use_color_correction = false;
		bool use_1d_color_correction = false;
		RID color_correction_texture;

		bool use_fxaa = false;
#ifdef ANDROID_ENABLED
		bool paired_center = false;
#endif
		enum DebandingMode {
			DEBANDING_MODE_DISABLED,
			DEBANDING_MODE_8_BIT = 255,
			DEBANDING_MODE_10_BIT = 1023,
		};
		DebandingMode debanding_mode = DEBANDING_MODE_DISABLED;
		Vector2i texture_size;
		Vector2i dest_texture_size;
		Vector2i viewport_origin; // Subpasses inherit the scene render region.
		uint32_t view_count = 1;
		bool bilinear_filtering = true;

		bool convert_to_srgb = false;
		bool working_acescg = false;
	};

	void tonemapper(RID p_source_color, RID p_dst_framebuffer, const TonemapSettings &p_settings);
	void tonemapper_mobile(RID p_source_color, RID p_dst_framebuffer, const TonemapSettings &p_settings);
	void tonemapper_subpass(RD::DrawListID p_subpass_draw_list, RID p_source_color, RD::FramebufferFormatID p_dst_format_id, const TonemapSettings &p_settings);

private:
	static uint32_t _mobile_specialization(const TonemapSettings &p_settings);
};

} // namespace RendererRD
