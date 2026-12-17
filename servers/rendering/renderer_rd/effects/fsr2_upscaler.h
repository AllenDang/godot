#pragma once

#include "fsr2.h"
#include "temporal_upscaler.h"

#include "core/templates/vector.h"

namespace RendererRD {

class TemporalKernels;

class FSR2TemporalUpscaler final : public TemporalUpscaler {
	TemporalKernels &kernels;
	FSR2Effect *fsr2_effect = nullptr;
	Vector<FSR2Context *> contexts;

public:
	explicit FSR2TemporalUpscaler(TemporalKernels &p_kernels);
	~FSR2TemporalUpscaler() override;
	bool configure(RenderSceneBuffersRD &rb, const Configuration &cfg) override;
	StringName resolve(RenderSceneBuffersRD &rb, const Frame &f) override;
};

} // namespace RendererRD
