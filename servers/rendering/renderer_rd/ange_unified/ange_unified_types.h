/**************************************************************************/
/*  ange_unified_types.h                                                  */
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

#include "servers/rendering/renderer_rd/ange_unified/water_render_contract.h"
#include "servers/rendering/storage/water_view_medium.h"

#include <cstdint>

namespace RendererSceneRenderImplementation {

// All discrete spatial dimensions and GPU grid sizes strictly follow 2^N alignment.
static constexpr uint32_t ANGE_GI_CASCADES = 3;
static constexpr uint32_t ANGE_GI_DIM_X = 32;
static constexpr uint32_t ANGE_GI_DIM_Y = 16;
static constexpr uint32_t ANGE_GI_DIM_Z = 32;
static constexpr uint32_t ANGE_GI_TOTAL_Z = ANGE_GI_DIM_Z * ANGE_GI_CASCADES; // 96 slices
static constexpr uint32_t ANGE_GI_RSM_RES = 256;

static constexpr uint32_t ANGE_ZBIN_TILE_SIZE = 16;
static constexpr uint32_t ANGE_ZBIN_SLICE_COUNT = 64;
static constexpr uint32_t ANGE_ZBIN_MAX_LIGHTS = 128; // 4 x uint32 bitmask per tile
static constexpr uint32_t ANGE_ZBIN_WORDS_PER_TILE = 4;

static constexpr uint32_t ANGE_MAX_CAPSULE_SHADOWS = 16;

// Shading model family encoded into 2 bits of GBuf1.a (disambiguated via GBuf2.a flags).
enum AngeShadingModel : uint32_t {
	ANGE_SHADING_STANDARD_PBR = 0,
	ANGE_SHADING_TWO_SIDED_FOLIAGE = 1,
	ANGE_SHADING_CLEARCOAT = 2,
	ANGE_SHADING_CHARACTER = 3,
};

// GBuf2.a stores flags in bits 0..5 and the receiver mask slot (0..3) in bits 6..7.
enum AngeGBufferFlags : uint32_t {
	ANGE_GBUF_FLAG_VALID = (1u << 0),
	ANGE_GBUF_FLAG_SHADOWS_DISABLED = (1u << 1),
	ANGE_GBUF_FLAG_AMBIENT_DISABLED = (1u << 2),
	ANGE_GBUF_FLAG_FOG_DISABLED = (1u << 3),
	ANGE_GBUF_FLAG_SPECULAR_OCCLUSION_DISABLED = (1u << 4),
	ANGE_GBUF_FLAG_THIN_GEOMETRY = (1u << 5),
};

struct alignas(16) LocalFogVolumeGPU {
	float inv_transform[3][4];
	uint32_t packed_density_falloff;
	uint32_t packed_height_soft_flags;
	uint32_t packed_lit_inscatter_rgb;
	uint32_t packed_albedo;
	float noise_phase[4];
	float world_min[4], world_max[4];
};
static_assert(sizeof(LocalFogVolumeGPU) == 112);

static constexpr uint32_t ANGE_MAX_LOCAL_FOG = 64;

// Exact std140 UBO shared by Subpass 0/1/2 and GI shaders.
struct alignas(16) AngeUnifiedParamsUBO {
	float prev_view_proj[16];
	float prev_view_depth_row[4];
	float prev_camera_origin_ortho[4]; // xyz = M1 input camera, w = orthographic

	float capsule_p0_radius[ANGE_MAX_CAPSULE_SHADOWS][4];
	float capsule_p1_strength[ANGE_MAX_CAPSULE_SHADOWS][4];
	uint32_t capsule_and_zbin_counts[4]; // x=capsule_count, y=tile_cols, z=tile_rows, w=zbin_light_count

	float zbin_depth_params[4]; // x=log_scale, y=log_bias, z=contact shadow view distance limit, w=zbin_max_view_z

	float gi_cascade_origin_inv_step[ANGE_GI_CASCADES][4];
	float gi_cascade_scroll_offset[ANGE_GI_CASCADES][4]; // [0].xyz = voxel_valid/world_refl/disable_mask, [1].xyz = screen_gi_w/h/inv_w, [2].xyz = inv_h/water grid height/caustic side, .w = probe spacing
	float gi_params0[4]; // x=gi_intensity, y=multi_bounce_ao, z=screen_ao_intensity, w=spec_occ_strength
	float gi_sky_ambient_top[4]; // rgb=zenith_irradiance, w=gi_enabled
	float gi_sky_ambient_ground[4]; // rgb=ground_irradiance, w=prev_depth_valid
	float flat_reflection[3]; // Linear background radiance for escaped specular rays.
	float sdsm_active;
	float dir_soft_cone_radius[8]; // Precomputed PCSS emitter cone radius * soft_shadow_scale for directional lights 0..7.
	float primary_sun_prev_clip_dir[4]; // Precomputed prev_view_proj * vec4(primary_sun_world_dir, 0.0) for SSCS.
	WaterViewOptics water_view;
	float water_budget[4]; // SSR steps, budget level (-1 for static low quality), caustic strength, fine-wave period scale.
	float water_height_grid_bounds[4]; // Origin XZ, inverse span, grid width (0 disables).
	float water_caustic_params[4];
	float water_reflection_params[4]; // Active, history valid, shaft integral ready, lens droplet fade.
	float water_tier_flags[4]; // Tier, flags, scale, unified water receivers active.
	WaterNearProfile water_profile;
	float shadow_dimensions[4]; // xy = atlas size, zw = last minmax tile (zero for the 1x1 fallback).
	float view_to_prev_clip[16]; // Precomputed prev_view_proj * current_inv_view for single-multiply SSCS & screen-GI reprojection.
	float prev_depth_scale[4]; // DRS scale for SSCS, independent of the water grid dimensions.
	float fog_terrain_rect[4];
	float fog_terrain_heights[4];
};

// Keep the shared water contract as an unchanged prefix.
static_assert(offsetof(AngeUnifiedParamsUBO, shadow_dimensions) == WaterRenderContract::ubo_bytes);
static_assert(offsetof(AngeUnifiedParamsUBO, view_to_prev_clip) == WaterRenderContract::ubo_bytes + 16);
static_assert(offsetof(AngeUnifiedParamsUBO, fog_terrain_rect) == WaterRenderContract::ubo_bytes + 96);
static_assert(sizeof(AngeUnifiedParamsUBO) == WaterRenderContract::ubo_bytes + 128);
static_assert(offsetof(AngeUnifiedParamsUBO, water_height_grid_bounds) == WaterRenderContract::bounds_offset);
static_assert(offsetof(AngeUnifiedParamsUBO, water_caustic_params) == WaterRenderContract::caustic_offset);
static_assert(offsetof(AngeUnifiedParamsUBO, water_reflection_params) == WaterRenderContract::reflection_offset);
static_assert(offsetof(AngeUnifiedParamsUBO, water_tier_flags) == WaterRenderContract::flags_offset);
static_assert(offsetof(AngeUnifiedParamsUBO, water_profile) == WaterRenderContract::profile_offset);
static_assert(offsetof(AngeUnifiedParamsUBO, water_profile) + offsetof(WaterNearProfile, control) == WaterRenderContract::profile_control_offset);

} // namespace RendererSceneRenderImplementation
