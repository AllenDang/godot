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

#include "servers/rendering/renderer_rd/shaders/particles_external_guard.glsl.gen.h"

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
		INIT_EMPTY,
		FINALIZE_EMPTY,
		INIT_NO_MOTION,
		VALIDATE_NO_MOTION,
		FINALIZE_NO_MOTION,
		INIT_AUX,
		VALIDATE_AUX,
		FINALIZE_AUX,
		INIT_NO_MOTION_AUX,
		VALIDATE_NO_MOTION_AUX,
		FINALIZE_NO_MOTION_AUX,
		INIT_INSTANCE64,
		VALIDATE_INSTANCE64,
		INIT_INSTANCE64_AUX,
		VALIDATE_INSTANCE64_AUX,
		INIT_INSTANCE64_EMPTY,
		INIT_FINALIZE,
		INIT_FINALIZE_EMPTY,
		INIT_FINALIZE_NO_MOTION,
		INIT_FINALIZE_AUX,
		INIT_FINALIZE_NO_MOTION_AUX,
		INIT_FINALIZE_INSTANCE64,
		INIT_FINALIZE_INSTANCE64_AUX,
		INIT_FINALIZE_INSTANCE64_EMPTY,
		MODE_COUNT,
	};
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
	static constexpr bool is_fused_mode(Mode p_mode) {
		return p_mode >= INIT_FINALIZE && p_mode < MODE_COUNT;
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
		uint32_t reserved0 = 0;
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
	ParticlesExternalGuardShaderRD *shader = nullptr;
	RID shader_version;
	RID pipelines[MODE_COUNT];
	bool mode_failed[MODE_COUNT] = {};
	bool initialized = false;
	bool supports_fused = false;
	bool ready = false;
#ifdef TESTS_ENABLED
	bool standalone_rd_test_owner = false;
#endif
	Error _require_main_render_thread() const;
	Error _clear_pipeline_prefix();
	Error _prepare_pipelines_impl();
	Error _release_pipelines_impl();

public:
	ParticlesExternalGuard() = default;
	ParticlesExternalGuard(const ParticlesExternalGuard &) = delete;
	ParticlesExternalGuard &operator=(const ParticlesExternalGuard &) = delete;
	~ParticlesExternalGuard();

	// Validates device limits and initializes lazy per-mode shader groups
	// without eagerly compiling variants or pipelines.
	// No buffer/uniform-set allocation, dispatch or checked-record claim occurs.
	Error prepare_pipelines();
	// Compiles the shader variant and compute pipeline for a single mode on demand.
	// Must be called on the main render thread outside an active compute list.
	Error prepare_mode(Mode p_mode);
#ifdef TESTS_ENABLED
	Error prepare_pipelines_standalone_rd();
	Error release_pipelines_standalone_rd();
#endif
	bool is_prepared() const { return ready; }
	bool is_fused_supported() const { return ready && supports_fused; }
	// Lock-free O(1) lookup of an already-prepared mode pipeline; safe inside compute lists.
	RID get_pipeline(Mode p_mode) const;
	// Ensures p_mode's shader and compute pipeline are prepared, then returns the shader RID.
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
static_assert(ParticlesExternalGuard::MODE_COUNT == 27);
static_assert(sizeof(ParticlesExternalGuard::PushConstant) == 32);
static_assert(sizeof(ParticlesExternalGuard::GeometryProofHeader) == 240);
static_assert(offsetof(ParticlesExternalGuard::GeometryProofHeader, source_accessor) == 192);
static_assert(offsetof(ParticlesExternalGuard::GeometryProofHeader, source_gate_words) == 208);
static_assert(offsetof(ParticlesExternalGuard::GeometryProofHeader, options) == 224);
static_assert(sizeof(ParticlesExternalGuard::SurfaceProof) == 144);
static_assert(offsetof(ParticlesExternalGuard::SurfaceProof, command) == 128);

} // namespace RendererRD
