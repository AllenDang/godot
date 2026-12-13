#pragma once

#include "half_res_air.h"

class ScreenVolumetricCloud {
	struct Programs;
	Programs *programs = nullptr;

public:
	using History = HalfResAirHistory;

	void render(const RenderDataRD *data, History &history, RID depth, RID framebuffer, float multiplier, uint64_t frame);
	~ScreenVolumetricCloud();
};
