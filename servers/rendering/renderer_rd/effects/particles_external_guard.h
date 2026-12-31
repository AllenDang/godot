/**************************************************************************/
/*  particles_external_guard.h                                            */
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

#include "core/object/worker_thread_pool.h"
#include "core/os/mutex.h"
#include "servers/rendering/renderer_rd/shaders/particles_external_guard.glsl.gen.h"

#include <atomic>
#include <cstddef>

namespace RendererRD {

// Instance192 component preparation. The existing K/E09 owner must reserve
// budget and retain/associate the original native uses before binding/recording.
// Neither a prepared pipeline nor a LayoutPlan is a production capability.
class ParticlesExternalGuard {
public:
	enum Mode {
		INIT,
		VALIDATE,
		FINALIZE,
		VALIDATE_NO_MOTION,
		VALIDATE_AUX,
		VALIDATE_NO_MOTION_AUX,
		VALIDATE_INSTANCE64,
		VALIDATE_INSTANCE64_AUX,
		INIT_FINALIZE,
		MODE_COUNT,
	};
	enum ModeFlags : uint32_t {
		MODE_FLAG_EMPTY = 1u << 0,
		MODE_FLAG_NO_MOTION = 1u << 1,
		MODE_FLAG_AUX_PARAMS = 1u << 2,
		MODE_FLAG_INSTANCE64 = 1u << 3,
		MODE_FLAGS_MASK = 0x0Fu,
	};
	static constexpr uint32_t ALL_VALIDATE_MODES_MASK =
			(1u << uint32_t(VALIDATE)) |
			(1u << uint32_t(VALIDATE_NO_MOTION)) |
			(1u << uint32_t(VALIDATE_AUX)) |
			(1u << uint32_t(VALIDATE_NO_MOTION_AUX)) |
			(1u << uint32_t(VALIDATE_INSTANCE64)) |
			(1u << uint32_t(VALIDATE_INSTANCE64_AUX));
	enum Binding {
		CURRENT_RECORDS,
		PREVIOUS_RECORDS,
		OUTPUT_META,
		SOURCE_COUNT,
		GUARD_SCRATCH,
		GUARD_STATUS,
		PROTECTED_COMMANDS,
		GEOMETRY_PROOF,
		SOURCE_COUNT_VALIDITY,
		SOURCE_ATTRIBUTES_VALIDITY,
		SOURCE_DENSE_IDS_VALIDITY,
		SOURCE_INSTANCE_GATE,
		INSTANCE_AUX_PARAMS,
		BINDING_COUNT,
	};
	static constexpr uint32_t MAX_STAGE_STORAGE_BUFFERS = 8u;
	static constexpr uint32_t FUSED_STAGE_STORAGE_BUFFERS = 10u;
	static constexpr uint32_t GROUP_COUNT = 2u;
	static constexpr uint32_t FUSED_GROUP_INDEX = 1u;
	enum class AsyncStepStatus {
		IDLE,
		IN_PROGRESS,
		COMPLETED,
		FAILED,
	};
	static constexpr bool is_fused_mode(Mode p_mode) {
		return p_mode >= INIT_FINALIZE && p_mode < MODE_COUNT;
	}
	static constexpr bool is_validate_mode(Mode p_mode) {
		return p_mode == VALIDATE ||
				p_mode == VALIDATE_NO_MOTION ||
				p_mode == VALIDATE_AUX ||
				p_mode == VALIDATE_NO_MOTION_AUX ||
				p_mode == VALIDATE_INSTANCE64 ||
				p_mode == VALIDATE_INSTANCE64_AUX;
	}
	static constexpr int group_for_mode(Mode p_mode) {
		switch (p_mode) {
			case INIT:
			case FINALIZE:
				return 0;
			case INIT_FINALIZE:
				return int(FUSED_GROUP_INDEX);
			case VALIDATE:
				return 2;
			case VALIDATE_NO_MOTION:
				return 3;
			case VALIDATE_AUX:
				return 4;
			case VALIDATE_NO_MOTION_AUX:
				return 5;
			case VALIDATE_INSTANCE64:
				return 6;
			case VALIDATE_INSTANCE64_AUX:
				return 7;
			default:
				return -1;
		}
	}
	static constexpr uint32_t GUARD_SCRATCH_WORDS = 32u;
	static constexpr uint32_t GUARD_SCRATCH_BYTES = GUARD_SCRATCH_WORDS * 4u;
	static constexpr uint32_t LEGACY_GUARD_SCRATCH_BYTES = 64u;
	static constexpr uint32_t MAX_MESH_VARIANTS = 8u;
	static constexpr uint32_t INSTANCE192_MESH_INDEX_SHIFT = 5u;
	static constexpr uint32_t INSTANCE192_MESH_INDEX_MASK = 0xE0u;
	static constexpr uint32_t INSTANCE192_BASE_FLAGS_MASK = 0x1Fu;
	static constexpr uint32_t INSTANCE192_MULTI_MESH_FLAGS_MASK = 0xFFu;

	struct PushConstant {
		uint32_t capacity = 0;
		uint32_t sequence_low = 0;
		uint32_t sequence_high = 0;
		uint32_t surface_count = 0;
		uint32_t record_base = 0;
		uint32_t record_count = 0;
		uint32_t mode_flags = 0;
		uint32_t reserved1 = 0;
	};
	struct GeometryProofHeader {
		float current_decl_min[4] = {};
		float current_decl_max[4] = {};
		float previous_decl_min[4] = {};
		float previous_decl_max[4] = {};
		float cull_min[4] = {};
		float cull_max[4] = {};
		float current_host_inverse_rows[3][4] = {};
		float previous_host_inverse_rows[3][4] = {};
		uint32_t source_accessor[4] = {}; // count word, reserved zero, reserved zero, space
		uint32_t source_gate_words[4] = {}; // CountValidity, AttributesValidity, DenseIdsValidity, InstanceGate; fault==0
		uint32_t options[4] = {}; // history permitted, aux params enabled, multi-mesh count (0=legacy, 2..8=partitioned), reserved zero
	};
	struct SurfaceProof {
		float current_mesh_min[4] = {};
		float current_mesh_max[4] = {};
		float current_displacement_min[4] = {};
		float current_displacement_max[4] = {};
		float previous_mesh_min[4] = {};
		float previous_mesh_max[4] = {};
		float previous_displacement_min[4] = {};
		float previous_displacement_max[4] = {};
		uint32_t command[4] = {}; // indexed (0/1), native element count, owner mesh index (0..7), reserved zero
	};
	struct BufferBinding {
		RID rid;
		uint64_t byte_length = 0;
	};
	struct Bindings {
		BufferBinding buffers[BINDING_COUNT];
	};
	struct LayoutPlan {
		Mode initialize_mode = INIT;
		Mode validate_mode = VALIDATE;
		Mode finalize_mode = FINALIZE;
		Mode fused_init_finalize_mode = INIT_FINALIZE;
		PushConstant initialize;
		Vector<PushConstant> validation_chunks;
		Vector<uint32_t> validation_groups_x;
		PushConstant finalize;
		Vector<RD::Uniform> init_uniforms;
		Vector<RD::Uniform> validate_uniforms;
		Vector<RD::Uniform> finalize_uniforms;
		Vector<RD::Uniform> fused_init_finalize_uniforms;

		const Vector<RD::Uniform> &uniforms_for_mode(Mode p_mode) const {
			if (p_mode == initialize_mode) {
				return init_uniforms;
			}
			if (p_mode == finalize_mode) {
				return finalize_uniforms;
			}
			if (p_mode == fused_init_finalize_mode) {
				return fused_init_finalize_uniforms;
			}
			return validate_uniforms;
		}
	};

private:
	enum class GroupPhase {
		NONE = 0,
		SHADER_COMPILING = 1,
		SHADER_DONE_AWAITING_PIPELINE = 2,
		PIPELINE_CREATING = 3,
	};
	struct AsyncPipelineJob {
		RD *rd = nullptr;
		std::atomic<bool> *cancel_flag = nullptr;
		LocalVector<Pair<int, RID>> shader_variants;
		LocalVector<Pair<int, RID>> created_pipelines;
		std::atomic<int> error{ int(OK) };
		std::atomic<uint32_t> remaining{ 0 };
		std::atomic<bool> finished{ false };
	};

	ParticlesExternalGuardShaderRD *shader = nullptr;
	RID shader_version;
	mutable RID pipelines[MODE_COUNT];
	mutable uint32_t lazy_validate_failed_mask = 0u;
	mutable Mutex lazy_validate_mutex;
	bool initialized = false;
	bool supports_fused = false;
	bool ready = false;
	uint32_t completed_group_mask = 0;
	int active_group = -1;
	GroupPhase active_phase = GroupPhase::NONE;
	bool group_compile_starting = false;
	WorkerThreadPool::GroupID active_pipeline_group = WorkerThreadPool::INVALID_TASK_ID;
	AsyncPipelineJob *active_pipeline_job = nullptr;
	mutable Mutex async_state_mutex;
	std::atomic<bool> cancel_requested{ false };
	std::atomic<uint32_t> completed_groups_atomic{ 0 };
	std::atomic<bool> terminal_done_atomic{ false };
	std::atomic<int> terminal_error_atomic{ int(ERR_UNCONFIGURED) };
	// Post-ready asynchronous MODE_VALIDATE* prewarm state (never holds RD::_thread_safe_).
	mutable Mutex validate_prewarm_mutex;
	mutable uint32_t prewarm_requested_mask = 0u;
	uint32_t prewarm_completed_mask = 0u;
	int prewarm_active_group = -1;
	int prewarm_active_mode = -1;
	GroupPhase prewarm_active_phase = GroupPhase::NONE;
	bool prewarm_group_starting = false;
	WorkerThreadPool::GroupID prewarm_pipeline_group = WorkerThreadPool::INVALID_TASK_ID;
	AsyncPipelineJob *prewarm_pipeline_job = nullptr;
	static Mode _pick_next_validate_prewarm_mode(uint32_t p_requested_mask, uint32_t p_completed_mask, uint32_t p_failed_mask);
	bool _kick_prewarm_pipeline_create();
	Error _adopt_or_sync_prewarm_group(bool p_blocking);
#ifdef TESTS_ENABLED
	bool standalone_rd_test_owner = false;
#endif
	static void _pipeline_create_group_elem(void *p_userdata, uint32_t p_index);
	Error _require_main_render_thread() const;
	Error _clear_pipeline_prefix();
	Error _initialize_shader_shell_impl();
	bool _kick_pipeline_create_for_active_group();
	Error _adopt_or_sync_active_group(bool p_blocking);
	Error _create_group_pipelines_sync(int p_group);
	void _update_progress_atomics();
	void _mark_terminal_error(Error p_err);
	Error _prepare_pipelines_impl();
	Error _release_pipelines_impl();

public:
	ParticlesExternalGuard() = default;
	ParticlesExternalGuard(const ParticlesExternalGuard &) = delete;
	ParticlesExternalGuard &operator=(const ParticlesExternalGuard &) = delete;
	~ParticlesExternalGuard();

	static Vector<ShaderRD::VariantDefine> build_variant_defines();

	// Lightweight RT-only shader shell setup (0 compilation).
	Error initialize_shader_shell();
	// Non-blocking grouped async preparation step (<= 1 group in flight).
	AsyncStepStatus step_async_prepare(bool p_paused);
	// Prioritize specific MODE_VALIDATE* variants for mounted emitters during post-ready prewarm.
	void request_validate_prewarm(uint32_t p_mode_mask) const;
	// Thread-safe predicate returning true when requested MODE_VALIDATE* prewarm work is pending or in flight.
	bool has_pending_validate_prewarm() const;
	// Thread-safe query returning true when lazy/async compilation of p_mode has permanently failed.
	bool is_validate_mode_failed(Mode p_mode) const;
	// Non-blocking post-ready async prewarm step for deferred MODE_VALIDATE* variants.
	// Must be called outside RD::_thread_safe_ (e.g. from DeferredShaderWarmup).
	AsyncStepStatus step_post_ready_validate_prewarm(bool p_paused);
	bool is_validate_prewarm_bg_idle() const;
	uint32_t get_prewarm_completed_validate_mask() const;
	// Cancel and join any in-flight background task before release/destruction.
	void request_cancel_and_wait_async();
	// Thread-safe queries for DeferredShaderWarmup and C-ABI status polling.
	bool is_bg_idle() const;
	void get_async_progress(uint32_t &r_completed_groups, uint32_t &r_total_groups, bool &r_done) const;
	Error get_terminal_error() const { return static_cast<Error>(terminal_error_atomic.load(std::memory_order_acquire)); }

	// Creates all actual shaders/pipelines or leaves no ready bundle.
	// No buffer/uniform-set allocation, dispatch or checked-record claim occurs.
	Error prepare_pipelines();
#ifdef TESTS_ENABLED
	Error prepare_pipelines_standalone_rd();
	Error release_pipelines_standalone_rd();
#endif
	bool is_prepared() const { return ready; }
	RID get_pipeline(Mode p_mode) const;
	RID get_shader(Mode p_mode);
	// Call on main RT only, once the original owner has retired all native uses.
	Error release_pipelines();

	// Pure layout/extent preflight. Exact bytes and CPU proof must come from the
	// retained original K/E09 owner; this cannot verify their source authority or
	// inspect private RD allocation extents. uniform_set_create must run later
	// under that owner's recorded-use obligation (it can append synchronization).
	// Request base/count must cover the entire capacity; chunks cover it once.
	static Error plan_layout(const PushConstant &p_request, const Bindings &p_bindings, const GeometryProofHeader &p_proof, uint32_t p_max_groups_x, LayoutPlan &r_plan, bool p_instance64 = false);
	static Error configure_multi_mesh_proof(GeometryProofHeader &r_proof, uint32_t p_mesh_count);
	static Error configure_surface_mesh_index(SurfaceProof &r_surface, const GeometryProofHeader &p_proof, uint32_t p_mesh_index);
};

static_assert(ParticlesExternalGuard::SOURCE_COUNT == 3);
static_assert(ParticlesExternalGuard::GUARD_SCRATCH == 4 && ParticlesExternalGuard::GEOMETRY_PROOF == 7);
static_assert(ParticlesExternalGuard::GUARD_SCRATCH_WORDS == 32u && ParticlesExternalGuard::GUARD_SCRATCH_BYTES == 128u);
static_assert(ParticlesExternalGuard::SOURCE_COUNT_VALIDITY == 8 && ParticlesExternalGuard::SOURCE_INSTANCE_GATE == 11);
static_assert(ParticlesExternalGuard::INSTANCE_AUX_PARAMS == 12);
static_assert(ParticlesExternalGuard::BINDING_COUNT == 13);
static_assert(ParticlesExternalGuard::MAX_STAGE_STORAGE_BUFFERS <= 8u);
static_assert(ParticlesExternalGuard::FUSED_STAGE_STORAGE_BUFFERS == 10u);
static_assert(ParticlesExternalGuard::MODE_COUNT == 9);
static_assert(sizeof(ParticlesExternalGuard::PushConstant) == 32);
static_assert(sizeof(ParticlesExternalGuard::PushConstant) <= 128);
static_assert(sizeof(ParticlesExternalGuard::GeometryProofHeader) == 240);
static_assert(offsetof(ParticlesExternalGuard::GeometryProofHeader, source_accessor) == 192);
static_assert(offsetof(ParticlesExternalGuard::GeometryProofHeader, source_gate_words) == 208);
static_assert(offsetof(ParticlesExternalGuard::GeometryProofHeader, options) == 224);
static_assert(sizeof(ParticlesExternalGuard::SurfaceProof) == 144);
static_assert(offsetof(ParticlesExternalGuard::SurfaceProof, command) == 128);

} // namespace RendererRD
