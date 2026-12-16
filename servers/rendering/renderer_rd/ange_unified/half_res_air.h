#pragma once

#include "servers/rendering/renderer_rd/storage_rd/render_data_rd.h"

struct HalfResAirComposite {
	RID pipeline;
	RID uniform_set;
	Rect2i scissor;
	bool valid() const { return pipeline.is_valid() && uniform_set.is_valid(); }
};

struct HalfResAirHistory {
	Projection view_projection;
	Vector3 eye;
	Vector2 wind;
	RID environment;
	uint64_t frame = UINT64_MAX;
	int phases = 0;
	Rect2i fog_rect, older_fog_rect;
	Size2i full_size;
	RID current, even, odd, depth_even, depth_odd;
};
