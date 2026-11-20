/**************************************************************************/
/*  ange_unified_types.h                                                  */
/**************************************************************************/

#pragma once

#include <cstdint>

namespace RendererSceneRenderImplementation {

// All discrete spatial dimensions and GPU grid sizes strictly follow 2^N alignment.
static constexpr uint32_t ANGE_PVSC_RING_COUNT = 4;
static constexpr uint32_t ANGE_PVSC_PAGE_GRID = 2; // 2x2 virtual pages per ring -> 1024x1024 effective res per ring across all 4 rings (16 active slices <= 24 static pool!)
static constexpr uint32_t ANGE_PVSC_PAGE_RES = 512; // 512x512 D16 physical page
static constexpr uint32_t ANGE_PVSC_POOL_PAGES = 32; // 32 x 512x512 x 2B = 16 MiB D16 physical pool (0..23 static cached, 24..30 dynamic CoW, 31 character 2mm close-up)
static constexpr uint32_t ANGE_PVSC_CHAR_SLICE = 31;

static constexpr uint32_t ANGE_GI_CASCADES = 3;
static constexpr uint32_t ANGE_GI_DIM_X = 32;
static constexpr uint32_t ANGE_GI_DIM_Y = 16;
static constexpr uint32_t ANGE_GI_DIM_Z = 32;
static constexpr uint32_t ANGE_GI_TOTAL_Z = ANGE_GI_DIM_Z * ANGE_GI_CASCADES; // 96 slices
static constexpr uint32_t ANGE_GI_RSM_RES = 128;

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

// Per-pixel bitflags stored in GBuf2.a (8 bits).
enum AngeGBufferFlags : uint32_t {
	ANGE_GBUF_FLAG_VALID = (1u << 0),
	ANGE_GBUF_FLAG_UNSHADED = (1u << 1),
	ANGE_GBUF_FLAG_SHADOWS_DISABLED = (1u << 2),
	ANGE_GBUF_FLAG_AMBIENT_DISABLED = (1u << 3),
	ANGE_GBUF_FLAG_FOG_DISABLED = (1u << 4),
	ANGE_GBUF_FLAG_DYNAMIC_OBJECT = (1u << 5),
	ANGE_GBUF_FLAG_SPECULAR_OCCLUSION_DISABLED = (1u << 6),
};

// Exact std140 UBO shared by Subpass 0/1/2 and GI/PVSC shaders (1,152 bytes = 72 x vec4).
struct alignas(16) AngeUnifiedParamsUBO {
	float pvsc_ring_matrices[ANGE_PVSC_RING_COUNT][16];
	float pvsc_ring_center_inv_span[ANGE_PVSC_RING_COUNT][4];
	float pvsc_char_matrix[16];
	float pvsc_params0[4]; // x=pool_inv_size, y=page_grid_size, z=char_slice_idx, w=active_ring_count
	float pvsc_params1[4]; // x=soft_radius_px, y=contact_shadow_len_m, z=normal_bias, w=max_shadow_dist
	float pvsc_sun_dir_pad[4]; // xyz=world_sun_dir (toward light), w=cloud_shadow_enabled

	float cloud_shadow_origin_inv_span[4];
	float cloud_shadow_dir_strength[4];

	float capsule_p0_radius[ANGE_MAX_CAPSULE_SHADOWS][4];
	float capsule_p1_strength[ANGE_MAX_CAPSULE_SHADOWS][4];
	uint32_t capsule_and_zbin_counts[4]; // x=capsule_count, y=tile_cols, z=tile_rows, w=zbin_light_count

	float zbin_depth_params[4]; // x=log_scale, y=log_bias, z=inv_tile_px, w=omni_count_packed

	float gi_cascade_origin_inv_step[ANGE_GI_CASCADES][4];
	float gi_cascade_scroll_offset[ANGE_GI_CASCADES][4];
	float gi_params0[4]; // x=gi_intensity, y=multi_bounce_ao, z=screen_gi_weight, w=spec_occ_strength
	float gi_sky_ambient_top[4]; // rgb=zenith_irradiance, w=gi_enabled
	float gi_sky_ambient_ground[4]; // rgb=ground_irradiance, w=frame_phase
};

static_assert(sizeof(AngeUnifiedParamsUBO) == 1152, "AngeUnifiedParamsUBO must remain 1152 bytes for std140 layout parity");

} // namespace RendererSceneRenderImplementation
