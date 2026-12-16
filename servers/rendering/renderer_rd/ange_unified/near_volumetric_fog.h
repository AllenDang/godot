#pragma once

#include "zbin_light_grid.h"

#include "servers/rendering/renderer_rd/storage_rd/render_data_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_buffers_rd.h"
#include "servers/rendering/storage/environment_storage.h"

class NearVolumetricFog {
	struct Programs;
	Programs *programs = nullptr;

public:
	static constexpr int WIDTH = 128, HEIGHT = 72, DEPTH = 48;
	static constexpr float MAX_DISTANCE = 128.0f;
	struct History {
		Projection previous_view_projection;
		Transform3D previous_camera;
		RID environment;
		uint64_t frame = UINT64_MAX;
	};
	struct Inputs {
		const RendererSceneRenderImplementation::ZBinLightGrid &grid;
		RID irradiance, quarter_depth, previous_depth;
	};
	static constexpr float ULTRA_DISTANCE = 180.0f;
	static constexpr int ULTRA_WIDTH = 160, ULTRA_HEIGHT = 90, ULTRA_DEPTH = 64;
	static bool ultra(RenderSceneBuffersRD *buffers);
	static void configure(RenderSceneBuffersRD *buffers, int mode, bool dense);
	static int mode(RenderSceneBuffersRD *buffers);
	static RID texture(RenderSceneBuffersRD *buffers, bool shaft);
	void dispatch(RenderDataRD *data, History &history, const Inputs &inputs, const RendererSceneRenderImplementation::AngeUnifiedParamsUBO &lighting, double time, uint64_t frame);
	~NearVolumetricFog();
};
