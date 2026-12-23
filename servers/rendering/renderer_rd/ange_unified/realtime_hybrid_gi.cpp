/**************************************************************************/
/*  realtime_hybrid_gi.cpp                                                */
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

#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_data_rd.h"
/**************************************************************************/
/*  realtime_hybrid_gi.cpp                                                */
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

#include "realtime_hybrid_gi.h"

#include "core/object/callable_mp.h"
#include "servers/rendering/renderer_rd/ange_unified/water_render_contract.h"
#include "servers/rendering/renderer_rd/effects/exposure_histogram.h"
#include "servers/rendering/renderer_rd/framebuffer_cache_rd.h"
#include "servers/rendering/renderer_rd/renderer_scene_render_rd.h"
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"
#include "servers/rendering/rendering_device.h"
#include "servers/rendering/rendering_server_globals.h" // IWYU pragma: keep. RENDER_TIMESTAMP macro uses RSG.

#include <cstring>

namespace RendererSceneRenderImplementation {

namespace {

struct alignas(16) GiUpdateParamsCPU {
	float rsm_world_to_uv[16];
	float rsm_uv_to_world[16];
	float prev_view_proj[16];
	float prev_inv_view_proj[16];
	float cascade_origin_step[3][4];
	float prev_cascade_origin_inv_step[3][4];
	float sun_dir_and_rsm_valid[4];
	float sun_color_and_hysteresis[4];
	float sky_top_and_prev_valid[4];
	float sky_ground[4];
	int32_t slice_update_range[4];
	float prev_depth_uv_scale[2];
	float color_uv_offset[2];
	float cloud_params[4], cloud_origin[4];
};

static_assert(sizeof(GiUpdateParamsCPU) == 480);

struct alignas(16) ScreenGiParamsCPU {
	float proj[16];
	float inv_proj[16];
	float camera_to_world[16];
	float view_to_history_clip[16];
	float history_depth_row[4];
	float history_uv[4];
	float radius;
	float feedback_gain;
	float luminance_multiplier;
	int32_t max_lod;
	float resolved_uv_offset[2];
	int32_t history_valid;
	int32_t slice_count;
	int32_t step_count;
	int32_t use_bent;
	int32_t use_spatial_filter;
	int32_t camera_stationary;
	float uv_to_view_sb[4];
	float mip_sb[5][4];
	int32_t mip_size_hi[5][4];
};

static_assert(sizeof(ScreenGiParamsCPU) == 512);

static void copy_depth_row(const Projection &p_view, float *r_dst) {
	for (int i = 0; i < 4; i++) {
		r_dst[i] = -p_view.columns[i][2];
	}
}

static void copy_proj(const Projection &p_src, float *r_dst) {
	for (int i = 0; i < 4; i++) {
		for (int j = 0; j < 4; j++) {
			r_dst[i * 4 + j] = p_src.columns[i][j];
		}
	}
}

} // namespace

void RealtimeHybridGI::ProbeComparison::receive(const PackedByteArray &p_bytes, const Ref<ProbeComparison> &p_result) {
	if (p_result.is_valid() && p_bytes.size() == sizeof(uint32_t)) {
		uint32_t changed;
		memcpy(&changed, p_bytes.ptr(), sizeof(changed));
		p_result->equal = changed == 0;
	}
}

void RealtimeHybridGI::initialize() {
	if (initialized) {
		return;
	}
	RD *rd = RD::get_singleton();

	// Keep startup zero-compile: allocate only tiny neutral fallback textures,
	// samplers, and hardware capability probes. All 3D textures, RSM targets,
	// GI/water shaders, and pipelines are created lazily on first actual use.
	{
		RD::TextureFormat tf;
		tf.format = RD::DATA_FORMAT_R16G16B16A16_SFLOAT;
		tf.width = 2;
		tf.height = 2;
		tf.mipmaps = 1;
		tf.usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT;
		Vector<uint8_t> bytes;
		bytes.resize(2 * 2 * 8);
		uint16_t *h = reinterpret_cast<uint16_t *>(bytes.ptrw());
		const uint16_t one_h = Math::make_half_float(1.0f);
		for (int i = 0; i < 4; i++) {
			h[i * 4 + 0] = 0;
			h[i * 4 + 1] = 0;
			h[i * 4 + 2] = 0;
			h[i * 4 + 3] = one_h;
		}
		Vector<Vector<uint8_t>> init_d;
		init_d.push_back(bytes);
		fallback_white_2d = rd->texture_create(tf, RD::TextureView(), init_d);
		tf.width = 1;
		tf.height = 1;
		// Neutral exposure divisor for the GI pyramid/probe passes, matching the exposure
		// ring's initial Color(1, 1, 0, 1). Cannot reuse fallback_white_2d: its R=0 hits the
		// shaders' 1e-6 divisor clamp and scales indirect radiance by ~1e6.
		Vector<uint8_t> exposure_bytes;
		exposure_bytes.resize(8);
		uint16_t *e = reinterpret_cast<uint16_t *>(exposure_bytes.ptrw());
		e[0] = one_h;
		e[1] = one_h;
		e[2] = 0;
		e[3] = one_h;
		fallback_exposure_2d = rd->texture_create(tf, RD::TextureView(), { exposure_bytes });
		tf.format = RD::DATA_FORMAT_R8G8B8A8_UNORM;
		fallback_bent = rd->texture_create(tf, RD::TextureView(), { Vector<uint8_t>({ 128, 255, 128, 255 }) });
	}

	use_packed_radiance = rd->texture_is_format_supported_for_usage(RD::DATA_FORMAT_B10G11R11_UFLOAT_PACK32,
			RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT);
	use_packed_sigma = rd->texture_is_format_supported_for_usage(RD::DATA_FORMAT_B10G11R11_UFLOAT_PACK32,
			RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT);
	rt_supported = rd->has_feature(RD::SUPPORTS_RAY_QUERY);
	guide_supported = rd->texture_is_format_supported_for_usage(RD::DATA_FORMAT_R32G32_UINT,
			RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT);
	guide_storage_supported = rd->texture_is_format_supported_for_usage(RD::DATA_FORMAT_R32G32_UINT,
			RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_STORAGE_BIT);

	RD::SamplerState ss_lin;
	ss_lin.mag_filter = RD::SAMPLER_FILTER_LINEAR;
	ss_lin.min_filter = RD::SAMPLER_FILTER_LINEAR;
	linear_sampler = rd->sampler_create(ss_lin);
	ss_lin.mip_filter = RD::SAMPLER_FILTER_LINEAR;
	water_mip_sampler = rd->sampler_create(ss_lin);
	ss_lin.repeat_u = ss_lin.repeat_v = RD::SAMPLER_REPEAT_MODE_REPEAT;
	water_repeat_sampler = rd->sampler_create(ss_lin);

	RD::SamplerState ss_near;
	ss_near.mag_filter = RD::SAMPLER_FILTER_NEAREST;
	ss_near.min_filter = RD::SAMPLER_FILTER_NEAREST;
	nearest_sampler = rd->sampler_create(ss_near);

	initialized = true;
}

void RealtimeHybridGI::ensure_screen_params_ubo() {
	if (screen_params_ubo.is_null()) {
		screen_params_ubo = RD::get_singleton()->uniform_buffer_create(sizeof(ScreenGiParamsCPU));
	}
}

void RealtimeHybridGI::ensure_rsm_targets() {
	if (rsm_framebuffer.is_valid()) {
		return;
	}
	RD *rd = RD::get_singleton();
	RD::TextureFormat tf_c;
	tf_c.format = RD::DATA_FORMAT_R8G8B8A8_UNORM;
	tf_c.width = ANGE_GI_RSM_RES;
	tf_c.height = ANGE_GI_RSM_RES;
	tf_c.mipmaps = 1;
	tf_c.usage_bits = RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT;
	rsm_flux_tex = rd->texture_create(tf_c, RD::TextureView());
	rsm_normal_tex = rd->texture_create(tf_c, RD::TextureView());

	RD::TextureFormat tf_d;
	tf_d.format = rd->texture_is_format_supported_for_usage(RD::DATA_FORMAT_D16_UNORM, RD::TEXTURE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT)
			? RD::DATA_FORMAT_D16_UNORM
			: RD::DATA_FORMAT_D32_SFLOAT;
	tf_d.width = ANGE_GI_RSM_RES;
	tf_d.height = ANGE_GI_RSM_RES;
	tf_d.mipmaps = 1;
	tf_d.usage_bits = RD::TEXTURE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT;
	rsm_depth_tex = rd->texture_create(tf_d, RD::TextureView());

	Vector<RID> rsm_att;
	rsm_att.push_back(rsm_flux_tex);
	rsm_att.push_back(rsm_normal_tex);
	rsm_att.push_back(rsm_depth_tex);
	rsm_framebuffer = rd->framebuffer_create(rsm_att);
}

void RealtimeHybridGI::ensure_world_probes() {
	if (probe_pipeline.is_valid()) {
		return;
	}
	ensure_rsm_targets();
	RD *rd = RD::get_singleton();

	// 3D Toroidal World Radiance Clipmap textures (32 x 16 x 96).
	if (irradiance_l0_ping[0].is_null()) {
		RD::TextureFormat tf_l0;
		tf_l0.format = RD::DATA_FORMAT_R16G16B16A16_SFLOAT;
		tf_l0.width = ANGE_GI_DIM_X;
		tf_l0.height = ANGE_GI_DIM_Y;
		tf_l0.depth = ANGE_GI_TOTAL_Z;
		tf_l0.texture_type = RD::TEXTURE_TYPE_3D;
		tf_l0.mipmaps = 1;
		tf_l0.usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_CAN_UPDATE_BIT;

		Vector<uint8_t> zero_l0;
		zero_l0.resize(ANGE_GI_DIM_X * ANGE_GI_DIM_Y * ANGE_GI_TOTAL_Z * 8);
		memset(zero_l0.ptrw(), 0, zero_l0.size());
		Vector<Vector<uint8_t>> init_l0;
		init_l0.push_back(zero_l0);

		irradiance_l0_ping[0] = rd->texture_create(tf_l0, RD::TextureView(), init_l0);
		irradiance_l0_ping[1] = rd->texture_create(tf_l0, RD::TextureView(), init_l0);

		RD::TextureFormat tf_l1 = tf_l0;
		tf_l1.format = RD::DATA_FORMAT_R8G8B8A8_SNORM;
		Vector<uint8_t> zero_l1;
		zero_l1.resize(ANGE_GI_DIM_X * ANGE_GI_DIM_Y * ANGE_GI_TOTAL_Z * 4);
		memset(zero_l1.ptrw(), 0, zero_l1.size());
		Vector<Vector<uint8_t>> init_l1;
		init_l1.push_back(zero_l1);
		direction_l1_tex = rd->texture_create(tf_l1, RD::TextureView(), init_l1);
	}

	if (!probe_shader_initialized) {
		Vector<ShaderRD::VariantDefine> probe_variants;
		probe_variants.push_back(ShaderRD::VariantDefine(0, "", true));
		probe_variants.push_back(ShaderRD::VariantDefine(1, "#define CHECK_CONVERGENCE\n", false));
		probe_shader.initialize(probe_variants);
		probe_shader_initialized = true;
	}
	if (probe_shader_version.is_null()) {
		probe_shader_version = probe_shader.version_create();
	}
	probe_pipeline = rd->compute_pipeline_create(probe_shader.version_get_shader(probe_shader_version, 0));
	if (probe_params_ubo.is_null()) {
		probe_params_ubo = rd->uniform_buffer_create(sizeof(GiUpdateParamsCPU));
	}
}

void RealtimeHybridGI::ensure_convergence_pipeline() {
	if (convergence_pipeline.is_valid()) {
		return;
	}
	ensure_world_probes();
	RD *rd = RD::get_singleton();
	if (!probe_shader.is_group_enabled(1)) {
		probe_shader.enable_group(1);
	}
	convergence_pipeline = rd->compute_pipeline_create(probe_shader.version_get_shader(probe_shader_version, 1));
	if (convergence_buffer.is_null()) {
		convergence_buffer = rd->storage_buffer_create(sizeof(uint32_t));
	}
}

RID RealtimeHybridGI::ensure_pyramid_shader(int p_mode) {
	if (!pyramid_shader_initialized) {
		RD *rd = RD::get_singleton();
		const String fp16_def = rd->has_feature(RD::SUPPORTS_HALF_FLOAT) ? "#define EXPLICIT_FP16\n" : "";
		const String pyramid_base_def = fp16_def + (use_packed_radiance ? "#define RADIANCE_FORMAT r11f_g11f_b10f\n" : "#define RADIANCE_FORMAT rgba16f\n");
		static const char *kModes[7] = {
			"",
			"#define DEPTH_ONLY\n",
			"#define FUSED_2MIP\n",
			"#define DEPTH_ONLY\n#define FUSED_2MIP\n",
			"#define LINEAR_RADIANCE\n",
			"#define LINEAR_RADIANCE\n#define FUSED_2MIP\n",
			"#define LINEAR_RADIANCE\n#define FUSED_GUIDE\n",
		};
		Vector<ShaderRD::VariantDefine> pyramid_variants;
		pyramid_variants.resize(7);
		for (int i = 0; i < 7; ++i) {
			pyramid_variants.write[i] = ShaderRD::VariantDefine(i, kModes[i], false);
		}
		pyramid_shader.initialize(pyramid_variants, pyramid_base_def);
		pyramid_shader_initialized = true;
	}
	if (pyramid_version.is_null()) {
		pyramid_version = pyramid_shader.version_create();
	}
	if (!pyramid_shader.is_group_enabled(p_mode)) {
		pyramid_shader.enable_group(p_mode);
	}
	return pyramid_shader.version_get_shader(pyramid_version, p_mode);
}

RID RealtimeHybridGI::ensure_pyramid_pipeline(bool p_first_mip, int p_mode) {
	const int slot = p_first_mip ? 1 : 0;
	if (pyramid_pipeline[slot][p_mode].is_valid()) {
		return pyramid_pipeline[slot][p_mode];
	}
	const RID sh = ensure_pyramid_shader(p_mode);
	RD *rd = RD::get_singleton();
	if (p_first_mip) {
		RD::PipelineSpecializationConstant first;
		first.type = RD::PIPELINE_SPECIALIZATION_CONSTANT_TYPE_BOOL;
		first.constant_id = 0;
		first.bool_value = true;
		pyramid_pipeline[slot][p_mode] = rd->compute_pipeline_create(sh, { first });
	} else {
		pyramid_pipeline[slot][p_mode] = rd->compute_pipeline_create(sh);
	}
	return pyramid_pipeline[slot][p_mode];
}

RID RealtimeHybridGI::ensure_guide_shader() {
	if (!guide_shader_initialized) {
		guide_shader.initialize({ "" });
		guide_shader_initialized = true;
	}
	if (guide_version.is_null()) {
		guide_version = guide_shader.version_create();
		guide_pipeline.setup(guide_shader.version_get_shader(guide_version, 0), RD::RENDER_PRIMITIVE_TRIANGLES, {}, {}, {}, RD::PipelineColorBlendState::create_disabled(1), 0);
	}
	return guide_shader.version_get_shader(guide_version, 0);
}

RID RealtimeHybridGI::ensure_screen_shader(ScreenVariant p_variant) {
	if (!screen_shader_initialized) {
		RD *rd = RD::get_singleton();
		const String fp16_def = rd->has_feature(RD::SUPPORTS_HALF_FLOAT) ? "#define EXPLICIT_FP16\n" : "";
		Vector<ShaderRD::VariantDefine> screen_variants;
		screen_variants.push_back(ShaderRD::VariantDefine(SCREEN_FULL, "", false));
		screen_variants.push_back(ShaderRD::VariantDefine(SCREEN_AO_ONLY, "#define AO_ONLY\n", false));
		screen_variants.push_back(ShaderRD::VariantDefine(SCREEN_WITH_GUIDE, "#define USE_DEPTH_GUIDE\n", false));
		screen_shader.initialize(screen_variants, fp16_def);
		screen_shader_initialized = true;
	}
	if (screen_shader_version.is_null()) {
		screen_shader_version = screen_shader.version_create();
	}
	if (!screen_shader.is_group_enabled(p_variant)) {
		screen_shader.enable_group(p_variant);
	}
	const RID sh = screen_shader.version_get_shader(screen_shader_version, p_variant);
	if (!screen_pipeline_ready[p_variant]) {
		RD::PipelineColorBlendState blend = RD::PipelineColorBlendState::create_disabled(p_variant == SCREEN_AO_ONLY ? 1 : 2);
		screen_pipeline[p_variant].setup(sh, RD::RENDER_PRIMITIVE_TRIANGLES, {}, {}, {}, blend, 0);
		screen_pipeline_ready[p_variant] = true;
	}
	return sh;
}

RID RealtimeHybridGI::ensure_denoise_shader(DenoiseVariant p_variant) {
	if (!denoise_shader_initialized) {
		RD *rd = RD::get_singleton();
		const String fp16_def = rd->has_feature(RD::SUPPORTS_HALF_FLOAT) ? "#define EXPLICIT_FP16\n" : "";
		Vector<ShaderRD::VariantDefine> denoise_variants;
		denoise_variants.push_back(ShaderRD::VariantDefine(DENOISE_P1_DEPTH, "#define PASS1\n", false));
		denoise_variants.push_back(ShaderRD::VariantDefine(DENOISE_P1_GUIDE, "#define PASS1\n#define USE_DEPTH_GUIDE\n", false));
		denoise_variants.push_back(ShaderRD::VariantDefine(DENOISE_P2_DEPTH, "#define PASS2\n", false));
		denoise_variants.push_back(ShaderRD::VariantDefine(DENOISE_P2_GUIDE, "#define PASS2\n#define USE_DEPTH_GUIDE\n", false));
		denoise_variants.push_back(ShaderRD::VariantDefine(DENOISE_AO_ONLY, "#define AO_ONLY\n", false));
		denoise_shader.initialize(denoise_variants, fp16_def);
		denoise_shader_initialized = true;
	}
	if (denoise_version.is_null()) {
		denoise_version = denoise_shader.version_create();
	}
	if (!denoise_shader.is_group_enabled(p_variant)) {
		denoise_shader.enable_group(p_variant);
	}
	const RID sh = denoise_shader.version_get_shader(denoise_version, p_variant);
	if (!denoise_pipeline_ready[p_variant]) {
		const int mrt_count = (p_variant == DENOISE_AO_ONLY) ? 1 : ((p_variant == DENOISE_P1_DEPTH || p_variant == DENOISE_P1_GUIDE) ? 3 : 2);
		denoise_pipeline[p_variant].setup(sh, RD::RENDER_PRIMITIVE_TRIANGLES, {}, {}, {}, RD::PipelineColorBlendState::create_disabled(mrt_count), 0);
		denoise_pipeline_ready[p_variant] = true;
	}
	return sh;
}

RID RealtimeHybridGI::ensure_water_ppr_shader(int p_variant) {
	if (!ppr_shader_initialized) {
		Vector<ShaderRD::VariantDefine> ppr_variants;
		ppr_variants.push_back(ShaderRD::VariantDefine(0, "", false));
		ppr_variants.push_back(ShaderRD::VariantDefine(1, "#define RESOLVE\n", false));
		ppr_variants.push_back(ShaderRD::VariantDefine(2, "#define RESOLVE\n#define LIMIT_LAYERS\n", false));
		ppr_shader.initialize(ppr_variants);
		ppr_shader_initialized = true;
	}
	if (ppr_version.is_null()) {
		ppr_version = ppr_shader.version_create();
	}
	if (!ppr_shader.is_group_enabled(p_variant)) {
		ppr_shader.enable_group(p_variant);
	}
	const RID sh = ppr_shader.version_get_shader(ppr_version, p_variant);
	if (ppr_pipeline[p_variant].is_null() && sh.is_valid()) {
		ppr_pipeline[p_variant] = RD::get_singleton()->compute_pipeline_create(sh);
	}
	return sh;
}

void RealtimeHybridGI::ensure_water_reflect(bool p_need_rt) {
	RD *rd = RD::get_singleton();
	if (!water_reflect_denoise_shader_initialized) {
		water_reflect_denoise_shader.initialize({ "" });
		water_reflect_denoise_shader_initialized = true;
	}
	if (water_reflect_denoise_version.is_null()) {
		water_reflect_denoise_version = water_reflect_denoise_shader.version_create();
		water_reflect_denoise_pipeline = rd->compute_pipeline_create(water_reflect_denoise_shader.version_get_shader(water_reflect_denoise_version, 0));
	}
	if (!water_reflect_trace_shader_initialized) {
		Vector<ShaderRD::VariantDefine> trace_variants;
		trace_variants.push_back(ShaderRD::VariantDefine(0, "", false));
		trace_variants.push_back(ShaderRD::VariantDefine(1, "\n#define WATER_RAY_QUERY\n", false));
		water_reflect_trace_shader.initialize(trace_variants,
				RendererSceneRenderRD::get_singleton()->is_using_radiance_octmap_array() ? "#define USE_RADIANCE_OCTMAP_ARRAY\n" : "", {}, { ShaderRD::DynamicBuffer::encode(0, 15) });
		water_reflect_trace_shader.set_variant_enabled(1, rt_supported);
		water_reflect_trace_shader_initialized = true;
	}
	if (water_reflect_trace_version.is_null()) {
		water_reflect_trace_version = water_reflect_trace_shader.version_create();
	}
	if (p_need_rt && rt_supported) {
		if (water_reflect_trace_rt_pipeline.is_null()) {
			if (!water_reflect_trace_shader.is_group_enabled(1)) {
				water_reflect_trace_shader.enable_group(1);
			}
			RID sh = water_reflect_trace_shader.version_get_shader(water_reflect_trace_version, 1);
			if (sh.is_valid()) {
				water_reflect_trace_rt_pipeline = rd->compute_pipeline_create(sh);
			}
			if (water_reflect_trace_rt_pipeline.is_null()) {
				WARN_PRINT_ONCE("Water ray query pipeline unavailable. Using Hi-Z and world voxels.");
				rt_supported = false;
				// ShaderRD invalidates the version's variant storage if any group fails to compile.
				water_reflect_trace_shader.version_free(water_reflect_trace_version);
				water_reflect_trace_pipeline = RID();
				water_reflect_trace_shader.set_variant_enabled(1, false);
				water_reflect_trace_version = water_reflect_trace_shader.version_create();
			}
		}
		if (water_reflect_trace_rt_pipeline.is_valid()) {
			return;
		}
	}
	if (water_reflect_trace_pipeline.is_null()) {
		if (!water_reflect_trace_shader.is_group_enabled(0)) {
			water_reflect_trace_shader.enable_group(0);
		}
		water_reflect_trace_pipeline = rd->compute_pipeline_create(water_reflect_trace_shader.version_get_shader(water_reflect_trace_version, 0));
	}
}

void RealtimeHybridGI::ensure_water_caustics() {
	if (water_caustics_version.is_valid()) {
		return;
	}
	RD *rd = RD::get_singleton();
	if (!water_caustics_shader_initialized) {
		water_caustics_shader.initialize({ "", "#define CAUSTIC_DOWNSAMPLE\n" });
		water_caustics_shader_initialized = true;
	}
	water_caustics_version = water_caustics_shader.version_create();
	water_caustics_pipeline = rd->compute_pipeline_create(water_caustics_shader.version_get_shader(water_caustics_version, 0));
	water_caustics_mip_pipeline = rd->compute_pipeline_create(water_caustics_shader.version_get_shader(water_caustics_version, 1));
}

void RealtimeHybridGI::ensure_water_shafts() {
	if (water_underwater_godrays_version.is_valid()) {
		return;
	}
	RD *rd = RD::get_singleton();
	if (!water_shafts_shaders_initialized) {
		water_underwater_godrays_shader.initialize({ "" });
		water_shafts_denoise_shader.initialize({ "" });
		water_shafts_shaders_initialized = true;
	}
	water_underwater_godrays_version = water_underwater_godrays_shader.version_create();
	water_underwater_godrays_pipeline = rd->compute_pipeline_create(water_underwater_godrays_shader.version_get_shader(water_underwater_godrays_version, 0));
	water_shafts_denoise_version = water_shafts_denoise_shader.version_create();
	water_shafts_denoise_pipeline = rd->compute_pipeline_create(water_shafts_denoise_shader.version_get_shader(water_shafts_denoise_version, 0));
}

RID RealtimeHybridGI::get_irradiance_l0_texture() const {
	if (irradiance_l0_ping[current_ping].is_valid()) {
		return irradiance_l0_ping[current_ping];
	}
	return RendererRD::TextureStorage::get_singleton()->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_3D_BLACK);
}

RID RealtimeHybridGI::get_direction_l1_texture() const {
	if (direction_l1_tex.is_valid()) {
		return direction_l1_tex;
	}
	return RendererRD::TextureStorage::get_singleton()->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_3D_BLACK);
}

void RealtimeHybridGI::free() {
	if (!initialized) {
		return;
	}
	RD *rd = RD::get_singleton();
	for (int i = 0; i < SCREEN_VARIANT_COUNT; i++) {
		screen_pipeline[i].clear();
		screen_pipeline_ready[i] = false;
	}
	for (int i = 0; i < DENOISE_VARIANT_COUNT; i++) {
		denoise_pipeline[i].clear();
		denoise_pipeline_ready[i] = false;
	}
	guide_pipeline.clear();
	for (RID id : { irradiance_l0_ping[0], irradiance_l0_ping[1], direction_l1_tex, rsm_flux_tex, rsm_normal_tex, rsm_depth_tex, fallback_white_2d, fallback_exposure_2d, fallback_bent, probe_pipeline, convergence_pipeline, convergence_buffer, probe_params_ubo, screen_params_ubo, linear_sampler, nearest_sampler, water_mip_sampler, water_repeat_sampler }) {
		if (id.is_valid()) {
			rd->free_rid(id);
		}
	}
	probe_pipeline = RID();
	convergence_pipeline = RID();
	convergence_buffer = RID();
	probe_params_ubo = RID();
	screen_params_ubo = RID();
	if (guide_version.is_valid()) {
		guide_shader.version_free(guide_version);
		guide_version = RID();
	}
	guide_supported = false;
	if (ppr_bounds.is_valid()) {
		rd->free_rid(ppr_bounds);
		ppr_bounds = RID();
		ppr_bounds_capacity = 0;
	}
	if (ppr_version.is_valid()) {
		ppr_shader.version_free(ppr_version); // Owns its dependent compute pipelines.
		ppr_version = RID();
	}
	for (int i = 0; i < 3; ++i) {
		ppr_pipeline[i] = RID();
	}
	if (water_reflect_trace_version.is_valid()) {
		water_reflect_trace_shader.version_free(water_reflect_trace_version);
		water_reflect_trace_version = RID();
	}
	water_reflect_trace_pipeline = RID();
	water_reflect_trace_rt_pipeline = RID();
	rt_supported = false;
	if (water_reflect_denoise_version.is_valid()) {
		water_reflect_denoise_shader.version_free(water_reflect_denoise_version);
		water_reflect_denoise_version = RID();
	}
	water_reflect_denoise_pipeline = RID();
	// Version owns both pipelines. Per-viewport caustic views belong to RenderSceneBuffersRD.
	if (water_caustics_version.is_valid()) {
		water_caustics_shader.version_free(water_caustics_version);
		water_caustics_version = RID();
	}
	water_caustics_pipeline = RID();
	water_caustics_mip_pipeline = RID();
	if (near_version.is_valid()) {
		near_shader.version_free(near_version);
		rd->free_rid(near_buffer);
		near_version = near_pipeline = near_buffer = RID();
	}
	if (water_underwater_godrays_version.is_valid()) {
		water_underwater_godrays_shader.version_free(water_underwater_godrays_version);
		water_underwater_godrays_version = RID();
	}
	water_underwater_godrays_pipeline = RID();
	if (water_shafts_denoise_version.is_valid()) {
		water_shafts_denoise_shader.version_free(water_shafts_denoise_version);
		water_shafts_denoise_version = RID();
	}
	water_shafts_denoise_pipeline = RID();
	if (pyramid_version.is_valid()) {
		pyramid_shader.version_free(pyramid_version); // Frees both sets of dependent pipelines.
		pyramid_version = RID();
	}
	for (int s = 0; s < 2; ++s) {
		for (int m = 0; m < 7; ++m) {
			pyramid_pipeline[s][m] = RID();
		}
	}
	if (denoise_version.is_valid()) {
		denoise_shader.version_free(denoise_version);
		denoise_version = RID();
	}
	if (fog_version.is_valid()) {
		rd->free_rid(fog_pipeline);
		fog_shader.version_free(fog_version);
		fog_version = RID();
		fog_pipeline = RID();
	}
	if (probe_shader_version.is_valid()) {
		probe_shader.version_free(probe_shader_version);
		probe_shader_version = RID();
	}
	if (screen_shader_version.is_valid()) {
		screen_shader.version_free(screen_shader_version);
		screen_shader_version = RID();
	}
	irradiance_l0_ping[0] = RID();
	irradiance_l0_ping[1] = RID();
	direction_l1_tex = RID();
	rsm_flux_tex = RID();
	rsm_normal_tex = RID();
	rsm_depth_tex = RID();
	rsm_framebuffer = RID();
	fallback_white_2d = RID();
	fallback_exposure_2d = RID();
	fallback_bent = RID();
	linear_sampler = RID();
	nearest_sampler = RID();
	water_mip_sampler = RID();
	water_repeat_sampler = RID();
	for (int d = 0; d < 2; d++) {
		probe_uset_next[d] = 0;
		for (int w = 0; w < 2; w++) {
			probe_uset_cache[d][w] = ProbeUsetEntry();
		}
	}
	comparison.unref();
	steady_frames = 0;
	history_valid = false;
	rsm_valid = false;
	initialized = false;
}

bool RealtimeHybridGI::should_refresh_rsm(const Vector3 &p_cam_origin, const Vector3 &p_sun_dir, uint64_t p_frame) const {
	if (!rsm_valid) {
		return true;
	}
	if (p_cam_origin.distance_squared_to(last_rsm_center) > 64.0f) {
		return true;
	}
	if (p_sun_dir.normalized().dot(last_rsm_sun_dir) < 0.9992f) {
		return true;
	}
	// Low-cost periodic refresh only when scene/lighting/material state changed.
	return last_rsm_epoch != RendererUtilities::get_rsm_mutation_epoch() && (p_frame & 7u) == 0u;
}

void RealtimeHybridGI::prepare_rsm_view(const Vector3 &p_cam_origin, const Vector3 &p_sun_dir, Projection &r_proj, Transform3D &r_xform) {
	ensure_rsm_targets();
	const Vector3 z_axis = p_sun_dir.normalized();
	const Vector3 ref_up = (std::abs(z_axis.y) > 0.98f) ? Vector3(0.0f, 0.0f, 1.0f) : Vector3(0.0f, 1.0f, 0.0f);
	const Vector3 x_axis = ref_up.cross(z_axis).normalized();
	const Vector3 y_axis = z_axis.cross(x_axis).normalized();
	const Basis sun_basis(x_axis, y_axis, z_axis);

	// Snap to 4m grid over a 128m x 128m local GI domain covering both Cascade 0 (32m) and Cascade 1 (128m).
	const Vector3 snapped(
			Math::floor(p_cam_origin.x * 0.25f + 0.5f) * 4.0f,
			Math::floor(p_cam_origin.y * 0.25f + 0.5f) * 4.0f,
			Math::floor(p_cam_origin.z * 0.25f + 0.5f) * 4.0f);
	constexpr float RSM_SPAN = 128.0f;
	constexpr float RSM_DEPTH = 256.0f;
	r_xform = Transform3D(sun_basis, snapped + z_axis * (RSM_DEPTH * 0.5f));

	Projection ortho;
	ortho.set_orthogonal(-RSM_SPAN * 0.5f, RSM_SPAN * 0.5f, -RSM_SPAN * 0.5f, RSM_SPAN * 0.5f, 0.0f, RSM_DEPTH);
	r_proj = ortho;
}

void RealtimeHybridGI::mark_rsm_rendered(const Vector3 &p_cam_origin, const Vector3 &p_sun_dir, const Projection &p_proj, const Transform3D &p_xform) {
	Projection flip_bias;
	flip_bias.set_light_bias();
	Projection depth_corr_uv;
	depth_corr_uv.set_depth_correction(false, true, false);
	Projection depth_corr_clip;
	depth_corr_clip.set_depth_correction(false, true, true);
	const Projection inv_xform(p_xform.affine_inverse());
	last_rsm_world_to_uv = flip_bias * depth_corr_uv * p_proj * inv_xform;
	last_rsm_uv_to_world = (depth_corr_clip * p_proj * inv_xform).inverse();
	last_rsm_center = p_cam_origin;
	last_rsm_sun_dir = p_sun_dir.normalized();
	last_rsm_epoch = RendererUtilities::get_rsm_mutation_epoch();
	rsm_generation++;
	rsm_valid = true;
}

void RealtimeHybridGI::prepare_pyramid(Ref<RenderSceneBuffersRD> p_rb, ScreenGIHistory &r_screen_history,
		const RendererEnvironmentStorage::UnifiedLighting &p_quality, bool radiance, bool water) {
	const StringName ctx = SNAME("ange_unified_gi");
	RD *rd = RD::get_singleton();
	const bool screen_trace = p_quality.screen_ao || p_quality.screen_bounce || p_quality.screen_bent_normal;
	const bool filter = p_quality.spatial_filter || p_quality.temporal_filter;
	const bool ao_only = p_quality.screen_ao && !p_quality.screen_bounce && !p_quality.screen_bent_normal;
	const Size2i size = p_rb->get_internal_size();
	const Size2i half(MAX(1, size.x / 2), MAX(1, size.y / 2));
	const int chain = Image::get_image_required_mipmaps(half.x, half.y, Image::FORMAT_RF) + 1;
	const int levels = water ? chain : screen_trace ? MIN(5, chain)
													: 1;
	const bool use_guide = p_quality.screen_bounce && filter && guide_supported;
	const bool need_denoise_mid = screen_trace && filter && !ao_only && p_quality.spatial_filter;
	ScreenGIHistory::CachedResources &rc = r_screen_history.cache;
	const bool cache_valid = rc.populated && rc.half_size == half && rc.levels == levels && rc.water_layout == water &&
			rc.use_guide == use_guide && rc.radiance == radiance && rc.screen_trace == screen_trace &&
			rc.ao_only == ao_only && rc.filter == filter && rc.spatial_filter == p_quality.spatial_filter && rd->texture_is_valid(rc.depth_tex[0]);
	if (!cache_valid) {
		const StringName surface_guide = SNAME("surface_guide");
		const StringName colors[] = { SNAME("radiance"), SNAME("water_radiance") };
		const StringName depths[] = { SNAME("depth_0"), SNAME("depth_1") };
		const StringName filtered_gi[] = { SNAME("gi_0"), SNAME("gi_1") };
		const StringName filtered_bent[] = { SNAME("bent_0"), SNAME("bent_1") };
		const StringName raw_gi = SNAME("raw_gi");
		const StringName raw_bent = SNAME("raw_bent");
		const StringName mid_gi = SNAME("mid_gi");
		const StringName mid_bent = SNAME("mid_bent");
		const StringName mid_sigma = SNAME("mid_sigma");
		const uint32_t raster_usage = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT;
		if (rc.levels != levels || rc.water_layout != water || !p_rb->has_texture(ctx, depths[0]) || p_rb->get_texture_slice_size(ctx, depths[0], 0) != half ||
				p_rb->has_texture(ctx, surface_guide) != use_guide || p_rb->has_texture(ctx, colors[0]) != radiance ||
				p_rb->has_texture(ctx, raw_gi) != screen_trace || p_rb->has_texture(ctx, raw_bent) != (screen_trace && !ao_only) ||
				p_rb->has_texture(ctx, filtered_gi[0]) != (screen_trace && filter) ||
				p_rb->has_texture(ctx, mid_gi) != need_denoise_mid) {
			p_rb->clear_context(ctx);
			auto allocate = [&](const StringName &p_name, RD::DataFormat p_format, int p_levels = 1, uint32_t p_usage = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_STORAGE_BIT) {
				p_rb->create_texture(ctx, p_name, p_format, p_usage, RD::TEXTURE_SAMPLES_1, half, 1, p_levels);
			};
			auto allocate_transient = [&](const StringName &p_name, RD::DataFormat p_format) {
				p_rb->create_transient_texture(ctx, p_name, RenderSceneBuffersRD::TRANSIENT_GROUP_GI, p_format, raster_usage, RD::TEXTURE_SAMPLES_1, half, 1, 1);
			};
			if (use_guide) {
				// Keep raster-only GI guides compressible. Only the fused water guide writes a storage image.
				allocate(surface_guide, RD::DATA_FORMAT_R32G32_UINT, MIN(5, levels), raster_usage | (water && guide_storage_supported ? RD::TEXTURE_USAGE_STORAGE_BIT : 0));
			}
			if (radiance) {
				// Tone compression caps luminance at 16. Saturated blue can reach 16 / 0.0722.
				if (water) {
					allocate(colors[1], RD::DATA_FORMAT_R16G16B16A16_SFLOAT, levels);
				}
				allocate(colors[0], !water && use_packed_radiance ? RD::DATA_FORMAT_B10G11R11_UFLOAT_PACK32 : RD::DATA_FORMAT_R16G16B16A16_SFLOAT, levels);
			}
			if (screen_trace) {
				// Raster COLOR_ATTACHMENT_BIT (no STORAGE_BIT) enables Mali AFBC & Adreno UBWC on raw/mid/filtered GI & bent writes/reads.
				allocate(raw_gi, ao_only ? RD::DATA_FORMAT_R32_SFLOAT : RD::DATA_FORMAT_R16G16B16A16_SFLOAT, 1, raster_usage);
				if (!ao_only) {
					allocate(raw_bent, RD::DATA_FORMAT_R8G8B8A8_UNORM, 1, raster_usage);
				}
			}
			if (need_denoise_mid) {
				allocate_transient(mid_gi, RD::DATA_FORMAT_R16G16B16A16_SFLOAT);
				allocate_transient(mid_bent, RD::DATA_FORMAT_R8G8B8A8_UNORM);
				allocate_transient(mid_sigma, use_packed_sigma ? RD::DATA_FORMAT_B10G11R11_UFLOAT_PACK32 : RD::DATA_FORMAT_R16G16B16A16_SFLOAT);
			}
			for (int i = 0; i < 2; i++) {
				allocate(depths[i], RD::DATA_FORMAT_R32_SFLOAT, levels);
				if (screen_trace && filter) {
					allocate(filtered_gi[i], ao_only ? RD::DATA_FORMAT_R32_SFLOAT : RD::DATA_FORMAT_R16G16B16A16_SFLOAT, 1, raster_usage);
					if (!ao_only) {
						allocate(filtered_bent[i], RD::DATA_FORMAT_R8G8B8A8_UNORM, 1, raster_usage);
					}
				}
			}
			r_screen_history.valid = false;
		}
		rc.clear();
		rc.water_layout = water;
		rc.half_size = half;
		rc.levels = levels;
		rc.use_guide = use_guide;
		rc.radiance = radiance;
		rc.screen_trace = screen_trace;
		rc.ao_only = ao_only;
		rc.filter = filter;
		rc.spatial_filter = p_quality.spatial_filter;
		for (int l = 0; l < MAX(5, levels); l++) {
			rc.mip_extents[l] = l < levels ? p_rb->get_texture_slice_size(ctx, depths[0], l) : Size2i(1, 1);
		}
		for (int i = 0; i < 2; i++) {
			rc.depth_tex[i] = p_rb->get_texture(ctx, depths[i]);
			for (int l = 0; l < levels; l++) {
				rc.depth_mip[i][l] = p_rb->get_texture_slice(ctx, depths[i], 0, l);
			}
			if (screen_trace && filter) {
				rc.filtered_gi_tex[i] = p_rb->get_texture(ctx, filtered_gi[i]);
				if (!ao_only) {
					rc.filtered_bent_tex[i] = p_rb->get_texture(ctx, filtered_bent[i]);
				}
			}
		}
		if (radiance) {
			for (int slot = 0; slot < 2; ++slot) {
				const StringName &name = colors[water ? slot : 0];
				rc.radiance_tex[slot] = p_rb->get_texture(ctx, name);
				for (int l = 0; l < levels; ++l) {
					rc.radiance_mip[slot][l] = p_rb->get_texture_slice(ctx, name, 0, l);
				}
			}
		}
		if (use_guide) {
			rc.guide_tex = p_rb->get_texture(ctx, surface_guide);
			for (int l = 0; l < MIN(5, levels); l++) {
				rc.guide_mip[l] = p_rb->get_texture_slice(ctx, surface_guide, 0, l);
			}
		}
		if (screen_trace) {
			rc.raw_gi_tex = p_rb->get_texture(ctx, raw_gi);
			if (!ao_only) {
				rc.raw_bent_tex = p_rb->get_texture(ctx, raw_bent);
			}
		}
		if (need_denoise_mid) {
			rc.mid_gi_tex = p_rb->get_texture(ctx, mid_gi);
			rc.mid_bent_tex = p_rb->get_texture(ctx, mid_bent);
			rc.mid_sigma_tex = p_rb->get_texture(ctx, mid_sigma);
		}
		rc.populated = true;
	}
}

void RealtimeHybridGI::reduce_pyramid(ScreenGIHistory::CachedResources &rc, uint32_t dst, RID src_z, RID src_color, bool water, bool full_water_hiz, RID exposure, Size2i effective_size) {
	RD *rd = RD::get_singleton();
	auto *uset_cache = UniformSetCacheRD::get_singleton();
	const bool radiance = src_color.is_valid();
	auto &sets = water ? rc.water_sets : rc.gi_sets;
	const bool screen_trace = rc.screen_trace;
	const bool use_guide = rc.use_guide;
	// GI reads up to mip 4. Water marches to mip 5 and trilinearly samples
	// radiance at roughness <= 0.42 times the original, full-chain max LOD.
	const int gi_max_lod = screen_trace ? MIN(4, rc.levels - 1) : 0;
	const int water_max_lod = MAX(5, int(Math::ceil(0.42f * (rc.levels - 1))));
	const int stop_mip = full_water_hiz ? rc.levels - 1 : (water ? MAX(gi_max_lod, water_max_lod) : gi_max_lod);
	const int levels = MIN(rc.levels, stop_mip + 1);
	// Changing the stop mip can turn a single-output tail into a fused pair.
	// The cached sets have different image bindings for these two kernels.
	if (sets.radiance != radiance || sets.levels != levels) {
		sets = {};
		sets.radiance = radiance;
		sets.levels = levels;
	}
	if (effective_size.x <= 0 || effective_size.y <= 0) {
		const auto source = rd->texture_get_format(src_z);
		effective_size = Size2i(source.width, source.height);
	}
	auto image = [](int p_binding, RID p_texture) { return RD::Uniform(RD::UNIFORM_TYPE_IMAGE, p_binding, p_texture); };
	auto sampled = [](int p_binding, RID p_sampler, RID p_texture) { return RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, p_binding, Vector<RID>({ p_sampler, p_texture })); };
	const int pyramid_mode = radiance ? (rc.water_layout ? 4 : 0) : 1;
	const int pyramid_fused_mode = pyramid_mode + (rc.water_layout && radiance ? 1 : 2);
	rc.fused_guide = false;
	// Fuse pairs of mip reductions in 16x16 (17x17 odd-tail-safe) LDS passes.
	RD::ComputeListID pyramid_list = rd->compute_list_begin();
	for (int32_t level = 0; level < levels;) {
		if (level > 0) {
			// RD starts a new graph command for the image-to-sampler transition.
			rd->compute_list_add_barrier(pyramid_list);
		}
		const RID z = rc.depth_mip[dst][level];
		const Size2i extent = rc.mip_extents[level];
		bool can_fuse = false;
		Size2i extent_next;
		if (level + 1 < levels && extent.x >= 2 && extent.y >= 2) {
			extent_next = rc.mip_extents[level + 1];
			can_fuse = (extent_next.x == MAX(1, extent.x / 2) && extent_next.y == MAX(1, extent.y / 2));
		}
		if (can_fuse) {
			const RID z1 = rc.depth_mip[dst][level + 1];
			RID set;
			if (level == 0) {
				for (int w = 0; w < 2; w++) {
					const ScreenGIHistory::CachedResources::PyramidEntry &pe = sets.pyramid_l0[dst][w];
					if (pe.src_z == src_z && (!radiance || (pe.src_color == src_color && pe.exposure == exposure)) && pe.uset.is_valid() && rd->uniform_set_is_valid(pe.uset)) {
						set = pe.uset;
						break;
					}
				}
			} else if (sets.pyramid_uset[dst][level].is_valid() && rd->uniform_set_is_valid(sets.pyramid_uset[dst][level])) {
				set = sets.pyramid_uset[dst][level];
			}
			if (set.is_null()) {
				const RID pyramid_fused = ensure_pyramid_shader(pyramid_fused_mode);
				const RD::Uniform params(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 4, screen_params_ubo);
				if (radiance) {
					set = uset_cache->get_cache(pyramid_fused, 0, image(0, z), image(1, rc.radiance_mip[dst][level]),
							sampled(2, nearest_sampler, src_z), sampled(3, linear_sampler, src_color), sampled(8, nearest_sampler, level == 0 ? exposure : fallback_exposure_2d), params,
							image(5, z1), image(6, rc.radiance_mip[dst][level + 1]));
				} else {
					set = uset_cache->get_cache(pyramid_fused, 0, image(0, z), sampled(2, nearest_sampler, src_z), params, image(5, z1));
				}
				if (level == 0) {
					const uint8_t slot = sets.pyramid_l0_next[dst] & 1u;
					sets.pyramid_l0_next[dst] = slot ^ 1u;
					sets.pyramid_l0[dst][slot] = { src_z, radiance ? src_color : RID(), exposure, set };
				} else {
					sets.pyramid_uset[dst][level] = set;
				}
			}
			if (radiance) {
				src_color = rc.radiance_mip[dst][level + 1];
			}
			rd->compute_list_bind_compute_pipeline(pyramid_list, ensure_pyramid_pipeline(level == 0, pyramid_fused_mode));
			rd->compute_list_bind_uniform_set(pyramid_list, set, 0);
			const Size2i prev_src_sz = (level == 0) ? effective_size : rc.mip_extents[level - 1];
			const int32_t push[4] = { extent.x, extent.y, prev_src_sz.x, prev_src_sz.y };
			rd->compute_list_set_push_constant(pyramid_list, push, sizeof(push));
			rd->compute_list_dispatch(pyramid_list, uint32_t((extent_next.x + 7) / 8), uint32_t((extent_next.y + 7) / 8), 1u);
			src_z = z1;
			level += 2;
		} else {
			const bool fuse_guide = rc.water_layout && radiance && use_guide && guide_storage_supported && level == MIN(5, levels) - 1;
			const int active_mode = fuse_guide ? 6 : pyramid_mode;
			rc.fused_guide |= fuse_guide;
			RID set;
			if (level == 0) {
				for (int w = 0; w < 2; w++) {
					const ScreenGIHistory::CachedResources::PyramidEntry &pe = sets.pyramid_l0[dst][w];
					if (pe.src_z == src_z && (!radiance || (pe.src_color == src_color && pe.exposure == exposure)) && pe.uset.is_valid() && rd->uniform_set_is_valid(pe.uset)) {
						set = pe.uset;
						break;
					}
				}
			} else if (sets.pyramid_uset[dst][level].is_valid() && rd->uniform_set_is_valid(sets.pyramid_uset[dst][level])) {
				set = sets.pyramid_uset[dst][level];
			}
			if (set.is_null()) {
				const RID pyramid = ensure_pyramid_shader(active_mode);
				const RD::Uniform params(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 4, screen_params_ubo);
				if (fuse_guide) {
					set = uset_cache->get_cache(pyramid, 0, image(0, z), image(1, rc.radiance_mip[dst][level]),
							sampled(2, nearest_sampler, src_z), sampled(3, linear_sampler, src_color), sampled(8, nearest_sampler, level == 0 ? exposure : fallback_exposure_2d), params, image(7, rc.guide_mip[level]));
				} else if (radiance) {
					set = uset_cache->get_cache(pyramid, 0, image(0, z), image(1, rc.radiance_mip[dst][level]),
							sampled(2, nearest_sampler, src_z), sampled(3, linear_sampler, src_color), sampled(8, nearest_sampler, level == 0 ? exposure : fallback_exposure_2d), params);
				} else {
					set = uset_cache->get_cache(pyramid, 0, image(0, z), sampled(2, nearest_sampler, src_z), params);
				}
				if (level == 0) {
					const uint8_t slot = sets.pyramid_l0_next[dst] & 1u;
					sets.pyramid_l0_next[dst] = slot ^ 1u;
					sets.pyramid_l0[dst][slot] = { src_z, radiance ? src_color : RID(), exposure, set };
				} else {
					sets.pyramid_uset[dst][level] = set;
				}
			}
			if (radiance) {
				src_color = rc.radiance_mip[dst][level];
			}
			rd->compute_list_bind_compute_pipeline(pyramid_list, ensure_pyramid_pipeline(level == 0, active_mode));
			rd->compute_list_bind_uniform_set(pyramid_list, set, 0);
			const Size2i prev_src_sz = (level == 0) ? effective_size : rc.mip_extents[level - 1];
			const int32_t push[4] = { extent.x, extent.y, prev_src_sz.x, prev_src_sz.y };
			rd->compute_list_set_push_constant(pyramid_list, push, sizeof(push));
			rd->compute_list_dispatch_threads(pyramid_list, extent.x, extent.y, 1);
			src_z = z;
			level += 1;
		}
	}
	rd->compute_list_end();
}

void WaterReflectionBuffers::prepare(Ref<RenderSceneBuffersRD> rb, Size2i extent, int quality) {
	if (size == extent && tier == quality) {
		return;
	}
	auto *rd = RD::get_singleton();
	if (dispatch.is_null() && rd->get_device_capabilities().fragment_stores_and_atomics) {
		dispatch = rd->storage_buffer_create(16, {}, RD::STORAGE_BUFFER_USAGE_DISPATCH_INDIRECT);
	}
	const StringName ctx = SNAME("ange_water_reflection");
	rb->clear_context(ctx);
	size = extent;
	tier = quality;
	frame = 0;
	const uint32_t raster = RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT;
	const uint32_t compute = RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT;
	water_pre_depth = rb->create_texture(ctx, SNAME("water_pre_depth"), RD::DATA_FORMAT_R32_SFLOAT, raster, RD::TEXTURE_SAMPLES_1, size, 1);
	water_pre_normal_rough = rb->create_texture(ctx, SNAME("water_pre_normal_rough"), RD::DATA_FORMAT_R16G16B16A16_SFLOAT, raster, RD::TEXTURE_SAMPLES_1, size, 1);
	RID depth = rb->create_texture(ctx, SNAME("water_depth_test"), RD::DATA_FORMAT_D16_UNORM,
			RD::TEXTURE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | RD::TEXTURE_USAGE_TRANSIENT_BIT, RD::TEXTURE_SAMPLES_1, size, 1, 1, true, true);
	framebuffer = FramebufferCacheRD::get_singleton()->get_cache(water_pre_depth, water_pre_normal_rough, depth);
	water_refl_raw = rb->create_texture(ctx, SNAME("water_refl_raw"), RD::DATA_FORMAT_R16G16B16A16_SFLOAT, compute, RD::TEXTURE_SAMPLES_1, size, 1);
	water_refl_hit_dist = rb->create_texture(ctx, SNAME("water_refl_hit_dist"), RD::DATA_FORMAT_R16_SFLOAT, compute, RD::TEXTURE_SAMPLES_1, size, 1);
	for (int i = 0; i < 2; ++i) {
		water_refl_history[i] = rb->create_texture(ctx, i ? SNAME("water_history_1") : SNAME("water_history_0"), RD::DATA_FORMAT_R16G16B16A16_SFLOAT, compute | RD::TEXTURE_USAGE_CAN_COPY_TO_BIT, RD::TEXTURE_SAMPLES_1, size, 1);
	}
}

RID RealtimeHybridGI::reflect_water(WaterReflectionBuffers &r, const ScreenGIHistory::CachedResources &cache, RID scene_color_full, RID lake_reflection, RID unified, RID geometry, RID voxel_params, const ScreenGITextures &screen, const WaterRayInputs &rt, RID indirect_dispatch) {
	ensure_screen_params_ubo();
	const bool want_rt = rt.tlas.is_valid();
	ensure_water_reflect(want_rt);
	auto *rd = RD::get_singleton();
	auto *sets = UniformSetCacheRD::get_singleton();
	auto sample = [](int b, RID sampler, RID tex) { return RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, b, { sampler, tex }); };
	const RD::Uniform ubo(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 2, unified);
	const RD::Uniform camera(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 4, screen_params_ubo);
	const RD::Uniform depth = sample(3, nearest_sampler, r.water_pre_depth);
	const RD::Uniform normal = sample(5, nearest_sampler, r.water_pre_normal_rough);
	struct TracePush {
		Size2i size, hiz_size;
		int32_t max_lod, sky_max_lod;
		Size2i shadow_size;
	} push = { r.size, cache.half_size, cache.levels - 1, 0, {} };
	static_assert(sizeof(TracePush) == 32);
	auto dispatch = [&](RID pipeline, RID set) {
		auto list = rd->compute_list_begin();
		rd->compute_list_bind_compute_pipeline(list, pipeline);
		rd->compute_list_bind_uniform_set(list, set, 0);
		if (pipeline != water_reflect_denoise_pipeline) {
			rd->compute_list_set_push_constant(list, &push, sizeof(push));
		}
		if (indirect_dispatch.is_valid()) {
			rd->compute_list_dispatch_indirect(list, indirect_dispatch, 0);
		} else {
			rd->compute_list_dispatch_threads(list, r.size.x, r.size.y, 1);
		}
		rd->compute_list_end();
	};
	const int slot = cache.produced_slot;
	const RD::Uniform voxels(RD::UNIFORM_TYPE_STORAGE_BUFFER, 0, geometry);
	const RD::Uniform volume(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 1, voxel_params);
	const RD::Uniform hiz = sample(6, nearest_sampler, cache.depth_tex[slot]);
	const RD::Uniform radiance = sample(7, water_mip_sampler, cache.radiance_tex[slot]);
	const RD::Uniform full = sample(19, linear_sampler, scene_color_full);
	const RD::Uniform lake = sample(20, linear_sampler, lake_reflection);
	const RD::Uniform exposure = sample(21, nearest_sampler, cache.produced_exposure);
	const RD::Uniform raw(RD::UNIFORM_TYPE_IMAGE, 12, r.water_refl_raw);
	const RD::Uniform distance(RD::UNIFORM_TYPE_IMAGE, 13, r.water_refl_hit_dist);
	r.ray_query = want_rt && water_reflect_trace_rt_pipeline.is_valid();
	RENDER_TIMESTAMP(r.ray_query ? "Water Reflect Trace (RT)" : "Water Reflect Trace (SSR)");
	if (r.ray_query) {
		const auto sky = rd->texture_get_format(rt.sky);
		const auto shadow = rd->texture_get_format(rt.shadow);
		push.sky_max_lod = (RendererSceneRenderRD::get_singleton()->is_using_radiance_octmap_array() ? sky.array_layers : sky.mipmaps) - 1;
		push.shadow_size = Size2i(shadow.width, shadow.height);
		dispatch(water_reflect_trace_rt_pipeline, sets->get_cache(water_reflect_trace_shader.version_get_shader(water_reflect_trace_version, 1), 0, voxels, volume, ubo, depth, camera, normal, hiz, radiance, RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 8, rt.sky), RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 9, rt.next_sky), RD::Uniform(RD::UNIFORM_TYPE_ACCELERATION_STRUCTURE, 10, rt.tlas), RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 11, rt.materials), raw, distance, RD::Uniform(RD::UNIFORM_TYPE_SAMPLER, 14, water_mip_sampler), RD::Uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER_DYNAMIC, 15, rt.scene), RD::Uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 16, rt.lights), sample(17, rt.shadow_sampler, rt.shadow), sample(18, linear_sampler, rt.probes), full, lake, exposure));
	} else {
		dispatch(water_reflect_trace_pipeline, sets->get_cache(water_reflect_trace_shader.version_get_shader(water_reflect_trace_version, 0), 0, voxels, volume, ubo, depth, camera, normal, hiz, radiance, RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 8, screen.linear_depth.is_valid() ? screen.linear_depth : fallback_white_2d), RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 9, screen.radiance.is_valid() ? screen.radiance : fallback_white_2d), RD::Uniform(RD::UNIFORM_TYPE_SAMPLER, 10, nearest_sampler), RD::Uniform(RD::UNIFORM_TYPE_SAMPLER, 11, linear_sampler), raw, distance, full, lake, exposure));
	}
	const uint32_t dst = 1 - r.ping;
	// Full-resolution shading may hit a thin surface missed by the prepass.
	// Zero alpha also rejects history on re-entry after an empty dispatch.
	rd->texture_clear(r.water_refl_history[dst], Color(0, 0, 0, 0), 0, 1, 0, 1);
	RENDER_TIMESTAMP("Water Reflect Denoise");
	dispatch(water_reflect_denoise_pipeline, sets->get_cache(water_reflect_denoise_shader.version_get_shader(water_reflect_denoise_version, 0), 0, ubo, depth, camera, normal, sample(6, nearest_sampler, r.water_refl_raw), sample(7, nearest_sampler, r.water_refl_hit_dist), sample(8, linear_sampler, r.water_refl_history[r.ping]), RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 9, r.water_refl_history[dst])));
	r.ping = dst;
	r.frame = cache.produced_frame;
	return r.water_refl_history[dst];
}

RID RealtimeHybridGI::project_water_profile(RID unified, const WaterNearSource &source, Vector2 eye, float time) {
	auto *rd = RD::get_singleton();
	if (near_version.is_null()) {
		if (!near_shader_initialized) {
			near_shader.initialize({ "" });
			near_shader_initialized = true;
		}
		near_version = near_shader.version_create();
		near_pipeline = rd->compute_pipeline_create(near_shader.version_get_shader(near_version, 0));
		near_buffer = rd->storage_buffer_create(sizeof(WaterNearProfile));
	}
	auto *textures = RendererRD::TextureStorage::get_singleton();
	auto resolve = [&](RID id) -> RID {
		return id.is_valid() && textures->owns_texture(id) ? textures->texture_get_rd_texture(id) : RID();
	};
	RID fft = resolve(source.displacement), bed = resolve(source.bed), wave = resolve(source.wave);
	struct Push {
		float endpoints[4], domain[4], wake[4], eye[2], time;
		int32_t layers;
	} pc = {};
	static_assert(sizeof(Push) == 64);
	for (int i = 0; i < 4; ++i) {
		pc.endpoints[i] = source.endpoints[i];
		pc.domain[i] = bed.is_valid() ? source.domain[i] : (i < 2 ? source.domain[i] : 0);
		pc.wake[i] = wave.is_valid() ? source.wake[i] : 0;
	}
	pc.eye[0] = eye.x;
	pc.eye[1] = eye.y;
	pc.time = time;
	if (fft.is_valid()) {
		pc.layers = MIN(3u, rd->texture_get_format(fft).array_layers);
	} else {
		fft = textures->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_2D_ARRAY_NORMAL);
	}
	const RID set = UniformSetCacheRD::get_singleton()->get_cache(near_shader.version_get_shader(near_version, 0), 0,
			RD::Uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 0, unified),
			RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 1, { water_repeat_sampler, fft }),
			RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 2, { linear_sampler, bed.is_valid() ? bed : fallback_white_2d }),
			RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 3, { water_repeat_sampler, wave.is_valid() ? wave : fallback_white_2d }),
			RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 4, near_buffer));
	auto list = rd->compute_list_begin();
	rd->compute_list_bind_compute_pipeline(list, near_pipeline);
	rd->compute_list_bind_uniform_set(list, set, 0);
	rd->compute_list_set_push_constant(list, &pc, sizeof(pc));
	rd->compute_list_dispatch(list, 1, 1, 1);
	rd->compute_list_end();
	return near_buffer;
}

RID RealtimeHybridGI::project_water_shafts(Ref<RenderSceneBuffersRD> rb, RID unified, RID lights, RID atlas,
		RID shadow_sampler, RID caustics, const Projection &projection, const Transform3D &camera, float time, int frame, int tier) {
	ensure_water_shafts();
	const Size2i half = (rb->get_internal_size() + Size2i(1, 1)) / 2;
	// Store four cumulative path integrals. The current frame's opaque depth
	// stays tile-local until lighting, where we truncate the ray at that depth.
	constexpr int layers = 4;
	auto volume = [&](const StringName &name) {
		const RID texture = rb->create_texture(SNAME("ange_water_volume"), name, RD::DATA_FORMAT_R16G16B16A16_SFLOAT,
				RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT, RD::TEXTURE_SAMPLES_1, half, layers);
		DEV_ASSERT(rb->get_texture_format(SNAME("ange_water_volume"), name).array_layers == 4);
		return texture;
	};
	const RID result = volume(SNAME("shaft_integrals"));
	const RID scratch = volume(SNAME("shaft_integrals_h"));
	struct Camera {
		float inverse[16], rows[3][4];
		float time;
		int32_t frame, steps, ortho;
	} pc = {};
	static_assert(sizeof(Camera) == 128);
	copy_proj(projection.inverse(), pc.inverse);
	for (int i = 0; i < 3; ++i) {
		for (int j = 0; j < 3; ++j) {
			pc.rows[i][j] = camera.basis[i][j];
		}
		pc.rows[i][3] = camera.origin[i];
	}
	pc.time = time;
	pc.frame = frame;
	pc.steps = 4 + 4 * tier;
	pc.ortho = projection.is_orthogonal();
	auto *rd = RD::get_singleton();
	RID set = UniformSetCacheRD::get_singleton()->get_cache(water_underwater_godrays_shader.version_get_shader(water_underwater_godrays_version, 0), 0,
			RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0, { shadow_sampler, atlas }),
			RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 1, { water_repeat_sampler, caustics }),
			RD::Uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 2, unified),
			RD::Uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 3, lights),
			RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 4, result));
	RENDER_TIMESTAMP("Water Shafts Trace");
	auto list = rd->compute_list_begin();
	rd->compute_list_bind_compute_pipeline(list, water_underwater_godrays_pipeline);
	rd->compute_list_bind_uniform_set(list, set, 0);
	rd->compute_list_set_push_constant(list, &pc, sizeof(pc));
	rd->compute_list_dispatch_threads(list, half.x, half.y, 1);
	rd->compute_list_end();

	// Separate lists let RD track each storage write -> sampled read transition.
	RENDER_TIMESTAMP("Water Shafts Denoise");
	const RID filter_shader = water_shafts_denoise_shader.version_get_shader(water_shafts_denoise_version, 0);
	auto filter = [&](RID src, RID dst, int32_t dx, int32_t dy) {
		const RID filter_set = UniformSetCacheRD::get_singleton()->get_cache(filter_shader, 0,
				RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0, { nearest_sampler, src }),
				RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 1, dst));
		const int32_t filter_params[4] = { dx, dy, half.x, half.y };
		auto pass = rd->compute_list_begin();
		rd->compute_list_bind_compute_pipeline(pass, water_shafts_denoise_pipeline);
		rd->compute_list_bind_uniform_set(pass, filter_set, 0);
		rd->compute_list_set_push_constant(pass, filter_params, sizeof(filter_params));
		rd->compute_list_dispatch_threads(pass, half.x, half.y, 1);
		rd->compute_list_end();
	};
	filter(result, scratch, 1, 0);
	filter(scratch, result, 0, 1);
	return result;
}

RID RealtimeHybridGI::project_caustics(Ref<RenderSceneBuffersRD> rb, WaterCausticsCache &previous, int size, RID detail, const Vector3 &sun, float time, Vector4 wind, RID normals, Vector2 sea_origin, Vector2 center) {
	ensure_water_caustics();
	const StringName ctx = SNAME("ange_water_caustics");
	const StringName name = SNAME("water_caustics_map");
	if (rb->has_texture(ctx, name) && rb->get_texture_slice_size(ctx, name, 0).x != size) {
		rb->clear_context(ctx);
	}
	// The render buffer owns the image and caches its single-level views.
	// clear_context releases them together on resize, including dependent sets.
	constexpr int levels = WaterRenderContract::caustic_levels;
	static_assert(levels == 4, "Fused water_caustics mip downsample expects 4 mip levels (0->1,2,3).");
	RID map = rb->create_texture(ctx, name, RD::DATA_FORMAT_R16_SFLOAT,
			RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT, RD::TEXTURE_SAMPLES_1, Size2i(size, size), 1, levels);
	auto *rd = RD::get_singleton();
	ERR_FAIL_COND_V(!rd->texture_is_valid(map), RID());
	auto *cache = UniformSetCacheRD::get_singleton();
	RID mip0 = rb->get_texture_slice(ctx, name, 0, 0);
	RID gen_set = cache->get_cache(water_caustics_shader.version_get_shader(water_caustics_version, 0), 0,
			RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0, { water_repeat_sampler, detail }),
			RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 1, mip0),
			RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 2, { water_repeat_sampler, normals }));
	RID mip_set = cache->get_cache(water_caustics_shader.version_get_shader(water_caustics_version, 1), 0,
			RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0, { linear_sampler, mip0 }),
			RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 1, rb->get_texture_slice(ctx, name, 0, 1)),
			RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 2, rb->get_texture_slice(ctx, name, 0, 2)),
			RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 3, rb->get_texture_slice(ctx, name, 0, 3)));
	ERR_FAIL_COND_V(gen_set.is_null() || mip_set.is_null(), RID());
	const float pc[] = { float(sun.x), float(sun.y), float(sun.z), time, float(wind.x), float(wind.y), float(wind.z), float(wind.w),
		float(sea_origin.x), float(sea_origin.y), float(center.x), float(center.y) };
	static_assert(sizeof(pc) == sizeof(previous.push_constants));
	// The sets identify both shaders, samplers, input textures and every output mip.
	// Active ocean normals can change in place without a new RID or a new wave time.
	if (wind.w <= 0.0f && previous.gen_set == gen_set && previous.mip_set == mip_set &&
			std::memcmp(previous.push_constants, pc, sizeof(pc)) == 0) {
		return map;
	}
	RENDER_TIMESTAMP("Water Caustics Gen");
	auto list = rd->compute_list_begin();
	rd->compute_list_bind_compute_pipeline(list, water_caustics_pipeline);
	rd->compute_list_bind_uniform_set(list, gen_set, 0);
	rd->compute_list_set_push_constant(list, pc, sizeof(pc));
	rd->compute_list_dispatch_threads(list, size, size, 1);
	rd->compute_list_end();
	// Separate list exposes the mip0 storage-to-sampled transition, then builds mips 1..3 in 1 LDS dispatch.
	RENDER_TIMESTAMP("Water Caustics Mips");
	auto mip_list = rd->compute_list_begin();
	rd->compute_list_bind_compute_pipeline(mip_list, water_caustics_mip_pipeline);
	rd->compute_list_bind_uniform_set(mip_list, mip_set, 0);
	rd->compute_list_dispatch_threads(mip_list, size >> 1, size >> 1, 1);
	rd->compute_list_end();
	previous.gen_set = gen_set;
	previous.mip_set = mip_set;
	std::memcpy(previous.push_constants, pc, sizeof(pc));
	return map;
}

RID RealtimeHybridGI::project_lake(Ref<RenderSceneBuffersRD> rb, ScreenGIHistory &history, const Vector4 &plane, const LocalVector<float> &layer_bounds) {
	ensure_screen_params_ubo();
	const auto &cache = history.cache;
	const StringName ctx = SNAME("ange_unified_water");
	const Size2i size = cache.half_size;
	RID winners = rb->create_texture(ctx, SNAME("ppr_winners"), RD::DATA_FORMAT_R32_SINT,
			RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_STORAGE_ATOMIC_BIT | RD::TEXTURE_USAGE_CAN_COPY_TO_BIT, RD::TEXTURE_SAMPLES_1, size, 1);
	RID reflection = rb->create_texture(ctx, SNAME("ppr"), RD::DATA_FORMAT_R16G16B16A16_SFLOAT,
			RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT, RD::TEXTURE_SAMPLES_1, size, 1);
	auto *rd = RD::get_singleton();
	rd->texture_clear(winners, Color(0, 0, 0, 0), 0, 1, 0, 1);
	struct {
		float equation[4];
		uint32_t bound_count;
	} pc = { { float(plane.x), float(plane.y), float(plane.z), float(plane.w) }, layer_bounds.size() / 8 };
	static_assert(sizeof(pc) == 20);
	if (pc.bound_count) {
		const uint32_t bytes = layer_bounds.size() * sizeof(float);
		if (bytes > ppr_bounds_capacity) {
			if (ppr_bounds.is_valid()) {
				rd->free_rid(ppr_bounds);
			}
			ppr_bounds_capacity = Math::next_power_of_2(bytes);
			ppr_bounds = rd->storage_buffer_create(ppr_bounds_capacity);
		}
		rd->buffer_update(ppr_bounds, 0, bytes, layer_bounds.ptr());
	}
	for (int pass = 0; pass < 2; ++pass) {
		const int variant = pass == 1 && pc.bound_count ? 2 : pass;
		const RID shader = ensure_water_ppr_shader(variant);
		RID &set = history.cache.ppr_sets[cache.produced_slot][variant];
		// Layer-filtered PPR reads the current attachment before water writes it.
		// Its source and depth ping may change independently of the pyramid slot.
		if (variant == 2 || set.is_null() || !rd->uniform_set_is_valid(set)) {
			const RD::Uniform target(RD::UNIFORM_TYPE_IMAGE, 0, winners);
			const RD::Uniform depth(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 1, { nearest_sampler, cache.depth_mip[cache.produced_slot][0] });
			const RD::Uniform params(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 4, screen_params_ubo);
			auto *sets = UniformSetCacheRD::get_singleton();
			if (pass == 0) {
				set = sets->get_cache(shader, 0, target, depth, params);
			} else if (variant == 2) {
				set = sets->get_cache(shader, 0, target, depth,
						RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 2, { nearest_sampler, rb->get_internal_texture() }),
						RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 3, reflection), params,
						RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 5, ppr_bounds),
						RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 6, { nearest_sampler, cache.produced_depth }),
						RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 7, { nearest_sampler, cache.produced_exposure }));
			} else {
				set = sets->get_cache(shader, 0, target, depth,
						RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 2, { linear_sampler, cache.radiance_mip[cache.produced_slot][0] }),
						RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 3, reflection), params);
			}
		}
		auto list = rd->compute_list_begin();
		rd->compute_list_bind_compute_pipeline(list, ppr_pipeline[variant]);
		rd->compute_list_bind_uniform_set(list, set, 0);
		rd->compute_list_set_push_constant(list, &pc, sizeof(pc));
		rd->compute_list_dispatch_threads(list, size.x, size.y, 1);
		rd->compute_list_end();
	}
	return reflection;
}

void RealtimeHybridGI::produce_water_pyramid(Ref<RenderSceneBuffersRD> rb, ScreenGIHistory &history,
		const RendererEnvironmentStorage::UnifiedLighting &quality, const Projection &projection, const Transform3D &camera, RID saved_depth, uint64_t frame, bool full_water_hiz, bool m1_valid) {
	ensure_screen_params_ubo();
	prepare_pyramid(rb, history, quality, true, true);
	auto &rc = history.cache;
	const uint32_t slot = 1 - history.ping;
	const Projection inv = projection.inverse();
	ScreenGiParamsCPU sp = {};
	copy_proj(projection, sp.proj);
	copy_proj(inv, sp.inv_proj);
	copy_proj(Projection(camera), sp.camera_to_world);
	sp.uv_to_view_sb[0] = 2 * inv.columns[0][0];
	sp.uv_to_view_sb[1] = 2 * inv.columns[1][1];
	sp.uv_to_view_sb[2] = inv.columns[3][0] - inv.columns[0][0];
	sp.uv_to_view_sb[3] = inv.columns[3][1] - inv.columns[1][1];
	sp.luminance_multiplier = rb->get_luminance_multiplier();
	sp.history_valid = m1_valid;
	RD::get_singleton()->buffer_update(screen_params_ubo, 0, sizeof(sp), &sp);
	rc.produced_exposure = RendererRD::ExposureHistogram::previous_eye(rb, 0);
	reduce_pyramid(rc, slot, saved_depth.is_valid() ? saved_depth : rb->get_depth_texture(), rb->get_internal_texture(), true, full_water_hiz, rc.produced_exposure, rb->get_effective_internal_size());
	rc.produced_frame = frame;
	rc.produced_slot = slot;
	rc.produced_projection = projection;
	rc.produced_depth = saved_depth; // Stable after hardware depth becomes the water attachment.
}

void RealtimeHybridGI::update_world_and_screen_probes(
		Ref<RenderSceneBuffersRD> p_rb, RID p_environment,
		const Transform3D &p_cam_transform,
		const AABB &p_voxel_bounds,
		ScreenGIHistory &r_screen_history,
		const Vector3 &p_sun_dir,
		const Color &p_sun_illuminance,
		const Color &p_sky_zenith,
		const Color &p_sky_ground,
		const RendererEnvironmentStorage::UnifiedLighting &p_quality,
		bool p_world_reflections,
		bool p_enable_gi,
		float p_ssao_radius,
		float p_ssao_intensity,
		RID p_prev_color_tex,
		RID p_prev_depth_tex,
		bool p_prev_frame_valid, bool p_water,
		AngeUnifiedParamsUBO &r_ubo,
		ScreenGITextures &r_screen) {
	if (!initialized) {
		initialize();
	}

	RD *rd = RD::get_singleton();
	UniformSetCacheRD *uset_cache = UniformSetCacheRD::get_singleton();
	r_screen = {};
	const Projection source_view(r_screen_history.camera.affine_inverse());
	const Projection prev_view_proj = r_screen_history.projection * source_view;
	copy_depth_row(source_view, r_ubo.prev_view_depth_row);
	for (int axis = 0; axis < 3; axis++) {
		r_ubo.prev_camera_origin_ortho[axis] = r_screen_history.camera.origin[axis];
	}
	r_ubo.prev_camera_origin_ortho[3] = r_screen_history.projection.is_orthogonal() ? 1.0f : 0.0f;

	const float spacings[ANGE_GI_CASCADES] = { 1.0f, 4.0f, 16.0f };
	const Vector3 cam_pos = p_cam_transform.origin;

	GiUpdateParamsCPU gp = {};
	RID plate = RenderSceneDataRD::cloud_plate_resources(p_environment, gp.cloud_params, gp.cloud_origin);
	if (gp.cloud_params[0] != 2.0f) {
		for (int axis = 0; axis < 3; ++axis) {
			gp.cloud_origin[axis] += cam_pos[axis];
		}
	}
	copy_proj(last_rsm_world_to_uv, gp.rsm_world_to_uv);
	copy_proj(last_rsm_uv_to_world, gp.rsm_uv_to_world);
	copy_proj(prev_view_proj, gp.prev_view_proj);
	{
		// Pre-fold UV [0,1] -> NDC [-1,1] scale/bias into prev_inv_view_proj so gi_probe_update
		// reads inv_m0..inv_m3 directly without per-probe vector algebra.
		const Projection inv_pvp = prev_view_proj.inverse();
		for (int j = 0; j < 4; j++) {
			const float c0 = inv_pvp.columns[0][j];
			const float c1 = inv_pvp.columns[1][j];
			gp.prev_inv_view_proj[0 * 4 + j] = 2.0f * c0;
			gp.prev_inv_view_proj[1 * 4 + j] = 2.0f * c1;
			gp.prev_inv_view_proj[2 * 4 + j] = inv_pvp.columns[2][j];
			gp.prev_inv_view_proj[3 * 4 + j] = inv_pvp.columns[3][j] - c0 - c1;
		}
	}
	copy_proj(prev_view_proj, r_ubo.prev_view_proj);
	copy_proj(prev_view_proj * Projection(p_cam_transform), r_ubo.view_to_prev_clip);

	bool origins_unchanged = history_valid;
	for (uint32_t c = 0; c < ANGE_GI_CASCADES; c++) {
		const float step = spacings[c];
		const Vector3 extent(float(ANGE_GI_DIM_X) * step, float(ANGE_GI_DIM_Y) * step, float(ANGE_GI_DIM_Z) * step);
		const Vector3 snapped_center(
				Math::floor(cam_pos.x / step + 0.5f) * step,
				Math::floor(cam_pos.y / step + 0.5f) * step,
				Math::floor(cam_pos.z / step + 0.5f) * step);
		// The near cascade and its voxel lobes must describe the same published region.
		const Vector3 min_corner = c == 0 && p_voxel_bounds.has_volume() ? p_voxel_bounds.position : snapped_center - extent * 0.5f;

		if (!history_valid) {
			prev_cascade_origins[c] = min_corner;
		}

		gp.prev_cascade_origin_inv_step[c][0] = prev_cascade_origins[c].x;
		gp.prev_cascade_origin_inv_step[c][1] = prev_cascade_origins[c].y;
		gp.prev_cascade_origin_inv_step[c][2] = prev_cascade_origins[c].z;
		gp.prev_cascade_origin_inv_step[c][3] = 1.0f / step;

		gp.cascade_origin_step[c][0] = min_corner.x;
		gp.cascade_origin_step[c][1] = min_corner.y;
		gp.cascade_origin_step[c][2] = min_corner.z;
		gp.cascade_origin_step[c][3] = step;

		r_ubo.gi_cascade_origin_inv_step[c][0] = min_corner.x;
		r_ubo.gi_cascade_origin_inv_step[c][1] = min_corner.y;
		r_ubo.gi_cascade_origin_inv_step[c][2] = min_corner.z;
		r_ubo.gi_cascade_origin_inv_step[c][3] = 1.0f / step;

		r_ubo.gi_cascade_scroll_offset[c][0] = 0.0f;
		r_ubo.gi_cascade_scroll_offset[c][1] = 0.0f;
		r_ubo.gi_cascade_scroll_offset[c][2] = 0.0f;
		r_ubo.gi_cascade_scroll_offset[c][3] = step;

		origins_unchanged = origins_unchanged && (c == 0 || prev_cascade_origins[c] == min_corner);
		prev_cascade_origins[c] = min_corner;
	}
	// Default screen GI dimensions matching fallback_white_2d (2x2); overwritten below when active.
	r_ubo.gi_cascade_scroll_offset[1][0] = 2.0f;
	r_ubo.gi_cascade_scroll_offset[1][1] = 2.0f;
	r_ubo.gi_cascade_scroll_offset[1][2] = 0.5f;
	r_ubo.gi_cascade_scroll_offset[2][0] = 0.5f;
	r_ubo.gi_cascade_scroll_offset[2][1] = 1.0f;
	r_ubo.gi_cascade_scroll_offset[2][2] = 1.0f;

	const bool depth_valid = p_prev_frame_valid && p_prev_depth_tex.is_valid();
	// Switching Flora resolve paths can replace scene color while the depth history is still valid.
	const bool prev_tex_ok = depth_valid && rd->texture_is_valid(p_prev_color_tex);
	const bool screen_trace = p_quality.screen_ao || p_quality.screen_bounce || p_quality.screen_bent_normal;
	const bool radiance = p_quality.screen_bounce || p_world_reflections;
	const bool ao_only = p_quality.screen_ao && !p_quality.screen_bounce && !p_quality.screen_bent_normal;
	const bool filter = p_quality.spatial_filter || p_quality.temporal_filter;
	auto sampled = [](int p_binding, RID p_sampler, RID p_texture) { return RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, p_binding, Vector<RID>({ p_sampler, p_texture })); };
	const float lum_mult = r_screen_history.luminance_multiplier;
	const RID exposure = r_screen_history.exposure.is_valid() ? r_screen_history.exposure : fallback_exposure_2d;

	r_ubo.gi_params0[0] = 0.95f; // gi_intensity
	r_ubo.gi_params0[1] = 0.38f; // multi_bounce_ao_strength
	r_ubo.gi_params0[2] = p_rb.is_valid() && p_quality.screen_ao ? p_ssao_intensity : 0.0f; // AO strength at composition
	r_ubo.gi_params0[3] = 0.78f; // specular_occlusion_strength

	r_ubo.gi_sky_ambient_top[0] = p_sky_zenith.r;
	r_ubo.gi_sky_ambient_top[1] = p_sky_zenith.g;
	r_ubo.gi_sky_ambient_top[2] = p_sky_zenith.b;
	r_ubo.gi_sky_ambient_top[3] = p_enable_gi ? 1.0f : 0.0f;

	r_ubo.gi_sky_ambient_ground[0] = p_sky_ground.r;
	r_ubo.gi_sky_ambient_ground[1] = p_sky_ground.g;
	r_ubo.gi_sky_ambient_ground[2] = p_sky_ground.b;
	r_ubo.gi_sky_ambient_ground[3] = depth_valid ? 1.0f : 0.0f;

	RID pending_probe_uset;
	bool check_convergence = false;
	if (p_enable_gi) {
		ensure_world_probes();
		const uint32_t prev_idx = current_ping;
		const uint32_t dst_idx = 1u - current_ping;

		const Vector3 norm_sun = p_sun_dir.normalized();
		const bool sun_jumped = !history_valid || norm_sun.dot(prev_probe_sun_dir) < 0.985f;
		prev_probe_sun_dir = norm_sun;

		gp.sun_dir_and_rsm_valid[0] = p_sun_dir.x;
		gp.sun_dir_and_rsm_valid[1] = p_sun_dir.y;
		gp.sun_dir_and_rsm_valid[2] = p_sun_dir.z;
		gp.sun_dir_and_rsm_valid[3] = rsm_valid ? 1.0f : 0.0f;

		gp.sun_color_and_hysteresis[0] = p_sun_illuminance.r;
		gp.sun_color_and_hysteresis[1] = p_sun_illuminance.g;
		gp.sun_color_and_hysteresis[2] = p_sun_illuminance.b;
		gp.sun_color_and_hysteresis[3] = sun_jumped ? 0.0f : 0.86f;

		gp.sky_top_and_prev_valid[0] = p_sky_zenith.r;
		gp.sky_top_and_prev_valid[1] = p_sky_zenith.g;
		gp.sky_top_and_prev_valid[2] = p_sky_zenith.b;
		gp.sky_top_and_prev_valid[3] = prev_tex_ok ? lum_mult : 0.0f;

		gp.sky_ground[0] = p_sky_ground.r;
		gp.sky_ground[1] = p_sky_ground.g;
		gp.sky_ground[2] = p_sky_ground.b;

		// Only cascade 0 samples the previous frame, its exposure and jittered
		// matrices. Always update it, even if the same input RIDs are reused.
		// Far cascades feed back only their own L0. RSM generation covers both matrices and textures.
		const bool steady = !sun_jumped && origins_unchanged && probe_rsm_generation == rsm_generation &&
				probe_rsm_valid == rsm_valid && probe_sun_dir == p_sun_dir &&
				probe_sun_color == p_sun_illuminance && probe_sky_top == p_sky_zenith && probe_sky_ground == p_sky_ground;
		if (!steady) {
			// A pending readback owns its own reference and cannot re-enable
			// skipping after any input changes or after destruction.
			comparison.unref();
			steady_frames = 0;
			probe_rsm_generation = rsm_generation;
			probe_rsm_valid = rsm_valid;
			probe_sun_dir = p_sun_dir;
			probe_sun_color = p_sun_illuminance;
			probe_sky_top = p_sky_zenith;
			probe_sky_ground = p_sky_ground;
		} else if (comparison.is_null() || !comparison->equal) {
			steady_frames++;
			check_convergence = steady_frames >= 16u && steady_frames % 16u == 0u;
		}
		// Identical L0 pings are a fixed point for this deterministic update.
		// L1 is derived from L0 and has no feedback or separate ping.
		const bool converged = comparison.is_valid() && comparison->equal;
		gp.slice_update_range[0] = 0;
		gp.slice_update_range[1] = converged ? ANGE_GI_DIM_Z : ANGE_GI_TOTAL_Z;
		gp.slice_update_range[2] = sun_jumped ? 1 : 0;
		const Projection &sp_proj = r_screen_history.projection;
		const float sv_z_len2 = source_view.columns[0][2] * source_view.columns[0][2] +
				source_view.columns[1][2] * source_view.columns[1][2] +
				source_view.columns[2][2] * source_view.columns[2][2];
		const bool persp_view_z_ok = sp_proj.columns[0][3] == 0.0f && sp_proj.columns[1][3] == 0.0f &&
				sp_proj.columns[2][3] == -1.0f && sp_proj.columns[3][3] == 0.0f && sv_z_len2 <= 1.0002f;
		gp.slice_update_range[3] = persp_view_z_ok ? 1 : 0;

		const Vector2 depth_scale = p_rb.is_valid() ? p_rb->get_prev_dynamic_uv_scale() : Vector2(1, 1);
		gp.prev_depth_uv_scale[0] = depth_scale.x;
		gp.prev_depth_uv_scale[1] = depth_scale.y;
		gp.color_uv_offset[0] = r_screen_history.color_uv_offset.x;
		gp.color_uv_offset[1] = r_screen_history.color_uv_offset.y;

		rd->buffer_update(probe_params_ubo, 0, sizeof(GiUpdateParamsCPU), &gp);

		RID safe_prev_col = prev_tex_ok ? p_prev_color_tex : fallback_white_2d;
		RID safe_prev_dep = prev_tex_ok ? p_prev_depth_tex : fallback_white_2d;

		RID uset;
		for (int w = 0; w < 2; w++) {
			const ProbeUsetEntry &ce = probe_uset_cache[dst_idx][w];
			if (ce.prev_col == safe_prev_col && ce.prev_dep == safe_prev_dep && ce.exposure == exposure && ce.plate == plate && ce.uset.is_valid() && rd->uniform_set_is_valid(ce.uset)) {
				uset = ce.uset;
				break;
			}
		}
		if (uset.is_null()) {
			RD::Uniform u0(RD::UNIFORM_TYPE_IMAGE, 0, Vector<RID>({ irradiance_l0_ping[dst_idx] }));
			RD::Uniform u1(RD::UNIFORM_TYPE_IMAGE, 1, Vector<RID>({ direction_l1_tex }));
			RD::Uniform u2(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 2, Vector<RID>({ linear_sampler, irradiance_l0_ping[prev_idx] }));
			RD::Uniform u3(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 3, Vector<RID>({ linear_sampler, rsm_flux_tex }));
			RD::Uniform u4(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 4, Vector<RID>({ linear_sampler, rsm_normal_tex }));
			RD::Uniform u5(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 5, Vector<RID>({ nearest_sampler, rsm_depth_tex }));
			RD::Uniform u6(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 6, Vector<RID>({ linear_sampler, safe_prev_col }));
			RD::Uniform u7(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 7, Vector<RID>({ nearest_sampler, safe_prev_dep }));
			RD::Uniform u8(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 8, Vector<RID>({ probe_params_ubo }));

			RD::Uniform u9(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 10, Vector<RID>({ RendererRD::MaterialStorage::get_singleton()->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR, RSE::CANVAS_ITEM_TEXTURE_REPEAT_ENABLED), plate }));
			RID shader_rid = probe_shader.version_get_shader(probe_shader_version, 0);
			uset = uset_cache->get_cache(shader_rid, 0, u0, u1, u2, u3, u4, u5, u6, u7, u8, sampled(9, nearest_sampler, exposure), u9);
			const uint8_t slot = probe_uset_next[dst_idx] & 1u;
			probe_uset_next[dst_idx] = slot ^ 1u;
			probe_uset_cache[dst_idx][slot] = { safe_prev_col, safe_prev_dep, exposure, plate, uset };
		}

		pending_probe_uset = uset;
		current_ping = dst_idx;
		history_valid = true;
	}

	auto flush_world_probes = [&]() {
		if (pending_probe_uset.is_null()) {
			return;
		}
		RENDER_TIMESTAMP("GI World Probes");
		RD::ComputeListID cl = rd->compute_list_begin();
		rd->compute_list_bind_compute_pipeline(cl, probe_pipeline);
		rd->compute_list_bind_uniform_set(cl, pending_probe_uset, 0);
		rd->compute_list_dispatch_threads(cl, ANGE_GI_DIM_X, ANGE_GI_DIM_Y, gp.slice_update_range[1]);
		rd->compute_list_end();
		pending_probe_uset = RID();
		if (check_convergence) {
			ensure_convergence_pipeline();
			RID set = uset_cache->get_cache(probe_shader.version_get_shader(probe_shader_version, 1), 0,
					sampled(0, nearest_sampler, irradiance_l0_ping[0]), sampled(1, nearest_sampler, irradiance_l0_ping[1]),
					RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 2, convergence_buffer));
			rd->buffer_clear(convergence_buffer, 0, sizeof(uint32_t));
			cl = rd->compute_list_begin();
			rd->compute_list_bind_compute_pipeline(cl, convergence_pipeline);
			rd->compute_list_bind_uniform_set(cl, set, 0);
			rd->compute_list_dispatch_threads(cl, ANGE_GI_DIM_X, ANGE_GI_DIM_Y, ANGE_GI_TOTAL_Z - ANGE_GI_DIM_Z);
			rd->compute_list_end();
			comparison.instantiate();
			if (rd->buffer_get_data_async(convergence_buffer, callable_mp_static(&ProbeComparison::receive).bind(comparison)) != OK) {
				comparison.unref();
			}
		}
	};

	if (!p_enable_gi) {
		history_valid = false;
	}
	const StringName ctx = SNAME("ange_unified_gi");
	if ((!screen_trace && !radiance) || !depth_valid || (radiance && !prev_tex_ok) || p_rb.is_null()) {
		flush_world_probes();
		if (!screen_trace && !radiance && !p_water && p_rb.is_valid() && p_rb->has_texture(ctx, SNAME("depth_0"))) {
			p_rb->clear_context(ctx);
			r_screen_history.cache.clear();
		}
		r_screen_history.valid = false;
		return;
	}

	const bool pending = r_screen_history.cache.produced_depth.is_valid() &&
			r_screen_history.cache.produced_frame == r_screen_history.input_frame;
	// The pending world probe set can reference the old pyramid. Submit before
	// a quality change replaces those textures.
	flush_world_probes();
	prepare_pyramid(p_rb, r_screen_history, p_quality, radiance || p_water || pending, p_water || pending);
	auto &rc = r_screen_history.cache;
	const Size2i half = rc.half_size;
	const int levels = MIN(5, rc.levels);
	const bool use_guide = rc.use_guide;
	r_ubo.gi_cascade_scroll_offset[1][0] = float(half.x);
	r_ubo.gi_cascade_scroll_offset[1][1] = float(half.y);
	r_ubo.gi_cascade_scroll_offset[1][2] = 1.0f / float(half.x);
	r_ubo.gi_cascade_scroll_offset[2][0] = 1.0f / float(half.y);
	const bool need_denoise_mid = screen_trace && filter && !ao_only && p_quality.spatial_filter;

	uint32_t hist = r_screen_history.ping;
	uint32_t dst = 1 - hist;
	ScreenGiParamsCPU sp = {};
	const Projection inv_proj = r_screen_history.projection.inverse();
	copy_proj(r_screen_history.projection, sp.proj);
	copy_proj(inv_proj, sp.inv_proj);
	copy_proj(Projection(r_screen_history.camera), sp.camera_to_world);
	// get_cam_projection() includes the depth correction and the exact TAA jitter.
	const bool same_camera = r_screen_history.camera == r_screen_history.filtered_camera;
	const bool camera_stationary = same_camera && r_screen_history.projection == r_screen_history.filtered_projection;
	bool jitter_only = false;
	sp.camera_stationary = camera_stationary;
	if (!camera_stationary) {
		const Projection view_to_history(r_screen_history.filtered_camera.affine_inverse() * r_screen_history.camera);
		copy_proj(r_screen_history.filtered_projection * view_to_history, sp.view_to_history_clip);
		copy_depth_row(view_to_history, sp.history_depth_row);
		// A rigid inverse times the original transform can still have rounding
		// residue. Only substitute cz when the history transform is exactly identity.
		if (same_camera && view_to_history == Projection() && sp.proj[11] == -1.0f && sp.proj[15] == 0.0f &&
				sp.proj[1] == 0.0f && sp.proj[3] == 0.0f && sp.proj[4] == 0.0f && sp.proj[7] == 0.0f &&
				sp.proj[12] == 0.0f && sp.proj[13] == 0.0f) {
			Projection history = r_screen_history.filtered_projection;
			history.columns[2][0] = r_screen_history.projection.columns[2][0];
			history.columns[2][1] = r_screen_history.projection.columns[2][1];
			jitter_only = history == r_screen_history.projection;
		}
	}
	// Precompute affine UV -> view-space XY scale/bias for every mip level (valid for perspective, frustum, and ortho).
	const float uv_sx = 2.0f * inv_proj.columns[0][0];
	const float uv_sy = 2.0f * inv_proj.columns[1][1];
	const float uv_bx = inv_proj.columns[3][0] - inv_proj.columns[0][0];
	const float uv_by = inv_proj.columns[3][1] - inv_proj.columns[1][1];
	sp.uv_to_view_sb[0] = uv_sx;
	sp.uv_to_view_sb[1] = uv_sy;
	sp.uv_to_view_sb[2] = uv_bx;
	sp.uv_to_view_sb[3] = uv_by;
	for (int32_t l = 0; l < 5; l++) {
		const Size2i extent = rc.mip_extents[l];
		const int32_t ex = MAX(1, extent.x);
		const int32_t ey = MAX(1, extent.y);
		const float msx = uv_sx / float(ex);
		const float msy = uv_sy / float(ey);
		sp.mip_sb[l][0] = msx;
		sp.mip_sb[l][1] = msy;
		sp.mip_sb[l][2] = uv_bx + 0.5f * msx;
		sp.mip_sb[l][3] = uv_by + 0.5f * msy;
		sp.mip_size_hi[l][0] = ex;
		sp.mip_size_hi[l][1] = ey;
		sp.mip_size_hi[l][2] = ex - 1;
		sp.mip_size_hi[l][3] = ey - 1;
	}
	// With clip.w = cz, the history projection subtracts its column 2
	// offset from the current one. Keep the full path near texel boundaries.
	for (int axis = 0; jitter_only && axis < 2; axis++) {
		const float extent = float(sp.mip_size_hi[0][axis]);
		const float scale = sp.proj[axis * 5];
		const float offset = sp.proj[8 + axis];
		const float delta = 0.5f * (offset - sp.view_to_history_clip[8 + axis]);
		sp.history_uv[axis] = 1.0f / extent;
		sp.history_uv[2 + axis] = delta;
		// Bound the affine error across the row/column by its two endpoints.
		// Reserve 1/16 texel for float arithmetic and reciprocal rounding.
		jitter_only = extent <= 16384.0f && Math::abs(offset) <= 1.0f && Math::abs(scale) >= 1e-4f &&
				Math::abs(scale) <= 1e4f && Math::abs(delta * extent) <= 0.375f;
		for (float pixel : { 0.0f, extent - 1.0f }) {
			const double ndc = (double(pixel) * sp.mip_sb[0][axis] + sp.mip_sb[0][2 + axis]) * scale - offset;
			jitter_only = jitter_only && Math::abs((ndc * 0.5 + 0.5) * extent - (pixel + 0.5)) < 0.0625;
		}
	}
	sp.radius = CLAMP(p_ssao_radius * 1.6f, 0.4f, 4.0f);
	sp.feedback_gain = p_quality.screen_bounce ? 0.65f : 0.0f;
	sp.luminance_multiplier = lum_mult;
	sp.resolved_uv_offset[0] = r_screen_history.color_uv_offset.x;
	sp.resolved_uv_offset[1] = r_screen_history.color_uv_offset.y;
	// low(0): 2x2=4 pairs; medium(1): 2x4=8 pairs (33% faster mobile 60Hz); high(2): 3x6=18 pairs.
	sp.slice_count = p_quality.screen_quality >= 2 ? 3 : 2;
	DEV_ASSERT(sp.slice_count <= 4); // Scalar masks in gi_screen_probes.glsl.
	sp.step_count = 2 + p_quality.screen_quality * 2;
	sp.use_bent = p_quality.screen_bent_normal;
	sp.use_spatial_filter = p_quality.spatial_filter;
	const uint32_t signature = uint32_t(p_quality.screen_quality) | (p_quality.screen_bounce << 2) |
			(p_quality.screen_bent_normal << 3) | (p_quality.spatial_filter << 4) | (p_quality.temporal_filter << 5);
	sp.history_valid = p_quality.temporal_filter && r_screen_history.valid && r_screen_history.filter_signature == signature;
	r_screen_history.filter_signature = signature;
	sp.max_lod = levels - 1;
	ensure_screen_params_ubo();
	rd->buffer_update(screen_params_ubo, 0, sizeof(sp), &sp);

	FramebufferCacheRD *fb_cache = FramebufferCacheRD::get_singleton();
	const bool reuse = pending && rc.produced_depth == p_prev_depth_tex &&
			rc.produced_projection == r_screen_history.projection && rc.produced_slot == dst;
	if (pending && !reuse) {
		// A half-resolution history cannot be reduced again as a full-size input.
		r_screen_history.valid = false;
		return;
	}
	if (!reuse) {
		RENDER_TIMESTAMP("GI Screen Pyramid");
		reduce_pyramid(rc, dst, p_prev_depth_tex, radiance ? p_prev_color_tex : RID(), false, false, exposure, p_rb->get_prev_effective_internal_size());
	}
	rc.produced_depth = RID();
	r_screen.linear_depth = rc.depth_mip[dst][0];
	r_screen.quarter_depth = screen_trace && levels > 1 ? rc.depth_mip[dst][1] : RID();
	r_screen.radiance = radiance ? rc.radiance_tex[dst] : RID();
	r_screen_history.ping = dst;
	if (!screen_trace) {
		r_screen_history.valid = false;
		return;
	}
	// Render AFBC-compressed RG32UI surface_guide across all mip levels via lightweight fullscreen raster passes.
	RID guide;
	if (use_guide) {
		RENDER_TIMESTAMP("Unified: GI Screen Guide");
		guide = rc.guide_tex;
		const RID guide_sh = ensure_guide_shader();
		for (int g = 0; g < levels - int(rc.fused_guide); g++) {
			RID gset = rc.guide_uset[dst][g];
			if (gset.is_null() || !rd->uniform_set_is_valid(gset)) {
				const RD::Uniform params(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 4, screen_params_ubo);
				gset = uset_cache->get_cache(guide_sh, 0, sampled(1, nearest_sampler, rc.depth_mip[dst][g]), params);
				rc.guide_uset[dst][g] = gset;
			}
			RID g_fb = fb_cache->get_cache(rc.guide_mip[g]);
			RD::DrawListID dl = rd->draw_list_begin(g_fb, RD::DRAW_IGNORE_COLOR_ALL);
			rd->draw_list_bind_render_pipeline(dl, guide_pipeline.get_render_pipeline(RD::INVALID_ID, rd->framebuffer_get_format(g_fb)));
			rd->draw_list_bind_uniform_set(dl, gset, 0);
			const float inv_size[2] = { 1.0f / float(sp.mip_size_hi[g][0]), 1.0f / float(sp.mip_size_hi[g][1]) };
			int32_t push[4] = { g, 0, 0, 0 };
			memcpy(&push[1], inv_size, sizeof(inv_size));
			rd->draw_list_set_push_constant(dl, push, sizeof(push));
			rd->draw_list_draw(dl, false, 1, 3);
			rd->draw_list_end();
		}
	}
	const RID raw = rc.raw_gi_tex;
	const RID bent = ao_only ? RID() : rc.raw_bent_tex;
	const RID depth = rc.depth_tex[dst];
	const ScreenVariant screen_variant = ao_only ? SCREEN_AO_ONLY : (use_guide ? SCREEN_WITH_GUIDE : SCREEN_FULL);
	const RID screen_sh = ensure_screen_shader(screen_variant);
	RID screen_set = rc.screen_uset[dst];
	if (screen_set.is_null() || !rd->uniform_set_is_valid(screen_set)) {
		const RD::Uniform params(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 4, screen_params_ubo);
		if (ao_only) {
			screen_set = uset_cache->get_cache(screen_sh, 0,
					sampled(2, nearest_sampler, depth), params);
		} else if (use_guide) {
			screen_set = uset_cache->get_cache(screen_sh, 0,
					sampled(1, nearest_sampler, r_screen.radiance), params, sampled(5, nearest_sampler, guide));
		} else {
			screen_set = uset_cache->get_cache(screen_sh, 0,
					sampled(1, nearest_sampler, radiance ? r_screen.radiance : fallback_white_2d),
					sampled(2, nearest_sampler, depth), params);
		}
		rc.screen_uset[dst] = screen_set;
	}
	RENDER_TIMESTAMP("Unified: GI Screen Probes");
	{
		RID raw_fb = ao_only ? fb_cache->get_cache(raw) : fb_cache->get_cache(raw, bent);
		RD::DrawListID dl = rd->draw_list_begin(raw_fb, RD::DRAW_IGNORE_COLOR_ALL);
		// PipelineCacheRD expands each bit to a bool specialization constant of the same ID.
		// Zero selects the UBO fallback for any future sample counts.
		uint32_t probe_spec = (!ao_only && rc.water_layout) ? 1u << 8 : 0u;
		if ((sp.slice_count == 2 || sp.slice_count == 3) && (sp.step_count == 2 || sp.step_count == 4 || sp.step_count == 6)) {
			probe_spec |= 1u | (uint32_t(sp.slice_count == 3) << 1) | (uint32_t(sp.step_count == 4) << 2) |
					(uint32_t(sp.step_count == 6) << 3) | (uint32_t(sp.proj[2 * 4 + 3] == 0.0f) << 4) |
					(uint32_t(sp.use_bent != 0) << 5) | (uint32_t(sp.feedback_gain > 0.0f) << 6) |
					(uint32_t(sp.proj[11] == -1.0f && sp.proj[15] == 0.0f) << 7);
		}
		rd->draw_list_bind_render_pipeline(dl, screen_pipeline[screen_variant].get_render_pipeline(RD::INVALID_ID, rd->framebuffer_get_format(raw_fb), false, 0, probe_spec));
		rd->draw_list_bind_uniform_set(dl, screen_set, 0);
		rd->draw_list_draw(dl, false, 1, 3);
		rd->draw_list_end();
	}

	if (!filter) {
		r_screen.short_range = raw;
		r_screen.bent_normal = bent;
		r_screen_history.valid = false;
		return;
	}
	r_screen.short_range = rc.filtered_gi_tex[dst];
	if (!ao_only) {
		r_screen.bent_normal = rc.filtered_bent_tex[dst];
	}
	RENDER_TIMESTAMP("Unified: GI Screen Denoise");
	// PASS1 is always spatial and has no history. Only specialize the temporal variants.
	const uint32_t denoise_spec = 1u | (uint32_t(sp.use_spatial_filter != 0) << 1) |
			(uint32_t(sp.history_valid != 0) << 2) | (uint32_t(sp.history_valid && camera_stationary) << 3) |
			(uint32_t(sp.history_valid && jitter_only) << 4);
	if (ao_only) {
		const RID ao_denoise_sh = ensure_denoise_shader(DENOISE_AO_ONLY);
		RID p2_set = rc.denoise_p2_uset[dst];
		if (p2_set.is_null() || !rd->uniform_set_is_valid(p2_set)) {
			const RD::Uniform params(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 4, screen_params_ubo);
			p2_set = uset_cache->get_cache(ao_denoise_sh, 0,
					sampled(2, nearest_sampler, raw), params, sampled(5, nearest_sampler, r_screen.linear_depth),
					sampled(6, nearest_sampler, rc.filtered_gi_tex[hist]), sampled(8, nearest_sampler, rc.depth_mip[hist][0]));
			rc.denoise_p2_uset[dst] = p2_set;
		}
		RID dst_fb = fb_cache->get_cache(r_screen.short_range);
		RD::DrawListID dl = rd->draw_list_begin(dst_fb, RD::DRAW_IGNORE_COLOR_ALL);
		rd->draw_list_bind_render_pipeline(dl, denoise_pipeline[DENOISE_AO_ONLY].get_render_pipeline(RD::INVALID_ID, rd->framebuffer_get_format(dst_fb), false, 0, denoise_spec));
		rd->draw_list_bind_uniform_set(dl, p2_set, 0);
		rd->draw_list_draw(dl, false, 1, 3);
		rd->draw_list_end();
	} else {
		const DenoiseVariant p1_var = use_guide ? DENOISE_P1_GUIDE : DENOISE_P1_DEPTH;
		const DenoiseVariant p2_var = use_guide ? DENOISE_P2_GUIDE : DENOISE_P2_DEPTH;
		const RID guide_or_depth = use_guide ? guide : r_screen.linear_depth;
		if (need_denoise_mid) {
			const RID p1_sh = ensure_denoise_shader(p1_var);
			p_rb->begin_transient_group(RenderSceneBuffersRD::TRANSIENT_GROUP_GI);
			RID p1_set = rc.denoise_p1_uset[dst];
			if (p1_set.is_null() || !rd->uniform_set_is_valid(p1_set)) {
				const RD::Uniform params(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 4, screen_params_ubo);
				p1_set = uset_cache->get_cache(p1_sh, 0,
						sampled(2, nearest_sampler, raw), sampled(3, nearest_sampler, bent), params,
						sampled(5, nearest_sampler, guide_or_depth));
				rc.denoise_p1_uset[dst] = p1_set;
			}
			RID mid_fb = fb_cache->get_cache(rc.mid_gi_tex, rc.mid_bent_tex, rc.mid_sigma_tex);
			RD::DrawListID dl1 = rd->draw_list_begin(mid_fb, RD::DRAW_IGNORE_COLOR_ALL);
			rd->draw_list_bind_render_pipeline(dl1, denoise_pipeline[p1_var].get_render_pipeline(RD::INVALID_ID, rd->framebuffer_get_format(mid_fb)));
			rd->draw_list_bind_uniform_set(dl1, p1_set, 0);
			rd->draw_list_draw(dl1, false, 1, 3);
			rd->draw_list_end();
		}
		const RID p2_sh = ensure_denoise_shader(p2_var);
		RID p2_set = rc.denoise_p2_uset[dst];
		if (p2_set.is_null() || !rd->uniform_set_is_valid(p2_set)) {
			const RD::Uniform params(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 4, screen_params_ubo);
			const RID in_gi = need_denoise_mid ? rc.mid_gi_tex : raw;
			const RID in_bent = need_denoise_mid ? rc.mid_bent_tex : bent;
			const RID in_sigma = need_denoise_mid ? rc.mid_sigma_tex : fallback_white_2d;
			p2_set = uset_cache->get_cache(p2_sh, 0,
					sampled(0, nearest_sampler, in_sigma), sampled(2, nearest_sampler, in_gi), sampled(3, nearest_sampler, in_bent), params,
					sampled(5, nearest_sampler, guide_or_depth), sampled(6, nearest_sampler, rc.filtered_gi_tex[hist]),
					sampled(7, nearest_sampler, rc.filtered_bent_tex[hist]), sampled(8, nearest_sampler, rc.depth_mip[hist][0]));
			rc.denoise_p2_uset[dst] = p2_set;
		}
		RID dst_fb = fb_cache->get_cache(r_screen.short_range, r_screen.bent_normal);
		RD::DrawListID dl2 = rd->draw_list_begin(dst_fb, RD::DRAW_IGNORE_COLOR_ALL);
		rd->draw_list_bind_render_pipeline(dl2, denoise_pipeline[p2_var].get_render_pipeline(RD::INVALID_ID, rd->framebuffer_get_format(dst_fb), false, 0, denoise_spec));
		rd->draw_list_bind_uniform_set(dl2, p2_set, 0);
		rd->draw_list_draw(dl2, false, 1, 3);
		rd->draw_list_end();
	}
	r_screen_history.filtered_projection = r_screen_history.projection;
	r_screen_history.filtered_camera = r_screen_history.camera;
	r_screen_history.valid = true;
}

// Produce a five-level linear depth chain without overwriting GI or water history.
RID RealtimeHybridGI::prepare_transparent_depth(Ref<RenderSceneBuffersRD> p_rb, RID p_depth, const Projection &p_projection) {
	const Size2i half = p_rb->get_internal_size() / 2;
	if (half.x < 16 || half.y < 16 || p_depth.is_null()) {
		return RID();
	}
	initialize();
	ensure_screen_params_ubo();
	const StringName ctx = SNAME("ange_unified_gi");
	// Keep transparent depth independent of the water and temporal GI histories.
	const StringName slot = SNAME("transparent_depth");
	if (!p_rb->has_texture(ctx, slot)) {
		p_rb->create_texture(ctx, slot, RD::DATA_FORMAT_R32_SFLOAT, RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_STORAGE_BIT, RD::TEXTURE_SAMPLES_1, half, 1, 5);
	}
	RD *rd = RD::get_singleton();
	ScreenGiParamsCPU params = {};
	copy_proj(p_projection.inverse(), params.inv_proj);
	rd->buffer_update(screen_params_ubo, 0, sizeof(params), &params);
	RID source = p_depth;
	for (int level = 0; level < 5; level += 2) {
		const bool fused = level < 4;
		const int mode = fused ? 3 : 1;
		const RID shader = ensure_pyramid_shader(mode);
		const RID dst = p_rb->get_texture_slice(ctx, slot, 0, level);
		const RID last = fused ? p_rb->get_texture_slice(ctx, slot, 0, level + 1) : dst;
		const RD::Uniform image(RD::UNIFORM_TYPE_IMAGE, 0, dst);
		const RD::Uniform input(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 2, Vector<RID>({ nearest_sampler, source }));
		const RD::Uniform ubo(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 4, screen_params_ubo);
		auto *cache = UniformSetCacheRD::get_singleton();
		const RID set = fused ? cache->get_cache(shader, 0, image, input, ubo, RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 5, last))
							  : cache->get_cache(shader, 0, image, input, ubo);
		const Size2i size = p_rb->get_texture_slice_size(ctx, slot, level + int(fused));
		const Size2i output = p_rb->get_texture_slice_size(ctx, slot, level);
		const Size2i input_size = level ? p_rb->get_texture_slice_size(ctx, slot, level - 1) : p_rb->get_effective_internal_size();
		const int32_t push[4] = { output.x, output.y, input_size.x, input_size.y };
		RD::ComputeListID cl = rd->compute_list_begin();
		rd->compute_list_bind_compute_pipeline(cl, ensure_pyramid_pipeline(level == 0, mode));
		rd->compute_list_bind_uniform_set(cl, set, 0);
		rd->compute_list_set_push_constant(cl, push, sizeof(push));
		// Fused groups have 16x16 lanes producing 8x8 second-level cells.
		rd->compute_list_dispatch(cl, (size.x + 7) / 8, (size.y + 7) / 8, 1);
		rd->compute_list_end();
		source = last;
	}
	return p_rb->get_texture(ctx, slot);
}

void RealtimeHybridGI::light_local_fog(RID p_volumes, uint32_t p_count, const AngeUnifiedParamsUBO &p_view,
		const Color &p_ambient, RID p_distant_sky, bool p_has_probes) {
	if (!p_count) {
		return;
	}
	RD *rd = RD::get_singleton();
	if (fog_version.is_null()) {
		if (!fog_shader_initialized) {
			fog_shader.initialize({ "" });
			fog_shader_initialized = true;
		}
		fog_version = fog_shader.version_create();
		fog_pipeline = rd->compute_pipeline_create(fog_shader.version_get_shader(fog_version, 0));
	}
	struct alignas(16) Push {
		float cascade[3][4];
		float ambient[4];
		uint32_t count;
	} pc{};
	memcpy(pc.cascade, p_view.gi_cascade_origin_inv_step, sizeof(pc.cascade));
	for (int i = 0; i < 3; ++i) {
		pc.ambient[i] = p_ambient[i];
	}
	pc.count = p_count;
	pc.ambient[3] = p_has_probes && history_valid ? 1.0f : 0.0f;
	RID set = UniformSetCacheRD::get_singleton()->get_cache(fog_shader.version_get_shader(fog_version, 0), 0,
			RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 0, p_volumes),
			RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 1, Vector<RID>({ linear_sampler, get_irradiance_l0_texture() })),
			RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 2, Vector<RID>({ nearest_sampler, p_distant_sky })));
	auto cl = rd->compute_list_begin();
	rd->compute_list_bind_compute_pipeline(cl, fog_pipeline);
	rd->compute_list_bind_uniform_set(cl, set, 0);
	rd->compute_list_set_push_constant(cl, &pc, sizeof(pc));
	rd->compute_list_dispatch(cl, 1, 1, 1);
	rd->compute_list_end();
}

} // namespace RendererSceneRenderImplementation
