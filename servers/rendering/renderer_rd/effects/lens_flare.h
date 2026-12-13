#pragma once

#include "servers/rendering/renderer_rd/effects/tone_mapper.h"
#include "servers/rendering/renderer_rd/shaders/effects/anamorphic_bloom.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/effects/cinema_halation.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/effects/lens_flare_ghosts.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/effects/lens_flare_threshold.glsl.gen.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_buffers_rd.h"

namespace RendererRD {
class LensFlare {
	enum Pass { HALATION,
		ANAMORPHIC,
		THRESHOLD,
		GHOSTS,
		PASS_COUNT };
	CinemaHalationShaderRD halation;
	AnamorphicBloomShaderRD anamorphic;
	LensFlareThresholdShaderRD threshold;
	LensFlareGhostsShaderRD ghosts;
	ShaderRD *shaders[PASS_COUNT] = { &halation, &anamorphic, &threshold, &ghosts };
	RID versions[PASS_COUNT], kernels[PASS_COUNT], pipelines[PASS_COUNT];

public:
	LensFlare();
	~LensFlare();
	void process(const Ref<RenderSceneBuffersRD> &rb, uint32_t eye, RID source, float yaw, ToneMapper::TonemapSettings &settings);
};
} //namespace RendererRD
