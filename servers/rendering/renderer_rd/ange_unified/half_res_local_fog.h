#pragma once

#include "ange_unified_types.h"
#include "half_res_air.h"

class HalfResLocalFog {
	struct Programs;
	Programs *programs = nullptr;

public:
	HalfResAirComposite compute(const RenderDataRD *data, HalfResAirHistory &history, RID depth, RID framebuffer, float multiplier,
			uint64_t frame, RID grid, RID volumes, RID terrain, const RendererSceneRenderImplementation::AngeUnifiedParamsUBO &lighting, const Rect2i &scissor = Rect2i());
	~HalfResLocalFog();
};
