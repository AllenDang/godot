/**************************************************************************/
/*  half_res_air.h                                                        */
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
#include "core/math/rect2i.h"
#include "core/math/vector2.h"
#include "core/math/vector3.h"
#include "core/templates/rid.h"

#include <cstdint>

struct HalfResAirComposite {
	RID pipeline;
	RID uniform_set;
	Rect2i scissor;
	bool valid() const { return pipeline.is_valid() && uniform_set.is_valid(); }
};

struct HalfResAirJob {
	template <uint32_t PushWords>
	struct Dispatch {
		RID pipeline, uniform_set;
		Size2i extent;
		RID indirect_buf;
		uint32_t indirect_offset = 0;
		uint32_t push[PushWords] = {};
		uint32_t push_bytes = 0;
	};

	Dispatch<4> pre, post;
	Dispatch<32> march;
	RID temporal_pipeline, temporal_set;
	Size2i temporal_extent;
	const char *begin_label = nullptr;
	const char *end_label = nullptr;
	const char *ts_tag = nullptr;
	HalfResAirComposite composite;

	bool valid() const { return march.pipeline.is_valid() && temporal_pipeline.is_valid(); }
};

struct HalfResAirHistory {
	Projection view_projection;
	Vector3 eye;
	Vector2 wind;
	RID environment;
	uint64_t frame = UINT64_MAX;
	int phases = 0;
	Rect2i fog_rect, older_fog_rect;
	Size2i full_size;
	RID current, even, odd, depth_even, depth_odd;
};
