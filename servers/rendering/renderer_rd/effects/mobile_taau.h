/**************************************************************************/
/*  mobile_taau.h                                                         */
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

#include "core/object/ref_counted.h"
#include "servers/rendering/renderer_rd/effects/temporal_upscaler.h"

class RenderSceneBuffersRD;
class RenderSceneDataRD;

namespace RendererRD {
class BokehDOF;
class TemporalKernels;

class MobileTAAU {
	TemporalKernels *kernels;

public:
	MobileTAAU();
	~MobileTAAU();
	static RID reactive_framebuffer(const Ref<RenderSceneBuffersRD> &rb, bool resolve_depth);
	static RID reactive_mask(const Ref<RenderSceneBuffersRD> &rb);
	static void convert_native_inputs(TemporalKernels &p_kernels, RenderSceneBuffersRD &rb, const TemporalUpscaler::Frame &f, RID p_motion, RID p_radiance, RID p_reactive_r8);
	static void restore_native_exposure(TemporalKernels &p_kernels, RenderSceneBuffersRD &rb, const TemporalUpscaler::Frame &f, RID p_src, RID p_dst);
	bool will_fuse_dof_composite(const Ref<RenderSceneBuffersRD> &rb, const RenderSceneDataRD &scene, RID current_depth = RID()) const;
	void process(const Ref<RenderSceneBuffersRD> &rb, const RenderSceneDataRD &scene, RID current_depth = RID(), RID previous_depth = RID(), bool has_normal_roughness = false, double delta_time = 1.0 / 60.0, const BokehDOF *p_deferred_dof = nullptr);
};
} //namespace RendererRD
