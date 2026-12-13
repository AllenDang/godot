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

#include "core/os/os.h"

#include "servers/rendering/renderer_rd/framebuffer_cache_rd.h"
#include "servers/rendering/renderer_rd/shaders/effects/bokeh_dof_aaa_coc.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/effects/bokeh_dof_aaa_composite.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/effects/bokeh_dof_aaa_dilate.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/effects/bokeh_dof_aaa_gather.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/effects/bokeh_dof_aaa_highlights.glsl.gen.h"
#include "servers/rendering/renderer_rd/storage_rd/render_data_rd.h"
#include "servers/rendering/renderer_compositor.h"
#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"
#include "servers/rendering/rendering_server_globals.h"
#include "servers/rendering/storage/camera_attributes_storage.h"

using namespace RendererRD;

struct BokehDOF::Diaphragm {
	enum Pass { COC, PREFILTER, TILE_MIN, DILATE, GATHER, HIGHLIGHTS, FLOOD_FILL, COMPOSITE, PASS_COUNT };
	BokehDofAaaCocShaderRD coc;
	BokehDofAaaDilateShaderRD dilate;
	BokehDofAaaGatherShaderRD gather;
	BokehDofAaaHighlightsShaderRD highlights;
	BokehDofAaaCompositeShaderRD composite;
	ShaderRD *programs[5] = { &coc, &dilate, &gather, &highlights, &composite };
	RID versions[5];
	RID shaders[PASS_COUNT];
	PipelineCacheRD pipelines[PASS_COUNT];

	Diaphragm() {
		coc.initialize({ "", "#define PREFILTER" });
		dilate.initialize({ "", "#define DILATE" });
		gather.initialize(Vector<String>{ "" });
		highlights.initialize(Vector<String>{ "" });
		composite.initialize({ "#define FLOOD_FILL", "" });
		int pass = 0;
		for (int i = 0; i < 5; ++i) {
			ShaderRD *program = programs[i];
			versions[i] = program->version_create();
			const int count = (program == &gather || program == &highlights) ? 1 : 2;
			for (int variant = 0; variant < count; ++variant, ++pass) {
				shaders[pass] = program->version_get_shader(versions[i], variant);
				const bool mrt = pass == PREFILTER || pass == GATHER || pass == FLOOD_FILL;
				auto blend = RD::PipelineColorBlendState::create_disabled(mrt ? 2 : 1);
				if (pass == COMPOSITE || pass == HIGHLIGHTS) {
					auto &layer = blend.attachments.write[0];
					layer.enable_blend = true;
					layer.src_color_blend_factor = RD::BLEND_FACTOR_ONE;
					layer.dst_color_blend_factor = pass == COMPOSITE ? RD::BLEND_FACTOR_ONE_MINUS_SRC_ALPHA : RD::BLEND_FACTOR_ONE;
					layer.write_a = false;
				}
				pipelines[pass].setup(shaders[pass], RD::RENDER_PRIMITIVE_TRIANGLES, {}, {}, {}, blend, 0);
			}
		}
	}

	~Diaphragm() {
		for (int i = 0; i < 5; ++i) {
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

void BokehDOF::process_pre_temporal(const RenderDataRD *p_data, bool p_back_depth, bool p_temporal) {
	auto rb = p_data->render_buffers;
	const RID camera = p_data->camera_attributes;
	auto *attrs = RSG::camera_attributes;
	if (p_data->transparent_bg || !attrs->camera_attributes_uses_dof(camera)) {
		return;
	}
	rb->mark_dof_used();
	const bool aaa = rb->get_postfx().profile == ViewportPostFX::AAA || attrs->get_camera_attributes(camera)->diaphragm.dof_physical_mode;
	static const bool trace = OS::get_singleton()->get_environment("ANGE_POSTFX_TRACE") == "1";
	if (trace) {
		rb->set_meta(SNAME("_ange_dof_taps"), aaa ? 37 : (p_temporal ? 9 : 13));
	}
	if (aaa) {
		bokeh_dof_aaa(p_data, p_back_depth, p_temporal);
		return;
	}
	const Size2i half = (rb->get_internal_size() + Size2i(1, 1)) / 2;
	const Size2i tiles = (half + Size2i(7, 7)) / 8;
	const StringName names[] = { SNAME("prefilter"), SNAME("tiles"), SNAME("dilated"), SNAME("near"), SNAME("far") };
	const StringName scope = SNAME("bokeh_dof");
	for (int i = 0; i < 5; ++i) {
		const bool tile = i == 1 || i == 2;
		if (!rb->has_texture(scope, names[i])) {
			rb->create_texture(scope, names[i], tile ? RD::DATA_FORMAT_R16G16_SFLOAT : RD::DATA_FORMAT_R16G16B16A16_SFLOAT,
					RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT, RD::TEXTURE_SAMPLES_1, tile ? tiles : half);
		}
	}
	struct {
		float near_z, far_z, near_focus, far_focus;
		float near_transition, far_transition, radius, phase;
		uint32_t near_enabled, far_enabled, orthogonal, temporal;
	} push{};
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
				set = i == bokeh.PREFILTER ? sets->get_cache(shader, 0, sample(0, color), sample(1, depth)) :
						sets->get_cache(shader, 0, sample(0, images[i - 1]));
			}
			auto list = rd->draw_list_begin(fb, i == bokeh.COMPOSITE ? RD::DRAW_DEFAULT_ALL : RD::DRAW_IGNORE_COLOR_ALL);
			rd->draw_list_bind_render_pipeline(list, bokeh.raster_pipelines[i].get_render_pipeline(RD::INVALID_ID, rd->framebuffer_get_format(fb)));
			rd->draw_list_bind_uniform_set(list, set, 0);
			rd->draw_list_set_push_constant(list, &push, sizeof(push));
			rd->draw_list_draw(list, false, 1, 3);
			rd->draw_list_end();
		}
	}
	rd->draw_command_end_label();
}

void BokehDOF::bokeh_dof_aaa(const RenderDataRD *p_data, bool p_back_depth, bool p_temporal) {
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
	} push{};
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

	const Size2i full = rb->get_internal_size();
	const Size2i half = (full + Size2i(1, 1)) / 2;
	const Size2i tiles = (half + Size2i(15, 15)) / 16;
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
	rd->draw_command_begin_label("Pre-temporal diaphragm DoF");
	for (uint32_t eye = 0; eye < rb->get_view_count(); ++eye) {
		push.near_z = p_data->scene_data->view_projection[eye].get_z_near();
		push.far_z = p_data->scene_data->view_projection[eye].get_z_far();
		const RID color = rb->get_internal_texture(eye);
		const RID depth = p_back_depth ? rb->get_texture_slice(RB_SCOPE_BUFFERS, RB_TEX_BACK_DEPTH, eye, 0) : rb->get_depth_texture(eye);
		auto target = [&](const StringName &name, Size2i size, RD::DataFormat format = RD::DATA_FORMAT_R16G16B16A16_SFLOAT) {
			if (!rb->has_texture(scope, name)) {
				rb->create_texture(scope, name, format, RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT, RD::TEXTURE_SAMPLES_1, size);
			}
			return rb->get_texture_slice(scope, name, eye, 0);
		};
		const RID coc = target(SNAME("full_coc"), full, RD::DATA_FORMAT_R16_SFLOAT);
		const RID source = target(SNAME("prefilter"), half);
		const RID highlights = target(SNAME("highlights"), half);
		RID tile = target(SNAME("fg_tile_coc"), tiles, RD::DATA_FORMAT_R16_SFLOAT);
		RID dilated = target(SNAME("dilated_fg_coc"), tiles, RD::DATA_FORMAT_R16_SFLOAT);
		const RID bg = target(SNAME("bg_gather"), half);
		const RID fg = target(SNAME("fg_gather"), half);
		const RID bg_fill = target(SNAME("bg_fill"), half);
		const RID fg_fill = target(SNAME("fg_fill"), half);

		auto draw = [&](Pass pass, RID fb, const auto &...inputs) {
			const bool scatter = pass == Pass::HIGHLIGHTS;
			const bool load = scatter || pass == Pass::COMPOSITE;
			RID set = sets->get_cache(diaphragm->shaders[pass], 0, inputs...);
			auto list = rd->draw_list_begin(fb, load ? RD::DRAW_DEFAULT_ALL : RD::DRAW_IGNORE_COLOR_ALL);
			rd->draw_list_bind_render_pipeline(list, diaphragm->pipelines[pass].get_render_pipeline(RD::INVALID_ID, rd->framebuffer_get_format(fb)));
			rd->draw_list_bind_uniform_set(list, set, 0);
			if (pass == Pass::COC || pass == Pass::PREFILTER || pass == Pass::GATHER || scatter) {
				rd->draw_list_set_push_constant(list, &push, sizeof(push));
			}
			rd->draw_list_draw(list, false, scatter ? half.x * half.y : 1, scatter ? 6 : 3);
			rd->draw_list_end();
		};
		draw(Pass::COC, fbs->get_cache(coc), sample(0, depth));
		draw(Pass::PREFILTER, fbs->get_cache(source, highlights), sample(0, color), sample(1, coc));
		draw(Pass::TILE_MIN, fbs->get_cache(tile), sample(0, source));
		draw(Pass::DILATE, fbs->get_cache(dilated), sample(0, tile));
		if (lens.max_coc_px > 32.0f) {
			// A 24 half-pixel radius can reach a second tile.
			SWAP(tile, dilated);
			draw(Pass::DILATE, fbs->get_cache(dilated), sample(0, tile));
		}
		draw(Pass::GATHER, fbs->get_cache(bg, fg), sample(0, source), sample(1, dilated), sample(2, highlights));
		draw(Pass::HIGHLIGHTS, fbs->get_cache(bg), sample(0, source), sample(1, highlights));
		draw(Pass::FLOOD_FILL, fbs->get_cache(bg_fill, fg_fill), sample(0, bg), sample(1, fg));
		draw(Pass::COMPOSITE, fbs->get_cache(color), sample(0, bg_fill, true), sample(1, fg_fill, true), sample(2, coc));
	}
	rd->draw_command_end_label();
}
