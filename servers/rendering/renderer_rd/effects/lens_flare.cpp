/**************************************************************************/
/*  lens_flare.cpp                                                        */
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

#include "lens_flare.h"

#include "servers/rendering/renderer_compositor.h"
#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_data_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/texture_storage.h"
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"
#include "servers/rendering/rendering_server_globals.h"

using namespace RendererRD;

namespace {
#define RB_SCOPE_FLARE_OCCLUSION SNAME("flare_occlusion")

struct alignas(16) EmitterUBOData {
	float inv_projection[16];
	float pos_uv_z_radius[LensFlare::MAX_EMITTERS][4];
	float color_type[LensFlare::MAX_EMITTERS][4];
	uint32_t count;
	float ema_alpha;
	float z_near;
	float z_far;
	uint32_t orthogonal;
	uint32_t reset;
	float aspect;
	uint32_t pad;
	float depth_uv_scale[2];
	float depth_uv_max[2];
};
static_assert(sizeof(EmitterUBOData) == 624);

class FlareOcclusionView : public RenderBufferCustomDataRD {
public:
	Vector<RID> uniforms;
	RID camera;
	uint64_t cut = 0;
	uint64_t last_frame = 0;
	double last_time = -1.0;
	bool any_occluded_emitter = false;
	uint32_t parity = 0;
	uint32_t views = 0;
	Size2i size;

	void configure(RenderSceneBuffersRD *) override { free_data(); }
	void free_data() override {
		for (RID buffer : uniforms) {
			if (buffer.is_valid()) {
				RD::get_singleton()->free_rid(buffer);
			}
		}
		uniforms.clear();
		size = Size2i();
		views = 0;
		parity = 0;
		last_time = -1.0;
	}
	~FlareOcclusionView() { free_data(); }
};
} //namespace

LensFlare::LensFlare() {
	RD *rd = RD::get_singleton();
	const String fp16_def = rd->has_feature(RD::SUPPORTS_HALF_FLOAT) ? "#define EXPLICIT_FP16\n" : "";
	use_packed_optics = rd->texture_is_format_supported_for_usage(RD::DATA_FORMAT_B10G11R11_UFLOAT_PACK32,
			RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT);
	const String optics_def = fp16_def + (use_packed_optics ? "#define DST_FORMAT r11f_g11f_b10f\n" : "#define DST_FORMAT rgba16f\n");
	for (int i = 0; i < PASS_COUNT; ++i) {
		shaders[i]->initialize({ i == OCCLUSION ? String("") : optics_def });
		versions[i] = shaders[i]->version_create();
		kernels[i] = shaders[i]->version_get_shader(versions[i], 0);
		pipelines[i] = rd->compute_pipeline_create(kernels[i]);
	}
}

LensFlare::~LensFlare() {
	for (int i = 0; i < PASS_COUNT; ++i) {
		RD::get_singleton()->free_rid(pipelines[i]);
		shaders[i]->version_free(versions[i]);
	}
}

void LensFlare::process(const Ref<RenderSceneBuffersRD> &rb, uint32_t eye, RID source, RID depth, RID analysis, const RenderSceneDataRD &scene, float yaw, double dt, const LocalVector<FlareEmitter> &emitters, ToneMapper::TonemapSettings &settings) {
	const StringName scope = SNAME("cinema_optics");
	const Size2i size = settings.texture_size;
	auto extent = [&](int shift) { return Size2i(MAX(size.x >> shift, 1), MAX(size.y >> shift, 1)); };
	const Size2i quarter = extent(2);
	const Size2i eighth = extent(3);
	const RD::DataFormat optics_format = use_packed_optics ? RD::DATA_FORMAT_B10G11R11_UFLOAT_PACK32 : RD::DATA_FORMAT_R16G16B16A16_SFLOAT;
	if (eye == 0) {
		// All unified optical pyramid levels derive from quarter/eighth extents.
		for (const StringName &name : { SNAME("halation"), SNAME("anamorphic"), SNAME("flare") }) {
			if (rb->has_texture(scope, name) && rb->get_texture_slice_size(scope, name, 0) != quarter) {
				rb->clear_context(scope);
				break;
			}
		}
	}
	auto texture = [&](const StringName &name, Size2i dims) {
		if (!rb->has_texture(scope, name)) {
			rb->create_transient_texture(scope, name, RenderSceneBuffersRD::TRANSIENT_GROUP_POST_OPTICS, optics_format,
					RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT, RD::TEXTURE_SAMPLES_1, dims);
		}
		return rb->get_texture_slice(scope, name, eye, 0);
	};
	RD *rd = RD::get_singleton();
	auto *sets = UniformSetCacheRD::get_singleton();
	RID sampler = MaterialStorage::get_singleton()->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
	auto sample = [&](int binding, RID tex) { return RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, binding, { sampler, tex }); };
	auto image = [](int binding, RID tex) { return RD::Uniform(RD::UNIFORM_TYPE_IMAGE, binding, tex); };
	auto dispatch = [&](Pass pass, Size2i dims, const auto &params, const auto &...uniforms) {
		RID set = sets->get_cache(kernels[pass], 0, uniforms...);
		auto list = rd->compute_list_begin();
		rd->compute_list_bind_compute_pipeline(list, pipelines[pass]);
		rd->compute_list_bind_uniform_set(list, set, 0);
		rd->compute_list_set_push_constant(list, &params, sizeof(params));
		rd->compute_list_dispatch_threads(list, dims.x, dims.y, 1);
		rd->compute_list_end();
	};

	const uint32_t views = rb->get_view_count();
	const bool metering = settings.histogram_exposure.is_valid();
	const bool use_analysis = analysis.is_valid();
	const RID meter = metering ? settings.histogram_exposure : TextureStorage::get_singleton()->texture_rd_get_default(TextureStorage::DEFAULT_RD_TEXTURE_2D_ARRAY_WHITE);
	const RID black = TextureStorage::get_singleton()->texture_rd_get_default(TextureStorage::DEFAULT_RD_TEXTURE_BLACK);
	// The histogram stores RGBA32F. Linear filtering of that format is optional.
	const RID nearest = MaterialStorage::get_singleton()->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
	auto sample_nearest = [&](int binding, RID tex) { return RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, binding, { nearest, tex }); };
	auto exposure = [&](int binding) { return RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, binding, { nearest, meter }); };
	const int layer = metering ? int(eye) : 0;
	const float base_exposure = metering ? 1.0f : settings.exposure;
	const float scale = settings.luminance_multiplier * base_exposure;
	const float analysis_scale = base_exposure;
	const bool has_ana = settings.anamorphic_ratio > 0.0f && rb->has_texture(RB_SCOPE_GLOW, RB_TEX_GLOW_DOWN);
	const bool can_premul_ana = has_ana && settings.use_glow && settings.mean.is_valid() && (settings.lens_dirt || settings.glow_map_strength <= 0.01f);
	bool halation_produced = false;
	if (settings.halation > 0.0f) {
		if (eye == 0) {
			RENDER_TIMESTAMP("Optics: Halation");
		}
		enum Mode { EXTRACT = 0,
			WIDE_H = 1,
			COMBINE = 2,
			SCALE = 3 };
		struct Params {
			int32_t mode, eye;
			float scale, threshold;
			uint32_t flags; // bit0: working_acescg, bit1: use_analysis
			uint32_t pad[3];
		};
		static_assert(sizeof(Params) == 32);
		const uint32_t hflags = (settings.working_acescg ? 1u : 0u) | (use_analysis ? 2u : 0u);
		auto run = [&](Mode mode, Size2i dims, RID src, RID dst, RID scatter = RID()) {
			Params params{ mode, layer, (mode == EXTRACT && use_analysis) ? analysis_scale : scale, settings.halation_threshold, hflags, { 0u, 0u, 0u } };
			dispatch(HALATION, dims, params, sample(0, src), sample(1, scatter.is_valid() ? scatter : src), exposure(2), image(3, dst));
		};
		// Unified 3-pass quarter/eighth halation pyramid (compute avoids tiny-RT TBDR Tiler overhead).
		RID core_q = texture(SNAME("halation_q"), quarter);
		RID wide_e = texture(SNAME("halation_e"), eighth);
		RID output = texture(SNAME("halation"), quarter);
		run(EXTRACT, quarter, use_analysis ? analysis : source, core_q);
		run(WIDE_H, eighth, core_q, wide_e);
		run(COMBINE, quarter, core_q, output, wide_e);
		settings.halation_tex = rb->get_texture(scope, SNAME("halation"));
		// If the final ghosts pass would have scaled halation alone, keep its
		// texture-format rounding *before* bilinear upsampling. Reuse the spent core.
		if (views == 1 && settings.lens_flare_intensity > 0.0f && settings.lens_flare_occlusion_enabled &&
				emitters.is_empty() && !settings.lens_dirt && !can_premul_ana && settings.halation != 1.0f) {
			Params params{ SCALE, layer, settings.halation, 0.0f, 0u, {} };
			dispatch(HALATION, quarter, params, sample_nearest(0, output), sample(1, output), exposure(2), image(3, core_q));
			settings.halation_tex = rb->get_texture(scope, SNAME("halation_q"));
			settings.halation = 1.0f;
		}
		halation_produced = true;
	}

	bool ana_premultiplied_this_frame = false;
	bool halation_folded_into_ana = false;
	if (has_ana) {
		if (eye == 0) {
			RENDER_TIMESTAMP("Optics: Anamorphic");
		}
		struct Params {
			int32_t mode; // 0 = STREAK, 1 = COMBINE
			float tail_weight;
			int32_t eye;
			uint32_t flags; // bit0: premultiply_ana
			float ana_scale_r, ana_scale_g, ana_scale_b;
			float halation_scale;
		};
		static_assert(sizeof(Params) == 32);
		// Reuse Glow Down mips 0..4 directly: 4 compute dispatches & 4 tiny R11G11B10F targets.
		const int glow_mips = MAX(1, int(rb->get_texture_format(RB_SCOPE_GLOW, RB_TEX_GLOW_DOWN).mipmaps));
		auto glow_mip = [&](int m) {
			return rb->get_texture_slice(RB_SCOPE_GLOW, RB_TEX_GLOW_DOWN, eye, MIN(m, glow_mips - 1));
		};
		RID m0 = glow_mip(0);
		RID m1 = glow_mip(1);
		RID m2 = glow_mip(2);
		RID m3 = glow_mip(3);
		RID m4 = glow_mip(4);
		const Size2i s1_dims = extent(3);
		const Size2i s2_dims = extent(4);
		const Size2i s3_dims = extent(5);
		RID s1 = texture(SNAME("streak_1"), s1_dims);
		RID s2 = texture(SNAME("streak_2"), s2_dims);
		RID s3 = texture(SNAME("streak_3"), s3_dims);
		RID out = texture(SNAME("anamorphic"), quarter);

		const bool want_fold_hal = can_premul_ana && halation_produced;
		const bool want_fold_into_flare = can_premul_ana && !settings.lens_dirt && settings.lens_flare_intensity > 0.0f;
		const bool premul_ana = want_fold_hal || want_fold_into_flare;
		const float ana_mult = premul_ana ? (settings.anamorphic_ratio * settings.luminance_multiplier * base_exposure * settings.glow_intensity) : 0.0f;
		RID hal_read = want_fold_hal ? rb->get_texture_slice(scope, SNAME("halation"), eye, 0) : black;

		dispatch(ANAMORPHIC, s1_dims, Params{ 0, 0.0f, layer, 0u, 0.0f, 0.0f, 0.0f, 0.0f }, sample(0, m1), sample(1, m1), sample(2, m1), sample(3, m1), image(4, s1), sample_nearest(5, black), exposure(6));
		dispatch(ANAMORPHIC, s2_dims, Params{ 0, 0.0f, layer, 0u, 0.0f, 0.0f, 0.0f, 0.0f }, sample(0, m2), sample(1, m2), sample(2, m2), sample(3, m2), image(4, s2), sample_nearest(5, black), exposure(6));
		dispatch(ANAMORPHIC, s3_dims, Params{ 0, glow_mips >= 5 ? 0.5f : 0.0f, layer, 0u, 0.0f, 0.0f, 0.0f, 0.0f }, sample(0, m3), sample(1, m4), sample(2, m3), sample(3, m3), image(4, s3), sample_nearest(5, black), exposure(6));
		dispatch(ANAMORPHIC, quarter, Params{ 1, 0.0f, layer, premul_ana ? 1u : 0u, float(settings.anamorphic_tint.x) * ana_mult, float(settings.anamorphic_tint.y) * ana_mult, float(settings.anamorphic_tint.z) * ana_mult, want_fold_hal ? settings.halation : 0.0f },
				sample(0, m0), sample(1, s1), sample(2, s2), sample(3, s3), image(4, out), sample_nearest(5, hal_read), exposure(6));
		settings.anamorphic_tex = rb->get_texture(scope, SNAME("anamorphic"));
		ana_premultiplied_this_frame = premul_ana;
		halation_folded_into_ana = want_fold_hal;
	}

	bool folded_into_flare = false;
	bool folded_ana_into_flare = false;
	if (settings.lens_flare_intensity > 0.0f) {
		if (eye == 0) {
			RENDER_TIMESTAMP("Optics: LensFlare");
		}
		if (!rb->has_custom_data(RB_SCOPE_FLARE_OCCLUSION)) {
			Ref<FlareOcclusionView> data;
			data.instantiate();
			rb->set_custom_data(RB_SCOPE_FLARE_OCCLUSION, data);
		}
		auto *view = static_cast<FlareOcclusionView *>(rb->get_custom_data(RB_SCOPE_FLARE_OCCLUSION).ptr());
		const uint64_t frame = RSG::rasterizer->get_frame_number();
		bool reset = false;
		if (eye == 0) {
			view->any_occluded_emitter = false;
			reset = view->size != size || view->views != views || view->camera != scene.camera ||
					view->cut != scene.cut_revision || view->last_frame + 1 != frame;
			if (view->size != size || view->views != views) {
				view->free_data();
				rb->clear_context(RB_SCOPE_FLARE_OCCLUSION);
				for (const StringName &name : { SNAME("vis_0"), SNAME("vis_1") }) {
					rb->create_texture(RB_SCOPE_FLARE_OCCLUSION, name, RD::DATA_FORMAT_R16_SFLOAT,
							RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_CAN_COPY_TO_BIT,
							RD::TEXTURE_SAMPLES_1, Size2i(MAX_EMITTERS, 1), views);
					rd->texture_clear(rb->get_texture(RB_SCOPE_FLARE_OCCLUSION, name), Color(0, 0, 0, 0), 0, 1, 0, views);
				}
				for (uint32_t v = 0; v < views; ++v) {
					view->uniforms.push_back(rd->uniform_buffer_create(sizeof(EmitterUBOData)));
				}
				view->size = size;
				view->views = views;
			}
			view->camera = scene.camera;
			view->cut = scene.cut_revision;
			view->last_frame = frame;
			view->parity ^= 1u;
		} else {
			reset = view->size != size || view->camera != scene.camera || view->cut != scene.cut_revision;
		}

		const float aspect = float(size.x) / MAX(float(size.y), 1.0f);
		EmitterUBOData u{};
		Projection correction;
		correction.set_depth_correction(scene.flip_y);
		const Projection inv = (correction * scene.view_projection[eye]).inverse();
		MaterialStorage::store_camera(inv, u.inv_projection);
		const uint32_t emitter_count = MIN(emitters.size(), MAX_EMITTERS);
		for (uint32_t i = 0; i < emitter_count; ++i) {
			u.pos_uv_z_radius[i][0] = emitters[i].pos_uv_z_radius.x;
			u.pos_uv_z_radius[i][1] = emitters[i].pos_uv_z_radius.y;
			u.pos_uv_z_radius[i][2] = emitters[i].pos_uv_z_radius.z;
			u.pos_uv_z_radius[i][3] = emitters[i].pos_uv_z_radius.w;
			u.color_type[i][0] = emitters[i].color_type.x;
			u.color_type[i][1] = emitters[i].color_type.y;
			u.color_type[i][2] = emitters[i].color_type.z;
			u.color_type[i][3] = emitters[i].color_type.w;
		}
		u.count = emitter_count;
		view->any_occluded_emitter |= emitter_count != 0;
		// Track elapsed scene time so 12 Hz occlusion EMA remains frame-rate independent;
		// zero-dt synchronous redraws (force_draw / paused capture) resolve current depth occlusion directly.
		double elapsed = dt;
		if (!reset && view->last_time >= 0.0 && scene.time > view->last_time) {
			elapsed = MAX(elapsed, scene.time - view->last_time);
		}
		if (eye == 0) {
			view->last_time = scene.time;
		}
		u.ema_alpha = elapsed > 0.0 ? float(1.0 - Math::exp(-12.0 * MIN(elapsed, 2.0))) : 1.0f;
		u.z_near = scene.view_projection[eye].get_z_near();
		u.z_far = scene.view_projection[eye].get_z_far();
		u.orthogonal = scene.cam_orthogonal ? 1u : 0u;
		u.reset = reset ? 1u : 0u;
		u.aspect = aspect;
		const Size2i max_in = rb->get_internal_size();
		const Size2i eff_in = rb->get_effective_internal_size();
		u.depth_uv_scale[0] = float(eff_in.x) / float(MAX(max_in.x, 1));
		u.depth_uv_scale[1] = float(eff_in.y) / float(MAX(max_in.y, 1));
		u.depth_uv_max[0] = (float(eff_in.x) - 0.5f) / float(MAX(max_in.x, 1));
		u.depth_uv_max[1] = (float(eff_in.y) - 0.5f) / float(MAX(max_in.y, 1));
		rd->buffer_update(view->uniforms[eye], 0, sizeof(u), &u);

		RID vis_prev = rb->get_texture_slice(RB_SCOPE_FLARE_OCCLUSION, view->parity ? SNAME("vis_0") : SNAME("vis_1"), eye, 0);
		RID vis_curr = rb->get_texture_slice(RB_SCOPE_FLARE_OCCLUSION, view->parity ? SNAME("vis_1") : SNAME("vis_0"), eye, 0);
		RD::Uniform u_emitters(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 0, view->uniforms[eye]);
		// Even count == 0 writes zero to all EMA slots for the following frame.
		if (settings.lens_flare_occlusion_enabled && depth.is_valid()) {
			RID occ_set = sets->get_cache(kernels[OCCLUSION], 0, u_emitters, sample_nearest(1, depth), sample_nearest(2, vis_prev), image(3, vis_curr));
			auto list = rd->compute_list_begin();
			rd->compute_list_bind_compute_pipeline(list, pipelines[OCCLUSION]);
			rd->compute_list_bind_uniform_set(list, occ_set, 0);
			rd->compute_list_dispatch(list, 1, 1, 1);
			rd->compute_list_end();
		}

		// Multiview shares a single set of tonemap flags. Populate every
		// slice there, including the additive term on an empty eye.
		if (!settings.lens_flare_occlusion_enabled || emitter_count != 0 || views > 1) {
			struct Extract {
				int32_t eye;
				float scale, threshold;
				uint32_t use_analysis;
			};
			struct Ghosts {
				float dispersion, radius, aspect, yaw;
				int32_t x, y;
				float starburst_intensity;
				float blade_rotation_rad;
				int32_t aperture_blades;
				uint32_t occlusion_enabled;
				float exposure_scale;
				float flare_scale;
				float halation_scale;
				int32_t eye;
				uint32_t pad1, pad2;
			};
			static_assert(sizeof(Extract) == 16 && sizeof(Ghosts) == 64);
			RID bright = texture(SNAME("bright"), quarter);
			RID flare = texture(SNAME("flare"), quarter);
			if (!settings.lens_flare_occlusion_enabled) {
				dispatch(THRESHOLD, quarter, Extract{ layer, use_analysis ? analysis_scale : scale, settings.lens_flare_threshold, use_analysis ? 1u : 0u }, sample(0, use_analysis ? analysis : source), exposure(1), image(2, bright));
			}
			RID vis_read = settings.lens_flare_occlusion_enabled ? vis_curr : TextureStorage::get_singleton()->texture_rd_get_default(TextureStorage::DEFAULT_RD_TEXTURE_WHITE);
			const bool fuse_ana_into_flare = !settings.lens_dirt && ana_premultiplied_this_frame;
			const bool fuse_hal_into_flare = !settings.lens_dirt && !fuse_ana_into_flare && halation_produced;
			RID add_read = fuse_ana_into_flare ? rb->get_texture_slice(scope, SNAME("anamorphic"), eye, 0) : (fuse_hal_into_flare ? rb->get_texture_slice(scope, SNAME("halation"), eye, 0) : black);
			const float add_scale = fuse_ana_into_flare ? 1.0f : (fuse_hal_into_flare ? settings.halation : 0.0f);
			RD::Uniform u_ghost_emitters(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 2, view->uniforms[eye]);
			auto run = [&](RID src, RID dst, int x, int y, float flare_scale = 1.0f, float halation_scale = 0.0f) {
				Ghosts params{
					settings.ghost_dispersion, settings.halo_radius, aspect, yaw, x, y,
					settings.lens_flare_starburst_intensity, settings.blade_rotation_rad,
					settings.aperture_blades, settings.lens_flare_occlusion_enabled ? 1u : 0u,
					MAX(scale, 1e-4f), flare_scale, halation_scale, layer, 0u, 0u
				};
				dispatch(GHOSTS, quarter, params, sample(0, src), image(1, dst), u_ghost_emitters, sample_nearest(3, vis_read), sample_nearest(4, add_read), exposure(5));
			};
			run(settings.lens_flare_occlusion_enabled ? black : bright, flare, 0, 0);
			run(flare, bright, 1, 0);
			run(bright, flare, 0, 1, (fuse_ana_into_flare || fuse_hal_into_flare) ? settings.lens_flare_intensity : 1.0f, add_scale);
			settings.lens_flare_tex = rb->get_texture(scope, SNAME("flare"));
			folded_into_flare = fuse_ana_into_flare || fuse_hal_into_flare;
			folded_ana_into_flare = fuse_ana_into_flare;
		}
		if (eye + 1 == views && settings.lens_flare_occlusion_enabled && !view->any_occluded_emitter) {
			if (folded_into_flare && !folded_ana_into_flare) {
				// In multiview this is just the pre-scaled halation array.
				settings.halation_tex = settings.lens_flare_tex;
				settings.halation = 1.0f;
			}
			folded_into_flare = false;
			settings.lens_flare_intensity = 0.0f;
			settings.lens_flare_tex = views == 1 ? black : RID();
		}
	}

	if (eye + 1 == views) {
		if (folded_into_flare) {
			settings.lens_flare_intensity = 1.0f;
			if (folded_ana_into_flare) {
				settings.anamorphic_premultiplied = false;
				settings.anamorphic_folded_into_flare = true;
				if (halation_folded_into_ana) {
					settings.halation = 0.0f;
				}
			} else {
				settings.halation = 0.0f;
			}
		} else if (ana_premultiplied_this_frame) {
			settings.anamorphic_premultiplied = true;
			if (halation_folded_into_ana) {
				settings.halation = 0.0f;
			}
		}
	}
}
