/**************************************************************************/
/*  particles_external_guard_indexed144.h                                 */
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
#include "servers/rendering/renderer_rd/shaders/particles_external_guard_indexed144.glsl.gen.h"

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace RendererRD {

// K05 INDEXED_144 ribbon/trail guard preparation and layout validator.
class ParticlesExternalGuardIndexed144 {
public:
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
	static constexpr uint32_t MAX_SEGMENTS = (1u << 18u); // 262,144 segments (1,048,576 vertices)
	static constexpr uint32_t VERTEX_STRIDE_BYTES = 144u;
	static constexpr uint32_t VERTICES_PER_SEGMENT = 4u;
	static constexpr uint32_t INDICES_PER_SEGMENT = 6u;

	enum Mode {
		INIT,
		VALIDATE,
		FINALIZE,
		VALIDATE_NO_MOTION,
		INIT_FINALIZE,
		MODE_COUNT,
	};
	enum ModeFlags : uint32_t {
		MODE_FLAG_EMPTY = 1u << 0,
		MODE_FLAG_NO_MOTION = 1u << 1,
		MODE_FLAGS_MASK = 0x03u,
	};
	static constexpr uint32_t ALL_VALIDATE_MODES_MASK =
			(1u << uint32_t(VALIDATE)) |
			(1u << uint32_t(VALIDATE_NO_MOTION));
	static constexpr bool is_fused_mode(Mode p_mode) {
		return p_mode >= INIT_FINALIZE && p_mode < MODE_COUNT;
	}
	static constexpr bool is_validate_mode(Mode p_mode) {
		return p_mode == VALIDATE || p_mode == VALIDATE_NO_MOTION;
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
			default:
				return -1;
		}
	}

	enum Binding {
		CURRENT_VERTICES = 0,
		ALIGNED_PREVIOUS_VERTICES = 1,
		VERTEX_HISTORY_VALIDITY = 2,
		INDEX_STAGING = 3,
		OUTPUT_META = 4,
		SOURCE_COUNT = 5,
		GUARD_SCRATCH = 6,
		GUARD_STATUS = 7,
		PROTECTED_COMMANDS = 8,
		GEOMETRY_PROOF = 9,
		SOURCE_COUNT_VALIDITY = 10,
		SOURCE_ATTRIBUTES_VALIDITY = 11,
		SOURCE_DENSE_IDS_VALIDITY = 12,
		SOURCE_INSTANCE_GATE = 13,
		BINDING_COUNT = 14,
	};

	struct PushConstant {
		uint32_t capacity = 0; // max_segments
		uint32_t sequence_low = 0;
		uint32_t sequence_high = 0;
		uint32_t surface_count = 0;
		uint32_t segment_base = 0;
		uint32_t segment_count = 0;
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
		uint32_t source_accessor[4] = {}; // count word, 0, 0, space (1=WORLD, 2=LOCAL)
		uint32_t source_gate_words[4] = {};
		uint32_t options[4] = {}; // motion_required (0/1), 0, 0, 0
	};

	struct RibbonSurfaceProof {
		float current_displacement_min[4] = {};
		float current_displacement_max[4] = {};
		float previous_displacement_min[4] = {};
		float previous_displacement_max[4] = {};
		uint32_t command[4] = {}; // {1, 6, 0, 0}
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

	ParticlesExternalGuardIndexed144ShaderRD *shader = nullptr;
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
	ParticlesExternalGuardIndexed144() = default;
	ParticlesExternalGuardIndexed144(const ParticlesExternalGuardIndexed144 &) = delete;
	ParticlesExternalGuardIndexed144 &operator=(const ParticlesExternalGuardIndexed144 &) = delete;
	~ParticlesExternalGuardIndexed144();

	static Vector<ShaderRD::VariantDefine> build_variant_defines();

	Error initialize_shader_shell();
	AsyncStepStatus step_async_prepare(bool p_paused);
	void request_validate_prewarm(uint32_t p_mode_mask) const;
	bool has_pending_validate_prewarm() const;
	bool is_validate_mode_failed(Mode p_mode) const;
	AsyncStepStatus step_post_ready_validate_prewarm(bool p_paused);
	bool is_validate_prewarm_bg_idle() const;
	uint32_t get_prewarm_completed_validate_mask() const;
	void request_cancel_and_wait_async();
	bool is_bg_idle() const;
	void get_async_progress(uint32_t &r_completed_groups, uint32_t &r_total_groups, bool &r_done) const;
	Error get_terminal_error() const { return static_cast<Error>(terminal_error_atomic.load(std::memory_order_acquire)); }

	Error prepare_pipelines();
#ifdef TESTS_ENABLED
	Error prepare_pipelines_standalone_rd();
	Error release_pipelines_standalone_rd();
#endif
	bool is_prepared() const { return ready; }
	RID get_pipeline(Mode p_mode) const;
	RID get_shader(Mode p_mode);
	Error release_pipelines();

	static Error plan_layout(
			const PushConstant &p_request,
			const Bindings &p_bindings,
			const GeometryProofHeader &p_proof,
			uint32_t p_max_groups_x,
			LayoutPlan &r_plan);

	Error record(
			RD::ComputeListID p_list,
			const LayoutPlan &p_plan,
			RID p_init_uniform_set,
			RID p_validate_uniform_set,
			RID p_finalize_uniform_set) const;
};

static_assert(ParticlesExternalGuardIndexed144::BINDING_COUNT == 14);
static_assert(ParticlesExternalGuardIndexed144::MAX_STAGE_STORAGE_BUFFERS <= 8u);
static_assert(ParticlesExternalGuardIndexed144::FUSED_STAGE_STORAGE_BUFFERS == 10u);
static_assert(ParticlesExternalGuardIndexed144::MODE_COUNT == 5);
static_assert(sizeof(ParticlesExternalGuardIndexed144::PushConstant) == 32);
static_assert(sizeof(ParticlesExternalGuardIndexed144::PushConstant) <= 128);
static_assert(sizeof(ParticlesExternalGuardIndexed144::GeometryProofHeader) == 240);
static_assert(offsetof(ParticlesExternalGuardIndexed144::GeometryProofHeader, source_accessor) == 192);
static_assert(offsetof(ParticlesExternalGuardIndexed144::GeometryProofHeader, source_gate_words) == 208);
static_assert(offsetof(ParticlesExternalGuardIndexed144::GeometryProofHeader, options) == 224);
static_assert(sizeof(ParticlesExternalGuardIndexed144::RibbonSurfaceProof) == 80);
static_assert(offsetof(ParticlesExternalGuardIndexed144::RibbonSurfaceProof, command) == 64);

} // namespace RendererRD
