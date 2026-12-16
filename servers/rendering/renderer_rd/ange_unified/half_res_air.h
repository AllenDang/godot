#pragma once

#include "servers/rendering/renderer_rd/storage_rd/render_data_rd.h"

struct HalfResAirComposite {
	RID pipeline;
	RID uniform_set;
	Rect2i scissor;
	bool valid() const { return pipeline.is_valid() && uniform_set.is_valid(); }
};

struct HalfResAirJob {
	RID march_pipeline, march_set;
	Size2i march_extent;
	uint8_t push[128] = {};
	uint32_t push_bytes = 0;
	RID temporal_pipeline, temporal_set;
	Size2i temporal_extent;
	const char *begin_label = nullptr;
	const char *end_label = nullptr;
	const char *ts_tag = nullptr;
	HalfResAirComposite composite;

	bool valid() const { return march_pipeline.is_valid() && temporal_pipeline.is_valid(); }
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
