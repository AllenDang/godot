#pragma once

#include "ange_unified_types.h"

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
		RID grid, volumes, terrain, irradiance, quarter_depth, previous_depth;
	};
	static void configure(RenderSceneBuffersRD *buffers, int mode);
	static int mode(RenderSceneBuffersRD *buffers);
	static RID texture(RenderSceneBuffersRD *buffers, bool shaft);
	void dispatch(RenderDataRD *data, History &history, const Inputs &inputs, const RendererSceneRenderImplementation::AngeUnifiedParamsUBO &lighting, double time, uint64_t frame);
	~NearVolumetricFog();
};
