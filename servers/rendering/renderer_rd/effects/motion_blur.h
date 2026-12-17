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
	RID scan_kernel, scan_pipeline, need_kernel, need_pipeline, sparse_kernel, sparse_pipeline;
	enum GatherVariant {
		BLUR,
		BLUR_SEP_TRANS,
		RESOLVE,
		RESOLVE_SEP_TRANS,
		GATHER_VARIANT_COUNT,
	};
	RID gather_kernels[GATHER_VARIANT_COUNT];
	PipelineCacheRD gather_pipelines[GATHER_VARIANT_COUNT];
	bool supports_packed_output = false;

	struct GatherPush {
		uint32_t frame;
		uint32_t flags; // bit0: curved, bit1: force_opaque_alpha, bit2: sep_trans_ortho, bit3: sep_trans_upscaled, bit4: sparse history
		float inv_shutter_scale;
		float near_z;
		float far_z;
		uint32_t internal_size, color_size, flat_size;
		uint32_t sep_begin, sep_end;
		float flat_scale[2];
	};
	static_assert(sizeof(GatherPush) == 48);

	void dispatch(RID pipeline, RID set, Size2i size);
	void draw_gather(RID fb, RID set, const GatherPush &gather_push, int gather_variant);

public:
	MotionBlur();
	~MotionBlur();
	// Prepare once per enabled frame, before choosing the separate translucency pass.
	bool prepare_zero_motion(const Ref<RenderSceneBuffersRD> &rb, const RenderSceneDataRD &scene, const RendererEnvironmentStorage::MotionBlurSettings &settings, Size2i size, bool p_half_res_velocity);
	RID process(const Ref<RenderSceneBuffersRD> &rb, const RenderSceneDataRD &scene, const RendererEnvironmentStorage::MotionBlurSettings &settings, double dt, bool p_curved, bool p_fuse_sep_trans, bool p_force_opaque_alpha, bool p_resolve_only);
	static RID output_slice(const Ref<RenderSceneBuffersRD> &rb, uint32_t eye);
};
} //namespace RendererRD
