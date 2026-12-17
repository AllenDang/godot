#pragma once

#include "temporal_upscaler.h"

#include "servers/rendering/renderer_rd/pipeline_cache_rd.h"
#include "servers/rendering/renderer_rd/shaders/effects/asr_accumulate.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/effects/asr_prepare.glsl.gen.h"

namespace RendererRD {

// Arm ASR (Accuracy Super Resolution) 2-pass FP16 AFBC/UBWC raster fragment mobile temporal upscaler.
// Uses TRANSIENT_GROUP_TAAU scratch aliasing, native DRS sub-rect support, and zero-copy history output.
class ASRTemporalUpscaler final : public TemporalUpscaler {
	enum Pass { PREPARE, ACCUMULATE, PASS_COUNT };
	AsrPrepareShaderRD prepare;
	AsrAccumulateShaderRD accumulate;
	ShaderRD *shaders[PASS_COUNT] = { &prepare, &accumulate };
	RID versions[PASS_COUNT], kernels[PASS_COUNT];
	PipelineCacheRD pipelines[PASS_COUNT];
	uint32_t write_index = 0;
	const StringName history[2] = { SNAME("history_0"), SNAME("history_1") };
	const StringName luma_depth[2] = { SNAME("luma_depth_0"), SNAME("luma_depth_1") };

	void draw(Pass pass, RID fb, RID set, const Rect2i &region, uint32_t spec = 0);

public:
	~ASRTemporalUpscaler() override;
	bool configure(RenderSceneBuffersRD &rb, const Configuration &cfg) override;
	StringName resolve(RenderSceneBuffersRD &rb, const Frame &f) override;
};

} //namespace RendererRD
