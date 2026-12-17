#pragma once

#include "core/templates/rid.h"

namespace RendererSceneRenderImplementation {

struct WaterTexturesLut {
	RID detail_atlas;
	RID rain_flipbook;
	RID breaker_lut;

	void initialize();
	void free();
};

} // namespace RendererSceneRenderImplementation
