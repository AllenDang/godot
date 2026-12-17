#pragma once

#include "servers/rendering/renderer_rd/pipeline_cache_rd.h"
#include "servers/rendering/renderer_rd/shaders/effects/separate_translucency_composite.glsl.gen.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_buffers_rd.h"

class RenderSceneDataRD;

namespace RendererRD {

class SeparateTranslucency {
	SeparateTranslucencyCompositeShaderRD shader;
	RID shader_version;
	PipelineCacheRD pipeline;

public:
	SeparateTranslucency();
	~SeparateTranslucency();

	static RID framebuffer(const Ref<RenderSceneBuffersRD> &rb, bool p_use_msaa, bool p_resolve_depth);
	RID composite(const Ref<RenderSceneBuffersRD> &rb, const RenderSceneDataRD &scene, RID p_scene_color, Size2i p_color_size, RID p_depth);
	static RID output_slice(const Ref<RenderSceneBuffersRD> &rb, uint32_t p_eye);
};

} // namespace RendererRD
