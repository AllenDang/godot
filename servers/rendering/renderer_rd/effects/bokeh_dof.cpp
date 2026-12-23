/**************************************************************************/
/*  bokeh_dof.cpp                                                         */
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

#include "bokeh_dof.h"

#include "core/object/callable_mp.h"
#include "core/os/os.h"
#include "servers/rendering/renderer_compositor.h"
#include "servers/rendering/renderer_rd/effects/exposure_histogram.h"
#include "servers/rendering/renderer_rd/effects/postfx_tier.h"
#include "servers/rendering/renderer_rd/framebuffer_cache_rd.h"
#include "servers/rendering/renderer_rd/shaders/effects/bokeh_dof_aaa_coc.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/effects/bokeh_dof_aaa_composite.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/effects/bokeh_dof_aaa_dilate.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/effects/bokeh_dof_aaa_emit.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/effects/bokeh_dof_aaa_gather.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/effects/bokeh_dof_aaa_highlights.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/effects/bokeh_dof_autofocus.glsl.gen.h"
#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/render_data_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/texture_storage.h"
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"
#include "servers/rendering/rendering_server_globals.h"
#include "servers/rendering/storage/camera_attributes_storage.h"

#include <cmath>
#include <cstring>

using namespace RendererRD;

namespace RendererRD {

class BokehDofAFView : public RenderBufferCustomDataRD {
	GDSOFTCLASS(BokehDofAFView, RenderBufferCustomDataRD);

public:
	RID af_tex;
	RID af_ssbo;
	RID camera;
	uint64_t cut_revision = 0;
	uint64_t last_frame = 0;
	uint64_t generation = 0;
	uint64_t pending_generation = 0;
	bool active = false;
	bool readback_pending = false;

	void configure(RenderSceneBuffersRD *) override { free_data(); }
	void free_data() override {
		++generation;
		readback_pending = false;
		active = false;
		if (af_tex.is_valid()) {
			RD::get_singleton()->free_rid(af_tex);
			af_tex = RID();
		}
		if (af_ssbo.is_valid()) {
			RD::get_singleton()->free_rid(af_ssbo);
			af_ssbo = RID();
		}
	}
	~BokehDofAFView() override { free_data(); }

	static void receive_readback(const PackedByteArray &p_bytes, const Ref<BokehDofAFView> &p_view, RID p_camera_attributes, uint64_t p_generation) {
		if (p_view.is_null()) {
			return;
		}
		if (p_view->pending_generation == p_generation) {
			p_view->readback_pending = false;
		}
		if (p_generation != p_view->generation || p_bytes.size() != int(2 * sizeof(float))) {
			return;
		}
		float vals[2] = {};
		memcpy(vals, p_bytes.ptr(), sizeof(vals));
		if (!std::isfinite(vals[0]) || !(vals[0] > 0.0f) || !RSG::camera_attributes) {
			return;
		}
		auto *ca = RSG::camera_attributes->get_camera_attributes(p_camera_attributes);
		if (ca && ca->diaphragm.autofocus_enabled) {
			ca->diaphragm.effective_focus_distance_m = CLAMP(vals[0], ca->diaphragm.autofocus_min_distance, ca->diaphragm.autofocus_max_distance);
			if (std::isfinite(vals[1]) && vals[1] > 0.0f) {
				ca->diaphragm.autofocus_target_distance_m = CLAMP(vals[1], ca->diaphragm.autofocus_min_distance, ca->diaphragm.autofocus_max_distance);
			}
		}
	}
};

class BokehDofScatterView : public RenderBufferCustomDataRD {
	GDSOFTCLASS(BokehDofScatterView, RenderBufferCustomDataRD);

public:
	static constexpr uint32_t MAX_EMITTERS = 16384u;
	Vector<RID> indirect_bufs;
	Vector<RID> far_emitters;
	Vector<RID> near_emitters;

	void ensure_views(uint32_t p_views) {
		if (indirect_bufs.size() == int(p_views)) {
			return;
		}
		free_data();
		RD *rd = RD::get_singleton();
		for (uint32_t i = 0; i < p_views; ++i) {
			indirect_bufs.push_back(rd->storage_buffer_create(8 * sizeof(uint32_t), {}, RD::STORAGE_BUFFER_USAGE_DISPATCH_INDIRECT));
			far_emitters.push_back(rd->storage_buffer_create(MAX_EMITTERS * 8 * sizeof(float)));
			near_emitters.push_back(rd->storage_buffer_create(MAX_EMITTERS * 8 * sizeof(float)));
		}
	}

	void configure(RenderSceneBuffersRD *) override { free_data(); }
	void free_data() override {
		RD *rd = RD::get_singleton();
		for (RID id : indirect_bufs) {
			if (id.is_valid()) {
				rd->free_rid(id);
			}
		}
		for (RID id : far_emitters) {
			if (id.is_valid()) {
				rd->free_rid(id);
			}
		}
		for (RID id : near_emitters) {
			if (id.is_valid()) {
				rd->free_rid(id);
			}
		}
		indirect_bufs.clear();
		far_emitters.clear();
		near_emitters.clear();
	}
	~BokehDofScatterView() override { free_data(); }
};

class BokehDofTemporalView : public RenderBufferCustomDataRD {
	GDSOFTCLASS(BokehDofTemporalView, RenderBufferCustomDataRD);

public:
	uint32_t write_index = 0;
	uint64_t last_frame = 0;
	RID camera;
	uint64_t cut_revision = 0;
	Size2i prev_eff_half;
	float last_focus_m = 0.0f;
	float last_fstop = 0.0f;
	float last_focal_mm = 0.0f;
	float last_sph = 0.0f;
	float last_loca = 0.0f;
	bool valid = false;

	void configure(RenderSceneBuffersRD *p_render_buffers) override {}
	void free_data() override { valid = false; }
};

} // namespace RendererRD

struct BokehDOF::Diaphragm {
	DeferredComposite deferred[RendererSceneRender::MAX_RENDER_VIEWS];

	enum Pass {
		COC,
		PREFILTER,
		PREFILTER_NO_SCATTER,
		GATHER,
		HIGHLIGHTS,
		HIGHLIGHTS_NEAR,
		FLOOD_FILL,
		FLOOD_FILL_TEMPORAL,
		COMPOSITE,
		PASS_COUNT,
	};
	enum DilatePass {
		DILATE_ONLY,
		DILATE_WIDE,
		DILATE_PASS_COUNT,
	};
	BokehDofAaaCocShaderRD coc;
	BokehDofAaaDilateShaderRD dilate;
	BokehDofAaaGatherShaderRD gather;
	BokehDofAaaHighlightsShaderRD highlights;
	BokehDofAaaCompositeShaderRD composite;
	BokehDofAutofocusShaderRD autofocus;
	BokehDofAaaEmitShaderRD emit;
	static constexpr int PROGRAM_COUNT = 4;
	ShaderRD *programs[PROGRAM_COUNT] = { &coc, &gather, &highlights, &composite };
	RID versions[PROGRAM_COUNT];
	RID shaders[PASS_COUNT];
	PipelineCacheRD pipelines[PASS_COUNT];
	RID autofocus_version;
	RID autofocus_shader;
	RID autofocus_pipeline;
	RID emit_version;
	RID emit_shader;
	RID emit_pipeline;
	RID prepare_shaders[2];
	RID prepare_pipelines[2];
	bool fuse_prepare = false;
	RID dilate_version;
	RID dilate_shaders[DILATE_PASS_COUNT];
	RID dilate_pipelines[DILATE_PASS_COUNT];

	Diaphragm() {
		RD *rd = RD::get_singleton();
		const String fp16_def = rd->has_feature(RD::SUPPORTS_HALF_FLOAT) ? "#define EXPLICIT_FP16\n" : "";
		// Emit has space for up to 64 subgroups per 256-thread workgroup.
		const bool use_subgroups = rd->limit_get(RD::LIMIT_SUBGROUP_MIN_SIZE) >= 4 &&
				(rd->limit_get(RD::LIMIT_SUBGROUP_IN_SHADERS) & RD::SHADER_STAGE_COMPUTE_BIT) != 0 &&
				(rd->limit_get(RD::LIMIT_SUBGROUP_OPERATIONS) & (RD::SUBGROUP_BASIC_BIT | RD::SUBGROUP_ARITHMETIC_BIT)) ==
						(RD::SUBGROUP_BASIC_BIT | RD::SUBGROUP_ARITHMETIC_BIT);
		const String sg_def = use_subgroups ? "#define USE_SUBGROUP_REDUCE\n" : "";
		coc.initialize({ fp16_def, fp16_def + "#define PREFILTER\n", fp16_def + "#define PREFILTER\n#define NO_SCATTER\n" });
		gather.initialize(Vector<String>{ fp16_def });
		highlights.initialize({ "", "#define NEAR_HIGHLIGHTS" });
		composite.initialize({ fp16_def + "#define FLOOD_FILL\n", fp16_def + "#define FLOOD_FILL\n#define TEMPORAL_DOF\n", fp16_def });
		autofocus.initialize(Vector<String>{ "" });
		autofocus_version = autofocus.version_create();
		autofocus_shader = autofocus.version_get_shader(autofocus_version, 0);
		autofocus_pipeline = rd->compute_pipeline_create(autofocus_shader);
		const uint32_t prep_usage = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_STORAGE_BIT;
		fuse_prepare = rd->texture_is_format_supported_for_usage(RD::DATA_FORMAT_R16_SFLOAT, prep_usage) &&
				rd->texture_is_format_supported_for_usage(RD::DATA_FORMAT_R16G16B16A16_SFLOAT, prep_usage);
		emit.initialize({ fp16_def + sg_def,
				fp16_def + sg_def + "#define FUSE_PREPARE\n",
				fp16_def + sg_def + "#define FUSE_PREPARE\n#define NO_SCATTER\n" });
		emit_version = emit.version_create();
		if (fuse_prepare) {
			for (int i = 0; i < 2; ++i) {
				prepare_shaders[i] = emit.version_get_shader(emit_version, i + 1);
				prepare_pipelines[i] = rd->compute_pipeline_create(prepare_shaders[i]);
			}
			if (prepare_pipelines[0].is_null() || prepare_pipelines[1].is_null()) {
				for (int i = 0; i < 2; ++i) {
					if (prepare_pipelines[i].is_valid()) {
						rd->free_rid(prepare_pipelines[i]);
						prepare_pipelines[i] = RID();
					}
					prepare_shaders[i] = RID();
				}
				fuse_prepare = false;
			}
		}
		if (!fuse_prepare) {
			emit_shader = emit.version_get_shader(emit_version, 0);
			emit_pipeline = rd->compute_pipeline_create(emit_shader);
		}
		dilate.initialize({ "", "#define DILATE_WIDE\n" });
		dilate_version = dilate.version_create();
		for (int i = 0; i < DILATE_PASS_COUNT; ++i) {
			dilate_shaders[i] = dilate.version_get_shader(dilate_version, i);
			dilate_pipelines[i] = rd->compute_pipeline_create(dilate_shaders[i]);
		}
		int pass = 0;
		for (int i = 0; i < PROGRAM_COUNT; ++i) {
			ShaderRD *program = programs[i];
			versions[i] = program->version_create();
			const int count = int(program->get_variant_count());
			DEV_ASSERT(pass + count <= PASS_COUNT);
			for (int variant = 0; variant < count; ++variant, ++pass) {
				shaders[pass] = program->version_get_shader(versions[i], variant);
				const bool mrt = pass == PREFILTER || pass == GATHER || pass == FLOOD_FILL || pass == FLOOD_FILL_TEMPORAL;
				auto blend = RD::PipelineColorBlendState::create_disabled(mrt ? 2 : 1);
				if (pass == COMPOSITE || pass == HIGHLIGHTS || pass == HIGHLIGHTS_NEAR) {
					auto &layer = blend.attachments.write[0];
					layer.enable_blend = true;
					layer.color_blend_op = RD::BLEND_OP_ADD;
					layer.alpha_blend_op = RD::BLEND_OP_ADD;
					layer.src_color_blend_factor = RD::BLEND_FACTOR_ONE;
					layer.dst_color_blend_factor = pass == COMPOSITE ? RD::BLEND_FACTOR_ONE_MINUS_SRC_ALPHA : RD::BLEND_FACTOR_ONE;
					if (pass == HIGHLIGHTS_NEAR) {
						layer.src_alpha_blend_factor = RD::BLEND_FACTOR_ONE;
						layer.dst_alpha_blend_factor = RD::BLEND_FACTOR_ONE;
						layer.write_a = true;
					} else {
						layer.write_a = false;
					}
				}
				pipelines[pass].setup(shaders[pass], RD::RENDER_PRIMITIVE_TRIANGLES, {}, {}, {}, blend, 0);
			}
		}
		DEV_ASSERT(pass == PASS_COUNT);
	}

	~Diaphragm() {
		for (auto &pipe : pipelines) {
			pipe.clear();
		}
		for (RID pipe : dilate_pipelines) {
			if (pipe.is_valid()) {
				RD::get_singleton()->free_rid(pipe);
			}
		}
		if (dilate_version.is_valid()) {
			dilate.version_free(dilate_version);
		}
		for (RID pipe : prepare_pipelines) {
			if (pipe.is_valid()) {
				RD::get_singleton()->free_rid(pipe);
			}
		}
		if (emit_pipeline.is_valid()) {
			RD::get_singleton()->free_rid(emit_pipeline);
		}
		if (emit_version.is_valid()) {
			emit.version_free(emit_version);
		}
		if (autofocus_pipeline.is_valid()) {
			RD::get_singleton()->free_rid(autofocus_pipeline);
		}
		if (autofocus_version.is_valid()) {
			autofocus.version_free(autofocus_version);
		}
		for (int i = 0; i < PROGRAM_COUNT; ++i) {
			programs[i]->version_free(versions[i]);
		}
	}
};

BokehDOF::BokehDOF(bool p_prefer_raster_effects) {
	prefer_raster_effects = p_prefer_raster_effects;

	// Initialize bokeh
	Vector<String> bokeh_modes;
	bokeh_modes.push_back("\n#define MODE_GEN_BLUR_SIZE\n");
	bokeh_modes.push_back("\n#define MODE_BOKEH_BOX\n#define OUTPUT_WEIGHT\n");
	bokeh_modes.push_back("\n#define MODE_BOKEH_BOX\n");
	bokeh_modes.push_back("\n#define MODE_BOKEH_HEXAGONAL\n#define OUTPUT_WEIGHT\n");
	bokeh_modes.push_back("\n#define MODE_BOKEH_HEXAGONAL\n");
	bokeh_modes.push_back("\n#define MODE_BOKEH_CIRCULAR\n#define OUTPUT_WEIGHT\n");
	bokeh_modes.push_back("\n#define MODE_COMPOSITE_BOKEH\n");
	if (prefer_raster_effects) {
		bokeh.raster_shader.initialize({ "#define PREFILTER", "#define CLASSIFY", "#define DILATE", "#define GATHER", "#define COMPOSITE" });
		bokeh.shader_version = bokeh.raster_shader.version_create();
		for (int i = 0; i < bokeh.RASTER_PASS_COUNT; ++i) {
			auto blend = RD::PipelineColorBlendState::create_disabled(i == bokeh.GATHER ? 2 : 1);
			if (i == bokeh.COMPOSITE) {
				auto &layer = blend.attachments.write[0];
				layer.enable_blend = true;
				layer.src_color_blend_factor = RD::BLEND_FACTOR_ONE;
				layer.dst_color_blend_factor = RD::BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
				layer.write_a = false;
			}
			bokeh.raster_pipelines[i].setup(bokeh.raster_shader.version_get_shader(bokeh.shader_version, i), RD::RENDER_PRIMITIVE_TRIANGLES, {}, {}, {}, blend, 0);
		}
	} else {
		bokeh.compute_shader.initialize(bokeh_modes);
		bokeh.compute_shader.set_variant_enabled(BOKEH_GEN_BOKEH_BOX_NOWEIGHT, false);
		bokeh.compute_shader.set_variant_enabled(BOKEH_GEN_BOKEH_HEXAGONAL_NOWEIGHT, false);
		bokeh.shader_version = bokeh.compute_shader.version_create();

		for (int i = 0; i < BOKEH_MAX; i++) {
			if (bokeh.compute_shader.is_variant_enabled(i)) {
				bokeh.compute_pipelines[i].create_compute_pipeline(bokeh.compute_shader.version_get_shader(bokeh.shader_version, i));
			}
		}
	}
}

BokehDOF::~BokehDOF() {
	if (diaphragm) {
		memdelete(diaphragm);
	}
	for (int i = 0; i < BOKEH_MAX; i++) {
		bokeh.compute_pipelines[i].free();
	}

	if (prefer_raster_effects) {
		bokeh.raster_shader.version_free(bokeh.shader_version);
	} else {
		bokeh.compute_shader.version_free(bokeh.shader_version);
	}
}

void BokehDOF::bokeh_dof_compute(const BokehBuffers &p_buffers, RID p_camera_attributes, float p_cam_znear, float p_cam_zfar, bool p_cam_orthogonal) {
	ERR_FAIL_COND_MSG(prefer_raster_effects, "Can't use compute version of bokeh depth of field with the mobile renderer.");

	UniformSetCacheRD *uniform_set_cache = UniformSetCacheRD::get_singleton();
	ERR_FAIL_NULL(uniform_set_cache);
	MaterialStorage *material_storage = MaterialStorage::get_singleton();
	ERR_FAIL_NULL(material_storage);

	bool dof_far = RSG::camera_attributes->camera_attributes_get_dof_far_enabled(p_camera_attributes);
	float dof_far_begin = RSG::camera_attributes->camera_attributes_get_dof_far_distance(p_camera_attributes);
	float dof_far_size = RSG::camera_attributes->camera_attributes_get_dof_far_transition(p_camera_attributes);
	bool dof_near = RSG::camera_attributes->camera_attributes_get_dof_near_enabled(p_camera_attributes);
	float dof_near_begin = RSG::camera_attributes->camera_attributes_get_dof_near_distance(p_camera_attributes);
	float dof_near_size = RSG::camera_attributes->camera_attributes_get_dof_near_transition(p_camera_attributes);
	float bokeh_size = RSG::camera_attributes->camera_attributes_get_dof_blur_amount(p_camera_attributes) * 64; // Base 64 pixel radius.

	bool use_jitter = RSG::camera_attributes->camera_attributes_get_dof_blur_use_jitter();
	RSE::DOFBokehShape bokeh_shape = RSG::camera_attributes->camera_attributes_get_dof_blur_bokeh_shape();
	RSE::DOFBlurQuality blur_quality = RSG::camera_attributes->camera_attributes_get_dof_blur_quality();

	// setup our push constant
	memset(&bokeh.push_constant, 0, sizeof(BokehPushConstant));
	bokeh.push_constant.blur_far_active = dof_far;
	bokeh.push_constant.blur_far_begin = dof_far_begin;
	bokeh.push_constant.blur_far_end = dof_far_begin + dof_far_size; // Only used with non-physically-based.
	bokeh.push_constant.use_physical_far = dof_far_size < 0.0;
	bokeh.push_constant.blur_size_far = bokeh_size; // Only used with physically-based.

	bokeh.push_constant.blur_near_active = dof_near;
	bokeh.push_constant.blur_near_begin = dof_near_begin;
	bokeh.push_constant.blur_near_end = dof_near_begin - dof_near_size; // Only used with non-physically-based.
	bokeh.push_constant.use_physical_near = dof_near_size < 0.0;
	bokeh.push_constant.blur_size_near = bokeh_size; // Only used with physically-based.

	bokeh.push_constant.use_jitter = use_jitter;
	bokeh.push_constant.jitter_seed = Math::randf() * 1000.0;

	bokeh.push_constant.z_near = p_cam_znear;
	bokeh.push_constant.z_far = p_cam_zfar;
	bokeh.push_constant.orthogonal = p_cam_orthogonal;
	bokeh.push_constant.blur_size = (dof_near_size < 0.0 && dof_far_size < 0.0) ? 32 : bokeh_size; // Cap with physically-based to keep performance reasonable.

	bokeh.push_constant.second_pass = false;
	bokeh.push_constant.half_size = false;

	bokeh.push_constant.blur_scale = 0.5;

	// setup our uniforms
	RID default_sampler = material_storage->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);

	RD::Uniform u_base_texture(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0, Vector<RID>({ default_sampler, p_buffers.base_texture }));
	RD::Uniform u_depth_texture(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0, Vector<RID>({ default_sampler, p_buffers.depth_texture }));
	RD::Uniform u_secondary_texture(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0, Vector<RID>({ default_sampler, p_buffers.secondary_texture }));
	RD::Uniform u_half_texture0(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0, Vector<RID>({ default_sampler, p_buffers.half_texture[0] }));
	RD::Uniform u_half_texture1(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0, Vector<RID>({ default_sampler, p_buffers.half_texture[1] }));

	RD::Uniform u_base_image(RD::UNIFORM_TYPE_IMAGE, 0, p_buffers.base_texture);
	RD::Uniform u_secondary_image(RD::UNIFORM_TYPE_IMAGE, 0, p_buffers.secondary_texture);
	RD::Uniform u_half_image0(RD::UNIFORM_TYPE_IMAGE, 0, p_buffers.half_texture[0]);
	RD::Uniform u_half_image1(RD::UNIFORM_TYPE_IMAGE, 0, p_buffers.half_texture[1]);

	RD::ComputeListID compute_list = RD::get_singleton()->compute_list_begin();

	/* FIRST PASS */
	// The alpha channel of the source color texture is filled with the expected circle size
	// If used for DOF far, the size is positive, if used for near, its negative.

	RID shader = bokeh.compute_shader.version_get_shader(bokeh.shader_version, BOKEH_GEN_BLUR_SIZE);
	ERR_FAIL_COND(shader.is_null());

	RD::get_singleton()->compute_list_bind_compute_pipeline(compute_list, bokeh.compute_pipelines[BOKEH_GEN_BLUR_SIZE].get_rid());

	RD::get_singleton()->compute_list_bind_uniform_set(compute_list, uniform_set_cache->get_cache(shader, 0, u_base_image), 0);
	RD::get_singleton()->compute_list_bind_uniform_set(compute_list, uniform_set_cache->get_cache(shader, 1, u_depth_texture), 1);

	bokeh.push_constant.size[0] = p_buffers.base_texture_size.x;
	bokeh.push_constant.size[1] = p_buffers.base_texture_size.y;

	RD::get_singleton()->compute_list_set_push_constant(compute_list, &bokeh.push_constant, sizeof(BokehPushConstant));

	RD::get_singleton()->compute_list_dispatch_threads(compute_list, p_buffers.base_texture_size.x, p_buffers.base_texture_size.y, 1);
	RD::get_singleton()->compute_list_add_barrier(compute_list);

	if (bokeh_shape == RSE::DOF_BOKEH_BOX || bokeh_shape == RSE::DOF_BOKEH_HEXAGON) {
		//second pass
		BokehMode mode = bokeh_shape == RSE::DOF_BOKEH_BOX ? BOKEH_GEN_BOKEH_BOX : BOKEH_GEN_BOKEH_HEXAGONAL;
		shader = bokeh.compute_shader.version_get_shader(bokeh.shader_version, mode);
		ERR_FAIL_COND(shader.is_null());

		RD::get_singleton()->compute_list_bind_compute_pipeline(compute_list, bokeh.compute_pipelines[mode].get_rid());

		static const int quality_samples[4] = { 6, 12, 12, 24 };

		bokeh.push_constant.steps = quality_samples[blur_quality];

		if (blur_quality == RSE::DOF_BLUR_QUALITY_VERY_LOW || blur_quality == RSE::DOF_BLUR_QUALITY_LOW) {
			//box and hexagon are more or less the same, and they can work in either half (very low and low quality) or full (medium and high quality_ sizes)

			RD::get_singleton()->compute_list_bind_uniform_set(compute_list, uniform_set_cache->get_cache(shader, 0, u_half_image0), 0);
			RD::get_singleton()->compute_list_bind_uniform_set(compute_list, uniform_set_cache->get_cache(shader, 1, u_base_texture), 1);

			bokeh.push_constant.size[0] = p_buffers.base_texture_size.x >> 1;
			bokeh.push_constant.size[1] = p_buffers.base_texture_size.y >> 1;
			bokeh.push_constant.half_size = true;
			bokeh.push_constant.blur_size *= 0.5;

		} else {
			//medium and high quality use full size
			RD::get_singleton()->compute_list_bind_uniform_set(compute_list, uniform_set_cache->get_cache(shader, 0, u_secondary_image), 0);
			RD::get_singleton()->compute_list_bind_uniform_set(compute_list, uniform_set_cache->get_cache(shader, 1, u_base_texture), 1);
		}

		RD::get_singleton()->compute_list_set_push_constant(compute_list, &bokeh.push_constant, sizeof(BokehPushConstant));

		RD::get_singleton()->compute_list_dispatch_threads(compute_list, bokeh.push_constant.size[0], bokeh.push_constant.size[1], 1);
		RD::get_singleton()->compute_list_add_barrier(compute_list);

		//third pass
		bokeh.push_constant.second_pass = true;

		if (blur_quality == RSE::DOF_BLUR_QUALITY_VERY_LOW || blur_quality == RSE::DOF_BLUR_QUALITY_LOW) {
			RD::get_singleton()->compute_list_bind_uniform_set(compute_list, uniform_set_cache->get_cache(shader, 0, u_half_image1), 0);
			RD::get_singleton()->compute_list_bind_uniform_set(compute_list, uniform_set_cache->get_cache(shader, 1, u_half_texture0), 1);
		} else {
			RD::get_singleton()->compute_list_bind_uniform_set(compute_list, uniform_set_cache->get_cache(shader, 0, u_base_image), 0);
			RD::get_singleton()->compute_list_bind_uniform_set(compute_list, uniform_set_cache->get_cache(shader, 1, u_secondary_texture), 1);
		}

		RD::get_singleton()->compute_list_set_push_constant(compute_list, &bokeh.push_constant, sizeof(BokehPushConstant));

		RD::get_singleton()->compute_list_dispatch_threads(compute_list, bokeh.push_constant.size[0], bokeh.push_constant.size[1], 1);
		RD::get_singleton()->compute_list_add_barrier(compute_list);

		if (blur_quality == RSE::DOF_BLUR_QUALITY_VERY_LOW || blur_quality == RSE::DOF_BLUR_QUALITY_LOW) {
			//forth pass, upscale for low quality

			shader = bokeh.compute_shader.version_get_shader(bokeh.shader_version, BOKEH_COMPOSITE);
			ERR_FAIL_COND(shader.is_null());

			RD::get_singleton()->compute_list_bind_compute_pipeline(compute_list, bokeh.compute_pipelines[BOKEH_COMPOSITE].get_rid());

			RD::get_singleton()->compute_list_bind_uniform_set(compute_list, uniform_set_cache->get_cache(shader, 0, u_base_image), 0);
			RD::get_singleton()->compute_list_bind_uniform_set(compute_list, uniform_set_cache->get_cache(shader, 1, u_half_texture1), 1);

			bokeh.push_constant.size[0] = p_buffers.base_texture_size.x;
			bokeh.push_constant.size[1] = p_buffers.base_texture_size.y;
			bokeh.push_constant.half_size = false;
			bokeh.push_constant.second_pass = false;

			RD::get_singleton()->compute_list_set_push_constant(compute_list, &bokeh.push_constant, sizeof(BokehPushConstant));

			RD::get_singleton()->compute_list_dispatch_threads(compute_list, p_buffers.base_texture_size.x, p_buffers.base_texture_size.y, 1);
		}
	} else {
		//circle

		shader = bokeh.compute_shader.version_get_shader(bokeh.shader_version, BOKEH_GEN_BOKEH_CIRCULAR);
		ERR_FAIL_COND(shader.is_null());

		//second pass
		RD::get_singleton()->compute_list_bind_compute_pipeline(compute_list, bokeh.compute_pipelines[BOKEH_GEN_BOKEH_CIRCULAR].get_rid());

		static const float quality_scale[4] = { 8.0, 4.0, 1.0, 0.5 };

		bokeh.push_constant.steps = 0;
		bokeh.push_constant.blur_scale = quality_scale[blur_quality];

		//circle always runs in half size, otherwise too expensive

		RD::get_singleton()->compute_list_bind_uniform_set(compute_list, uniform_set_cache->get_cache(shader, 0, u_half_image0), 0);
		RD::get_singleton()->compute_list_bind_uniform_set(compute_list, uniform_set_cache->get_cache(shader, 1, u_base_texture), 1);

		bokeh.push_constant.size[0] = p_buffers.base_texture_size.x >> 1;
		bokeh.push_constant.size[1] = p_buffers.base_texture_size.y >> 1;
		bokeh.push_constant.half_size = true;

		RD::get_singleton()->compute_list_set_push_constant(compute_list, &bokeh.push_constant, sizeof(BokehPushConstant));

		RD::get_singleton()->compute_list_dispatch_threads(compute_list, bokeh.push_constant.size[0], bokeh.push_constant.size[1], 1);
		RD::get_singleton()->compute_list_add_barrier(compute_list);

		//circle is just one pass, then upscale

		// upscale

		shader = bokeh.compute_shader.version_get_shader(bokeh.shader_version, BOKEH_COMPOSITE);
		ERR_FAIL_COND(shader.is_null());

		RD::get_singleton()->compute_list_bind_compute_pipeline(compute_list, bokeh.compute_pipelines[BOKEH_COMPOSITE].get_rid());

		RD::get_singleton()->compute_list_bind_uniform_set(compute_list, uniform_set_cache->get_cache(shader, 0, u_base_image), 0);
		RD::get_singleton()->compute_list_bind_uniform_set(compute_list, uniform_set_cache->get_cache(shader, 1, u_half_texture0), 1);

		bokeh.push_constant.size[0] = p_buffers.base_texture_size.x;
		bokeh.push_constant.size[1] = p_buffers.base_texture_size.y;
		bokeh.push_constant.half_size = false;
		bokeh.push_constant.second_pass = false;

		RD::get_singleton()->compute_list_set_push_constant(compute_list, &bokeh.push_constant, sizeof(BokehPushConstant));

		RD::get_singleton()->compute_list_dispatch_threads(compute_list, p_buffers.base_texture_size.x, p_buffers.base_texture_size.y, 1);
	}

	RD::get_singleton()->compute_list_end();
}

bool BokehDOF::get_deferred_composite(uint32_t p_eye, DeferredComposite &r_out) const {
	if (!diaphragm || p_eye >= RendererSceneRender::MAX_RENDER_VIEWS || diaphragm->deferred[p_eye].background.is_null()) {
		return false;
	}
	r_out = diaphragm->deferred[p_eye];
	return true;
}

bool BokehDOF::process_pre_temporal(const RenderDataRD *p_data, bool p_back_depth, bool p_temporal, bool p_defer_composite) {
	if (diaphragm) {
		for (DeferredComposite &composite : diaphragm->deferred) {
			composite = {};
		}
	}
	auto rb = p_data->render_buffers;
	const RID camera = p_data->camera_attributes;
	auto *attrs = RSG::camera_attributes;
	if (p_data->transparent_bg || !attrs->camera_attributes_uses_dof(camera)) {
		return false;
	}
	rb->mark_dof_used();
	const bool aaa = rb->get_postfx().profile == ViewportPostFX::AAA || attrs->get_camera_attributes(camera)->diaphragm.dof_physical_mode;
	static const bool trace = OS::get_singleton()->get_environment("ANGE_POSTFX_TRACE") == "1";
	if (trace) {
		rb->set_meta(SNAME("_ange_dof_taps"), aaa ? 37 : (p_temporal ? 9 : 13));
	}
	if (aaa) {
		return bokeh_dof_aaa(p_data, p_back_depth, p_temporal, p_defer_composite);
	}
	const Size2i max_full = rb->get_internal_size();
	const Size2i max_half = (max_full + Size2i(1, 1)) / 2;
	const Size2i max_tiles = (max_half + Size2i(7, 7)) / 8;
	const Size2i eff_full = rb->get_effective_internal_size();
	const Size2i eff_half = (eff_full + Size2i(1, 1)) / 2;
	const Size2i eff_tiles = (eff_half + Size2i(7, 7)) / 8;
	const bool drs_active = rb->is_dynamic_resolution_active();
	const StringName names[] = { SNAME("prefilter"), SNAME("tiles"), SNAME("dilated"), SNAME("near"), SNAME("far") };
	const StringName scope = SNAME("bokeh_dof");
	for (int i = 0; i < 5; ++i) {
		const bool tile = i == 1 || i == 2;
		if (!rb->has_texture(scope, names[i])) {
			rb->create_transient_texture(scope, names[i], RenderSceneBuffersRD::TRANSIENT_GROUP_DOF, tile ? RD::DATA_FORMAT_R16G16_SFLOAT : RD::DATA_FORMAT_R16G16B16A16_SFLOAT,
					RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT, RD::TEXTURE_SAMPLES_1, tile ? max_tiles : max_half);
		}
	}
	rb->begin_transient_group(RenderSceneBuffersRD::TRANSIENT_GROUP_DOF);
	auto pack_sz = [](const Size2i &s) -> uint32_t { return (uint32_t(s.y) << 16u) | (uint32_t(s.x) & 0xffffu); };
	struct {
		float near_z, far_z, near_focus, far_focus;
		float near_transition, far_transition, radius, phase;
		uint32_t near_enabled, far_enabled, orthogonal, temporal;
		uint32_t eff_full_packed, eff_half_packed, eff_tiles_packed, pad;
	} push{};
	push.eff_full_packed = pack_sz(eff_full);
	push.eff_half_packed = pack_sz(eff_half);
	push.eff_tiles_packed = pack_sz(eff_tiles);
	push.near_focus = attrs->camera_attributes_get_dof_near_distance(camera);
	push.far_focus = attrs->camera_attributes_get_dof_far_distance(camera);
	push.near_transition = attrs->camera_attributes_get_dof_near_transition(camera);
	push.far_transition = attrs->camera_attributes_get_dof_far_transition(camera);
	push.radius = 32.f * attrs->camera_attributes_get_dof_blur_amount(camera);
	push.phase = p_temporal ? float(RSG::rasterizer->get_frame_number() % 64) : 0.f;
	push.near_enabled = attrs->camera_attributes_get_dof_near_enabled(camera);
	push.far_enabled = attrs->camera_attributes_get_dof_far_enabled(camera);
	push.orthogonal = p_data->scene_data->cam_orthogonal;
	push.temporal = p_temporal;
	RD *rd = RD::get_singleton();
	auto *sets = UniformSetCacheRD::get_singleton();
	RID sampler = MaterialStorage::get_singleton()->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
	RID linear = MaterialStorage::get_singleton()->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
	auto sample = [&](int binding, RID texture, bool filtered = false) { return RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, binding, { filtered ? linear : sampler, texture }); };
	rd->draw_command_begin_label("Pre-temporal Bokeh DoF");
	for (uint32_t eye = 0; eye < rb->get_view_count(); ++eye) {
		RID color = rb->get_internal_texture(eye);
		RID depth = p_back_depth ? rb->get_texture_slice(RB_SCOPE_BUFFERS, RB_TEX_BACK_DEPTH, eye, 0) : rb->get_depth_texture(eye);
		push.near_z = p_data->scene_data->view_projection[eye].get_z_near();
		push.far_z = p_data->scene_data->view_projection[eye].get_z_far();
		RID images[5];
		for (int i = 0; i < 5; ++i) {
			images[i] = rb->get_texture_slice(scope, names[i], eye, 0);
		}
		auto *fbs = FramebufferCacheRD::get_singleton();
		for (int i = 0; i < bokeh.RASTER_PASS_COUNT; ++i) {
			RID shader = bokeh.raster_shader.version_get_shader(bokeh.shader_version, i);
			RID fb, set;
			if (i == bokeh.GATHER) {
				fb = fbs->get_cache(images[3], images[4]);
				set = sets->get_cache(shader, 0, sample(0, images[0]), sample(2, images[2]));
			} else if (i == bokeh.COMPOSITE) {
				fb = fbs->get_cache(color);
				set = sets->get_cache(shader, 0, sample(0, images[3], true), sample(1, depth), sample(2, images[2]), sample(3, images[4], true));
			} else {
				fb = fbs->get_cache(images[i]);
				set = i == bokeh.PREFILTER ? sets->get_cache(shader, 0, sample(0, color), sample(1, depth)) : sets->get_cache(shader, 0, sample(0, images[i - 1]));
			}
			const Size2i pass_sz = (i == bokeh.COMPOSITE) ? eff_full : ((i == bokeh.CLASSIFY || i == bokeh.DILATE) ? eff_tiles : eff_half);
			const Rect2i region = drs_active ? Rect2i(Point2i(), pass_sz) : Rect2i();
			auto list = rd->draw_list_begin(fb, i == bokeh.COMPOSITE ? RD::DRAW_DEFAULT_ALL : RD::DRAW_IGNORE_COLOR_ALL, Vector<Color>(), 1.0f, 0, region);
			rd->draw_list_bind_render_pipeline(list, bokeh.raster_pipelines[i].get_render_pipeline(RD::INVALID_ID, rd->framebuffer_get_format(fb)));
			rd->draw_list_bind_uniform_set(list, set, 0);
			rd->draw_list_set_push_constant(list, &push, sizeof(push));
			rd->draw_list_draw(list, false, 1, 3);
			rd->draw_list_end();
		}
	}
	rd->draw_command_end_label();
	return false;
}

bool BokehDOF::bokeh_dof_aaa(const RenderDataRD *p_data, bool p_back_depth, bool p_temporal, bool p_defer_composite) {
	if (!diaphragm) {
		diaphragm = memnew(Diaphragm);
	}
	const auto rb = p_data->render_buffers;
	const auto *camera = RSG::camera_attributes->get_camera_attributes(p_data->camera_attributes);
	const auto &lens = camera->diaphragm;
	struct {
		float near_z, far_z, near_focus, far_focus;
		float near_transition, far_transition, legacy_radius, frame;
		uint32_t near_enabled, far_enabled, orthogonal, physical;
		float focal_length_mm, aperture_fstop, focus_distance_m, max_coc_px;
		float blades, curvature, rotation, cats_eye;
		uint32_t autofocus_enabled;
		float chromatic_aberration, spherical_aberration;
		uint32_t max_rings;
		uint32_t eff_full_packed, eff_half_packed, eff_tiles_packed, scatter_enabled;
		float sector, inv_sector, cos_half, sph_k;
	} push{};
	static_assert(sizeof(push) == 128);
	const bool af_active = lens.dof_physical_mode && lens.autofocus_enabled;
	push.near_focus = camera->dof_blur_near_distance;
	push.far_focus = camera->dof_blur_far_distance;
	push.near_transition = camera->dof_blur_near_transition;
	push.far_transition = camera->dof_blur_far_transition;
	push.legacy_radius = 32.0f * camera->dof_blur_amount;
	push.frame = p_temporal ? float(RSG::rasterizer->get_frame_number() % 64) : -1.0f;
	push.near_enabled = camera->dof_blur_near_enabled;
	push.far_enabled = camera->dof_blur_far_enabled;
	push.orthogonal = p_data->scene_data->cam_orthogonal;
	push.physical = lens.dof_physical_mode;
	push.focal_length_mm = lens.focal_length_mm;
	push.aperture_fstop = lens.aperture_fstop;
	push.focus_distance_m = lens.focus_distance_m;
	push.max_coc_px = lens.max_coc_px;
	push.blades = lens.aperture_blades;
	push.curvature = lens.blade_curvature;
	push.rotation = lens.blade_rotation_rad;
	push.cats_eye = lens.cats_eye_vignetting;
	push.autofocus_enabled = af_active ? 1u : 0u;
	const PostFXTierBudget tier_budget = PostFXTier::budget_for(rb->get_postfx().tier);
	push.chromatic_aberration = lens.chromatic_aberration;
	push.spherical_aberration = lens.spherical_aberration;
	push.max_rings = tier_budget.dof_max_rings;

	const Size2i max_full = rb->get_internal_size();
	const Size2i max_half = (max_full + Size2i(1, 1)) / 2;
	const Size2i max_tiles = (max_half + Size2i(15, 15)) / 16;
	const Size2i eff_full = rb->get_effective_internal_size();
	const Size2i eff_half = (eff_full + Size2i(1, 1)) / 2;
	const Size2i eff_tiles = (eff_half + Size2i(15, 15)) / 16;
	const int32_t sz_push[4] = { eff_half.x, eff_half.y, eff_tiles.x, eff_tiles.y };
	// DRS crops the viewport, but the filtered textures keep their full allocation.
	const struct CompositePush {
		int32_t eff_half[2];
		float inv_bg_size[2];
	} composite_push = { { eff_half.x, eff_half.y }, { 1.0f / max_half.x, 1.0f / max_half.y } };
	static_assert(sizeof(CompositePush) == 16);
	const bool drs_active = rb->is_dynamic_resolution_active();
	const bool scatter_enabled = tier_budget.dof_max_scatter_sprites > 0;
	auto pack_sz = [](const Size2i &s) -> uint32_t { return (uint32_t(s.y) << 16u) | (uint32_t(s.x) & 0xffffu); };
	push.eff_full_packed = pack_sz(eff_full);
	push.eff_half_packed = pack_sz(eff_half);
	push.eff_tiles_packed = pack_sz(eff_tiles);
	push.scatter_enabled = scatter_enabled ? uint32_t(tier_budget.dof_max_scatter_sprites) : 0u;
	push.sector = float(Math::TAU) / MAX(float(lens.aperture_blades), 3.0f);
	push.inv_sector = 1.0f / push.sector;
	push.cos_half = std::cos(0.5f * push.sector);
	push.sph_k = Math::abs(lens.spherical_aberration) > 1e-4f
			? (lens.spherical_aberration >= 0.0f ? lens.spherical_aberration * 0.85f : lens.spherical_aberration * 0.55f)
			: 0.0f;
	const StringName scope = SNAME("bokeh_dof");
	RD *rd = RD::get_singleton();
	auto *sets = UniformSetCacheRD::get_singleton();
	auto *fbs = FramebufferCacheRD::get_singleton();
	auto *materials = MaterialStorage::get_singleton();
	RID nearest = materials->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
	RID linear = materials->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
	auto sample = [&](int binding, RID texture, bool filtered = false) {
		return RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, binding, { filtered ? linear : nearest, texture });
	};
	using Pass = Diaphragm::Pass;
	using DilatePass = Diaphragm::DilatePass;
	rd->draw_command_begin_label("Pre-temporal diaphragm DoF");
	RID autofocus_tex = TextureStorage::get_singleton()->texture_rd_get_default(TextureStorage::DEFAULT_RD_TEXTURE_WHITE);
	if (af_active) {
		RENDER_TIMESTAMP("DoF: Autofocus");
		Ref<BokehDofAFView> af;
		if (rb->has_custom_data(SNAME("bokeh_dof_af"))) {
			af = rb->get_custom_data(SNAME("bokeh_dof_af"));
		}
		if (af.is_null()) {
			af.instantiate();
			rb->set_custom_data(SNAME("bokeh_dof_af"), af);
		}
		if (!af->af_tex.is_valid()) {
			RD::TextureFormat tf;
			tf.width = 1;
			tf.height = 1;
			tf.format = RD::DATA_FORMAT_R32G32_SFLOAT;
			tf.usage_bits = RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT;
			PackedByteArray init_bytes;
			init_bytes.resize(2 * sizeof(float));
			memset(init_bytes.ptrw(), 0, init_bytes.size());
			Vector<PackedByteArray> init_data;
			init_data.push_back(init_bytes);
			af->af_tex = rd->texture_create(tf, RD::TextureView(), init_data);
		}
		if (!af->af_ssbo.is_valid()) {
			af->af_ssbo = rd->storage_buffer_create(2 * sizeof(float));
		}
		const uint64_t frame = RSG::rasterizer->get_frame_number();
		const bool snap_reset = !af->active || af->camera != p_data->scene_data->camera || af->cut_revision != p_data->scene_data->cut_revision || frame > af->last_frame + 2;
		af->active = true;
		af->camera = p_data->scene_data->camera;
		af->cut_revision = p_data->scene_data->cut_revision;
		af->last_frame = frame;

		struct AFParams {
			float roi_uv[2];
			float roi_radius_v;
			float near_z;
			float far_z;
			float min_distance;
			float max_distance;
			float speed;
			float hysteresis_m;
			float dt;
			float init_focus_m;
			uint32_t flags;
			int32_t eff_size[2];
			int32_t pad[2];
		} af_push{};
		af_push.roi_uv[0] = lens.autofocus_mode == 0 ? 0.5f : lens.autofocus_uv_x;
		af_push.roi_uv[1] = lens.autofocus_mode == 0 ? 0.5f : lens.autofocus_uv_y;
		af_push.roi_radius_v = lens.autofocus_mode == 0 ? 0.12f : 0.04f;
		af_push.near_z = p_data->scene_data->view_projection[0].get_z_near();
		af_push.far_z = p_data->scene_data->view_projection[0].get_z_far();
		af_push.min_distance = lens.autofocus_min_distance;
		af_push.max_distance = lens.autofocus_max_distance;
		af_push.speed = lens.autofocus_speed;
		af_push.hysteresis_m = lens.autofocus_hysteresis_m;
		af_push.dt = MAX(p_data->scene_data->time_step, 0.0f);
		af_push.init_focus_m = lens.focus_distance_m;
		af_push.flags = (p_data->scene_data->cam_orthogonal ? 1u : 0u) | (snap_reset ? 2u : 0u);
		af_push.eff_size[0] = eff_full.x;
		af_push.eff_size[1] = eff_full.y;

		const RID depth0 = p_back_depth ? rb->get_texture_slice(RB_SCOPE_BUFFERS, RB_TEX_BACK_DEPTH, 0, 0) : rb->get_depth_texture(0);
		RID af_set = sets->get_cache(diaphragm->autofocus_shader, 0,
				sample(0, depth0),
				RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 1, af->af_tex),
				RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 2, af->af_ssbo));
		RD::ComputeListID cl = rd->compute_list_begin();
		rd->compute_list_bind_compute_pipeline(cl, diaphragm->autofocus_pipeline);
		rd->compute_list_bind_uniform_set(cl, af_set, 0);
		rd->compute_list_set_push_constant(cl, &af_push, sizeof(af_push));
		rd->compute_list_dispatch(cl, 1, 1, 1);
		rd->compute_list_end();
		if (!af->readback_pending) {
			af->pending_generation = af->generation;
			af->readback_pending = rd->buffer_get_data_async(af->af_ssbo, callable_mp_static(&BokehDofAFView::receive_readback).bind(af, p_data->camera_attributes, af->generation)) == OK;
		}
		autofocus_tex = af->af_tex;
	} else if (rb->has_custom_data(SNAME("bokeh_dof_af"))) {
		Ref<BokehDofAFView> af = rb->get_custom_data(SNAME("bokeh_dof_af"));
		if (af.is_valid()) {
			af->active = false;
		}
	}
	Ref<BokehDofScatterView> scatter_view;
	if (rb->has_custom_data(SNAME("bokeh_dof_scatter"))) {
		scatter_view = rb->get_custom_data(SNAME("bokeh_dof_scatter"));
	}
	if (scatter_view.is_null()) {
		scatter_view.instantiate();
		rb->set_custom_data(SNAME("bokeh_dof_scatter"), scatter_view);
	}
	scatter_view->ensure_views(rb->get_view_count());

	const bool temporal_dof = p_temporal && lens.dof_temporal;
	// Only the temporal layers and full CoC survive the switch to the TAAU transient group.
	const bool defer_composite = p_defer_composite && temporal_dof;
	Ref<BokehDofTemporalView> tdof;
	bool tdof_reset = true;
	Size2i tdof_prev_eff_half = eff_half;
	if (temporal_dof) {
		if (rb->has_custom_data(SNAME("bokeh_dof_temporal"))) {
			tdof = rb->get_custom_data(SNAME("bokeh_dof_temporal"));
		}
		if (tdof.is_null()) {
			tdof.instantiate();
			rb->set_custom_data(SNAME("bokeh_dof_temporal"), tdof);
		}
		const uint64_t frame = RSG::rasterizer->get_frame_number();
		const auto &scene = *p_data->scene_data;
		const float active_focus_m = af_active ? lens.effective_focus_distance_m : lens.focus_distance_m;
		const bool optics_changed = Math::abs(active_focus_m - tdof->last_focus_m) > MAX(0.05f, active_focus_m * 0.02f) ||
				Math::abs(lens.aperture_fstop - tdof->last_fstop) > 0.05f ||
				Math::abs(lens.focal_length_mm - tdof->last_focal_mm) > 0.5f ||
				Math::abs(lens.spherical_aberration - tdof->last_sph) > 0.02f ||
				Math::abs(lens.chromatic_aberration - tdof->last_loca) > 0.02f;
		tdof_reset = !tdof->valid || tdof->camera != scene.camera || tdof->cut_revision != scene.cut_revision || tdof->last_frame + 1 != frame || optics_changed;
		tdof_prev_eff_half = tdof_reset ? eff_half : tdof->prev_eff_half;
		tdof->write_index ^= 1u;
		tdof->valid = true;
		tdof->last_frame = frame;
		tdof->camera = scene.camera;
		tdof->cut_revision = scene.cut_revision;
		tdof->prev_eff_half = eff_half;
		tdof->last_focus_m = active_focus_m;
		tdof->last_fstop = lens.aperture_fstop;
		tdof->last_focal_mm = lens.focal_length_mm;
		tdof->last_sph = lens.spherical_aberration;
		tdof->last_loca = lens.chromatic_aberration;
	} else if (rb->has_custom_data(SNAME("bokeh_dof_temporal"))) {
		Ref<BokehDofTemporalView> old_tdof = rb->get_custom_data(SNAME("bokeh_dof_temporal"));
		if (old_tdof.is_valid()) {
			old_tdof->valid = false;
		}
	}

	Projection tdof_correction;
	tdof_correction.set_depth_correction(p_data->scene_data->flip_y);

	// Reserve three half-res pixels of the 16-pixel tile for the soft rim, flood fill and upsampling.
	const bool wide_dilate = lens.max_coc_px > 26.0f;
	const uint32_t gather_spec = (lens.blade_curvature >= 0.999f ? 1u : 0u) |
			(lens.cats_eye_vignetting > 1e-4f ? 2u : 0u) |
			(Math::abs(lens.spherical_aberration) > 1e-4f ? 4u : 0u) |
			(lens.chromatic_aberration > 1e-4f ? 8u : 0u);
	for (uint32_t eye = 0; eye < rb->get_view_count(); ++eye) {
		push.near_z = p_data->scene_data->view_projection[eye].get_z_near();
		push.far_z = p_data->scene_data->view_projection[eye].get_z_far();
		const RID color = rb->get_internal_texture(eye);
		const RID depth = p_back_depth ? rb->get_texture_slice(RB_SCOPE_BUFFERS, RB_TEX_BACK_DEPTH, eye, 0) : rb->get_depth_texture(eye);
		auto target = [&](const StringName &name, Size2i size, RD::DataFormat format = RD::DATA_FORMAT_R16G16B16A16_SFLOAT, bool transient = true, uint32_t extra_usage = 0u) {
			if (!rb->has_texture(scope, name)) {
				const uint32_t usage = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | extra_usage;
				if (transient) {
					rb->create_transient_texture(scope, name, RenderSceneBuffersRD::TRANSIENT_GROUP_DOF, format, usage, RD::TEXTURE_SAMPLES_1, size);
				} else {
					rb->create_texture(scope, name, format, usage, RD::TEXTURE_SAMPLES_1, size);
				}
			}
			return rb->get_texture_slice(scope, name, eye, 0);
		};
		// full_coc is read later by TonemapMobile RCAS suppression so it stays persistent;
		// only scratch targets alias in TRANSIENT_GROUP_DOF, never temporal history.
		const uint32_t prep_extra = diaphragm->fuse_prepare ? uint32_t(RD::TEXTURE_USAGE_STORAGE_BIT) : 0u;
		const RID coc = target(SNAME("full_coc"), max_full, RD::DATA_FORMAT_R16_SFLOAT, false, prep_extra);
		const RID source = target(SNAME("prefilter"), max_half, RD::DATA_FORMAT_R16G16B16A16_SFLOAT, true, prep_extra);
		const RID highlights = diaphragm->fuse_prepare ? RID() : target(SNAME("highlights"), max_half);
		RID tile = target(SNAME("fg_tile_coc"), max_tiles, RD::DATA_FORMAT_R16G16B16A16_SFLOAT, true, RD::TEXTURE_USAGE_STORAGE_BIT);
		RID dilated, prev_dilated;
		const RID bg = target(SNAME("bg_gather"), max_half);
		const RID fg = target(SNAME("fg_gather"), max_half);
		RID bg_out, fg_out, bg_hist_read, fg_hist_read;
		if (temporal_dof) {
			const StringName bg_names[2] = { SNAME("bg_hist_0"), SNAME("bg_hist_1") };
			const StringName fg_names[2] = { SNAME("fg_hist_0"), SNAME("fg_hist_1") };
			const uint32_t wi = tdof->write_index;
			const uint32_t ri = wi ^ 1u;
			// Retain the final tile bounds alongside each history. Wide dilation
			// writes back to the first image, so put the persistent target there.
			const StringName tile_names[2] = { SNAME("fg_tile_hist_0"), SNAME("fg_tile_hist_1") };
			dilated = target(tile_names[wi], max_tiles, RD::DATA_FORMAT_R16G16B16A16_SFLOAT, false, RD::TEXTURE_USAGE_STORAGE_BIT);
			prev_dilated = target(tile_names[ri], max_tiles, RD::DATA_FORMAT_R16G16B16A16_SFLOAT, false, RD::TEXTURE_USAGE_STORAGE_BIT);
			if (wide_dilate) {
				SWAP(tile, dilated);
			}
			bg_out = target(bg_names[wi], max_half, RD::DATA_FORMAT_R16G16B16A16_SFLOAT, false);
			fg_out = target(fg_names[wi], max_half, RD::DATA_FORMAT_R16G16B16A16_SFLOAT, false);
			bg_hist_read = target(bg_names[ri], max_half, RD::DATA_FORMAT_R16G16B16A16_SFLOAT, false);
			fg_hist_read = target(fg_names[ri], max_half, RD::DATA_FORMAT_R16G16B16A16_SFLOAT, false);
		} else {
			dilated = target(SNAME("dilated_fg_coc"), max_tiles, RD::DATA_FORMAT_R16G16B16A16_SFLOAT, true, RD::TEXTURE_USAGE_STORAGE_BIT);
			bg_out = target(SNAME("bg_fill"), max_half);
			fg_out = target(SNAME("fg_fill"), max_half);
		}
		if (eye == 0) {
			rb->begin_transient_group(RenderSceneBuffersRD::TRANSIENT_GROUP_DOF);
		}
		const RID indirect_buf = scatter_view->indirect_bufs[eye];
		const RID far_buf = scatter_view->far_emitters[eye];
		const RID near_buf = scatter_view->near_emitters[eye];

		auto draw = [&](Pass pass, RID fb, const auto &...inputs) {
			const bool scatter = pass == Pass::HIGHLIGHTS || pass == Pass::HIGHLIGHTS_NEAR;
			const bool load = scatter || pass == Pass::COMPOSITE;
			RID set = sets->get_cache(diaphragm->shaders[pass], 0, inputs...);
			const Size2i extent = (pass == Pass::COC || pass == Pass::COMPOSITE) ? eff_full : eff_half;
			const Rect2i region = drs_active ? Rect2i(Point2i(), extent) : Rect2i();
			auto list = rd->draw_list_begin(fb, load ? RD::DRAW_DEFAULT_ALL : RD::DRAW_IGNORE_COLOR_ALL, Vector<Color>(), 1.0f, 0, region);
			const uint32_t spec = (pass == Pass::GATHER) ? gather_spec : 0u;
			rd->draw_list_bind_render_pipeline(list, diaphragm->pipelines[pass].get_render_pipeline(RD::INVALID_ID, rd->framebuffer_get_format(fb), false, 0, spec));
			rd->draw_list_bind_uniform_set(list, set, 0);
			if (pass == Pass::COMPOSITE) {
				rd->draw_list_set_push_constant(list, &composite_push, sizeof(composite_push));
			} else if (pass == Pass::FLOOD_FILL) {
				rd->draw_list_set_push_constant(list, sz_push, sizeof(sz_push));
			} else {
				rd->draw_list_set_push_constant(list, &push, sizeof(push));
			}
			if (scatter) {
				rd->draw_list_draw_indirect(list, false, indirect_buf, pass == Pass::HIGHLIGHTS_NEAR ? 16u : 0u, 1u, 16u);
			} else {
				rd->draw_list_draw(list, false, 1, 3);
			}
			rd->draw_list_end();
		};
		if (diaphragm->fuse_prepare) {
			if (eye == 0) {
				RENDER_TIMESTAMP("DoF: Prepare");
			}
			if (scatter_enabled) {
				const uint32_t init_args[8] = { 6u, 0u, 0u, 0u, 6u, 0u, 0u, 0u };
				rd->buffer_update(indirect_buf, 0, sizeof(init_args), init_args);
			}
			const int pv = scatter_enabled ? 0 : 1;
			RID prep_set = scatter_enabled
					? sets->get_cache(diaphragm->prepare_shaders[pv], 0,
							  sample(0, depth),
							  sample(1, color),
							  RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 2, indirect_buf),
							  RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 3, far_buf),
							  RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 4, near_buf),
							  RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 5, tile),
							  sample(6, autofocus_tex),
							  RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 7, coc),
							  RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 8, source))
					: sets->get_cache(diaphragm->prepare_shaders[pv], 0,
							  sample(0, depth),
							  sample(1, color),
							  RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 5, tile),
							  sample(6, autofocus_tex),
							  RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 7, coc),
							  RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 8, source));
			RD::ComputeListID cl = rd->compute_list_begin();
			rd->compute_list_bind_compute_pipeline(cl, diaphragm->prepare_pipelines[pv]);
			rd->compute_list_bind_uniform_set(cl, prep_set, 0);
			rd->compute_list_set_push_constant(cl, &push, sizeof(push));
			rd->compute_list_dispatch(cl, eff_tiles.x, eff_tiles.y, 1);
			auto dispatch_dilate = [&](DilatePass pass) {
				rd->compute_list_add_barrier(cl);
				RID set = sets->get_cache(diaphragm->dilate_shaders[pass], 0,
						sample(0, tile), RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 1, dilated));
				rd->compute_list_bind_compute_pipeline(cl, diaphragm->dilate_pipelines[pass]);
				rd->compute_list_bind_uniform_set(cl, set, 0);
				rd->compute_list_set_push_constant(cl, sz_push, sizeof(sz_push));
				rd->compute_list_dispatch(cl, (eff_tiles.x + 7) / 8, (eff_tiles.y + 7) / 8, 1);
			};
			dispatch_dilate(DilatePass::DILATE_ONLY);
			if (wide_dilate) {
				SWAP(tile, dilated);
				dispatch_dilate(DilatePass::DILATE_WIDE);
			}
			rd->compute_list_end();
		} else {
			if (eye == 0) {
				RENDER_TIMESTAMP("DoF: CoC");
			}
			draw(Pass::COC, fbs->get_cache(coc), sample(0, depth), sample(1, autofocus_tex));
			if (eye == 0) {
				RENDER_TIMESTAMP("DoF: Prefilter");
			}
			if (scatter_enabled) {
				draw(Pass::PREFILTER, fbs->get_cache(source, highlights), sample(0, color), sample(1, coc));
			} else {
				draw(Pass::PREFILTER_NO_SCATTER, fbs->get_cache(source), sample(0, color), sample(1, coc));
			}
			if (eye == 0) {
				RENDER_TIMESTAMP("DoF: Emit");
			}
			if (scatter_enabled) {
				const uint32_t init_args[8] = { 6u, 0u, 0u, 0u, 6u, 0u, 0u, 0u };
				rd->buffer_update(indirect_buf, 0, sizeof(init_args), init_args);
			}
			if (diaphragm->emit_pipeline.is_valid()) {
				RID emit_set = sets->get_cache(diaphragm->emit_shader, 0,
						sample(0, source),
						sample(1, highlights),
						RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 2, indirect_buf),
						RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 3, far_buf),
						RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 4, near_buf),
						RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 5, tile));
				const int32_t emit_push[4] = { eff_half.x, eff_half.y, scatter_enabled ? tier_budget.dof_max_scatter_sprites : 0, 0 };
				RD::ComputeListID emit_cl = rd->compute_list_begin();
				rd->compute_list_bind_compute_pipeline(emit_cl, diaphragm->emit_pipeline);
				rd->compute_list_bind_uniform_set(emit_cl, emit_set, 0);
				rd->compute_list_set_push_constant(emit_cl, emit_push, sizeof(emit_push));
				rd->compute_list_dispatch(emit_cl, eff_tiles.x, eff_tiles.y, 1);
				rd->compute_list_end();
			}
			if (eye == 0) {
				RENDER_TIMESTAMP("DoF: Tile+Dilate");
			}
			{
				RD::ComputeListID cl = rd->compute_list_begin();
				auto dispatch_dilate = [&](DilatePass pass) {
					RID set = sets->get_cache(diaphragm->dilate_shaders[pass], 0,
							sample(0, tile), RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 1, dilated));
					rd->compute_list_bind_compute_pipeline(cl, diaphragm->dilate_pipelines[pass]);
					rd->compute_list_bind_uniform_set(cl, set, 0);
					rd->compute_list_set_push_constant(cl, sz_push, sizeof(sz_push));
					rd->compute_list_dispatch(cl, (eff_tiles.x + 7) / 8, (eff_tiles.y + 7) / 8, 1);
				};
				dispatch_dilate(DilatePass::DILATE_ONLY);
				if (wide_dilate) {
					rd->compute_list_add_barrier(cl);
					SWAP(tile, dilated);
					dispatch_dilate(DilatePass::DILATE_WIDE);
				}
				rd->compute_list_end();
			}
		}
		if (eye == 0) {
			RENDER_TIMESTAMP("DoF: Gather");
		}
		draw(Pass::GATHER, fbs->get_cache(bg, fg), sample(0, source), sample(1, dilated, true));
		if (scatter_enabled) {
			if (eye == 0) {
				RENDER_TIMESTAMP("DoF: Scatter");
			}
			draw(Pass::HIGHLIGHTS, fbs->get_cache(bg), sample(0, source), RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1, far_buf));
			draw(Pass::HIGHLIGHTS_NEAR, fbs->get_cache(fg), sample(0, source), RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1, near_buf));
		}
		if (eye == 0) {
			RENDER_TIMESTAMP("DoF: FloodFill+Temporal");
		}
		if (temporal_dof) {
			struct TemporalDofPush {
				float reprojection[16];
				int32_t eff_half[2];
				int32_t prev_eff_half[2];
				int32_t eff_full[2];
				uint32_t flags;
				uint32_t pad;
			} tpush{};
			static_assert(sizeof(TemporalDofPush) == 96);
			const auto &scene = *p_data->scene_data;
			// DoF reprojects with the unjittered view matrices. Equal cameras map
			// p to the same texel only if the active history grid also matches.
			const bool camera_stationary = !tdof_reset && eff_half == tdof_prev_eff_half &&
					scene.cam_transform == scene.prev_cam_transform && scene.view_projection[eye] == scene.prev_view_projection[eye];
			const bool static_velocity = rb->is_velocity_static_cleared();
			if (!tdof_reset && !camera_stationary) {
				const Projection prev_proj = tdof_correction * scene.prev_view_projection[eye];
				const Projection curr_proj = tdof_correction * scene.view_projection[eye];
				const Projection reproj = prev_proj * scene.prev_cam_transform.affine_inverse() * scene.cam_transform * curr_proj.inverse();
				MaterialStorage::store_camera(reproj, tpush.reprojection);
			}
			tpush.eff_half[0] = eff_half.x;
			tpush.eff_half[1] = eff_half.y;
			tpush.prev_eff_half[0] = tdof_prev_eff_half.x;
			tpush.prev_eff_half[1] = tdof_prev_eff_half.y;
			tpush.eff_full[0] = eff_full.x;
			tpush.eff_full[1] = eff_full.y;
			const bool msaa_fallback = rb->get_msaa_3d() != RSE::VIEWPORT_MSAA_DISABLED && !rd->has_feature(RD::SUPPORTS_FRAMEBUFFER_DEPTH_RESOLVE);
			const bool has_vel = !static_velocity && !msaa_fallback && rb->has_velocity_buffer(false);
			const RID vel_tex = has_vel ? rb->get_velocity_buffer(false, eye) : TextureStorage::get_singleton()->texture_rd_get_default(TextureStorage::DEFAULT_RD_TEXTURE_BLACK);
			const RID prev_exp = ExposureHistogram::previous_eye(rb, eye);
			tpush.flags = (tdof_reset ? 1u : 0u) | (has_vel ? 2u : 0u) | (rb->get_view_count() > 1 ? 4u : 0u) |
					(camera_stationary ? 8u : 0u) | (static_velocity ? 16u : 0u);
			RID fb = fbs->get_cache(bg_out, fg_out);
			RID set = sets->get_cache(diaphragm->shaders[Pass::FLOOD_FILL_TEMPORAL], 0,
					sample(0, bg), sample(1, fg), sample(2, bg_hist_read, true), sample(3, fg_hist_read, true),
					sample(4, depth), sample(5, vel_tex), sample(6, prev_exp), sample(7, dilated, true), sample(8, prev_dilated, true));
			const Rect2i region = drs_active ? Rect2i(Point2i(), eff_half) : Rect2i();
			auto list = rd->draw_list_begin(fb, RD::DRAW_IGNORE_COLOR_ALL, Vector<Color>(), 1.0f, 0, region);
			rd->draw_list_bind_render_pipeline(list, diaphragm->pipelines[Pass::FLOOD_FILL_TEMPORAL].get_render_pipeline(RD::INVALID_ID, rd->framebuffer_get_format(fb)));
			rd->draw_list_bind_uniform_set(list, set, 0);
			rd->draw_list_set_push_constant(list, &tpush, sizeof(tpush));
			rd->draw_list_draw(list, false, 1, 3);
			rd->draw_list_end();
		} else {
			draw(Pass::FLOOD_FILL, fbs->get_cache(bg_out, fg_out), sample(0, bg), sample(1, fg), sample(2, dilated, true));
		}
		if (defer_composite) {
			diaphragm->deferred[eye] = { bg_out, fg_out, coc, eff_half, Vector2(composite_push.inv_bg_size[0], composite_push.inv_bg_size[1]) };
		} else {
			if (eye == 0) {
				RENDER_TIMESTAMP("DoF: Composite");
			}
			draw(Pass::COMPOSITE, fbs->get_cache(color), sample(0, bg_out, true), sample(1, fg_out, true), sample(2, coc));
		}
	}
	rd->draw_command_end_label();
	return defer_composite;
}
