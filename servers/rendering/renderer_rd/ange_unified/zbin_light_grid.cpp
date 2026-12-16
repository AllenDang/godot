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
#include "servers/rendering/renderer_scene_render.h"
#include "servers/rendering/rendering_device.h"

#include <cfloat>
#include <cstring>

namespace RendererSceneRenderImplementation {

// Buffer layout (all uint32_t, std430):
//   [0 .. 127]               : sorted_lights[128] (packed [31:30]=type, [29:0]=buffer_idx)
//   [128 .. 191]             : z_bins[64] (min_slot | max_slot << 16, inclusive)
//   [192 .. 192 + tiles*4-1] : tile_masks[tile_idx * 4 + word]
static constexpr uint32_t ZBIN_HEADER_UINTS = ANGE_ZBIN_MAX_LIGHTS + ANGE_ZBIN_SLICE_COUNT;
static_assert(ZBIN_HEADER_UINTS == 192 && ANGE_ZBIN_TILE_SIZE == 16, "Keep tile_lighting_pass.glsl in sync.");

namespace {

// Mara & McGuire, JCGT 2013. In the (axis, positive depth) section, each
// extremum is either a tangent point or an end of the near-plane chord.
// Use doubles for the nearly cancelling products when a tangent grazes the eye.
static void project_clipped_sphere_axis(float p_c, float p_vz, float p_r, float p_z_near, float p_proj_scale, float &r_ndc_min, float &r_ndc_max) {
	const double c = p_c;
	const double z = p_vz;
	const double r = p_r;
	const double d2 = c * c + z * z;
	const double tangent = Math::sqrt(MAX(0.0, d2 - r * r));
	const double dz = z - p_z_near;
	const double chord = Math::sqrt(MAX(0.0, r * r - dz * dz));
	auto project_limit = [&](double p_sign) {
		const double ray_z = z * tangent - p_sign * c * r;
		if (tangent * ray_z > p_z_near * d2) {
			return float(p_proj_scale * (c * tangent + p_sign * z * r) / ray_z);
		}
		return float(p_proj_scale * (c + p_sign * chord) / p_z_near);
	};
	r_ndc_min = project_limit(-1.0);
	r_ndc_max = project_limit(1.0);
}

struct GridView {
	Transform3D to_eye;
	Vector2 scale;
	Vector2 offset;
	Vector2 half_size;
	Vector2 ray_origin;
	Vector2 ray_step;
	float z_near;
	bool is_ortho;

	void setup(const Projection &p_proj, const Size2i &p_size, float p_near, bool p_multiview) {
		half_size = Vector2(p_size) * 0.5f;
		is_ortho = p_proj.is_orthogonal();
		z_near = p_near;
		// Factor the corrected projection into eye-space axes and NDC scale/offset.
		// For a single view, w = -z, offset = -column[2].xy and the Y axis
		// already points down. Stereo projections also contain the eye transform.
		const Vector3 forward(p_proj[0][3], p_proj[1][3], p_proj[2][3]);
		if (!is_ortho) {
			to_eye.basis.rows[2] = -forward;
			to_eye.origin.z = -p_proj[3][3];
			if (p_multiview) {
				// Reversed-Z near plane is at clip z = w, in the individual eye.
				const Projection inv = p_proj.inverse();
				z_near = 1.0f / (inv[2].w + inv[3].w);
			}
		}
		for (int i = 0; i < 2; i++) {
			const Vector3 row(p_proj[0][i], p_proj[1][i], p_proj[2][i]);
			offset[i] = is_ortho ? p_proj[3][i] : row.dot(forward);
			const Vector3 axis = row - forward * offset[i];
			scale[i] = axis.length();
			to_eye.basis.rows[i] = axis / scale[i];
			to_eye.origin[i] = is_ortho ? 0.0f : (p_proj[3][i] - offset[i] * p_proj[3][3]) / scale[i];
		}
		ray_origin = (Vector2(-1, -1) - offset) / scale;
		ray_step = Vector2(ANGE_ZBIN_TILE_SIZE, ANGE_ZBIN_TILE_SIZE) / (half_size * scale);
	}

	bool clip_cone(const ZBinLightGrid::LightEntry &p_light, Vector2 &r_min, Vector2 &r_max) const {
		const Vector3 apex = to_eye.xform(p_light.cone_apex);
		const Vector3 dir = to_eye.basis.xform(p_light.cone_dir);
		const Vector3 u = dir.get_any_perpendicular();
		const Vector3 v = dir.cross(u);
		const Vector3 base = apex + dir * p_light.cone_range;
		const float rim = p_light.cone_range * p_light.cone_tan * 1.0823922f; // sec(pi / 8)
		constexpr float h = 0.70710678f;
		static constexpr Vector2 octagon[8] = {
			{ 1, 0 }, { h, h }, { 0, 1 }, { -h, h }, { -1, 0 }, { -h, -h }, { 0, -1 }, { h, -h }
		};
		Vector3 points[9];
		points[0] = apex;
		for (int i = 0; i < 8; i++) {
			points[i + 1] = base + (u * octagon[i].x + v * octagon[i].y) * rim;
		}

		Vector2 lo(FLT_MAX, FLT_MAX);
		Vector2 hi(-FLT_MAX, -FLT_MAX);
		auto include = [&](const Vector3 &p_point) {
			const Vector2 ndc = Vector2(p_point.x, p_point.y) * scale / (is_ortho ? 1.0f : -p_point.z) + offset;
			lo = lo.min(ndc);
			hi = hi.max(ndc);
		};
		auto clip_edge = [&](const Vector3 &p_a, const Vector3 &p_b) {
			if ((-p_a.z >= z_near) != (-p_b.z >= z_near)) {
				Vector3 crossing = p_a.lerp(p_b, (p_a.z + z_near) / (p_a.z - p_b.z));
				crossing.z = -z_near;
				include(crossing);
			}
		};
		for (const Vector3 &point : points) {
			if (-point.z >= z_near) {
				include(point);
			}
		}
		for (int i = 1; i <= 8; i++) {
			clip_edge(apex, points[i]);
			clip_edge(points[i], points[i % 8 + 1]);
		}
		if (lo.x > hi.x) {
			return false;
		}
		const Vector2 guard(1e-3f, 1e-3f);
		r_min = r_min.max(lo - guard);
		r_max = r_max.min(hi + guard);
		return true;
	}

	Rect2i get_tiles(const ZBinLightGrid::LightEntry &p_light) const {
		const Vector3 center = to_eye.xform(p_light.view_pos);
		const float vz = -center.z;
		const float radius = p_light.radius;
		if (vz + radius < z_near) {
			return Rect2i();
		}
		Vector2 lo(-1, -1);
		Vector2 hi(1, 1);
		if (is_ortho) {
			const float dz = MAX(0.0f, z_near - vz);
			const float extent = Math::sqrt(MAX(0.0f, radius * radius - dz * dz));
			const Vector2 xy(center.x, center.y);
			lo = (xy - Vector2(extent, extent)) * scale + offset;
			hi = (xy + Vector2(extent, extent)) * scale + offset;
		} else if (center.length_squared() > radius * radius) {
			for (int i = 0; i < 2; i++) {
				float axis_min, axis_max;
				project_clipped_sphere_axis(center[i], vz, radius, z_near, scale[i], axis_min, axis_max);
				lo[i] = axis_min + offset[i];
				hi[i] = axis_max + offset[i];
			}
		}
		if (p_light.cone_range > 0.0f && p_light.cone_cos > 0.21f && !clip_cone(p_light, lo, hi)) {
			return Rect2i();
		}
		const Vector2 guard(1e-5f, 1e-5f);
		const Vector2 px_min = (lo - guard) * half_size + half_size;
		const Vector2 px_max = (hi + guard) * half_size + half_size;
		const Vector2 size = half_size * 2.0f;
		if (lo.x > hi.x || lo.y > hi.y || px_max.x < 0 || px_min.x >= size.x || px_max.y < 0 || px_min.y >= size.y) {
			return Rect2i();
		}
		// Clamp before integer conversion, even for very large near-plane chords.
		const Vector2i first = Vector2i(px_min.max(Vector2())) / int(ANGE_ZBIN_TILE_SIZE);
		const Vector2i last = Vector2i(px_max.min(size - Vector2(1, 1))) / int(ANGE_ZBIN_TILE_SIZE);
		return Rect2i(first, last - first + Vector2i(1, 1));
	}
};

// Work with the unnormalized corner ray (rx, ry, -1). A center outside both
// slabs can still be closest to a face. Reject only if the residual at the
// closest ray point points outward across BOTH incident faces, so its plane
// separates the sphere from the entire tile, including for centers behind us.
static _FORCE_INLINE_ bool misses_corner(const Vector3 &p_center, double p_dist2_minus_r2, float p_rx0, float p_rx1, float p_ry0, float p_ry1) {
	const float z = MAX(0.0f, float(-p_center.z));
	const bool left = p_center.x < p_rx0 * z;
	const bool top = p_center.y < p_ry0 * z;
	if ((!left && p_center.x <= p_rx1 * z) || (!top && p_center.y <= p_ry1 * z)) {
		return false;
	}
	const double rx = left ? p_rx0 : p_rx1;
	const double ry = top ? p_ry0 : p_ry1;
	const double ray2 = rx * rx + ry * ry + 1.0;
	const double dot = MAX(0.0, p_center.x * rx + p_center.y * ry - p_center.z);
	if (p_dist2_minus_r2 * ray2 <= dot * dot) {
		return false;
	}
	const double dx = p_center.x * ray2 - rx * dot;
	const double dy = p_center.y * ray2 - ry * dot;
	return (left ? dx <= 0.0 : dx >= 0.0) && (top ? dy <= 0.0 : dy >= 0.0);
}

struct VisibleLight {
	const ZBinLightGrid::LightEntry *light;
	Rect2i tiles[RendererSceneRender::MAX_RENDER_VIEWS];

	bool operator<(const VisibleLight &p_other) const {
		return *light < *p_other.light;
	}
};

} // namespace

void ZBinLightGrid::initialize() {
	if (storage_buffer.is_valid()) {
		return;
	}
	// Pre-allocate enough for 2560x1440 (160x90 tiles = 14,400 tiles * 16B + 768B).
	allocated_bytes = (ZBIN_HEADER_UINTS + 16384 * ANGE_ZBIN_WORDS_PER_TILE) * sizeof(uint32_t);
	storage_buffer = RD::get_singleton()->storage_buffer_create(allocated_bytes);
	Vector<uint8_t> zero;
	zero.resize(ZBIN_HEADER_UINTS * sizeof(uint32_t));
	memset(zero.ptrw(), 0, zero.size());
	RD::get_singleton()->buffer_update(storage_buffer, 0, zero.size(), zero.ptr());
	gpu_full_upload_needed = true;
}

void ZBinLightGrid::free() {
	if (storage_buffer.is_valid()) {
		RD::get_singleton()->free_rid(storage_buffer);
		storage_buffer = RID();
		allocated_bytes = 0;
		gpu_full_upload_needed = true;
		prev_tile_cols = 0;
		prev_tile_rows = 0;
		dirty_row_min = UINT32_MAX;
		dirty_row_max = 0;
	}
}

void ZBinLightGrid::build(
		const Size2i &p_internal_size,
		const Projection *p_projections,
		uint32_t p_view_count,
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

	r_ubo.capsule_and_zbin_counts[1] = tile_cols;
	r_ubo.capsule_and_zbin_counts[2] = tile_rows;

	GridView views[RendererSceneRender::MAX_RENDER_VIEWS];
	for (uint32_t v = 0; v < p_view_count; v++) {
		views[v].setup(p_projections[v], Size2i(width, height), p_z_near, p_view_count > 1);
	}

	VisibleLight visible[ANGE_ZBIN_MAX_LIGHTS];
	uint32_t active_count = 0;
	uint32_t contributing_count = 0;
	float min_visible_z = p_z_far;
	float max_visible_z = p_z_near;
	for (uint32_t i = 0; i < p_light_count && active_count < ANGE_ZBIN_MAX_LIGHTS; i++) {
		const LightEntry &light = p_lights[i];
		if (light.max_view_z < p_z_near || light.min_view_z > p_z_far) {
			continue;
		}
		VisibleLight &item = visible[active_count];
		bool on_screen = false;
		for (uint32_t v = 0; v < p_view_count; v++) {
			item.tiles[v] = views[v].get_tiles(light);
			on_screen |= item.tiles[v].has_area();
		}
		if (!on_screen) {
			continue;
		}
		item.light = &light;
		active_count++;
		contributing_count += light.contributes;
		min_visible_z = MIN(min_visible_z, light.min_view_z);
		max_visible_z = MAX(max_visible_z, light.max_view_z);
	}
	r_ubo.capsule_and_zbin_counts[3] = contributing_count;
	if (contributing_count == 0) {
		// The shader gates all grid reads on the count. Preserve the dirty rows
		// so the next nonempty frame clears the last uploaded tile masks.
		r_ubo.zbin_depth_params[0] = 0.0f;
		r_ubo.zbin_depth_params[1] = 0.0f;
		r_ubo.zbin_depth_params[3] = 0.0f;
		return;
	}

	const float zbin_near = MAX(MAX(p_z_near, 1e-6f), min_visible_z * 0.99f);
	const float zbin_far = MAX(zbin_near + 0.5f, MIN(p_z_far, max_visible_z * 1.01f + 0.05f));
	// Inset both endpoints by a fraction of a slice. CPU and GPU log2/FMA
	// rounding must not turn a camera-clipped endpoint into slice -1 or 64.
	const float log_near = Math::log2(zbin_near);
	const float log_range = MAX(Math::log2(zbin_far / zbin_near), 1e-4f);
	const float guard = 8.0f * FLT_EPSILON * (1.0f + Math::abs(log_near)) * ANGE_ZBIN_SLICE_COUNT / log_range;
	const float log_scale = (float(ANGE_ZBIN_SLICE_COUNT) - 2.0f * guard) / log_range;
	const float log_bias = guard - log_near * log_scale;
	r_ubo.zbin_depth_params[0] = log_scale;
	r_ubo.zbin_depth_params[1] = log_bias;
	r_ubo.zbin_depth_params[3] = zbin_far;

	if (required_bytes > allocated_bytes) {
		RD::get_singleton()->free_rid(storage_buffer);
		allocated_bytes = Math::next_power_of_2(required_bytes);
		storage_buffer = RD::get_singleton()->storage_buffer_create(allocated_bytes);
		gpu_full_upload_needed = true;
	}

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
		memset(buf, 0, ANGE_ZBIN_MAX_LIGHTS * sizeof(uint32_t));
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
		buf[ANGE_ZBIN_MAX_LIGHTS + b] = ANGE_ZBIN_MAX_LIGHTS;
	}

	// Compact after the visibility cap and sort to preserve selection and
	// FP16 accumulation order, including lights at identical depths.
	SortArray<VisibleLight> sorter;
	sorter.sort(visible, active_count);
	uint32_t next_slot = 0;
	for (uint32_t i = 0; i < active_count; i++) {
		const LightEntry &le = *visible[i].light;
		if (!le.contributes) {
			continue;
		}
		const uint32_t slot = next_slot++;
		buf[slot] = le.packed_type_and_index;

		const float min_z = MAX(le.min_view_z, zbin_near);
		const float max_z = MAX(min_z, MIN(le.max_view_z, zbin_far));
		const int b0 = CLAMP(int(Math::floor(Math::log2(min_z) * log_scale + log_bias - guard)), 0, int(ANGE_ZBIN_SLICE_COUNT - 1));
		const int b1 = CLAMP(int(Math::floor(Math::log2(max_z) * log_scale + log_bias + guard)), 0, int(ANGE_ZBIN_SLICE_COUNT - 1));
		for (int b = b0; b <= b1; b++) {
			// Slots arrive in ascending order, so the current slot is always the maximum.
			uint32_t &range = buf[ANGE_ZBIN_MAX_LIGHTS + b];
			range = MIN(range & 0xffffu, slot) | (slot << 16u);
		}

		const uint32_t word = slot >> 5u;
		const uint32_t bit = 1u << (slot & 31u);
		const double safe_radius = le.radius * 1.005 + 1e-3;
		// Both eyes share one SSBO. OR the independently culled tile sets.
		for (uint32_t v = 0; v < p_view_count; v++) {
			const GridView &view = views[v];
			const Rect2i &tiles = visible[i].tiles[v];
			if (!tiles.has_area()) {
				continue;
			}
			const Vector2i end = tiles.get_end();
			dirty_row_min = MIN(dirty_row_min, uint32_t(tiles.position.y));
			dirty_row_max = MAX(dirty_row_max, uint32_t(end.y - 1));
			const Vector3 center = view.to_eye.xform(le.view_pos);
			const double dist2_minus_r2 = double(center.x) * center.x + double(center.y) * center.y + double(center.z) * center.z - safe_radius * safe_radius;
			const bool test_corners = !view.is_ortho && dist2_minus_r2 > 0.0;
			for (int ty = tiles.position.y; ty < end.y; ty++) {
				uint32_t *row = buf + ZBIN_HEADER_UINTS + uint32_t(ty) * tile_cols * ANGE_ZBIN_WORDS_PER_TILE;
				const float ry = view.ray_origin.y + ty * view.ray_step.y;
				for (int tx = tiles.position.x; tx < end.x; tx++) {
					const float rx = view.ray_origin.x + tx * view.ray_step.x;
					if (test_corners && misses_corner(center, dist2_minus_r2, rx, rx + view.ray_step.x, ry, ry + view.ray_step.y)) {
						continue;
					}
					row[uint32_t(tx) * ANGE_ZBIN_WORDS_PER_TILE + word] |= bit;
				}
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
