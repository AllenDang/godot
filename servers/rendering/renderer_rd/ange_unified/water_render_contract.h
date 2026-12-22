/**************************************************************************/
/*  water_render_contract.h                                               */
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

#include <algorithm>
#include <cstdint>

// Set 1 and std140 contract shared by the renderer and the offline water tests.
namespace WaterRenderContract {
constexpr int reflection = 47;
constexpr int caustics = 48;
constexpr int height_grid = 49;
constexpr int shafts = 50;
constexpr int scene_color_full = 51;
constexpr int wave_field = 52;
constexpr int reflection_guide = 53;
constexpr int caustic_levels = 4;
constexpr int bounds_offset = 928;
constexpr int caustic_offset = 944;
constexpr int reflection_offset = 960;
constexpr int flags_offset = 976;
constexpr int profile_offset = 992;
constexpr int profile_samples = 32;
constexpr int profile_control_offset = profile_offset + profile_samples * sizeof(float);
constexpr int ubo_bytes = profile_control_offset + 16;

// The GPU bracket must belong to one rendered viewport, never the swap interval.
constexpr double viewport_ms(uint64_t begin_ns, uint64_t end_ns) {
	return begin_ns && end_ns > begin_ns ? double(end_ns - begin_ns) / 1e6 : 0.0;
}

constexpr bool reflect(bool pyramid, int tier, uint32_t water_count) {
	return pyramid && tier >= 1 && water_count > 0;
}

constexpr bool lake_ppr(bool pyramid, int tier, int budget_level) {
	return pyramid && tier >= 1 && budget_level < 3;
}

constexpr bool use_history(bool camera_valid, uint64_t previous, uint64_t current) {
	return camera_valid && previous != 0 && previous + 1 == current;
}

constexpr int caustic_extent(int tier, int budget_level) {
	return tier < 1 || budget_level >= 2 ? 0 : (tier >= 2 && budget_level == 0 ? 512 : 256);
}
constexpr uint32_t max_rt_instances = 256;
constexpr uint32_t max_blas_per_frame = 24;
constexpr float rt_distance = 160.0f;

struct alignas(16) InstanceRTData {
	float albedo_roughness[4];
	float emission_metallic[4];
};
static_assert(sizeof(InstanceRTData) == 32 && alignof(InstanceRTData) == 16);

constexpr bool ray_query(bool supported, int tier, bool requested, uint32_t water_count, int budget_level) {
	return supported && tier == 3 && requested && water_count > 0 && budget_level < 3;
}

constexpr float rt_priority(float radius, float distance) {
	return distance <= rt_distance ? radius / (distance < 2.0f ? 2.0f : distance) : 0.0f;
}

// A budgeted-out surface must not evict a lower ranked resident BLAS.
template <class Candidate, class Append>
uint32_t select_instances(Candidate *items, uint32_t size, Append append) {
	if (!size) {
		return 0;
	}
	std::sort(items, items + size, [](const Candidate &a, const Candidate &b) { return a.priority > b.priority; });
	uint32_t count = 0;
	for (uint32_t i = 0; i < size && count < max_rt_instances && items[i].priority > 0; ++i) {
		if (append(items[i], count)) {
			++count;
		}
	}
	return count;
}
} // namespace WaterRenderContract
