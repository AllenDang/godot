/**************************************************************************/
/*  animation_acl.cpp                                                     */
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

#include "animation_acl.h"

#include <acl/core/compressed_tracks.h>
#include <acl/core/impl/compressed_headers.h>
#include <acl/decompression/decompress.h>

#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <vector>

#if defined(_WIN32)
#include <malloc.h>
#endif

namespace {

std::atomic<uint64_t> g_acl_unique_id_counter{ 1 };

uint8_t *alloc_aligned_16(size_t p_size) {
	if (p_size == 0) {
		return nullptr;
	}
#if defined(_WIN32)
	return static_cast<uint8_t *>(_aligned_malloc(p_size, 16));
#else
	void *ptr = nullptr;
	if (posix_memalign(&ptr, 16, p_size) != 0) {
		return nullptr;
	}
	return static_cast<uint8_t *>(ptr);
#endif
}

void free_aligned_16(uint8_t *p_ptr) {
	if (!p_ptr) {
		return;
	}
#if defined(_WIN32)
	_aligned_free(p_ptr);
#else
	std::free(p_ptr);
#endif
}

struct PoseCacheEntry {
	uint64_t acl_id = 0;
	float time = -1.0f;
	uint64_t stamp = 0;
	uint32_t num_tracks = 0;
	std::vector<Vector3> pos;
	std::vector<Quaternion> rot;
	std::vector<Vector3> scale;
};

struct PoseWriter final : public acl::track_writer {
	Vector3 *pos = nullptr;
	Quaternion *rot = nullptr;
	Vector3 *scale = nullptr;

	void RTM_SIMD_CALL write_rotation(uint32_t p_track_index, rtm::quatf_arg0 p_r) {
		rot[p_track_index] = Quaternion(
				rtm::quat_get_x(p_r),
				rtm::quat_get_y(p_r),
				rtm::quat_get_z(p_r),
				rtm::quat_get_w(p_r));
	}

	void RTM_SIMD_CALL write_translation(uint32_t p_track_index, rtm::vector4f_arg0 p_t) {
		pos[p_track_index] = Vector3(
				rtm::vector_get_x(p_t),
				rtm::vector_get_y(p_t),
				rtm::vector_get_z(p_t));
	}

	void RTM_SIMD_CALL write_scale(uint32_t p_track_index, rtm::vector4f_arg0 p_s) {
		scale[p_track_index] = Vector3(
				rtm::vector_get_x(p_s),
				rtm::vector_get_y(p_s),
				rtm::vector_get_z(p_s));
	}
};

struct ThreadLocalPoseCache {
	static constexpr uint32_t SLOTS = 4;
	PoseCacheEntry entries[SLOTS];
	uint64_t clock = 0;
	uint64_t bound_acl_id = 0;
	acl::decompression_context<acl::default_transform_decompression_settings> ctx;

	const PoseCacheEntry *get_or_eval(uint64_t p_acl_id, const acl::compressed_tracks *p_tracks, uint32_t p_num_tracks, double p_time) {
		const float max_t = p_tracks->get_finite_duration();
		const float clamped_time = !(p_time > 0.0) ? 0.0f : (p_time >= double(max_t) ? max_t : static_cast<float>(p_time));

		for (uint32_t i = 0; i < SLOTS; ++i) {
			if (entries[i].acl_id == p_acl_id && entries[i].time == clamped_time && entries[i].num_tracks == p_num_tracks) {
				entries[i].stamp = ++clock;
				return &entries[i];
			}
		}

		// Pick LRU slot
		uint32_t victim = 0;
		uint64_t min_stamp = entries[0].stamp;
		for (uint32_t i = 1; i < SLOTS; ++i) {
			if (entries[i].stamp < min_stamp) {
				min_stamp = entries[i].stamp;
				victim = i;
			}
		}

		if (bound_acl_id != p_acl_id || !ctx.is_bound_to(*p_tracks)) {
			if (!ctx.initialize(*p_tracks)) {
				bound_acl_id = 0;
				return nullptr;
			}
			bound_acl_id = p_acl_id;
		}

		PoseCacheEntry &slot = entries[victim];
		if (slot.pos.size() < p_num_tracks) {
			slot.pos.resize(p_num_tracks);
			slot.rot.resize(p_num_tracks);
			slot.scale.resize(p_num_tracks);
		}

		ctx.seek(clamped_time, acl::sample_rounding_policy::none);

		PoseWriter writer;
		writer.pos = slot.pos.data();
		writer.rot = slot.rot.data();
		writer.scale = slot.scale.data();
		ctx.decompress_tracks(writer);

		slot.acl_id = p_acl_id;
		slot.time = clamped_time;
		slot.num_tracks = p_num_tracks;
		slot.stamp = ++clock;
		return &slot;
	}
};

ThreadLocalPoseCache &tl_pose_cache() {
	static thread_local ThreadLocalPoseCache cache;
	return cache;
}

} // namespace

Ref<AnimationACLData> AnimationACLData::create(const uint8_t *p_data, uint32_t p_size, float p_sample_rate) {
	constexpr size_t kMinQvvfHeaderSize =
			sizeof(acl::acl_impl::raw_buffer_header) +
			sizeof(acl::acl_impl::tracks_header) +
			sizeof(acl::acl_impl::transform_tracks_header);
	if (!p_data || p_size < kMinQvvfHeaderSize) {
		return Ref<AnimationACLData>();
	}
	uint8_t *buf = alloc_aligned_16(p_size);
	if (!buf) {
		return Ref<AnimationACLData>();
	}
	std::memcpy(buf, p_data, p_size);

	const acl::compressed_tracks *tracks = reinterpret_cast<const acl::compressed_tracks *>(buf);
	const uint32_t declared_size = tracks->get_size();
	if (declared_size < kMinQvvfHeaderSize ||
			declared_size > p_size ||
			tracks->is_valid(true).any() ||
			tracks->get_algorithm_type() != acl::algorithm_type8::uniformly_sampled ||
			tracks->get_track_type() != acl::track_type8::qvvf ||
			tracks->has_database() ||
			tracks->get_num_tracks() == 0 ||
			tracks->get_num_samples_per_track() == 0 ||
			!std::isfinite(tracks->get_sample_rate()) ||
			tracks->get_sample_rate() <= 0.0f ||
			!std::isfinite(tracks->get_finite_duration()) ||
			tracks->get_finite_duration() < 0.0f) {
		free_aligned_16(buf);
		return Ref<AnimationACLData>();
	}

	Ref<AnimationACLData> out;
	out.instantiate();
	out->aligned_buffer = buf;
	out->byte_size = declared_size;
	out->num_tracks = tracks->get_num_tracks();
	out->num_samples = tracks->get_num_samples_per_track();
	out->sample_rate = tracks->get_sample_rate();
	(void)p_sample_rate;
	out->duration = tracks->get_finite_duration();
	out->unique_id = g_acl_unique_id_counter.fetch_add(1, std::memory_order_relaxed);
	return out;
}

Ref<AnimationACLData> AnimationACLData::create_from_bytes(const PackedByteArray &p_bytes, float p_sample_rate) {
	if (p_bytes.is_empty()) {
		return Ref<AnimationACLData>();
	}
	return create(p_bytes.ptr(), static_cast<uint32_t>(p_bytes.size()), p_sample_rate);
}

PackedByteArray AnimationACLData::to_bytes() const {
	PackedByteArray out;
	if (!aligned_buffer || byte_size == 0) {
		return out;
	}
	out.resize(static_cast<int>(byte_size));
	std::memcpy(out.ptrw(), aligned_buffer, byte_size);
	return out;
}

bool AnimationACLData::sample_position(uint32_t p_acl_track, double p_time, Vector3 &r_out) const {
	if (!is_valid() || p_acl_track >= num_tracks) {
		return false;
	}
	const acl::compressed_tracks *tracks = reinterpret_cast<const acl::compressed_tracks *>(aligned_buffer);
	const PoseCacheEntry *entry = tl_pose_cache().get_or_eval(unique_id, tracks, num_tracks, p_time);
	if (!entry) {
		return false;
	}
	r_out = entry->pos[p_acl_track];
	return true;
}

bool AnimationACLData::sample_rotation(uint32_t p_acl_track, double p_time, Quaternion &r_out) const {
	if (!is_valid() || p_acl_track >= num_tracks) {
		return false;
	}
	const acl::compressed_tracks *tracks = reinterpret_cast<const acl::compressed_tracks *>(aligned_buffer);
	const PoseCacheEntry *entry = tl_pose_cache().get_or_eval(unique_id, tracks, num_tracks, p_time);
	if (!entry) {
		return false;
	}
	r_out = entry->rot[p_acl_track];
	return true;
}

bool AnimationACLData::sample_scale(uint32_t p_acl_track, double p_time, Vector3 &r_out) const {
	if (!is_valid() || p_acl_track >= num_tracks) {
		return false;
	}
	const acl::compressed_tracks *tracks = reinterpret_cast<const acl::compressed_tracks *>(aligned_buffer);
	const PoseCacheEntry *entry = tl_pose_cache().get_or_eval(unique_id, tracks, num_tracks, p_time);
	if (!entry) {
		return false;
	}
	r_out = entry->scale[p_acl_track];
	return true;
}

AnimationACLData::~AnimationACLData() {
	free_aligned_16(aligned_buffer);
	aligned_buffer = nullptr;
}
