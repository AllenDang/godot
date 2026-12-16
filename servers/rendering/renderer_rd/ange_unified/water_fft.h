#pragma once

#include "servers/rendering/renderer_rd/storage_rd/render_data_rd.h"

class WaterFFT {
	struct Programs;
	Programs *programs = nullptr;
	// Outside the last dispatch this persistent texture is transparent black.
	RID previous_planar;
	Rect2i previous_rect;

public:
	struct Textures {
		RID displacement, normal, planar;
	};
	Textures render(const RenderDataRD *data, const AABB &bounds, const AABB &lake_cull_aabb, RID opaque_depth, double time);
	~WaterFFT();
};
