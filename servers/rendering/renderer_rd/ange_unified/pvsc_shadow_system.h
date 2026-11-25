/**************************************************************************/
/*  pvsc_shadow_system.h                                                  */
/**************************************************************************/

#pragma once

#include "ange_unified_types.h"
#include "core/math/aabb.h"
#include "core/math/projection.h"
#include "core/math/transform_3d.h"
#include "core/templates/local_vector.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/pvsc_page_mark.glsl.gen.h"
#include "servers/rendering/renderer_scene_render.h"
#include "servers/rendering/rendering_device.h"

namespace RendererSceneRenderImplementation {

// Hardware D16 Paged Virtual Shadow Clipmaps (PVSC) + Static/Dynamic Copy-On-Write Cache
// + Character Close-Up Slice + Capsule & Cloud Shadows.
class PvscShadowSystem {
public:
	struct PageRenderJob {
		uint32_t ring = 0;
		uint32_t page_x = 0;
		uint32_t page_y = 0;
		uint32_t physical_slice = 0;
		uint32_t copy_from_static_slice = 0xFFFFFFFFu; // Valid when Copy-On-Write cloning cached static page
		bool static_only = false;
		bool dynamic_only = false;
		bool is_character_closeup = false;
		Projection projection;
		Transform3D light_transform;
		AABB world_bounds;
		RID slice_framebuffer;
	};

private:
	struct PhysicalPageSlot {
		uint32_t ring = 0xFFFFFFFFu;
		int32_t world_page_x = INT32_MAX;
		int32_t world_page_y = INT32_MAX;
		int32_t world_snap_z = INT32_MAX;
		uint64_t sun_signature = 0;
		uint64_t last_used_frame = 0;
		bool valid_static = false;
		bool is_dynamic_overlay = false;
	};

	RID page_pool_texture; // D16_UNORM 512x512 x 32 Texture2DArray
	RID slice_views[ANGE_PVSC_POOL_PAGES];
	RID slice_framebuffers[ANGE_PVSC_POOL_PAGES];
	RID page_table_texture; // R32_UINT 2x2 x 4 Texture2DArray

	PhysicalPageSlot pool_slots[ANGE_PVSC_POOL_PAGES];
	uint32_t final_slice_table[ANGE_PVSC_RING_COUNT][ANGE_PVSC_PAGE_GRID][ANGE_PVSC_PAGE_GRID];

	PvscPageMarkShaderRD mark_shader;
	RID mark_shader_version;
	RID mark_pipeline;
	RID page_vis_buffer;
	RID mark_params_ubo;
	RID nearest_sampler;

	uint64_t current_sun_signature = 0;
	bool initialized = false;

	uint32_t _allocate_slice(uint64_t p_frame, bool p_for_dynamic);
	static uint64_t _hash_sun_direction(const Vector3 &p_sun_dir);

public:
	void initialize();
	void free();

	void plan_directional_pages(
			uint64_t p_frame,
			const Transform3D &p_cam_transform,
			const Projection &p_cam_projection,
			const Vector3 &p_sun_dir_to_light,
			float p_max_shadow_distance,
			float p_soft_filter_radius,
			float p_shadow_bias,
			float p_normal_bias,
			float p_sun_angular_tan,
			bool p_has_dynamic_casters_near,
			const AABB *p_character_focus_aabb,
			AngeUnifiedParamsUBO &r_ubo,
			LocalVector<PageRenderJob> &r_jobs);

	void upload_page_table();
	void clear_all_pages(AngeUnifiedParamsUBO &r_ubo);

	_FORCE_INLINE_ RID get_page_pool_texture() const { return page_pool_texture; }
	_FORCE_INLINE_ RID get_page_table_texture() const { return page_table_texture; }
	_FORCE_INLINE_ RID get_slice_texture_view(uint32_t p_slice) const { return slice_views[p_slice]; }
};

} // namespace RendererSceneRenderImplementation
