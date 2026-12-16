#pragma once

#include "half_res_air.h"
#include "zbin_light_grid.h"

class HalfResLocalFog {
	struct Programs;
	Programs *programs = nullptr;

public:
	HalfResAirComposite compute(const RenderDataRD *data, HalfResAirHistory &history, RID depth, RID framebuffer, float multiplier,
			uint64_t frame, const RendererSceneRenderImplementation::ZBinLightGrid &grid, RID terrain, const RendererSceneRenderImplementation::AngeUnifiedParamsUBO &lighting, const Rect2i &scissor = Rect2i());
	~HalfResLocalFog();
};
