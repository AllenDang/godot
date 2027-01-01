/**************************************************************************/
/*  gdextension_production_wave.h                                         */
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

#include "core/extension/gdextension_production_request.h"
#include "core/extension/gdextension_production_wave_abi.h" // IWYU pragma: keep
#include "core/os/mutex.h"
#include "core/templates/hash_map.h"
#include "core/templates/local_vector.h"
#include "servers/rendering/renderer_rd/storage_rd/particles_collision_scene_rd.h"
#include "servers/rendering/rendering_device_graph.h"

#include <atomic>
#include <cstdint>
#include <memory>

namespace GDExtensionDeviceExit {

struct WaveStatusSharedState {
	static constexpr uint32_t MAX_RING_DEPTH = 8u;

	struct OrFaultRange {
		uint32_t dst_byte_offset = 0;
		uint32_t byte_size = 0;
	};

	Mutex mutex;
	bool alive = true;
	uint8_t *mapped_status_base = nullptr;
	uint32_t status_slot_stride = 0;
	uint32_t status_slot_logical_bytes = 0;
	uint32_t ring_depth = 3;

	LocalVector<OrFaultRange> or_fault_ranges[2];
	uint32_t bank_fault_count[2] = {};
	uint32_t bank_gate_count[2] = {};
	uint32_t bank_count_count[2] = {};

	struct CompletionTicket {
		std::shared_ptr<WaveStatusSharedState> state;
		uint64_t internal_seq = 0;
		uint64_t caller_exec_seq = 0;
		uint32_t ring_slot = 0;
		uint32_t parity_bank = 0;
		bool has_status_ring = false;
		bool pooled = false;
		std::atomic<bool> in_use{ false };
	};

	std::atomic<uint64_t> completed_internal_seq{ 0 };
	std::atomic<uint64_t> completed_caller_exec_seq{ 0 };
	std::atomic<uint32_t> completed_ring_slot{ 0 };
	std::atomic<uint32_t> completed_fault_or{ 0 };
	std::atomic<uint32_t> completed_has_status{ 0 };

	LocalVector<uint8_t> first_fault_snapshot;
	uint64_t first_fault_caller_exec_seq = 0ull;
	uint32_t first_fault_or = 0u;
	bool has_first_fault_snapshot = false;

	CompletionTicket ticket_pool[MAX_RING_DEPTH];
};

struct CompiledProductionWave {
	static constexpr uint32_t MAX_RING_DEPTH = WaveStatusSharedState::MAX_RING_DEPTH;

	struct ScatterCopyTemplate {
		uint32_t src_slab_offset = 0;
		uint32_t byte_size = 0;
		uint64_t dst_byte_offset = 0;
		RDD::BufferID dst_driver_id;
	};

	struct PushPatchLoc {
		uint32_t instruction_byte_offset = UINT32_MAX;
		uint32_t push_bytes = 0;
	};

	struct DynamicSetTemplate {
		static constexpr uint32_t NORMAL_CACHE_CAPACITY = 4u;
		struct NormalCacheEntry {
			uint64_t depth_rid = 0;
			uint64_t normal_rid = 0;
		};

		PersistentSetKey base_key;
		uint32_t shader_set = 0;
		uint64_t shader_rid = 0;
		uint64_t viewport_rid = 0;
		uint64_t default_set_serial = 0;
		uint32_t scene_depth_binding_count = 0; // 2 for PAIR, 3 for TRIPLE (single scene_depth slot)
		bool has_scene_depth = false;
		bool want_normal = false;
		struct TailSourceRange {
			uint64_t buffer_rid = 0;
			uint64_t byte_offset = 0;
			uint64_t byte_size = 0;
		};
		LocalVector<RenderingDevice::Uniform> tail_uniforms;
		LocalVector<TailSourceRange> tail_sources;
		LocalVector<uint64_t> tail_external_rids;
		NormalCacheEntry normal_cache[NORMAL_CACHE_CAPACITY] = {};
		uint32_t normal_cache_cursor = 0;
	};

	struct BankPlan {
		RDG::PrecompiledComputeList compute_list;
		LocalVector<ScatterCopyTemplate> scatter_copies;
		LocalVector<RDG::ResourceTracker *> upload_dst_trackers;
		LocalVector<RDD::WaveStatusGatherDesc> status_gathers;
		LocalVector<RDG::ResourceTracker *> status_src_trackers;
		// Indexed by original dispatch_index from AngeProductionWaveCompileInputV1::dispatches.
		LocalVector<PushPatchLoc> dispatch_push_locs;
		// Maps compiled_set_slot -> byte offsets of RDD::UniformSetID inside compute_list.instructions.
		HashMap<uint32_t, LocalVector<uint32_t>> set_patch_offsets;
		uint32_t dispatch_count = 0;
		uint32_t barrier_count = 0;
		uint32_t min_required_param_slab_bytes = 0;
	};

	uint64_t wave_serial = 0;
	uint64_t attachment_serial = 0;
	uint64_t compiled_retained_physical_epoch = 0;
	uint64_t compiled_device_epoch = 0;
	uint64_t compiled_library_generation = 0;
	uint64_t compiled_static_storage_rebind_epoch = 0;
	bool dual_parity = false;
	bool status_ring_enabled = false;

	uint32_t ring_depth = 3;
	uint32_t param_slab_bytes = 0;
	uint32_t param_slot_stride = 0;
	uint32_t status_slot_logical_bytes = 0;
	uint32_t status_slot_stride = 0;

	RDD::BufferID param_ring_buf;
	uint8_t *param_ring_mapped = nullptr;
	RDD::BufferID status_ring_buf;
	uint8_t *status_ring_mapped = nullptr;

	uint64_t internal_submit_seq = 0;
	uint64_t slot_submitted_internal_seq[MAX_RING_DEPTH] = {};

	BankPlan banks[2];
	HashMap<uint32_t, DynamicSetTemplate> dynamic_set_templates;
	// Serials of PersistentSetEntry objects pinned by this wave (unpinned safely via persistent_sets_by_serial).
	LocalVector<uint64_t> pinned_set_serials;
	// Non-qualification external storage RIDs referenced by this wave (verified live on execute).
	LocalVector<RID> external_storage_rids;
	// Qualification storage/pipeline RIDs referenced by this wave (revalidated on global retained_physical_epoch bump).
	LocalVector<RID> qual_storage_rids;
	LocalVector<RID> qual_pipeline_rids;
	// Scene-depth read leases held alive for SceneDepth Set-1 bindings in this wave.
	LocalVector<Ref<RendererRD::ParticlesCollisionSceneRD::DepthReadLease>> scene_depth_leases;
	// Deduplicated (viewport_rid << 1 | want_normal) keys pinned in ResidentWavePool::shared_depth_leases.
	LocalVector<uint64_t> shared_depth_lease_keys;

	std::shared_ptr<WaveStatusSharedState> shared_state;
};

struct ResidentWavePool {
	HashMap<uint64_t, CompiledProductionWave *> waves;
	// In-flight waves being compiled (protects pinned/reused shared_depth_leases across temporary unlocks).
	LocalVector<CompiledProductionWave *> compiling_waves;
	// Shared per-(viewport_rid, want_normal) DepthReadLeases deduplicated across all cached waves.
	HashMap<uint64_t, Ref<RendererRD::ParticlesCollisionSceneRD::DepthReadLease>> shared_depth_leases;
};

struct ProductionWaveCloseDeferred {
	LocalVector<Ref<RendererRD::ParticlesCollisionSceneRD::DepthReadLease>> leases_to_release;
	LocalVector<RDD::BufferID> buffers_to_dispose;
	uint32_t device_index = UINT32_MAX;
	uint64_t device_epoch = 0;

	bool is_empty() const {
		return leases_to_release.is_empty() && buffers_to_dispose.is_empty();
	}
};

} // namespace GDExtensionDeviceExit
