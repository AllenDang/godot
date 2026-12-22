/**************************************************************************/
/*  exposure_histogram.h                                                  */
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
