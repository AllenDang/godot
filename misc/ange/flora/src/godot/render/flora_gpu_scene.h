/**************************************************************************/
/*  flora_gpu_scene.h                                                     */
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

// Unified GPU Vegetation Scene & 4D Visibility-Only Pipeline (ANGE-Flora).
// Subclasses godot::CompositorEffect (EFFECT_CALLBACK_TYPE_PRE_OPAQUE) to drive:
//   - Stage 0 Compute: Wind/Trample Clipmap, 1/8-slice Canopy Bounce GI,
//     1/4 Conservative Pre-Hi-Z + 64x64 Shadow Receiver Mask, 32m Macro-Cell
//     funnel, Instance/Cluster DAG + Cone + Hi-Z Culling, <35m Spring-Damper
//     Wind, and 2m Micro-Tile 5/2/1-Tri Grass Blade Emission.
//   - Stage 1 Shadow Callback: 1 Depth-Only Indirect Draw in Directional Shadow.
//   - Stage 2 Subpass 1 Callback: 6 Indirect Draws writing R32_UINT VisID + Stencil 0x80.
//   - Stage 2 Subpass 2 / Desktop 8x8 Tile Compute Resolve: Single-sample Cramer
//     barycentrics + SGGX + Beer-Lambert + BentNormal + Canopy Bounce GI + RG16F MV.

#include "engine/geometry/flora_species_bake.h"
#include "engine/geometry/flora_types.h"
#include "godot/render/flora_custom_shader.h"
#include "godot/render/flora_grass_compute.h"
#include "godot/render/flora_material_atlas.h"
#include "godot/render/flora_wind_gi.h"

#include <godot_cpp/classes/compositor_effect.hpp>
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/render_data.hpp>
#include <godot_cpp/classes/texture2d.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/projection.hpp>
#include <godot_cpp/variant/rect2i.hpp>
#include <godot_cpp/variant/transform3d.hpp>
#include <godot_cpp/variant/vector2.hpp>
#include <godot_cpp/variant/vector3.hpp>

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace ANGE {

class FloraGpuScene;

// On-demand PRE_TRANSPARENT companion effect for MSAA 2x/4x/8x viewports where
// Godot's single-sample FloraTileVis subpass is inactive. Kept disabled on
// non-MSAA viewports so mobile TBDR retains zero-overhead Subpass 0..4 fusion.
class FloraMsaaPassEffect : public godot::CompositorEffect {
	GDCLASS(FloraMsaaPassEffect, godot::CompositorEffect)

public:
	FloraMsaaPassEffect();
	void set_owner_flora_id(uint64_t id) {
		flora_object_id_.store(id, std::memory_order_release);
	}
	void _render_callback(int32_t p_effect_callback_type,
			godot::RenderData *p_render_data) override;

protected:
	static void _bind_methods() {}

private:
	std::atomic<uint64_t> flora_object_id_{ 0u };
};

struct FloraGrassCoverMask {
	int width = 0;
	int height = 0;
	float origin_x = -500.0f;
	float origin_z = -500.0f;
	float inv_span_x = 0.001f;
	float inv_span_z = 0.001f;
	bool restrict_to_grassland = false;
	std::vector<uint8_t> alpha_r8;
};

struct FloraRawInstance {
	Vec3 world_pos{ 0.0f, 0.0f, 0.0f };
	float yaw_radians = 0.0f;
	float tilt_radians = 0.0f;
	float up_x = 0.0f;
	float up_z = 0.0f;
	float uniform_scale = 1.0f;
	float scale_y_ratio = 1.0f;
	float tint_01 = 0.5f;
	float wind_phase_01 = 0.0f;
	uint16_t cohort_rank = 0u;
	uint16_t species_id = 0u;
};

struct FloraEntityPart {
	uint16_t species_id = 0u;
	uint64_t mesh_instance_id = 0u;
	godot::Transform3D fallback_local_xform;
	uint32_t model_triangles = 0u;
};

struct FloraRouteMetadata {
	std::string route_id;
	uint32_t species_id = 0u;
	uint32_t canonical_count = 0u;
	uint32_t model_triangles = 0u;
	float thin_start_m = 45.0f;
	float thin_end_m = 180.0f;
	float cull_far_m = 320.0f;
	Vec3 field_center{ 0.0f, 0.0f, 0.0f };
	float field_radius = 0.0f;
};

struct FloraRaycastHit {
	bool hit = false;
	float distance = 0.0f;
	Vec3 world_pos{};
	Vec3 world_normal{ 0.0f, 1.0f, 0.0f };
	Vec3 instance_world_pos{};
	float instance_yaw_rad = 0.0f;
	float instance_scale = 1.0f;
	Vec3 world_aabb_min{};
	Vec3 world_aabb_max{};
	uint32_t instance_index = 0u;
	uint16_t species_id = 0u;
	uint64_t owner_node_id = 0u;
	bool is_foliage = false;
	bool is_entity_instance = false;
	std::string route_id;
	std::string model_hint;
};

inline constexpr uint32_t kMaxFloraLocalLights = 32u;

struct FloraLocalLightDesc {
	godot::Vector3 world_pos{ 0.0f, 0.0f, 0.0f };
	float range = 10.0f;
	godot::Vector3 spot_dir{ 0.0f, -1.0f, 0.0f }; // normalized light emission dir (-Z)
	float cos_spot_angle = -2.0f; // < -1.0 denotes OmniLight3D
	godot::Vector3 linear_color_energy{ 1.0f, 1.0f, 1.0f };
	float attenuation = 1.0f;
	float inv_spot_attenuation = 1.0f;
};

class FloraGpuScene : public godot::CompositorEffect {
	GDCLASS(FloraGpuScene, godot::CompositorEffect)

public:
	FloraGpuScene();
	~FloraGpuScene() override;

	// Authoring / Builder registration API (thread-safe via scene mutex).
	FloraMaterialAtlas &material_atlas();
	uint8_t register_custom_shader_bucket(const FloraCustomBucketDesc &desc);

	uint16_t register_species(const std::string &cache_key,
			FloraBakedSpecies &&baked);
	bool find_species(const std::string &cache_key, uint16_t &out_id) const;
	bool get_species_info(uint16_t species_id, Vec3 &out_min, Vec3 &out_max,
			uint32_t &out_lod0_tris) const;
	void set_species_grass_cover(uint16_t species_id, FloraGrassCoverMask &&mask);
	bool get_species_grass_cover(uint16_t species_id,
			FloraGrassCoverMask &out_mask) const;

	uint64_t add_instance_field(const std::string &route_id,
			const std::vector<FloraRawInstance> &instances,
			uint32_t model_triangles = 0u,
			float thin_start_m = 45.0f,
			float thin_end_m = 180.0f,
			uint64_t owner_node_id = 0u,
			bool is_foliage = false,
			const std::string &model_hint = {},
			float cull_far_m = 320.0f);
	// Read-only CPU ray-AABB query over quantized GPU flora instance fields for magic_dot visual picking.
	bool raycast_instances(const Vec3 &ray_origin, const Vec3 &ray_dir,
			float max_distance, FloraRaycastHit &out_hit) const;
	void remove_instance_field(uint64_t field_handle);
	void clear_all_fields();

	// Individual hand-placed / blueprint entity instances unified onto FloraGpuScene.
	void stage_entity_visual(uint64_t owner_node_id,
			std::vector<FloraEntityPart> &&parts,
			float cull_far_m = 420.0f,
			const std::string &model_hint = {});
	void sync_pending_entity_nodes();
	bool has_pending_entity_nodes() const noexcept {
		return has_pending_entities_.load(std::memory_order_acquire);
	}
	bool has_entity_instances() const noexcept {
		return stat_entity_instances_.load(std::memory_order_acquire) > 0u;
	}
	void refresh_entity_node(godot::Node3D *owner_node);
	void set_entity_instance_visible(uint64_t owner_node_id, bool visible);
	void remove_entity_instance(uint64_t owner_node_id);

	void configure_grass_field(const godot::Ref<godot::Image> &height_img,
			const godot::Ref<godot::Image> &mask_img,
			const godot::Ref<godot::Image> &rvt_albedo_img,
			const FloraGrassTerrainBinding &binding);
	void clear_grass_field();
	void update_terrain_rvt(const TerrainRvtGpuSnapshot &snapshot);
	void clear_terrain_rvt();
	void set_tone_map_frame(const godot::Vector2 &origin_xz,
			const godot::Vector2 &span_xz,
			uint16_t default_tone_layer = kFloraInvalidTexLayer);

	void update_lighting_and_wind(const godot::Vector3 &sun_dir,
			const godot::Vector3 &sun_color,
			float sun_energy,
			const godot::Vector3 &sky_ambient,
			const godot::Vector3 &fog_color,
			float fog_density,
			const godot::Vector2 &wind_dir_xz,
			float wind_speed, float gust_strength,
			const std::vector<FloraInteractorState> &interactors,
			float shadow_max_dist = 80.0f);
	void set_local_lights(const std::vector<FloraLocalLightDesc> &lights);
	void sync_local_lights_from_scene(godot::Node3D *scene_root,
			bool allow_point_lights = true,
			bool allow_spot_lights = true);

	void set_desktop_tile_compute_enabled(bool enabled);
	bool is_desktop_tile_compute_enabled() const {
		return desktop_tile_compute_.load();
	}

	void set_flora_draw_enabled(bool enabled);
	bool is_flora_draw_enabled() const { return draw_enabled_.load(); }

	// White-box / diagnostic route query (supports assert_foliage_thinning & stats).
	godot::Dictionary query_route_snapshot(const godot::String &route_id,
			const godot::Vector3 &camera_pos) const;
	godot::Dictionary runtime_stats() const;

	// CompositorEffect override & RenderSceneBuffersRD callbacks.
	void _render_callback(int32_t p_effect_callback_type,
			godot::RenderData *p_render_data) override;

	void _on_shadow_pass(int64_t p_draw_list, int64_t p_fb_format,
			int32_t p_cascade_index, const godot::Rect2i &p_rect,
			const godot::Projection &p_proj,
			const godot::Transform3D &p_transform, double p_zfar);
	void _on_subpass_vis(int64_t p_draw_list, int64_t p_fb_format,
			int64_t p_subpass, godot::Object *p_render_data_obj);
	void _on_subpass_resolve(int64_t p_draw_list, int64_t p_fb_format,
			int64_t p_subpass, godot::Object *p_render_data_obj,
			bool p_defer_fog, bool p_has_velocity, bool p_mark_coverage = false);
	void render_msaa_pre_transparent(godot::RenderData *p_render_data);
	godot::Ref<FloraMsaaPassEffect> ensure_msaa_bridge();
	void _sync_msaa_bridge_enabled(bool enabled);

protected:
	static void _bind_methods();

private:
	void record_vis_subpass(int64_t p_draw_list, int64_t p_fb_format,
			int32_t subpass,
			godot::RenderingDevice::TextureSamples samples);
	void record_resolve_subpass(int64_t p_draw_list, int64_t p_fb_format,
			int32_t subpass, const godot::RID &vis_layer,
			bool p_defer_fog, bool p_has_velocity,
			godot::RenderingDevice::TextureSamples samples, bool p_mark_coverage = false);
	void record_translucent_pass(int64_t p_draw_list, int64_t p_fb_format,
			int32_t subpass,
			godot::RenderingDevice::TextureSamples samples);

	struct Runtime;
	std::unique_ptr<Runtime> rt_;
	mutable std::mutex mutex_;
	godot::Ref<FloraMsaaPassEffect> msaa_bridge_;
	std::atomic<bool> msaa_bridge_enabled_{ false };

	struct SpeciesMeta {
		FloraSpeciesHeaderGpu header{};
		FloraSpeciesMaterialGpu material{};
		uint32_t lod0_triangles = 64u;
		std::string cache_key;
	};

	struct FieldRecord {
		uint64_t handle = 0u;
		FloraRouteMetadata route;
		Vec3 aabb_min{ 0.0f, 0.0f, 0.0f };
		Vec3 aabb_max{ 1.0f, 1.0f, 1.0f };
		uint64_t owner_node_id = 0u;
		bool is_foliage = false;
		std::string model_hint;
		Vec3 world_bounds_min{ 0.0f, 0.0f, 0.0f };
		Vec3 world_bounds_max{ 0.0f, 0.0f, 0.0f };
		bool world_bounds_valid = false;
		// Compact 16-byte quantized instances (vs 36-byte FloraRawInstance);
		// only unpacked when cells change or DEVMODE route diagnostics query them.
		std::vector<FloraInstanceGpu> compact_instances;
	};

	uint64_t next_field_handle_ = 1u;
	uint32_t logical_species_count_ = 0u;
	std::unordered_map<std::string, uint16_t> species_by_key_;
	std::vector<SpeciesMeta> species_meta_;
	// Transient queue of newly baked species awaiting GPU SSBO upload; drained and
	// freed on the very next render frame (0 bytes retained on CPU afterward).
	std::vector<FloraBakedSpecies> pending_species_;
	std::unordered_map<std::string, uint8_t> custom_bucket_by_key_;
	std::vector<FloraCustomBucketDesc> pending_custom_buckets_;
	std::vector<godot::Ref<godot::Texture2D>> retained_custom_textures_;
	std::unordered_map<uint16_t, FloraGrassCoverMask> species_grass_covers_;
	struct ThinningProfile {
		float thin_start_m = 45.0f;
		float thin_end_m = 180.0f;
		float cull_far_m = 320.0f;
		float drop_amount = 0.72f;
	};
	std::array<ThinningProfile, 16> active_thin_profiles_{};
	uint32_t active_thin_profile_count_ = 0u;
	float max_cull_far_m_ = 320.0f;

	uint8_t next_custom_bucket_id_ = 1u;
	std::unordered_map<uint64_t, FieldRecord> fields_;

	struct EntityPartCompact {
		uint16_t species_id = 0u;
		uint64_t mesh_instance_id = 0u;
		godot::Transform3D fallback_local_xform;
		uint32_t model_triangles = 0u;
		Vec3 world_pos{ 0.0f, 0.0f, 0.0f };
		FloraInstanceGpu compact{};
		bool has_transform = false;
	};
	struct EntityRecord {
		uint64_t owner_node_id = 0u;
		float cull_far_m = 420.0f;
		std::string model_hint;
		bool visible = true;
		bool world_bounds_valid = false;
		Vec3 world_bounds_min{ 0.0f, 0.0f, 0.0f };
		Vec3 world_bounds_max{ 0.0f, 0.0f, 0.0f };
		std::vector<EntityPartCompact> parts;
	};
	std::unordered_map<uint64_t, EntityRecord> entities_;
	std::vector<uint64_t> pending_entity_ids_;
	std::atomic<bool> has_pending_entities_{ false };
	bool cpu_instances_dirty_ = true;

	struct PendingGrassUpload {
		bool dirty = false;
		bool clear = false;
		godot::Ref<godot::Image> height_img;
		godot::Ref<godot::Image> mask_img;
		godot::Ref<godot::Image> rvt_img;
		FloraGrassTerrainBinding binding{};
	} pending_grass_;

	TerrainRvtGpuSnapshot terrain_rvt_{};

	struct ToneMapState {
		float origin_x = 0.0f;
		float origin_z = 0.0f;
		float inv_span_x = 0.0f;
		float inv_span_z = 0.0f;
		uint16_t default_layer = kFloraInvalidTexLayer;
	} tone_map_state_;

	struct EnvState {
		godot::Vector3 sun_dir{ 0.35f, 0.82f, 0.45f };
		godot::Vector3 sun_color{ 1.0f, 0.96f, 0.88f };
		float sun_energy = 2.6f;
		godot::Vector3 sky_ambient{ 0.18f, 0.24f, 0.34f };
		godot::Vector3 fog_color{ 0.58f, 0.68f, 0.82f };
		float fog_density = 0.0008f;
		godot::Vector2 wind_dir_xz{ 0.8f, 0.6f };
		float wind_speed = 2.4f;
		float gust_strength = 0.65f;
		float shadow_max_dist = 80.0f;
		std::vector<FloraInteractorState> interactors;
	} env_state_;
	std::vector<FloraLocalLightDesc> local_lights_;

	std::atomic<bool> desktop_tile_compute_{ false };
	std::atomic<bool> draw_enabled_{ true };
	std::atomic<uint32_t> stat_macro_cells_{ 0u };
	std::atomic<uint32_t> stat_instances_{ 0u };
	std::atomic<uint32_t> stat_entity_instances_{ 0u };
	std::atomic<uint32_t> stat_species_{ 0u };
	std::atomic<uint32_t> stat_clusters_{ 0u };
	std::atomic<uint32_t> stat_voxel_bricks_{ 0u };

	void rebuild_packed_scene_locked();
	static void release_gpu_runtime(int64_t raw_ptr);
};

// Find or attach the per-world FloraGpuScene CompositorEffect in O(1).
uint64_t flora_registry_epoch() noexcept;
uint64_t flora_light_node_epoch() noexcept;
void notify_flora_light_nodes_changed() noexcept;
void collect_flora_local_light_nodes(godot::Node *root,
		std::vector<uint64_t> &out_ids);
FloraLocalLightDesc extract_flora_local_light_desc(godot::Node3D *light_node,
		bool &out_is_spot);
godot::Ref<FloraGpuScene> find_flora_gpu_scene(godot::Node3D *scene_root,
		uint64_t *out_world_env_id = nullptr);
godot::Ref<FloraGpuScene> mount_flora_gpu_scene(godot::Node3D *scene_root,
		const void *world_owner = nullptr);
void attach_world_flora_to_scene_root(const void *world_owner,
		godot::Node3D *scene_root);
void forget_flora_world_owner(const void *world_owner);

} // namespace ANGE
