#pragma once

#include "servers/rendering/renderer_rd/storage_rd/render_data_rd.h"

class ScreenVolumetricCloud {
	struct Programs;
	Programs *programs = nullptr;

public:
	struct History {
		Projection view_projection;
		Vector3 eye;
		Vector2 wind;
		RID environment;
		uint64_t frame = UINT64_MAX;
	};

	void render(const RenderDataRD *data, History &history, RID depth, RID framebuffer, float multiplier, uint64_t frame);
	~ScreenVolumetricCloud();
};
