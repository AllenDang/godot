#include "asr_upscaler.h"
#include "servers/rendering/rendering_server_globals.h"

#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_buffers_rd.h"
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"

using namespace RendererRD;

ASRTemporalUpscaler::~ASRTemporalUpscaler() {
	for (int i = 0; i < PASS_COUNT; ++i) {
		if (pipelines[i].is_valid()) {
			RD::get_singleton()->free_rid(pipelines[i]);
		}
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
		allocate(history[i], cfg.target_size, RD::DATA_FORMAT_R16G16B16A16_SFLOAT, false);
		// Compact 4-byte/pixel RG16F linear-depth + perceptual-luma history for fast disocclusion.
		allocate(luma_depth[i], cfg.internal_size, RD::DATA_FORMAT_R16G16_SFLOAT, false);
	}
	// Intra-frame scratch buffers alias cleanly with DoF and Post-Optics in TRANSIENT_GROUP_TAAU.
	allocate(SNAME("asr_ycocg"), cfg.internal_size, RD::DATA_FORMAT_R16G16B16A16_SFLOAT, true);
	allocate(SNAME("asr_motion"), cfg.internal_size, RD::DATA_FORMAT_R16G16B16A16_SFLOAT, true);
	return true;
}

void ASRTemporalUpscaler::dispatch(Pass pass, RID set, Size2i size) {
	RD *rd = RD::get_singleton();
	auto list = rd->compute_list_begin();
	rd->compute_list_bind_compute_pipeline(list, pipelines[pass]);
	rd->compute_list_bind_uniform_set(list, set, 0);
	rd->compute_list_dispatch(list, (size.x + 7) / 8, (size.y + 7) / 8, 1);
	rd->compute_list_end();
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
	auto image = [](int binding, RID texture) { return RD::Uniform(RD::UNIFORM_TYPE_IMAGE, binding, texture); };
	auto *sets = UniformSetCacheRD::get_singleton();
	RD::Uniform params(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 0, f.reconstruction_uniforms);
	RID ycocg = slice(SNAME("asr_ycocg"));
	RID motion = slice(SNAME("asr_motion"));
	RID curr_ld = slice(luma_depth[write_index]);
	RID prev_ld = slice(luma_depth[write_index ^ 1]);
	const Size2i eff = rb.get_effective_internal_size();
	RD::get_singleton()->draw_command_begin_label("Arm ASR Temporal");
	if (f.eye == 0) {
		RENDER_TIMESTAMP("ASR: Prepare");
	}
	dispatch(PREPARE, sets->get_cache(kernels[PREPARE], 0, params,
							  sample(1, f.color), sample(2, f.depth), sample(3, f.velocity), sample(4, f.reactive),
							  sample(5, prev_ld, true), image(6, ycocg), image(7, motion), image(8, curr_ld)),
			eff);
	if (f.eye == 0) {
		RENDER_TIMESTAMP("ASR: Accumulate");
	}
	dispatch(ACCUMULATE, sets->get_cache(kernels[ACCUMULATE], 0, params,
								 sample(1, ycocg), sample(2, motion), image(3, slice(history[write_index])),
								 sample(7, slice(history[write_index ^ 1]), true), sample(8, f.previous_exposure)),
			rb.get_target_size());
	RD::get_singleton()->draw_command_end_label();
	return history[write_index];
}
