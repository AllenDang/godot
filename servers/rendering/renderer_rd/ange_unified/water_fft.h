#pragma once

#include "servers/rendering/renderer_rd/storage_rd/render_data_rd.h"

class WaterFFT {
	struct Programs;
	Programs *programs = nullptr;

public:
	struct Textures {
		RID displacement, normal, planar;
	};
	Textures render(const RenderDataRD *data, const AABB &bounds, double time);
	~WaterFFT();
};
