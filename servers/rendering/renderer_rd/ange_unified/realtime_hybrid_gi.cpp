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
#include "water_render_contract.h"
#include "servers/rendering/renderer_rd/framebuffer_cache_rd.h"
#include "servers/rendering/renderer_rd/renderer_scene_render_rd.h"

#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"
#include "servers/rendering/rendering_device.h"
#include "servers/rendering/rendering_server_globals.h"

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
};

struct alignas(16) ScreenGiParamsCPU {
	float proj[16];
	float inv_proj[16];
	float camera_to_world[16];
	float view_to_history_clip[16];
	float history_depth_row[4];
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
	int32_t linear_radiance;
	float uv_to_view_sb[4];
	float mip_sb[5][4];
	int32_t mip_size_hi[5][4];
};

static_assert(sizeof(ScreenGiParamsCPU) == 496);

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

void RealtimeHybridGI::initialize() {
	if (initialized) {
		return;
	}
	RD *rd = RD::get_singleton();

	// 1. 3D Toroidal World Radiance Clipmap textures (32 x 16 x 96).
	{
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

	// 2. 128x128 Directional RSM targets + Framebuffer.
	{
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

	// 3. Fallback 1x1 neutral Short-Range GI (RGB=0, AO=1).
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
		tf.format = RD::DATA_FORMAT_R8G8B8A8_SNORM;
		fallback_bent = rd->texture_create(tf, RD::TextureView(), { Vector<uint8_t>({ 0, 127, 0, 127 }) });
	}

	// 4. Compute pipelines & UBOs.
	{
		Vector<String> variants;
		variants.push_back("");
		probe_shader.initialize(variants);
		probe_shader_version = probe_shader.version_create();
		probe_pipeline = rd->compute_pipeline_create(probe_shader.version_get_shader(probe_shader_version, 0));
		probe_params_ubo = rd->uniform_buffer_create(sizeof(GiUpdateParamsCPU));

		pyramid_shader.initialize({ "", "#define DEPTH_ONLY\n", "#define FUSED_2MIP\n", "#define DEPTH_ONLY\n#define FUSED_2MIP\n", "#define FUSED_GUIDE\n" });
		ppr_shader.initialize({ "", "#define RESOLVE\n", "#define RESOLVE\n#define LIMIT_LAYERS\n" });
		ppr_version = ppr_shader.version_create();
		rt_supported = rd->has_feature(RD::SUPPORTS_RAY_QUERY);
		water_reflect_trace_shader.initialize({ "", "\n#define WATER_RAY_QUERY\n" },
				RendererSceneRenderRD::get_singleton()->is_using_radiance_octmap_array() ? "#define USE_RADIANCE_OCTMAP_ARRAY\n" : "", {}, { ShaderRD::DynamicBuffer::encode(0, 15) });
		water_reflect_trace_shader.set_variant_enabled(1, rt_supported);
		water_reflect_trace_version = water_reflect_trace_shader.version_create();
		if (rt_supported) {
			RID shader = water_reflect_trace_shader.version_get_shader(water_reflect_trace_version, 1);
			if (shader.is_valid()) {
				water_reflect_trace_rt_pipeline = rd->compute_pipeline_create(shader);
			}
			if (water_reflect_trace_rt_pipeline.is_null()) {
				WARN_PRINT_ONCE("Water ray query pipeline unavailable. Using Hi-Z and world voxels.");
				rt_supported = false;
				// ShaderRD invalidates the entire group if a single variant fails.
				water_reflect_trace_shader.version_free(water_reflect_trace_version);
				water_reflect_trace_shader.set_variant_enabled(1, false);
				water_reflect_trace_version = water_reflect_trace_shader.version_create();
			}
		}
		water_reflect_trace_pipeline = rd->compute_pipeline_create(water_reflect_trace_shader.version_get_shader(water_reflect_trace_version, 0));
		water_reflect_denoise_shader.initialize({ "" });
		water_reflect_denoise_version = water_reflect_denoise_shader.version_create();
		water_reflect_denoise_pipeline = rd->compute_pipeline_create(water_reflect_denoise_shader.version_get_shader(water_reflect_denoise_version, 0));
		water_caustics_shader.initialize({ "", "#define CAUSTIC_DOWNSAMPLE\n" });
		near_shader.initialize({ "" });
		water_underwater_godrays_shader.initialize({ "" });
		water_caustics_version = water_caustics_shader.version_create();
		water_underwater_godrays_version = water_underwater_godrays_shader.version_create();
		water_caustics_pipeline = rd->compute_pipeline_create(water_caustics_shader.version_get_shader(water_caustics_version, 0));
		water_caustics_mip_pipeline = rd->compute_pipeline_create(water_caustics_shader.version_get_shader(water_caustics_version, 1));
		water_underwater_godrays_pipeline = rd->compute_pipeline_create(water_underwater_godrays_shader.version_get_shader(water_underwater_godrays_version, 0));
		water_shafts_denoise_shader.initialize({ "" });
		water_shafts_denoise_version = water_shafts_denoise_shader.version_create();
		water_shafts_denoise_pipeline = rd->compute_pipeline_create(water_shafts_denoise_shader.version_get_shader(water_shafts_denoise_version, 0));
		for (int i = 0; i < 3; ++i) {
			ppr_pipeline[i] = rd->compute_pipeline_create(ppr_shader.version_get_shader(ppr_version, i));
		}
		pyramid_version = pyramid_shader.version_create();
		RD::PipelineSpecializationConstant first;
		first.type = RD::PIPELINE_SPECIALIZATION_CONSTANT_TYPE_BOOL;
		first.constant_id = 0;
		first.bool_value = true;
		for (int i = 0; i < 5; i++) {
			const RID shader = pyramid_shader.version_get_shader(pyramid_version, i);
			pyramid_pipeline[0][i] = rd->compute_pipeline_create(shader);
			pyramid_pipeline[1][i] = rd->compute_pipeline_create(shader, { first });
		}
		if (rd->texture_is_format_supported_for_usage(RD::DATA_FORMAT_R32G32B32A32_SFLOAT, RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT)) {
			guide_shader.initialize(variants);
			guide_version = guide_shader.version_create();
			guide_pipeline = rd->compute_pipeline_create(guide_shader.version_get_shader(guide_version, 0));
		}

		const String fp16_def = rd->has_feature(RD::SUPPORTS_HALF_FLOAT) ? "#define EXPLICIT_FP16\n" : "";
		const Vector<String> screen_variants = { "", "#define AO_ONLY\n", "#define USE_DEPTH_GUIDE\n" };
		denoise_shader.initialize(screen_variants, fp16_def);
		denoise_version = denoise_shader.version_create();
		for (int i = 0; i < SCREEN_VARIANT_COUNT; i++) {
			denoise_pipeline[i] = rd->compute_pipeline_create(denoise_shader.version_get_shader(denoise_version, i));
		}

		screen_shader.initialize(screen_variants, fp16_def);
		screen_shader_version = screen_shader.version_create();
		RD::PipelineSpecializationConstant linear;
		linear.type = RD::PIPELINE_SPECIALIZATION_CONSTANT_TYPE_BOOL;
		linear.constant_id = 0;
		linear.bool_value = true;
		for (int i = 0; i < SCREEN_VARIANT_COUNT; i++) {
			const RID shader = screen_shader.version_get_shader(screen_shader_version, i);
			screen_pipeline[0][i] = rd->compute_pipeline_create(shader);
			if (i != SCREEN_AO_ONLY) {
				screen_pipeline[1][i] = rd->compute_pipeline_create(shader, { linear });
			}
		}
		screen_params_ubo = rd->uniform_buffer_create(sizeof(ScreenGiParamsCPU));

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
	}

	initialized = true;
}

void RealtimeHybridGI::free() {
	if (!initialized) {
		return;
	}
	RD *rd = RD::get_singleton();
	for (RID id : { irradiance_l0_ping[0], irradiance_l0_ping[1], direction_l1_tex, rsm_flux_tex, rsm_normal_tex, rsm_depth_tex, fallback_white_2d, fallback_bent, denoise_pipeline[SCREEN_FULL], denoise_pipeline[SCREEN_AO_ONLY], denoise_pipeline[SCREEN_WITH_GUIDE], probe_pipeline, probe_params_ubo, screen_params_ubo, guide_pipeline, linear_sampler, nearest_sampler, water_mip_sampler, water_repeat_sampler }) {
		if (id.is_valid()) {
			rd->free_rid(id);
		}
	}
	for (auto &pipelines : screen_pipeline) {
		for (RID &pipeline : pipelines) {
			if (pipeline.is_valid()) {
				rd->free_rid(pipeline);
				pipeline = RID();
			}
		}
	}
	probe_params_ubo = RID();
	screen_params_ubo = RID();
	if (guide_version.is_valid()) {
		guide_shader.version_free(guide_version);
		guide_version = RID();
		guide_pipeline = RID();
	}
	if (ppr_bounds.is_valid()) {
		rd->free_rid(ppr_bounds);
		ppr_bounds = RID();
		ppr_bounds_capacity = 0;
	}
	ppr_shader.version_free(ppr_version); // Owns its dependent compute pipelines.
	water_reflect_trace_shader.version_free(water_reflect_trace_version);
	water_reflect_trace_rt_pipeline = RID();
	rt_supported = false;
	water_reflect_denoise_shader.version_free(water_reflect_denoise_version);
	// Version owns both pipelines. Per-viewport caustic views belong to RenderSceneBuffersRD.
	water_caustics_shader.version_free(water_caustics_version);
	if (near_version.is_valid()) {
		near_shader.version_free(near_version);
		rd->free_rid(near_buffer);
		near_version = near_pipeline = near_buffer = RID();
	}
	water_underwater_godrays_shader.version_free(water_underwater_godrays_version);
	water_shafts_denoise_shader.version_free(water_shafts_denoise_version);
	pyramid_shader.version_free(pyramid_version); // Frees both sets of dependent pipelines.
	denoise_shader.version_free(denoise_version);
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
	for (int d = 0; d < 2; d++) {
		probe_uset_next[d] = 0;
		for (int w = 0; w < 2; w++) {
			probe_uset_cache[d][w] = ProbeUsetEntry();
		}
	}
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
	return last_rsm_gi_epoch != RendererUtilities::get_gi_scene_mutation_epoch() && (p_frame & 7u) == 0u;
}

void RealtimeHybridGI::prepare_rsm_view(const Vector3 &p_cam_origin, const Vector3 &p_sun_dir, Projection &r_proj, Transform3D &r_xform) {
	const Vector3 z_axis = p_sun_dir.normalized();
	const Vector3 ref_up = (std::abs(z_axis.y) > 0.98f) ? Vector3(0.0f, 0.0f, 1.0f) : Vector3(0.0f, 1.0f, 0.0f);
	const Vector3 x_axis = ref_up.cross(z_axis).normalized();
	const Vector3 y_axis = z_axis.cross(x_axis).normalized();
	const Basis sun_basis(x_axis, y_axis, z_axis);

	// Snap to 2m grid over a 64m x 64m local GI domain around the camera (0.25m/texel @ 256x256 RSM).
	const Vector3 snapped(
			Math::floor(p_cam_origin.x * 0.5f + 0.5f) * 2.0f,
			Math::floor(p_cam_origin.y * 0.25f + 0.5f) * 4.0f,
			Math::floor(p_cam_origin.z * 0.5f + 0.5f) * 2.0f);
	constexpr float RSM_SPAN = 64.0f;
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
	last_rsm_gi_epoch = RendererUtilities::get_gi_scene_mutation_epoch();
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
	const int levels = water ? chain : screen_trace ? MIN(5, chain) : 1;
	const bool use_guide = p_quality.screen_bounce && filter && guide_pipeline.is_valid();
	ScreenGIHistory::CachedResources &rc = r_screen_history.cache;
	const bool cache_valid = rc.populated && rc.half_size == half && rc.levels == levels &&
			rc.water_layout == water && rc.use_guide == use_guide && rc.radiance == radiance && rc.screen_trace == screen_trace &&
			rc.ao_only == ao_only && rc.filter == filter && rd->texture_is_valid(rc.depth_tex[0]);
	if (!cache_valid) {
		const StringName surface_guide = SNAME("surface_guide");
		const StringName colors[] = { SNAME("radiance"), SNAME("water_radiance") };
		const StringName depths[] = { SNAME("depth_0"), SNAME("depth_1") };
		const StringName filtered_gi[] = { SNAME("gi_0"), SNAME("gi_1") };
		const StringName filtered_bent[] = { SNAME("bent_0"), SNAME("bent_1") };
		const StringName raw_gi = SNAME("raw_gi");
		const StringName raw_bent = SNAME("raw_bent");
		const uint32_t usage = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_STORAGE_BIT;
		if (rc.levels != levels || rc.water_layout != water || !p_rb->has_texture(ctx, depths[0]) || p_rb->get_texture_slice_size(ctx, depths[0], 0) != half ||
				p_rb->has_texture(ctx, surface_guide) != use_guide || p_rb->has_texture(ctx, colors[0]) != radiance ||
				p_rb->has_texture(ctx, raw_gi) != screen_trace || p_rb->has_texture(ctx, raw_bent) != (screen_trace && !ao_only) ||
				p_rb->has_texture(ctx, filtered_gi[0]) != (screen_trace && filter)) {
			p_rb->clear_context(ctx);
			auto allocate = [&](const StringName &p_name, RD::DataFormat p_format, int p_levels = 1) {
				p_rb->create_texture(ctx, p_name, p_format, usage, RD::TEXTURE_SAMPLES_1, half, 1, p_levels);
			};
			if (use_guide) {
				allocate(surface_guide, RD::DATA_FORMAT_R32G32B32A32_SFLOAT, MIN(5, levels));
			}
			if (radiance) {
				allocate(colors[0], RD::DATA_FORMAT_R16G16B16A16_SFLOAT, levels);
				if (water) allocate(colors[1], RD::DATA_FORMAT_R16G16B16A16_SFLOAT, levels);
			}
			if (screen_trace) {
				allocate(raw_gi, ao_only ? RD::DATA_FORMAT_R32_SFLOAT : RD::DATA_FORMAT_R16G16B16A16_SFLOAT);
				if (!ao_only) {
					allocate(raw_bent, RD::DATA_FORMAT_R8G8B8A8_SNORM);
				}
			}
			for (int i = 0; i < 2; i++) {
				allocate(depths[i], RD::DATA_FORMAT_R32_SFLOAT, levels);
				if (screen_trace && filter) {
					allocate(filtered_gi[i], ao_only ? RD::DATA_FORMAT_R32_SFLOAT : RD::DATA_FORMAT_R16G16B16A16_SFLOAT);
					if (!ao_only) {
						allocate(filtered_bent[i], RD::DATA_FORMAT_R8G8B8A8_SNORM);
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
				for (int l = 0; l < levels; ++l)
					rc.radiance_mip[slot][l] = p_rb->get_texture_slice(ctx, name, 0, l);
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
		rc.populated = true;
	}
}

void RealtimeHybridGI::reduce_pyramid(ScreenGIHistory::CachedResources &rc, uint32_t dst, RID src_z, RID src_color, bool water, bool full_water_hiz) {
	RD *rd = RD::get_singleton();
	auto *uset_cache = UniformSetCacheRD::get_singleton();
	const bool radiance = src_color.is_valid();
	auto &sets = water ? rc.water_sets : rc.gi_sets;
	if (sets.radiance != radiance) {
		sets = {};
		sets.radiance = radiance;
	}
	const bool screen_trace = rc.screen_trace;
	const bool use_guide = rc.use_guide;
	// GI reads up to mip 4. Water marches to mip 5 and trilinearly samples
	// radiance at roughness <= 0.42 times the original, full-chain max LOD.
	const int gi_max_lod = screen_trace ? MIN(4, rc.levels - 1) : 0;
	const int water_max_lod = MAX(5, int(Math::ceil(0.42f * (rc.levels - 1))));
	const int stop_mip = full_water_hiz ? rc.levels - 1 : (water ? MAX(gi_max_lod, water_max_lod) : gi_max_lod);
	const int levels = MIN(rc.levels, stop_mip + 1);
	const auto source = rd->texture_get_format(src_z);
	auto image = [](int p_binding, RID p_texture) { return RD::Uniform(RD::UNIFORM_TYPE_IMAGE, p_binding, p_texture); };
	auto sampled = [](int p_binding, RID p_sampler, RID p_texture) { return RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, p_binding, Vector<RID>({ p_sampler, p_texture })); };
	const int pyramid_mode = radiance ? 0 : 1;
	const int pyramid_fused_mode = pyramid_mode + 2;
	constexpr int PYRAMID_FUSED_GUIDE_MODE = 4;
	RID guide_sh;
	auto emit_guide_range = [&](RD::ComputeListID p_cl, int p_begin, int p_end) {
		p_end = MIN(p_end, 5);
		if (p_begin >= p_end) {
			return;
		}
		rd->compute_list_bind_compute_pipeline(p_cl, guide_pipeline);
		for (int g = p_begin; g < p_end; g++) {
			RID gset = rc.guide_uset[dst][g];
			if (gset.is_null() || !rd->uniform_set_is_valid(gset)) {
				if (guide_sh.is_null()) {
					guide_sh = guide_shader.version_get_shader(guide_version, 0);
				}
				const RD::Uniform params(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 4, screen_params_ubo);
				gset = uset_cache->get_cache(guide_sh, 0,
						image(0, rc.guide_mip[g]), sampled(1, nearest_sampler, rc.depth_mip[dst][g]), params);
				rc.guide_uset[dst][g] = gset;
			}
			const Size2i gext = rc.mip_extents[g];
			rd->compute_list_bind_uniform_set(p_cl, gset, 0);
			rd->compute_list_dispatch_threads(p_cl, gext.x, gext.y, 1);
		}
	};
	int ready_depth = 0;
	int guide_done = 0;
	// Fuse pairs of mip reductions in 16x16 (17x17 odd-tail-safe) LDS passes, interleave
	// completed depth mips' surface-guide passes into the next wave's ComputeList, and
	// fuse the final odd mip's guide generation directly into pyramid mode 4 (-1 GPU barrier).
	for (int32_t level = 0; level < levels;) {
		const RID z = rc.depth_mip[dst][level];
		const Size2i extent = rc.mip_extents[level];
		const Size2i src_extent = level == 0 ? Size2i(source.width, source.height) : rc.mip_extents[level - 1];
		const int32_t push[4] = { extent.x, extent.y, src_extent.x, src_extent.y };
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
					if (pe.src_z == src_z && (!radiance || pe.src_color == src_color) && pe.uset.is_valid() && rd->uniform_set_is_valid(pe.uset)) {
						set = pe.uset;
						break;
					}
				}
			} else if (sets.pyramid_uset[dst][level].is_valid() && rd->uniform_set_is_valid(sets.pyramid_uset[dst][level])) {
				set = sets.pyramid_uset[dst][level];
			}
			if (set.is_null()) {
				const RID pyramid_fused = pyramid_shader.version_get_shader(pyramid_version, pyramid_fused_mode);
				const RD::Uniform params(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 4, screen_params_ubo);
				if (radiance) {
					set = uset_cache->get_cache(pyramid_fused, 0, image(0, z), image(1, rc.radiance_mip[dst][level]),
							sampled(2, nearest_sampler, src_z), sampled(3, linear_sampler, src_color), params,
							image(5, z1), image(6, rc.radiance_mip[dst][level + 1]));
				} else {
					set = uset_cache->get_cache(pyramid_fused, 0, image(0, z), sampled(2, nearest_sampler, src_z), params, image(5, z1));
				}
				if (level == 0) {
					const uint8_t slot = sets.pyramid_l0_next[dst] & 1u;
					sets.pyramid_l0_next[dst] = slot ^ 1u;
					sets.pyramid_l0[dst][slot] = { src_z, radiance ? src_color : RID(), set };
				} else {
					sets.pyramid_uset[dst][level] = set;
				}
			}
			if (radiance) {
				src_color = rc.radiance_mip[dst][level + 1];
			}
			RD::ComputeListID cl = rd->compute_list_begin();
			rd->compute_list_bind_compute_pipeline(cl, pyramid_pipeline[level == 0][pyramid_fused_mode]);
			rd->compute_list_bind_uniform_set(cl, set, 0);
			rd->compute_list_set_push_constant(cl, push, sizeof(push));
			rd->compute_list_dispatch(cl, uint32_t((extent_next.x + 7) / 8), uint32_t((extent_next.y + 7) / 8), 1u);
			if (screen_trace && use_guide && guide_done < ready_depth) {
				emit_guide_range(cl, guide_done, ready_depth);
				guide_done = ready_depth;
			}
			rd->compute_list_end();
			src_z = z1;
			level += 2;
			ready_depth = level;
		} else {
			const bool can_fuse_guide = screen_trace && use_guide && radiance && (level == MIN(5, levels) - 1);
			const int active_mode = can_fuse_guide ? PYRAMID_FUSED_GUIDE_MODE : pyramid_mode;
			RID set;
			if (level == 0) {
				for (int w = 0; w < 2; w++) {
					const ScreenGIHistory::CachedResources::PyramidEntry &pe = sets.pyramid_l0[dst][w];
					if (pe.src_z == src_z && (!radiance || pe.src_color == src_color) && pe.uset.is_valid() && rd->uniform_set_is_valid(pe.uset)) {
						set = pe.uset;
						break;
					}
				}
			} else if (sets.pyramid_uset[dst][level].is_valid() && rd->uniform_set_is_valid(sets.pyramid_uset[dst][level])) {
				set = sets.pyramid_uset[dst][level];
			}
			if (set.is_null()) {
				const RID pyramid = pyramid_shader.version_get_shader(pyramid_version, active_mode);
				const RD::Uniform params(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 4, screen_params_ubo);
				if (can_fuse_guide) {
					set = uset_cache->get_cache(pyramid, 0, image(0, z), image(1, rc.radiance_mip[dst][level]),
							sampled(2, nearest_sampler, src_z), sampled(3, linear_sampler, src_color), params,
							image(7, rc.guide_mip[level]));
				} else if (radiance) {
					set = uset_cache->get_cache(pyramid, 0, image(0, z), image(1, rc.radiance_mip[dst][level]),
							sampled(2, nearest_sampler, src_z), sampled(3, linear_sampler, src_color), params);
				} else {
					set = uset_cache->get_cache(pyramid, 0, image(0, z), sampled(2, nearest_sampler, src_z), params);
				}
				if (level == 0) {
					const uint8_t slot = sets.pyramid_l0_next[dst] & 1u;
					sets.pyramid_l0_next[dst] = slot ^ 1u;
					sets.pyramid_l0[dst][slot] = { src_z, radiance ? src_color : RID(), set };
				} else {
					sets.pyramid_uset[dst][level] = set;
				}
			}
			if (radiance) {
				src_color = rc.radiance_mip[dst][level];
			}
			RD::ComputeListID cl = rd->compute_list_begin();
			rd->compute_list_bind_compute_pipeline(cl, pyramid_pipeline[level == 0][active_mode]);
			rd->compute_list_bind_uniform_set(cl, set, 0);
			rd->compute_list_set_push_constant(cl, push, sizeof(push));
			rd->compute_list_dispatch_threads(cl, extent.x, extent.y, 1);
			if (screen_trace && use_guide && guide_done < ready_depth) {
				emit_guide_range(cl, guide_done, ready_depth);
				guide_done = ready_depth;
			}
			rd->compute_list_end();
			src_z = z;
			level += 1;
			ready_depth = level;
			if (can_fuse_guide && guide_done == level - 1) {
				guide_done = level;
			}
		}
	}
	// Flush any remaining surface-guide mips not already interleaved/fused above (e.g. even mip counts).
	if (use_guide) {
		if (guide_done < MIN(5, levels)) {
			RD::ComputeListID cl = rd->compute_list_begin();
			emit_guide_range(cl, guide_done, levels);
			rd->compute_list_end();
		}
	}
}

void WaterReflectionBuffers::prepare(Ref<RenderSceneBuffersRD> rb, Size2i extent, int quality) {
	if (size == extent && tier == quality) return;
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
	const RD::Uniform raw(RD::UNIFORM_TYPE_IMAGE, 12, r.water_refl_raw);
	const RD::Uniform distance(RD::UNIFORM_TYPE_IMAGE, 13, r.water_refl_hit_dist);
	r.ray_query = rt.tlas.is_valid();
	RENDER_TIMESTAMP(r.ray_query ? "Water Reflect Trace (RT)" : "Water Reflect Trace (SSR)");
	if (r.ray_query) {
		const auto sky = rd->texture_get_format(rt.sky);
		const auto shadow = rd->texture_get_format(rt.shadow);
		push.sky_max_lod = (RendererSceneRenderRD::get_singleton()->is_using_radiance_octmap_array() ? sky.array_layers : sky.mipmaps) - 1;
		push.shadow_size = Size2i(shadow.width, shadow.height);
		dispatch(water_reflect_trace_rt_pipeline, sets->get_cache(water_reflect_trace_shader.version_get_shader(water_reflect_trace_version, 1), 0,
				voxels, volume, ubo, depth, camera, normal, hiz, radiance,
				RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 8, rt.sky), RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 9, rt.next_sky),
				RD::Uniform(RD::UNIFORM_TYPE_ACCELERATION_STRUCTURE, 10, rt.tlas), RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 11, rt.materials),
				raw, distance, RD::Uniform(RD::UNIFORM_TYPE_SAMPLER, 14, water_mip_sampler),
				RD::Uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER_DYNAMIC, 15, rt.scene), RD::Uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 16, rt.lights),
				sample(17, rt.shadow_sampler, rt.shadow), sample(18, linear_sampler, rt.probes), full, lake));
	} else {
		dispatch(water_reflect_trace_pipeline, sets->get_cache(water_reflect_trace_shader.version_get_shader(water_reflect_trace_version, 0), 0,
				voxels, volume, ubo, depth, camera, normal, hiz, radiance,
				RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 8, screen.linear_depth.is_valid() ? screen.linear_depth : fallback_white_2d),
				RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 9, screen.radiance.is_valid() ? screen.radiance : fallback_white_2d),
				RD::Uniform(RD::UNIFORM_TYPE_SAMPLER, 10, nearest_sampler), RD::Uniform(RD::UNIFORM_TYPE_SAMPLER, 11, linear_sampler), raw, distance, full, lake));
	}
	const uint32_t dst = 1 - r.ping;
	// Full-resolution shading may hit a thin surface missed by the prepass.
	// Zero alpha also rejects history on re-entry after an empty dispatch.
	rd->texture_clear(r.water_refl_history[dst], Color(0, 0, 0, 0), 0, 1, 0, 1);
	RENDER_TIMESTAMP("Water Reflect Denoise");
	dispatch(water_reflect_denoise_pipeline, sets->get_cache(water_reflect_denoise_shader.version_get_shader(water_reflect_denoise_version, 0), 0,
			ubo, depth, camera, normal, sample(6, nearest_sampler, r.water_refl_raw), sample(7, nearest_sampler, r.water_refl_hit_dist),
			sample(8, linear_sampler, r.water_refl_history[r.ping]), RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 9, r.water_refl_history[dst])));
	r.ping = dst;
	r.frame = cache.produced_frame;
	return r.water_refl_history[dst];
}

RID RealtimeHybridGI::project_water_profile(RID unified, const WaterNearSource &source, Vector2 eye, float time) {
	auto *rd = RD::get_singleton();
	if (near_version.is_null()) {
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
		for (int j = 0; j < 3; ++j) pc.rows[i][j] = camera.basis[i][j];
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
	const StringName ctx = SNAME("ange_water_caustics");
	const StringName name = SNAME("water_caustics_map");
	if (rb->has_texture(ctx, name) && rb->get_texture_slice_size(ctx, name, 0).x != size) rb->clear_context(ctx);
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
	if (pc.bound_count) {
		const uint32_t bytes = layer_bounds.size() * sizeof(float);
		if (bytes > ppr_bounds_capacity) {
			if (ppr_bounds.is_valid()) rd->free_rid(ppr_bounds);
			ppr_bounds_capacity = Math::next_power_of_2(bytes);
			ppr_bounds = rd->storage_buffer_create(ppr_bounds_capacity);
		}
		rd->buffer_update(ppr_bounds, 0, bytes, layer_bounds.ptr());
	}
	for (int pass = 0; pass < 2; ++pass) {
		const int variant = pass == 1 && pc.bound_count ? 2 : pass;
		RID &set = history.cache.ppr_sets[cache.produced_slot][variant];
		// Layer-filtered PPR reads the current attachment before water writes it.
		// Its source and depth ping may change independently of the pyramid slot.
		if (variant == 2 || set.is_null() || !rd->uniform_set_is_valid(set)) {
			const RID shader = ppr_shader.version_get_shader(ppr_version, variant);
			const RD::Uniform target(RD::UNIFORM_TYPE_IMAGE, 0, winners);
			const RD::Uniform depth(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 1, {nearest_sampler, cache.depth_mip[cache.produced_slot][0]});
			const RD::Uniform params(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 4, screen_params_ubo);
			auto *sets = UniformSetCacheRD::get_singleton();
			if (pass == 0) {
				set = sets->get_cache(shader, 0, target, depth, params);
			} else if (variant == 2) {
				set = sets->get_cache(shader, 0, target, depth,
						RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 2, { nearest_sampler, rb->get_internal_texture() }),
						RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 3, reflection), params,
						RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 5, ppr_bounds),
						RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 6, { nearest_sampler, cache.produced_depth }));
			} else {
				set = sets->get_cache(shader, 0, target, depth,
						RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 2, {linear_sampler, cache.radiance_mip[cache.produced_slot][0]}),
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
	sp.linear_radiance = 1;
	sp.history_valid = m1_valid;
	RD::get_singleton()->buffer_update(screen_params_ubo, 0, sizeof(sp), &sp);
	reduce_pyramid(rc, slot, saved_depth.is_valid() ? saved_depth : rb->get_depth_texture(), rb->get_internal_texture(), true, full_water_hiz);
	rc.produced_frame = frame;
	rc.produced_slot = slot;
	rc.produced_projection = projection;
	rc.produced_depth = saved_depth; // Stable after hardware depth becomes the water attachment.
}

void RealtimeHybridGI::update_world_and_screen_probes(
		Ref<RenderSceneBuffersRD> p_rb,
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

		prev_cascade_origins[c] = min_corner;
	}
	// Default screen GI dimensions matching fallback_white_2d (2x2); overwritten below when active.
	r_ubo.gi_cascade_scroll_offset[1][0] = 2.0f;
	r_ubo.gi_cascade_scroll_offset[1][1] = 2.0f;
	r_ubo.gi_cascade_scroll_offset[1][2] = 0.5f;
	r_ubo.gi_cascade_scroll_offset[2][0] = 0.5f;

	const bool depth_valid = p_prev_frame_valid && p_prev_depth_tex.is_valid();
	// Switching Flora resolve paths can replace scene color while the depth history is still valid.
	const bool prev_tex_ok = depth_valid && rd->texture_is_valid(p_prev_color_tex);
	const bool screen_trace = p_quality.screen_ao || p_quality.screen_bounce || p_quality.screen_bent_normal;
	const bool radiance = p_quality.screen_bounce || p_world_reflections;
	const bool ao_only = p_quality.screen_ao && !p_quality.screen_bounce && !p_quality.screen_bent_normal;
	const bool filter = p_quality.spatial_filter || p_quality.temporal_filter;
	const float lum_mult = r_screen_history.luminance_multiplier;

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
	if (p_enable_gi) {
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

		// Full 96-slice update (32x16x96 = 49,152 probes = 768 workgroups, <0.25ms on mobile/M-series!)
		gp.slice_update_range[0] = 0;
		gp.slice_update_range[1] = int32_t(ANGE_GI_TOTAL_Z);
		gp.slice_update_range[2] = sun_jumped ? 1 : 0;
		const Projection &sp_proj = r_screen_history.projection;
		const float sv_z_len2 = source_view.columns[0][2] * source_view.columns[0][2] +
				source_view.columns[1][2] * source_view.columns[1][2] +
				source_view.columns[2][2] * source_view.columns[2][2];
		const bool persp_view_z_ok = sp_proj.columns[0][3] == 0.0f && sp_proj.columns[1][3] == 0.0f &&
				sp_proj.columns[2][3] == -1.0f && sp_proj.columns[3][3] == 0.0f && sv_z_len2 <= 1.0002f;
		gp.slice_update_range[3] = persp_view_z_ok ? 1 : 0;

		rd->buffer_update(probe_params_ubo, 0, sizeof(GiUpdateParamsCPU), &gp);

		RID safe_prev_col = prev_tex_ok ? p_prev_color_tex : fallback_white_2d;
		RID safe_prev_dep = prev_tex_ok ? p_prev_depth_tex : fallback_white_2d;

		RID uset;
		for (int w = 0; w < 2; w++) {
			const ProbeUsetEntry &ce = probe_uset_cache[dst_idx][w];
			if (ce.prev_col == safe_prev_col && ce.prev_dep == safe_prev_dep && ce.uset.is_valid() && rd->uniform_set_is_valid(ce.uset)) {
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

			RID shader_rid = probe_shader.version_get_shader(probe_shader_version, 0);
			uset = uset_cache->get_cache(shader_rid, 0, u0, u1, u2, u3, u4, u5, u6, u7, u8);
			const uint8_t slot = probe_uset_next[dst_idx] & 1u;
			probe_uset_next[dst_idx] = slot ^ 1u;
			probe_uset_cache[dst_idx][slot] = { safe_prev_col, safe_prev_dep, uset };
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
		rd->compute_list_dispatch_threads(cl, ANGE_GI_DIM_X, ANGE_GI_DIM_Y, ANGE_GI_TOTAL_Z);
		rd->compute_list_end();
		pending_probe_uset = RID();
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

	uint32_t hist = r_screen_history.ping;
	uint32_t dst = 1 - hist;
	ScreenGiParamsCPU sp = {};
	const Projection inv_proj = r_screen_history.projection.inverse();
	copy_proj(r_screen_history.projection, sp.proj);
	copy_proj(inv_proj, sp.inv_proj);
	copy_proj(Projection(r_screen_history.camera), sp.camera_to_world);
	const Projection view_to_history(r_screen_history.filtered_camera.affine_inverse() * r_screen_history.camera);
	copy_proj(r_screen_history.filtered_projection * view_to_history, sp.view_to_history_clip);
	copy_depth_row(view_to_history, sp.history_depth_row);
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
	sp.radius = CLAMP(p_ssao_radius * 1.6f, 0.4f, 4.0f);
	sp.feedback_gain = p_quality.screen_bounce ? 0.65f : 0.0f;
	sp.luminance_multiplier = lum_mult;
	sp.resolved_uv_offset[0] = r_screen_history.color_uv_offset.x;
	sp.resolved_uv_offset[1] = r_screen_history.color_uv_offset.y;
	sp.slice_count = p_quality.screen_quality == 0 ? 2 : 3;
	sp.step_count = 2 + p_quality.screen_quality * 2;
	sp.use_bent = p_quality.screen_bent_normal;
	sp.use_spatial_filter = p_quality.spatial_filter;
	const uint32_t signature = uint32_t(p_quality.screen_quality) | (p_quality.screen_bounce << 2) |
			(p_quality.screen_bent_normal << 3) | (p_quality.spatial_filter << 4) | (p_quality.temporal_filter << 5);
	sp.history_valid = p_quality.temporal_filter && r_screen_history.valid && r_screen_history.filter_signature == signature;
	r_screen_history.filter_signature = signature;
	sp.max_lod = levels - 1;
	sp.linear_radiance = rc.water_layout;
	rd->buffer_update(screen_params_ubo, 0, sizeof(sp), &sp);

	auto image = [](int p_binding, RID p_texture) { return RD::Uniform(RD::UNIFORM_TYPE_IMAGE, p_binding, p_texture); };
	auto sampled = [](int p_binding, RID p_sampler, RID p_texture) { return RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, p_binding, Vector<RID>({ p_sampler, p_texture })); };
	const bool reuse = pending && rc.produced_depth == p_prev_depth_tex &&
			rc.produced_projection == r_screen_history.projection && rc.produced_slot == dst;
	if (pending && !reuse) {
		// A half-resolution history cannot be reduced again as a full-size input.
		r_screen_history.valid = false;
		return;
	}
	if (!reuse) {
		RENDER_TIMESTAMP("GI Screen Pyramid");
		reduce_pyramid(rc, dst, p_prev_depth_tex, radiance ? p_prev_color_tex : RID(), false, false);
	}
	rc.produced_depth = RID();
	r_screen.linear_depth = rc.depth_mip[dst][0];
	r_screen.radiance = radiance ? rc.radiance_tex[dst] : RID();
	r_screen_history.ping = dst;
	if (!screen_trace) {
		r_screen_history.valid = false;
		return;
	}
	const RID guide = rc.guide_tex;
	const RID raw = rc.raw_gi_tex;
	const RID bent = ao_only ? RID() : rc.raw_bent_tex;
	const RID depth = rc.depth_tex[dst];
	auto dispatch = [&](RID p_pipeline, RID p_set) {
		RD::ComputeListID cl = rd->compute_list_begin();
		rd->compute_list_bind_compute_pipeline(cl, p_pipeline);
		rd->compute_list_bind_uniform_set(cl, p_set, 0);
		rd->compute_list_dispatch_threads(cl, half.x, half.y, 1);
		rd->compute_list_end();
	};
	const ScreenVariant screen_variant = ao_only ? SCREEN_AO_ONLY : (use_guide ? SCREEN_WITH_GUIDE : SCREEN_FULL);
	RID screen_set = rc.screen_uset[dst];
	if (screen_set.is_null() || !rd->uniform_set_is_valid(screen_set)) {
		const RD::Uniform params(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 4, screen_params_ubo);
		if (ao_only) {
			screen_set = uset_cache->get_cache(screen_shader.version_get_shader(screen_shader_version, SCREEN_AO_ONLY), 0,
					image(0, raw), sampled(2, nearest_sampler, depth), params);
		} else if (use_guide) {
			screen_set = uset_cache->get_cache(screen_shader.version_get_shader(screen_shader_version, SCREEN_WITH_GUIDE), 0,
					image(0, raw), sampled(1, nearest_sampler, r_screen.radiance), sampled(2, nearest_sampler, depth), image(3, bent),
					params, sampled(5, nearest_sampler, guide));
		} else {
			screen_set = uset_cache->get_cache(screen_shader.version_get_shader(screen_shader_version, SCREEN_FULL), 0,
					image(0, raw), sampled(1, nearest_sampler, rc.radiance ? rc.radiance_tex[dst] : fallback_white_2d),
					sampled(2, nearest_sampler, depth), image(3, bent), params);
		}
		rc.screen_uset[dst] = screen_set;
	}
	RENDER_TIMESTAMP("GI Screen Probes");
	dispatch(screen_pipeline[!ao_only && rc.water_layout][screen_variant], screen_set);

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
	RID denoise_set = rc.denoise_uset[dst];
	if (denoise_set.is_null() || !rd->uniform_set_is_valid(denoise_set)) {
		const RD::Uniform params(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 4, screen_params_ubo);
		if (ao_only) {
			denoise_set = uset_cache->get_cache(denoise_shader.version_get_shader(denoise_version, SCREEN_AO_ONLY), 0,
					image(0, r_screen.short_range), sampled(2, nearest_sampler, raw), params, sampled(5, nearest_sampler, r_screen.linear_depth),
					sampled(6, nearest_sampler, rc.filtered_gi_tex[hist]), sampled(8, nearest_sampler, rc.depth_mip[hist][0]));
		} else {
			denoise_set = uset_cache->get_cache(denoise_shader.version_get_shader(denoise_version, screen_variant), 0,
					image(0, r_screen.short_range), image(1, r_screen.bent_normal),
					sampled(2, nearest_sampler, raw), sampled(3, nearest_sampler, bent), params,
					sampled(5, nearest_sampler, use_guide ? guide : r_screen.linear_depth), sampled(6, nearest_sampler, rc.filtered_gi_tex[hist]),
					sampled(7, nearest_sampler, rc.filtered_bent_tex[hist]), sampled(8, nearest_sampler, rc.depth_mip[hist][0]));
		}
		rc.denoise_uset[dst] = denoise_set;
	}
	RENDER_TIMESTAMP("GI Screen Denoise");
	dispatch(denoise_pipeline[screen_variant], denoise_set);
	r_screen_history.filtered_projection = r_screen_history.projection;
	r_screen_history.filtered_camera = r_screen_history.camera;
	r_screen_history.valid = true;
}

} // namespace RendererSceneRenderImplementation
