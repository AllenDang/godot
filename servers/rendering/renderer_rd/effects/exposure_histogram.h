#pragma once

#include "servers/rendering/renderer_rd/shaders/effects/exposure_histogram.glsl.gen.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_buffers_rd.h"

namespace RendererRD {
class ExposureHistogram {
	ExposureHistogramShaderRD shader;
	RID version;
	RID pipelines[2];

public:
	ExposureHistogram();
	~ExposureHistogram();
	void begin_frame(const Ref<RenderSceneBuffersRD> &rb, RID env, RID camera, uint64_t cut_revision, const Transform3D &transform, const Projection &projection, bool enabled);
	static RID shading_texture(const Ref<RenderSceneBuffersRD> &rb);
	static RID display_texture(const Ref<RenderSceneBuffersRD> &rb);
	static RID analysis(const Ref<RenderSceneBuffersRD> &rb, Size2i size, uint32_t eye);
	static RID native_exposure(const Ref<RenderSceneBuffersRD> &rb, uint32_t eye);
	static RID previous_eye(const Ref<RenderSceneBuffersRD> &rb, uint32_t eye);
	void measure(const Ref<RenderSceneBuffersRD> &rb, RID env, RID input, uint32_t eye, float dt);
};
} //namespace RendererRD
