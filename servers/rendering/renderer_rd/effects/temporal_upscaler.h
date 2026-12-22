/**************************************************************************/
/*  temporal_upscaler.h                                                   */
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

#include "core/math/projection.h"
#include "core/math/vector2.h"
#include "core/math/vector2i.h"
#include "core/string/string_name.h"
#include "core/templates/rid.h"

class RenderSceneBuffersRD;

namespace RendererRD {

// One adapter per render buffer. Eye textures are 2D slices. Velocity is in
// normalized UV units, jitter in internal pixels, and color is pre-exposed HDR.
class TemporalUpscaler {
public:
	struct Configuration {
		Size2i internal_size, target_size;
		uint32_t views;
		RID depth;
	};
	struct Frame {
		uint32_t eye;
		RID color, depth, history_depth, velocity, reactive;
		RID exposure, previous_exposure, normal_roughness, reconstruction_uniforms;
		Vector2 jitter, previous_jitter_uv;
		Projection reprojection, projection, previous_projection;
		float near_z, far_z;
		float fovy = 0.0f, delta_time = 1.0f / 60.0f, sharpness = 0.0f;
		bool reset, orthogonal, static_motion;
		bool camera_stationary = false;
		bool simple_persp = false;
	};
	// The adapter owns the target HDR image until reconfigure/release. The
	// router publishes the returned texture name only after all eyes have resolved.
	virtual bool configure(RenderSceneBuffersRD &rb, const Configuration &config) = 0;
	virtual StringName resolve(RenderSceneBuffersRD &rb, const Frame &frame) = 0;
	virtual ~TemporalUpscaler() = default;
};
} // namespace RendererRD
