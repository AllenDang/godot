#pragma once

#include "half_res_air.h"

class WorldVolumetricShafts {
	struct Programs;
	Programs *programs = nullptr;

public:
	void render(const RenderDataRD *data, HalfResAirHistory &history, RID depth, RID framebuffer, float multiplier, uint64_t frame);
	~WorldVolumetricShafts();
};
