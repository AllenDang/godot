/**************************************************************************/
/*  tone_mapper.cpp                                                       */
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

#include "tone_mapper.h"

#if defined(ANDROID_ENABLED)
#include <android/log.h>
#endif

#include "servers/rendering/renderer_rd/renderer_compositor_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"

using namespace RendererRD;

ToneMapper::ToneMapper(bool p_use_mobile_version) {
	using_mobile_version = p_use_mobile_version;
	if (using_mobile_version) {
		cinema_ubo = RD::get_singleton()->uniform_buffer_create(sizeof(CinemaOpticsUBOData));
		const String fp16_def = RD::get_singleton()->has_feature(RD::SUPPORTS_HALF_FLOAT) ? "\n#define EXPLICIT_FP16\n" : "";
		// Initialize tonemapper
		Vector<String> tonemap_modes;
		tonemap_modes.push_back(fp16_def + "\n");
		tonemap_modes.push_back(fp16_def + "\n#define USE_1D_LUT\n");
		tonemap_modes.push_back(fp16_def + "\n#define SUBPASS\n");
		tonemap_modes.push_back(fp16_def + "\n#define SUBPASS\n#define USE_1D_LUT\n");

		// multiview versions of our shaders
		tonemap_modes.push_back(fp16_def + "\n#define USE_MULTIVIEW\n");
		tonemap_modes.push_back(fp16_def + "\n#define USE_MULTIVIEW\n#define USE_1D_LUT\n");
		tonemap_modes.push_back(fp16_def + "\n#define USE_MULTIVIEW\n#define SUBPASS\n");
		tonemap_modes.push_back(fp16_def + "\n#define USE_MULTIVIEW\n#define SUBPASS\n#define USE_1D_LUT\n");

#ifdef ANDROID_ENABLED
		tonemap_modes.push_back(fp16_def + "\n#define RR_PAIR_CENTER\n");
		tonemap_modes.push_back(fp16_def + "\n#define USE_1D_LUT\n#define RR_PAIR_CENTER\n");
#endif
		tonemap_mobile.shader.initialize(tonemap_modes);

		if (!RendererCompositorRD::get_singleton()->is_xr_enabled()) {
			tonemap_mobile.shader.set_variant_enabled(TONEMAP_MOBILE_MODE_NORMAL_MULTIVIEW, false);
			tonemap_mobile.shader.set_variant_enabled(TONEMAP_MOBILE_MODE_1D_LUT_MULTIVIEW, false);
			tonemap_mobile.shader.set_variant_enabled(TONEMAP_MOBILE_MODE_SUBPASS_MULTIVIEW, false);
			tonemap_mobile.shader.set_variant_enabled(TONEMAP_MOBILE_MODE_SUBPASS_1D_LUT_MULTIVIEW, false);
		}

		tonemap_mobile.shader_version = tonemap_mobile.shader.version_create();

		for (int i = 0; i < TONEMAP_MOBILE_MODE_MAX; i++) {
			if (tonemap_mobile.shader.is_variant_enabled(i)) {
				tonemap_mobile.pipelines[i].setup(tonemap_mobile.shader.version_get_shader(tonemap_mobile.shader_version, i), RD::RENDER_PRIMITIVE_TRIANGLES, RD::PipelineRasterizationState(), RD::PipelineMultisampleState(), RD::PipelineDepthStencilState(), RD::PipelineColorBlendState::create_disabled(), 0);
			} else {
				tonemap_mobile.pipelines[i].clear();
			}
		}

	} else {
		// Initialize tonemapper
		Vector<String> tonemap_modes;
		tonemap_modes.push_back("\n");
		tonemap_modes.push_back("\n#define USE_GLOW_FILTER_BICUBIC\n");
		tonemap_modes.push_back("\n#define USE_1D_LUT\n");
		tonemap_modes.push_back("\n#define USE_GLOW_FILTER_BICUBIC\n#define USE_1D_LUT\n");

		// multiview versions of our shaders
		tonemap_modes.push_back("\n#define USE_MULTIVIEW\n");
		tonemap_modes.push_back("\n#define USE_MULTIVIEW\n#define USE_GLOW_FILTER_BICUBIC\n");
		tonemap_modes.push_back("\n#define USE_MULTIVIEW\n#define USE_1D_LUT\n");
		tonemap_modes.push_back("\n#define USE_MULTIVIEW\n#define USE_GLOW_FILTER_BICUBIC\n#define USE_1D_LUT\n");

		tonemap.shader.initialize(tonemap_modes);

		if (!RendererCompositorRD::get_singleton()->is_xr_enabled()) {
			tonemap.shader.set_variant_enabled(TONEMAP_MODE_NORMAL_MULTIVIEW, false);
			tonemap.shader.set_variant_enabled(TONEMAP_MODE_BICUBIC_GLOW_FILTER_MULTIVIEW, false);
			tonemap.shader.set_variant_enabled(TONEMAP_MODE_1D_LUT_MULTIVIEW, false);
			tonemap.shader.set_variant_enabled(TONEMAP_MODE_BICUBIC_GLOW_FILTER_1D_LUT_MULTIVIEW, false);
		}

		tonemap.shader_version = tonemap.shader.version_create();

		for (int i = 0; i < TONEMAP_MODE_MAX; i++) {
			if (tonemap.shader.is_variant_enabled(i)) {
				tonemap.pipelines[i].setup(tonemap.shader.version_get_shader(tonemap.shader_version, i), RD::RENDER_PRIMITIVE_TRIANGLES, RD::PipelineRasterizationState(), RD::PipelineMultisampleState(), RD::PipelineDepthStencilState(), RD::PipelineColorBlendState::create_disabled(), 0);
			} else {
				tonemap.pipelines[i].clear();
			}
		}
	}
}

ToneMapper::~ToneMapper() {
	if (using_mobile_version) {
		RD::get_singleton()->free_rid(cinema_ubo);
		tonemap_mobile.shader.version_free(tonemap_mobile.shader_version);

	} else {
		tonemap.shader.version_free(tonemap.shader_version);
	}
}

void ToneMapper::tonemapper(RID p_source_color, RID p_dst_framebuffer, const TonemapSettings &p_settings) {
	ERR_FAIL_COND_MSG(using_mobile_version, "Can't use the non mobile version of the tonemapper with the Mobile renderer.");
	UniformSetCacheRD *uniform_set_cache = UniformSetCacheRD::get_singleton();
	ERR_FAIL_NULL(uniform_set_cache);
	MaterialStorage *material_storage = MaterialStorage::get_singleton();
	ERR_FAIL_NULL(material_storage);

	memset(&tonemap.push_constant, 0, sizeof(TonemapPushConstant));

	tonemap.push_constant.flags |= p_settings.use_bcs ? TONEMAP_FLAG_USE_BCS : 0;
	tonemap.push_constant.bcs[0] = p_settings.brightness;
	tonemap.push_constant.bcs[1] = p_settings.contrast;
	tonemap.push_constant.bcs[2] = p_settings.saturation;

	tonemap.push_constant.flags |= p_settings.use_glow ? TONEMAP_FLAG_USE_GLOW : 0;
	tonemap.push_constant.glow_intensity = p_settings.glow_intensity;
	tonemap.push_constant.glow_map_strength = p_settings.glow_map_strength;
	tonemap.push_constant.glow_levels[0] = p_settings.glow_levels[0]; // clean this up to just pass by pointer or something
	tonemap.push_constant.glow_levels[1] = p_settings.glow_levels[1];
	tonemap.push_constant.glow_levels[2] = p_settings.glow_levels[2];
	tonemap.push_constant.glow_levels[3] = p_settings.glow_levels[3];
	tonemap.push_constant.glow_levels[4] = p_settings.glow_levels[4];
	tonemap.push_constant.glow_levels[5] = p_settings.glow_levels[5];
	tonemap.push_constant.glow_levels[6] = p_settings.glow_levels[6];
	tonemap.push_constant.glow_texture_size[0] = p_settings.glow_texture_size.x;
	tonemap.push_constant.glow_texture_size[1] = p_settings.glow_texture_size.y;
	tonemap.push_constant.glow_mode = p_settings.glow_mode;

	int mode = p_settings.glow_use_bicubic_upscale ? TONEMAP_MODE_BICUBIC_GLOW_FILTER : TONEMAP_MODE_NORMAL;
	if (p_settings.use_1d_color_correction) {
		mode += 2;
	}

	tonemap.push_constant.tonemapper = p_settings.tonemap_mode;
	tonemap.push_constant.tonemapper_params[0] = p_settings.tonemapper_params[0];
	tonemap.push_constant.tonemapper_params[1] = p_settings.tonemapper_params[1];
	tonemap.push_constant.tonemapper_params[2] = p_settings.tonemapper_params[2];
	tonemap.push_constant.tonemapper_params[3] = p_settings.tonemapper_params[3];
	tonemap.push_constant.frame_index = uint32_t(RendererCompositorRD::get_singleton()->get_frame_number());
	tonemap.push_constant.flags |= p_settings.use_auto_exposure ? TONEMAP_FLAG_USE_AUTO_EXPOSURE : 0;
	tonemap.push_constant.exposure = p_settings.exposure;
	tonemap.push_constant.white = p_settings.white;
	tonemap.push_constant.auto_exposure_scale = p_settings.auto_exposure_scale;
	tonemap.push_constant.luminance_multiplier = p_settings.luminance_multiplier;
	tonemap.push_constant.output_max_value = MAX(p_settings.max_value, 1.0f);

	tonemap.push_constant.flags |= p_settings.use_color_correction ? TONEMAP_FLAG_USE_COLOR_CORRECTION : 0;

	tonemap.push_constant.flags |= p_settings.use_fxaa ? TONEMAP_FLAG_USE_FXAA : 0;
	if (p_settings.debanding_mode == TonemapSettings::DEBANDING_MODE_8_BIT) {
		tonemap.push_constant.flags |= TONEMAP_FLAG_USE_8_BIT_DEBANDING;
	}
	tonemap.push_constant.pixel_size[0] = 1.0 / p_settings.texture_size.x;
	tonemap.push_constant.pixel_size[1] = 1.0 / p_settings.texture_size.y;

	tonemap.push_constant.flags |= p_settings.convert_to_srgb ? TONEMAP_FLAG_CONVERT_TO_SRGB : 0;

	if (p_settings.view_count > 1) {
		// Use USE_MULTIVIEW versions
		mode += 4;
	}

	RID default_sampler = material_storage->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
	RID default_mipmap_sampler = material_storage->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR_WITH_MIPMAPS, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
	RID nearest_sampler = material_storage->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);

	RD::Uniform u_source_color(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0, Vector<RID>({ p_settings.bilinear_filtering ? default_sampler : nearest_sampler, p_source_color }));

	RD::Uniform u_exposure_texture;
	u_exposure_texture.uniform_type = RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE;
	u_exposure_texture.binding = 0;
	u_exposure_texture.append_id(default_sampler);
	u_exposure_texture.append_id(p_settings.exposure_texture);

	RD::Uniform u_glow_texture;
	u_glow_texture.uniform_type = RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE;
	u_glow_texture.binding = 0;
	u_glow_texture.append_id(default_mipmap_sampler);
	u_glow_texture.append_id(p_settings.glow_texture);

	RD::Uniform u_glow_map;
	u_glow_map.uniform_type = RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE;
	u_glow_map.binding = 1;
	u_glow_map.append_id(default_mipmap_sampler);
	u_glow_map.append_id(p_settings.glow_map);

	RD::Uniform u_color_correction_texture;
	u_color_correction_texture.uniform_type = RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE;
	u_color_correction_texture.binding = 0;
	u_color_correction_texture.append_id(default_sampler);
	u_color_correction_texture.append_id(p_settings.color_correction_texture);

	RID stbn_noise = RendererCompositorRD::get_singleton()->get_stbn_texture();
	RD::Uniform u_stbn_atlas(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 1, { default_sampler, stbn_noise });

	RID shader = tonemap.shader.version_get_shader(tonemap.shader_version, mode);
	ERR_FAIL_COND(shader.is_null());

	RD::DrawListID draw_list = RD::get_singleton()->draw_list_begin(p_dst_framebuffer, RD::DRAW_IGNORE_COLOR_ALL);
	RD::get_singleton()->draw_list_bind_render_pipeline(draw_list, tonemap.pipelines[mode].get_render_pipeline(RD::INVALID_ID, RD::get_singleton()->framebuffer_get_format(p_dst_framebuffer), false, RD::get_singleton()->draw_list_get_current_pass()));
	RD::get_singleton()->draw_list_bind_uniform_set(draw_list, uniform_set_cache->get_cache(shader, 0, u_source_color), 0);
	RD::get_singleton()->draw_list_bind_uniform_set(draw_list, uniform_set_cache->get_cache(shader, 1, u_exposure_texture), 1);
	RD::get_singleton()->draw_list_bind_uniform_set(draw_list, uniform_set_cache->get_cache(shader, 2, u_glow_texture, u_glow_map), 2);
	RD::get_singleton()->draw_list_bind_uniform_set(draw_list, uniform_set_cache->get_cache(shader, 3, u_color_correction_texture, u_stbn_atlas), 3);

	RD::get_singleton()->draw_list_set_push_constant(draw_list, &tonemap.push_constant, sizeof(TonemapPushConstant));
	RD::get_singleton()->draw_list_draw(draw_list, false, 1u, 3u);
	RD::get_singleton()->draw_list_end();
}

uint32_t ToneMapper::_mobile_specialization(const TonemapSettings &p_settings) {
	// Mobile curves after ACES share the AgX fallback when no combined LUT is bound.
	static_assert(RSE::ENV_TONE_MAPPER_LINEAR == 0 && RSE::ENV_TONE_MAPPER_REINHARD == 1 && RSE::ENV_TONE_MAPPER_FILMIC == 2 && RSE::ENV_TONE_MAPPER_ACES == 3 && RSE::ENV_TONE_MAPPER_AGX == 4);
	static_assert(RSE::ENV_GLOW_BLEND_MODE_ADDITIVE == 0 && RSE::ENV_GLOW_BLEND_MODE_SCREEN == 1 && RSE::ENV_GLOW_BLEND_MODE_SOFTLIGHT == 2 && RSE::ENV_GLOW_BLEND_MODE_REPLACE == 3 && RSE::ENV_GLOW_BLEND_MODE_MIX == 4);
	const uint32_t tone_mode = MIN(uint32_t(p_settings.tonemap_mode), uint32_t(RSE::ENV_TONE_MAPPER_AGX));
	const uint32_t glow_mode = p_settings.use_glow ? uint32_t(p_settings.glow_mode) : 0u;
	uint32_t spec_constant = TONEMAP_MOBILE_ADRENO_BUG | (tone_mode << 8) | (glow_mode << 11);
	spec_constant |= p_settings.use_bcs ? TONEMAP_MOBILE_FLAG_USE_BCS : 0;
	spec_constant |= p_settings.use_color_correction ? TONEMAP_MOBILE_FLAG_USE_COLOR_CORRECTION : 0;
	spec_constant |= p_settings.debanding_mode == TonemapSettings::DEBANDING_MODE_8_BIT ? TONEMAP_MOBILE_FLAG_USE_8_BIT_DEBANDING : 0;
	spec_constant |= p_settings.debanding_mode == TonemapSettings::DEBANDING_MODE_10_BIT ? TONEMAP_MOBILE_FLAG_USE_10_BIT_DEBANDING : 0;
	spec_constant |= p_settings.convert_to_srgb ? TONEMAP_MOBILE_FLAG_CONVERT_TO_SRGB : 0;
	const uint32_t lut_interp = p_settings.get_lut_flags() & 3u;
	spec_constant |= lut_interp != 0u ? TONEMAP_MOBILE_FLAG_USE_COMBINED_LUT : 0;
	spec_constant |= lut_interp == 2u ? TONEMAP_MOBILE_FLAG_USE_TETRAHEDRAL_LUT : 0;
	return spec_constant;
}

void ToneMapper::tonemapper_mobile(RID p_source_color, RID p_dst_framebuffer, const TonemapSettings &p_settings) {
	ERR_FAIL_COND_MSG(!using_mobile_version, "Can't use the mobile version of the tonemapper with the clustered renderer.");
	UniformSetCacheRD *uniform_set_cache = UniformSetCacheRD::get_singleton();
	ERR_FAIL_NULL(uniform_set_cache);
	MaterialStorage *material_storage = MaterialStorage::get_singleton();
	ERR_FAIL_NULL(material_storage);

	static_assert(sizeof(TonemapPushConstantMobile) <= 128, "TonemapPushConstantMobile must fit in 128-byte Vulkan push constant limit");
	memset(&tonemap_mobile.push_constant, 0, sizeof(TonemapPushConstantMobile));
	tonemap_mobile.push_constant.local_highlight_contrast = p_settings.local_highlight_contrast;
	tonemap_mobile.push_constant.local_shadow_contrast = p_settings.local_shadow_contrast;
	tonemap_mobile.push_constant.local_detail_strength = p_settings.local_detail_strength;

	tonemap_mobile.push_constant.bcs[0] = p_settings.brightness;
	tonemap_mobile.push_constant.bcs[1] = p_settings.contrast;
	tonemap_mobile.push_constant.bcs[2] = p_settings.saturation;

	tonemap_mobile.push_constant.src_pixel_size[0] = 1.0 / p_settings.texture_size.x;
	tonemap_mobile.push_constant.src_pixel_size[1] = 1.0 / p_settings.texture_size.y;
	tonemap_mobile.push_constant.dest_pixel_size[0] = 1.0 / p_settings.dest_texture_size.x;
	tonemap_mobile.push_constant.dest_pixel_size[1] = 1.0 / p_settings.dest_texture_size.y;
	tonemap_mobile.push_constant.glow_intensity = p_settings.glow_intensity;
	tonemap_mobile.push_constant.glow_map_strength = p_settings.glow_map_strength;

	tonemap_mobile.push_constant.frame_index = uint32_t(RendererCompositorRD::get_singleton()->get_frame_number());
	tonemap_mobile.push_constant.vignette = p_settings.vignette;
	tonemap_mobile.push_constant.sharpen = p_settings.sharpen;
	tonemap_mobile.push_constant.threshold = p_settings.threshold;
	tonemap_mobile.push_constant.knee = p_settings.knee;
	tonemap_mobile.push_constant.cap = p_settings.cap;
	const bool even_glow_x = (p_settings.texture_size.x & 3) == 0 && p_settings.texture_size.x == p_settings.dest_texture_size.x;
	const bool even_glow_y = (p_settings.texture_size.y & 3) == 0 && p_settings.texture_size.y == p_settings.dest_texture_size.y;
	tonemap_mobile.push_constant.optics = uint32_t(p_settings.mean.is_valid()) |
			(uint32_t(p_settings.local_grid[0].is_valid()) << 1) | (uint32_t(p_settings.lens_dirt) << 2) |
			(uint32_t(p_settings.working_acescg) << 3) | (uint32_t(p_settings.force_opaque_alpha) << 4) |
			(uint32_t(p_settings.dof_coc_tex.is_valid()) << 5) | (uint32_t(p_settings.sep_trans_ortho) << 6) |
			(uint32_t(p_settings.sep_trans_upscaled) << 7) | (uint32_t(even_glow_x) << 8) |
			(uint32_t(even_glow_y) << 9) | (uint32_t(p_settings.anamorphic_premultiplied) << 10) |
			(uint32_t(p_settings.anamorphic_folded_into_flare) << 11);
	tonemap_mobile.push_constant.ray_scale[0] = p_settings.ray_scale.x;
	tonemap_mobile.push_constant.ray_scale[1] = p_settings.ray_scale.y;
	tonemap_mobile.push_constant.lut_interpolation = p_settings.get_lut_flags();
	tonemap_mobile.push_constant.exposure = p_settings.histogram_exposure.is_valid() ? 1.0f : p_settings.exposure;
	tonemap_mobile.push_constant.white = p_settings.white;
	tonemap_mobile.push_constant.luminance_multiplier = p_settings.luminance_multiplier;
	tonemap_mobile.push_constant.output_max_value = MAX(p_settings.max_value, 1.0f);

	tonemap_mobile.push_constant.tonemapper_params[0] = p_settings.tonemapper_params[0];
	tonemap_mobile.push_constant.tonemapper_params[1] = p_settings.tonemapper_params[1];
	tonemap_mobile.push_constant.tonemapper_params[2] = p_settings.tonemapper_params[2];
	tonemap_mobile.push_constant.tonemapper_params[3] = p_settings.tonemapper_params[3];

	uint32_t spec_constant = _mobile_specialization(p_settings);
	spec_constant |= p_settings.use_glow ? TONEMAP_MOBILE_FLAG_USE_GLOW : 0;
	spec_constant |= p_settings.glow_map_strength > 0.01 ? TONEMAP_MOBILE_FLAG_USE_GLOW_MAP : 0;
	spec_constant |= p_settings.use_fxaa ? TONEMAP_MOBILE_FLAG_USE_FXAA : 0;
#if defined(ANDROID_ENABLED)
	static thread_local uint32_t measure_count = 0;
	if ((++measure_count % 120U) == 1U) {
		__android_log_print(ANDROID_LOG_INFO, "godot", "ToneFlags aa=%d src=%dx%d dst=%dx%d",
				int(p_settings.use_fxaa), p_settings.texture_size.x, p_settings.texture_size.y,
				p_settings.dest_texture_size.x, p_settings.dest_texture_size.y);
	}
#endif
	spec_constant |= p_settings.sharpen > 0.0f ? TONEMAP_MOBILE_FLAG_USE_RCAS : 0;
	spec_constant |= p_settings.mean.is_valid() ? TONEMAP_MOBILE_FLAG_USE_PHYSICAL_GLOW : 0;
	spec_constant |= p_settings.local_grid[0].is_valid() ? TONEMAP_MOBILE_FLAG_USE_LOCAL_EXPOSURE : 0;
	spec_constant |= p_settings.lens_dirt ? TONEMAP_MOBILE_FLAG_USE_LENS_EFFECTS : 0;
	spec_constant |= (even_glow_x && even_glow_y) ? TONEMAP_MOBILE_FLAG_USE_EVEN_GLOW_EXTENT : 0;

	const bool use_anamorphic = p_settings.anamorphic_ratio > 0.0f || p_settings.anamorphic_premultiplied || p_settings.anamorphic_folded_into_flare;
	const bool use_phys_vignette = p_settings.vignette_physical && p_settings.vignette_tan_half_fov > 0.0f;
	const bool use_distortion = Math::abs(p_settings.lens_distortion) > 1e-6f;
	const uint32_t cinema_flags = (p_settings.chromatic_aberration > 0.0f ? TONEMAP_MOBILE_FLAG_USE_SPECTRAL_CA : 0) |
			(use_anamorphic ? TONEMAP_MOBILE_FLAG_USE_ANAMORPHIC : 0) |
			(p_settings.halation > 0.0f ? TONEMAP_MOBILE_FLAG_USE_HALATION : 0) |
			(p_settings.lens_flare_intensity > 0.0f ? TONEMAP_MOBILE_FLAG_USE_LENS_FLARE : 0) |
			(use_phys_vignette ? TONEMAP_MOBILE_FLAG_USE_PHYS_VIGNETTE : 0) |
			(p_settings.film_grain_intensity > 0.0f ? TONEMAP_MOBILE_FLAG_USE_FILM_GRAIN : 0) |
			(use_distortion ? TONEMAP_MOBILE_FLAG_USE_LENS_DISTORTION : 0);
	spec_constant |= cinema_flags;

	// DRS can leave the source or CoC in a larger allocation. Check the actual
	// sampled extent once per draw before replacing normalized, filtered reads.
	const bool use_coc = p_settings.sharpen > 0.0f && p_settings.dof_coc_tex.is_valid();
	const bool native_source = !p_settings.use_fxaa && !use_distortion && p_settings.texture_size == p_settings.dest_texture_size &&
			RD::get_singleton()->texture_size(p_source_color) == p_settings.dest_texture_size;
	const bool native_coc = native_source && use_coc &&
			(p_settings.sep_trans_internal_size == Size2i() || p_settings.sep_trans_internal_size == p_settings.dest_texture_size) &&
			RD::get_singleton()->texture_size(p_settings.dof_coc_tex) == p_settings.dest_texture_size;
	tonemap_mobile.push_constant.optics |= (uint32_t(native_source) << 12) | (uint32_t(native_coc) << 13) | (uint32_t(p_settings.sanitize_source) << 14);

	const bool use_sep_trans = p_settings.use_sep_trans && p_settings.sep_trans_color.is_valid() && p_settings.sep_trans_modulate.is_valid() && p_settings.sep_trans_depth.is_valid();
	if (use_sep_trans) {
		spec_constant |= TONEMAP_MOBILE_FLAG_USE_SEP_TRANS;
		if (p_settings.sep_trans_upscaled) {
			spec_constant |= TONEMAP_MOBILE_FLAG_USE_SEP_TRANS_UPSCALED;
		}
	}
	if (p_settings.use_glow || cinema_flags != 0 || use_sep_trans || (use_coc && !native_coc)) {
		const float aspect = float(p_settings.texture_size.x) / MAX(float(p_settings.texture_size.y), 1.0f);
		const float r2_corner = 0.25f * (aspect * aspect + 1.0f);
		const float k1 = p_settings.lens_distortion;
		const float zoom = k1 > 0 ? 1.0f + k1 * r2_corner : 1.0f;
		const Vector3 &tint = p_settings.anamorphic_tint;
		const Rect2i &rect = p_settings.sep_trans_rect;
		CinemaOpticsUBOData data{
			{ float(tint.x), float(tint.y), float(tint.z), p_settings.anamorphic_ratio },
			{ p_settings.halation, p_settings.halation_threshold, p_settings.lens_flare_intensity, aspect },
			{ p_settings.chromatic_aberration, k1, zoom, p_settings.vignette_physical ? p_settings.vignette_tan_half_fov : 0.0f },
			{ p_settings.film_grain_intensity, p_settings.film_grain_size_px, p_settings.film_grain_color_amount, p_settings.vignette_physical ? p_settings.vignette_cats_eye : 0.0f },
			{ float(p_settings.sep_trans_internal_size.x), float(p_settings.sep_trans_internal_size.y), p_settings.sep_trans_near_z, p_settings.sep_trans_far_z },
			{ rect.position.x, rect.position.y, rect.get_end().x, rect.get_end().y },
			{}
		};
		RD *rd = RD::get_singleton();
		if (p_settings.use_glow && p_settings.glow_texture.is_valid()) {
			const Size2i size = rd->texture_size(p_settings.glow_texture);
			if (size.x > 0 && size.y > 0) {
				data.glow_size_inv[0] = float(size.x);
				data.glow_size_inv[1] = float(size.y);
				data.glow_size_inv[2] = 1.0f / float(size.x);
				data.glow_size_inv[3] = 1.0f / float(size.y);
			}
		}
		if (!cinema_ubo_valid || memcmp(&cached_cinema_ubo, &data, sizeof(data)) != 0) {
			rd->buffer_update(cinema_ubo, 0, sizeof(data), &data);
			cached_cinema_ubo = data;
			cinema_ubo_valid = true;
		}
	}

	int mode = p_settings.use_1d_color_correction ? TONEMAP_MOBILE_MODE_1D_LUT : TONEMAP_MOBILE_MODE_NORMAL;
#ifdef ANDROID_ENABLED
	if (p_settings.paired_center) {
		mode = p_settings.use_1d_color_correction ? TONEMAP_MOBILE_MODE_PAIR_LUT : TONEMAP_MOBILE_MODE_PAIR;
	}
#endif

	if (p_settings.view_count > 1) {
		// Use USE_MULTIVIEW versions
		mode += 4;
	}

	RID default_sampler = material_storage->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
	RID default_mipmap_sampler = material_storage->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR_WITH_MIPMAPS, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
	RID nearest_sampler = material_storage->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);

	RD::Uniform u_source_color(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0, Vector<RID>({ p_settings.bilinear_filtering ? default_sampler : nearest_sampler, p_source_color }));

	RD::Uniform u_glow_texture;
	u_glow_texture.uniform_type = RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE;
	u_glow_texture.binding = 1;
	u_glow_texture.append_id(default_mipmap_sampler);
	u_glow_texture.append_id(p_settings.glow_texture);

	RD::Uniform u_glow_map;
	u_glow_map.uniform_type = RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE;
	u_glow_map.binding = 2;
	u_glow_map.append_id(default_mipmap_sampler);
	u_glow_map.append_id(p_settings.glow_map);

	RD::Uniform u_color_correction_texture;
	u_color_correction_texture.uniform_type = RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE;
	u_color_correction_texture.binding = 3;
	u_color_correction_texture.append_id(default_sampler);
	u_color_correction_texture.append_id(p_settings.color_correction_texture);

	RID combined = p_settings.combined_lut.is_valid() ? p_settings.combined_lut : TextureStorage::get_singleton()->texture_rd_get_default(TextureStorage::DEFAULT_RD_TEXTURE_3D_WHITE);
	RD::Uniform u_combined(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 11, { default_sampler, combined });
	RID noise = RendererCompositorRD::get_singleton()->get_stbn_texture();
	RID repeat_linear_sampler = material_storage->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR, RSE::CANVAS_ITEM_TEXTURE_REPEAT_ENABLED);
	RD::Uniform u_noise(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 4, { repeat_linear_sampler, noise });

	RID meter = p_settings.histogram_exposure.is_valid() ? p_settings.histogram_exposure : TextureStorage::get_singleton()->texture_rd_get_default(TextureStorage::DEFAULT_RD_TEXTURE_2D_ARRAY_WHITE);
	RD::Uniform u_exposure(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 5, { nearest_sampler, meter });
	RID empty_grid = TextureStorage::get_singleton()->texture_rd_get_default(TextureStorage::DEFAULT_RD_TEXTURE_3D_BLACK);
	RD::Uniform grid0(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 6, { default_sampler, p_settings.local_grid[0].is_valid() ? p_settings.local_grid[0] : empty_grid });
	RD::Uniform grid1(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 7, { default_sampler, p_settings.local_grid[1].is_valid() ? p_settings.local_grid[1] : empty_grid });
	RID black = TextureStorage::get_singleton()->texture_rd_get_default(p_settings.view_count > 1 ? TextureStorage::DEFAULT_RD_TEXTURE_2D_ARRAY_BLACK : TextureStorage::DEFAULT_RD_TEXTURE_BLACK);
	RID white = TextureStorage::get_singleton()->texture_rd_get_default(p_settings.view_count > 1 ? TextureStorage::DEFAULT_RD_TEXTURE_2D_ARRAY_WHITE : TextureStorage::DEFAULT_RD_TEXTURE_WHITE);
	RD::Uniform mean(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 8, { default_sampler, p_settings.mean.is_valid() ? p_settings.mean : p_settings.glow_texture });
	RD::Uniform u_dof_coc(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 9, { default_sampler, p_settings.dof_coc_tex.is_valid() ? p_settings.dof_coc_tex : black });
	RD::Uniform wide(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 10, { default_sampler, p_settings.wide.is_valid() ? p_settings.wide : p_settings.glow_texture });
	RD::Uniform u_cinema_ubo(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 12, cinema_ubo);
	RD::Uniform u_halation(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 13, { default_sampler, p_settings.halation_tex.is_valid() ? p_settings.halation_tex : black });
	RD::Uniform u_anamorphic(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 14, { default_sampler, p_settings.anamorphic_tex.is_valid() ? p_settings.anamorphic_tex : black });
	RD::Uniform u_flare(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 15, { default_sampler, p_settings.lens_flare_tex.is_valid() ? p_settings.lens_flare_tex : black });
	RD::Uniform u_sep_col(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 16, { default_sampler, use_sep_trans ? p_settings.sep_trans_color : black });
	RD::Uniform u_sep_mod(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 17, { default_sampler, use_sep_trans ? p_settings.sep_trans_modulate : white });
	RD::Uniform u_sep_depth(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 18, { nearest_sampler, use_sep_trans ? p_settings.sep_trans_depth : black });
	RID shader = tonemap_mobile.shader.version_get_shader(tonemap_mobile.shader_version, mode);
	ERR_FAIL_COND(shader.is_null());

	RD::DrawListID draw_list = RD::get_singleton()->draw_list_begin(p_dst_framebuffer, RD::DRAW_IGNORE_COLOR_ALL);
	RD::get_singleton()->draw_list_bind_render_pipeline(draw_list, tonemap_mobile.pipelines[mode].get_render_pipeline(RD::INVALID_ID, RD::get_singleton()->framebuffer_get_format(p_dst_framebuffer), false, RD::get_singleton()->draw_list_get_current_pass(), spec_constant));
	RD::get_singleton()->draw_list_bind_uniform_set(draw_list, uniform_set_cache->get_cache(shader, 0, u_source_color, u_glow_texture, u_glow_map, u_color_correction_texture, u_noise, u_exposure, grid0, grid1, mean, u_dof_coc, wide, u_combined, u_cinema_ubo, u_halation, u_anamorphic, u_flare, u_sep_col, u_sep_mod, u_sep_depth), 0);
	RD::get_singleton()->draw_list_set_push_constant(draw_list, &tonemap_mobile.push_constant, sizeof(TonemapPushConstantMobile));
	RD::get_singleton()->draw_list_draw(draw_list, false, 1u, 3u);
	RD::get_singleton()->draw_list_end();
}

void ToneMapper::tonemapper_subpass(RD::DrawListID p_subpass_draw_list, RID p_source_color, RD::FramebufferFormatID p_dst_format_id, const TonemapSettings &p_settings) {
	UniformSetCacheRD *uniform_set_cache = UniformSetCacheRD::get_singleton();
	ERR_FAIL_NULL(uniform_set_cache);
	MaterialStorage *material_storage = MaterialStorage::get_singleton();
	ERR_FAIL_NULL(material_storage);

	ERR_FAIL_COND_MSG(p_settings.use_glow, "Glow is not supported when using subpasses.");

	memset(&tonemap_mobile.push_constant, 0, sizeof(TonemapPushConstantMobile));
	tonemap_mobile.push_constant.local_highlight_contrast = p_settings.local_highlight_contrast;
	tonemap_mobile.push_constant.local_shadow_contrast = p_settings.local_shadow_contrast;
	tonemap_mobile.push_constant.local_detail_strength = p_settings.local_detail_strength;

	tonemap_mobile.push_constant.bcs[0] = p_settings.brightness;
	tonemap_mobile.push_constant.bcs[1] = p_settings.contrast;
	tonemap_mobile.push_constant.bcs[2] = p_settings.saturation;

	tonemap_mobile.push_constant.src_pixel_size[0] = 1.0 / p_settings.texture_size.x;
	tonemap_mobile.push_constant.src_pixel_size[1] = 1.0 / p_settings.texture_size.y;
	const Size2i dest_size = p_settings.dest_texture_size.x > 0 && p_settings.dest_texture_size.y > 0 ? p_settings.dest_texture_size : p_settings.texture_size;
	tonemap_mobile.push_constant.dest_pixel_size[0] = 1.0 / dest_size.x;
	tonemap_mobile.push_constant.dest_pixel_size[1] = 1.0 / dest_size.y;
	tonemap_mobile.push_constant.viewport_origin_x = p_settings.viewport_origin.x;
	tonemap_mobile.push_constant.viewport_origin_y = p_settings.viewport_origin.y;
	tonemap_mobile.push_constant.glow_intensity = p_settings.glow_intensity;
	tonemap_mobile.push_constant.glow_map_strength = p_settings.glow_map_strength;

	tonemap_mobile.push_constant.frame_index = uint32_t(RendererCompositorRD::get_singleton()->get_frame_number());
	tonemap_mobile.push_constant.vignette = p_settings.vignette;
	tonemap_mobile.push_constant.optics = uint32_t(p_settings.working_acescg) << 3;
	tonemap_mobile.push_constant.ray_scale[0] = p_settings.ray_scale.x;
	tonemap_mobile.push_constant.ray_scale[1] = p_settings.ray_scale.y;
	tonemap_mobile.push_constant.lut_interpolation = p_settings.get_lut_flags();
	tonemap_mobile.push_constant.exposure = p_settings.exposure;
	tonemap_mobile.push_constant.white = p_settings.white;
	tonemap_mobile.push_constant.luminance_multiplier = p_settings.luminance_multiplier;
	tonemap_mobile.push_constant.output_max_value = MAX(p_settings.max_value, 1.0f);

	tonemap_mobile.push_constant.tonemapper_params[0] = p_settings.tonemapper_params[0];
	tonemap_mobile.push_constant.tonemapper_params[1] = p_settings.tonemapper_params[1];
	tonemap_mobile.push_constant.tonemapper_params[2] = p_settings.tonemapper_params[2];
	tonemap_mobile.push_constant.tonemapper_params[3] = p_settings.tonemapper_params[3];

	const uint32_t spec_constant = _mobile_specialization(p_settings);

	int mode = p_settings.use_1d_color_correction ? TONEMAP_MOBILE_MODE_SUBPASS_1D_LUT : TONEMAP_MOBILE_MODE_SUBPASS;
	if (p_settings.view_count > 1) {
		// Use USE_MULTIVIEW versions
		mode += 4;
	}

	RID default_sampler = material_storage->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
	RID repeat_linear_sampler = material_storage->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR, RSE::CANVAS_ITEM_TEXTURE_REPEAT_ENABLED);
	RID default_mipmap_sampler = material_storage->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR_WITH_MIPMAPS, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);

	RD::Uniform u_source_color;
	u_source_color.uniform_type = RD::UNIFORM_TYPE_INPUT_ATTACHMENT;
	u_source_color.binding = 0;
	u_source_color.append_id(p_source_color);

	RD::Uniform u_glow_texture;
	u_glow_texture.uniform_type = RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE;
	u_glow_texture.binding = 1;
	u_glow_texture.append_id(default_mipmap_sampler);
	u_glow_texture.append_id(p_settings.glow_texture);

	RD::Uniform u_glow_map;
	u_glow_map.uniform_type = RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE;
	u_glow_map.binding = 2;
	u_glow_map.append_id(default_mipmap_sampler);
	u_glow_map.append_id(p_settings.glow_map);

	RD::Uniform u_color_correction_texture;
	u_color_correction_texture.uniform_type = RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE;
	u_color_correction_texture.binding = 3;
	u_color_correction_texture.append_id(default_sampler);
	u_color_correction_texture.append_id(p_settings.color_correction_texture);

	RID combined = p_settings.combined_lut.is_valid() ? p_settings.combined_lut : TextureStorage::get_singleton()->texture_rd_get_default(TextureStorage::DEFAULT_RD_TEXTURE_3D_WHITE);
	RD::Uniform u_combined(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 11, { default_sampler, combined });
	RID noise = RendererCompositorRD::get_singleton()->get_stbn_texture();
	RD::Uniform u_noise(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 4, { repeat_linear_sampler, noise });
	RID shader = tonemap_mobile.shader.version_get_shader(tonemap_mobile.shader_version, mode);
	ERR_FAIL_COND(shader.is_null());

	RD::get_singleton()->draw_list_bind_render_pipeline(p_subpass_draw_list, tonemap_mobile.pipelines[mode].get_render_pipeline(RD::INVALID_ID, p_dst_format_id, false, RD::get_singleton()->draw_list_get_current_pass(), spec_constant));
	RD::Uniform u_cinema_ubo(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 12, cinema_ubo);
	RD::get_singleton()->draw_list_bind_uniform_set(p_subpass_draw_list, uniform_set_cache->get_cache(shader, 0, u_source_color, u_glow_texture, u_glow_map, u_color_correction_texture, u_noise, u_combined, u_cinema_ubo), 0);
	RD::get_singleton()->draw_list_set_push_constant(p_subpass_draw_list, &tonemap_mobile.push_constant, sizeof(TonemapPushConstantMobile));
	RD::get_singleton()->draw_list_draw(p_subpass_draw_list, false, 1u, 3u);
}
