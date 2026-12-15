#pragma once

#include "servers/rendering/renderer_rd/pipeline_cache_rd.h"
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
	RID gather_kernels[2];
	PipelineCacheRD gather_pipelines[2];
	bool supports_packed_output = false;

	struct GatherPush {
		uint32_t frame;
		uint32_t flags; // bit0: curved, bit1: force_opaque_alpha, bit2: sep_trans_ortho, bit3: sep_trans_upscaled
		float inv_shutter_scale;
		float near_z;
		float far_z;
		float pad[3];
	};
	static_assert(sizeof(GatherPush) == 32);

	void dispatch(Pass pass, RID set, Size2i size, bool msaa = false);
	void draw_gather(RID fb, RID set, const GatherPush &gather_push, int gather_variant);

public:
	MotionBlur();
	~MotionBlur();
	RID process(const Ref<RenderSceneBuffersRD> &rb, const RenderSceneDataRD &scene, const RendererEnvironmentStorage::MotionBlurSettings &settings, Size2i size, double dt, RID p_color_override = RID(), bool p_curved = false, bool p_fuse_sep_trans = false, bool p_force_opaque_alpha = false, bool p_half_res_velocity = false);
	static RID output_slice(const Ref<RenderSceneBuffersRD> &rb, uint32_t eye);
};
} //namespace RendererRD
