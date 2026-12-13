#pragma once

#include "servers/rendering/renderer_rd/shaders/effects/bilateral_grid.glsl.gen.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_buffers_rd.h"

namespace RendererRD {
class BilateralGrid {
	BilateralGridShaderRD shader;
	RID version, pipelines[3];

public:
	BilateralGrid();
	~BilateralGrid();
	RID build(const Ref<RenderSceneBuffersRD> &rb, RID analysis, uint32_t eye, RID env, RID camera, uint64_t cut_revision, float dt, float temporal_speed);
};
} //namespace RendererRD
