#pragma once

#include "servers/rendering/renderer_rd/storage_rd/render_data_rd.h"

class RadialLightShafts {
	struct Programs;
	Programs *programs = nullptr;

public:
	struct Light {
		float center[4] = {};
		float radiance[4] = {};
		bool active() const { return radiance[3] > 0; }
	};
	static Light project(const RenderDataRD *data);
	RID render(const RenderDataRD *data, const Light &light, RID depth, RID clouds, bool taau);
	~RadialLightShafts();
};
