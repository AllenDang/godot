#pragma once

#include "temporal_upscaler.h"

#include "servers/rendering/renderer_rd/shaders/effects/sgsr2_activate.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/effects/sgsr2_convert.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/effects/sgsr2_upscale.glsl.gen.h"

namespace RendererRD {

class SGSR2TemporalUpscaler final : public TemporalUpscaler {
	enum Pass { CONVERT, ACTIVATE, UPSCALE, PASS_COUNT };
	Sgsr2ConvertShaderRD convert;
	Sgsr2ActivateShaderRD activate;
	Sgsr2UpscaleShaderRD upscale;
	ShaderRD *shaders[PASS_COUNT] = { &convert, &activate, &upscale };
	RID versions[PASS_COUNT], kernels[PASS_COUNT], pipelines[PASS_COUNT];
	uint32_t write_index = 0;
	const StringName history[2] = { SNAME("history_0"), SNAME("history_1") };
	const StringName motion[2] = { SNAME("motion_depth_0"), SNAME("motion_depth_1") };

	void dispatch(Pass pass, RID set, Size2i size);

public:
	~SGSR2TemporalUpscaler() override;
	bool configure(RenderSceneBuffersRD &rb, const Configuration &cfg) override;
	StringName resolve(RenderSceneBuffersRD &rb, const Frame &f) override;
};

} //namespace RendererRD
