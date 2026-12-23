/**************************************************************************/
/*  lens_flare.h                                                          */
/**************************************************************************/
/*                         This file is part of:                          */
/*                             GODOT ENGINE                               */
/*                        https://godotengine.org                         */
/**************************************************************************/
/* Copyright (c) 2014-present Godot Engine contributors (see AUTHORS.md). */
/* Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.                  */
/*                                                                        */
/* Permission is hereby granted, free of charge, to any person obtaining  */
/* a copy of this software and associated documentation files (the        */
/* "Software"), to deal in the Software without restriction, including    */
/* without limitation the rights to use, copy, modify, merge, publish,    */
/* distribute, sublicense, and/or sell copies of the Software, and to     */
/* permit persons to whom the Software is furnished to do so, subject to  */
/* the following conditions:                                              */
/*                                                                        */
/* The above copyright notice and this permission notice shall be         */
/* included in all copies or substantial portions of the Software.        */
/*                                                                        */
/* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,        */
/* EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF     */
/* MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. */
/* IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY   */
/* CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,   */
/* TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE      */
/* SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.                 */
/**************************************************************************/

#pragma once

#include "servers/rendering/renderer_rd/effects/tone_mapper.h"
#include "servers/rendering/renderer_rd/shaders/effects/anamorphic_bloom.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/effects/cinema_halation.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/effects/lens_flare_ghosts.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/effects/lens_flare_occlusion.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/effects/lens_flare_threshold.glsl.gen.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_buffers_rd.h"

class RenderSceneDataRD;

namespace RendererRD {
class LensFlare {
	enum Pass { HALATION,
		ANAMORPHIC,
		THRESHOLD,
		OCCLUSION,
		GHOSTS,
		PASS_COUNT };
	CinemaHalationShaderRD halation;
	AnamorphicBloomShaderRD anamorphic;
	LensFlareThresholdShaderRD threshold;
	LensFlareOcclusionShaderRD occlusion;
	LensFlareGhostsShaderRD ghosts;
	ShaderRD *shaders[PASS_COUNT] = { &halation, &anamorphic, &threshold, &occlusion, &ghosts };
	RID versions[PASS_COUNT], kernels[PASS_COUNT], pipelines[PASS_COUNT];
	bool use_packed_optics = false;

public:
	static constexpr uint32_t MAX_EMITTERS = 16;
	struct FlareEmitter {
		Vector4 pos_uv_z_radius; // xy = UV, z = view linear Z (0 for directional sun), w = probe UV radius
		Vector4 color_type; // rgb = linear color * energy, w = 0 sun / 1 local
	};

	LensFlare();
	~LensFlare();
	void process(const Ref<RenderSceneBuffersRD> &rb, uint32_t eye, RID source, RID depth, RID analysis, const RenderSceneDataRD &scene, float yaw, double dt, const LocalVector<FlareEmitter> &emitters, ToneMapper::TonemapSettings &settings);
};
} //namespace RendererRD
