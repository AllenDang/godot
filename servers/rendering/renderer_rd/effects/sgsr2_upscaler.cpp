/**************************************************************************/
/*  sgsr2_upscaler.cpp                                                    */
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

#include "sgsr2_upscaler.h"

#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_buffers_rd.h"
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"

using namespace RendererRD;

SGSR2TemporalUpscaler::~SGSR2TemporalUpscaler() {
	for (int i = 0; i < PASS_COUNT; ++i) {
		if (pipelines[i].is_valid()) {
			RD::get_singleton()->free_rid(pipelines[i]);
		}
		if (versions[i].is_valid()) {
			shaders[i]->version_free(versions[i]);
		}
	}
}

bool SGSR2TemporalUpscaler::configure(RenderSceneBuffersRD &rb, const Configuration &cfg) {
	for (int i = 0; i < PASS_COUNT; ++i) {
		shaders[i]->initialize(Vector<String>{ "" });
		versions[i] = shaders[i]->version_create();
		kernels[i] = shaders[i]->version_get_shader(versions[i], 0);
		pipelines[i] = RD::get_singleton()->compute_pipeline_create(kernels[i]);
		ERR_FAIL_COND_V(pipelines[i].is_null(), false);
	}
	auto allocate = [&](const StringName &name, Size2i size, RD::DataFormat format = RD::DATA_FORMAT_R16G16B16A16_SFLOAT, bool transient = false) {
		if (transient) {
			rb.create_transient_texture(SNAME("taau"), name, RenderSceneBuffersRD::TRANSIENT_GROUP_TAAU, format,
					RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT, RD::TEXTURE_SAMPLES_1, size, cfg.views);
		} else {
			rb.create_texture(SNAME("taau"), name, format,
					RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT, RD::TEXTURE_SAMPLES_1, size, cfg.views);
		}
	};
	for (int i = 0; i < 2; ++i) {
		allocate(history[i], cfg.target_size);
		allocate(motion[i], cfg.internal_size);
	}
	// Intra-frame scratch buffers alias cleanly with DoF and Post-Optics groups.
	allocate(SNAME("ycocg"), cfg.internal_size, RD::DATA_FORMAT_R16G16B16A16_SFLOAT, true);
	allocate(SNAME("activation"), cfg.internal_size, RD::DATA_FORMAT_R8G8_UNORM, true);
	return true;
}

void SGSR2TemporalUpscaler::dispatch(Pass pass, RID set, Size2i size) {
	// Separate lists let the RD graph track storage writes followed by sampled reads.
	RD *rd = RD::get_singleton();
	auto list = rd->compute_list_begin();
	rd->compute_list_bind_compute_pipeline(list, pipelines[pass]);
	rd->compute_list_bind_uniform_set(list, set, 0);
	rd->compute_list_dispatch(list, (size.x + 7) / 8, (size.y + 7) / 8, 1);
	rd->compute_list_end();
}

StringName SGSR2TemporalUpscaler::resolve(RenderSceneBuffersRD &rb, const Frame &f) {
	if (f.eye == 0) {
		write_index ^= 1;
	}
	auto slice = [&](const StringName &name) { return rb.get_texture_slice(SNAME("taau"), name, f.eye, 0); };
	auto sample = [](int binding, RID texture, bool linear = false) {
		RID sampler = MaterialStorage::get_singleton()->sampler_rd_get_default(linear ? RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR : RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
		return RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, binding, { sampler, texture });
	};
	auto image = [](int binding, RID texture) { return RD::Uniform(RD::UNIFORM_TYPE_IMAGE, binding, texture); };
	auto *sets = UniformSetCacheRD::get_singleton();
	RD::Uniform params(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 0, f.reconstruction_uniforms);
	RID current = slice(motion[write_index]);
	RID ycocg = slice(SNAME("ycocg"));
	RID activation = slice(SNAME("activation"));
	const Size2i eff = rb.get_effective_internal_size();
	RD::get_singleton()->draw_command_begin_label("SGSR2 Temporal");
	dispatch(CONVERT, sets->get_cache(kernels[CONVERT], 0, params, sample(1, f.color), sample(2, f.depth), sample(3, f.velocity), sample(4, f.reactive), image(6, current), image(7, ycocg)),
			eff);
	dispatch(ACTIVATE, sets->get_cache(kernels[ACTIVATE], 0, params, sample(1, current), sample(2, ycocg), sample(3, slice(motion[write_index ^ 1])), image(4, activation)),
			eff);
	dispatch(UPSCALE, sets->get_cache(kernels[UPSCALE], 0, params, sample(1, ycocg), sample(2, activation), image(3, slice(history[write_index])), sample(4, current), sample(7, slice(history[write_index ^ 1]), true), sample(8, f.previous_exposure)),
			rb.get_target_size());
	RD::get_singleton()->draw_command_end_label();
	return history[write_index];
}
