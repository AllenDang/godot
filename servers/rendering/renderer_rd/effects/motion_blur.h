#pragma once

#include "servers/rendering/renderer_rd/shaders/effects/motion_blur_flatten.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/effects/motion_blur_gather.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/effects/motion_blur_neighbor_max.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/effects/motion_blur_tile_max.glsl.gen.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_buffers_rd.h"
#include "servers/rendering/storage/environment_storage.h"

class RenderSceneDataRD;

namespace RendererRD {
class MotionBlur {
	enum Pass { FLATTEN, TILE_MAX, NEIGHBOR_MAX, GATHER, PASS_COUNT };
	MotionBlurFlattenShaderRD flatten;
	MotionBlurTileMaxShaderRD tile_max;
	MotionBlurNeighborMaxShaderRD neighbor_max;
	MotionBlurGatherShaderRD gather;
	ShaderRD *shaders[PASS_COUNT] = { &flatten, &tile_max, &neighbor_max, &gather };
	RID versions[PASS_COUNT], kernels[PASS_COUNT], pipelines[PASS_COUNT];
	RID msaa_kernel, msaa_pipeline;

	struct GatherPush {
		uint32_t frame;
		uint32_t curved;
		float inv_shutter_scale;
		uint32_t pad;
	};
	static_assert(sizeof(GatherPush) == 16);

	void dispatch(Pass pass, RID set, Size2i size, const GatherPush *gather_push = nullptr, bool msaa = false);

public:
	MotionBlur();
	~MotionBlur();
	RID process(const Ref<RenderSceneBuffersRD> &rb, const RenderSceneDataRD &scene, const RendererEnvironmentStorage::MotionBlurSettings &settings, Size2i size, double dt, RID p_color_override = RID(), bool p_curved = false);
	static RID output_slice(const Ref<RenderSceneBuffersRD> &rb, uint32_t eye);
};
} //namespace RendererRD
