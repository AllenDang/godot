/**************************************************************************/
/*  zbin_light_grid.cpp                                                   */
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

#include "zbin_light_grid.h"

#include "core/templates/sort_array.h"
#include "servers/rendering/rendering_device.h"

#include <cstring>

namespace RendererSceneRenderImplementation {

// Buffer layout (all uint32_t, std430):
//   [0 .. 127]               : sorted_lights[128] (packed [31:30]=type, [29:0]=buffer_idx)
//   [128 .. 255]             : z_bins[64] * 2 uint32 (min_slot, max_slot inclusive; min > max means empty)
//   [256 .. 256 + tiles*4-1] : tile_masks[tile_idx * 4 + word]
static constexpr uint32_t ZBIN_HEADER_UINTS = 256;

void ZBinLightGrid::initialize() {
	if (storage_buffer.is_valid()) {
		return;
	}
	// Pre-allocate enough for 2560x1440 (160x90 tiles = 14,400 tiles * 16B + 1KB = ~232 KB).
	allocated_bytes = (ZBIN_HEADER_UINTS + 16384 * ANGE_ZBIN_WORDS_PER_TILE) * sizeof(uint32_t);
	storage_buffer = RD::get_singleton()->storage_buffer_create(allocated_bytes);
	Vector<uint8_t> zero;
	zero.resize(ZBIN_HEADER_UINTS * sizeof(uint32_t));
	memset(zero.ptrw(), 0, zero.size());
	RD::get_singleton()->buffer_update(storage_buffer, 0, zero.size(), zero.ptr());
	last_empty = false;
	gpu_full_upload_needed = true;
}

void ZBinLightGrid::free() {
	if (storage_buffer.is_valid()) {
		RD::get_singleton()->free_rid(storage_buffer);
		storage_buffer = RID();
		allocated_bytes = 0;
		last_empty = false;
		gpu_full_upload_needed = true;
		prev_tile_cols = 0;
		prev_tile_rows = 0;
		dirty_row_min = UINT32_MAX;
		dirty_row_max = 0;
	}
}

void ZBinLightGrid::build(
		const Size2i &p_internal_size,
		const Projection &p_projection,
		const Transform3D &p_view_transform,
		float p_z_near,
		float p_z_far,
		const LightEntry *p_lights,
		uint32_t p_light_count,
		AngeUnifiedParamsUBO &r_ubo) {
	if (storage_buffer.is_null()) {
		initialize();
	}

	const uint32_t width = MAX(1, p_internal_size.x);
	const uint32_t height = MAX(1, p_internal_size.y);
	// Align tile counts to multiples of 2 per code standards.
	const uint32_t tile_cols = ((width + ANGE_ZBIN_TILE_SIZE - 1) / ANGE_ZBIN_TILE_SIZE + 1u) & ~1u;
	const uint32_t tile_rows = ((height + ANGE_ZBIN_TILE_SIZE - 1) / ANGE_ZBIN_TILE_SIZE + 1u) & ~1u;
	const uint32_t total_tiles = MAX(4u, tile_cols * tile_rows);
	const uint32_t required_uints = ZBIN_HEADER_UINTS + total_tiles * ANGE_ZBIN_WORDS_PER_TILE;
	const uint32_t required_bytes = required_uints * sizeof(uint32_t);

	if (required_bytes > allocated_bytes) {
		RD::get_singleton()->free_rid(storage_buffer);
		allocated_bytes = Math::next_power_of_2(required_bytes);
		storage_buffer = RD::get_singleton()->storage_buffer_create(allocated_bytes);
		last_empty = false;
		gpu_full_upload_needed = true;
	}

	const float z_near = MAX(p_z_near, 0.05f);
	const float z_far = MAX(p_z_far, z_near + 1.0f);
	const float log_ratio = Math::log2(z_far / z_near);
	const float log_scale = float(ANGE_ZBIN_SLICE_COUNT) / MAX(log_ratio, 1e-4f);
	const float log_bias = -Math::log2(z_near) * log_scale;

	r_ubo.capsule_and_zbin_counts[1] = tile_cols;
	r_ubo.capsule_and_zbin_counts[2] = tile_rows;
	r_ubo.zbin_depth_params[0] = log_scale;
	r_ubo.zbin_depth_params[1] = log_bias;
	r_ubo.zbin_depth_params[2] = 1.0f / float(ANGE_ZBIN_TILE_SIZE);

	const uint32_t active_count = MIN(p_light_count, ANGE_ZBIN_MAX_LIGHTS);
	r_ubo.capsule_and_zbin_counts[3] = active_count;
	r_ubo.zbin_depth_params[3] = float(active_count);

	if (active_count == 0) {
		if (!last_empty) {
			if (cpu_staging.size() < ZBIN_HEADER_UINTS) {
				cpu_staging.resize(ZBIN_HEADER_UINTS);
			}
			uint32_t *hdr = cpu_staging.ptr();
			memset(hdr, 0, ZBIN_HEADER_UINTS * sizeof(uint32_t));
			for (uint32_t b = 0; b < ANGE_ZBIN_SLICE_COUNT; b++) {
				hdr[128 + b * 2 + 0] = ANGE_ZBIN_MAX_LIGHTS;
				hdr[128 + b * 2 + 1] = 0u;
			}
			RD::get_singleton()->buffer_update(storage_buffer, 0, ZBIN_HEADER_UINTS * sizeof(uint32_t), hdr);
			last_empty = true;
		}
		return;
	}
	last_empty = false;

	const bool layout_changed = (cpu_staging.size() < required_uints) || (tile_cols != prev_tile_cols) || (tile_rows != prev_tile_rows);
	if (cpu_staging.size() < required_uints) {
		cpu_staging.resize(required_uints);
	}
	uint32_t *buf = cpu_staging.ptr();
	uint32_t prev_dirty_min = UINT32_MAX;
	uint32_t prev_dirty_max = 0;
	if (layout_changed) {
		memset(buf, 0, required_bytes);
		prev_tile_cols = tile_cols;
		prev_tile_rows = tile_rows;
		dirty_row_min = UINT32_MAX;
		dirty_row_max = 0;
		gpu_full_upload_needed = true;
	} else {
		// Clear only light slot table [0..127] and previously dirty tile rows.
		memset(buf, 0, 128 * sizeof(uint32_t));
		if (dirty_row_min <= dirty_row_max && dirty_row_max < tile_rows) {
			prev_dirty_min = dirty_row_min;
			prev_dirty_max = dirty_row_max;
			const uint32_t row_uints = tile_cols * ANGE_ZBIN_WORDS_PER_TILE;
			memset(buf + ZBIN_HEADER_UINTS + prev_dirty_min * row_uints, 0,
					(prev_dirty_max - prev_dirty_min + 1u) * row_uints * sizeof(uint32_t));
		}
		dirty_row_min = UINT32_MAX;
		dirty_row_max = 0;
	}

	// Empty Z-bins have min_slot = 128, max_slot = 0 so loop `s <= max_slot` immediately exits.
	for (uint32_t b = 0; b < ANGE_ZBIN_SLICE_COUNT; b++) {
		buf[128 + b * 2 + 0] = ANGE_ZBIN_MAX_LIGHTS;
		buf[128 + b * 2 + 1] = 0u;
	}

	scratch_lights.resize(active_count);
	for (uint32_t i = 0; i < active_count; i++) {
		scratch_lights[i] = p_lights[i];
	}
	SortArray<LightEntry> sorter;
	sorter.sort(scratch_lights.ptr(), active_count);

	const bool is_ortho = p_projection.is_orthogonal();
	const float proj_x = std::abs(p_projection.columns[0][0]);
	const float proj_y = std::abs(p_projection.columns[1][1]);
	const float half_w = 0.5f * float(width);
	const float half_h = 0.5f * float(height);

	for (uint32_t slot = 0; slot < active_count; slot++) {
		const LightEntry &le = scratch_lights[slot];
		buf[slot] = le.packed_type_and_index;

		const float min_z = MAX(le.min_view_z, z_near);
		const float max_z = MIN(le.max_view_z, z_far);
		if (max_z < z_near || min_z > z_far) {
			continue;
		}

		const int b0 = CLAMP(int(Math::floor(Math::log2(min_z) * log_scale + log_bias)), 0, int(ANGE_ZBIN_SLICE_COUNT - 1));
		const int b1 = CLAMP(int(Math::floor(Math::log2(MAX(max_z, z_near)) * log_scale + log_bias)), 0, int(ANGE_ZBIN_SLICE_COUNT - 1));
		for (int b = b0; b <= b1; b++) {
			uint32_t &cur_min = buf[128 + b * 2 + 0];
			uint32_t &cur_max = buf[128 + b * 2 + 1];
			if (cur_min == ANGE_ZBIN_MAX_LIGHTS) {
				cur_min = slot;
				cur_max = slot;
			} else {
				cur_min = MIN(cur_min, slot);
				cur_max = MAX(cur_max, slot);
			}
		}

		// Project bounding sphere to conservative 2D screen tile rect.
		int tx0 = 0;
		int ty0 = 0;
		int tx1 = int(tile_cols) - 1;
		int ty1 = int(tile_rows) - 1;

		const float vz = -le.view_pos.z; // View space looks along -Z.
		if (!is_ortho && vz > le.radius + z_near) {
			const float inv_d = 1.0f / Math::sqrt(MAX(vz * vz - le.radius * le.radius, 1e-4f));
			const float rad_ndc_x = le.radius * proj_x * inv_d;
			const float rad_ndc_y = le.radius * proj_y * inv_d;
			const float cx_ndc = (le.view_pos.x * proj_x) / vz;
			const float cy_ndc = -(le.view_pos.y * proj_y) / vz; // Y-down in framebuffer pixels

			const float px_min = (cx_ndc - rad_ndc_x) * half_w + half_w;
			const float px_max = (cx_ndc + rad_ndc_x) * half_w + half_w;
			const float py_min = (cy_ndc - rad_ndc_y) * half_h + half_h;
			const float py_max = (cy_ndc + rad_ndc_y) * half_h + half_h;

			tx0 = CLAMP(int(Math::floor(px_min / float(ANGE_ZBIN_TILE_SIZE))), 0, int(tile_cols) - 1);
			tx1 = CLAMP(int(Math::floor(px_max / float(ANGE_ZBIN_TILE_SIZE))), 0, int(tile_cols) - 1);
			ty0 = CLAMP(int(Math::floor(py_min / float(ANGE_ZBIN_TILE_SIZE))), 0, int(tile_rows) - 1);
			ty1 = CLAMP(int(Math::floor(py_max / float(ANGE_ZBIN_TILE_SIZE))), 0, int(tile_rows) - 1);
		}

		const uint32_t word = slot >> 5u;
		const uint32_t bit = 1u << (slot & 31u);
		if (ty0 <= ty1 && tx0 <= tx1) {
			dirty_row_min = MIN(dirty_row_min, uint32_t(ty0));
			dirty_row_max = MAX(dirty_row_max, uint32_t(ty1));
		}
		for (int ty = ty0; ty <= ty1; ty++) {
			uint32_t *row_ptr = buf + ZBIN_HEADER_UINTS + uint32_t(ty) * tile_cols * ANGE_ZBIN_WORDS_PER_TILE;
			for (int tx = tx0; tx <= tx1; tx++) {
				row_ptr[uint32_t(tx) * ANGE_ZBIN_WORDS_PER_TILE + word] |= bit;
			}
		}
	}

	RD *rd = RD::get_singleton();
	if (gpu_full_upload_needed) {
		rd->buffer_update(storage_buffer, 0, required_bytes, buf);
		gpu_full_upload_needed = false;
	} else {
		const bool has_prev = prev_dirty_min <= prev_dirty_max && prev_dirty_max < tile_rows;
		const bool has_curr = dirty_row_min <= dirty_row_max && dirty_row_max < tile_rows;
		const uint32_t header_bytes = ZBIN_HEADER_UINTS * sizeof(uint32_t);
		if (!has_prev && !has_curr) {
			rd->buffer_update(storage_buffer, 0, header_bytes, buf);
		} else {
			const uint32_t upload_min = has_prev && has_curr ? MIN(prev_dirty_min, dirty_row_min) : (has_curr ? dirty_row_min : prev_dirty_min);
			const uint32_t upload_max = has_prev && has_curr ? MAX(prev_dirty_max, dirty_row_max) : (has_curr ? dirty_row_max : prev_dirty_max);
			const uint32_t row_uints = tile_cols * ANGE_ZBIN_WORDS_PER_TILE;
			const uint32_t gap_uints = upload_min * row_uints;
			if (gap_uints <= 1024u) {
				// Coalesce header + dirty rows into a single transfer when the leading clean band is small.
				const uint32_t total_bytes = (ZBIN_HEADER_UINTS + (upload_max + 1u) * row_uints) * sizeof(uint32_t);
				rd->buffer_update(storage_buffer, 0, total_bytes, buf);
			} else {
				rd->buffer_update(storage_buffer, 0, header_bytes, buf);
				const uint32_t tile_offset_uints = ZBIN_HEADER_UINTS + gap_uints;
				const uint32_t tile_count_uints = (upload_max - upload_min + 1u) * row_uints;
				rd->buffer_update(storage_buffer, tile_offset_uints * sizeof(uint32_t), tile_count_uints * sizeof(uint32_t), buf + tile_offset_uints);
			}
		}
	}
}

} // namespace RendererSceneRenderImplementation
