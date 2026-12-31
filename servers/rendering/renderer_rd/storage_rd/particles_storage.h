/**************************************************************************/
/*  particles_storage.h                                                   */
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

#include "core/extension/gdextension_external_output_interface.h"
#include "core/extension/gdextension_interface.gen.h"
#include "core/templates/local_vector.h"
#include "core/templates/rid_owner.h"
#include "core/templates/self_list.h"
#include "servers/rendering/renderer_rd/effects/particles_external_guard.h"
#include "servers/rendering/renderer_rd/effects/particles_external_guard_indexed144.h"
#include "servers/rendering/renderer_rd/pipeline_deferred_rd.h"
#include "servers/rendering/renderer_rd/shaders/particles.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/particles_copy.glsl.gen.h"
#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/rendering_server_types.h"
#include "servers/rendering/shader_compiler.h"
#include "servers/rendering/storage/particles_storage.h"
#include "servers/rendering/storage/utilities.h"

#include <atomic>

namespace GDExtensionDeviceExit {
enum class ProductionOutputOwnerKind : uint8_t;
class ProductionOutputPin;
class ProductionRequest;
struct ProductionOutputHistoryBorrow;
} //namespace GDExtensionDeviceExit

class RenderDataRD;
class RendererSceneRenderRD;
class RenderGeometryInstance;

class ParticlesRuntimeTestFixture;
class ParticlesHeightfieldClearTestFixture;
class ParticlesExternalGuardTestFixture;
#ifdef TESTS_ENABLED
class TestNativeHeightRangeAccess;
#endif

namespace RendererRD {

class SortEffects;
class HeightCaptureCheckedSink;
class ParticlesExternalGuard;
class ParticlesExternalGuardIndexed144;
class ParticlesMeshLightSortRD;
class ParticlesDecalBridgeRD;
class ParticlesCollisionSceneRD;
#ifdef TESTS_ENABLED
class ExternalLinkedOwnerTest;
#endif
class ExternalOutputOwner;
struct ExternalOutputConfig;
class ExternalPipelinePreparation;
class ExternalSurfaceSelection;
class ExternalPacketBinding;
class ExternalPacketViewLease;
enum class ExternalPacketPass : uint8_t;
struct ExternalPacketPipelineRequest;

class ParticlesStorage : public RendererParticlesStorage {
	friend class HeightCaptureCheckedSink;

private:
	class HeightFrameResources;
	class HeightFrame;
	// Retains only the exact existing Current; caller owns phase/sample admission.
	Error _scene_height_current_acquire(RID, const RenderingDevice *, uint32_t, Ref<HeightFrame> &) const;
#if defined(TESTS_ENABLED) && defined(MODULE_PARTICLES_RUNTIME_TESTS_ENABLED)
	friend class ::ParticlesRuntimeTestFixture;
	friend class ::ParticlesHeightfieldClearTestFixture;
	friend class ::ParticlesExternalGuardTestFixture;
#endif
#ifdef TESTS_ENABLED
	friend class ExternalLinkedOwnerTest;
	friend class ::TestNativeHeightRangeAccess;
	// Private CPU component construction: normal fields and RID_Owner only.
	explicit ParticlesStorage(ExternalLinkedOwnerTest *);
	bool external_output_component_test = false;
	friend class TestParticlesTrailAccess;
	friend class TestParticlesReadbackAccess;
	friend class TestParticlesProcessRetryAccess;
	friend class TestParticleP0OwnerAccess;
#endif
	friend class ::GDExtensionDeviceExit::Registry;
	friend class ::RenderingDevice;
	// Fixed original Core -> native owner service. Core re-resolves its finite
	// row after return; no owner/wrapper pointer is persisted in the Core arena.
	static Error _production_output_generation_ready(RID, uint64_t, const GDExtensionDeviceExit::ProductionOutputPin &, RenderingDevice &, GDExtensionProductionRequestRefV1, uint32_t &, uint32_t &);
	static bool _production_output_owner_matches(GDExtensionDeviceExit::ProductionOutputOwnerKind, RID, uint64_t, uint32_t, uint64_t, const GDExtensionDeviceExit::ProductionOutputPin &, RenderingDevice &, GDExtensionProductionRequestRefV1);
	static Error _production_output_service(GDExtensionDeviceExit::ProductionOutputOwnerKind p_kind, RID p_particles, uint64_t p_generation, uint32_t p_slot, uint64_t p_lease_serial, GDExtensionDeviceExit::ProductionOutputPin &p_pin, const GDExtensionProductionServiceBudgetV1 &p_budget, GDExtensionDeviceExit::ProductionServiceUsage &r_usage);
	static Error _external_typed_context(GDExtensionProductionPhysicalContextRefV1, GDExtensionProductionRequestRefV1, bool);
	// Value-only projection made while the original Registry/RD call is held.
	// It retains no authority, view, Host pointer, witness or new native owner.
	struct ExternalGuardHistorySnapshot {
		uint64_t request_serial = 0, lease_serial = 0;
		RenderingDevice::ProductionOutputUniformSource predecessor_read;
		GDExtensionProductionHostTransformV1 current_host = {};
		Transform3D previous_host;
		ParticlesExternalGuard::GeometryProofHeader proof;
		Vector<ParticlesExternalGuard::SurfaceProof> surfaces;
	};
	Error _external_guard_copy_history_locked(const GDExtensionDeviceExit::ProductionOutputHistoryBorrow &, const RD::ProductionOutputUniformSource &, RID, uint32_t, ExternalGuardHistorySnapshot &);
	uint64_t next_external_generation = 1;
	static bool _external_decode_create(const GDExtensionOutputCreateInputV1 &, ExternalOutputConfig &, uint32_t &, GDExtensionOutputCreateResultV1 &);
	void _external_create_typed(GDExtensionProductionPhysicalContextRefV1, GDExtensionProductionRequestRefV1, const GDExtensionOutputCreateInputV1 &, uint32_t, uint32_t, uint32_t, uint32_t, GDExtensionOutputCreateResultV1 &);
	Error _external_instance_preparation_error() const;
	Error _external_indexed144_preparation_error() const;
	Error _external_metadata_requirements(const ExternalOutputConfig &, const GDExtensionOutputMetadataLimitsV1 &, GDExtensionOutputMetadataRequirementsV1 &) const;
	void _external_create_received(GDExtensionProductionPhysicalContextRefV1, GDExtensionProductionRequestRefV1, const ExternalOutputConfig &, GDExtensionDeviceExit::ProductionOutputMetadataLease &, uint32_t, uint32_t, uint32_t, GDExtensionOutputCreateResultV1 &, bool p_generation_selection = false);
	GDExtensionOutputStatusV1 _external_seal_body(RID, const uint8_t *, const GDExtensionOutputCommonInputV1 &, const uint8_t *);
	Error _external_cancel_body(RID, const uint8_t *);
	Error _external_withdraw_body(RID, uint64_t);
	struct FastRefreshViewFilter {
		uint32_t mode = GDEXTENSION_FAST_REFRESH_VIEW_SELECT_LEGACY_ANY;
		uint32_t view_index = 0;
		uint64_t view_id = 0;
		uint64_t viewport_rid = 0;
	};
	static uint32_t particles_external_select_fast_refresh_slot(const ExternalOutputOwner &p_owner, const FastRefreshViewFilter &p_filter);
	uint32_t fast_refresh_batch_gen_counter = 0;
	uint32_t _next_fast_refresh_batch_gen();
	Error _particles_external_prepare_fast_refresh_slot(
			RenderingDevice *p_rd,
			uint64_t p_particles_rid,
			const FastRefreshViewFilter &p_filter,
			bool p_has_host_affine,
			const float p_current_host_affine[12],
			const float p_previous_host_affine[12],
			bool p_batch_mode,
			GDExtensionFastRefreshTargetsV1 &r_out_targets,
			uint32_t p_batch_gen = 0,
			bool p_skip_deferred_flush = false,
			RID *r_last_presented_viewport = nullptr);
	static ParticlesStorage *singleton;

	/* EFFECTS */
	SortEffects *sort_effects = nullptr;
	ParticlesExternalGuard *external_guard = nullptr;
	mutable Error external_guard_preparation_error = ERR_UNCONFIGURED;
	uint64_t external_guard_warmup_task_id = 0;
	uint64_t external_guard_validate_prewarm_task_id = 0;
	ParticlesExternalGuardIndexed144 *external_guard_indexed144 = nullptr;
	mutable Error external_guard_indexed144_preparation_error = ERR_UNCONFIGURED;
	uint64_t external_guard_indexed144_warmup_task_id = 0;
	uint64_t external_guard_indexed144_validate_prewarm_task_id = 0;
	ParticlesMeshLightSortRD *mesh_light_sort_rd = nullptr;
	ParticlesCollisionSceneRD *collision_scene_rd = nullptr;
	RID external_aux_zero_sentinel_buffer;
	std::atomic<uint32_t> active_external_output_count{ 0 };

	/* PARTICLES */

	enum {
		BASE_UNIFORM_SET,
		MATERIAL_UNIFORM_SET,
		COLLISION_TEXTURTES_UNIFORM_SET,
	};

	const int SAMPLERS_BINDING_FIRST_INDEX = 3;

	struct ParticleData {
		float xform[16];
		float velocity[3];
		uint32_t active;
		float color[4];
		float custom[4];
	};

	struct ParticlesFrameParams {
		enum {
			MAX_ATTRACTORS = 32,
			MAX_COLLIDERS = 32,
			MAX_3D_TEXTURES = 7
		};

		enum AttractorType {
			ATTRACTOR_TYPE_SPHERE,
			ATTRACTOR_TYPE_BOX,
			ATTRACTOR_TYPE_VECTOR_FIELD,
		};

		struct Attractor {
			float transform[16];
			float extents[3]; //exents or radius
			uint32_t type;

			uint32_t texture_index; //texture index for vector field
			float strength;
			float attenuation;
			float directionality;
		};

		enum CollisionType {
			COLLISION_TYPE_SPHERE,
			COLLISION_TYPE_BOX,
			COLLISION_TYPE_SDF,
			COLLISION_TYPE_HEIGHT_FIELD,
			COLLISION_TYPE_2D_SDF,

		};

		struct Collider {
			float transform[16];
			float extents[3]; //exents or radius
			uint32_t type;

			uint32_t texture_index; //texture index for vector field
			float scale;
			uint32_t pad[2];
		};

		uint32_t emitting;
		float system_phase;
		float prev_system_phase;
		uint32_t cycle;

		float explosiveness;
		float randomness;
		float time;
		float delta;

		uint32_t frame;
		float amount_ratio;
		uint32_t pad1;
		uint32_t pad2;

		uint32_t random_seed;
		uint32_t attractor_count;
		uint32_t collider_count;
		float particle_size;

		float emission_transform[16];

		float emitter_velocity[3];
		float interp_to_end;

		Attractor attractors[MAX_ATTRACTORS];
		Collider colliders[MAX_COLLIDERS];
	};

	struct ParticleEmissionBuffer {
		struct Data {
			float xform[16];
			float velocity[3];
			uint32_t flags;
			float color[4];
			float custom[4];
		};

		int32_t particle_count;
		int32_t particle_max;
		uint32_t pad1;
		uint32_t pad2;
		Data data[1]; //its 2020 and empty arrays are still non standard in C++
	};

	struct Particles {
		// Immutable after creation; the original particle RID remains the owner.
		// A non-null pointer must never enter native simulation or amount paths.
		ExternalOutputOwner *external = nullptr;
		RSE::ParticlesMode mode = RSE::PARTICLES_MODE_3D;
		bool inactive = true;
		double inactive_time = 0.0;
		bool emitting = false;
		bool one_shot = false;
		int amount = 0;
		double lifetime = 1.0;
		double pre_process_time = 0.0;
		real_t request_process_time = 0.0;
		real_t request_process_time_residual = 0.0;
		real_t explosiveness = 0.0;
		real_t randomness = 0.0;
		bool restart_request = false;
		AABB custom_aabb = AABB(Vector3(-4, -4, -4), Vector3(8, 8, 8));
		bool use_local_coords = false;
		bool has_collision_cache = false;

		bool has_sdf_collision = false;
		Transform2D sdf_collision_transform;
		Rect2 sdf_collision_to_screen;
		RID sdf_collision_texture;

		RID process_material;
		uint32_t frame_counter = 0;

		RSE::ParticlesTransformAlign transform_align = RSE::PARTICLES_TRANSFORM_ALIGN_DISABLED;
		RSE::ParticlesTransformAlignCustomSrc transform_align_src = RSE::PARTICLES_ALIGN_CHANNEL_FILTER_X;
		RSE::ParticlesTransformAlignAxis transform_align_axis = RSE::ParticlesTransformAlignAxis::PARTICLES_ALIGN_AXIS_Y;

		RSE::ParticlesDrawOrder draw_order = RSE::PARTICLES_DRAW_ORDER_INDEX;

		Vector<RID> draw_passes;
		Vector<Transform3D> trail_bind_poses;
		bool trail_bind_poses_dirty = false;
		RID trail_bind_pose_buffer;
		RID trail_bind_pose_uniform_set;
#ifdef TESTS_ENABLED
		bool test_reject_trail_allocation_once = false;
		uint32_t test_trail_uniform_attempts = 0;
#endif

		RID particle_buffer;
		RID particle_instance_buffer;
		RID frame_params_buffer;

		uint32_t userdata_count = 0;

		RID particles_material_uniform_set;
		RID particles_copy_uniform_set;
		RID particles_transforms_buffer_uniform_set;
		RID collision_textures_uniform_set;

		RID collision_3d_textures[ParticlesFrameParams::MAX_3D_TEXTURES];
		uint32_t collision_3d_textures_used = 0;
		RID collision_heightmap_texture;

		RID particles_sort_buffer;
		RID particles_sort_uniform_set;

		bool dirty = false;
		bool retry_pending = false;
		Error process_error = OK; // A managed native prefix failure cannot be replayed.
		bool frame_delta_committed = false;
		uint32_t frame_delta_committed_frame = UINT32_MAX;
		real_t pre_process_time_remaining = 0.0;
		bool pre_process_pending = false;
		SelfList<Particles> update_list;

		RID sub_emitter;

		double phase = 0.0;
		double prev_phase = 0.0;
		uint64_t prev_ticks = 0;
		uint32_t random_seed = 0;

		uint32_t cycle_number = 0;

		double speed_scale = 1.0;

		int fixed_fps = 30;
		bool interpolate = true;
		bool fractional_delta = false;
		double frame_remainder = 0;
		real_t collision_base_size = 0.01;

		uint32_t instance_motion_vectors_current_offset = 0;
		uint32_t instance_motion_vectors_previous_offset = 0;
		uint64_t instance_motion_vectors_last_change = -1;
		bool instance_motion_vectors_enabled = false;

		bool clear = true;

		bool force_sub_emit = false;

		Transform3D emission_transform;
		Vector3 emitter_velocity;
		float interp_to_end = 0.0;
		float amount_ratio = 1.0;

		Vector<uint8_t> emission_buffer_data;

		ParticleEmissionBuffer *emission_buffer = nullptr;
		RID emission_storage_buffer;

		RID unused_emission_storage_buffer;
		RID unused_trail_storage_buffer;

		HashSet<RID> collisions;

		Dependency dependency;

		double trail_lifetime = 0.3;
		bool trails_enabled = false;
		LocalVector<ParticlesFrameParams> frame_history;
		LocalVector<ParticlesFrameParams> trail_params;
		double trail_params_speed_scale = 1.0;

		Particles() :
				update_list(this) {
			random_seed = Math::rand();
		}
	};

	static void _particles_commit_process_state(Particles *p_particles, Particles *p_sub_emitter, bool p_sub_emitter_was_emitting, bool p_success);
	static void _particles_restore_process_history(Particles *p_particles, const ParticlesFrameParams &p_previous_first, const ParticlesFrameParams &p_previous_last, double p_previous_trail_speed_scale);
	static bool _particles_get_total_amount(const Particles *p_particles, uint32_t &r_total_amount);
	static bool _particles_amount_is_valid(int p_amount);
	static bool _particles_lifetime_is_valid(double p_lifetime);
	static bool _particles_trail_lifetime_is_valid(double p_lifetime);
	static bool _particles_process_time_is_valid(double p_time);
	static bool _particles_fixed_fps_is_valid(int p_fps);
	static bool _particles_speed_scale_is_valid(double p_scale);
	static bool _particles_ratio_is_valid(double p_ratio);
	static bool _particles_collision_base_size_is_valid(real_t p_size);
	static bool _particles_get_buffer_size(uint64_t p_count, uint64_t p_element_size, uint64_t p_header_size, uint32_t &r_size);
	bool _particles_process(Particles *p_particles, double p_delta);
	static bool _particles_get_data_size(const Particles *p_particles, uint64_t &r_size);
	void _particles_allocate_emission_buffer(Particles *particles);
	void _particles_ensure_unused_emission_buffer(Particles *particles);
	static bool _particles_ensure_unused_trail_buffer(Particles *particles);
	static bool _particles_ensure_trail_uniform(Particles *particles, RID p_shader);
	void _particles_free_data(Particles *particles);
	void _particles_update_buffers(Particles *particles);

	struct ParticlesShader {
		struct PushConstant {
			float lifetime;
			uint32_t clear;
			uint32_t total_particles;
			uint32_t trail_size;

			uint32_t use_fractional_delta;
			uint32_t sub_emitter_mode;
			uint32_t can_emit;
			uint32_t trail_pass;
			uint32_t invocation_offset;
		};

		ParticlesShaderRD shader;
		ShaderCompiler compiler;

		RID default_shader;
		RID default_material;
		RID default_shader_rd;

		RID base_uniform_set;

		struct CopyPushConstant {
			float sort_direction[3];
			uint32_t total_particles;

			uint32_t trail_size;
			uint32_t trail_total;
			float frame_delta;
			float frame_remainder;

			float align_up[3];
			uint32_t align_mode;

			uint32_t lifetime_split;
			uint32_t lifetime_reverse;
			uint32_t motion_vectors_current_offset;
			struct {
				uint32_t order_by_lifetime : 1;
				uint32_t copy_mode_2d : 1;
			};

			float inv_emission_transform[12];

			uint32_t align_src;
			uint32_t align_axis;
			uint32_t invocation_offset;
			uint32_t pad2;
		};

		enum {
			MAX_USERDATAS = 6
		};
		enum {
			COPY_MODE_FILL_INSTANCES,
			COPY_MODE_FILL_SORT_BUFFER,
			COPY_MODE_FILL_INSTANCES_WITH_SORT_BUFFER,
			COPY_MODE_MAX,
		};

		ParticlesCopyShaderRD copy_shader;
		RID copy_shader_version;
		PipelineDeferredRD copy_pipelines[MAX_USERDATAS + 1][COPY_MODE_MAX];
		bool native_shaders_initialized = false;

		LocalVector<float> pose_update_buffer;

	} particles_shader;

	void _ensure_native_particles_shaders();

	SelfList<Particles>::List particle_update_list;

	mutable RID_Owner<Particles, true> particles_owner;

	/* Particle Shader */

	struct ParticlesShaderData : public MaterialStorage::ShaderData {
		bool valid = false;
		RID version;
		bool uses_collision = false;

		Vector<ShaderCompiler::GeneratedCode::Texture> texture_uniforms;

		Vector<uint32_t> ubo_offsets;
		uint32_t ubo_size = 0;

		String code;

		PipelineDeferredRD pipeline;

		bool uses_time = false;

		bool userdatas_used[ParticlesShader::MAX_USERDATAS] = {};
		uint32_t userdata_count = 0;

		virtual void set_code(const String &p_Code);
		virtual bool is_animated() const;
		virtual bool casts_shadows() const;
		virtual RenderingServerTypes::ShaderNativeSourceCode get_native_source_code() const;
		virtual Pair<ShaderRD *, RID> get_native_shader_and_version() const;

		ParticlesShaderData() {}
		virtual ~ParticlesShaderData();
	};

	MaterialStorage::ShaderData *_create_particles_shader_func();
	static MaterialStorage::ShaderData *_create_particles_shader_funcs() {
		return ParticlesStorage::get_singleton()->_create_particles_shader_func();
	}

	struct ParticleProcessMaterialData : public MaterialStorage::MaterialData {
		ParticlesShaderData *shader_data = nullptr;
		RID uniform_set;

		virtual void set_render_priority(int p_priority) {}
		virtual void set_next_pass(RID p_pass) {}
		virtual bool update_parameters(const HashMap<StringName, Variant> &p_parameters, bool p_uniform_dirty, bool p_textures_dirty);
		virtual ~ParticleProcessMaterialData();
	};

	MaterialStorage::MaterialData *_create_particles_material_func(ParticlesShaderData *p_shader);
	static MaterialStorage::MaterialData *_create_particles_material_funcs(MaterialStorage::ShaderData *p_shader) {
		return ParticlesStorage::get_singleton()->_create_particles_material_func(static_cast<ParticlesShaderData *>(p_shader));
	}

	/* Particles Collision */

	struct ParticlesCollision {
		RSE::ParticlesCollisionType type = RSE::PARTICLES_COLLISION_TYPE_SPHERE_ATTRACT;
		uint64_t scene_shape_revision = 1;
		uint32_t cull_mask = 0xFFFFFFFF;
		float radius = 1.0;
		Vector3 extents = Vector3(1, 1, 1);
		float attractor_strength = 1.0;
		float attractor_attenuation = 1.0;
		float attractor_directionality = 0.0;
		RID field_texture;
		uint32_t heightfield_mask = (1 << 20) - 1;
		HashSet<RID> instances;

		RSE::ParticlesCollisionHeightfieldResolution heightfield_resolution = RSE::PARTICLES_COLLISION_HEIGHTFIELD_RESOLUTION_1024;

		Dependency dependency;
	};

	struct ParticlesCollisionInstance {
		RID collision;
		Transform3D transform;
		uint64_t scene_source_key = 0;
		bool active = false;
		RID heightfield_texture;
		RID heightfield_fb;
		Size2i heightfield_fb_size;
		// Only the original Registry phase receiver installs pending_frame.
		// Presence of either typed frame selects the managed owner path.
		bool scene_managed = false;
		// One prepared target from its original charged C allocation. The
		// original SceneCull source pass consumes it, before the G read phase.
		GDExtensionQualificationBridgeRefV1 staged_height_bridge = {};
		GDExtensionStorageSceneDepthRefV1 staged_height_facet = {};
		Ref<HeightFrameResources> staged_height_resources;
		uint32_t staged_height_native_capacity = 0, staged_height_transfer_capacity = 0;
		uint64_t next_scene_content_ordinal = 1;
		Ref<HeightFrame> pending_frame;
		Ref<HeightFrame> current_frame;
	};
	static void _heightfield_before_modify(void *p_instance);
	void _heightfield_free_instance_target(ParticlesCollisionInstance *p_instance);
	void _heightfield_invalidate_base_instances(RID p_collision);
	uint64_t next_scene_source_key = 1;

	mutable RID_Owner<ParticlesCollision, true> particles_collision_owner;

	mutable RID_Owner<ParticlesCollisionInstance> particles_collision_instance_owner;

	struct DeferredFastRefreshGuardSet {
		RenderingDevice *rd = nullptr;
		const ExternalOutputOwner *owner = nullptr;
		uint32_t slot_index = UINT32_MAX;
		RID uniform_set;
		uint64_t retire_frame = 0;
	};
	LocalVector<DeferredFastRefreshGuardSet> deferred_fast_refresh_guard_sets;
	const char *last_external_prep_fail_site = nullptr;

public:
	void defer_fast_refresh_guard_set(RenderingDevice *p_rd, const ExternalOutputOwner *p_owner, uint32_t p_slot_index, RID p_set);
	void flush_deferred_fast_refresh_guard_sets(RenderingDevice *p_rd = nullptr, const ExternalOutputOwner *p_owner_filter = nullptr, uint32_t p_slot_filter = UINT32_MAX, bool p_force_all = false);
	static ParticlesStorage *get_singleton();
	// True means the original managed path handled this source, not capture success.
	bool particles_collision_capture_scene_candidate(RendererSceneRenderRD &p_renderer, RID p_instance, const PagedArray<RenderGeometryInstance *> &p_geometry);

	ParticlesStorage();
	virtual ~ParticlesStorage();

	// Engine-owned preparation only; this issues no producer capability.
	const ParticlesExternalGuard *get_external_guard() const { return external_guard; }
	Error get_external_guard_preparation_error() const { return external_guard_preparation_error; }
	bool is_external_guard_prepared() const;
	const ParticlesExternalGuardIndexed144 *get_external_guard_indexed144() const { return external_guard_indexed144; }
	Error get_external_guard_indexed144_preparation_error() const { return external_guard_indexed144_preparation_error; }
	bool is_external_guard_indexed144_prepared() const;
	bool has_active_external_outputs() const { return active_external_output_count.load(std::memory_order_acquire) != 0u; }
	ParticlesMeshLightSortRD *get_mesh_light_sort_rd() { return mesh_light_sort_rd; }
	const ParticlesMeshLightSortRD *get_mesh_light_sort_rd() const { return mesh_light_sort_rd; }
	ParticlesDecalBridgeRD *get_decal_bridge_rd();
	const ParticlesDecalBridgeRD *get_decal_bridge_rd() const;
	ParticlesDecalBridgeRD *peek_decal_bridge_rd();
	void reregister_fallback_external_slot_if_live(RID p_particles, const ExternalOutputOwner &p_owner);
	ParticlesCollisionSceneRD *get_collision_scene_rd() { return collision_scene_rd; }
	const ParticlesCollisionSceneRD *get_collision_scene_rd() const { return collision_scene_rd; }
	RID get_external_aux_zero_sentinel_buffer() const { return external_aux_zero_sentinel_buffer; }
	const char *get_last_external_prepare_fail_site() const { return last_external_prep_fail_site; }

	bool free(RID p_rid);

	/* PARTICLES */

	bool owns_particles(RID p_rid) { return particles_owner.owns(p_rid); }

	virtual RID particles_allocate() override;
	virtual void particles_initialize(RID p_rid) override;

	// Synchronous typed bodies only. Registration/Host anchor is not supplied here.
	Error _external_transforms_prepare_owned_prefix(ExternalPipelinePreparation &);
	Error _external_storage_prepare_owned_prefix(GDExtensionProductionPhysicalContextRefV1, RID, uint32_t);
	static Error _external_guard_copy_host_inverse(const GDExtensionProductionHostTransformV1 &, const PackedByteArray &, const Transform3D &, ParticlesExternalGuard::GeometryProofHeader &);
	Error _external_guard_prepare_owned_prefix(GDExtensionProductionPhysicalContextRefV1, RID, uint32_t, const Vector<RD::ProductionOutputUniformSource> &, const uint64_t *, const uint32_t *, const GDExtensionProductionHostTransformV1 &, const ExternalGuardHistorySnapshot *, uint32_t, uint32_t, ParticlesExternalGuard::LayoutPlan &);
	Error _external_guard_prepare_owned_prefix_indexed144(GDExtensionProductionPhysicalContextRefV1, RID, uint32_t, const Vector<RD::ProductionOutputUniformSource> &, const uint64_t *, const uint32_t *, const GDExtensionProductionHostTransformV1 &, const ExternalGuardHistorySnapshot *, uint32_t, uint32_t, ParticlesExternalGuardIndexed144::LayoutPlan &);
	// The assigned row stays closed until the original owned reservation succeeds.
	Error _external_pipeline_prepare_owned_prefix(GDExtensionProductionPhysicalContextRefV1, RID, uint32_t, uint32_t, ExternalPipelinePreparation &, uint32_t p_max_resources);
	Error _external_preparation_bank_reserve_owned_prefix(GDExtensionProductionPhysicalContextRefV1, RID, uint32_t, uint32_t p_max_resources);
	Error _external_pipeline_reserve_owned_prefix(GDExtensionProductionPhysicalContextRefV1, RID, uint32_t, uint32_t, ExternalPipelinePreparation &, uint32_t p_max_resources);
	using ExternalPreparationBody = Error (*)(void *, const ExternalSurfaceSelection &, ExternalPipelinePreparation &);
	enum class ExternalDrawPreparation { PREPARE_FOR_DRAW,
		PREPARED_ONLY };
	using ExternalPipelinePrepareForView = Error (*)(void *, const ExternalSurfaceSelection &, const ExternalPacketViewLease &, const ExternalPacketPipelineRequest &, const ExternalPipelinePreparation *&);
	using ExternalPushPrepareForBinding = Error (*)(void *, const ExternalPacketBinding &, const void *&, uint32_t &);
	Error particles_external_prepare_pipeline(const ExternalSurfaceSelection &, const ExternalPacketViewLease &, const ExternalPacketPipelineRequest &, ExternalPreparationBody, void *, const ExternalPipelinePreparation *&, bool p_pre_list = false);
	static Error _production_output_preparation_prepare_finish_row(ExternalPipelinePreparation &);
	static Error _production_output_preparation_finish_locked(GDExtensionDeviceExit::ProductionOutputPreparationScope &, RenderingDevice &, GDExtensionDeviceExit::ProductionRequest &);
	static Error _production_output_preparation_finish_row_locked(ExternalPipelinePreparation &, RenderingDevice &, GDExtensionDeviceExit::ProductionRequest &, uint64_t);
	static bool _production_output_preparation_matches(RID, uint64_t, uint32_t, uint64_t, uint32_t, uint64_t, const GDExtensionDeviceExit::ProductionOutputPin &, RenderingDevice &, RID *&, ExternalPipelinePreparation *&, const GDExtensionDeviceExit::ProductionOutputPreparationScope * = nullptr, bool p_cleanup = false, uint32_t p_preparation_index = UINT32_MAX);
	void particles_external_create_typed(GDExtensionProductionPhysicalContextRefV1, GDExtensionProductionRequestRefV1, const GDExtensionOutputCreateInputV1 &, GDExtensionOutputCreateResultV1 &);
	void particles_external_metadata_query(const GDExtensionOutputMetadataQueryInputV1 &, GDExtensionOutputMetadataQueryResultV1 &);
	void particles_external_create_typed_v3(GDExtensionProductionPhysicalContextRefV1, GDExtensionProductionRequestRefV1, const GDExtensionOutputCreateInputV3 &, GDExtensionOutputCreateResultV1 &);
	void particles_external_create_typed_v2(GDExtensionProductionPhysicalContextRefV1, GDExtensionProductionRequestRefV1, const GDExtensionOutputCreateInputV1 &, uint32_t, GDExtensionOutputCreateResultV1 &);
	static uint64_t particles_external_scene_metadata_bytes();
	void particles_external_seal_typed(GDExtensionProductionPhysicalContextRefV1, GDExtensionProductionRequestRefV1, const GDExtensionOutputSealInputV1 &, GDExtensionOutputSealResultV1 &);
	GDExtensionOutputStatusV1 particles_external_cancel_typed(GDExtensionProductionPhysicalContextRefV1, GDExtensionProductionRequestRefV1, const GDExtensionOutputCancelInputV1 &);
	GDExtensionOutputStatusV1 particles_external_withdraw_typed(GDExtensionProductionPhysicalContextRefV1, GDExtensionProductionRequestRefV1, const GDExtensionOutputGenerationInputV1 &);
	virtual Dictionary particles_external_create(const Dictionary &p_config) override;
	virtual Dictionary particles_external_acquire(RID p_particles, const Dictionary &p_request) override;
	virtual Dictionary particles_external_seal(RID p_particles, const PackedByteArray &p_lease_token, const Dictionary &p_seal) override;
	virtual Error particles_external_cancel(RID p_particles, const PackedByteArray &p_lease_token) override;
	virtual Error particles_external_withdraw(RID p_particles, const PackedByteArray &p_generation) override;
	virtual Dictionary particles_external_poll(RID p_particles, const PackedByteArray &p_generation) override;
	bool particles_is_external(RID p_particles) const override;
	bool particles_is_external_scene_only(RID p_particles) const override;
	// Validates the original immutable output owner; no tag grants custody.
	Error particles_external_validate_scene_generation(RID p_particles, uint64_t p_generation, const RenderingDevice *p_device) const;
	Error particles_scene_validate_receiver(RID p_particles, uint64_t p_generation, const RenderingDevice *p_device) const;
	// Core-only native cache/read providers. No ClassDB method or record grant.
	struct ExternalSceneMaterialFacts {
		bool casts_shadows = false;
		bool animated = false;
	};
	using ExternalSceneMaterialVisit = void (*)(void *, RID, RID);
	// RT source observation only; callback updates the caller's existing native
	// dependency/uniform directory. No surface cell, holder or draw grant.
	Error particles_external_scene_material_facts(RID p_particles, ExternalSceneMaterialFacts &r_facts, ExternalSceneMaterialVisit p_visit, void *p_context) const;
	void particles_external_query_owner_framebuffer_reads(RID p_particles, bool &r_uses_screen_texture, bool &r_uses_depth_texture) const;
	uint32_t particles_external_surface_count(RID p_particles) const;
	Error particles_external_surface_acquire(RID p_particles, uint32_t p_ordinal, ExternalSurfaceSelection &r_selection);
	Error particles_external_generated_surfaces_for_view(RID p_particles, const ::RenderDataRD &, uint32_t &r_slot, uint32_t &r_count, bool p_allow_adopted_replay = false, bool p_defer_transparent_replay = false) const;
	Error particles_external_slot_surface_acquire(RID p_particles, uint32_t p_slot, uint32_t p_ordinal, ExternalSurfaceSelection &r_selection);
	Error particles_external_surface_release(ExternalSurfaceSelection &p_selection);
	Error particles_external_view_acquire(const ExternalSurfaceSelection &p_selection, const ::RenderDataRD *p_render_data, ExternalPacketViewLease &r_view);
	// Cold renderer shader preparation, before opening the paid preparation row.
	bool particles_external_view_can_prepare_shader(const ExternalPacketViewLease &p_view) const;
	Error particles_external_resolve(const ExternalPacketViewLease &p_view, const ExternalPacketPipelineRequest &p_pipeline, RD::DrawListID p_list, ExternalPacketBinding &r_binding);
	Error particles_external_draw(const ExternalSurfaceSelection &p_surface, const ::RenderDataRD *p_render_data, RD::DrawListID p_list, const ExternalPacketPipelineRequest &p_pipeline, ExternalPipelinePrepareForView p_prepare, void *p_renderer, ExternalPushPrepareForBinding p_prepare_push, void *p_push_context, ExternalDrawPreparation p_preparation = ExternalDrawPreparation::PREPARE_FOR_DRAW);
	Error particles_external_end_draw_list();
	static bool fast_refresh_invert_affine_f32(const float p_affine[12], float r_inverse[12]);
	static void fast_refresh_encode_light64_guard_status(uint64_t p_present_seq, uint32_t r_words[8]);
	static constexpr bool fast_refresh_item_needs_validate(bool p_skip_validate, uint32_t p_capacity, uint32_t p_multi_mesh_count) {
		return (!p_skip_validate || p_multi_mesh_count != 0u) && p_capacity > 0u;
	}
	int32_t particles_external_begin_fast_refresh_v1(const GDExtensionFastRefreshBeginInputV1 *p_input, GDExtensionFastRefreshTargetsV1 *p_out_targets);
	int32_t particles_external_begin_fast_refresh_v2(const GDExtensionFastRefreshBeginInputV2 *p_input, GDExtensionFastRefreshTargetsV1 *p_out_targets);
	int32_t particles_external_end_fast_refresh_v1(const GDExtensionFastRefreshEndInputV1 *p_input);
	int32_t particles_external_release_fast_refresh_v1(uint64_t p_particles_rid, uint32_t p_slot_index);
	int32_t particles_external_begin_fast_refresh_batch_v1(uint32_t p_count, const GDExtensionFastRefreshBeginInputV1 *p_inputs, GDExtensionFastRefreshTargetsV1 *p_out_targets);
	int32_t particles_external_begin_fast_refresh_batch_v2(uint32_t p_count, const GDExtensionFastRefreshBeginInputV2 *p_inputs, GDExtensionFastRefreshTargetsV1 *p_out_targets);
	int32_t particles_external_end_fast_refresh_batch_v1(uint32_t p_count, const GDExtensionFastRefreshEndInputV1 *p_inputs, uint32_t p_flags, int32_t *p_out_errors);
	int32_t particles_external_fast_refresh_execute_batch_v1(const AngeFastRefreshExecuteBatchInputV1 *p_input, AngeFastRefreshExecuteItemResultV1 *p_out_results);
#ifdef TESTS_ENABLED
	struct Gap30MultiViewTestFixture {
		struct SlotSpec {
			uint32_t view_index = 0;
			uint32_t inflight_index = 0;
			uint64_t view_id = 0;
			uint64_t viewport_rid = 0;
			uint64_t present_seq = 1;
			uint64_t lease_serial = 1;
			bool adopted = true;
			uint64_t current_records_rid = 0;
			uint64_t output_meta_rid = 0;
			uint64_t guard_status_rid = 0;
			uint64_t protected_commands_rid = 0;
		};
		ParticlesStorage *storage = nullptr;
		ExternalOutputOwner *owner = nullptr;
		RenderingDevice *rd = nullptr;
		RID particles_rid;
		LocalVector<ExternalOutputStorage *> slot_storages;
		LocalVector<uint32_t> installed_slots;
		GDExtensionDeviceExit::ProductionOutputPin *caller_pins = nullptr;
		Gap30MultiViewTestFixture() = default;
		Gap30MultiViewTestFixture(const Gap30MultiViewTestFixture &) = delete;
		Gap30MultiViewTestFixture &operator=(const Gap30MultiViewTestFixture &) = delete;
		Error create(RenderingDevice &p_rd, uint32_t p_max_views, uint32_t p_max_inflight, const SlotSpec *p_slots, uint32_t p_slot_count, GDExtensionDeviceExit::ProductionOutputPin *p_pins);
		void set_view_closed(uint32_t p_view_index, bool p_closed);
		void set_view_occupied(uint32_t p_view_index, bool p_occupied);
		void destroy();
		~Gap30MultiViewTestFixture();
	};
#endif

	virtual void particles_free(RID p_rid) override;

	virtual void particles_set_mode(RID p_particles, RSE::ParticlesMode p_mode) override;
	virtual void particles_set_emitting(RID p_particles, bool p_emitting) override;
	virtual void particles_set_amount(RID p_particles, int p_amount) override;
	virtual void particles_set_amount_ratio(RID p_particles, float p_amount_ratio) override;
	virtual void particles_set_lifetime(RID p_particles, double p_lifetime) override;
	virtual void particles_set_one_shot(RID p_particles, bool p_one_shot) override;
	virtual void particles_set_pre_process_time(RID p_particles, double p_time) override;
	virtual void particles_request_process_time(RID p_particles, real_t p_request_process_time, real_t p_request_process_time_residual) override;
	virtual void particles_set_explosiveness_ratio(RID p_particles, real_t p_ratio) override;
	virtual void particles_set_randomness_ratio(RID p_particles, real_t p_ratio) override;
	virtual void particles_set_custom_aabb(RID p_particles, const AABB &p_aabb) override;
	virtual void particles_set_speed_scale(RID p_particles, double p_scale) override;
	virtual void particles_set_use_local_coordinates(RID p_particles, bool p_enable) override;
	virtual void particles_set_process_material(RID p_particles, RID p_material) override;
	virtual RID particles_get_process_material(RID p_particles) const override;

	virtual void particles_set_fixed_fps(RID p_particles, int p_fps) override;
	virtual void particles_set_interpolate(RID p_particles, bool p_enable) override;
	virtual void particles_set_fractional_delta(RID p_particles, bool p_enable) override;
	virtual void particles_set_collision_base_size(RID p_particles, real_t p_size) override;

	virtual void particles_set_transform_align(RID p_particles, RSE::ParticlesTransformAlign p_transform_align) override;
	virtual void particles_set_transform_align_channel_filter(RID p_particles, RSE::ParticlesTransformAlignCustomSrc p_transform_align_channel_filter) override;
	virtual void particles_set_transform_align_axis(RID p_particles, RSE::ParticlesTransformAlignAxis p_rotation_axis) override;

	virtual void particles_set_seed(RID p_particles, uint32_t p_seed) override;

	virtual void particles_set_trails(RID p_particles, bool p_enable, double p_length) override;
	virtual void particles_set_trail_bind_poses(RID p_particles, const Vector<Transform3D> &p_bind_poses) override;

	virtual void particles_restart(RID p_particles) override;
	virtual void particles_emit(RID p_particles, const Transform3D &p_transform, const Vector3 &p_velocity, const Color &p_color, const Color &p_custom, uint32_t p_emit_flags) override;

	virtual void particles_set_subemitter(RID p_particles, RID p_subemitter_particles) override;

	virtual void particles_set_draw_order(RID p_particles, RSE::ParticlesDrawOrder p_order) override;

	virtual void particles_set_draw_passes(RID p_particles, int p_count) override;
	virtual void particles_set_draw_pass_mesh(RID p_particles, int p_pass, RID p_mesh) override;

	virtual void particles_request_process(RID p_particles) override;
	virtual AABB particles_get_current_aabb(RID p_particles) override;
	virtual AABB particles_get_aabb(RID p_particles) const override;

	virtual void particles_set_emission_transform(RID p_particles, const Transform3D &p_transform) override;
	virtual void particles_set_emitter_velocity(RID p_particles, const Vector3 &p_velocity) override;
	virtual void particles_set_interp_to_end(RID p_particles, float p_interp_to_end) override;

	virtual bool particles_get_emitting(RID p_particles) override;
	virtual int particles_get_draw_passes(RID p_particles) const override;
	virtual RID particles_get_draw_pass_mesh(RID p_particles, int p_pass) const override;

	virtual void particles_set_view_axis(RID p_particles, const Vector3 &p_axis, const Vector3 &p_up_axis) override;
	virtual Vector<uint8_t> particles_get_current_data(RID p_particles) const override;

	virtual bool particles_is_inactive(RID p_particles) const override;

	_FORCE_INLINE_ RSE::ParticlesMode particles_get_mode(RID p_particles) {
		Particles *particles = particles_owner.get_or_null(p_particles);
		ERR_FAIL_NULL_V(particles, RSE::PARTICLES_MODE_2D);
		ERR_FAIL_COND_V(particles->external, RSE::PARTICLES_MODE_2D);
		return particles->mode;
	}

	_FORCE_INLINE_ uint32_t particles_get_frame_counter(RID p_particles) {
		Particles *particles = particles_owner.get_or_null(p_particles);
		ERR_FAIL_NULL_V(particles, false);
		ERR_FAIL_COND_V(particles->external, 0);
		return particles->frame_counter;
	}

	_FORCE_INLINE_ uint32_t particles_get_amount(RID p_particles, uint32_t &r_trail_divisor) {
		Particles *particles = particles_owner.get_or_null(p_particles);
		ERR_FAIL_NULL_V(particles, 0);
		r_trail_divisor = 1;
		ERR_FAIL_COND_V(particles->external, 0);

		if (particles->trails_enabled && particles->trail_bind_poses.size() > 1) {
			r_trail_divisor = particles->trail_bind_poses.size();
		} else {
			r_trail_divisor = 1;
		}

		uint32_t total_amount = 0;
		if (!_particles_get_total_amount(particles, total_amount)) {
			return 0;
		}
		return total_amount;
	}

	_FORCE_INLINE_ bool particles_has_collision(RID p_particles) {
		Particles *particles = particles_owner.get_or_null(p_particles);
		ERR_FAIL_NULL_V(particles, false);
		ERR_FAIL_COND_V(particles->external, false);

		return particles->has_collision_cache;
	}

	_FORCE_INLINE_ uint32_t particles_is_using_local_coords(RID p_particles) {
		Particles *particles = particles_owner.get_or_null(p_particles);
		ERR_FAIL_NULL_V(particles, false);
		ERR_FAIL_COND_V(particles->external, false);

		return particles->use_local_coords;
	}

	_FORCE_INLINE_ RID particles_get_instance_buffer_uniform_set(RID p_particles, RID p_shader, uint32_t p_set) {
		Particles *particles = particles_owner.get_or_null(p_particles);
		ERR_FAIL_NULL_V(particles, RID());
		ERR_FAIL_COND_V(particles->external, RID());
		if (particles->particles_transforms_buffer_uniform_set.is_null() || !RD::get_singleton()->uniform_set_is_valid(particles->particles_transforms_buffer_uniform_set)) {
			_particles_update_buffers(particles);
			Vector<RD::Uniform> uniforms;

			{
				RD::Uniform u;
				u.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
				u.binding = 0;
				u.append_id(particles->particle_instance_buffer);
				uniforms.push_back(u);
			}

			particles->particles_transforms_buffer_uniform_set = RD::get_singleton()->uniform_set_create(uniforms, p_shader, p_set);
			if (particles->particles_transforms_buffer_uniform_set.is_null()) {
				return RID();
			}
		}

		return particles->particles_transforms_buffer_uniform_set;
	}

	void particles_get_instance_buffer_motion_vectors_offsets(RID p_particles, uint32_t &r_current_offset, uint32_t &r_prev_offset);

	virtual void particles_add_collision(RID p_particles, RID p_particles_collision_instance) override;
	virtual void particles_remove_collision(RID p_particles, RID p_particles_collision_instance) override;
	void particles_set_canvas_sdf_collision(RID p_particles, bool p_enable, const Transform2D &p_xform, const Rect2 &p_to_screen, RID p_texture);

	virtual void update_particles() override;

	void particles_update_dependency(RID p_particles, DependencyTracker *p_instance);
	Dependency *particles_get_dependency(RID p_particles) const;

	/* Particles Collision */

	bool owns_particles_collision(RID p_rid) { return particles_collision_owner.owns(p_rid); }

	virtual RID particles_collision_allocate() override;
	virtual void particles_collision_initialize(RID p_particles_collision) override;
	virtual void particles_collision_free(RID p_rid) override;

	virtual void particles_collision_set_collision_type(RID p_particles_collision, RSE::ParticlesCollisionType p_type) override;
	virtual void particles_collision_set_cull_mask(RID p_particles_collision, uint32_t p_cull_mask) override;
	virtual void particles_collision_set_sphere_radius(RID p_particles_collision, real_t p_radius) override; //for spheres
	virtual void particles_collision_set_box_extents(RID p_particles_collision, const Vector3 &p_extents) override; //for non-spheres
	virtual void particles_collision_set_attractor_strength(RID p_particles_collision, real_t p_strength) override;
	virtual void particles_collision_set_attractor_directionality(RID p_particles_collision, real_t p_directionality) override;
	virtual void particles_collision_set_attractor_attenuation(RID p_particles_collision, real_t p_curve) override;
	virtual void particles_collision_set_field_texture(RID p_particles_collision, RID p_texture) override; //for SDF and vector field, heightfield is dynamic
	virtual void particles_collision_height_field_update(RID p_particles_collision) override; //for SDF and vector field
	virtual void particles_collision_set_height_field_resolution(RID p_particles_collision, RSE::ParticlesCollisionHeightfieldResolution p_resolution) override; //for SDF and vector field
	virtual AABB particles_collision_get_aabb(RID p_particles_collision) const override;
	Vector3 particles_collision_get_extents(RID p_particles_collision) const;
	virtual bool particles_collision_is_heightfield(RID p_particles_collision) const override;
	RID particles_collision_get_heightfield_framebuffer(RID p_collision_instance) const;
	RID particles_collision_instance_get_collision(RID p_collision_instance) const;
	virtual uint32_t particles_collision_get_height_field_mask(RID p_particles_collision) const override;
	virtual void particles_collision_set_height_field_mask(RID p_particles_collision, uint32_t p_heightfield_mask) override;
	virtual uint32_t particles_collision_get_cull_mask(RID p_particles_collision) const override;

	Dependency *particles_collision_get_dependency(RID p_particles) const;

	//used from 2D and 3D
	bool owns_particles_collision_instance(RID p_rid) { return particles_collision_instance_owner.owns(p_rid); }

	virtual RID particles_collision_instance_create(RID p_collision) override;
	virtual void particles_collision_instance_free(RID p_rid) override;
	virtual void particles_collision_instance_set_transform(RID p_collision_instance, const Transform3D &p_transform) override;
	virtual void particles_collision_instance_set_active(RID p_collision_instance, bool p_active) override;
	bool particles_collision_instance_get_scene_sphere(RID p_collision_instance, uint64_t &r_source_key, uint64_t &r_shape_revision, Transform3D &r_transform, float &r_radius) const;
	bool particles_collision_instance_get_scene_heightfield(RID p_collision_instance, uint64_t &r_source_key, uint64_t &r_shape_revision, Transform3D &r_transform, Vector3 &r_extents, RSE::ParticlesCollisionHeightfieldResolution &r_resolution) const;
};

} // namespace RendererRD
