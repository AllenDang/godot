/**************************************************************************/
/*  fsr2_upscaler.cpp                                                     */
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

#include "fsr2_upscaler.h"

#include "servers/rendering/renderer_rd/effects/mobile_taau.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_buffers_rd.h"

using namespace RendererRD;

FSR2TemporalUpscaler::FSR2TemporalUpscaler(TemporalKernels &p_kernels) :
		kernels(p_kernels) {}

FSR2TemporalUpscaler::~FSR2TemporalUpscaler() {
	for (FSR2Context *ctx : contexts) {
		if (ctx) {
			memdelete(ctx);
		}
	}
	contexts.clear();
	if (fsr2_effect) {
		memdelete(fsr2_effect);
		fsr2_effect = nullptr;
	}
}

bool FSR2TemporalUpscaler::configure(RenderSceneBuffersRD &rb, const Configuration &cfg) {
	if (!fsr2_effect) {
		fsr2_effect = memnew(FSR2Effect);
	}
	for (uint32_t i = 0; i < cfg.views; ++i) {
		FSR2Context *ctx = fsr2_effect->create_context(cfg.internal_size, cfg.target_size);
		if (!ctx) {
			for (FSR2Context *created : contexts) {
				memdelete(created);
			}
			contexts.clear();
			return false;
		}
		contexts.push_back(ctx);
	}
	constexpr uint32_t raster_usage = RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT;
	auto ensure = [&](const StringName &name, RD::DataFormat format, uint32_t usage, Size2i size) {
		if (!rb.has_texture(SNAME("taau"), name)) {
			rb.create_texture(SNAME("taau"), name, format, usage, RD::TEXTURE_SAMPLES_1, size, cfg.views);
		}
	};
	ensure(SNAME("motion"), RD::DATA_FORMAT_R16G16_SFLOAT, raster_usage, cfg.internal_size);
	ensure(SNAME("native_input"), RD::DATA_FORMAT_R16G16B16A16_SFLOAT, raster_usage, cfg.internal_size);
	ensure(SNAME("native_reactive"), RD::DATA_FORMAT_R8_UNORM, raster_usage, cfg.internal_size);
	ensure(SNAME("fsr2_radiance"), RD::DATA_FORMAT_R16G16B16A16_SFLOAT, RD::TEXTURE_USAGE_STORAGE_BIT | raster_usage, cfg.target_size);
	ensure(SNAME("native_result"), RD::DATA_FORMAT_R16G16B16A16_SFLOAT, raster_usage, cfg.target_size);
	return true;
}

StringName FSR2TemporalUpscaler::resolve(RenderSceneBuffersRD &rb, const Frame &f) {
	auto slice = [&](const StringName &name) {
		return rb.get_texture_slice(SNAME("taau"), name, f.eye, 0);
	};
	RID motion = slice(SNAME("motion"));
	RID radiance = slice(SNAME("native_input"));
	RID reactive_r8 = slice(SNAME("native_reactive"));
	MobileTAAU::convert_native_inputs(kernels, rb, f, motion, radiance, reactive_r8);

	RID fsr2_out = slice(SNAME("fsr2_radiance"));
	FSR2Effect::Parameters params{};
	params.context = contexts[f.eye];
	params.internal_size = rb.get_effective_internal_size();
	params.color = radiance;
	params.depth = f.depth;
	params.velocity = motion;
	params.reactive = reactive_r8;
	params.exposure = f.exposure;
	params.output = fsr2_out;
	params.z_near = f.near_z;
	params.z_far = f.far_z;
	params.fovy = f.fovy > 1e-4f ? f.fovy : 1.0f;
	params.jitter = f.jitter;
	params.delta_time = f.delta_time > 1e-5f ? f.delta_time : (1.0f / 60.0f);
	params.sharpness = CLAMP(f.sharpness, 0.0f, 1.0f);
	params.reset_accumulation = f.reset;
	params.reprojection = f.reprojection;

	RD::get_singleton()->draw_command_begin_label("FSR2 Temporal Upscale");
	fsr2_effect->upscale(params);
	RD::get_singleton()->draw_command_end_label();

	MobileTAAU::restore_native_exposure(kernels, rb, f, fsr2_out, slice(SNAME("native_result")));
	return SNAME("native_result");
}
