#pragma once

#include "servers/rendering/renderer_rd/storage_rd/render_data_rd.h"

struct HalfResAirHistory {
	Projection view_projection;
	Vector3 eye;
	Vector2 wind;
	RID environment;
	uint64_t frame = UINT64_MAX;
	int phases = 0;
};
