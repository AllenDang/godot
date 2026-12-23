/**************************************************************************/
/*  separate_translucency.cpp                                             */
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

#include "separate_translucency.h"

#include "servers/rendering/renderer_rd/framebuffer_cache_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_data_rd.h"
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"

using namespace RendererRD;

#define RB_SCOPE_SEP_TRANS SNAME("separate_translucency")

namespace {
struct SepTransCompositePush {
	float target_size[2];
	float internal_size[2];
	float near_z;
	float far_z;
	uint32_t ortho;
	uint32_t upscaled;
};
} // namespace

SeparateTranslucency::SeparateTranslucency() {
	shader.initialize(Vector<String>{ "" });
	shader_version = shader.version_create();
	pipeline.setup(shader.version_get_shader(shader_version, 0), RD::RENDER_PRIMITIVE_TRIANGLES, {}, {}, {}, RD::PipelineColorBlendState::create_disabled(1), 0);
}

SeparateTranslucency::~SeparateTranslucency() {
	pipeline.clear();
	shader.version_free(shader_version);
}

RID SeparateTranslucency::framebuffer(const Ref<RenderSceneBuffersRD> &rb, bool p_use_msaa, bool p_resolve_depth) {
	constexpr uint32_t usage = RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT;
	const Size2i internal_size = rb->get_internal_size();
	if (!rb->has_texture(RB_SCOPE_SEP_TRANS, SNAME("color"))) {
		rb->create_texture(RB_SCOPE_SEP_TRANS, SNAME("color"), RD::DATA_FORMAT_R16G16B16A16_SFLOAT, usage, RD::TEXTURE_SAMPLES_1, internal_size);
	}
	if (!rb->has_texture(RB_SCOPE_SEP_TRANS, SNAME("modulate"))) {
		rb->create_texture(RB_SCOPE_SEP_TRANS, SNAME("modulate"), RD::DATA_FORMAT_R8_UNORM, usage, RD::TEXTURE_SAMPLES_1, internal_size);
	}
	RID col = rb->get_texture(RB_SCOPE_SEP_TRANS, SNAME("color"));
	RID mod = rb->get_texture(RB_SCOPE_SEP_TRANS, SNAME("modulate"));
	RD::FramebufferPass pass;
	pass.color_attachments = { 0, 1 };
	pass.depth_attachment = 2;
	Vector<RID> targets;
	if (p_use_msaa && !p_resolve_depth) {
		// The sampled R32F depth copy cannot serve as a depth attachment. Keep the
		// scene's multisample depth and resolve only the two translucent targets.
		const RD::TextureSamples samples = rb->get_texture_samples();
		RID color_msaa = rb->create_texture(RB_SCOPE_SEP_TRANS, SNAME("color_msaa"), RD::DATA_FORMAT_R16G16B16A16_SFLOAT, RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT, samples, internal_size, 0, 1, true, true);
		RID modulate_msaa = rb->create_texture(RB_SCOPE_SEP_TRANS, SNAME("modulate_msaa"), RD::DATA_FORMAT_R8_UNORM, RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT, samples, internal_size, 0, 1, true, true);
		targets = { color_msaa, modulate_msaa, rb->get_depth_msaa(), col, mod };
		pass.resolve_attachments = { 3, 4 };
	} else {
		targets = { col, mod, rb->get_depth_texture() };
	}
	return FramebufferCacheRD::get_singleton()->get_cache_multipass(targets, { pass }, rb->get_view_count());
}

RID SeparateTranslucency::output_slice(const Ref<RenderSceneBuffersRD> &rb, uint32_t p_eye) {
	return rb->get_texture_slice(RB_SCOPE_SEP_TRANS, SNAME("composited"), p_eye, 0);
}

RID SeparateTranslucency::composite(const Ref<RenderSceneBuffersRD> &rb, const RenderSceneDataRD &scene, RID p_scene_color, Size2i p_color_size, RID p_depth) {
	constexpr uint32_t usage = RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT;
	const uint32_t views = rb->get_view_count();
	const Size2i internal_size = rb->get_effective_internal_size();
	if (!rb->has_texture(RB_SCOPE_SEP_TRANS, SNAME("composited")) ||
			rb->get_texture_slice_size(RB_SCOPE_SEP_TRANS, SNAME("composited"), 0) != p_color_size) {
		rb->create_texture(RB_SCOPE_SEP_TRANS, SNAME("composited"), RD::DATA_FORMAT_R16G16B16A16_SFLOAT, usage, RD::TEXTURE_SAMPLES_1, p_color_size, views);
	}

	RD *rd = RD::get_singleton();
	auto *fbs = FramebufferCacheRD::get_singleton();
	auto *sets = UniformSetCacheRD::get_singleton();
	RID sampler = MaterialStorage::get_singleton()->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
	auto sample = [&](int binding, RID texture) {
		return RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, binding, { sampler, texture });
	};
	RID shader_rd = shader.version_get_shader(shader_version, 0);

	rd->draw_command_begin_label("Separate Translucency Composite");
	for (uint32_t eye = 0; eye < views; ++eye) {
		RID color_slice = views == 1 ? p_scene_color : (rb->has_taau_output() ? rb->get_taau_output_texture(eye) : rb->get_internal_texture(eye));
		RID trans_col = rb->get_texture_slice(RB_SCOPE_SEP_TRANS, SNAME("color"), eye, 0);
		RID trans_mod = rb->get_texture_slice(RB_SCOPE_SEP_TRANS, SNAME("modulate"), eye, 0);
		RID depth_slice = (views == 1 && p_depth.is_valid()) ? p_depth : rb->get_depth_texture(eye);
		RID dst = output_slice(rb, eye);
		RID fb = fbs->get_cache(dst);

		SepTransCompositePush push{};
		push.target_size[0] = float(p_color_size.x);
		push.target_size[1] = float(p_color_size.y);
		push.internal_size[0] = float(internal_size.x);
		push.internal_size[1] = float(internal_size.y);
		push.near_z = scene.view_projection[eye].get_z_near();
		push.far_z = scene.view_projection[eye].get_z_far();
		push.ortho = scene.cam_orthogonal ? 1u : 0u;
		push.upscaled = (p_color_size != internal_size) ? 1u : 0u;

		RID set = sets->get_cache(shader_rd, 0, sample(0, color_slice), sample(1, trans_col), sample(2, trans_mod), sample(3, depth_slice));
		auto list = rd->draw_list_begin(fb, RD::DRAW_IGNORE_COLOR_ALL);
		rd->draw_list_bind_render_pipeline(list, pipeline.get_render_pipeline(RD::INVALID_ID, rd->framebuffer_get_format(fb)));
		rd->draw_list_bind_uniform_set(list, set, 0);
		rd->draw_list_set_push_constant(list, &push, sizeof(push));
		rd->draw_list_draw(list, false, 1, 3);
		rd->draw_list_end();
	}
	rd->draw_command_end_label();
	return rb->get_texture(RB_SCOPE_SEP_TRANS, SNAME("composited"));
}
