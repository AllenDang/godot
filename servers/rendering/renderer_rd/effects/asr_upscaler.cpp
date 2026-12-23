/**************************************************************************/
/*  asr_upscaler.cpp                                                      */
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

#include "asr_upscaler.h"

#include "servers/rendering/renderer_rd/framebuffer_cache_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_buffers_rd.h"
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"
#include "servers/rendering/rendering_server_globals.h" // IWYU pragma: keep. RENDER_TIMESTAMP macro uses RSG.

using namespace RendererRD;

ASRTemporalUpscaler::~ASRTemporalUpscaler() {
	for (int i = 0; i < PASS_COUNT; ++i) {
		pipelines[i].clear();
		if (versions[i].is_valid()) {
			shaders[i]->version_free(versions[i]);
		}
	}
}

bool ASRTemporalUpscaler::configure(RenderSceneBuffersRD &rb, const Configuration &cfg) {
	const String fp16_def = RD::get_singleton()->has_feature(RD::SUPPORTS_HALF_FLOAT) ? "#define EXPLICIT_FP16\n" : "";
	for (int i = 0; i < PASS_COUNT; ++i) {
		shaders[i]->initialize(Vector<String>{ fp16_def });
		versions[i] = shaders[i]->version_create();
		kernels[i] = shaders[i]->version_get_shader(versions[i], 0);
		ERR_FAIL_COND_V(kernels[i].is_null(), false);
		auto blend = RD::PipelineColorBlendState::create_disabled(i == PREPARE ? 3 : 1);
		pipelines[i].setup(kernels[i], RD::RENDER_PRIMITIVE_TRIANGLES, {}, {}, {}, blend, 0);
	}
	// Raster COLOR_ATTACHMENT_BIT (no STORAGE_BIT) preserves Mali AFBC & Adreno UBWC lossless compression on all 6 ASR buffers.
	constexpr uint32_t raster_usage = RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT;
	auto allocate = [&](const StringName &name, Size2i size, RD::DataFormat format = RD::DATA_FORMAT_R16G16B16A16_SFLOAT, bool transient = false) {
		if (transient) {
			rb.create_transient_texture(SNAME("taau"), name, RenderSceneBuffersRD::TRANSIENT_GROUP_TAAU, format,
					raster_usage, RD::TEXTURE_SAMPLES_1, size, cfg.views);
		} else {
			rb.create_texture(SNAME("taau"), name, format,
					raster_usage, RD::TEXTURE_SAMPLES_1, size, cfg.views);
		}
	};
	for (int i = 0; i < 2; ++i) {
		allocate(history[i], cfg.target_size, RD::DATA_FORMAT_R16G16B16A16_SFLOAT, false);
		// Compact 4-byte/pixel RG16F linear-depth + perceptual-luma history for fast disocclusion.
		allocate(luma_depth[i], cfg.internal_size, RD::DATA_FORMAT_R16G16_SFLOAT, false);
	}
	// Intra-frame scratch buffers alias cleanly with DoF and Post-Optics in TRANSIENT_GROUP_TAAU.
	allocate(SNAME("asr_ycocg"), cfg.internal_size, RD::DATA_FORMAT_R16G16B16A16_SFLOAT, true);
	allocate(SNAME("asr_motion"), cfg.internal_size, RD::DATA_FORMAT_R16G16B16A16_SFLOAT, true);
	return true;
}

void ASRTemporalUpscaler::draw(Pass pass, RID fb, RID set, const Rect2i &region, uint32_t spec) {
	RD *rd = RD::get_singleton();
	auto list = rd->draw_list_begin(fb, RD::DRAW_IGNORE_COLOR_ALL, Vector<Color>(), 1.0f, 0, region);
	rd->draw_list_bind_render_pipeline(list, pipelines[pass].get_render_pipeline(RD::INVALID_ID, rd->framebuffer_get_format(fb), false, 0, spec));
	rd->draw_list_bind_uniform_set(list, set, 0);
	rd->draw_list_draw(list, false, 1, 3);
	rd->draw_list_end();
}

StringName ASRTemporalUpscaler::resolve(RenderSceneBuffersRD &rb, const Frame &f) {
	if (f.eye == 0) {
		write_index ^= 1;
	}
	auto slice = [&](const StringName &name) { return rb.get_texture_slice(SNAME("taau"), name, f.eye, 0); };
	auto sample = [](int binding, RID texture, bool linear = false) {
		RID sampler = MaterialStorage::get_singleton()->sampler_rd_get_default(linear ? RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR : RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
		return RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, binding, { sampler, texture });
	};
	auto *sets = UniformSetCacheRD::get_singleton();
	auto *fbs = FramebufferCacheRD::get_singleton();
	RD::Uniform params(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 0, f.reconstruction_uniforms);
	RID ycocg = slice(SNAME("asr_ycocg"));
	RID motion = slice(SNAME("asr_motion"));
	RID curr_ld = slice(luma_depth[write_index]);
	RID prev_ld = slice(luma_depth[write_index ^ 1]);
	const Size2i eff = rb.get_effective_internal_size();
	const Rect2i prep_region = (eff != rb.get_internal_size()) ? Rect2i(Point2i(), eff) : Rect2i();
	RD::get_singleton()->draw_command_begin_label("Arm ASR Temporal");
	if (f.eye == 0) {
		RENDER_TIMESTAMP("ASR: Prepare");
	}
	RID prep_fb = fbs->get_cache(ycocg, motion, curr_ld);
	// The high bit makes PipelineCacheRD supply all four booleans, including false.
	const uint32_t prepare_spec = uint32_t(f.static_motion || rb.is_velocity_static_cleared()) |
			(uint32_t(f.camera_stationary) << 1) | (uint32_t(rb.is_reactive_mask_empty()) << 2) |
			(uint32_t(f.simple_persp) << 3) | (1u << 4);
	draw(PREPARE, prep_fb,
			sets->get_cache(kernels[PREPARE], 0, params,
					sample(1, f.color), sample(2, f.depth), sample(3, f.velocity), sample(4, f.reactive),
					sample(5, prev_ld, true), sample(8, f.previous_exposure)),
			prep_region, prepare_spec);
	if (f.eye == 0) {
		RENDER_TIMESTAMP("ASR: Accumulate");
	}
	RID acc_fb = fbs->get_cache(slice(history[write_index]));
	draw(ACCUMULATE, acc_fb,
			sets->get_cache(kernels[ACCUMULATE], 0, params,
					sample(1, ycocg), sample(2, motion),
					sample(7, slice(history[write_index ^ 1]), true), sample(8, f.previous_exposure)),
			Rect2i());
	RD::get_singleton()->draw_command_end_label();
	return history[write_index];
}
