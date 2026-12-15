#pragma once

#include "half_res_air.h"

class ScreenVolumetricCloud {
	struct Programs;
	Programs *programs = nullptr;

public:
	using History = HalfResAirHistory;

	HalfResAirComposite compute(const RenderDataRD *data, History &history, RID depth, RID framebuffer, float multiplier, uint64_t frame);
	void draw_bolt_into(RD::DrawListID draw, const RenderDataRD *data, RID depth, RID target, float gain, uint64_t frame);
	~ScreenVolumetricCloud();
};
