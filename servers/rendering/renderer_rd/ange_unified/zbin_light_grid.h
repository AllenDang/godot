/**************************************************************************/
/*  zbin_light_grid.h                                                     */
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
#include "core/math/transform_3d.h"
#include "core/math/vector2i.h"
#include "core/templates/local_vector.h"
#include "core/templates/paged_array.h"
#include "core/templates/rid.h"
#include "servers/rendering/renderer_rd/ange_unified/ange_unified_types.h"

namespace RendererSceneRenderImplementation {

// 2.5D Z-Binned Unlimited Local Light Grid:
// Combines a 64-slice logarithmic view-space Z-bin table with 16x16 screen-tile
// 128-bit bitmasks, lifting the legacy 8-light per-object Forward Mobile cap.
class ZBinLightGrid {
public:
	struct LightEntry {
		uint32_t packed_type_and_index; // [31:30] 0=Omni, 1=Spot, 2=Area; [29:0] light buffer index
		uint32_t cull_mask;
		Vector3 view_pos;
		float radius;
		float min_view_z;
		float max_view_z;
		Vector3 cone_apex;
		Vector3 cone_dir;
		float cone_range = 0.0f;
		float cone_cos = -1.0f;
		float cone_tan = 0.0f;
		bool contributes = true;
		bool volumetric = false;
		bool overlaps_fog = false;

		bool operator<(const LightEntry &p_other) const {
			return (min_view_z + max_view_z) < (p_other.min_view_z + p_other.max_view_z);
		}
	};

private:
	struct FogEntry {
		LocalFogVolumeGPU volume;
		Rect2i tiles;
		float min_z, max_z;
		bool operator<(const FogEntry &p_other) const;
	};
	LocalVector<FogEntry> fog_entries;
	LocalVector<Rect2i> last_fog_tiles;
	uint32_t last_fog_prefix[64] = {};
	uint32_t fog_cols = 0, fog_rows = 0;
	Rect2i fog_pixel_rect;
	bool fog_boxes_only = true;
	bool fog_has_terrain = false;
	float fog_far_z = 0.0f;
	Rect2i light_pixel_rect;
	LocalVector<uint32_t> fog_masks;
	RID fog_ubo;
	RID storage_buffer;
	void build_fog(const PagedArray<RID> &p_visible, const Projection &p_projection,
			const Transform3D &p_view, const Size2i &p_size, uint32_t p_cols, uint32_t p_rows,
			float p_near, float p_log_scale, float p_log_bias, bool p_reallocated);
	uint32_t allocated_bytes = 0;
	bool gpu_full_upload_needed = true;
	uint32_t prev_tile_cols = 0;
	uint32_t prev_tile_rows = 0;
	uint32_t dirty_row_min = UINT32_MAX;
	uint32_t dirty_row_max = 0;
	LocalVector<LightEntry> scratch_lights;
	LocalVector<uint32_t> cpu_staging;

public:
	void initialize();
	void free();

	void build(
			const Size2i &p_internal_size,
			const Projection *p_projections,
			uint32_t p_view_count, const Transform3D &p_view_transform,
			float p_z_near,
			float p_z_far,
			const LightEntry *p_lights,
			uint32_t p_light_count,
			const PagedArray<RID> &p_fog_volumes,
			AngeUnifiedParamsUBO &r_ubo);

	_FORCE_INLINE_ uint32_t get_packed_light(uint32_t p_slot) const { return cpu_staging[p_slot]; }
	const LocalVector<LightEntry> &get_lights() const { return scratch_lights; }
	RID get_fog_ubo() const { return fog_ubo; }
	uint32_t get_fog_count() const { return fog_entries.size(); }
	bool has_only_fog_boxes() const { return fog_boxes_only; }
	bool has_fog_terrain() const { return fog_has_terrain; }
	float get_fog_far_z() const { return fog_far_z; }
	Rect2i get_fog_pixel_rect() const { return fog_pixel_rect; }
	Rect2i get_light_pixel_rect() const { return light_pixel_rect; }
	_FORCE_INLINE_ RID get_buffer() const { return storage_buffer; }
};

} // namespace RendererSceneRenderImplementation
