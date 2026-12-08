/**************************************************************************/
/*  animation_acl.h                                                       */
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

#include "core/math/quaternion.h"
#include "core/math/vector3.h"
#include "core/object/ref_counted.h"
#include "core/variant/variant.h"

class AnimationACLData : public RefCounted {
	GDCLASS(AnimationACLData, RefCounted);

	uint8_t *aligned_buffer = nullptr;
	uint32_t byte_size = 0;
	uint32_t num_tracks = 0;
	uint32_t num_samples = 0;
	float sample_rate = 30.0f;
	float duration = 0.0f;
	uint64_t unique_id = 0;

public:
	static Ref<AnimationACLData> create(const uint8_t *p_data, uint32_t p_size, float p_sample_rate);
	static Ref<AnimationACLData> create_from_bytes(const PackedByteArray &p_bytes, float p_sample_rate);

	bool is_valid() const { return aligned_buffer != nullptr && byte_size > 0 && num_tracks > 0; }
	uint32_t get_byte_size() const { return byte_size; }
	uint32_t get_num_tracks() const { return num_tracks; }
	uint32_t get_num_samples() const { return num_samples; }
	float get_sample_rate() const { return sample_rate; }
	float get_duration() const { return duration; }
	double get_sample_time(uint32_t p_sample_idx) const {
		if (p_sample_idx >= num_samples || num_samples <= 1 || sample_rate <= 0.0f) {
			return 0.0;
		}
		const double t = double(p_sample_idx) / double(sample_rate);
		return t > double(duration) ? double(duration) : t;
	}
	uint64_t get_unique_id() const { return unique_id; }

	PackedByteArray to_bytes() const;

	bool sample_position(uint32_t p_acl_track, double p_time, Vector3 &r_out) const;
	bool sample_rotation(uint32_t p_acl_track, double p_time, Quaternion &r_out) const;
	bool sample_scale(uint32_t p_acl_track, double p_time, Vector3 &r_out) const;

	~AnimationACLData();
};
