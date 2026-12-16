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

#include "core/os/os.h"
#include "core/templates/sort_array.h"
#include "servers/rendering/renderer_rd/environment/fog.h"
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
	fog_ubo = RD::get_singleton()->uniform_buffer_create(ANGE_MAX_LOCAL_FOG * sizeof(LocalFogVolumeGPU), {}, RD::BUFFER_CREATION_AS_STORAGE_BIT);
	allocated_bytes = (ZBIN_HEADER_UINTS + 64 + 16384 * (ANGE_ZBIN_WORDS_PER_TILE + 2)) * sizeof(uint32_t);
	storage_buffer = RD::get_singleton()->storage_buffer_create(allocated_bytes);
	Vector<uint8_t> zero;
	zero.resize(ZBIN_HEADER_UINTS * sizeof(uint32_t));
	memset(zero.ptrw(), 0, zero.size());
	RD::get_singleton()->buffer_update(storage_buffer, 0, zero.size(), zero.ptr());
	last_empty = false;
	gpu_full_upload_needed = true;
}

void ZBinLightGrid::free() {
	if (fog_ubo.is_valid()) {
		RD::get_singleton()->free_rid(fog_ubo);
		fog_ubo = RID();
		fog_cols = fog_rows = 0;
	}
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

bool ZBinLightGrid::FogEntry::operator<(const FogEntry &p_other) const {
	if (min_z != p_other.min_z) return min_z < p_other.min_z;
	// Canonical tie-break for coincident, differently coloured media.
	return memcmp(&volume, &p_other.volume, sizeof(volume)) < 0;
}

void ZBinLightGrid::build_fog(const PagedArray<RID> &p_visible, const Projection &p_projection,
		const Transform3D &p_view, const Size2i &p_size, uint32_t p_cols, uint32_t p_rows,
		float p_near, float p_log_scale, float p_log_bias, bool p_reallocated) {
	fog_entries.clear();
	fog_pixel_rect = Rect2i();
	fog_boxes_only = true;
	fog_has_terrain = false;
	fog_far_z = 0.0f;
	if (p_reallocated) fog_cols = 0;
	for (uint32_t i = 0; i < p_visible.size(); ++i) {
		RendererRD::Fog::LocalFogParameters params;
		Transform3D transform;
		bool box;
		if (!RendererRD::Fog::get_singleton()->get_visible_local_fog(p_visible[i], transform, box, params)) continue;

		const AABB bounds = (p_view * transform).xform(AABB(Vector3(-1,-1,-1), Vector3(2,2,2)));
		const float far_z = -bounds.position.z;
		if (far_z < p_near) continue;
		const float near_z = MAX(-bounds.get_end().z, p_near);
		Vector2 min_pixel(p_size), max_pixel(0,0);
		for (int corner = 0; corner < 8; ++corner) {
			const Vector4 clip = p_projection.xform(Vector4(
					bounds.position.x + ((corner & 1) ? bounds.size.x : 0),
					bounds.position.y + ((corner & 2) ? bounds.size.y : 0),
					(corner & 4) ? -far_z : -near_z, 1));
			const Vector2 pixel = (Vector2(clip.x, -clip.y) / clip.w + Vector2(1,1)) * Vector2(p_size) * 0.5f;
			min_pixel = min_pixel.min(pixel);
			max_pixel = max_pixel.max(pixel);
		}
		const Vector2i first = Vector2i((min_pixel / 16).floor()).max(Vector2i());
		const Vector2i end = (Vector2i((max_pixel / 16).floor()) + Vector2i(1,1)).min(Vector2i(p_cols, p_rows));
		if (first.x >= end.x || first.y >= end.y) continue;
		FogEntry entry{};
		entry.min_z = -bounds.get_end().z;
		entry.max_z = far_z;
		const AABB world = transform.xform(AABB(Vector3(-1, -1, -1), Vector3(2, 2, 2)));
		for (int axis = 0; axis < 3; ++axis) {
			const float pad = CMP_EPSILON * MAX(1.0f, Math::abs(world.position[axis]) + world.size[axis]);
			entry.volume.world_min[axis] = world.position[axis] - pad;
			entry.volume.world_max[axis] = world.get_end()[axis] + pad;
		}
		entry.tiles = Rect2i(first, end - first);
		const Transform3D inv = transform.affine_inverse();
		for (int row = 0; row < 3; ++row) {
			for (int col = 0; col < 3; ++col) entry.volume.inv_transform[row][col] = inv.basis[row][col];
			entry.volume.inv_transform[row][3] = inv.origin[row];
		}
		auto &v = entry.volume;
		v.packed_density_falloff = Math::make_half_float(params.density) | (uint32_t(Math::make_half_float(params.falloff)) << 16);
		v.packed_height_soft_flags = Math::make_half_float(transform.origin.y) | (uint32_t(Math::round(params.softness * 255)) << 16) |
				(uint32_t(box) << 24) | (uint32_t(params.follow_terrain) << 25);
		// Positive fp16 and R11G11B10F share an exponent; strip sign and low mantissa bits.
		v.packed_lit_inscatter_rgb = (Math::make_half_float(params.albedo.r) >> 4) |
				(uint32_t(Math::make_half_float(params.albedo.g) >> 4) << 11) |
				(uint32_t(Math::make_half_float(params.albedo.b) >> 5) << 22);
		v.packed_albedo = v.packed_lit_inscatter_rgb;
		for (int i = 0; i < 4; ++i) {
			v.noise_phase[i] = params.noise_phase[i];
		}
		fog_entries.push_back(entry);
	}
	if (fog_entries.is_empty()) {
		// The light grid can grow into the old fog region while fog is absent.
		// Re-upload the prefix and masks on reactivation after a layout change.
		if (fog_cols != p_cols || fog_rows != p_rows) {
			fog_cols = 0;
		}
		return;
	}

	fog_entries.sort();
	if (fog_entries.size() > ANGE_MAX_LOCAL_FOG) fog_entries.resize(ANGE_MAX_LOCAL_FOG);
	LocalFogVolumeGPU gpu[ANGE_MAX_LOCAL_FOG];
	const bool layout_changed = fog_cols != p_cols || fog_rows != p_rows;
	bool changed = layout_changed || last_fog_tiles.size() != fog_entries.size();
	for (uint32_t i = 0; i < fog_entries.size(); ++i) {
		gpu[i] = fog_entries[i].volume;
		fog_boxes_only &= (gpu[i].packed_height_soft_flags & (1u << 24)) != 0;
		fog_has_terrain |= (gpu[i].packed_height_soft_flags & (1u << 25)) != 0;
		fog_far_z = MAX(fog_far_z, fog_entries[i].max_z);
		changed = changed || last_fog_tiles[i] != fog_entries[i].tiles;
	}
	RD *rd = RD::get_singleton();
	rd->buffer_update(fog_ubo, 0, fog_entries.size()*sizeof(*gpu), gpu);
	const uint32_t prefix_offset = (ZBIN_HEADER_UINTS + 4*p_cols*p_rows)*sizeof(uint32_t);
	uint32_t prefix[64], n = 0;
	for (uint32_t slice = 0; slice < 64; ++slice) {
		const float end_z = Math::pow(2.0f, (float(slice+1)-p_log_bias)/p_log_scale);
		while (n < fog_entries.size() && fog_entries[n].min_z <= end_z) ++n;
		prefix[slice] = n;
	}
	if (layout_changed || memcmp(prefix, last_fog_prefix, sizeof(prefix))) {
		rd->buffer_update(storage_buffer, prefix_offset, sizeof(prefix), prefix);
		memcpy(last_fog_prefix, prefix, sizeof(prefix));
	}
	if (!fog_entries.is_empty()) {
		int min_x = p_cols, min_y = p_rows, max_x = 0, max_y = 0;
		for (const FogEntry &entry : fog_entries) {
			min_x = MIN(min_x, entry.tiles.position.x);
			min_y = MIN(min_y, entry.tiles.position.y);
			max_x = MAX(max_x, entry.tiles.get_end().x);
			max_y = MAX(max_y, entry.tiles.get_end().y);
		}
		if (max_x > min_x && max_y > min_y) {
			int px0 = CLAMP(min_x * int(ANGE_ZBIN_TILE_SIZE) - 4, 0, p_size.x);
			int py0 = CLAMP(min_y * int(ANGE_ZBIN_TILE_SIZE) - 4, 0, p_size.y);
			int px1 = CLAMP(max_x * int(ANGE_ZBIN_TILE_SIZE) + 4, 0, p_size.x);
			int py1 = CLAMP(max_y * int(ANGE_ZBIN_TILE_SIZE) + 4, 0, p_size.y);
			fog_pixel_rect = Rect2i(px0, py0, MAX(0, px1 - px0), MAX(0, py1 - py0));
		}
	}
	if (!changed) return;
	const uint32_t stride = p_cols * 2;
	uint32_t first_row = p_rows, end_row = 0;
	if (layout_changed) {
		fog_masks.resize(stride*p_rows);
		first_row = 0;
		end_row = p_rows;
	} else {
		for (const Rect2i &r : last_fog_tiles) {
			first_row = MIN(first_row, uint32_t(r.position.y));
			end_row = MAX(end_row, uint32_t(r.get_end().y));
		}
	}
	last_fog_tiles.clear();
	for (const FogEntry &entry : fog_entries) {
		last_fog_tiles.push_back(entry.tiles);
		first_row = MIN(first_row, uint32_t(entry.tiles.position.y));
		end_row = MAX(end_row, uint32_t(entry.tiles.get_end().y));
	}
	memset(fog_masks.ptr()+first_row*stride, 0, (end_row-first_row)*stride*sizeof(uint32_t));
	for (uint32_t i = 0; i < fog_entries.size(); ++i) {
		const Rect2i &r = fog_entries[i].tiles;
		for (int y = r.position.y; y < r.get_end().y; ++y) {
			uint32_t *row = fog_masks.ptr() + y*stride + (i >> 5);
			for (int x = r.position.x; x < r.get_end().x; ++x) row[x*2] |= 1u << (i & 31);
		}
	}
	rd->buffer_update(storage_buffer, prefix_offset + sizeof(prefix) + first_row*stride*4,
			(end_row-first_row)*stride*4, fog_masks.ptr()+first_row*stride);
	fog_cols = p_cols;
	fog_rows = p_rows;
}

void ZBinLightGrid::build(
		const Size2i &p_internal_size,
		const Projection &p_projection,
		const Transform3D &p_view_transform,
		float p_z_near,
		float p_z_far,
		const LightEntry *p_lights,
		uint32_t p_light_count,
		const PagedArray<RID> &p_fog_volumes,
		AngeUnifiedParamsUBO &r_ubo) {
	light_pixel_rect = Rect2i();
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

	const uint32_t combined_bytes = required_bytes + (64 + total_tiles * 2) * sizeof(uint32_t);
	const bool reallocated = combined_bytes > allocated_bytes;
	if (reallocated) {
		RD::get_singleton()->free_rid(storage_buffer);
		allocated_bytes = Math::next_power_of_2(combined_bytes);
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
	static const bool profile = OS::get_singleton()->get_environment("ANGE_GPU_PASS_PROFILE") == "1";
	if (profile) RD::get_singleton()->capture_timestamp("LocalFogGrid/begin");
	build_fog(p_fog_volumes, p_projection, p_view_transform, p_internal_size, tile_cols, tile_rows, z_near, log_scale, log_bias, reallocated);
	if (profile) RD::get_singleton()->capture_timestamp("LocalFogGrid/end");
	r_ubo.zbin_depth_params[3] = float(fog_entries.size());

	scratch_lights.resize(active_count);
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

	uint32_t min_tx = tile_cols;
	uint32_t max_tx = 0;
	for (uint32_t slot = 0; slot < active_count; slot++) {
		LightEntry &le = scratch_lights[slot];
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

		// The half-res march reads exactly one light mask and fog mask per tile.
		// Count only lights sharing a stamped tile with at least one uploaded volume.
		if (le.volumetric && !fog_entries.is_empty()) {
			const Rect2i tiles(tx0, ty0, tx1 - tx0 + 1, ty1 - ty0 + 1);
			for (const FogEntry &fog : fog_entries) {
				// Both intervals are positive forward depth (-view.z). Keep grazing
				// contacts, including lights intersecting fog before the near plane.
				const float pad = CMP_EPSILON * MAX(1.0f, MAX(le.max_view_z, fog.max_z));
				if (le.max_view_z + pad >= fog.min_z && vz - le.radius <= fog.max_z + pad && tiles.intersects(fog.tiles)) {
					le.overlaps_fog = true;
					break;
				}
			}
		}

		const uint32_t word = slot >> 5u;
		const uint32_t bit = 1u << (slot & 31u);
		if (ty0 <= ty1 && tx0 <= tx1) {
			min_tx = MIN(min_tx, uint32_t(tx0));
			max_tx = MAX(max_tx, uint32_t(tx1));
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

	// Dirty rows already bound this frame's stamped tiles. Align before clipping to
	// preserve derivative quads and exclude padding tiles beyond an odd-sized viewport.
	if (min_tx <= max_tx && dirty_row_min <= dirty_row_max) {
		const int px0 = MIN(int(min_tx * ANGE_ZBIN_TILE_SIZE) & ~1, int(width));
		const int py0 = MIN(int(dirty_row_min * ANGE_ZBIN_TILE_SIZE) & ~1, int(height));
		const int px1 = MIN((int((max_tx + 1u) * ANGE_ZBIN_TILE_SIZE) + 1) & ~1, int(width));
		const int py1 = MIN((int((dirty_row_max + 1u) * ANGE_ZBIN_TILE_SIZE) + 1) & ~1, int(height));
		light_pixel_rect = Rect2i(px0, py0, px1 - px0, py1 - py0);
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
