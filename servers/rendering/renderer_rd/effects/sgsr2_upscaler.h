/**************************************************************************/
/*  sgsr2_upscaler.h                                                      */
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

#include "servers/rendering/renderer_rd/effects/temporal_upscaler.h"
#include "servers/rendering/renderer_rd/shaders/effects/sgsr2_activate.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/effects/sgsr2_convert.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/effects/sgsr2_upscale.glsl.gen.h"

namespace RendererRD {

class SGSR2TemporalUpscaler final : public TemporalUpscaler {
	enum Pass { CONVERT,
		ACTIVATE,
		UPSCALE,
		PASS_COUNT };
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
