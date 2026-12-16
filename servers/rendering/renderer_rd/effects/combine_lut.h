#pragma once

#include "servers/rendering/renderer_rd/shaders/effects/combine_lut.glsl.gen.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_buffers_rd.h"
#include "servers/rendering/storage/environment_storage.h"

namespace RendererRD {
class CombineLUT {
	CombineLutShaderRD shader;
	RID version;
	RID pipelines[3];

public:
	CombineLUT();
	~CombineLUT();
	void prepare(const Ref<RenderSceneBuffersRD> &p_buffers, RID p_env, const Vector3 &p_camera, bool p_hdr, float p_output_max_value);
	static RID get(const Ref<RenderSceneBuffersRD> &p_buffers, uint32_t &r_size, bool &r_all_graded);
};
} //namespace RendererRD
