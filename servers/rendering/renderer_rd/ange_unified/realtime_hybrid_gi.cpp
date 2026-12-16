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
#include "servers/rendering/renderer_rd/framebuffer_cache_rd.h"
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
	float prev_depth_uv_scale[2];
	float color_uv_offset[2];
};

static_assert(sizeof(GiUpdateParamsCPU) == 448);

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
	int32_t padding;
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

	// 4. Compute/raster pipelines & UBOs.
	{
		Vector<String> variants;
		variants.push_back("");
		probe_shader.initialize({ "", "#define CHECK_CONVERGENCE\n" });
		probe_shader_version = probe_shader.version_create();
		probe_pipeline = rd->compute_pipeline_create(probe_shader.version_get_shader(probe_shader_version, 0));
		convergence_pipeline = rd->compute_pipeline_create(probe_shader.version_get_shader(probe_shader_version, 1));
		convergence_buffer = rd->storage_buffer_create(sizeof(uint32_t));
		probe_params_ubo = rd->uniform_buffer_create(sizeof(GiUpdateParamsCPU));

		const String fp16_def = rd->has_feature(RD::SUPPORTS_HALF_FLOAT) ? "#define EXPLICIT_FP16\n" : "";
		use_packed_radiance = rd->texture_is_format_supported_for_usage(RD::DATA_FORMAT_B10G11R11_UFLOAT_PACK32,
				RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT);
		use_packed_sigma = rd->texture_is_format_supported_for_usage(RD::DATA_FORMAT_B10G11R11_UFLOAT_PACK32,
				RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT);
		const String pyramid_base_def = fp16_def + (use_packed_radiance ? "#define RADIANCE_FORMAT r11f_g11f_b10f\n" : "#define RADIANCE_FORMAT rgba16f\n");
		pyramid_shader.initialize({ "", "#define DEPTH_ONLY\n", "#define FUSED_2MIP\n", "#define DEPTH_ONLY\n#define FUSED_2MIP\n" }, pyramid_base_def);
		pyramid_version = pyramid_shader.version_create();
		for (int i = 0; i < 4; i++) {
			pyramid_pipeline[i] = rd->compute_pipeline_create(pyramid_shader.version_get_shader(pyramid_version, i));
		}
		guide_supported = rd->texture_is_format_supported_for_usage(RD::DATA_FORMAT_R32G32_UINT,
				RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT);
		if (guide_supported) {
			guide_shader.initialize(variants);
			guide_version = guide_shader.version_create();
			guide_pipeline.setup(guide_shader.version_get_shader(guide_version, 0), RD::RENDER_PRIMITIVE_TRIANGLES, {}, {}, {}, RD::PipelineColorBlendState::create_disabled(1), 0);
		}

		const Vector<String> denoise_variants = {
			"#define PASS1\n",
			"#define PASS1\n#define USE_DEPTH_GUIDE\n",
			"#define PASS2\n",
			"#define PASS2\n#define USE_DEPTH_GUIDE\n",
			"#define AO_ONLY\n",
		};
		denoise_shader.initialize(denoise_variants, fp16_def);
		denoise_version = denoise_shader.version_create();
		for (int i = 0; i < DENOISE_VARIANT_COUNT; i++) {
			const int mrt_count = (i == DENOISE_AO_ONLY) ? 1 : ((i == DENOISE_P1_DEPTH || i == DENOISE_P1_GUIDE) ? 3 : 2);
			denoise_pipeline[i].setup(denoise_shader.version_get_shader(denoise_version, i), RD::RENDER_PRIMITIVE_TRIANGLES, {}, {}, {}, RD::PipelineColorBlendState::create_disabled(mrt_count), 0);
		}

		const Vector<String> screen_variants = { "", "#define AO_ONLY\n", "#define USE_DEPTH_GUIDE\n" };
		screen_shader.initialize(screen_variants, fp16_def);
		screen_shader_version = screen_shader.version_create();
		for (int i = 0; i < SCREEN_VARIANT_COUNT; i++) {
			RD::PipelineColorBlendState blend = RD::PipelineColorBlendState::create_disabled(i == SCREEN_AO_ONLY ? 1 : 2);
			screen_pipeline[i].setup(screen_shader.version_get_shader(screen_shader_version, i), RD::RENDER_PRIMITIVE_TRIANGLES, {}, {}, {}, blend, 0);
		}
		screen_params_ubo = rd->uniform_buffer_create(sizeof(ScreenGiParamsCPU));

		RD::SamplerState ss_lin;
		ss_lin.mag_filter = RD::SAMPLER_FILTER_LINEAR;
		ss_lin.min_filter = RD::SAMPLER_FILTER_LINEAR;
		linear_sampler = rd->sampler_create(ss_lin);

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
	for (int i = 0; i < SCREEN_VARIANT_COUNT; i++) {
		screen_pipeline[i].clear();
	}
	for (int i = 0; i < DENOISE_VARIANT_COUNT; i++) {
		denoise_pipeline[i].clear();
	}
	guide_pipeline.clear();
	for (RID id : { irradiance_l0_ping[0], irradiance_l0_ping[1], direction_l1_tex, rsm_flux_tex, rsm_normal_tex, rsm_depth_tex, fallback_white_2d, fallback_exposure_2d, fallback_bent, pyramid_pipeline[0], pyramid_pipeline[1], pyramid_pipeline[2], pyramid_pipeline[3], probe_pipeline, convergence_pipeline, convergence_buffer, probe_params_ubo, screen_params_ubo, linear_sampler, nearest_sampler }) {
		if (id.is_valid()) {
			rd->free_rid(id);
		}
	}
	probe_params_ubo = RID();
	screen_params_ubo = RID();
	if (guide_version.is_valid()) {
		guide_shader.version_free(guide_version);
		guide_version = RID();
	}
	guide_supported = false;
	pyramid_shader.version_free(pyramid_version);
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
	fallback_exposure_2d = RID();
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
	last_rsm_epoch = RendererUtilities::get_rsm_mutation_epoch();
	rsm_generation++;
	rsm_valid = true;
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
		bool p_prev_frame_valid,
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

		origins_unchanged = origins_unchanged && prev_cascade_origins[c] == min_corner;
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
		const uint64_t gi_epoch = RendererUtilities::get_gi_scene_mutation_epoch();
		const bool steady = !sun_jumped && origins_unchanged && probe_rsm_generation == rsm_generation &&
				probe_rsm_valid == rsm_valid && probe_gi_epoch == gi_epoch && probe_sun_dir == p_sun_dir &&
				probe_sun_color == p_sun_illuminance && probe_sky_top == p_sky_zenith && probe_sky_ground == p_sky_ground &&
				probe_rays == p_quality.world_rays && probe_reflections == p_world_reflections;
		if (!steady) {
			// A pending readback owns its own reference and cannot re-enable
			// skipping after any input changes or after destruction.
			comparison.unref();
			steady_frames = 0;
			probe_rsm_generation = rsm_generation;
			probe_rsm_valid = rsm_valid;
			probe_gi_epoch = gi_epoch;
			probe_sun_dir = p_sun_dir;
			probe_sun_color = p_sun_illuminance;
			probe_sky_top = p_sky_zenith;
			probe_sky_ground = p_sky_ground;
			probe_rays = p_quality.world_rays;
			probe_reflections = p_world_reflections;
		} else if (comparison.is_null() || !comparison->equal) {
			steady_frames++;
			check_convergence = steady_frames % 64u == 0u;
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
			if (ce.prev_col == safe_prev_col && ce.prev_dep == safe_prev_dep && ce.exposure == exposure && ce.uset.is_valid() && rd->uniform_set_is_valid(ce.uset)) {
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
			uset = uset_cache->get_cache(shader_rid, 0, u0, u1, u2, u3, u4, u5, u6, u7, u8, sampled(9, nearest_sampler, exposure));
			const uint8_t slot = probe_uset_next[dst_idx] & 1u;
			probe_uset_next[dst_idx] = slot ^ 1u;
			probe_uset_cache[dst_idx][slot] = { safe_prev_col, safe_prev_dep, exposure, uset };
		}

		pending_probe_uset = uset;
		current_ping = dst_idx;
		history_valid = true;
	}

	auto flush_world_probes = [&]() {
		if (pending_probe_uset.is_null()) {
			return;
		}
		RD::ComputeListID cl = rd->compute_list_begin();
		rd->compute_list_bind_compute_pipeline(cl, probe_pipeline);
		rd->compute_list_bind_uniform_set(cl, pending_probe_uset, 0);
		rd->compute_list_dispatch_threads(cl, ANGE_GI_DIM_X, ANGE_GI_DIM_Y, gp.slice_update_range[1]);
		rd->compute_list_end();
		pending_probe_uset = RID();
		if (check_convergence) {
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
		if (!screen_trace && !radiance && p_rb.is_valid() && p_rb->has_texture(ctx, SNAME("depth_0"))) {
			p_rb->clear_context(ctx);
			r_screen_history.cache.clear();
		}
		r_screen_history.valid = false;
		return;
	}

	const Size2i size = p_rb->get_internal_size();
	const Size2i half(MAX(1, size.x / 2), MAX(1, size.y / 2));
	r_ubo.gi_cascade_scroll_offset[1][0] = float(half.x);
	r_ubo.gi_cascade_scroll_offset[1][1] = float(half.y);
	r_ubo.gi_cascade_scroll_offset[1][2] = 1.0f / float(half.x);
	r_ubo.gi_cascade_scroll_offset[2][0] = 1.0f / float(half.y);
	const int levels = screen_trace ? MIN(5, Image::get_image_required_mipmaps(half.x, half.y, Image::FORMAT_RF) + 1) : 1;
	const bool use_guide = p_quality.screen_bounce && filter && guide_supported;
	const bool need_denoise_mid = screen_trace && filter && !ao_only && p_quality.spatial_filter;
	ScreenGIHistory::CachedResources &rc = r_screen_history.cache;
	const bool cache_valid = rc.populated && rc.half_size == half && rc.levels == levels &&
			rc.use_guide == use_guide && rc.radiance == radiance && rc.screen_trace == screen_trace &&
			rc.ao_only == ao_only && rc.filter == filter && rc.spatial_filter == p_quality.spatial_filter && rd->texture_is_valid(rc.depth_tex[0]);
	if (!cache_valid) {
		const StringName surface_guide = SNAME("surface_guide");
		const StringName colors = SNAME("radiance");
		const StringName depths[] = { SNAME("depth_0"), SNAME("depth_1") };
		const StringName filtered_gi[] = { SNAME("gi_0"), SNAME("gi_1") };
		const StringName filtered_bent[] = { SNAME("bent_0"), SNAME("bent_1") };
		const StringName raw_gi = SNAME("raw_gi");
		const StringName raw_bent = SNAME("raw_bent");
		const StringName mid_gi = SNAME("mid_gi");
		const StringName mid_bent = SNAME("mid_bent");
		const StringName mid_sigma = SNAME("mid_sigma");
		const uint32_t usage = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_STORAGE_BIT;
		const uint32_t raster_usage = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT;
		if (!p_rb->has_texture(ctx, depths[0]) || p_rb->get_texture_slice_size(ctx, depths[0], 0) != half ||
				p_rb->has_texture(ctx, surface_guide) != use_guide || p_rb->has_texture(ctx, colors) != radiance ||
				p_rb->has_texture(ctx, raw_gi) != screen_trace || p_rb->has_texture(ctx, raw_bent) != (screen_trace && !ao_only) ||
				p_rb->has_texture(ctx, filtered_gi[0]) != (screen_trace && filter) ||
				p_rb->has_texture(ctx, mid_gi) != need_denoise_mid) {
			p_rb->clear_context(ctx);
			auto allocate = [&](const StringName &p_name, RD::DataFormat p_format, int p_levels = 1, uint32_t p_usage = usage) {
				p_rb->create_texture(ctx, p_name, p_format, p_usage, RD::TEXTURE_SAMPLES_1, half, 1, p_levels);
			};
			auto allocate_transient = [&](const StringName &p_name, RD::DataFormat p_format) {
				p_rb->create_transient_texture(ctx, p_name, RenderSceneBuffersRD::TRANSIENT_GROUP_GI, p_format, raster_usage, RD::TEXTURE_SAMPLES_1, half, 1, 1);
			};
			if (use_guide) {
				// Raster COLOR_ATTACHMENT_BIT (no STORAGE_BIT) unlocks Mali AFBC / Adreno UBWC on all 5 RG32UI surface_guide mips.
				allocate(surface_guide, RD::DATA_FORMAT_R32G32_UINT, levels, raster_usage);
			}
			if (radiance) {
				// Tone compression caps luminance at 16. Saturated blue can reach 16 / 0.0722.
				allocate(colors, use_packed_radiance ? RD::DATA_FORMAT_B10G11R11_UFLOAT_PACK32 : RD::DATA_FORMAT_R16G16B16A16_SFLOAT, levels);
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
		rc.half_size = half;
		rc.levels = levels;
		rc.use_guide = use_guide;
		rc.radiance = radiance;
		rc.screen_trace = screen_trace;
		rc.ao_only = ao_only;
		rc.filter = filter;
		rc.spatial_filter = p_quality.spatial_filter;
		for (int l = 0; l < 5; l++) {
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
			rc.radiance_tex = p_rb->get_texture(ctx, colors);
			for (int l = 0; l < levels; l++) {
				rc.radiance_mip[l] = p_rb->get_texture_slice(ctx, colors, 0, l);
			}
		}
		if (use_guide) {
			rc.guide_tex = p_rb->get_texture(ctx, surface_guide);
			for (int l = 0; l < levels; l++) {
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
	sp.padding = camera_stationary;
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
	sp.slice_count = p_quality.screen_quality == 0 ? 2 : 3;
	sp.step_count = 2 + p_quality.screen_quality * 2;
	sp.use_bent = p_quality.screen_bent_normal;
	sp.use_spatial_filter = p_quality.spatial_filter;
	const uint32_t signature = uint32_t(p_quality.screen_quality) | (p_quality.screen_bounce << 2) |
			(p_quality.screen_bent_normal << 3) | (p_quality.spatial_filter << 4) | (p_quality.temporal_filter << 5);
	sp.history_valid = p_quality.temporal_filter && r_screen_history.valid && r_screen_history.filter_signature == signature;
	r_screen_history.filter_signature = signature;
	sp.max_lod = levels - 1;
	rd->buffer_update(screen_params_ubo, 0, sizeof(sp), &sp);

	auto image = [](int p_binding, RID p_texture) { return RD::Uniform(RD::UNIFORM_TYPE_IMAGE, p_binding, p_texture); };
	FramebufferCacheRD *fb_cache = FramebufferCacheRD::get_singleton();
	const int pyramid_mode = radiance ? 0 : 1;
	const int pyramid_fused_mode = pyramid_mode + 2;
	RID src_z = p_prev_depth_tex;
	RID src_color = p_prev_color_tex;
	RENDER_TIMESTAMP("Unified: GI World Probes");
	flush_world_probes();
	RENDER_TIMESTAMP("Unified: GI HiZ Pyramid");
	// Fuse pairs of mip reductions in 16x16 (17x17 odd-tail-safe) LDS passes.
	for (int32_t level = 0; level < levels;) {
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
					const ScreenGIHistory::CachedResources::PyramidEntry &pe = rc.pyramid_l0[dst][w];
					if (pe.src_z == src_z && (!radiance || (pe.src_color == src_color && pe.exposure == exposure)) && pe.uset.is_valid() && rd->uniform_set_is_valid(pe.uset)) {
						set = pe.uset;
						break;
					}
				}
			} else if (rc.pyramid_uset[dst][level].is_valid() && rd->uniform_set_is_valid(rc.pyramid_uset[dst][level])) {
				set = rc.pyramid_uset[dst][level];
			}
			if (set.is_null()) {
				const RID pyramid_fused = pyramid_shader.version_get_shader(pyramid_version, pyramid_fused_mode);
				const RD::Uniform params(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 4, screen_params_ubo);
				if (radiance) {
					set = uset_cache->get_cache(pyramid_fused, 0, image(0, z), image(1, rc.radiance_mip[level]),
							sampled(2, nearest_sampler, src_z), sampled(3, linear_sampler, src_color), sampled(8, nearest_sampler, level == 0 ? exposure : fallback_exposure_2d), params,
							image(5, z1), image(6, rc.radiance_mip[level + 1]));
				} else {
					set = uset_cache->get_cache(pyramid_fused, 0, image(0, z), sampled(2, nearest_sampler, src_z), params, image(5, z1));
				}
				if (level == 0) {
					const uint8_t slot = rc.pyramid_l0_next[dst] & 1u;
					rc.pyramid_l0_next[dst] = slot ^ 1u;
					rc.pyramid_l0[dst][slot] = { src_z, radiance ? src_color : RID(), exposure, set };
				} else {
					rc.pyramid_uset[dst][level] = set;
				}
			}
			if (radiance) {
				src_color = rc.radiance_mip[level + 1];
			}
			RD::ComputeListID cl = rd->compute_list_begin();
			rd->compute_list_bind_compute_pipeline(cl, pyramid_pipeline[pyramid_fused_mode]);
			rd->compute_list_bind_uniform_set(cl, set, 0);
			const Size2i prev_src_sz = (level == 0) ? p_rb->get_prev_effective_internal_size() : Size2i();
			const int32_t push[4] = { level, prev_src_sz.x, prev_src_sz.y, 0 };
			rd->compute_list_set_push_constant(cl, push, sizeof(push));
			rd->compute_list_dispatch(cl, uint32_t((extent_next.x + 7) / 8), uint32_t((extent_next.y + 7) / 8), 1u);
			rd->compute_list_end();
			src_z = z1;
			level += 2;
		} else {
			RID set;
			if (level == 0) {
				for (int w = 0; w < 2; w++) {
					const ScreenGIHistory::CachedResources::PyramidEntry &pe = rc.pyramid_l0[dst][w];
					if (pe.src_z == src_z && (!radiance || (pe.src_color == src_color && pe.exposure == exposure)) && pe.uset.is_valid() && rd->uniform_set_is_valid(pe.uset)) {
						set = pe.uset;
						break;
					}
				}
			} else if (rc.pyramid_uset[dst][level].is_valid() && rd->uniform_set_is_valid(rc.pyramid_uset[dst][level])) {
				set = rc.pyramid_uset[dst][level];
			}
			if (set.is_null()) {
				const RID pyramid = pyramid_shader.version_get_shader(pyramid_version, pyramid_mode);
				const RD::Uniform params(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 4, screen_params_ubo);
				if (radiance) {
					set = uset_cache->get_cache(pyramid, 0, image(0, z), image(1, rc.radiance_mip[level]),
							sampled(2, nearest_sampler, src_z), sampled(3, linear_sampler, src_color), sampled(8, nearest_sampler, level == 0 ? exposure : fallback_exposure_2d), params);
				} else {
					set = uset_cache->get_cache(pyramid, 0, image(0, z), sampled(2, nearest_sampler, src_z), params);
				}
				if (level == 0) {
					const uint8_t slot = rc.pyramid_l0_next[dst] & 1u;
					rc.pyramid_l0_next[dst] = slot ^ 1u;
					rc.pyramid_l0[dst][slot] = { src_z, radiance ? src_color : RID(), exposure, set };
				} else {
					rc.pyramid_uset[dst][level] = set;
				}
			}
			if (radiance) {
				src_color = rc.radiance_mip[level];
			}
			RD::ComputeListID cl = rd->compute_list_begin();
			rd->compute_list_bind_compute_pipeline(cl, pyramid_pipeline[pyramid_mode]);
			rd->compute_list_bind_uniform_set(cl, set, 0);
			const Size2i prev_src_sz = (level == 0) ? p_rb->get_prev_effective_internal_size() : Size2i();
			const int32_t push[4] = { level, prev_src_sz.x, prev_src_sz.y, 0 };
			rd->compute_list_set_push_constant(cl, push, sizeof(push));
			rd->compute_list_dispatch_threads(cl, extent.x, extent.y, 1);
			rd->compute_list_end();
			src_z = z;
			level += 1;
		}
	}
	r_screen.linear_depth = rc.depth_mip[dst][0];
	r_screen.radiance = radiance ? rc.radiance_tex : RID();
	if (!screen_trace) {
		r_screen_history.valid = false;
		return;
	}
	// Render AFBC-compressed RG32UI surface_guide across all mip levels via lightweight fullscreen raster passes.
	RID guide;
	if (use_guide) {
		RENDER_TIMESTAMP("Unified: GI Screen Guide");
		guide = rc.guide_tex;
		const RID guide_sh = guide_shader.version_get_shader(guide_version, 0);
		for (int g = 0; g < levels; g++) {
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
	RID screen_set = rc.screen_uset[dst];
	if (screen_set.is_null() || !rd->uniform_set_is_valid(screen_set)) {
		const RD::Uniform params(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 4, screen_params_ubo);
		if (ao_only) {
			screen_set = uset_cache->get_cache(screen_shader.version_get_shader(screen_shader_version, SCREEN_AO_ONLY), 0,
					sampled(2, nearest_sampler, depth), params);
		} else if (use_guide) {
			screen_set = uset_cache->get_cache(screen_shader.version_get_shader(screen_shader_version, SCREEN_WITH_GUIDE), 0,
					sampled(1, nearest_sampler, r_screen.radiance), params, sampled(5, nearest_sampler, guide));
		} else {
			screen_set = uset_cache->get_cache(screen_shader.version_get_shader(screen_shader_version, SCREEN_FULL), 0,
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
		uint32_t probe_spec = 0;
		if ((sp.slice_count == 2 || sp.slice_count == 3) && (sp.step_count == 2 || sp.step_count == 4 || sp.step_count == 6)) {
			probe_spec = 1u | (uint32_t(sp.slice_count == 3) << 1) | (uint32_t(sp.step_count == 4) << 2) |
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
		RID p2_set = rc.denoise_p2_uset[dst];
		if (p2_set.is_null() || !rd->uniform_set_is_valid(p2_set)) {
			const RD::Uniform params(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 4, screen_params_ubo);
			p2_set = uset_cache->get_cache(denoise_shader.version_get_shader(denoise_version, DENOISE_AO_ONLY), 0,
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
			p_rb->begin_transient_group(RenderSceneBuffersRD::TRANSIENT_GROUP_GI);
			RID p1_set = rc.denoise_p1_uset[dst];
			if (p1_set.is_null() || !rd->uniform_set_is_valid(p1_set)) {
				const RD::Uniform params(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 4, screen_params_ubo);
				p1_set = uset_cache->get_cache(denoise_shader.version_get_shader(denoise_version, p1_var), 0,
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
		RID p2_set = rc.denoise_p2_uset[dst];
		if (p2_set.is_null() || !rd->uniform_set_is_valid(p2_set)) {
			const RD::Uniform params(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 4, screen_params_ubo);
			const RID in_gi = need_denoise_mid ? rc.mid_gi_tex : raw;
			const RID in_bent = need_denoise_mid ? rc.mid_bent_tex : bent;
			const RID in_sigma = need_denoise_mid ? rc.mid_sigma_tex : fallback_white_2d;
			p2_set = uset_cache->get_cache(denoise_shader.version_get_shader(denoise_version, p2_var), 0,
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
	r_screen_history.ping = dst;
	r_screen_history.valid = true;
}

} // namespace RendererSceneRenderImplementation
