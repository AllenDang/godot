/**************************************************************************/
/*  ange_temporal_upscaler.h                                              */
/**************************************************************************/

#pragma once

#include "core/math/projection.h"
#include "core/math/transform_3d.h"
#include "servers/rendering/renderer_rd/pipeline_cache_rd.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/ange_taau.glsl.gen.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_buffers_rd.h"
#include "servers/rendering/rendering_device.h"

namespace RendererSceneRenderImplementation {

// Lightweight Mobile Temporal Anti-Aliasing & Super-Resolution (SGSR2 / Mobile TAAU):
//   - Halton(2, 3) 8-phase sub-pixel projection jitter (eliminates sub-pixel foliage shimmer without MSAA)
//   - Pure Raster resolve (preserves AFBC / UBWC / AGX Lossless Compression on SceneColor!)
class AngeTemporalUpscaler {
private:
	struct alignas(16) TaauPushConstant {
		float curr_to_prev_clip[16];
		float internal_size[2];
		float inv_internal_size[2];
		float target_size[2];
		float jitter_uv[2];
		float blend_alpha;
		float sharpness;
		float reset_history;
		float pad0;
	};

	AngeTaauShaderRD shader;
	RID shader_version;
	PipelineCacheRD pipeline;
	RID linear_sampler;
	RID nearest_sampler;
	bool initialized = false;

public:
	void initialize();
	void free();

	static Vector2 compute_halton_jitter_pixels(uint64_t p_frame);

	// Resolves jittered `p_curr_color` + `p_curr_depth` into `r_resolved_color_tex`,
	// maintaining ping-pong history inside `p_rb` under context "ange_taau".
	RID resolve(
			uint64_t p_frame,
			Ref<RenderSceneBuffersRD> p_rb,
			RID p_curr_color,
			RID p_curr_depth,
			const Projection &p_curr_view_proj,
			const Projection &p_prev_view_proj,
			const Vector2 &p_jitter_pixels,
			bool p_prev_valid,
			float p_sharpness = 0.35f);
};

} // namespace RendererSceneRenderImplementation
