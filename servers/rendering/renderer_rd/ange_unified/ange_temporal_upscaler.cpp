/**************************************************************************/
/*  ange_temporal_upscaler.cpp                                            */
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

#include "ange_temporal_upscaler.h"

#include "servers/rendering/renderer_rd/framebuffer_cache_rd.h"
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"
#include "servers/rendering/rendering_device.h"

namespace RendererSceneRenderImplementation {

namespace {

static float halton_seq(uint32_t p_index, uint32_t p_base) {
	float f = 1.0f;
	float r = 0.0f;
	uint32_t i = p_index;
	while (i > 0u) {
		f /= float(p_base);
		r += f * float(i % p_base);
		i /= p_base;
	}
	return r;
}

} // namespace

Vector2 AngeTemporalUpscaler::compute_halton_jitter_pixels(uint64_t p_frame) {
	const uint32_t phase = uint32_t(p_frame & 7u) + 1u;
	return Vector2(halton_seq(phase, 2u) - 0.5f, halton_seq(phase, 3u) - 0.5f);
}

void AngeTemporalUpscaler::initialize() {
	if (initialized) {
		return;
	}
	RD *rd = RD::get_singleton();

	Vector<String> variants;
	variants.push_back("");
	shader.initialize(variants);
	shader_version = shader.version_create();

	pipeline.setup(
			shader.version_get_shader(shader_version, 0),
			RD::RENDER_PRIMITIVE_TRIANGLES,
			RD::PipelineRasterizationState(),
			RD::PipelineMultisampleState(),
			RD::PipelineDepthStencilState(),
			RD::PipelineColorBlendState::create_disabled(1),
			0);

	RD::SamplerState ss_lin;
	ss_lin.mag_filter = RD::SAMPLER_FILTER_LINEAR;
	ss_lin.min_filter = RD::SAMPLER_FILTER_LINEAR;
	linear_sampler = rd->sampler_create(ss_lin);

	RD::SamplerState ss_near;
	ss_near.mag_filter = RD::SAMPLER_FILTER_NEAREST;
	ss_near.min_filter = RD::SAMPLER_FILTER_NEAREST;
	nearest_sampler = rd->sampler_create(ss_near);

	initialized = true;
}

void AngeTemporalUpscaler::free() {
	if (!initialized) {
		return;
	}
	RD *rd = RD::get_singleton();
	pipeline.clear();
	if (shader_version.is_valid()) {
		shader.version_free(shader_version);
		shader_version = RID();
	}
	if (linear_sampler.is_valid()) {
		rd->free_rid(linear_sampler);
		linear_sampler = RID();
	}
	if (nearest_sampler.is_valid()) {
		rd->free_rid(nearest_sampler);
		nearest_sampler = RID();
	}
	initialized = false;
}

RID AngeTemporalUpscaler::resolve(
		uint64_t p_frame,
		Ref<RenderSceneBuffersRD> p_rb,
		RID p_curr_color,
		RID p_curr_depth,
		const Projection &p_curr_view_proj,
		const Projection &p_prev_view_proj,
		const Vector2 &p_jitter_pixels,
		bool p_prev_valid,
		float p_sharpness) {
	if (!initialized) {
		initialize();
	}
	ERR_FAIL_COND_V(p_rb.is_null() || p_curr_color.is_null() || p_curr_depth.is_null(), p_curr_color);

	RD *rd = RD::get_singleton();
	const Size2i internal_sz = p_rb->get_internal_size();
	// Resolve at internal_size when 1.0x TAA is active, or target_size when scaling!
	const Size2i out_sz = internal_sz;
	const RD::DataFormat fmt = p_rb->get_base_data_format();

	const StringName ctx = SNAME("ange_taau");
	const StringName hist_a = SNAME("hist_0");
	const StringName hist_b = SNAME("hist_1");
	const uint32_t usage = RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_INPUT_ATTACHMENT_BIT;

	bool history_just_created = false;
	if (!p_rb->has_texture(ctx, hist_a) || p_rb->get_texture_slice_size(ctx, hist_a, 0) != out_sz) {
		if (p_rb->has_texture(ctx, hist_a)) {
			p_rb->clear_context(ctx);
		}
		p_rb->create_texture(ctx, hist_a, fmt, usage, RD::TEXTURE_SAMPLES_1, out_sz);
		p_rb->create_texture(ctx, hist_b, fmt, usage, RD::TEXTURE_SAMPLES_1, out_sz);
		history_just_created = true;
	}

	const bool odd = (p_frame & 1u) != 0u;
	RID dst_tex = p_rb->get_texture(ctx, odd ? hist_b : hist_a);
	RID prev_tex = p_rb->get_texture(ctx, odd ? hist_a : hist_b);
	RID dst_fb = FramebufferCacheRD::get_singleton()->get_cache(dst_tex);
	RD::FramebufferFormatID fb_fmt = rd->framebuffer_get_format(dst_fb);

	TaauPushConstant pc = {};
	const Projection curr_to_prev = p_prev_view_proj * p_curr_view_proj.inverse();
	for (int i = 0; i < 4; i++) {
		for (int j = 0; j < 4; j++) {
			pc.curr_to_prev_clip[i * 4 + j] = curr_to_prev.columns[i][j];
		}
	}
	pc.internal_size[0] = float(internal_sz.x);
	pc.internal_size[1] = float(internal_sz.y);
	pc.inv_internal_size[0] = 1.0f / float(MAX(internal_sz.x, 1));
	pc.inv_internal_size[1] = 1.0f / float(MAX(internal_sz.y, 1));
	pc.target_size[0] = float(out_sz.x);
	pc.target_size[1] = float(out_sz.y);
	pc.jitter_uv[0] = p_jitter_pixels.x * pc.inv_internal_size[0];
	pc.jitter_uv[1] = p_jitter_pixels.y * pc.inv_internal_size[1];
	pc.blend_alpha = 0.11f;
	pc.sharpness = p_sharpness;
	pc.reset_history = (!p_prev_valid || history_just_created) ? 1.0f : 0.0f;
	pc.pad0 = 0.0f;

	RD::Uniform u0(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0, Vector<RID>({ linear_sampler, p_curr_color }));
	RD::Uniform u1(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 1, Vector<RID>({ nearest_sampler, p_curr_depth }));
	RD::Uniform u2(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 2, Vector<RID>({ linear_sampler, history_just_created ? p_curr_color : prev_tex }));

	RID shader_rid = shader.version_get_shader(shader_version, 0);
	RID uset = UniformSetCacheRD::get_singleton()->get_cache(shader_rid, 0, u0, u1, u2);

	RD::DrawListID dl = rd->draw_list_begin(dst_fb, RD::DRAW_IGNORE_ALL);
	rd->draw_list_bind_render_pipeline(dl, pipeline.get_render_pipeline(RD::INVALID_ID, fb_fmt));
	rd->draw_list_bind_uniform_set(dl, uset, 0);
	rd->draw_list_set_push_constant(dl, &pc, sizeof(TaauPushConstant));
	rd->draw_list_draw(dl, false, 1u, 3u);
	rd->draw_list_end();

	return dst_tex;
}

} // namespace RendererSceneRenderImplementation
