/**************************************************************************/
/*  rendering_device.h                                                    */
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

#include "core/extension/gdextension_qualification_physical.h"
#include "core/extension/gdextension_record_source.h"
#include "servers/rendering/native_depth_allocation_projection.h"
#include "servers/rendering/native_disposal_witness.h"
#include "servers/rendering/native_height_range.h"

#ifdef TESTS_ENABLED
#include "modules/modules_enabled.gen.h" // IWYU pragma: keep. For test module feature macros.
#endif

namespace GDExtensionDeviceExit {
class ProductionAttachment;
}

namespace RendererRD {
class ExternalOutputStorage;
class ExternalOutputOwner;
class ExternalPacketBinding;
class ExternalPipelinePreparation;
class ParticlesStorage;
class HeightCaptureCheckedSink;
class MaterialStorage;
class MeshStorage;
class NativeMaterialRecipeRoster;
} //namespace RendererRD

#ifdef TESTS_ENABLED
namespace TestProductionRequest {
struct Access;
}
namespace TestProductionNativeObserve {
struct Access;
}
namespace RendererRD {
class TestParticlesProcessRetryAccess;
class TestMultimeshRebuildAccess;
} //namespace RendererRD
#endif

#include <atomic>
#if defined(TESTS_ENABLED) && (defined(MODULE_SKINNED_MESH_CAPTURE_TESTS_ENABLED) || defined(MODULE_PARTICLES_RUNTIME_TESTS_ENABLED))
#include "servers/rendering/render_capture_test_tracking.h"
#endif

#include "core/object/ref_counted.h"
#include "core/object/worker_thread_pool.h"
#include "core/os/condition_variable.h"
#include "core/os/thread_safe.h"
#include "core/templates/local_vector.h"
#include "core/templates/rb_map.h"
#include "core/templates/rb_set.h"
#include "core/templates/rid_owner.h"
#include "core/variant/type_info.h"
#include "core/variant/typed_array.h"
#include "servers/display/display_server_enums.h"
#include "servers/rendering/rendering_device_commons.h"
#include "servers/rendering/rendering_device_driver.h"
#include "servers/rendering/rendering_device_enums.h"
#include "servers/rendering/rendering_device_graph.h"

namespace GDExtensionDeviceExit {
struct CheckedRecordAppend;
struct OriginalOperationIdentity;
} //namespace GDExtensionDeviceExit
class RDTextureFormat;
class RDTextureView;
class RDAttachmentFormat;
class RDSamplerState;
class RDVertexAttribute;
class RDShaderSource;
class RDShaderSPIRV;
class RDUniform;
class RDPipelineRasterizationState;
class RDPipelineMultisampleState;
class RDPipelineDepthStencilState;
class RDPipelineColorBlendState;
class RDFramebufferPass;
class RDPipelineSpecializationConstant;
class RDAccelerationStructureGeometry;
class RDAccelerationStructureInstance;
class RDPipelineShader;
class RDHitGroup;

namespace GDExtensionDeviceExit {
enum class ProductionOutputOwnerKind : uint8_t;
class ProductionOutputPin;
class ProductionOutputPreparationScope;
class ProductionUseCell;
} //namespace GDExtensionDeviceExit
namespace RendererSceneRenderImplementation {
class RenderForwardMobile;
class RenderForwardClustered;
class RenderAngeUnified;
} //namespace RendererSceneRenderImplementation
class RenderingDevice : public RenderingDeviceCommons {
#if defined(TESTS_ENABLED) && defined(MODULE_SKINNED_MESH_CAPTURE_TESTS_ENABLED)
	friend class RenderCaptureTestAccess;
#endif
#if defined(TESTS_ENABLED) && defined(MODULE_PARTICLES_RUNTIME_TESTS_ENABLED)
	friend class ParticlesRuntimeTestFixture;
	friend class ParticlesExternalGuardTestFixture;
	friend class ParticlesExternalOutputTestFixture;
	friend class NativeDepthAllocationTestFixture;
	friend class NativeHeightRangeTestFixture;
#endif

	friend class RendererRD::MeshStorage;
	friend class RendererRD::HeightCaptureCheckedSink;
	GDCLASS(RenderingDevice, Object)

	_THREAD_SAFE_CLASS_

private:
	Thread::ID render_thread_id;

public:
	typedef int64_t DrawListID;
	typedef int64_t ComputeListID;
	typedef int64_t RaytracingListID;

	typedef void (*InvalidationCallback)(void *);

private:
	friend class GDExtensionDeviceExit::Registry;
	friend class ::RendererRD::ExternalPacketBinding;
	friend class ::RendererRD::ExternalOutputOwner;
	friend struct GDExtensionDeviceExit::QualificationTicket;
	friend struct GDExtensionDeviceExit::QualificationResource;
	friend class RenderingServerDefault;
	friend class RendererRD::ExternalOutputStorage;
	friend class RendererRD::ExternalPipelinePreparation;
	friend class RendererRD::ParticlesStorage;
	friend class RendererRD::MaterialStorage;
	friend class RendererRD::NativeMaterialRecipeRoster;
	friend class RendererSceneRenderImplementation::RenderForwardMobile;
	friend class RendererSceneRenderImplementation::RenderForwardClustered;
	friend class RendererSceneRenderImplementation::RenderAngeUnified;
#ifdef TESTS_ENABLED
	friend class TestExternalOutputAccess;
	friend class TestIndexed144DeviceAccess;
	friend class TestMaterialStorageNativeHoldDeviceAccess;
	friend class TestShaderCompilePolicyAccess;
	friend class TestTransferWorkerAccess;
	friend class TestFrameWaitAccess;
	friend class TestQualificationFrameAccess;
	friend class TestQualificationSerialAccess;
	friend class TestQualificationFinalizeAccess;
	friend class TestQualificationPhysicalAccess;
	friend class TestNativeDisposalAccess;
	friend class TestNativeHeightRangeAccess;
	friend class TestQualificationSceneDepthAccess;
	friend class TestCheckedBindAccess;
	friend class TestVertexArrayRangeAccess;
	friend class TestExternalOutputPrefixAccess;
	friend class TestQualificationAckAccess;
	friend class TestParticleP0DeviceAccess;
	friend class TestQualificationStagingAccess;
	friend class TestQualificationTicketAccess;
	friend class TestRecordSourceAccess;
	friend class TestProductionResourceUseAccess;
	friend struct TestProductionRequest::Access;
	friend struct TestProductionNativeObserve::Access;
	friend class TestQualificationRtAccess;
	friend class RendererRD::TestParticlesProcessRetryAccess;
	friend class RendererRD::TestMultimeshRebuildAccess;
	void test_arm_buffer_update_fault(RID p_buffer, uint32_t p_count) {
		test_buffer_update_fault_buffer = p_buffer;
		test_buffer_update_fault_count = p_count;
#if defined(MODULE_PARTICLES_RUNTIME_TESTS_ENABLED)
		test_buffer_update_fault_skip = 0;
#endif
		test_buffer_update_fault_hits = 0;
	}
#if defined(MODULE_PARTICLES_RUNTIME_TESTS_ENABLED)
	void test_arm_buffer_update_fault_after(RID p_buffer, uint32_t p_count, uint32_t p_skip) {
		test_arm_buffer_update_fault(p_buffer, p_count);
		test_buffer_update_fault_skip = p_skip;
	}
#endif
	uint32_t test_get_buffer_update_fault_hits() const { return test_buffer_update_fault_hits; }
	void test_reset_compute_dispatch_count() { test_compute_dispatch_count = 0; }
	uint32_t test_get_compute_dispatch_count() const { return test_compute_dispatch_count; }
#endif
	static RenderingDevice *singleton;
#if defined(TESTS_ENABLED) && (defined(MODULE_SKINNED_MESH_CAPTURE_TESTS_ENABLED) || defined(MODULE_PARTICLES_RUNTIME_TESTS_ENABLED))
	RenderCaptureTestAllocationRegistry capture_test_allocation_registry;
	RenderCaptureTestResourceRegistry capture_test_resource_registry;
	std::atomic<bool> capture_test_coverage_failed = false;
#endif

	RenderingContextDriver *context = nullptr;
	RenderingDeviceDriver *driver = nullptr;
	RenderingContextDriver::Device device;

	bool local_device_processing = false;
	bool is_main_instance = false;
#ifdef TESTS_ENABLED
	bool test_main_screen_prepared = false;
	uint64_t test_main_screen_epoch = 0;
#endif
	bool native_finalization_returned = false;
	// Entity-edge publication/removal is protected by its original Registry.
	// The atomic owner selects that Registry before acquiring its lock.
	std::atomic<GDExtensionDeviceExit::Registry *> production_entity_registry{ nullptr };
	GDExtensionDeviceExit::ProductionAttachment *production_entity_holds = nullptr;
	std::atomic<bool> production_finalization_started{ false };
	Error _begin_production_finalization();

#ifdef TESTS_ENABLED
	// Test-only synchronous upload fault injection. The hook is armed only for
	// an exact buffer RID and is consumed at the public buffer_update boundary,
	// before staging or command recording can mutate device state.
	RID test_buffer_update_fault_buffer;
	uint32_t test_buffer_update_fault_count = 0;
#if defined(MODULE_PARTICLES_RUNTIME_TESTS_ENABLED)
	uint32_t test_buffer_update_fault_skip = 0;
#endif
	uint32_t test_buffer_update_fault_hits = 0;
	uint32_t test_compute_dispatch_count = 0;
	uint32_t test_ensure_recording_ready_calls = 0;
#endif
	void _finalize_on_rendering_server_thread();

protected:
	static void _bind_methods();

#ifndef DISABLE_DEPRECATED
	RID _shader_create_from_bytecode_bind_compat_79606(const Vector<uint8_t> &p_shader_binary);
	RID _texture_create_from_extension_compat_105570(TextureType p_type, DataFormat p_format, TextureSamples p_samples, BitField<RenderingDevice::TextureUsageBits> p_usage, uint64_t p_image, uint64_t p_width, uint64_t p_height, uint64_t p_depth, uint64_t p_layers);
	static void _bind_compatibility_methods();
#endif

	/***************************/
	/**** ID INFRASTRUCTURE ****/
	/***************************/
public:
	//base numeric ID for all types
	enum {
		INVALID_FORMAT_ID = -1
	};

	enum IDType {
		ID_TYPE_FRAMEBUFFER_FORMAT,
		ID_TYPE_VERTEX_FORMAT,
		ID_TYPE_DRAW_LIST,
		ID_TYPE_COMPUTE_LIST = 4,
		ID_TYPE_RAYTRACING_LIST = 5,
		ID_TYPE_MAX,
		ID_BASE_SHIFT = 58, // 5 bits for ID types.
		ID_MASK = (ID_BASE_SHIFT - 1),
	};

private:
	HashMap<RID, HashSet<RID>> dependency_map; // IDs to IDs that depend on it.
	HashMap<RID, HashSet<RID>> reverse_dependency_map; // Same as above, but in reverse.
	HashSet<RID> resource_frees_in_progress; // Accessed only on the render thread.

	void _add_dependency(RID p_id, RID p_depends_on);
	void _remove_dependency(RID p_id, RID p_depends_on);
	bool _free_dependencies(RID p_id, const MutexLock<Mutex> &p_outer_lock);

private:
	/***************************/
	/**** BUFFER MANAGEMENT ****/
	/***************************/

	// These are temporary buffers on CPU memory that hold
	// the information until the CPU fetches it and places it
	// either on GPU buffers, or images (textures). It ensures
	// updates are properly synchronized with whatever the
	// GPU is doing.
	//
	// The logic here is as follows, only 3 of these
	// blocks are created at the beginning (one per frame)
	// they can each belong to a frame (assigned to current when
	// used) and they can only be reused after the same frame is
	// recycled.
	//
	// When CPU requires to allocate more than what is available,
	// more of these buffers are created. If a limit is reached,
	// then a fence will ensure will wait for blocks allocated
	// in previous frames are processed. If that fails, then
	// another fence will ensure everything pending for the current
	// frame is processed (effectively stalling).
	//
	// See the comments in the code to understand better how it works.

	enum StagingRequiredAction {
		STAGING_REQUIRED_ACTION_NONE,
		STAGING_REQUIRED_ACTION_FLUSH_AND_STALL_ALL,
		STAGING_REQUIRED_ACTION_STALL_PREVIOUS,
	};

	struct StagingBufferBlock {
		RDD::BufferID driver_id;
		uint64_t frame_used = 0;
		uint32_t fill_amount = 0;
		uint8_t *data_ptr = nullptr;
	};

	struct StagingBuffers {
		Vector<StagingBufferBlock> blocks;
		int current = 0;
		uint32_t block_size = 0;
		uint64_t max_size = 0;
		BitField<RDD::BufferUsageBits> usage_bits = {};
		bool used = false;
	};

	Error _staging_buffer_allocate(StagingBuffers &p_staging_buffers, uint32_t p_amount, uint32_t p_required_align, uint32_t &r_alloc_offset, uint32_t &r_alloc_size, StagingRequiredAction &r_required_action, bool p_can_segment = true);
	Error _staging_buffer_execute_required_action(StagingBuffers &p_staging_buffers, StagingRequiredAction p_required_action);
	Error _insert_staging_block(StagingBuffers &p_staging_buffers);
	void _trim_idle_staging_buffers(bool p_force = false);
	std::atomic<bool> memory_pressure_trim_pending{ false };

	StagingBuffers upload_staging_buffers;
	StagingBuffers download_staging_buffers;

	std::atomic<uint64_t> next_backing_serial = 1;
	uint64_t _reserve_backing_serial();
	uint64_t next_qualification_object_serial = 1;
	uint64_t next_qualification_free_event = 1;
	uint64_t qualification_free_event_reservations = 0;
	uint64_t next_qualification_frame_epoch = 1;
	bool qualification_retiring = false;
	bool qualification_recording = false;
	GDExtensionDeviceExit::ProductionRequest *production_recording_request = nullptr;
	struct ProductionResourceValidationCache {
		const GDExtensionDeviceExit::ProductionRequest *request = nullptr;
		uint64_t request_serial = 0;
		uint64_t frame_serial = 0;
		uint64_t permission_epoch = 0;
		uint64_t anchor_ordinal = UINT64_MAX;
		uint32_t resource_count = 0;
		uint8_t anchor_output_state = 0;
		bool prepared_upload_before_acquire = false;
		bool valid = false;
		LocalVector<uint32_t> index_dependent_slots;
		struct SlotEntry {
			uint64_t rid_id = 0;
			uint32_t slot_index = 0;
		};
		LocalVector<SlotEntry> rid_to_slot;
		LocalVector<uint32_t> canonical_slots;
		uint32_t rid_mask = 0;
		bool rid_index_valid = false;
		bool rid_index_active = false;
		void invalidate() {
			valid = false;
			rid_index_valid = false;
			rid_index_active = false;
			canonical_slots.clear();
		}
	};
	ProductionResourceValidationCache production_resource_validation_cache;
	RID production_mq_permitted_framebuffer;
	RID production_mq_permitted_readback_ssbo;
	RID production_curve_lut_zero_buffer;
	RID production_record_ring_stats_scratch_buffer;
	RID production_record_ring_payload_scratch_buffer;
	bool _production_resource_permitted(RID);
	bool _production_resource_slot_permitted(const GDExtensionDeviceExit::ProductionResourceSlot &p_slot, RID p_rid);
	Error _native_settle_transfer_worker(RID p_rid);
	Error _production_disposal_attach_owned(GDExtensionDeviceExit::ProductionDisposalUse &r_use, GDExtensionDeviceExit::ProductionRequest &p_request, RID p_rid);
	Error _production_mq_prepare_readback_buffer(RID p_buffer);
	Error _production_prepare_static_sentinel_buffer(RID p_buffer, uint32_t p_expected_bytes);
	Error _production_get_or_create_zero_scratch_buffer(RID &r_slot, uint32_t p_bytes, RID &r_buffer);
	Error _production_get_or_create_curve_lut_zero_buffer(RID &r_buffer);
	Error _production_get_or_create_record_ring_scratch_buffers(RID &r_stats_buffer, RID &r_payload_buffer);
	bool _shader_reflects_readonly_storage_binding(RID p_shader, uint32_t p_set, uint32_t p_binding);
	uint32_t _shader_get_uniform_set_format(RID p_shader, uint32_t p_set);
	Error _production_mq_record_depth_copy(RID p_depth_tex, RID p_dst_ssbo, RDG::RecordHandle &r_handle);
	bool _production_output_raster_permitted(RID);
	Error _production_output_read_record(::RendererRD::ExternalPacketBinding &, DrawListID, const void *, uint32_t);
	Error _production_output_replay_adopted_record(::RendererRD::ExternalOutputOwner &, uint32_t, const ::RendererRD::ExternalPipelinePreparation &, uint32_t, DrawListID, const void *, uint32_t);
	Error _production_output_empty_read_record(::RendererRD::ExternalPacketBinding &, DrawListID);
	Error _production_output_reads_close();
	Error _production_output_reads_close(bool p_blocking);
	struct ProductionOutputRasterRecording {
		::RendererRD::ExternalOutputOwner *owner = nullptr;
		uint32_t read = UINT32_MAX;
		GDExtensionDeviceExit::ProductionRequest *request = nullptr;
		RDG::RecordHandle begin;
		uint64_t groups[5] = {};
		RID storage_reads[5];
		bool replay_adopted = false;
		uint32_t replay_slot = UINT32_MAX;
	} production_output_raster_recording;
	struct ProductionOutputFastRefreshEntry {
		const ::RendererRD::ExternalOutputOwner *owner = nullptr;
		uint32_t slot_index = UINT32_MAX;
		uint64_t lease_serial = 0;
		const GDExtensionDeviceExit::ProductionRequest *request = nullptr;
		uint64_t request_serial = 0;
		uint64_t pin_serial = 0;
		uint64_t owned_group = 0;
	};
	struct ProductionOutputFastRefreshScope {
		static constexpr uint32_t INLINE_CAPACITY = 128;
		static constexpr uint32_t INDEX_THRESHOLD = 4;
		struct HashSlot {
			uint32_t gen = 0;
			uint32_t entry_index = 0;
		};
		ProductionOutputFastRefreshEntry inline_entries[INLINE_CAPACITY];
		LocalVector<ProductionOutputFastRefreshEntry> overflow_entries;
		LocalVector<HashSlot> perm_table;
		LocalVector<HashSlot> owner_table;
		uint32_t table_mask = 0;
		uint32_t index_gen = 0;
		uint32_t count = 0;
		bool active = false;
		bool index_built = false;
		// BUG-85B: Narrow RT-only flag authorizing live !use_closed auxiliary
		// qualification resources inside a non-cleanup frozen record callback
		// while production_recording_request == nullptr.
		bool aux_pre_append_active = false;

		static _FORCE_INLINE_ uint64_t _mix64(uint64_t p_x) {
			p_x ^= p_x >> 30;
			p_x *= 0xbf58476d1ce4e5b9ull;
			p_x ^= p_x >> 27;
			p_x *= 0x94d049bb133111ebull;
			p_x ^= p_x >> 31;
			return p_x;
		}
		static _FORCE_INLINE_ uint32_t _hash_permission(const GDExtensionDeviceExit::ProductionRequest *p_request, uint64_t p_request_serial, uint64_t p_pin_serial, uint64_t p_owned_group) {
			uint64_t h = _mix64(p_pin_serial ^ 0x9e3779b97f4a7c15ull);
			h ^= _mix64(p_owned_group + 0x517cc1b727220a95ull);
			h ^= _mix64(p_request_serial + (uint64_t(reinterpret_cast<uintptr_t>(p_request)) >> 3));
			return uint32_t(h ^ (h >> 32));
		}
		static _FORCE_INLINE_ uint32_t _hash_owner_slot(const ::RendererRD::ExternalOutputOwner *p_owner, uint32_t p_slot_index) {
			uint64_t h = _mix64(uint64_t(reinterpret_cast<uintptr_t>(p_owner)) ^ (uint64_t(p_slot_index) * 0x9e3779b97f4a7c15ull));
			return uint32_t(h ^ (h >> 32));
		}
		void _insert_perm_index(const ProductionOutputFastRefreshEntry &p_entry, uint32_t p_idx) {
			uint32_t slot = _hash_permission(p_entry.request, p_entry.request_serial, p_entry.pin_serial, p_entry.owned_group) & table_mask;
			while (perm_table[slot].gen == index_gen) {
				slot = (slot + 1u) & table_mask;
			}
			perm_table[slot].gen = index_gen;
			perm_table[slot].entry_index = p_idx;
		}
		void _insert_owner_index(const ProductionOutputFastRefreshEntry &p_entry, uint32_t p_idx) {
			uint32_t slot = _hash_owner_slot(p_entry.owner, p_entry.slot_index) & table_mask;
			while (owner_table[slot].gen == index_gen) {
				slot = (slot + 1u) & table_mask;
			}
			owner_table[slot].gen = index_gen;
			owner_table[slot].entry_index = p_idx;
		}
		void _rebuild_indices() {
			uint32_t cap = perm_table.size();
			uint32_t needed = 64u;
			while (needed < count * 2u + 16u) {
				needed <<= 1u;
			}
			if (cap < needed) {
				perm_table.resize(needed);
				owner_table.resize(needed);
				for (uint32_t i = cap; i < needed; ++i) {
					perm_table[i] = HashSlot();
					owner_table[i] = HashSlot();
				}
				cap = needed;
			}
			table_mask = cap - 1u;
			++index_gen;
			if (unlikely(index_gen == 0u)) {
				for (uint32_t i = 0; i < cap; ++i) {
					perm_table[i].gen = 0u;
					owner_table[i].gen = 0u;
				}
				index_gen = 1u;
			}
			for (uint32_t i = 0; i < count; ++i) {
				const ProductionOutputFastRefreshEntry &e = entry_at(i);
				_insert_perm_index(e, i);
				_insert_owner_index(e, i);
			}
			index_built = true;
		}

		void clear() {
			count = 0;
			active = false;
			index_built = false;
			if (!overflow_entries.is_empty()) {
				overflow_entries.clear();
			}
		}
		void set_single(const ProductionOutputFastRefreshEntry &p_entry) {
			count = 1;
			inline_entries[0] = p_entry;
			if (!overflow_entries.is_empty()) {
				overflow_entries.clear();
			}
			index_built = false;
			active = true;
		}
		void push(const ProductionOutputFastRefreshEntry &p_entry) {
			if (!index_built) {
				for (uint32_t i = 0; i < count; ++i) {
					ProductionOutputFastRefreshEntry &existing = entry_at(i);
					if (existing.owner == p_entry.owner && existing.slot_index == p_entry.slot_index) {
						existing = p_entry;
						active = true;
						return;
					}
				}
				if (count < INLINE_CAPACITY) {
					inline_entries[count++] = p_entry;
				} else {
					overflow_entries.push_back(p_entry);
					++count;
				}
				active = true;
				if (count > INDEX_THRESHOLD) {
					_rebuild_indices();
				}
				return;
			}
			uint32_t oslot = _hash_owner_slot(p_entry.owner, p_entry.slot_index) & table_mask;
			while (owner_table[oslot].gen == index_gen) {
				const uint32_t idx = owner_table[oslot].entry_index;
				ProductionOutputFastRefreshEntry &existing = entry_at(idx);
				if (existing.owner == p_entry.owner && existing.slot_index == p_entry.slot_index) {
					const bool perm_changed = (existing.request != p_entry.request ||
							existing.request_serial != p_entry.request_serial ||
							existing.pin_serial != p_entry.pin_serial ||
							existing.owned_group != p_entry.owned_group);
					existing = p_entry;
					if (perm_changed) {
						_rebuild_indices();
					}
					active = true;
					return;
				}
				oslot = (oslot + 1u) & table_mask;
			}
			const uint32_t new_idx = count;
			if (count < INLINE_CAPACITY) {
				inline_entries[count++] = p_entry;
			} else {
				overflow_entries.push_back(p_entry);
				++count;
			}
			active = true;
			if (count * 2u >= table_mask + 1u) {
				_rebuild_indices();
			} else {
				owner_table[oslot].gen = index_gen;
				owner_table[oslot].entry_index = new_idx;
				_insert_perm_index(p_entry, new_idx);
			}
		}
		bool matches_permission(const GDExtensionDeviceExit::ProductionRequest *p_request, uint64_t p_request_serial, uint64_t p_pin_serial, uint64_t p_owned_group) const {
			if (!active || count == 0u) {
				return false;
			}
			if (!index_built) {
				for (uint32_t i = 0; i < count; ++i) {
					const ProductionOutputFastRefreshEntry &entry = entry_at(i);
					if (p_request == entry.request &&
							p_request_serial == entry.request_serial &&
							p_pin_serial == entry.pin_serial &&
							p_owned_group == entry.owned_group) {
						return true;
					}
				}
				return false;
			}
			uint32_t slot = _hash_permission(p_request, p_request_serial, p_pin_serial, p_owned_group) & table_mask;
			while (perm_table[slot].gen == index_gen) {
				const ProductionOutputFastRefreshEntry &entry = entry_at(perm_table[slot].entry_index);
				if (p_request == entry.request &&
						p_request_serial == entry.request_serial &&
						p_pin_serial == entry.pin_serial &&
						p_owned_group == entry.owned_group) {
					return true;
				}
				slot = (slot + 1u) & table_mask;
			}
			return false;
		}
		bool contains_owner(const ::RendererRD::ExternalOutputOwner *p_owner, uint32_t p_slot_index) const {
			if (!active || count == 0u || !p_owner) {
				return false;
			}
			if (!index_built) {
				for (uint32_t i = 0; i < count; ++i) {
					const ProductionOutputFastRefreshEntry &entry = entry_at(i);
					if (entry.owner == p_owner && entry.slot_index == p_slot_index) {
						return true;
					}
				}
				return false;
			}
			uint32_t slot = _hash_owner_slot(p_owner, p_slot_index) & table_mask;
			while (owner_table[slot].gen == index_gen) {
				const ProductionOutputFastRefreshEntry &entry = entry_at(owner_table[slot].entry_index);
				if (entry.owner == p_owner && entry.slot_index == p_slot_index) {
					return true;
				}
				slot = (slot + 1u) & table_mask;
			}
			return false;
		}
		const ProductionOutputFastRefreshEntry &entry_at(uint32_t p_index) const {
			return p_index < INLINE_CAPACITY ? inline_entries[p_index] : overflow_entries[p_index - INLINE_CAPACITY];
		}
		ProductionOutputFastRefreshEntry &entry_at(uint32_t p_index) {
			return p_index < INLINE_CAPACITY ? inline_entries[p_index] : overflow_entries[p_index - INLINE_CAPACITY];
		}
		void remove_owner(const ::RendererRD::ExternalOutputOwner *p_owner, uint32_t p_slot_index = UINT32_MAX) {
			if (!active || !p_owner || count == 0) {
				return;
			}
			uint32_t dst = 0;
			for (uint32_t src = 0; src < count; ++src) {
				const ProductionOutputFastRefreshEntry &entry = entry_at(src);
				const bool match = (entry.owner == p_owner) && (p_slot_index == UINT32_MAX || entry.slot_index == p_slot_index);
				if (!match) {
					if (dst != src) {
						entry_at(dst) = entry;
					}
					++dst;
				}
			}
			count = dst;
			if (count <= INLINE_CAPACITY) {
				if (!overflow_entries.is_empty()) {
					overflow_entries.clear();
				}
			} else {
				overflow_entries.resize(count - INLINE_CAPACITY);
			}
			active = (count > 0);
			if (count <= INDEX_THRESHOLD) {
				index_built = false;
			} else if (index_built) {
				_rebuild_indices();
			}
		}
	} production_output_fast_refresh;
	bool _production_output_fast_refresh_buffer_permitted(RID p_rid) const;
	::RendererRD::ExternalOutputOwner *production_output_list_head_owner = nullptr;
	uint32_t production_output_list_head_read = UINT32_MAX, production_output_list_reads = 0;
	GDExtensionDeviceExit::CheckedRecordAppend _record_source_dispatch(const GDExtensionDeviceExit::OriginalOperationIdentity &, ComputeListID, uint32_t, uint32_t, uint32_t, const void * = nullptr, uint32_t = 0);
	GDExtensionDeviceExit::CheckedRecordAppend _record_source_buffer_copy(const GDExtensionDeviceExit::OriginalOperationIdentity &, RID, RID, uint32_t, uint32_t, uint32_t);
	GDExtensionDeviceExit::CheckedRecordAppend _record_source_buffer_upload(const GDExtensionDeviceExit::OriginalOperationIdentity &, RID, uint32_t, uint32_t, const void *, GDExtensionDeviceExit::BufferUploadSourceCapture &);
	struct SourceDrawAppendResult;
	SourceDrawAppendResult _record_source_draw_indirect(const GDExtensionDeviceExit::OriginalOperationIdentity &, DrawListID, bool, RID, uint32_t, uint32_t, uint32_t);
	RDG::RecordHandle _compute_list_end_recorded();
	RDG::RecordHandle _compute_list_dispatch_recorded(ComputeListID p_list, uint32_t p_x, uint32_t p_y, uint32_t p_z);
	Error _qualification_maintenance();
	bool _qualification_resource_busy(RID p_rid);
	Error _qualification_pin_resources(GDExtensionDeviceExit::QualificationTicket *p_ticket, const LocalVector<RID> &p_resources);
	void _qualification_unpin_resources(GDExtensionDeviceExit::QualificationTicket *p_ticket);
	Error _qualification_admit_frame_ticket(GDExtensionDeviceExit::QualificationTicket *p_ticket);
	Error _qualification_admit_worker(uint32_t p_worker, uint64_t p_operation, const RDD::QueueCallReport &p_prefix, uint32_t p_future);
	Error _qualification_admit_extra_main(uint32_t p_slots);
	Error _qualification_activate_cleanup_credits();
	Error _qualification_prepare_free(RID p_rid);
	void _qualification_defer_free(RID p_rid);
	void _qualification_retry_deferred_frees();
	LocalVector<RID> qualification_deferred_frees;

	Error _qualification_admit_native_serials(const uint64_t *p_serials, uint32_t p_count, uint32_t p_worker, bool p_copy = false);
	void _qualification_cancel_native_serials(const uint64_t *p_serials, uint32_t p_count, uint32_t p_worker, bool p_copy = false);
	bool _qualification_capture_hidden_source(const RDD::QueueCallReport &p_report);
	struct QualificationSourceAdmissionScope {
		RenderingDevice &rd;
		uint32_t worker;
		RDD::NativeSourceAdmission admission;
		RDD::NativeSourceAdmissionScope scope;
		QualificationSourceAdmissionScope(RenderingDevice &p_rd, uint32_t p_worker = UINT32_MAX) : rd(p_rd), worker(p_worker), admission{ this, admit, cancel, OK, capture_hidden, can_block }, scope(admission) {}
		static Error admit(void *p_owner, const uint64_t *p_serials, uint32_t p_count, bool p_copy) {
			auto &self = *static_cast<QualificationSourceAdmissionScope *>(p_owner);
			return self.rd._qualification_admit_native_serials(p_serials, p_count, self.worker, p_copy);
		}
		static bool can_block(void *p_owner);
		static bool capture_hidden(void *p_owner, const RDD::QueueCallReport &p_report) {
			return static_cast<QualificationSourceAdmissionScope *>(p_owner)->rd._qualification_capture_hidden_source(p_report);
		}
		static void cancel(void *p_owner, const uint64_t *p_serials, uint32_t p_count, bool p_copy) {
			auto &self = *static_cast<QualificationSourceAdmissionScope *>(p_owner);
			self.rd._qualification_cancel_native_serials(p_serials, p_count, self.worker, p_copy);
		}
	};
	void _qualification_add_frame_ticket(GDExtensionDeviceExit::QualificationTicket *p_ticket);
	void _qualification_seal_tickets();
	void _qualification_issue_tickets(uint32_t p_slot, const RDD::QueueCallReport &p_report, Error p_error);
	void _qualification_issue_tickets_locked(uint32_t p_slot, const RDD::QueueCallReport &p_report, Error p_error);
	Error _qualification_retain_tickets(uint32_t p_frame);
	Error _qualification_poll_tickets(uint32_t p_frame);
	Error _qualification_poll_tickets(uint32_t p_frame, bool p_nonblocking);
	void _qualification_return_frame_tickets(uint32_t p_frame);
	std::atomic<bool> qualification_frame_advance_pending{ false };
	Error _qualification_enqueue(GDExtensionDeviceExit::QualificationPhysicalReturn *p_cell);
	bool _qualification_free_event_available(bool p_reserved) const;
	bool _qualification_reserve_free_event(GDExtensionDeviceExit::QualificationPhysicalReturn *p_cell);
	void _qualification_release_free_event(GDExtensionDeviceExit::QualificationPhysicalReturn *p_cell);
	void _qualification_freed(GDExtensionDeviceExit::QualificationPhysicalReturn *p_cell);
	RID _qualification_storage_create(uint32_t p_bytes, GDExtensionDeviceExit::QualificationPhysicalReturn *p_cell);

	struct Buffer {
		GDExtensionDeviceExit::ProductionDisposalUse *production_disposal_uses = nullptr;
		uint32_t native_immutable_holds = 0;
		bool native_immutable_retire_requested = false;
		bool native_external_access = false;
		NativeDisposalWitness native_disposal;
		uint64_t native_disposal_rid = 0;
		uint32_t qualification_users = 0;
		GDExtensionDeviceExit::QualificationPhysicalReturn *qualification_return = nullptr;
		uint64_t backing_serial = 0;
		RDD::BufferID driver_id;
#if defined(TESTS_ENABLED) && (defined(MODULE_SKINNED_MESH_CAPTURE_TESTS_ENABLED) || defined(MODULE_PARTICLES_RUNTIME_TESTS_ENABLED))
		uint64_t capture_test_allocation_serial = 0;
#endif
		uint32_t size = 0;
		BitField<RDD::BufferUsageBits> usage = {};
		RDD::MemoryAllocationType alloc_type = {};
		RDG::ResourceTracker *draw_tracker = nullptr;
		int32_t transfer_worker_index = -1;
		uint64_t transfer_worker_operation = 0;
	};

	RDD::MemoryAllocationType _get_buffer_alloc_type(bool p_has_initial_data, Thread::ID p_thread_id) const;

	Buffer *_get_buffer_from_owner(RID p_buffer);
	Buffer *_production_output_storage_buffer(RID p_buffer);
	Error _buffer_initialize(Buffer *p_buffer, Span<uint8_t> p_data, uint32_t p_required_align = 32);

	void update_perf_report();
	// Flag for batching descriptor sets.
	bool descriptor_set_batching = true;
	// Cached immutable driver API traits queried once during initialize().
	bool driver_honors_pipeline_barriers = true;
	uint64_t driver_shader_change_invalidation = 0;
	// When true, the final draw call that copies our offscreen result into the Swapchain is put into its
	// own cmd buffer, so that the whole rendering can start early instead of having to wait for the
	// swapchain semaphore to be signaled (which causes bubbles).
	bool split_swapchain_into_its_own_cmd_buffer = true;
	uint32_t gpu_copy_count = 0;
	uint32_t direct_copy_count = 0;
	uint32_t copy_bytes_count = 0;
	uint32_t prev_gpu_copy_count = 0;
	uint32_t prev_copy_bytes_count = 0;

	RID_Owner<Buffer, true> uniform_buffer_owner;
	RID_Owner<Buffer, true> storage_buffer_owner;
	RID_Owner<Buffer, true> texture_buffer_owner;

	class BufferGetDataResult : public RefCounted {
	public:
		// Owned storage for one raw async request across internal staging flushes.
		// Copy identities are observations, not authenticated completion proof.
		struct CopyRecord {
			RDG::RecordHandle handle;
			RDD::BufferID source;
			RDD::BufferID destination;
			RDD::BufferCopyRegion region;
			bool mapping_sealed = false;
			RDG::RecordMappingState mapping = RDG::RecordMappingState::Pending;
			uint32_t command_slot = UINT32_MAX;
			RDD::CommandBufferID command_buffer;
			bool issue_attempted = false;
			Error queue_error = OK;
			RDD::QueueCallReport issue_report = {};
		};
		PackedByteArray bytes;
		LocalVector<CopyRecord> copies;
		uint32_t completed_size = 0;
		uint32_t issued_size = 0;
		uint64_t request_serial = 0;
		// Captured from the original buffer at the first actual copy append.
		// Continuations must retain this same request/backing/range association.
		uint64_t source_backing_serial = 0;
		uint32_t source_offset = 0;
		uint32_t source_size = 0;
		Error error = OK;
		int64_t native_code = 0;
		bool delivered = false;
		bool qualification_owned = false;
	};

	Error _buffer_get_data_async(RID, const Callable &, uint32_t, uint32_t, const Ref<BufferGetDataResult> &p_owned = {}, GDExtensionDeviceExit::BufferReadbackSourceCapture *p_capture = nullptr);

	struct BufferGetDataRequest {
		RID buffer;
		uint32_t frame_local_index = 0;
		uint32_t frame_local_count = 0;
		Callable callback;
		uint32_t size = 0;
		uint32_t result_offset = 0;
		uint32_t max_command_slot = UINT32_MAX;
		bool final_segment = true;
		Ref<BufferGetDataResult> result;
		GDExtensionDeviceExit::BufferReadbackSourceCapture *capture = nullptr;
	};

	struct QualificationUploadProgress {
		struct Segment {
			RDG::RecordHandle handle;
			uint32_t begin = 0, end = 0;
		};
		LocalVector<Segment> segments;
		uint32_t consumed = 0, max_segments = 0;
	};
	Error _buffer_update(Buffer *p_buffer, RID p_buffer_id, uint32_t p_offset, uint32_t p_size, const void *p_data, QualificationUploadProgress *p_progress = nullptr, GDExtensionDeviceExit::BufferUploadSourceCapture *p_source = nullptr, bool p_allow_held_material_ubo = false);

	enum class NativeAppendEffect : uint8_t {
		NoNewEffect,
		NativePrefixOnly,
		Recorded,
		Unknown,
	};
	struct NativeTransferDependency {
		uint32_t worker = 0;
		uint64_t operation = 0;
	};
	struct CopyAppendResult {
		Error error = OK;
		NativeAppendEffect effect = NativeAppendEffect::NoNewEffect;
		RDG::RecordHandle copy_handle;
		NativeTransferDependency transfers[2];
		uint32_t transfer_count = 0;
		bool destination_became_mutable = false;
		CopyAppendResult(Error p_error = OK) : error(p_error) {}
	};
	enum class DrawCaptureProfile : uint8_t {
		ProceduralTriangle,
		GeometryDirect,
		GeometryPrepared,
	};
	struct DrawAppendResult {
		Error error = OK;
		NativeAppendEffect effect = NativeAppendEffect::NoNewEffect;
		RDG::RecordHandle draw_handle;
		// At most one preparation and one bind per original uniform set.
		static constexpr uint32_t PREFIX_CAPACITY = 32;
		RDG::RecordHandle prefix_handles[PREFIX_CAPACITY];
		uint32_t prefix_count = 0;
		bool capture_complete = false;
		NativeTransferDependency transfer;
		bool has_transfer = false;
		DrawAppendResult failure(Error p_error) const {
			DrawAppendResult result = *this;
			result.error = p_error;
			return result;
		}
	};
	// CPU binding acceptance is distinct from a native graph instruction.
	// Uniform sets remain deferred state; VA/IA capture the actual bind append.
	struct BindAppendResult {
		Error error = OK;
		NativeAppendEffect effect = NativeAppendEffect::NoNewEffect;
		RDG::RecordHandle bind_handle;
		uint32_t transfer_count = 0;
		bool state_accepted = false;
		bool state_changed = false;
		bool capture_complete = false;
		BindAppendResult failure(Error p_error) const {
			BindAppendResult result = *this;
			result.error = p_error;
			return result;
		}
	};
	BindAppendResult _draw_list_bind_uniform_set_recorded(DrawListID p_list, RID p_uniform_set, uint32_t p_index, bool p_capture = true, NativeTransferDependency *p_transfers = nullptr, uint32_t p_transfer_capacity = 0);
	BindAppendResult _draw_list_bind_vertex_array_recorded(DrawListID p_list, RID p_vertex_array, NativeTransferDependency *p_transfers, uint32_t p_transfer_capacity, bool p_capture = true);
	BindAppendResult _draw_list_bind_index_array_recorded(DrawListID p_list, RID p_index_array, NativeTransferDependency *p_transfers, uint32_t p_transfer_capacity, bool p_capture = true);
	bool _draw_list_usage_conflicts(const RDG::ResourceTracker *p_tracker, RDG::ResourceUsage p_usage) const;
	// Mechanical original-owner join only; all native prefix and transfer facts
	// stay attached for the packet owner even when the draw itself is refused.
	struct SourceDrawAppendResult {
		GDExtensionDeviceExit::CheckedRecordAppend observed;
		DrawAppendResult native;
	};
	struct DrawListBeginResult {
		Error error = OK;
		NativeAppendEffect effect = NativeAppendEffect::NoNewEffect;
		DrawListID list = INVALID_ID;
		RDG::RecordHandle begin_handle;
		RDG::RecordHandle clear_handle;
		RDG::RecordHandle preparation_handles[1];
		uint32_t preparation_count = 0;
		RDG::RecordHandle prefix_handles[2];
		uint32_t prefix_count = 0;
		bool capture_complete = false;
		DrawListBeginResult failure(Error p_error) const {
			DrawListBeginResult result = *this;
			result.error = p_error;
			return result;
		}
	};
	DrawListBeginResult _draw_list_begin_recorded(RID p_framebuffer, uint32_t p_draw_flags_bits, VectorView<Color> p_clear_color_values, float p_clear_depth_value, uint32_t p_clear_stencil_value, const Rect2 &p_region, uint32_t p_breadcrumb, bool p_capture = true);
	DrawAppendResult _draw_list_bind_render_pipeline_recorded(DrawListID p_list, RID p_render_pipeline, bool p_capture = true);
	DrawAppendResult _draw_list_set_push_constant_recorded(DrawListID p_list, const void *p_data, uint32_t p_data_size, bool p_capture = true);
	DrawAppendResult _draw_list_draw_recorded(DrawListID p_list, bool p_use_indices, uint32_t p_instances, uint32_t p_procedural_vertices, bool p_capture = true, DrawCaptureProfile p_profile = DrawCaptureProfile::ProceduralTriangle);
	DrawAppendResult _draw_list_draw_geometry_direct_recorded(DrawListID p_list, bool p_use_indices, uint32_t p_instances = 1);
	DrawAppendResult _draw_list_draw_geometry_prepared_recorded(DrawListID p_list, bool p_use_indices, uint32_t p_instances = 1);
	DrawAppendResult _draw_list_enable_scissor_recorded(DrawListID p_list, const Rect2 &p_rect, bool p_capture = true);
	DrawAppendResult _draw_list_end_recorded(bool p_capture = true);
	CopyAppendResult _buffer_copy_recorded(RID p_src_buffer, RID p_dst_buffer, uint32_t p_src_offset, uint32_t p_dst_offset, uint32_t p_size);
	DrawAppendResult _draw_list_draw_indirect_recorded(DrawListID p_list, bool p_use_indices, RID p_buffer, uint32_t p_offset, uint32_t p_draw_count, uint32_t p_stride, bool p_capture = true);

public:
	Error buffer_copy_to_texture(RID p_buffer, RID p_texture, uint32_t p_row_pitch);

	// Core physical retention only: no source, packet, window or Runtime grant.
	class NativeImmutableHold {
		friend class RenderingDevice;
		friend class GDExtensionDeviceExit::Registry;
		friend class RendererRD::MaterialStorage;
#ifdef TESTS_ENABLED
		friend class TestNativeDisposalAccess;
#endif
		RID material_origin;
		uint64_t material_origin_generation = 0;
		RenderingDevice *device = nullptr;
		Vector<RID> resources;
		// Small original source holds live entirely in their quoted owner row.
		RID inline_resources[3];
		uint32_t inline_count = 0;
		bool pins_returned = false;
		uint32_t pipeline_borrowers = 0;
		Span<const RID> _resource_span() const {
			return inline_count ? Span<const RID>(inline_resources, inline_count) : Span<const RID>(resources.ptr(), resources.size());
		}
		void _clear_resources() {
			for (RID &rid : inline_resources) {
				rid = RID();
			}
			inline_count = 0;
			resources.clear();
		}

	public:
		NativeImmutableHold() = default;
		NativeImmutableHold(const NativeImmutableHold &) = delete;
		NativeImmutableHold &operator=(const NativeImmutableHold &) = delete;
		NativeImmutableHold(NativeImmutableHold &&other) { *this = static_cast<NativeImmutableHold &&>(other); }
		NativeImmutableHold &operator=(NativeImmutableHold &&other) {
			if (this == &other) {
				return *this;
			}
			CRASH_COND(device || pipeline_borrowers || other.pipeline_borrowers);
			device = other.device;
			resources = static_cast<Vector<RID> &&>(other.resources);
			inline_count = other.inline_count;
			for (uint32_t i = 0; i < 3; ++i) {
				inline_resources[i] = other.inline_resources[i];
				other.inline_resources[i] = RID();
			}
			other.inline_count = 0;
			pins_returned = other.pins_returned;
			material_origin = other.material_origin;
			material_origin_generation = other.material_origin_generation;
			other.material_origin = RID();
			other.material_origin_generation = 0;
			other.device = nullptr;
			other.pins_returned = false;
			return *this;
		}
		~NativeImmutableHold() { CRASH_COND(device || pipeline_borrowers); } // Original owner must explicitly return it.
		bool is_valid() const { return device && !pins_returned; }
		bool is_active() const { return device != nullptr; }
	};
	// Bound only by the original private Mesh directory capture transaction.
	// The numeric projections cannot create custody; the actual accepted group
	// retains the physical shares and the same original output pin retains it.
	class NativeOutputGroupBinding {
		friend class RenderingDevice;
		friend class RendererRD::MeshStorage;
		uint64_t registry_instance = 0, request_serial = 0, pin_serial = 0, group_serial = 0;

	public:
		NativeOutputGroupBinding() = default;
		NativeOutputGroupBinding(const NativeOutputGroupBinding &) = delete;
		NativeOutputGroupBinding &operator=(const NativeOutputGroupBinding &) = delete;
		NativeOutputGroupBinding(NativeOutputGroupBinding &&other) { *this = static_cast<NativeOutputGroupBinding &&>(other); }
		NativeOutputGroupBinding &operator=(NativeOutputGroupBinding &&other) {
			if (this != &other) {
				CRASH_COND(group_serial);
				registry_instance = other.registry_instance;
				request_serial = other.request_serial;
				pin_serial = other.pin_serial;
				group_serial = other.group_serial;
				other.registry_instance = other.request_serial = other.pin_serial = other.group_serial = 0;
			}
			return *this;
		}
		~NativeOutputGroupBinding() { CRASH_COND(group_serial); }
		bool is_empty() const { return group_serial == 0; }
	};
	Error native_immutable_hold_acquire(const VectorView<RID> &p_roots, NativeImmutableHold &r_hold, uint32_t p_max_resources = 256);
	Error native_immutable_hold_release(NativeImmutableHold &r_hold);
	bool native_immutable_is_render_thread() const;
	// A necessary native condition, never a grant by itself. The caller must
	// retain its original invocation, selected registration and lifetime guard.
	bool native_renderer_recording_window_available(bool p_original_compute_list_open = false) const {
		return native_immutable_is_render_thread() && driver && !native_immutable_device_escaped &&
				!draw_list.active && compute_list.active == p_original_compute_list_open && !raytracing_list.active &&
				!draw_graph.has_driver_callbacks() && !production_finalization_started.load(std::memory_order_acquire);
	}

	bool native_immutable_resource_is_held(RID p_rid) const;
	bool native_immutable_resource_is_retiring(RID p_rid) const;
	bool native_immutable_pipeline_matches_shader(RID p_pipeline, RID p_shader) const;
	bool native_immutable_uniform_set_matches_pipeline(RID p_set, RID p_pipeline, uint32_t p_set_index) const;
	Error buffer_copy(RID p_src_buffer, RID p_dst_buffer, uint32_t p_src_offset, uint32_t p_dst_offset, uint32_t p_size);
	/**
	 * @brief Updates the given GPU buffer at offset and size with the given CPU data.
	 * @remarks
	 *	Buffer update is queued into the render graph. The render graph will reorder this operation so
	 *	that it happens together with other buffer_update() in bulk and before rendering operations
	 *	(or compute dispatches) that need it.
	 *
	 *	This means that the following will not work as intended:
	 *	@code
	 *		buffer_update(buffer_a, ..., data_source_x, ...);
	 *		draw_list_draw(buffer_a);							// render data_render_x.
	 *		buffer_update(buffer_a, ..., data_source_y, ...);
	 *		draw_list_draw(buffer_a);							// render data_source_y.
	 *	@endcode
	 *
	 *	Because it will be *reordered* to become the following:
	 *	@code
	 *		buffer_update(buffer_a, ..., data_source_x, ...);
	 *		buffer_update(buffer_a, ..., data_source_y, ...);
	 *		draw_list_draw(buffer_a); // render data_source_y. <-- Oops! should be data_source_x
	 *		draw_list_draw(buffer_a); // render data_source_y.
	 *	@endcode
	 *
	 *	When p_skip_check = true, we will perform checks to prevent this situation from happening
	 *	(buffer_update must not be called while creating a draw or compute list).
	 *	Do NOT set it to false for user-facing public API because users had trouble understanding
	 *  this problem when manually creating draw lists.
	 *
	 *  Godot internally can set p_skip_check = true when it believes it will only update
	 *  the buffer once and it needs to be done while a draw/compute list is being created.
	 *
	 *  Important: The Vulkan & Metal APIs do not allow issuing copies while inside a RenderPass.
	 *  We can do it because Godot's render graph will reorder them.
	 *
	 * @param p_buffer		GPU buffer to update.
	 * @param p_offset		Offset in bytes (relative to p_buffer).
	 * @param p_size		Size in bytes of the data.
	 * @param p_data		CPU data to transfer to GPU.
	 *						Pointer can be deleted after buffer_update returns.
	 * @param p_skip_check	Must always be false for user-facing public API. See remarks.
	 * @return				Status result of the operation.
	 */
	Error buffer_update(RID p_buffer, uint32_t p_offset, uint32_t p_size, const void *p_data, bool p_skip_check = false);
	Error buffer_update_retained_material_ubo(RID p_buffer, uint32_t p_offset, uint32_t p_size, const void *p_data);
	Error buffer_clear(RID p_buffer, uint32_t p_offset, uint32_t p_size);
	Vector<uint8_t> buffer_get_data(RID p_buffer, uint32_t p_offset = 0, uint32_t p_size = 0); // This causes stall, only use to retrieve large buffers for saving.
	Error buffer_get_data_async(RID p_buffer, const Callable &p_callback, uint32_t p_offset = 0, uint32_t p_size = 0);
	uint64_t buffer_get_device_address(RID p_buffer);
	uint8_t *buffer_persistent_map_advance(RID p_buffer);
	void buffer_flush(RID p_buffer);

private:
	/******************/
	/**** CALLBACK ****/
	/******************/

public:
	enum CallbackResourceType {
		CALLBACK_RESOURCE_TYPE_TEXTURE,
		CALLBACK_RESOURCE_TYPE_BUFFER,
	};

	enum CallbackResourceUsage {
		CALLBACK_RESOURCE_USAGE_NONE,
		CALLBACK_RESOURCE_USAGE_COPY_FROM,
		CALLBACK_RESOURCE_USAGE_COPY_TO,
		CALLBACK_RESOURCE_USAGE_RESOLVE_FROM,
		CALLBACK_RESOURCE_USAGE_RESOLVE_TO,
		CALLBACK_RESOURCE_USAGE_UNIFORM_BUFFER_READ,
		CALLBACK_RESOURCE_USAGE_INDIRECT_BUFFER_READ,
		CALLBACK_RESOURCE_USAGE_TEXTURE_BUFFER_READ,
		CALLBACK_RESOURCE_USAGE_TEXTURE_BUFFER_READ_WRITE,
		CALLBACK_RESOURCE_USAGE_STORAGE_BUFFER_READ,
		CALLBACK_RESOURCE_USAGE_STORAGE_BUFFER_READ_WRITE,
		CALLBACK_RESOURCE_USAGE_VERTEX_BUFFER_READ,
		CALLBACK_RESOURCE_USAGE_INDEX_BUFFER_READ,
		CALLBACK_RESOURCE_USAGE_TEXTURE_SAMPLE,
		CALLBACK_RESOURCE_USAGE_STORAGE_IMAGE_READ,
		CALLBACK_RESOURCE_USAGE_STORAGE_IMAGE_READ_WRITE,
		CALLBACK_RESOURCE_USAGE_ATTACHMENT_COLOR_READ_WRITE,
		CALLBACK_RESOURCE_USAGE_ATTACHMENT_DEPTH_STENCIL_READ_WRITE,
		CALLBACK_RESOURCE_USAGE_ATTACHMENT_FRAGMENT_SHADING_RATE_READ,
		CALLBACK_RESOURCE_USAGE_ATTACHMENT_FRAGMENT_DENSITY_MAP_READ,
		CALLBACK_RESOURCE_USAGE_GENERAL,
		CALLBACK_RESOURCE_USAGE_ACCELERATION_STRUCTURE_READ,
		CALLBACK_RESOURCE_USAGE_ACCELERATION_STRUCTURE_READ_WRITE,
		CALLBACK_RESOURCE_USAGE_MAX
	};

	struct CallbackResource {
		RID rid;
		CallbackResourceType type = CALLBACK_RESOURCE_TYPE_TEXTURE;
		CallbackResourceUsage usage = CALLBACK_RESOURCE_USAGE_NONE;
	};

	Error driver_callback_add(RDD::DriverCallback p_callback, void *p_userdata, VectorView<CallbackResource> p_resources);

	/*****************/
	/**** TEXTURE ****/
	/*****************/

	// In modern APIs, the concept of textures may not exist;
	// instead there is the image (the memory pretty much,
	// the view (how the memory is interpreted) and the
	// sampler (how it's sampled from the shader).
	//
	// Texture here includes the first two stages, but
	// It's possible to create textures sharing the image
	// but with different views. The main use case for this
	// is textures that can be read as both SRGB/Linear,
	// or slices of a texture (a mipmap, a layer, a 3D slice)
	// for a framebuffer to render into it.

	struct Texture {
		NativeDisposalWitness native_disposal;
		uint64_t native_disposal_rid = 0;
		uint64_t native_disposal_serial = 0;
		GDExtensionDeviceExit::ProductionDisposalUse *production_disposal_uses = nullptr;
		uint32_t native_immutable_holds = 0;
		bool native_immutable_retire_requested = false;
		bool native_external_access = false;
		struct SharedFallback {
			uint32_t revision = 1;
			RDD::TextureID texture;
			RDG::ResourceTracker *texture_tracker = nullptr;
			RDD::BufferID buffer;
			RDG::ResourceTracker *buffer_tracker = nullptr;
			bool raw_reinterpretation = false;
		};

		RDD::TextureID driver_id;
		uint32_t qualification_users = 0;
		GDExtensionDeviceExit::QualificationPhysicalReturn *qualification_return = nullptr;

		TextureType type = TEXTURE_TYPE_MAX;
		DataFormat format = DATA_FORMAT_MAX;
		TextureSamples samples = TEXTURE_SAMPLES_MAX;
		TextureSliceType slice_type = TEXTURE_SLICE_MAX;
		Rect2i slice_rect;
		uint32_t width = 0;
		uint32_t height = 0;
		uint32_t depth = 0;
		uint32_t layers = 0;
		uint32_t mipmaps = 0;
		uint32_t usage_flags = 0;
		uint32_t base_mipmap = 0;
		uint32_t base_layer = 0;

		Vector<DataFormat> allowed_shared_formats;

		bool is_resolve_buffer = false;
		bool is_discardable = false;
		bool is_subsampled = false;
		bool has_initial_data = false;
		bool native_handle_exposed = false;
		bool pending_clear = false;

		BitField<RDD::TextureAspectBits> read_aspect_flags = {};
		BitField<RDD::TextureAspectBits> barrier_aspect_flags = {};
		bool bound = false; // Bound to framebuffer.
		RID owner;

		RDG::ResourceTracker *draw_tracker = nullptr;
		HashMap<Rect2i, RDG::ResourceTracker *> *slice_trackers = nullptr;
		SharedFallback *shared_fallback = nullptr;
		int32_t transfer_worker_index = -1;
		uint64_t transfer_worker_operation = 0;

		RDD::TextureSubresourceRange barrier_range() const {
			RDD::TextureSubresourceRange r;
			r.aspect = barrier_aspect_flags;
			r.base_mipmap = base_mipmap;
			r.mipmap_count = mipmaps;
			r.base_layer = base_layer;
			r.layer_count = layers;
			return r;
		}

		TextureFormat texture_format() const {
			TextureFormat tf;
			tf.format = format;
			tf.width = width;
			tf.height = height;
			tf.depth = depth;
			tf.array_layers = layers;
			tf.mipmaps = mipmaps;
			tf.texture_type = type;
			tf.samples = samples;
			tf.usage_bits = usage_flags;
			tf.shareable_formats = allowed_shared_formats;
			tf.is_resolve_buffer = is_resolve_buffer;
			tf.is_discardable = is_discardable;
			return tf;
		}
	};

	RID_Owner<Texture, true> texture_owner;
	uint32_t texture_upload_region_size_px = 0;
	uint32_t texture_download_region_size_px = 0;

	uint32_t _texture_layer_count(Texture *p_texture) const;
	uint32_t _texture_alignment(Texture *p_texture) const;
	static uint32_t _normalize_staging_region_size(int64_t p_size);
	Error _texture_initialize(RID p_texture, uint32_t p_layer, const Vector<uint8_t> &p_data, RDD::TextureLayout p_dst_layout, bool p_immediate_flush);
	Error _texture_update_internal(RID p_texture, uint32_t p_layer, const Vector<uint8_t> &p_data, bool p_skip_usage_check = false);
	void _texture_check_shared_fallback(Texture *p_texture);
	void _texture_update_shared_fallback(RID p_texture_rid, Texture *p_texture, bool p_for_writing);
	void _texture_free_shared_fallback(Texture *p_texture);
	void _texture_copy_shared(RID p_src_texture_rid, Texture *p_src_texture, RID p_dst_texture_rid, Texture *p_dst_texture);
	bool _texture_create_reinterpret_buffer(Texture *p_texture);
	Error _texture_check_pending_clear(RID p_texture_rid, Texture *p_texture);
	Error _texture_clear_color(RID p_texture_rid, Texture *p_texture, const Color &p_color, uint32_t p_base_mipmap, uint32_t p_mipmaps, uint32_t p_base_layer, uint32_t p_layers);
	Error _texture_clear_depth_stencil(RID p_texture_rid, Texture *p_texture, float p_depth, uint8_t p_stencil, uint32_t p_base_mipmap, uint32_t p_mipmaps, uint32_t p_base_layer, uint32_t p_layers);
	uint32_t _texture_vrs_method_to_usage_bits() const;
	void _texture_ensure_shareable_format(RID p_texture, const DataFormat &p_shareable_format);

	struct TextureGetDataResult : RefCounted {
		PackedByteArray bytes;
		Error error = OK;
		uint32_t issued_regions = 0;
		uint32_t completed_regions = 0;
		bool delivered = false;
	};

	struct TextureGetDataRequest {
		uint32_t frame_local_index = 0;
		uint32_t frame_local_count = 0;
		Callable callback;
		uint32_t width = 0;
		uint32_t height = 0;
		uint32_t depth = 0;
		uint32_t mipmaps = 0;
		RDD::DataFormat format = RDD::DATA_FORMAT_MAX;
		Ref<TextureGetDataResult> result;
		bool final_segment = true;
	};

public:
	struct TextureView {
		DataFormat format_override = DATA_FORMAT_MAX; // // Means, use same as format.
		TextureSwizzle swizzle_r = TEXTURE_SWIZZLE_R;
		TextureSwizzle swizzle_g = TEXTURE_SWIZZLE_G;
		TextureSwizzle swizzle_b = TEXTURE_SWIZZLE_B;
		TextureSwizzle swizzle_a = TEXTURE_SWIZZLE_A;

		bool operator==(const TextureView &p_other) const {
			if (format_override != p_other.format_override) {
				return false;
			} else if (swizzle_r != p_other.swizzle_r) {
				return false;
			} else if (swizzle_g != p_other.swizzle_g) {
				return false;
			} else if (swizzle_b != p_other.swizzle_b) {
				return false;
			} else if (swizzle_a != p_other.swizzle_a) {
				return false;
			} else {
				return true;
			}
		}
	};

private:
	RID _texture_create_internal(const TextureFormat &p_format, const TextureView &p_view, const Vector<Vector<uint8_t>> &p_data, GDExtensionDeviceExit::QualificationPhysicalReturn *p_cell, RID p_reserved, const NativeDisposalWitness *p_native_disposal = nullptr);
	RID _qualification_texture_create(const TextureFormat &p_format, const TextureView &p_view, GDExtensionDeviceExit::QualificationPhysicalReturn *p_cell);

public:
	RID texture_create(const TextureFormat &p_format, const TextureView &p_view, const Vector<Vector<uint8_t>> &p_data = Vector<Vector<uint8_t>>());
	bool texture_get_aliasing_requirements(const TextureFormat &p_format, uint64_t &r_size, uint64_t &r_alignment, uint32_t &r_memory_type_bits);
	RID aliasing_pool_create(uint64_t p_size, uint32_t p_memory_type_bits);
	RID texture_create_aliased(const TextureFormat &p_format, const TextureView &p_view, RID p_pool, uint64_t p_offset);
	void texture_discard_aliased(Span<RID> p_textures);
	RID texture_create_shared(const TextureView &p_view, RID p_with_texture);
	RID texture_create_from_extension(TextureType p_type, DataFormat p_format, TextureSamples p_samples, BitField<RenderingDevice::TextureUsageBits> p_usage, uint64_t p_image, uint64_t p_width, uint64_t p_height, uint64_t p_depth, uint64_t p_layers, uint64_t p_mipmaps = 1);
	RID texture_create_shared_from_slice(const TextureView &p_view, RID p_with_texture, uint32_t p_layer, uint32_t p_mipmap, uint32_t p_mipmaps = 1, TextureSliceType p_slice_type = TEXTURE_SLICE_2D, uint32_t p_layers = 0);
	Error texture_update(RID p_texture, uint32_t p_layer, const Vector<uint8_t> &p_data);
	Vector<uint8_t> texture_get_data(RID p_texture, uint32_t p_layer); // CPU textures will return immediately, while GPU textures will most likely force a flush
	Error texture_get_data_async(RID p_texture, uint32_t p_layer, const Callable &p_callback);

	bool texture_is_format_supported_for_usage(DataFormat p_format, BitField<TextureUsageBits> p_usage) const;
	bool texture_is_shared(RID p_texture);
	bool texture_is_immutable(RID p_texture);
	bool texture_is_valid(RID p_texture);
	TextureFormat texture_get_format(RID p_texture);
	TextureSamples texture_get_nearest_supported_samples(const TextureFormat &p_format);
	Size2i texture_size(RID p_texture);
#ifndef DISABLE_DEPRECATED
	uint64_t texture_get_native_handle(RID p_texture);
#endif

	Error texture_copy(RID p_from_texture, RID p_to_texture, const Vector3 &p_from, const Vector3 &p_to, const Vector3 &p_size, uint32_t p_src_mipmap, uint32_t p_dst_mipmap, uint32_t p_src_layer, uint32_t p_dst_layer);
	Error texture_clear(RID p_texture, const Color &p_color, uint32_t p_base_mipmap, uint32_t p_mipmaps, uint32_t p_base_layer, uint32_t p_layers);
	Error texture_resolve_multisample(RID p_from_texture, RID p_to_texture);

	void texture_set_discardable(RID p_texture, bool p_discardable);
	bool texture_is_discardable(RID p_texture);
	void texture_preserve_depth(RID p_texture);

public:
	/*************/
	/**** VRS ****/
	/*************/

	enum VRSMethod {
		VRS_METHOD_NONE,
		VRS_METHOD_FRAGMENT_SHADING_RATE,
		VRS_METHOD_FRAGMENT_DENSITY_MAP,
	};

private:
	VRSMethod vrs_method = VRS_METHOD_NONE;
	DataFormat vrs_format = DATA_FORMAT_MAX;
	Size2i vrs_texel_size;

	static RDG::ResourceUsage _vrs_usage_from_method(VRSMethod p_method);
	static RDD::PipelineStageBits _vrs_stages_from_method(VRSMethod p_method);
	static RDD::TextureLayout _vrs_layout_from_method(VRSMethod p_method);
	void _vrs_detect_method();

public:
	VRSMethod vrs_get_method() const;
	DataFormat vrs_get_format() const;
	Size2i vrs_get_texel_size() const;

	/*********************/
	/**** FRAMEBUFFER ****/
	/*********************/

	// In modern APIs, generally, framebuffers work similar to how they
	// do in OpenGL, with the exception that
	// the "format" (RDD::RenderPassID) is not dynamic
	// and must be more or less the same as the one
	// used for the render pipelines.

	struct AttachmentFormat {
		enum : uint32_t {
			UNUSED_ATTACHMENT = 0xFFFFFFFF
		};
		DataFormat format;
		TextureSamples samples;
		uint32_t usage_flags;
		AttachmentFormat() {
			format = DATA_FORMAT_R8G8B8A8_UNORM;
			samples = TEXTURE_SAMPLES_1;
			usage_flags = 0;
		}
	};

	struct FramebufferPass {
		Vector<int32_t> color_attachments;
		Vector<int32_t> input_attachments;
		Vector<int32_t> resolve_attachments;
		Vector<int32_t> preserve_attachments;
		int32_t depth_attachment = ATTACHMENT_UNUSED;
		int32_t depth_resolve_attachment = ATTACHMENT_UNUSED;
	};

	typedef int64_t FramebufferFormatID;

private:
	Error _production_mq_create_targets_and_framebuffer(const TextureFormat &p_color_fmt, const TextureFormat &p_depth_fmt, FramebufferFormatID p_expected_format, GDExtensionDeviceExit::QualificationPhysicalReturn &r_fb_physical, RID &r_color_tex, RID &r_depth_tex, RID &r_framebuffer);
	struct FramebufferFormatKey {
		Vector<AttachmentFormat> attachments;
		Vector<FramebufferPass> passes;
		uint32_t view_count = 1;
		VRSMethod vrs_method = VRS_METHOD_NONE;
		int32_t vrs_attachment = ATTACHMENT_UNUSED;
		Size2i vrs_texel_size;

		bool operator<(const FramebufferFormatKey &p_key) const {
			if (vrs_texel_size != p_key.vrs_texel_size) {
				return vrs_texel_size < p_key.vrs_texel_size;
			}

			if (vrs_attachment != p_key.vrs_attachment) {
				return vrs_attachment < p_key.vrs_attachment;
			}

			if (vrs_method != p_key.vrs_method) {
				return vrs_method < p_key.vrs_method;
			}

			if (view_count != p_key.view_count) {
				return view_count < p_key.view_count;
			}

			uint32_t pass_size = passes.size();
			uint32_t key_pass_size = p_key.passes.size();
			if (pass_size != key_pass_size) {
				return pass_size < key_pass_size;
			}
			const FramebufferPass *pass_ptr = passes.ptr();
			const FramebufferPass *key_pass_ptr = p_key.passes.ptr();

			for (uint32_t i = 0; i < pass_size; i++) {
				{ // Compare color attachments.
					uint32_t attachment_size = pass_ptr[i].color_attachments.size();
					uint32_t key_attachment_size = key_pass_ptr[i].color_attachments.size();
					if (attachment_size != key_attachment_size) {
						return attachment_size < key_attachment_size;
					}
					const int32_t *pass_attachment_ptr = pass_ptr[i].color_attachments.ptr();
					const int32_t *key_pass_attachment_ptr = key_pass_ptr[i].color_attachments.ptr();

					for (uint32_t j = 0; j < attachment_size; j++) {
						if (pass_attachment_ptr[j] != key_pass_attachment_ptr[j]) {
							return pass_attachment_ptr[j] < key_pass_attachment_ptr[j];
						}
					}
				}
				{ // Compare input attachments.
					uint32_t attachment_size = pass_ptr[i].input_attachments.size();
					uint32_t key_attachment_size = key_pass_ptr[i].input_attachments.size();
					if (attachment_size != key_attachment_size) {
						return attachment_size < key_attachment_size;
					}
					const int32_t *pass_attachment_ptr = pass_ptr[i].input_attachments.ptr();
					const int32_t *key_pass_attachment_ptr = key_pass_ptr[i].input_attachments.ptr();

					for (uint32_t j = 0; j < attachment_size; j++) {
						if (pass_attachment_ptr[j] != key_pass_attachment_ptr[j]) {
							return pass_attachment_ptr[j] < key_pass_attachment_ptr[j];
						}
					}
				}
				{ // Compare resolve attachments.
					uint32_t attachment_size = pass_ptr[i].resolve_attachments.size();
					uint32_t key_attachment_size = key_pass_ptr[i].resolve_attachments.size();
					if (attachment_size != key_attachment_size) {
						return attachment_size < key_attachment_size;
					}
					const int32_t *pass_attachment_ptr = pass_ptr[i].resolve_attachments.ptr();
					const int32_t *key_pass_attachment_ptr = key_pass_ptr[i].resolve_attachments.ptr();

					for (uint32_t j = 0; j < attachment_size; j++) {
						if (pass_attachment_ptr[j] != key_pass_attachment_ptr[j]) {
							return pass_attachment_ptr[j] < key_pass_attachment_ptr[j];
						}
					}
				}
				{ // Compare preserve attachments.
					uint32_t attachment_size = pass_ptr[i].preserve_attachments.size();
					uint32_t key_attachment_size = key_pass_ptr[i].preserve_attachments.size();
					if (attachment_size != key_attachment_size) {
						return attachment_size < key_attachment_size;
					}
					const int32_t *pass_attachment_ptr = pass_ptr[i].preserve_attachments.ptr();
					const int32_t *key_pass_attachment_ptr = key_pass_ptr[i].preserve_attachments.ptr();

					for (uint32_t j = 0; j < attachment_size; j++) {
						if (pass_attachment_ptr[j] != key_pass_attachment_ptr[j]) {
							return pass_attachment_ptr[j] < key_pass_attachment_ptr[j];
						}
					}
				}
				if (pass_ptr[i].depth_attachment != key_pass_ptr[i].depth_attachment) {
					return pass_ptr[i].depth_attachment < key_pass_ptr[i].depth_attachment;
				}
			}

			int as = attachments.size();
			int bs = p_key.attachments.size();
			if (as != bs) {
				return as < bs;
			}

			const AttachmentFormat *af_a = attachments.ptr();
			const AttachmentFormat *af_b = p_key.attachments.ptr();
			for (int i = 0; i < as; i++) {
				const AttachmentFormat &a = af_a[i];
				const AttachmentFormat &b = af_b[i];
				if (a.format != b.format) {
					return a.format < b.format;
				}
				if (a.samples != b.samples) {
					return a.samples < b.samples;
				}
				if (a.usage_flags != b.usage_flags) {
					return a.usage_flags < b.usage_flags;
				}
			}

			return false; // Equal.
		}
	};

	static RDD::RenderPassID _render_pass_create(RenderingDeviceDriver *p_driver, const Vector<AttachmentFormat> &p_attachments, const Vector<FramebufferPass> &p_passes, VectorView<RDD::AttachmentLoadOp> p_load_ops, VectorView<RDD::AttachmentStoreOp> p_store_ops, uint32_t p_view_count = 1, VRSMethod p_vrs_method = VRS_METHOD_NONE, int32_t p_vrs_attachment = -1, Size2i p_vrs_texel_size = Size2i(), Vector<TextureSamples> *r_samples = nullptr, VectorView<RDD::AttachmentLoadOp> p_stencil_load_ops = VectorView<RDD::AttachmentLoadOp>(), VectorView<RDD::AttachmentStoreOp> p_stencil_store_ops = VectorView<RDD::AttachmentStoreOp>());
	static RDD::RenderPassID _render_pass_create_from_graph(RenderingDeviceDriver *p_driver, VectorView<RDD::AttachmentLoadOp> p_load_ops, VectorView<RDD::AttachmentStoreOp> p_store_ops, VectorView<RDD::AttachmentLoadOp> p_stencil_load_ops, VectorView<RDD::AttachmentStoreOp> p_stencil_store_ops, void *p_user_data);

	// This is a cache and it's never freed, it ensures
	// IDs for a given format are always unique.
	RBMap<FramebufferFormatKey, FramebufferFormatID> framebuffer_format_cache;
	struct FramebufferFormat {
		const RBMap<FramebufferFormatKey, FramebufferFormatID>::Element *E;
		RDD::RenderPassID render_pass; // Here for constructing shaders, never used, see section (7.2. Render Pass Compatibility from Vulkan spec).
		Vector<TextureSamples> pass_samples;
		uint32_t view_count = 1; // Number of views.
	};

	HashMap<FramebufferFormatID, FramebufferFormat> framebuffer_formats;

	struct Framebuffer {
		NativeDisposalWitness native_disposal;
		uint64_t native_disposal_rid = 0;
		uint64_t native_disposal_serial = 0;
		// Exact cache identity, retained after its last child has returned.
		uint64_t native_disposal_backing = 0;
		uint32_t qualification_users = 0;
		GDExtensionDeviceExit::QualificationPhysicalReturn *qualification_return = nullptr;
		// This edge survives RID invalidation and returns after the actual driver free.
		GDExtensionDeviceExit::QualificationPhysicalReturn *qualification_dependency = nullptr;
		FramebufferFormatID format_id;
		uint32_t storage_mask = 0;
		Vector<RID> texture_ids;
		InvalidationCallback invalidated_callback = nullptr;
		void *invalidated_callback_userdata = nullptr;
		RDG::FramebufferCache *framebuffer_cache = nullptr;
		Size2 size;
		uint32_t view_count;
	};

	RID_Owner<Framebuffer, true> framebuffer_owner;
	RID _qualification_framebuffer_create_multipass(const Vector<RID> &, const Vector<FramebufferPass> &, FramebufferFormatID, uint32_t, GDExtensionDeviceExit::QualificationPhysicalReturn *, GDExtensionDeviceExit::QualificationPhysicalReturn *, RID, const NativeDisposalWitness *p_native_disposal = nullptr);
	RID _qualification_framebuffer_create(RID, GDExtensionDeviceExit::QualificationPhysicalReturn *, GDExtensionDeviceExit::QualificationPhysicalReturn *, RID);

public:
	// This ID is warranted to be unique for the same formats, does not need to be freed
	FramebufferFormatID framebuffer_format_create(const Vector<AttachmentFormat> &p_format, uint32_t p_view_count = 1, int32_t p_vrs_attachment = -1);
	FramebufferFormatID framebuffer_format_create_multipass(const Vector<AttachmentFormat> &p_attachments, const Vector<FramebufferPass> &p_passes, uint32_t p_view_count = 1, int32_t p_vrs_attachment = -1);
	FramebufferFormatID framebuffer_format_create_empty(TextureSamples p_samples = TEXTURE_SAMPLES_1);
	TextureSamples framebuffer_format_get_texture_samples(FramebufferFormatID p_format, uint32_t p_pass = 0);
	struct NativeFramebufferLayout {
		Vector<AttachmentFormat> attachments;
		Vector<FramebufferPass> passes;
		uint32_t view_count = 0;
		VRSMethod vrs_method = VRS_METHOD_NONE;
		int32_t vrs_attachment = ATTACHMENT_UNUSED;
		Size2i vrs_texel_size;
	};
	// Existing original format only. No cache/render-pass factory or default.
	Error framebuffer_format_get_native_layout(FramebufferFormatID, NativeFramebufferLayout &);

	RID framebuffer_create(const Vector<RID> &p_texture_attachments, FramebufferFormatID p_format_check = INVALID_ID, uint32_t p_view_count = 1);
	RID framebuffer_create_multipass(const Vector<RID> &p_texture_attachments, const Vector<FramebufferPass> &p_passes, FramebufferFormatID p_format_check = INVALID_ID, uint32_t p_view_count = 1);
	RID framebuffer_create_empty(const Size2i &p_size, TextureSamples p_samples = TEXTURE_SAMPLES_1, FramebufferFormatID p_format_check = INVALID_ID);
	bool framebuffer_is_valid(RID p_framebuffer) const;
	void framebuffer_set_invalidation_callback(RID p_framebuffer, InvalidationCallback p_callback, void *p_userdata);

	FramebufferFormatID framebuffer_get_format(RID p_framebuffer);
	Size2 framebuffer_get_size(RID p_framebuffer);

	/*****************/
	/**** SAMPLER ****/
	/*****************/
private:
	struct Sampler {
		NativeDisposalWitness native_disposal;
		uint64_t native_disposal_rid = 0;
		uint64_t native_disposal_serial = 0;
		GDExtensionDeviceExit::ProductionDisposalUse *production_disposal_uses = nullptr;
		uint32_t native_immutable_holds = 0;
		bool native_immutable_retire_requested = false;
		bool native_external_access = false;
		RDD::SamplerID driver_id;
		uint32_t qualification_users = 0;
		GDExtensionDeviceExit::QualificationPhysicalReturn *qualification_return = nullptr;
	};
	RID_Owner<Sampler, true> sampler_owner;
	RID _qualification_sampler_create(const SamplerState &p_state, GDExtensionDeviceExit::QualificationPhysicalReturn *p_cell);
	RID _sampler_create_internal(const SamplerState &p_state, GDExtensionDeviceExit::QualificationPhysicalReturn *p_cell, const NativeDisposalWitness *p_native_disposal = nullptr);

public:
	RID sampler_create(const SamplerState &p_state);
	bool sampler_is_format_supported_for_filter(DataFormat p_format, SamplerFilter p_sampler_filter) const;

	/**********************/
	/**** VERTEX ARRAY ****/
	/**********************/

	typedef int64_t VertexFormatID;

private:
	// Vertex buffers in Vulkan are similar to how
	// they work in OpenGL, except that instead of
	// an attribute index, there is a buffer binding
	// index (for binding the buffers in real-time)
	// and a location index (what is used in the shader).
	//
	// This mapping is done here internally, and it's not
	// exposed.

	RID_Owner<Buffer, true> vertex_buffer_owner;

	struct VertexDescriptionKey {
		Vector<VertexAttribute> vertex_formats;

		bool operator==(const VertexDescriptionKey &p_key) const {
			int vdc = vertex_formats.size();
			int vdck = p_key.vertex_formats.size();

			if (vdc != vdck) {
				return false;
			} else {
				const VertexAttribute *a_ptr = vertex_formats.ptr();
				const VertexAttribute *b_ptr = p_key.vertex_formats.ptr();
				for (int i = 0; i < vdc; i++) {
					const VertexAttribute &a = a_ptr[i];
					const VertexAttribute &b = b_ptr[i];

					if (a.location != b.location) {
						return false;
					}
					if (a.offset != b.offset) {
						return false;
					}
					if (a.format != b.format) {
						return false;
					}
					if (a.stride != b.stride) {
						return false;
					}
					if (a.frequency != b.frequency) {
						return false;
					}
				}
				return true; // They are equal.
			}
		}

		uint32_t hash() const {
			int vdc = vertex_formats.size();
			uint32_t h = hash_murmur3_one_32(vdc);
			const VertexAttribute *ptr = vertex_formats.ptr();
			for (int i = 0; i < vdc; i++) {
				const VertexAttribute &vd = ptr[i];
				h = hash_murmur3_one_32(vd.location, h);
				h = hash_murmur3_one_32(vd.offset, h);
				h = hash_murmur3_one_32(vd.format, h);
				h = hash_murmur3_one_32(vd.stride, h);
				h = hash_murmur3_one_32(vd.frequency, h);
			}
			return hash_fmix32(h);
		}
	};

	struct VertexDescriptionHash {
		static _FORCE_INLINE_ uint32_t hash(const VertexDescriptionKey &p_key) {
			return p_key.hash();
		}
	};

	// This is a cache and it's never freed, it ensures that
	// ID used for a specific format always remain the same.
	HashMap<VertexDescriptionKey, VertexFormatID, VertexDescriptionHash> vertex_format_cache;

	struct VertexDescriptionCache {
		Vector<VertexAttribute> vertex_formats;
		VertexAttributeBindingsMap bindings;
		RDD::VertexFormatID driver_id;
	};

	HashMap<VertexFormatID, VertexDescriptionCache> vertex_formats;

	struct VertexArray {
		GDExtensionDeviceExit::ProductionDisposalUse *production_disposal_uses = nullptr;
		uint32_t native_immutable_holds = 0;
		bool native_immutable_retire_requested = false;
		bool native_external_access = false;
		RID buffer;
		VertexFormatID description;
		int vertex_count = 0;
		uint32_t max_instances_allowed = 0;

		Vector<RDD::BufferID> buffers; // Not owned, just referenced.
		Vector<RDG::ResourceTracker *> draw_trackers; // Not owned, just referenced.
		Vector<uint64_t> offsets;
		Vector<int32_t> transfer_worker_indices;
		Vector<uint64_t> transfer_worker_operations;
		HashSet<RID> untracked_buffers;
		bool has_dynamic_buffers = false;
	};

	RID_Owner<VertexArray, true> vertex_array_owner;

	// Scratch-only preflight; caller must retain sources and revalidate before factories.
	// No format ID, VA RID, hold, or dependency is published by these helpers.
	static Error _vertex_format_normalize(const Vector<VertexAttribute> &p_attributes, VertexDescriptionCache &r_description);
	Error _vertex_array_prepare_locked(uint32_t p_vertex_count, const Vector<VertexAttribute> &p_attributes, const Vector<RID> &p_src_buffers, const Vector<uint64_t> &p_offsets, VertexArray &r_array, HashSet<RID> &r_used_buffers);
	struct NativeVertexArrayPreflight {
		Vector<VertexAttribute> attributes;
		Vector<RID> used_buffers;
		uint32_t max_instances_allowed = UINT32_MAX;
	};
	// Validates only direct used VB eligibility. Full closure/G and existing VA/IA,
	// external history and detached-directory roots are independent later gates.
	Error _native_vertex_array_preflight(uint32_t p_vertex_count, const Vector<VertexAttribute> &p_attributes, const Vector<RID> &p_buffers, const Vector<uint64_t> &p_offsets, NativeVertexArrayPreflight &r_result);
	Error _native_immutable_resource_eligibility_locked(RID p_rid, uint32_t p_increments = 1, bool p_settle_completed_transfers = true);
	Error _native_immutable_hold_capacity_locked(uint32_t p_increments) const;

	struct IndexBuffer : public Buffer {
		uint32_t max_index = 0; // Used for validation.
		uint32_t index_count = 0;
		IndexBufferFormat format = INDEX_BUFFER_FORMAT_UINT16;
		bool supports_restart_indices = false;
	};

	RID_Owner<IndexBuffer, true> index_buffer_owner;

	struct IndexArray {
		GDExtensionDeviceExit::ProductionDisposalUse *production_disposal_uses = nullptr;
		uint32_t native_immutable_holds = 0;
		bool native_immutable_retire_requested = false;
		bool native_external_access = false;
		uint32_t max_index = 0; // Remember the maximum index here too, for validation.
		RDD::BufferID driver_id; // Not owned, inherited from index buffer.
		RDG::ResourceTracker *draw_tracker = nullptr; // Not owned, inherited from index buffer.
		uint32_t offset = 0;
		uint32_t indices = 0;
		IndexBufferFormat format = INDEX_BUFFER_FORMAT_UINT16;
		bool supports_restart_indices = false;
		int32_t transfer_worker_index = -1;
		uint64_t transfer_worker_operation = 0;
	};

	RID_Owner<IndexArray, true> index_array_owner;
	bool _validate_external_indexed_surface_buffers(RID, RID, RID, RID, uint32_t, uint32_t, bool);
	uint64_t _generated_indexed144_backing_serial(RID, const NativeDisposalWitness &, bool);

public:
	enum BufferCreationBits {
		BUFFER_CREATION_DEVICE_ADDRESS_BIT = (1 << 0),
		BUFFER_CREATION_AS_STORAGE_BIT = (1 << 1),
		BUFFER_CREATION_DYNAMIC_PERSISTENT_BIT = (1 << 2),
		BUFFER_CREATION_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT = (1 << 3),
	};

	enum StorageBufferUsage {
		STORAGE_BUFFER_USAGE_DISPATCH_INDIRECT = (1 << 0),
	};

	RID vertex_buffer_create(uint32_t p_size_bytes, Span<uint8_t> p_data = {}, BitField<BufferCreationBits> p_creation_bits = 0);
	RID _vertex_buffer_create(uint32_t p_size_bytes, const Vector<uint8_t> &p_data, BitField<BufferCreationBits> p_creation_bits = 0) {
		return vertex_buffer_create(p_size_bytes, p_data, p_creation_bits);
	}

	// This ID is warranted to be unique for the same formats, does not need to be freed
	VertexFormatID vertex_format_create(const Vector<VertexAttribute> &p_vertex_descriptions);
	RID vertex_array_create(uint32_t p_vertex_count, VertexFormatID p_vertex_format, const Vector<RID> &p_src_buffers, const Vector<uint64_t> &p_offsets = Vector<uint64_t>());

	// Internal Indexed144 admission check. This does not expose arbitrary buffers to the public API.
	bool validate_external_indexed_surface_buffers(RID p_current_vertex_buffer, RID p_previous_vertex_buffer, RID p_index_buffer, RID p_index_array, uint32_t p_vertex_capacity, uint32_t p_index_capacity);

	RID index_buffer_create(uint32_t p_index_count, IndexBufferFormat p_format, Span<uint8_t> p_data = {}, bool p_use_restart_indices = false, BitField<BufferCreationBits> p_creation_bits = 0);
	RID _index_buffer_create(uint32_t p_index_count, IndexBufferFormat p_format, const Vector<uint8_t> &p_data, bool p_use_restart_indices = false, BitField<BufferCreationBits> p_creation_bits = 0) {
		return index_buffer_create(p_index_count, p_format, p_data, p_use_restart_indices, p_creation_bits);
	}

	RID index_array_create(RID p_index_buffer, uint32_t p_index_offset, uint32_t p_index_count);

private:
	BitField<RDD::BufferUsageBits> _creation_to_usage_bits(BitField<BufferCreationBits> p_creation_bits);

	/****************/
	/**** SHADER ****/
	/****************/

	// Some APIs (e.g., Vulkan) specifies a really complex behavior for the application
	// in order to tell when descriptor sets need to be re-bound (or not).
	// "When binding a descriptor set (see Descriptor Set Binding) to set
	//  number N, if the previously bound descriptor sets for sets zero
	//  through N-1 were all bound using compatible pipeline layouts,
	//  then performing this binding does not disturb any of the lower numbered sets.
	//  If, additionally, the previous bound descriptor set for set N was
	//  bound using a pipeline layout compatible for set N, then the bindings
	//  in sets numbered greater than N are also not disturbed."
	// As a result, we need to figure out quickly when something is no longer "compatible".
	// in order to avoid costly rebinds.

private:
	struct UniformSetFormat {
		Vector<ShaderUniform> uniforms;

		_FORCE_INLINE_ bool operator<(const UniformSetFormat &p_other) const {
			if (uniforms.size() != p_other.uniforms.size()) {
				return uniforms.size() < p_other.uniforms.size();
			}
			for (int i = 0; i < uniforms.size(); i++) {
				if (uniforms[i] < p_other.uniforms[i]) {
					return true;
				} else if (p_other.uniforms[i] < uniforms[i]) {
					return false;
				}
			}
			return false;
		}
	};

	// Always grows, never shrinks, ensuring unique IDs, but we assume
	// the amount of formats will never be a problem, as the amount of shaders
	// in a game is limited.
	RBMap<UniformSetFormat, uint32_t> uniform_set_format_cache;

	// Shaders in Vulkan are just pretty much
	// precompiled blocks of SPIR-V bytecode. They
	// are most likely not really compiled to host
	// assembly until a pipeline is created.
	//
	// When supplying the shaders, this implementation
	// will use the reflection abilities of glslang to
	// understand and cache everything required to
	// create and use the descriptor sets (Vulkan's
	// biggest pain).
	//
	// Additionally, hashes are created for every set
	// to do quick validation and ensuring the user
	// does not submit something invalid.

	struct Shader : public ShaderReflection {
		GDExtensionDeviceExit::ProductionDisposalUse *production_disposal_uses = nullptr;
		Vector<RID> native_immutable_samplers;
		uint32_t native_immutable_holds = 0;
		bool native_immutable_retire_requested = false;
		bool native_external_access = false;
		GDExtensionDeviceExit::QualificationPhysicalReturn *qualification_return = nullptr;
		BitField<ShaderCompileFlags> compile_flags = {};
		String name; // Used for debug.
		RDD::ShaderID driver_id;
		uint32_t layout_hash = 0;
		BitField<RDD::PipelineStageBits> stage_bits = {};
		Vector<uint32_t> set_formats;
	};

	enum class NativeRenderPipelineShaderShape {
		SUPPORTED,
		NOT_RASTERIZATION,
		MISSING_VERTEX,
	};
	static NativeRenderPipelineShaderShape _native_render_pipeline_shader_shape(const Shader &p_shader);
	bool _native_immutable_uniform_set_matches_formats_locked(RID p_set, const Vector<uint32_t> &p_formats, uint32_t p_set_index) const;
	bool _native_immutable_uniform_set_matches_future_render_pipeline(RID p_set, RID p_shader, uint32_t p_set_index) const;

	String _shader_uniform_debug(RID p_shader, int p_set = -1);

	RID_Owner<Shader, true> shader_owner;

#ifndef DISABLE_DEPRECATED
public:
	enum BarrierMask {
		BARRIER_MASK_VERTEX = 1,
		BARRIER_MASK_FRAGMENT = 8,
		BARRIER_MASK_COMPUTE = 2,
		BARRIER_MASK_TRANSFER = 4,

		BARRIER_MASK_RASTER = BARRIER_MASK_VERTEX | BARRIER_MASK_FRAGMENT, // 9,
		BARRIER_MASK_ALL_BARRIERS = 0x7FFF, // all flags set
		BARRIER_MASK_NO_BARRIER = 0x8000,
	};

	enum InitialAction {
		INITIAL_ACTION_LOAD,
		INITIAL_ACTION_CLEAR,
		INITIAL_ACTION_DISCARD,
		INITIAL_ACTION_MAX,
		INITIAL_ACTION_CLEAR_REGION = INITIAL_ACTION_CLEAR,
		INITIAL_ACTION_CLEAR_REGION_CONTINUE = INITIAL_ACTION_CLEAR,
		INITIAL_ACTION_KEEP = INITIAL_ACTION_LOAD,
		INITIAL_ACTION_DROP = INITIAL_ACTION_DISCARD,
		INITIAL_ACTION_CONTINUE = INITIAL_ACTION_LOAD,
	};

	enum FinalAction {
		FINAL_ACTION_STORE,
		FINAL_ACTION_DISCARD,
		FINAL_ACTION_MAX,
		FINAL_ACTION_READ = FINAL_ACTION_STORE,
		FINAL_ACTION_CONTINUE = FINAL_ACTION_STORE,
	};

	void barrier(BitField<BarrierMask> p_from = BARRIER_MASK_ALL_BARRIERS, BitField<BarrierMask> p_to = BARRIER_MASK_ALL_BARRIERS);
	void full_barrier();
	void draw_command_insert_label(String p_label_name, const Color &p_color = Color(1, 1, 1, 1));
	Error draw_list_begin_split(RID p_framebuffer, uint32_t p_splits, DrawListID *r_split_ids, InitialAction p_initial_color_action, FinalAction p_final_color_action, InitialAction p_initial_depth_action, FinalAction p_final_depth_action, const Vector<Color> &p_clear_color_values = Vector<Color>(), float p_clear_depth = 1.0, uint32_t p_clear_stencil = 0, const Rect2 &p_region = Rect2(), const Vector<RID> &p_storage_textures = Vector<RID>());
	Error draw_list_switch_to_next_pass_split(uint32_t p_splits, DrawListID *r_split_ids);
	Vector<int64_t> _draw_list_begin_split(RID p_framebuffer, uint32_t p_splits, InitialAction p_initial_color_action, FinalAction p_final_color_action, InitialAction p_initial_depth_action, FinalAction p_final_depth_action, const Vector<Color> &p_clear_color_values = Vector<Color>(), float p_clear_depth = 1.0, uint32_t p_clear_stencil = 0, const Rect2 &p_region = Rect2(), const TypedArray<RID> &p_storage_textures = TypedArray<RID>());
	Vector<int64_t> _draw_list_switch_to_next_pass_split(uint32_t p_splits);

private:
	void _draw_list_end_bind_compat_81356(BitField<BarrierMask> p_post_barrier);
	void _compute_list_end_bind_compat_81356(BitField<BarrierMask> p_post_barrier);
	void _barrier_bind_compat_81356(BitField<BarrierMask> p_from, BitField<BarrierMask> p_to);

	void _draw_list_end_bind_compat_84976(BitField<BarrierMask> p_post_barrier);
	void _compute_list_end_bind_compat_84976(BitField<BarrierMask> p_post_barrier);
	InitialAction _convert_initial_action_84976(InitialAction p_old_initial_action);
	FinalAction _convert_final_action_84976(FinalAction p_old_final_action);
	DrawListID _draw_list_begin_bind_compat_84976(RID p_framebuffer, InitialAction p_initial_color_action, FinalAction p_final_color_action, InitialAction p_initial_depth_action, FinalAction p_final_depth_action, const Vector<Color> &p_clear_color_values, float p_clear_depth, uint32_t p_clear_stencil, const Rect2 &p_region, const TypedArray<RID> &p_storage_textures);
	ComputeListID _compute_list_begin_bind_compat_84976(bool p_allow_draw_overlap);
	Error _buffer_update_bind_compat_84976(RID p_buffer, uint32_t p_offset, uint32_t p_size, const Vector<uint8_t> &p_data, BitField<BarrierMask> p_post_barrier);
	Error _buffer_clear_bind_compat_84976(RID p_buffer, uint32_t p_offset, uint32_t p_size, BitField<BarrierMask> p_post_barrier);
	Error _texture_update_bind_compat_84976(RID p_texture, uint32_t p_layer, const Vector<uint8_t> &p_data, BitField<BarrierMask> p_post_barrier);
	Error _texture_copy_bind_compat_84976(RID p_from_texture, RID p_to_texture, const Vector3 &p_from, const Vector3 &p_to, const Vector3 &p_size, uint32_t p_src_mipmap, uint32_t p_dst_mipmap, uint32_t p_src_layer, uint32_t p_dst_layer, BitField<BarrierMask> p_post_barrier);
	Error _texture_clear_bind_compat_84976(RID p_texture, const Color &p_color, uint32_t p_base_mipmap, uint32_t p_mipmaps, uint32_t p_base_layer, uint32_t p_layers, BitField<BarrierMask> p_post_barrier);
	Error _texture_resolve_multisample_bind_compat_84976(RID p_from_texture, RID p_to_texture, BitField<BarrierMask> p_post_barrier);

	FramebufferFormatID _screen_get_framebuffer_format_bind_compat_87340() const;

	DrawListID _draw_list_begin_bind_compat_90993(RID p_framebuffer, InitialAction p_initial_color_action, FinalAction p_final_color_action, InitialAction p_initial_depth_action, FinalAction p_final_depth_action, const Vector<Color> &p_clear_color_values, float p_clear_depth, uint32_t p_clear_stencil, const Rect2 &p_region);

	DrawListID _draw_list_begin_bind_compat_98670(RID p_framebuffer, InitialAction p_initial_color_action, FinalAction p_final_color_action, InitialAction p_initial_depth_action, FinalAction p_final_depth_action, const Vector<Color> &p_clear_color_values, float p_clear_depth, uint32_t p_clear_stencil, const Rect2 &p_region, uint32_t p_breadcrumb);

	RID _uniform_buffer_create_bind_compat_101561(uint32_t p_size_bytes, const Vector<uint8_t> &p_data);
	RID _vertex_buffer_create_bind_compat_101561(uint32_t p_size_bytes, const Vector<uint8_t> &p_data, bool p_use_as_storage);
	RID _index_buffer_create_bind_compat_101561(uint32_t p_size_indices, IndexBufferFormat p_format, const Vector<uint8_t> &p_data, bool p_use_restart_indices);
	RID _storage_buffer_create_bind_compat_101561(uint32_t p_size, const Vector<uint8_t> &p_data, BitField<StorageBufferUsage> p_usage);
#endif

public:
	RenderingDeviceDriver *get_device_driver() const { return driver; }
	RenderingContextDriver *get_context_driver() const { return context; }

	const RDD::Capabilities &get_device_capabilities() const { return driver->get_capabilities(); }

	bool has_feature(const Features p_feature) const;

	Vector<uint8_t> shader_compile_spirv_from_source(ShaderStage p_stage, const String &p_source_code, ShaderLanguage p_language = SHADER_LANGUAGE_GLSL, String *r_error = nullptr, bool p_allow_cache = true);
	Vector<uint8_t> shader_compile_binary_from_spirv_with_options(const Vector<ShaderStageSPIRVData> &p_spirv, const String &p_shader_name, BitField<ShaderCompileFlags> p_flags);
	RID shader_create_from_spirv_with_options(const Vector<ShaderStageSPIRVData> &p_spirv, const String &p_shader_name, BitField<ShaderCompileFlags> p_flags);
	BitField<ShaderCompileFlags> shader_get_compile_flags(RID p_shader) const;
	Vector<uint8_t> shader_compile_binary_from_spirv(const Vector<ShaderStageSPIRVData> &p_spirv, const String &p_shader_name = "");

	RID shader_create_from_spirv(const Vector<ShaderStageSPIRVData> &p_spirv, const String &p_shader_name = "");
	RID shader_create_from_bytecode(const Vector<uint8_t> &p_shader_binary, RID p_placeholder = RID());
	Error shader_prewarm_container_async(const Vector<uint8_t> &p_shader_binary, bool p_wait_ready = false);
	bool shader_prewarm_rid_async(RID p_shader);
	RID shader_create_placeholder();
	void shader_destroy_modules(RID p_shader);

	uint64_t shader_get_vertex_input_attribute_mask(RID p_shader);
	// Read-only original render-thread lookup; refuses placeholders and preserves output on failure.
	Error shader_get_native_vertex_input_mask_if_ready(RID p_shader, uint64_t &r_input_mask);
	// Read-only original ready reflection; caller retains exact incarnation.
	Error shader_get_native_raster_layout_if_ready(RID p_shader, ShaderReflection &r_layout);

	/******************/
	/**** UNIFORMS ****/
	/******************/
	String get_perf_report() const;

	/*****************/
	/**** BUFFERS ****/
	/*****************/

	RID uniform_buffer_create(uint32_t p_size_bytes, Span<uint8_t> p_data = {}, BitField<BufferCreationBits> p_creation_bits = 0);
	RID _uniform_buffer_create(uint32_t p_size_bytes, const Vector<uint8_t> &p_data, BitField<BufferCreationBits> p_creation_bits = 0) {
		return uniform_buffer_create(p_size_bytes, p_data, p_creation_bits);
	}

	RID storage_buffer_create(uint32_t p_size_bytes, Span<uint8_t> p_data = {}, BitField<StorageBufferUsage> p_usage = 0, BitField<BufferCreationBits> p_creation_bits = 0);
	RID _storage_buffer_create(uint32_t p_size_bytes, const Vector<uint8_t> &p_data, BitField<StorageBufferUsage> p_usage = 0, BitField<BufferCreationBits> p_creation_bits = 0) {
		return storage_buffer_create(p_size_bytes, p_data, p_usage, p_creation_bits);
	}

	RID texture_buffer_create(uint32_t p_size_elements, DataFormat p_format, Span<uint8_t> p_data = {});
	RID _texture_buffer_create(uint32_t p_size_elements, DataFormat p_format, const Vector<uint8_t> &p_data) {
		return texture_buffer_create(p_size_elements, p_format, p_data);
	}

	struct Uniform {
		UniformType uniform_type = UNIFORM_TYPE_IMAGE;
		uint32_t binding = 0; // Binding index as specified in shader.
		// This flag specifies that this is an immutable sampler to be set when creating pipeline layout.
		bool immutable_sampler = false;

	private:
		// In most cases only one ID is provided per binding, so avoid allocating memory unnecessarily for performance.
		RID id; // If only one is provided, this is used.
		Vector<RID> ids; // If multiple ones are provided, this is used instead.

	public:
		_FORCE_INLINE_ uint32_t get_id_count() const {
			return (id.is_valid() ? 1 : ids.size());
		}

		_FORCE_INLINE_ RID get_id(uint32_t p_idx) const {
			if (id.is_valid()) {
				ERR_FAIL_COND_V(p_idx != 0, RID());
				return id;
			} else {
				return ids[p_idx];
			}
		}
		_FORCE_INLINE_ void set_id(uint32_t p_idx, RID p_id) {
			if (id.is_valid()) {
				ERR_FAIL_COND(p_idx != 0);
				id = p_id;
			} else {
				ids.write[p_idx] = p_id;
			}
		}

		_FORCE_INLINE_ void append_id(RID p_id) {
			if (ids.is_empty()) {
				if (id == RID()) {
					id = p_id;
				} else {
					ids.push_back(id);
					ids.push_back(p_id);
					id = RID();
				}
			} else {
				ids.push_back(p_id);
			}
		}

		_FORCE_INLINE_ void clear_ids() {
			id = RID();
			ids.clear();
		}

		_FORCE_INLINE_ Uniform(UniformType p_type, int p_binding, RID p_id) {
			uniform_type = p_type;
			binding = p_binding;
			id = p_id;
		}
		_FORCE_INLINE_ Uniform(UniformType p_type, int p_binding, const Vector<RID> &p_ids) {
			uniform_type = p_type;
			binding = p_binding;
			ids = p_ids;
		}
		_FORCE_INLINE_ Uniform() = default;
	};

	typedef Uniform PipelineImmutableSampler;
	RID shader_create_from_bytecode_with_samplers(const Vector<uint8_t> &p_shader_binary, RID p_placeholder = RID(), const Vector<PipelineImmutableSampler> &p_immutable_samplers = Vector<PipelineImmutableSampler>());

private:
	RID _qualification_shader_create(const Vector<uint8_t> &, RID, const Vector<PipelineImmutableSampler> &, GDExtensionDeviceExit::QualificationPhysicalReturn *, RID);
	RID _qualification_pipeline_create(RID, const Vector<PipelineSpecializationConstant> &, GDExtensionDeviceExit::QualificationPhysicalReturn *, RID, GDExtensionDeviceExit::ProductionUseCell *p_output_cell = nullptr);
	static const uint32_t MAX_UNIFORM_SETS = 16;
	static const uint32_t MAX_PUSH_CONSTANT_SIZE = 128;

	// This structure contains the descriptor set. They _need_ to be allocated
	// for a shader (and will be erased when this shader is erased), but should
	// work for other shaders as long as the hash matches. This covers using
	// them in shader variants.
	//
	// Keep also in mind that you can share buffers between descriptor sets, so
	// the above restriction is not too serious.

	struct UniformSet {
		GDExtensionDeviceExit::ProductionDisposalUse *production_disposal_uses = nullptr;
		uint32_t native_immutable_holds = 0;
		bool native_immutable_retire_requested = false;
		bool native_external_access = false;
		NativeDisposalWitness native_disposal;
		uint64_t native_disposal_rid = 0;
		uint64_t native_disposal_serial = 0;
		RID production_material_origin;
		uint64_t production_material_origin_generation = 0;
		GDExtensionDeviceExit::QualificationPhysicalReturn *qualification_return = nullptr;
		uint32_t qualification_users = 0;
		LocalVector<GDExtensionDeviceExit::QualificationPhysicalReturn *> qualification_dependencies;
		LocalVector<NativeDisposalWitness> production_output_dependencies;
		uint32_t format = 0;
		RID shader_id;
		uint32_t shader_set = 0;
		RDD::UniformSetID driver_id;
		struct AttachableTexture {
			uint32_t bind = 0;
			RID texture;
		};

		struct SharedTexture {
			uint32_t writing = 0;
			RID texture;
		};

		struct TrackerRange {
			uint64_t offset = 0;
			uint64_t size = 0; // 0 == whole resource (conservative).
		};

		LocalVector<RID> writable_resources; // Actual reflected writable bindings, never caller permission.
		LocalVector<AttachableTexture> attachable_textures; // Used for validation.
		Vector<RDG::ResourceTracker *> draw_trackers;
		Vector<RDG::ResourceUsage> draw_trackers_usage;
		Vector<TrackerRange> draw_trackers_ranges;
		int64_t fast_cl_frame = -1;
		int32_t fast_cl_index = -1;
		HashMap<RID, RDG::ResourceUsage> untracked_usage;
		LocalVector<SharedTexture> shared_textures_to_update;
		LocalVector<RID> pending_clear_textures;
		Vector<RID> acceleration_structures; // Used for validation.
		InvalidationCallback invalidated_callback = nullptr;
		void *invalidated_callback_userdata = nullptr;
		uint64_t last_draw_list_usage_epoch = 0;
		uint64_t last_compute_list_usage_epoch = 0;
		bool has_dynamic_buffers = false;
	};

	// Mechanical ports for an original Core owner; deliberately private. No
	// arbitrary-RID enrollment or qualification ticket authorizes these calls.
	Error _production_output_generation_ready(RID, uint64_t, const GDExtensionDeviceExit::ProductionOutputPin &, GDExtensionProductionRequestRefV1, uint32_t &, uint32_t &);
	bool _production_output_owner_matches(GDExtensionDeviceExit::ProductionOutputOwnerKind, RID, uint64_t, uint32_t, uint64_t, const GDExtensionDeviceExit::ProductionOutputPin &, GDExtensionProductionRequestRefV1);
	Error _production_output_owner_service(GDExtensionDeviceExit::ProductionOutputOwnerKind, RID, uint64_t, uint32_t, uint64_t, GDExtensionDeviceExit::ProductionOutputPin &, const GDExtensionProductionServiceBudgetV1 &, GDExtensionDeviceExit::ProductionServiceUsage &);
	Error _production_output_owned_pipeline_preflight(GDExtensionProductionPhysicalContextRefV1, GDExtensionDeviceExit::ProductionOutputPin &, uint64_t);
	Error _production_output_owned_render_pipeline_create(GDExtensionProductionPhysicalContextRefV1, GDExtensionDeviceExit::ProductionOutputPin &, uint64_t, uint32_t, RID p_shader, FramebufferFormatID p_framebuffer_format, VertexFormatID p_vertex_format, RenderPrimitive p_render_primitive, const PipelineRasterizationState &p_rasterization_state, const PipelineMultisampleState &p_multisample_state, const PipelineDepthStencilState &p_depth_stencil_state, const PipelineColorBlendState &p_blend_state, BitField<PipelineDynamicStateFlags> p_dynamic_state_flags, uint32_t p_for_render_pass, const Vector<PipelineSpecializationConstant> &p_specialization_constants, RID &);
	Error _production_output_owned_pipeline_preflight(GDExtensionDeviceExit::ProductionOutputPreparationScope &);
	Error _production_output_owned_render_pipeline_create(GDExtensionDeviceExit::ProductionOutputPreparationScope &, RID p_shader, FramebufferFormatID p_framebuffer_format, VertexFormatID p_vertex_format, RenderPrimitive p_render_primitive, const PipelineRasterizationState &p_rasterization_state, const PipelineMultisampleState &p_multisample_state, const PipelineDepthStencilState &p_depth_stencil_state, const PipelineColorBlendState &p_blend_state, BitField<PipelineDynamicStateFlags> p_dynamic_state_flags, uint32_t p_for_render_pass, const Vector<PipelineSpecializationConstant> &p_specialization_constants, RID &);
	Error _production_output_owned_render_pipeline_create_locked(GDExtensionDeviceExit::Registry &, GDExtensionDeviceExit::ProductionRequest &, uint64_t, uint32_t, RID p_shader, FramebufferFormatID p_framebuffer_format, VertexFormatID p_vertex_format, RenderPrimitive p_render_primitive, const PipelineRasterizationState &p_rasterization_state, const PipelineMultisampleState &p_multisample_state, const PipelineDepthStencilState &p_depth_stencil_state, const PipelineColorBlendState &p_blend_state, BitField<PipelineDynamicStateFlags> p_dynamic_state_flags, uint32_t p_for_render_pass, const Vector<PipelineSpecializationConstant> &p_specialization_constants, RID &);
	Error _production_output_owned_reserve(GDExtensionProductionPhysicalContextRefV1, GDExtensionDeviceExit::ProductionOutputPin &, uint32_t, uint64_t &);
	Error _production_output_owned_rollback(GDExtensionProductionPhysicalContextRefV1, GDExtensionDeviceExit::ProductionOutputPin &, uint64_t &);
	Error _production_output_owned_storage_create(GDExtensionProductionPhysicalContextRefV1, GDExtensionDeviceExit::ProductionOutputPin &, uint64_t, uint32_t, uint32_t, BitField<StorageBufferUsage>, RID &, NativeDisposalWitness &);
	Error _production_output_owned_indexed144_buffer_create(GDExtensionProductionPhysicalContextRefV1, GDExtensionDeviceExit::ProductionOutputPin &, uint64_t group, uint32_t ordinal, uint32_t role, uint32_t bytes, RID &, NativeDisposalWitness &);
	Error _production_output_owned_uniform_set_create(GDExtensionProductionPhysicalContextRefV1, GDExtensionDeviceExit::ProductionOutputPin &, uint64_t, uint32_t, const VectorView<Uniform> &, RID, uint32_t, RID &, NativeDisposalWitness &);
	// One exact buffer source per binding. Owned resources retain their original
	// slot group; imported sources name the accepted action's actual READ row.
	struct ProductionOutputGuardRecording {
		GDExtensionDeviceExit::ProductionRequest *request = nullptr;
		uint64_t request_serial = 0, pin_serial = 0;
		uint32_t action_ordinal = UINT32_MAX, count = 0;
		RID resources[16];
		NativeDisposalWitness witnesses[16];
	} production_output_guard_recording;
	Error _production_output_guard_begin_locked(GDExtensionDeviceExit::ProductionRequest &, GDExtensionDeviceExit::ProductionOutputPin &, uint64_t, uint64_t, const VectorView<RID> &);
	void _production_output_guard_end_locked();
	struct ProductionOutputUniformSource {
		RID buffer;
		uint64_t owned_group = 0;
		uint32_t owned_ordinal = UINT32_MAX;
		uint32_t resource_slot = UINT32_MAX, use_index = UINT32_MAX;
		uint64_t byte_offset = 0, byte_size = 0;
	};
	Error _production_output_owned_uniform_set_create(GDExtensionProductionPhysicalContextRefV1, GDExtensionDeviceExit::ProductionOutputPin &, uint64_t, uint32_t, const VectorView<Uniform> &, RID, uint32_t, RID &, NativeDisposalWitness &, const VectorView<ProductionOutputUniformSource> &);
	Error _production_output_owned_uniform_set_create(GDExtensionDeviceExit::ProductionOutputPreparationScope &, uint64_t, uint32_t, const VectorView<Uniform> &, RID, uint32_t, RID &, NativeDisposalWitness &, const VectorView<ProductionOutputUniformSource> &);
	Error _production_output_owned_uniform_set_create_locked(GDExtensionDeviceExit::Registry &, GDExtensionDeviceExit::ProductionRequest &, GDExtensionDeviceExit::ProductionOutputPin &, uint64_t, uint32_t, const VectorView<Uniform> &, RID, uint32_t, RID &, NativeDisposalWitness &, const VectorView<ProductionOutputUniformSource> &);

	Error _production_output_owned_seal(GDExtensionProductionPhysicalContextRefV1, GDExtensionDeviceExit::ProductionOutputPin &, uint64_t);
	Error _production_output_owned_seal_locked(GDExtensionDeviceExit::ProductionRequest &, uint64_t, uint64_t);
	Error _production_output_owned_create_preflight_locked(GDExtensionProductionPhysicalContextRefV1, GDExtensionDeviceExit::ProductionOutputPin &, uint64_t, uint32_t, GDExtensionDeviceExit::ProductionRequest *&);
	Error _production_output_owned_bind_locked(GDExtensionDeviceExit::ProductionRequest &, uint64_t, uint64_t, uint32_t, const NativeDisposalWitness &);
	Error _production_output_owned_bind(GDExtensionProductionPhysicalContextRefV1, GDExtensionDeviceExit::ProductionOutputPin &, uint64_t, uint32_t, const NativeDisposalWitness &);
	Error _production_output_owned_cancel_unbound(GDExtensionDeviceExit::ProductionOutputPin &, uint64_t);
	bool _production_output_cache_observer_callback_supported_locked(RID, const GDExtensionDeviceExit::ProductionRequest &, const GDExtensionDeviceExit::ProductionDisposalUse *);
	bool _production_output_callback_supported(RID);
	void _production_output_set_material_origin(RID, RID, uint64_t);
	Error _native_immutable_hold_expand_directory(const VectorView<RID> &, NativeImmutableHold &, uint32_t);
	Error _production_output_directory_bind_adopted_locked(GDExtensionDeviceExit::ProductionOutputPin &, uint64_t, const VectorView<RID> &, NativeOutputGroupBinding &);
	Error _production_output_directory_capture(GDExtensionProductionPhysicalContextRefV1, GDExtensionDeviceExit::ProductionOutputPin &, const VectorView<RID> &, uint32_t, NativeOutputGroupBinding &);
	Error _production_output_directory_return(GDExtensionDeviceExit::ProductionOutputPin &, NativeOutputGroupBinding &, const GDExtensionProductionServiceBudgetV1 &, GDExtensionDeviceExit::ProductionServiceUsage &);
	Error _production_output_directory_mark_root(GDExtensionDeviceExit::ProductionOutputPin &, const NativeOutputGroupBinding &, RID, bool, const GDExtensionProductionServiceBudgetV1 &, GDExtensionDeviceExit::ProductionServiceUsage &);
	// Shared primitives only. Callers must already retain authenticated original
	// Registry and RD locks. No scope/window or source permission is issued here.
	enum class NativeClosureMode {
		DEPENDENCIES,
		BIDIRECTIONAL,
		MATERIAL_DISPOSAL,
	};
	struct NativeMaterialDisposalBudget {
		uint32_t ordinary_limit;
		VectorView<RID> pass_observers;
		bool uses_ordinary_cell(RID p_rid, uint32_t p_pins) const {
			if (!p_pins) {
				for (uint32_t i = 0; i < pass_observers.size(); ++i) {
					if (pass_observers[i] == p_rid) {
						return false;
					}
				}
			}
			return true;
		}
	};
	bool _production_output_pass_observer_locked(RID, const GDExtensionDeviceExit::ProductionRequest &, uint64_t p_pin, uint64_t p_group, bool p_pipeline);
	Error _production_output_hold_inventory_locked(GDExtensionDeviceExit::ProductionRequest &, uint64_t p_reserved_group, const VectorView<NativeImmutableHold *> &, uint32_t p_limit, uint32_t &r_count, NativeClosureMode p_mode = NativeClosureMode::BIDIRECTIONAL, const NativeMaterialDisposalBudget *p_material_budget = nullptr);
	GDExtensionDeviceExit::QualificationPhysicalReturn *_native_immutable_qualification_return_locked(RID p_rid);
	template <typename Visitor>
	Error _native_immutable_visit_related_locked(RID p_rid, NativeClosureMode p_mode, Visitor &&p_visit);
	struct NativeProspectiveKey {
		RID actual;
		uint32_t future = UINT32_MAX;
		bool operator==(const NativeProspectiveKey &p_other) const { return actual == p_other.actual && future == p_other.future; }
	};
	struct NativeProspectiveInput {
		NativeProspectiveKey key;
		enum Kind { UNIFORM_BUFFER,
			STORAGE_BUFFER,
			TEXTURE,
			SAMPLER } kind = UNIFORM_BUFFER;
	};
	struct NativeProspectiveSymbol {
		enum Kind {
			FUTURE_VERTEX_ARRAY,
			FUTURE_RENDER_PIPELINE,
			FUTURE_UNIFORM_BUFFER,
			FUTURE_STORAGE_BUFFER,
			FUTURE_TEXTURE,
			FUTURE_UNIFORM_SET,
			FUTURE_FRAMEBUFFER
		} kind = FUTURE_VERTEX_ARRAY;
		Vector<RID> dependencies; // Unchanged legacy VA VBs / one pipeline shader.
		RID shader; // Exact original shader for a future uniform set only.
		Vector<NativeProspectiveInput> inputs; // Coalesced actual/future binding or attachment roots.
	};
	// Keys/counts only: not authority, immutable eligibility, or group admission.
	// Caller holds RD lock and must retain exact source/material plans.
	Error _native_prospective_closure_keys_locked(const VectorView<NativeProspectiveKey> &p_roots, const VectorView<NativeProspectiveSymbol> &p_symbols, uint32_t p_limit, NativeClosureMode p_mode, Vector<NativeProspectiveKey> &r_nodes);
	Error _native_prospective_closure_keys_locked(const VectorView<NativeProspectiveKey> &p_roots, const VectorView<NativeProspectiveSymbol> &p_symbols, uint32_t p_limit, bool p_bidirectional, Vector<NativeProspectiveKey> &r_nodes) {
		return _native_prospective_closure_keys_locked(p_roots, p_symbols, p_limit, p_bidirectional ? NativeClosureMode::BIDIRECTIONAL : NativeClosureMode::DEPENDENCIES, r_nodes);
	}
	struct NativeProspectiveHoldRoots {
		Vector<NativeProspectiveKey> roots;
		uint32_t limit = 256; // Actual leaf bound, not adoption group G.
	};
	// Private count/eligibility prerequisite only. Caller holds RD lock and supplies
	// exact retained-owner roots for NEW holds only, with factory symbols coalesced.
	// No scope, material raw-root admission, reservation or callback authority here.
	Error _native_prospective_hold_increments_locked(const VectorView<NativeProspectiveHoldRoots> &p_holds, const VectorView<NativeProspectiveSymbol> &p_symbols);
	struct NativeProspectiveMaterialOrigin {
		RID material;
		uint64_t generation = 0;
	};
	struct NativeProspectiveDisposalMetadata {
		uint32_t kind = UINT32_MAX;
		uint64_t serial = 0, native_driver_id = 0;
		bool qualified_borrow = false;
	};
	// Shared original-owner predicate from actual staging. Does not stage a cell.
	Error _production_output_resource_preflight_locked(GDExtensionDeviceExit::ProductionRequest &p_request, RID p_rid, uint32_t p_pins, const VectorView<NativeProspectiveMaterialOrigin> &p_origins, NativeProspectiveDisposalMetadata &r_metadata);
	// Read-only original reservation layout. pin_serial0 preserves inventory
	// semantics; authenticated admission/adoption must supply the original pin.
	Error _production_output_owned_destination_locked(GDExtensionDeviceExit::ProductionRequest &, uint64_t, uint32_t, GDExtensionDeviceExit::ProductionUseCell *&);
	Error _production_output_hold_reservation_locked(GDExtensionDeviceExit::ProductionRequest &, uint64_t p_pin_serial, uint64_t p_reserved_group, uint32_t p_limit, uint32_t &r_group_index, bool p_require_unstaged = true);
	Error _production_output_hold_stage_locked(GDExtensionDeviceExit::ProductionRequest &, uint64_t p_reserved_group, const VectorView<NativeImmutableHold *> &, uint32_t p_limit, uint32_t &r_count, NativeClosureMode p_mode = NativeClosureMode::BIDIRECTIONAL, const NativeMaterialDisposalBudget *p_material_budget = nullptr);
	void _production_output_hold_inventory_clear_locked(GDExtensionDeviceExit::ProductionRequest &, uint64_t p_reserved_group);
	Error _production_output_hold_adopt_locked(GDExtensionDeviceExit::ProductionRequest &, uint64_t p_pin_serial, uint64_t p_reserved_group, const VectorView<NativeImmutableHold *> &, uint32_t p_limit, uint64_t &r_group, NativeClosureMode p_mode = NativeClosureMode::BIDIRECTIONAL, const NativeMaterialDisposalBudget *p_material_budget = nullptr);
	Error _production_output_hold_capture_locked(GDExtensionProductionPhysicalContextRefV1, GDExtensionDeviceExit::ProductionOutputPin &, NativeImmutableHold &, uint64_t &);
	Error _production_output_hold_returned_locked(GDExtensionDeviceExit::ProductionOutputPin &, uint64_t, GDExtensionDeviceExit::ProductionDisposalObservation &);
	Error _production_output_hold_capture(GDExtensionProductionPhysicalContextRefV1, GDExtensionDeviceExit::ProductionOutputPin &, NativeImmutableHold &, uint64_t &);
	bool _production_output_hold_contains(GDExtensionDeviceExit::ProductionOutputPin &, uint64_t, RID);
	bool _production_output_owned_storage_contains(GDExtensionDeviceExit::ProductionOutputPin &, uint64_t, RID);
	Error _production_output_hold_begin_return(GDExtensionDeviceExit::ProductionOutputPin &, uint64_t);
	Error _production_output_retire_service(GDExtensionDeviceExit::ProductionOutputPin &, uint64_t, const GDExtensionProductionServiceBudgetV1 &, GDExtensionDeviceExit::ProductionServiceUsage &, GDExtensionDeviceExit::ProductionDisposalObservation &);
	Error _production_output_hold_returned(GDExtensionDeviceExit::ProductionOutputPin &, uint64_t, GDExtensionDeviceExit::ProductionDisposalObservation &);
	GDExtensionDeviceExit::ProductionDisposalUse **_production_disposal_head(RID, uint32_t &, uint64_t &, uint64_t &);
	bool _production_disposal_belongs(RID, const GDExtensionDeviceExit::ProductionRequest *);
	const GDExtensionDeviceExit::ProductionRequest *production_disposal_drop_owner = nullptr;
	void _production_disposal_enqueued(GDExtensionDeviceExit::ProductionDisposalUse *&);
	void _production_disposal_returned(GDExtensionDeviceExit::ProductionDisposalUse *&);
	Error _native_disposal_preflight() const;
	RID _storage_buffer_create_internal(uint32_t p_bytes, Span<uint8_t> p_data, BitField<StorageBufferUsage> p_usage, BitField<BufferCreationBits> p_creation_bits, const NativeDisposalWitness *p_native_disposal);
	RID _vertex_buffer_create_internal(uint32_t p_size_bytes, Span<uint8_t> p_data, BitField<BufferCreationBits> p_creation_bits, const NativeDisposalWitness *p_native_disposal);
	RID _index_buffer_create_internal(uint32_t p_index_count, IndexBufferFormat p_format, Span<uint8_t> p_data, bool p_use_restart_indices, BitField<BufferCreationBits> p_creation_bits, const NativeDisposalWitness *p_native_disposal);
#ifdef TESTS_ENABLED
	Error _test_native_immutable_visit_related_locked(RID p_rid, NativeClosureMode p_mode, Vector<RID> &r_visited);
#endif
	// Disposal observations only: neither content holds nor recording/completion authority.
	Error _native_disposal_sampler_create(const SamplerState &p_state, RID &r_rid, NativeDisposalWitness &r_witness);
	Error _native_disposal_depth_texture_create(uint32_t p_width, uint32_t p_height, RID &r_rid, NativeDisposalWitness &r_witness);
	Error _native_disposal_depth_framebuffer_create(const NativeDisposalWitness &p_texture, RID &r_rid, NativeDisposalWitness &r_witness);
	Error _native_disposal_depth_sample_set_create(const NativeDisposalWitness &p_sampler, const NativeDisposalWitness &p_texture, RID p_shader, uint32_t p_set, uint32_t p_binding, RID &r_rid, NativeDisposalWitness &r_witness);
	Error _native_disposal_storage_create(uint32_t p_bytes, BitField<StorageBufferUsage> p_usage, RID &r_rid, NativeDisposalWitness &r_witness);
	Error _native_disposal_uniform_set_create(const VectorView<Uniform> &p_uniforms, RID p_shader, uint32_t p_set, RID &r_rid, NativeDisposalWitness &r_witness, const GDExtensionDeviceExit::ProductionRequest *p_owner = nullptr, uint64_t p_group = 0, uint64_t p_root = 0, uint32_t p_ordinal = UINT32_MAX, const VectorView<ProductionOutputUniformSource> *p_sources = nullptr);
	Error _native_disposal_free(const NativeDisposalWitness &p_witness);
	Error _native_disposal_observe(const NativeDisposalWitness &p_witness, NativeDisposalWitness::Report &r_report) const;
	// Live capture snapshots actual original driver bytes; later observation
	// follows retained witnesses across RID invalidation and physical return.
	Error _native_disposal_depth_allocation_quote(uint32_t p_width, uint32_t p_height, NativeDepthAllocationQuote &r_quote) const;
	Error _native_disposal_depth_allocation_quote_observe(const NativeDepthAllocationQuote &p_quote, NativeDepthAllocationQuote::Report &r_report) const;
	// Failed actual verification preserves created RID/witness and projection;
	// the original owner must retire that prefix before its reservation returns.
	Error _native_disposal_depth_texture_create_quoted(const NativeDepthAllocationQuote &p_quote, RID &r_rid, NativeDisposalWitness &r_witness, NativeDepthAllocationProjection &r_projection, NativeDepthAllocationQuote::CreateOutcome &r_outcome);
	Error _native_disposal_depth_allocation_capture(const NativeDisposalWitness &p_depth, const NativeDisposalWitness &p_framebuffer, NativeDepthAllocationProjection &r_projection);
	Error _native_disposal_depth_allocation_observe(const NativeDepthAllocationProjection &p_projection, NativeDepthAllocationProjection::Report &r_report) const;
	Error _native_disposal_maintenance();
	struct NativeDisposalBudget {
		uint32_t receipts = 0;
		uint32_t passes = 0;
		uint64_t deadline_usec = 0;
	};
	struct NativeDisposalUsage {
		uint32_t polls = 0;
		uint32_t frees = 0;
		uint32_t issues = 0;
		uint32_t retains = 0;
		uint32_t releases = 0;
		uint32_t recycles = 0;
		uint32_t passes = 0;
	};
	static constexpr uint32_t NATIVE_HEIGHT_RANGE_CAPACITY = 64;
	LocalVector<Ref<NativeHeightRange>> native_height_ranges;
	uint64_t next_native_height_range_serial = 1;
	uint32_t native_height_reader_return_cursor = 0;
	Ref<NativeHeightRange> native_height_active_checked_range;
	bool native_height_finalization_started = false;
	bool native_height_finalization_drained = false;
	Error _native_height_range_validate(const Ref<NativeHeightRange> &p_range) const;
	Error _native_height_range_prepare_checked_capture(RendererRD::HeightCaptureCheckedSink &r_sink, Ref<NativeHeightRange> &r_range);
	// Pure original-object validation: no submit, poll, charge or cursor change.
	Error _native_height_range_validate_checked_source(const Ref<NativeHeightRange> &p_range, const RendererRD::HeightCaptureCheckedSink &p_sink, const NativeDisposalWitness &p_original_depth, NativeHeightRange::Snapshot &r_snapshot) const;
	Error _native_height_range_enter_checked_call(const Ref<NativeHeightRange> &p_range, RendererRD::HeightCaptureCheckedSink &r_sink);
	Error _native_height_range_enroll_original_record(const Ref<NativeHeightRange> &p_range, RendererRD::HeightCaptureCheckedSink &r_sink, uint32_t p_business_index, bool p_cleanup);
	Error _native_height_range_close_checked_capture(const Ref<NativeHeightRange> &p_range, RendererRD::HeightCaptureCheckedSink &r_sink);
	Error _native_height_range_prepare(Ref<NativeHeightRange> &r_range);
	Error _native_height_range_prepare_sized(Ref<NativeHeightRange> &r_range, uint32_t p_graph_capacity, uint32_t p_transfer_capacity);
	Error _native_height_reader_prepare(const Ref<NativeHeightRange> &p_producer, RID p_sampled_uniform_set, uint32_t p_set_index, Ref<NativeHeightRange> &r_reader);
	Error _native_height_reader_begin(const Ref<NativeHeightRange> &p_reader, ComputeListID &r_list);
	Error _native_height_reader_dispatch(const Ref<NativeHeightRange> &p_reader, ComputeListID p_list, uint32_t p_x, uint32_t p_y, uint32_t p_z);
	Error _native_height_reader_error(const Ref<NativeHeightRange> &p_reader, bool &r_unknown);
	void _compute_list_add_barrier_recorded(ComputeListID p_list, const Ref<NativeHeightRange> &p_next);
	Error _native_height_reader_request_return(const Ref<NativeHeightRange> &p_reader);
	Error _native_height_reader_returns_step(const NativeDisposalBudget &p_budget, NativeDisposalUsage &r_usage);
	Error _native_height_reader_returns_step(const NativeDisposalBudget &p_budget, NativeDisposalUsage &r_usage, bool *r_row_admitted);
	// Caller must retain/authenticate its original RT child and physical source closure.
	Error _native_height_range_service_frame_preflight(const Ref<NativeHeightRange> &p_range);
	Error _native_height_range_service_step(const Ref<NativeHeightRange> &p_range, bool p_request_return, const NativeDisposalBudget &p_budget, NativeDisposalUsage &r_usage, NativeHeightRange::Snapshot &r_snapshot, bool &r_row_admitted);
	Error _native_height_reader_finish(const Ref<NativeHeightRange> &p_reader, bool &r_closed);
	Error _native_height_reader_validate_sample(const Ref<NativeHeightRange> &p_reader);
	Error _native_height_reader_enroll(const Ref<NativeHeightRange> &p_reader, const RDG::RecordHandle &p_handle);
	Error _native_height_range_record_depth_clear(const Ref<NativeHeightRange> &p_range, const NativeDisposalWitness &p_depth, const NativeDisposalWitness &p_framebuffer, float p_clear_depth);
	Error _native_height_range_close(const Ref<NativeHeightRange> &p_range);
	void _native_height_range_snapshot(const Ref<NativeHeightRange> &p_range, NativeHeightRange::Snapshot &r_snapshot) const;
	Error _native_height_range_observe(const Ref<NativeHeightRange> &p_range, const NativeDisposalBudget &p_budget, NativeDisposalUsage &r_usage, NativeHeightRange::Snapshot &r_snapshot);
	Error _native_height_range_return(const Ref<NativeHeightRange> &p_range, const NativeDisposalBudget &p_budget, NativeDisposalUsage &r_usage);
	void _native_height_seal_frame(uint32_t p_frame);
	Error _native_height_issue_slot(uint32_t p_frame, uint64_t p_epoch, uint32_t p_slot, RDD::CommandBufferID p_command, Error p_error, const RDD::QueueCallReport &p_report);
	Error _native_height_retain_frame_sources(uint32_t p_frame);
	Error _native_height_retain_sources(const Ref<NativeHeightRange> &p_range);
	Error _native_height_ranges_prepare_finalization();
	// WORK accounts command recording/CPU phases only. Receipts count actual
	// native observation, ownership return, issue and physical free calls.
	enum class NativeDisposalWork : uint8_t { POLL,
		FREE,
		ISSUE,
		RETAIN,
		RELEASE,
		RECYCLE,
		WORK };
	std::atomic<bool> native_disposal_active = false;
	std::atomic<bool> native_disposal_production_owned = false;
	uint64_t next_native_disposal_serial = 1;
	struct NativeDisposalContinuation {
		uint64_t serial = 0;
		NativeDisposalWitness scene_selection;
		Ref<NativeHeightRange> height_selection; // Original mechanical selector; caller owns business authority.
		List<Framebuffer>::Element *scene_framebuffer_cursor = nullptr;
		List<Texture>::Element *scene_texture_cursor = nullptr;
		bool scene_scan_started = false;
		uint32_t scene_disposal_phase = 0;
		uint64_t scene_allocation_size = 0;
		const GDExtensionDeviceExit::ProductionRequest *production_owner = nullptr;
		bool in_place_no_disposal = false;
		uint32_t phase = 0;
		uint32_t target = 0;
		uint32_t end_phase = 0;
		uint32_t begin_phase = 0;
		uint32_t slot = 0;
		uint32_t slot_count = 0;
		RDD::CommandBufferID command_buffer;
	} native_disposal_continuation;
	const NativeDisposalBudget *native_disposal_budget = nullptr;
	NativeDisposalUsage *native_disposal_usage = nullptr;
	bool _native_disposal_available(NativeDisposalWork p_work, uint32_t p_count = 1) const;
	bool _native_disposal_admit(NativeDisposalWork p_work, uint32_t p_count = 1);
	Error _production_output_drop_step(GDExtensionDeviceExit::ProductionRequest &, const NativeDisposalBudget &, NativeDisposalUsage &);
	Error _native_disposal_stall_step(uint32_t p_frame);
	bool _native_disposal_charge(const NativeDisposalBudget &p_budget, NativeDisposalUsage &r_usage, NativeDisposalWork p_work);
	Error _native_disposal_maintenance_step(const NativeDisposalBudget &p_budget, NativeDisposalUsage &r_usage, const GDExtensionDeviceExit::ProductionRequest *p_production_owner = nullptr, const NativeDisposalWitness *p_scene_selection = nullptr, bool p_in_place_no_disposal = false);
	Error _native_disposal_maintenance_step(const NativeDisposalBudget &p_budget, NativeDisposalUsage &r_usage, const GDExtensionDeviceExit::ProductionRequest *p_production_owner, const NativeDisposalWitness *p_scene_selection, const Ref<NativeHeightRange> &p_height_selection, bool p_in_place_no_disposal = false);
	Error _production_mq_poll_transfer_worker_nonblocking(RID p_rid, const NativeDisposalBudget &p_budget, NativeDisposalUsage &r_usage);
	Error _production_mq_drain_owned_disposals_step(const GDExtensionDeviceExit::ProductionRequest &p_request, const GDExtensionDeviceExit::QualificationPhysicalReturn *const *p_fb_physicals, uint32_t p_fb_count, const NativeDisposalBudget &p_budget, NativeDisposalUsage &r_usage);
	Error _native_scene_disposal_maintenance(const NativeDisposalWitness &p_selection);
	Error _free_pending_scene_resource_step(int p_frame, const NativeDisposalBudget &p_budget, NativeDisposalUsage &r_usage);
	void _capture_disposal_cutoff(uint32_t p_frame);
	Error _free_pending_resources_step(int p_frame, const NativeDisposalBudget &p_budget, NativeDisposalUsage &r_usage);

	bool _native_disposal_enqueue(NativeDisposalWitness &p_witness, uint64_t p_rid, uint64_t p_serial, uint64_t p_backing);
	void _native_disposal_returned(NativeDisposalWitness &p_witness, uint64_t p_rid, uint64_t p_serial, uint64_t p_backing);

	RID _qualification_uniform_set_create(const VectorView<Uniform> &, RID, uint32_t, GDExtensionDeviceExit::QualificationPhysicalReturn *, const LocalVector<GDExtensionDeviceExit::QualificationPhysicalReturn *> &);
	RID _uniform_set_create_qualification(const VectorView<Uniform> &, RID, uint32_t, bool, GDExtensionDeviceExit::QualificationPhysicalReturn *, const LocalVector<GDExtensionDeviceExit::QualificationPhysicalReturn *> *, const NativeDisposalWitness *p_native_disposal = nullptr, const GDExtensionDeviceExit::ProductionRequest *p_production = nullptr, const VectorView<ProductionOutputUniformSource> *p_sources = nullptr);
	Error last_uniform_set_create_error = OK;
	Error _qualification_texture_upload(RID, const uint8_t *, uint32_t, QualificationUploadProgress &);
	RID_Owner<UniformSet, true> uniform_set_owner;

	void _uniform_set_update_shared(UniformSet *p_uniform_set);
	Error _uniform_set_update_clears(UniformSet *p_uniform_set);
	Error _uniform_set_admit_clear_transfers(UniformSet *p_set);

public:
	Error get_last_uniform_set_create_error() const { return last_uniform_set_create_error; }
	/** Bake a set of uniforms that can be bound at runtime with the given shader.
	 * @remark				Setting p_linear_pool = true while keeping the RID around for longer than the current frame will result in undefined behavior.
	 * @param p_uniforms	The uniforms to bake into a set.
	 * @param p_shader		The shader you intend to bind these uniforms with.
	 * @param p_set_index	The set. Should be in range [0; 4)
	 *						The value 4 comes from physical_device_properties.limits.maxBoundDescriptorSets. Vulkan only guarantees maxBoundDescriptorSets >= 4 (== 4 is very common on Mobile).
	 * @param p_linear_pool	If you call this function every frame (and free the returned RID within the same frame!), set it to true for better performance.
	 *						If you plan on keeping the return value around for more than one frame (e.g. Sets that are created once and reused forever) you MUST set it to false.
	 * @return				Baked descriptor set.
	 */
	RID uniform_set_create(const VectorView<Uniform> &p_uniforms, RID p_shader, uint32_t p_shader_set, bool p_linear_pool = false);
	bool uniform_set_is_valid(RID p_uniform_set);
	void uniform_set_set_invalidation_callback(RID p_uniform_set, InvalidationCallback p_callback, void *p_userdata);

	bool uniform_sets_have_linear_pools() const;

	/*******************/
	/**** PIPELINES ****/
	/*******************/

	// Render pipeline contains ALL the
	// information required for drawing.
	// This includes all the rasterizer state
	// as well as shader used, framebuffer format,
	// etc.
	// While the pipeline is just a single object
	// (VkPipeline) a lot of values are also saved
	// here to do validation (vulkan does none by
	// default) and warn the user if something
	// was not supplied as intended.
private:
	struct SharedRenderPipelineKey {
		RID shader_rid;
		uint64_t shader_driver_id = 0;
		FramebufferFormatID framebuffer_format = INVALID_ID;
		uint32_t for_render_pass = 0;
		VertexFormatID vertex_format = INVALID_ID;
		uint64_t driver_vertex_format_id = 0;
		RenderPrimitive render_primitive = RENDER_PRIMITIVE_MAX;
		uint32_t dynamic_state_flags = 0;
		PipelineRasterizationState rasterization_state;
		PipelineMultisampleState multisample_state;
		PipelineDepthStencilState depth_stencil_state;
		PipelineColorBlendState color_blend_state;
		Vector<PipelineSpecializationConstant> specialization_constants;

		static _FORCE_INLINE_ uint32_t float_bits(float p_value) {
			uint32_t bits = 0;
			memcpy(&bits, &p_value, sizeof(uint32_t));
			return bits;
		}

		static _FORCE_INLINE_ uint32_t spec_const_bits(const PipelineSpecializationConstant &p_sc) {
			return p_sc.type == PIPELINE_SPECIALIZATION_CONSTANT_TYPE_BOOL ? (p_sc.bool_value ? 1u : 0u) : p_sc.int_value;
		}

		static _FORCE_INLINE_ bool stencil_op_equal(const PipelineDepthStencilState::StencilOperationState &p_a, const PipelineDepthStencilState::StencilOperationState &p_b) {
			return p_a.fail == p_b.fail &&
					p_a.pass == p_b.pass &&
					p_a.depth_fail == p_b.depth_fail &&
					p_a.compare == p_b.compare &&
					p_a.compare_mask == p_b.compare_mask &&
					p_a.write_mask == p_b.write_mask &&
					p_a.reference == p_b.reference;
		}

		bool operator==(const SharedRenderPipelineKey &p_other) const {
			if (shader_rid != p_other.shader_rid ||
					shader_driver_id != p_other.shader_driver_id ||
					framebuffer_format != p_other.framebuffer_format ||
					for_render_pass != p_other.for_render_pass ||
					vertex_format != p_other.vertex_format ||
					driver_vertex_format_id != p_other.driver_vertex_format_id ||
					render_primitive != p_other.render_primitive ||
					dynamic_state_flags != p_other.dynamic_state_flags) {
				return false;
			}
			if (rasterization_state.enable_depth_clamp != p_other.rasterization_state.enable_depth_clamp ||
					rasterization_state.discard_primitives != p_other.rasterization_state.discard_primitives ||
					rasterization_state.wireframe != p_other.rasterization_state.wireframe ||
					rasterization_state.cull_mode != p_other.rasterization_state.cull_mode ||
					rasterization_state.front_face != p_other.rasterization_state.front_face ||
					rasterization_state.depth_bias_enabled != p_other.rasterization_state.depth_bias_enabled ||
					float_bits(rasterization_state.depth_bias_constant_factor) != float_bits(p_other.rasterization_state.depth_bias_constant_factor) ||
					float_bits(rasterization_state.depth_bias_clamp) != float_bits(p_other.rasterization_state.depth_bias_clamp) ||
					float_bits(rasterization_state.depth_bias_slope_factor) != float_bits(p_other.rasterization_state.depth_bias_slope_factor) ||
					float_bits(rasterization_state.line_width) != float_bits(p_other.rasterization_state.line_width) ||
					rasterization_state.patch_control_points != p_other.rasterization_state.patch_control_points) {
				return false;
			}
			if (multisample_state.sample_count != p_other.multisample_state.sample_count ||
					multisample_state.enable_sample_shading != p_other.multisample_state.enable_sample_shading ||
					float_bits(multisample_state.min_sample_shading) != float_bits(p_other.multisample_state.min_sample_shading) ||
					multisample_state.enable_alpha_to_coverage != p_other.multisample_state.enable_alpha_to_coverage ||
					multisample_state.enable_alpha_to_one != p_other.multisample_state.enable_alpha_to_one ||
					multisample_state.sample_mask.size() != p_other.multisample_state.sample_mask.size()) {
				return false;
			}
			for (int i = 0; i < multisample_state.sample_mask.size(); i++) {
				if (multisample_state.sample_mask[i] != p_other.multisample_state.sample_mask[i]) {
					return false;
				}
			}
			if (depth_stencil_state.enable_depth_test != p_other.depth_stencil_state.enable_depth_test ||
					depth_stencil_state.enable_depth_write != p_other.depth_stencil_state.enable_depth_write ||
					depth_stencil_state.depth_compare_operator != p_other.depth_stencil_state.depth_compare_operator ||
					depth_stencil_state.enable_depth_range != p_other.depth_stencil_state.enable_depth_range ||
					float_bits(depth_stencil_state.depth_range_min) != float_bits(p_other.depth_stencil_state.depth_range_min) ||
					float_bits(depth_stencil_state.depth_range_max) != float_bits(p_other.depth_stencil_state.depth_range_max) ||
					depth_stencil_state.enable_stencil != p_other.depth_stencil_state.enable_stencil ||
					!stencil_op_equal(depth_stencil_state.front_op, p_other.depth_stencil_state.front_op) ||
					!stencil_op_equal(depth_stencil_state.back_op, p_other.depth_stencil_state.back_op)) {
				return false;
			}
			if (color_blend_state.enable_logic_op != p_other.color_blend_state.enable_logic_op ||
					color_blend_state.logic_op != p_other.color_blend_state.logic_op ||
					float_bits(color_blend_state.blend_constant.r) != float_bits(p_other.color_blend_state.blend_constant.r) ||
					float_bits(color_blend_state.blend_constant.g) != float_bits(p_other.color_blend_state.blend_constant.g) ||
					float_bits(color_blend_state.blend_constant.b) != float_bits(p_other.color_blend_state.blend_constant.b) ||
					float_bits(color_blend_state.blend_constant.a) != float_bits(p_other.color_blend_state.blend_constant.a) ||
					color_blend_state.attachments.size() != p_other.color_blend_state.attachments.size()) {
				return false;
			}
			for (int i = 0; i < color_blend_state.attachments.size(); i++) {
				const PipelineColorBlendState::Attachment &a = color_blend_state.attachments[i];
				const PipelineColorBlendState::Attachment &b = p_other.color_blend_state.attachments[i];
				if (a.enable_blend != b.enable_blend ||
						a.src_color_blend_factor != b.src_color_blend_factor ||
						a.dst_color_blend_factor != b.dst_color_blend_factor ||
						a.color_blend_op != b.color_blend_op ||
						a.src_alpha_blend_factor != b.src_alpha_blend_factor ||
						a.dst_alpha_blend_factor != b.dst_alpha_blend_factor ||
						a.alpha_blend_op != b.alpha_blend_op ||
						a.write_r != b.write_r ||
						a.write_g != b.write_g ||
						a.write_b != b.write_b ||
						a.write_a != b.write_a) {
					return false;
				}
			}
			if (specialization_constants.size() != p_other.specialization_constants.size()) {
				return false;
			}
			for (int i = 0; i < specialization_constants.size(); i++) {
				const PipelineSpecializationConstant &a = specialization_constants[i];
				const PipelineSpecializationConstant &b = p_other.specialization_constants[i];
				if (a.type != b.type || a.constant_id != b.constant_id || spec_const_bits(a) != spec_const_bits(b)) {
					return false;
				}
			}
			return true;
		}
	};

	struct SharedRenderPipelineKeyHasher {
		static _FORCE_INLINE_ uint32_t hash_stencil_op(const PipelineDepthStencilState::StencilOperationState &p_op, uint32_t p_h) {
			p_h = hash_murmur3_one_32(uint32_t(p_op.fail), p_h);
			p_h = hash_murmur3_one_32(uint32_t(p_op.pass), p_h);
			p_h = hash_murmur3_one_32(uint32_t(p_op.depth_fail), p_h);
			p_h = hash_murmur3_one_32(uint32_t(p_op.compare), p_h);
			p_h = hash_murmur3_one_32(p_op.compare_mask, p_h);
			p_h = hash_murmur3_one_32(p_op.write_mask, p_h);
			p_h = hash_murmur3_one_32(p_op.reference, p_h);
			return p_h;
		}

		static _FORCE_INLINE_ uint32_t hash(const SharedRenderPipelineKey &p_key) {
			uint32_t h = hash_murmur3_one_64(p_key.shader_rid.get_id());
			h = hash_murmur3_one_64(p_key.shader_driver_id, h);
			h = hash_murmur3_one_64(uint64_t(p_key.framebuffer_format), h);
			h = hash_murmur3_one_32(p_key.for_render_pass, h);
			h = hash_murmur3_one_64(uint64_t(p_key.vertex_format), h);
			h = hash_murmur3_one_64(p_key.driver_vertex_format_id, h);
			h = hash_murmur3_one_32(uint32_t(p_key.render_primitive), h);
			h = hash_murmur3_one_32(p_key.dynamic_state_flags, h);

			const uint32_t raster_flags = (p_key.rasterization_state.enable_depth_clamp ? 1u : 0u) |
					(p_key.rasterization_state.discard_primitives ? 2u : 0u) |
					(p_key.rasterization_state.wireframe ? 4u : 0u) |
					(p_key.rasterization_state.depth_bias_enabled ? 8u : 0u) |
					(uint32_t(p_key.rasterization_state.cull_mode) << 4) |
					(uint32_t(p_key.rasterization_state.front_face) << 8);
			h = hash_murmur3_one_32(raster_flags, h);
			h = hash_murmur3_one_32(SharedRenderPipelineKey::float_bits(p_key.rasterization_state.depth_bias_constant_factor), h);
			h = hash_murmur3_one_32(SharedRenderPipelineKey::float_bits(p_key.rasterization_state.depth_bias_clamp), h);
			h = hash_murmur3_one_32(SharedRenderPipelineKey::float_bits(p_key.rasterization_state.depth_bias_slope_factor), h);
			h = hash_murmur3_one_32(SharedRenderPipelineKey::float_bits(p_key.rasterization_state.line_width), h);
			h = hash_murmur3_one_32(p_key.rasterization_state.patch_control_points, h);

			const uint32_t ms_flags = uint32_t(p_key.multisample_state.sample_count) |
					(p_key.multisample_state.enable_sample_shading ? (1u << 8) : 0u) |
					(p_key.multisample_state.enable_alpha_to_coverage ? (1u << 9) : 0u) |
					(p_key.multisample_state.enable_alpha_to_one ? (1u << 10) : 0u);
			h = hash_murmur3_one_32(ms_flags, h);
			h = hash_murmur3_one_32(SharedRenderPipelineKey::float_bits(p_key.multisample_state.min_sample_shading), h);
			h = hash_murmur3_one_32(uint32_t(p_key.multisample_state.sample_mask.size()), h);
			for (int i = 0; i < p_key.multisample_state.sample_mask.size(); i++) {
				h = hash_murmur3_one_32(p_key.multisample_state.sample_mask[i], h);
			}

			const uint32_t ds_flags = (p_key.depth_stencil_state.enable_depth_test ? 1u : 0u) |
					(p_key.depth_stencil_state.enable_depth_write ? 2u : 0u) |
					(p_key.depth_stencil_state.enable_depth_range ? 4u : 0u) |
					(p_key.depth_stencil_state.enable_stencil ? 8u : 0u) |
					(uint32_t(p_key.depth_stencil_state.depth_compare_operator) << 4);
			h = hash_murmur3_one_32(ds_flags, h);
			h = hash_murmur3_one_32(SharedRenderPipelineKey::float_bits(p_key.depth_stencil_state.depth_range_min), h);
			h = hash_murmur3_one_32(SharedRenderPipelineKey::float_bits(p_key.depth_stencil_state.depth_range_max), h);
			h = hash_stencil_op(p_key.depth_stencil_state.front_op, h);
			h = hash_stencil_op(p_key.depth_stencil_state.back_op, h);

			h = hash_murmur3_one_32((p_key.color_blend_state.enable_logic_op ? 1u : 0u) | (uint32_t(p_key.color_blend_state.logic_op) << 1), h);
			h = hash_murmur3_one_32(SharedRenderPipelineKey::float_bits(p_key.color_blend_state.blend_constant.r), h);
			h = hash_murmur3_one_32(SharedRenderPipelineKey::float_bits(p_key.color_blend_state.blend_constant.g), h);
			h = hash_murmur3_one_32(SharedRenderPipelineKey::float_bits(p_key.color_blend_state.blend_constant.b), h);
			h = hash_murmur3_one_32(SharedRenderPipelineKey::float_bits(p_key.color_blend_state.blend_constant.a), h);
			h = hash_murmur3_one_32(uint32_t(p_key.color_blend_state.attachments.size()), h);
			for (int i = 0; i < p_key.color_blend_state.attachments.size(); i++) {
				const PipelineColorBlendState::Attachment &a = p_key.color_blend_state.attachments[i];
				const uint32_t a_bits = (a.enable_blend ? 1u : 0u) |
						(a.write_r ? 2u : 0u) |
						(a.write_g ? 4u : 0u) |
						(a.write_b ? 8u : 0u) |
						(a.write_a ? 16u : 0u) |
						(uint32_t(a.color_blend_op) << 5) |
						(uint32_t(a.alpha_blend_op) << 9);
				h = hash_murmur3_one_32(a_bits, h);
				h = hash_murmur3_one_32(uint32_t(a.src_color_blend_factor) | (uint32_t(a.dst_color_blend_factor) << 8) |
								(uint32_t(a.src_alpha_blend_factor) << 16) | (uint32_t(a.dst_alpha_blend_factor) << 24),
						h);
			}

			h = hash_murmur3_one_32(uint32_t(p_key.specialization_constants.size()), h);
			for (int i = 0; i < p_key.specialization_constants.size(); i++) {
				const PipelineSpecializationConstant &sc = p_key.specialization_constants[i];
				h = hash_murmur3_one_32(uint32_t(sc.type) | (sc.constant_id << 8), h);
				h = hash_murmur3_one_32(SharedRenderPipelineKey::spec_const_bits(sc), h);
			}

			return hash_fmix32(h);
		}
	};

	struct SharedRenderPipeline {
		SharedRenderPipelineKey key;
		RDD::PipelineID driver_id;
		uint32_t live_refs = 0;
		bool in_cache = false;
	};

	// Leaf mutex protecting shared driver render pipeline deduplication across
	// emitters and background pipeline compilation (never held across driver calls).
	Mutex shared_render_pipeline_cache_mutex;
	HashMap<SharedRenderPipelineKey, SharedRenderPipeline *, SharedRenderPipelineKeyHasher> shared_render_pipeline_cache;
	HashMap<RID, LocalVector<SharedRenderPipeline *>> shared_render_pipelines_by_shader;

	struct RenderPipeline {
		NativeImmutableHold *material_shader_hold = nullptr;
		SharedRenderPipeline *shared_driver_pipeline = nullptr;
		uint32_t qualification_users = 0;
		GDExtensionDeviceExit::QualificationPhysicalReturn *qualification_return = nullptr;
		// This edge survives RID invalidation and returns after the actual driver free.
		GDExtensionDeviceExit::QualificationPhysicalReturn *qualification_dependency = nullptr;
		GDExtensionDeviceExit::ProductionDisposalUse *production_disposal_uses = nullptr;
		uint32_t native_immutable_holds = 0;
		bool native_immutable_retire_requested = false;
		bool native_external_access = false;
		// Original creation facts needed by checked drawing in every build.
		struct Validation {
			FramebufferFormatID framebuffer_format = INVALID_ID;
			uint32_t render_pass = 0;
			VertexFormatID vertex_format = INVALID_ID;
			RenderPrimitive primitive = RENDER_PRIMITIVE_MAX;
#ifdef DEBUG_ENABLED
			uint32_t dynamic_state = 0;
			bool uses_restart_indices = false;
			uint32_t primitive_minimum = 0;
			uint32_t primitive_divisor = 0;
#endif
		} validation;
		// Actual pipeline.
		RID shader;
		RDD::ShaderID shader_driver_id;
		uint32_t shader_layout_hash = 0;
		Vector<uint32_t> set_formats;
		RDD::PipelineID driver_id;
		BitField<RDD::PipelineStageBits> stage_bits = {};
		uint32_t push_constant_size = 0;
	};

	void _dispose_render_pipeline_driver_id(RenderPipeline &p_pipeline);
	void _shared_render_pipeline_evict_shader(RID p_shader);

	RID_Owner<RenderPipeline, true> render_pipeline_owner;
	Error _native_render_pipeline_validate_values(RID, FramebufferFormatID &, VertexFormatID, RenderPrimitive, const PipelineRasterizationState &, const PipelineMultisampleState &, const PipelineDepthStencilState &, const PipelineColorBlendState &, BitField<PipelineDynamicStateFlags>, uint32_t, const Vector<PipelineSpecializationConstant> &, GDExtensionDeviceExit::QualificationPhysicalReturn *, RID, GDExtensionDeviceExit::ProductionUseCell *, bool p_allow_default_framebuffer, const Vector<VertexAttribute> *p_future_attributes, Shader *&, FramebufferFormat &, RDD::VertexFormatID &);
	// Private physical prerequisite only; the original typed caller supplies selection authority.
	Error _production_material_pipeline_reserve_locked(GDExtensionDeviceExit::Registry &, GDExtensionDeviceExit::ProductionRequest &, uint32_t);
	Error _production_material_pipeline_cleanup_locked(GDExtensionDeviceExit::Registry &, GDExtensionDeviceExit::ProductionRequest &, uint32_t);
	Error _production_material_pipeline_destination_locked(GDExtensionDeviceExit::Registry &, GDExtensionDeviceExit::ProductionRequest &, uint32_t);
	Error _production_material_pipeline_create_locked(GDExtensionDeviceExit::Registry &, GDExtensionDeviceExit::ProductionRequest &, uint32_t, NativeImmutableHold &, RID p_shader, FramebufferFormatID p_framebuffer_format, VertexFormatID p_vertex_format, RenderPrimitive p_render_primitive, const PipelineRasterizationState &p_rasterization_state, const PipelineMultisampleState &p_multisample_state, const PipelineDepthStencilState &p_depth_stencil_state, const PipelineColorBlendState &p_blend_state, BitField<PipelineDynamicStateFlags> p_dynamic_state_flags, uint32_t p_for_render_pass, const Vector<PipelineSpecializationConstant> &p_specialization_constants);
	RID _qualification_render_pipeline_create_internal(RID, FramebufferFormatID, VertexFormatID, RenderPrimitive, const PipelineRasterizationState &, const PipelineMultisampleState &, const PipelineDepthStencilState &, const PipelineColorBlendState &, BitField<PipelineDynamicStateFlags>, uint32_t, const Vector<PipelineSpecializationConstant> &, GDExtensionDeviceExit::QualificationPhysicalReturn *, RID, GDExtensionDeviceExit::ProductionUseCell *p_output_cell = nullptr);
	RID _native_render_pipeline_create_internal(RID, FramebufferFormatID, VertexFormatID, RenderPrimitive, const PipelineRasterizationState &, const PipelineMultisampleState &, const PipelineDepthStencilState &, const PipelineColorBlendState &, BitField<PipelineDynamicStateFlags>, uint32_t, const Vector<PipelineSpecializationConstant> &, GDExtensionDeviceExit::QualificationPhysicalReturn *, RID, GDExtensionDeviceExit::ProductionUseCell *p_output_cell, NativeImmutableHold *p_material_hold);
	RID _qualification_render_pipeline_create(RID, FramebufferFormatID, GDExtensionDeviceExit::QualificationPhysicalReturn *, RID);

	bool pipeline_cache_enabled = false;
	size_t pipeline_cache_size = 0;
	std::atomic<uint64_t> pipeline_cache_dirty_pipelines{ 0 };
	uint64_t pipeline_cache_saving_dirty_pipelines = 0;
	size_t pipeline_cache_saving_target_size = 0;
	bool pipeline_cache_saving_was_explicit_flush = false;
	bool pipeline_cache_sync_saving = false;
	std::atomic<bool> pipeline_cache_save_in_flight{ false };
	std::atomic<bool> pipeline_cache_async_flush_requested{ false };
#if defined(ANDROID_ENABLED) || defined(APPLE_EMBEDDED_ENABLED)
	bool pipeline_cache_ram_released = false;
	std::atomic<bool> pipeline_cache_ever_released_ram{ false };
#endif
	String pipeline_cache_file_path;
	WorkerThreadPool::TaskID pipeline_cache_save_task = WorkerThreadPool::INVALID_TASK_ID;

	Vector<uint8_t> _load_pipeline_cache();
	bool _dispatch_pipeline_cache_save_async_locked(size_t p_target_size, bool p_explicit_flush);
	static void _save_pipeline_cache(void *p_data);

	struct ComputePipeline {
		GDExtensionDeviceExit::ProductionDisposalUse *production_disposal_uses = nullptr;
		uint32_t native_immutable_holds = 0;
		bool native_immutable_retire_requested = false;
		bool native_external_access = false;
		uint32_t qualification_users = 0;
		GDExtensionDeviceExit::QualificationPhysicalReturn *qualification_return = nullptr;
		RID shader;
		RDD::ShaderID shader_driver_id;
		uint32_t shader_layout_hash = 0;
		Vector<uint32_t> set_formats;
		RDD::PipelineID driver_id;
		uint32_t push_constant_size = 0;
		uint32_t local_group_size[3] = { 0, 0, 0 };
	};

	RID_Owner<ComputePipeline, true> compute_pipeline_owner;

	struct RaytracingPipeline {
		RID layout_defining_shader;
		RDD::ShaderID layout_defining_shader_driver_id;
		uint32_t layout_defining_shader_layout_hash = 0;
		Vector<uint32_t> set_formats;
		RDD::RaytracingPipelineID driver_id;
		uint32_t push_constant_size = 0;
		Buffer sbt_buffer;
		uint32_t raygen_shader_count = 0;
		uint32_t miss_shader_count = 0;
		uint32_t hit_group_count = 0;
	};

	Error _raytracing_pipeline_create_sbt_buffer(RDD::RaytracingPipelineID p_raytracing_pipeline, uint32_t p_raygen_shader_count, uint32_t p_miss_shader_count, Buffer &r_sbt_buffer);

	RID_Owner<RaytracingPipeline, true> raytracing_pipeline_owner;

public:
	RID render_pipeline_create(RID p_shader, FramebufferFormatID p_framebuffer_format, VertexFormatID p_vertex_format, RenderPrimitive p_render_primitive, const PipelineRasterizationState &p_rasterization_state, const PipelineMultisampleState &p_multisample_state, const PipelineDepthStencilState &p_depth_stencil_state, const PipelineColorBlendState &p_blend_state, BitField<PipelineDynamicStateFlags> p_dynamic_state_flags = 0, uint32_t p_for_render_pass = 0, const Vector<PipelineSpecializationConstant> &p_specialization_constants = Vector<PipelineSpecializationConstant>());
	bool render_pipeline_is_valid(RID p_pipeline);

	RID compute_pipeline_create(RID p_shader, const Vector<PipelineSpecializationConstant> &p_specialization_constants = Vector<PipelineSpecializationConstant>());
	Error compute_pipelines_create_batch(VectorView<RID> p_shaders, Vector<RID> &r_pipelines);
	bool compute_pipeline_is_valid(RID p_pipeline);

	struct PipelineShader {
		RID shader;
		Vector<PipelineSpecializationConstant> specialization_constants;

		bool is_valid() const {
			return shader.is_valid();
		}
	};

	struct HitGroup {
		PipelineShader closest_hit_shader;
		PipelineShader any_hit_shader;
		PipelineShader intersection_shader;
	};

	RID raytracing_pipeline_create(Span<PipelineShader> p_raygen_shaders, Span<PipelineShader> p_miss_shaders, Span<HitGroup> p_hit_groups, uint32_t p_max_trace_recursion_depth);
	bool raytracing_pipeline_is_valid(RID p_pipeline);

	void update_pipeline_cache(bool p_closing = false, bool p_force_sync_flush = false);
	Error flush_pipeline_cache_async();
	void flush_and_stall_for_background();
	void wait_pipeline_cache_pending_tasks();
	bool wait_pipeline_cache_pending_tasks_bounded(uint32_t p_timeout_ms);
	bool release_transition_memory(bool p_flush_pipeline_cache = true, bool p_release_pipeline_cache_ram = true, bool p_purge_compiler_heap = true, bool p_trim_cached_shader_ir = false);
	static bool should_skip_post_release_pipeline_cache_save(bool p_ever_released_ram, bool p_ram_released, uint64_t p_dirty_pipelines);
	static bool should_skip_post_release_pipeline_cache_overwrite(bool p_ever_released_ram, uint64_t p_new_blob_bytes, uint64_t p_existing_file_bytes);

	_FORCE_INLINE_ bool is_pipeline_cache_enabled() const { return pipeline_cache_enabled; }

private:
	/****************/
	/**** SCREEN ****/
	/****************/
	HashMap<DisplayServerEnums::WindowID, RDD::SwapChainID> screen_swap_chains;
	HashMap<DisplayServerEnums::WindowID, RDD::FramebufferID> screen_framebuffers;

	uint32_t _get_swap_chain_desired_count() const;

public:
	Error screen_create(DisplayServerEnums::WindowID p_screen = DisplayServerEnums::MAIN_WINDOW_ID);
	Error screen_prepare_for_drawing(DisplayServerEnums::WindowID p_screen = DisplayServerEnums::MAIN_WINDOW_ID);
	int screen_get_width(DisplayServerEnums::WindowID p_screen = DisplayServerEnums::MAIN_WINDOW_ID) const;
	int screen_get_height(DisplayServerEnums::WindowID p_screen = DisplayServerEnums::MAIN_WINDOW_ID) const;
	int screen_get_pre_rotation_degrees(DisplayServerEnums::WindowID p_screen = DisplayServerEnums::MAIN_WINDOW_ID) const;
	FramebufferFormatID screen_get_framebuffer_format(DisplayServerEnums::WindowID p_screen = DisplayServerEnums::MAIN_WINDOW_ID) const;
	struct ScreenOutput {
		DataFormat format = DATA_FORMAT_MAX;
		ColorSpace color_space = COLOR_SPACE_REC709_NONLINEAR_SRGB;
		float paper_white = 100.f;
		float peak = 100.f;
		float headroom = 1.f;
		float linear_unit_nits = 100.f;
		bool extended() const { return color_space == COLOR_SPACE_DISPLAY_P3_LINEAR || color_space == COLOR_SPACE_REC709_LINEAR || color_space == COLOR_SPACE_REC2020_PQ; }
	};
	Error screen_update_output(DisplayServerEnums::WindowID p_screen);
	ScreenOutput screen_get_output(DisplayServerEnums::WindowID p_screen) const;
	ColorSpace screen_get_color_space(DisplayServerEnums::WindowID p_screen = DisplayServerEnums::MAIN_WINDOW_ID) const;
	bool screen_get_hdr_output_supported(DisplayServerEnums::WindowID p_screen = DisplayServerEnums::MAIN_WINDOW_ID) const;
	Error screen_free(DisplayServerEnums::WindowID p_screen = DisplayServerEnums::MAIN_WINDOW_ID);

private:
	/********************************/
	/**** ACCELERATION STRUCTURE ****/
	/********************************/

	struct AccelerationStructure {
		// --- Shared ---
		RDD::AccelerationStructureID driver_id;
		RDD::AccelerationStructureType type = {};
		RDG::ResourceTracker *draw_tracker = nullptr;

		// BLAS/TLAS are weakly linked, as opposed to RD dependencies.
		HashSet<RID> acceleration_structure_dependencies;
		bool invalidated = true;

		// Scratch buffer used during build, owned by the AS.
		RDD::BufferID scratch_buffer;

		// --- Bottom Level ---
		Vector<RDG::ResourceTracker *> draw_trackers;
		HashSet<RID> untracked_buffers;

		// --- Top Level ---
		uint32_t max_instance_count = 0;

		struct InstanceBuffer {
			RDD::BufferID driver_id;
			uint64_t frame_used = 0;
			uint32_t used_size = 0;
			uint8_t *data_ptr = nullptr;
		};

		LocalVector<InstanceBuffer> instance_buffers;
	};

	Error _acceleration_structure_scratch_buffer_create(AccelerationStructure *p_acceleration_structure);
	void _blas_remove_tlas_dependencies(AccelerationStructure *p_blas, RID p_blas_id);
	void _tlas_remove_blas_dependencies(AccelerationStructure *p_tlas, RID p_tlas_id);

	RID_Owner<AccelerationStructure, true> acceleration_structure_owner;

public:
	struct AccelerationStructureGeometry {
		BitField<AccelerationStructureGeometryFlagBits> flags = {};
		RID vertex_buffer;
		uint32_t vertex_offset = 0;
		uint32_t vertex_stride = 0;
		uint32_t vertex_count = 0;
		DataFormat vertex_format = DATA_FORMAT_MAX;
		RID index_buffer;
		uint32_t index_offset = 0;
		uint32_t index_count = 0;
	};

	RID blas_create(Span<AccelerationStructureGeometry> p_geometries, BitField<AccelerationStructureFlagBits> p_flags);
	bool blas_format_supported(DataFormat p_format) const { return driver->blas_format_supported(p_format); }
	bool acceleration_structure_is_valid(RID p_id) const { return acceleration_structure_owner.owns(p_id); }
	RID tlas_create(uint32_t p_max_instance_count, BitField<AccelerationStructureFlagBits> p_flags);

	typedef int64_t HitShaderBindingTableRange;

	struct AccelerationStructureInstance {
		Transform3D transform;
		uint32_t id = 0;
		uint8_t mask = 0xFF;
		HitShaderBindingTableRange hit_sbt_range = 0;
		BitField<AccelerationStructureInstanceFlagBits> flags = {};
		RID blas;
	};

	Error blas_build(RID p_blas);
	Error tlas_build(RID p_tlas, Span<AccelerationStructureInstance> p_instances);

private:
	/**********************************/
	/**** HIT SHADER BINDING TABLE ****/
	/**********************************/

	struct HitShaderBindingTable : Buffer {
		RID raytracing_pipeline_id;
		RDD::RaytracingPipelineID raytracing_pipeline;
		uint32_t index_offset = 0;
		uint32_t raytracing_pipeline_hit_group_count = 0; // Used for validation.

		Vector<uint32_t> hit_group_indices;
		uint32_t used_hit_group_count = 0;

		uint32_t first_dirty_index = UINT32_MAX;
		uint32_t last_dirty_index = 0;

		typedef RBMap<uint32_t, RBSet<uint32_t>> FreeList;
		typedef RBMap<uint32_t, uint32_t> ReverseFreeList;

		FreeList free_list;
		ReverseFreeList reverse_free_list;
	};

	RID_Owner<HitShaderBindingTable, true> hit_sbt_owner;

	RDD::BufferID _hit_sbt_buffer_create(uint32_t p_buffer_size);
	Error _hit_sbt_buffer_update(HitShaderBindingTable *p_hit_sbt, RID p_hit_sbt_id, RDD::ShaderBindingTable &r_sbt);
	void _hit_sbt_add_dirty_range(HitShaderBindingTable *p_hit_sbt, uint32_t p_offset, uint32_t p_count);

public:
	RID hit_sbt_create(RID p_raytracing_pipeline, uint32_t p_initial_hit_group_capacity);
	Error hit_sbt_set_pipeline(RID p_hit_sbt, RID p_raytracing_pipeline);

	HitShaderBindingTableRange hit_sbt_range_alloc(RID p_hit_sbt, uint32_t p_hit_group_count);
	Error hit_sbt_range_free(RID p_hit_sbt, HitShaderBindingTableRange p_range);
	Error hit_sbt_range_update(RID p_hit_sbt, HitShaderBindingTableRange p_range, uint32_t p_hit_group_offset, Span<uint32_t> p_hit_group_indices);

	/*************************/
	/**** DRAW LISTS (II) ****/
	/*************************/

private:
	// Draw list contains both the command buffer
	// used for drawing as well as a LOT of
	// information used for validation. This
	// validation is cheap so most of it can
	// also run in release builds.

	struct DrawList {
		// Original graph begin identity, not source or execution authority.
		RDG::RecordHandle begin_handle;
		Rect2i render_area;
		Rect2i viewport;
		bool active = false;

		struct SetState {
			uint32_t pipeline_expected_format = 0;
			uint32_t uniform_set_format = 0;
			RDD::UniformSetID uniform_set_driver_id;
			RID uniform_set;
			UniformSet *uniform_set_ptr = nullptr;
			bool bound = false;
			bool has_dynamic_buffers = false;
		};

		struct State {
			SetState sets[MAX_UNIFORM_SETS];
			uint32_t set_count = 0;
			uint32_t expected_sets_mask = 0;
			uint32_t bound_sets_mask = 0;
			RID pipeline;
			RID pipeline_shader;
			RDD::ShaderID pipeline_shader_driver_id;
			uint32_t pipeline_shader_layout_hash = 0;
			uint32_t pipeline_push_constant_size = 0;
			bool checked_push_constant_supplied = false;
			RID vertex_array;
			RID index_array;
			uint32_t draw_count = 0;
		} state;

#ifdef DEBUG_ENABLED
		struct Validation {
			// Actual render pass values.
			uint32_t dynamic_state = 0;
			VertexFormatID vertex_format = INVALID_ID;
			uint32_t vertex_array_size = 0;
			uint32_t vertex_max_instances_allowed = 0xFFFFFFFF;
			bool index_buffer_uses_restart_indices = false;
			uint32_t index_array_count = 0;
			uint32_t index_array_max_index = 0;
			Vector<uint32_t> set_formats;
			Vector<bool> set_bound;
			Vector<RID> set_rids;
			// Last pipeline set values.
			bool pipeline_active = false;
			uint32_t pipeline_dynamic_state = 0;
			VertexFormatID pipeline_vertex_format = INVALID_ID;
			RID pipeline_shader;
			bool pipeline_uses_restart_indices = false;
			uint32_t pipeline_primitive_divisor = 0;
			uint32_t pipeline_primitive_minimum = 0;
			uint32_t pipeline_push_constant_size = 0;
			bool pipeline_push_constant_supplied = false;
		} validation;
#else
		struct Validation {
			uint32_t vertex_array_size = 0;
			uint32_t index_array_count = 0;
		} validation;
#endif
	};

	DrawList draw_list;
	uint64_t draw_list_usage_epoch = 0;
	uint32_t draw_list_subpass_count = 0;
	FramebufferFormatID draw_list_framebuffer_format = INVALID_ID;
	uint32_t draw_list_current_subpass = 0;

	LocalVector<RID> draw_list_bound_textures;

	void _draw_list_start(const Rect2i &p_viewport);
	void _draw_list_end(Rect2i *r_last_viewport = nullptr);

public:
	enum DrawFlags {
		DRAW_DEFAULT_ALL = 0,
		DRAW_CLEAR_COLOR_0 = (1 << 0),
		DRAW_CLEAR_COLOR_1 = (1 << 1),
		DRAW_CLEAR_COLOR_2 = (1 << 2),
		DRAW_CLEAR_COLOR_3 = (1 << 3),
		DRAW_CLEAR_COLOR_4 = (1 << 4),
		DRAW_CLEAR_COLOR_5 = (1 << 5),
		DRAW_CLEAR_COLOR_6 = (1 << 6),
		DRAW_CLEAR_COLOR_7 = (1 << 7),
		DRAW_CLEAR_COLOR_MASK = 0xFF,
		DRAW_CLEAR_COLOR_ALL = DRAW_CLEAR_COLOR_MASK,
		DRAW_IGNORE_COLOR_0 = (1 << 8),
		DRAW_IGNORE_COLOR_1 = (1 << 9),
		DRAW_IGNORE_COLOR_2 = (1 << 10),
		DRAW_IGNORE_COLOR_3 = (1 << 11),
		DRAW_IGNORE_COLOR_4 = (1 << 12),
		DRAW_IGNORE_COLOR_5 = (1 << 13),
		DRAW_IGNORE_COLOR_6 = (1 << 14),
		DRAW_IGNORE_COLOR_7 = (1 << 15),
		DRAW_IGNORE_COLOR_MASK = 0xFF00,
		DRAW_IGNORE_COLOR_ALL = DRAW_IGNORE_COLOR_MASK,
		DRAW_CLEAR_DEPTH = (1 << 16),
		DRAW_IGNORE_DEPTH = (1 << 17),
		DRAW_CLEAR_STENCIL = (1 << 18),
		DRAW_IGNORE_STENCIL = (1 << 19),
		DRAW_CLEAR_ALL = DRAW_CLEAR_COLOR_ALL | DRAW_CLEAR_DEPTH | DRAW_CLEAR_STENCIL,
		DRAW_IGNORE_ALL = DRAW_IGNORE_COLOR_ALL | DRAW_IGNORE_DEPTH | DRAW_IGNORE_STENCIL
	};

	/**
	 * @param p_clear_color Must use linear encoding when HDR 2D is active.
	 */
	DrawListID draw_list_begin_for_screen(DisplayServerEnums::WindowID p_screen = 0, const Color &p_clear_color = Color());
	DrawListID draw_list_begin_for_screen_discard(DisplayServerEnums::WindowID p_screen = 0);
	/**
	 * @param p_clear_color_values Color values must use linear encoding when HDR 2D is active.
	 */
	DrawListID draw_list_begin(RID p_framebuffer, BitField<DrawFlags> p_draw_flags = DRAW_DEFAULT_ALL, VectorView<Color> p_clear_color_values = VectorView<Color>(), float p_clear_depth_value = 1.0f, uint32_t p_clear_stencil_value = 0, const Rect2 &p_region = Rect2(), uint32_t p_breadcrumb = 0);
	DrawListID _draw_list_begin_bind(RID p_framebuffer, BitField<DrawFlags> p_draw_flags = DRAW_DEFAULT_ALL, const Vector<Color> &p_clear_color_values = Vector<Color>(), float p_clear_depth_value = 1.0f, uint32_t p_clear_stencil_value = 0, const Rect2 &p_region = Rect2(), uint32_t p_breadcrumb = 0);

	void draw_list_set_blend_constants(DrawListID p_list, const Color &p_color);
	void draw_list_bind_render_pipeline(DrawListID p_list, RID p_render_pipeline);
	void draw_list_bind_uniform_set(DrawListID p_list, RID p_uniform_set, uint32_t p_index);
	void draw_list_bind_vertex_array(DrawListID p_list, RID p_vertex_array);
	void draw_list_bind_vertex_buffers_format(DrawListID p_list, VertexFormatID p_vertex_format, uint32_t p_vertex_count, const Span<RID> &p_vertex_buffers, const Span<uint64_t> &p_offsets = Vector<uint64_t>());
	void draw_list_bind_index_array(DrawListID p_list, RID p_index_array);
	void draw_list_set_line_width(DrawListID p_list, float p_width);
	void draw_list_set_push_constant(DrawListID p_list, const void *p_data, uint32_t p_data_size);

	void draw_list_draw(DrawListID p_list, bool p_use_indices, uint32_t p_instances = 1, uint32_t p_procedural_vertices = 0);
	void draw_list_draw_indirect(DrawListID p_list, bool p_use_indices, RID p_buffer, uint32_t p_offset = 0, uint32_t p_draw_count = 1, uint32_t p_stride = 0);

	void draw_list_set_viewport(DrawListID p_list, const Rect2 &p_rect);
	void draw_list_enable_scissor(DrawListID p_list, const Rect2 &p_rect);
	void draw_list_disable_scissor(DrawListID p_list);
	void draw_list_clear_depth_rects(DrawListID p_list, float p_depth_value, VectorView<Rect2i> p_rects);

	uint32_t draw_list_get_current_pass();
	DrawListID draw_list_switch_to_next_pass();

	void draw_list_end();

private:
	/**************************/
	/**** RAYTRACING LISTS ****/
	/**************************/

	struct RaytracingList {
		bool active = false;
		struct SetState {
			uint32_t pipeline_expected_format = 0;
			uint32_t uniform_set_format = 0;
			RDD::UniformSetID uniform_set_driver_id;
			RID uniform_set;
			bool bound = false;
		};

		struct State {
			SetState sets[MAX_UNIFORM_SETS];
			uint32_t set_count = 0;
			RID pipeline;
			RDD::RaytracingPipelineID pipeline_driver_id;
			RID layout_defining_shader;
			RDD::ShaderID layout_defining_shader_driver_id;
			uint32_t layout_defining_shader_layout_hash = 0;
			uint8_t push_constant_data[MAX_PUSH_CONSTANT_SIZE] = {};
			uint32_t push_constant_size = 0;
			RDD::BufferID sbt_buffer;
			uint32_t raygen_shader_count = 0;
			uint32_t miss_shader_count = 0;
			uint32_t trace_count = 0;
		} state;

#ifdef DEBUG_ENABLED
		struct Validation {
			bool active = true; // Means command buffer was not closed, so you can keep adding things.
			Vector<uint32_t> set_formats;
			Vector<bool> set_bound;
			Vector<RID> set_rids;
			// Last pipeline set values.
			bool pipeline_active = false;
			RID pipeline_shader;
			uint32_t invalid_set_from = 0;
			uint32_t pipeline_push_constant_size = 0;
			bool pipeline_push_constant_supplied = false;
		} validation;
#endif
	};

	RaytracingList raytracing_list;
	RaytracingList::State raytracing_list_barrier_state;

public:
	RaytracingListID raytracing_list_begin();
	void raytracing_list_bind_raytracing_pipeline(RaytracingListID p_list, RID p_raytracing_pipeline);
	void raytracing_list_bind_uniform_set(RaytracingListID p_list, RID p_uniform_set, uint32_t p_index);
	void raytracing_list_set_push_constant(RaytracingListID p_list, const void *p_data, uint32_t p_data_size);
	void raytracing_list_trace_rays(RaytracingListID p_list, uint32_t p_raygen_shader_index, RID p_hit_sbt, uint32_t p_width, uint32_t p_height, uint32_t p_depth);
	void raytracing_list_end();

private:
	/***********************/
	/**** COMPUTE LISTS ****/
	/***********************/

	struct ComputeList {
		bool active = false;
		struct SetState {
			uint32_t pipeline_expected_format = 0;
			uint32_t uniform_set_format = 0;
			RDD::UniformSetID uniform_set_driver_id;
			RID uniform_set;
			UniformSet *uniform_set_ptr = nullptr;
			bool bound = false;
			bool has_dynamic_buffers = false;
		};

		struct State {
			SetState sets[MAX_UNIFORM_SETS];
			uint32_t set_count = 0;
			uint32_t expected_sets_mask = 0;
			uint32_t bound_sets_mask = 0;
			RID pipeline;
			RID pipeline_shader;
			RDD::ShaderID pipeline_shader_driver_id;
			uint32_t pipeline_shader_layout_hash = 0;
			uint32_t pipeline_push_constant_size = 0;
			uint32_t local_group_size[3] = { 0, 0, 0 };
			uint8_t push_constant_data[MAX_PUSH_CONSTANT_SIZE] = {};
			uint32_t push_constant_size = 0;
			uint32_t dispatch_count = 0;
		} state;

#ifdef DEBUG_ENABLED
		struct Validation {
			Vector<uint32_t> set_formats;
			Vector<bool> set_bound;
			Vector<RID> set_rids;
			// Last pipeline set values.
			bool pipeline_active = false;
			RID pipeline_shader;
			uint32_t invalid_set_from = 0;
			uint32_t pipeline_push_constant_size = 0;
			bool pipeline_push_constant_supplied = false;
		} validation;
#endif
	};

	ComputeList compute_list;
	ComputeList::State compute_list_barrier_state;
	uint64_t compute_list_usage_epoch = 0;
	bool compute_list_barrier_pipeline_pending = false;
	bool compute_list_barrier_pc_pending = false;
	void _compute_list_flush_barrier_restore(ComputeListID p_list, bool p_flush_pc);

public:
	bool is_recording_list() const { return draw_list.active || compute_list.active || raytracing_list.active; }

	ComputeListID compute_list_begin();
	void compute_list_bind_compute_pipeline(ComputeListID p_list, RID p_compute_pipeline);
	void compute_list_bind_uniform_set(ComputeListID p_list, RID p_uniform_set, uint32_t p_index);
	void compute_list_set_push_constant(ComputeListID p_list, const void *p_data, uint32_t p_data_size);
	struct ParticlesExternalGuardFusedBatchItem {
		RID output_meta;
		RID source_count;
		RID source_gates[4];
		RID proof;
		RID scratch;
		RID status;
		RID commands;
		uint32_t capacity = 0;
		uint32_t sequence_low = 0;
		uint32_t sequence_high = 0;
		uint32_t surface_count = 0;
		uint32_t flags = 0;
	};

	struct FastRefreshUploadCopy {
		RID dst_buffer;
		uint32_t dst_offset = 0;
		uint32_t byte_size = 0;
		const uint8_t *src_data = nullptr;
	};
	struct FastRefreshDispatchItem {
		RID pipeline;
		RID uniform_sets[2];
		RID indirect_args;
		uint32_t pass_index = 0;
		uint32_t set_mask = 0;
		uint32_t indirect_byte_offset = 0;
		uint32_t groups_x = 0;
		uint32_t groups_y = 0;
		uint32_t groups_z = 0;
		uint32_t push_bytes = 0;
		uint8_t push_data[16] = {};
	};
	Error buffer_update_batch_fast_refresh(VectorView<FastRefreshUploadCopy> p_copies);
	Error compute_list_dispatch_fast_refresh_batch(ComputeListID p_list, VectorView<FastRefreshDispatchItem> p_dispatches, uint32_t &r_emitted_dispatches);

	bool supports_particles_external_guard_fused_batch() const;
	bool compute_list_dispatch_particles_external_guard_fused_batch(ComputeListID p_list, VectorView<ParticlesExternalGuardFusedBatchItem> p_items);
	void compute_list_dispatch(ComputeListID p_list, uint32_t p_x_groups, uint32_t p_y_groups, uint32_t p_z_groups);
	void compute_list_dispatch_threads(ComputeListID p_list, uint32_t p_x_threads, uint32_t p_y_threads, uint32_t p_z_threads);
	void compute_list_dispatch_indirect(ComputeListID p_list, RID p_buffer, uint32_t p_offset);
	void compute_list_add_barrier(ComputeListID p_list);
	void compute_list_add_intra_pass_barrier(ComputeListID p_list, bool p_compute_only = false);
	void _compute_list_add_intra_pass_barrier(ComputeListID p_list, bool p_compute_only = false);

	void compute_list_end();

private:
	/*************************/
	/**** TRANSFER WORKER ****/
	/*************************/

	struct TransferWorker;
	Error _production_join_transfer_worker(TransferWorker *, bool);
	Error _production_retain_frame_sources(uint32_t);
	struct TransferWorker {
		uint32_t index = 0;
		RDD::BufferID staging_buffer;
		uint32_t max_transfer_size = 0;
		uint32_t staging_buffer_size_in_use = 0;
		uint32_t staging_buffer_size_allocated = 0;
		RDD::CommandBufferID command_buffer;
		RDD::CommandPoolID command_pool;
		RDD::FenceID command_fence;
		LocalVector<RDD::TextureBarrier> texture_barriers;
		bool recording = false;
		bool submitted = false;
		bool qualification_observer_pending = false;
		// Immutable current batch after a qualification dependency reserves it.
		// Cleared only after exact source join/retain; not a frame-wide exclusion.
		bool qualification_batch_sealed = false;
		struct HeightWatcher {
			Ref<NativeHeightRange> range;
			uint32_t dependency = 0;
		};
		HeightWatcher height_watchers[NATIVE_HEIGHT_RANGE_CAPACITY];
		uint32_t height_watcher_count = 0;
		bool height_observer_pending = false;
		bool production_observer_pending = false;
		bool submission_pending = false;
		bool poisoned = false;
		RDD::QueueCallReport last_submission;
		RDD::FencePollResult last_completion;
		Error completion_error = OK;
		uint64_t submission_serial = 0;
		BinaryMutex thread_mutex;
		uint64_t operations_processed = 0;
		uint64_t operations_submitted = 0;
		uint64_t operations_counter = 0;
		uint32_t idle_frames = 0;
		BinaryMutex operations_mutex;
	};

	TightLocalVector<TransferWorker *> transfer_worker_pool;
	uint32_t transfer_worker_pool_size = 0;
	uint32_t transfer_worker_pool_max_size = 1;
	TightLocalVector<uint64_t> transfer_worker_operation_used_by_draw;
	LocalVector<uint32_t> transfer_worker_pool_available_list;
	LocalVector<RDD::TextureBarrier> transfer_worker_pool_texture_barriers;
	BinaryMutex transfer_worker_pool_mutex;
	BinaryMutex transfer_worker_pool_texture_barriers_mutex;
	ConditionVariable transfer_worker_pool_condition;
	std::atomic<uint32_t> pending_material_transfer_uploads{ 0 };

	_FORCE_INLINE_ void _set_buffer_transfer_worker_index(Buffer *p_buffer, int32_t p_index) {
		if (p_buffer->transfer_worker_index < 0 && p_index >= 0) {
			pending_material_transfer_uploads.fetch_add(1u, std::memory_order_acq_rel);
		} else if (p_buffer->transfer_worker_index >= 0 && p_index < 0) {
			pending_material_transfer_uploads.fetch_sub(1u, std::memory_order_acq_rel);
		}
		p_buffer->transfer_worker_index = p_index;
	}
	_FORCE_INLINE_ void _set_texture_transfer_worker_index(Texture *p_texture, int32_t p_index) {
		if (p_texture->transfer_worker_index < 0 && p_index >= 0) {
			pending_material_transfer_uploads.fetch_add(1u, std::memory_order_acq_rel);
		} else if (p_texture->transfer_worker_index >= 0 && p_index < 0) {
			pending_material_transfer_uploads.fetch_sub(1u, std::memory_order_acq_rel);
		}
		p_texture->transfer_worker_index = p_index;
	}

	Error _native_height_join_worker(TransferWorker *p_worker, uint64_t p_first, uint64_t p_last, const RDD::QueueCallReport &p_report);
	TransferWorker *_acquire_transfer_worker(uint32_t p_transfer_size, uint32_t p_required_align, uint32_t &r_staging_offset);
	void _release_transfer_worker(TransferWorker *p_transfer_worker);
	void _end_transfer_worker(TransferWorker *p_transfer_worker);
	void _submit_transfer_worker(TransferWorker *p_transfer_worker, VectorView<RDD::SemaphoreID> p_signal_semaphores = VectorView<RDD::SemaphoreID>(), bool p_operations_locked = false);
	bool _wait_for_transfer_worker(TransferWorker *p_transfer_worker, bool p_blocking = false);
	void _flush_barriers_for_transfer_worker(TransferWorker *p_transfer_worker, bool p_barriers_locked = false);
	Error _check_transfer_worker_operation(uint32_t p_transfer_worker_index, uint64_t p_transfer_worker_operation, bool *r_processed = nullptr);
	Error _check_transfer_worker_buffer(Buffer *p_buffer);
	bool _transfer_worker_operation_completed_locked(uint32_t p_index, uint64_t p_operation);
	void _settle_completed_mesh_buffer_upload_locked(RID p_buffer);

public:
	// Lock-free check for whether any live buffer/texture still has an unsettled
	// TransferWorker upload so steady-state pre-draw skips per-element settling.
	_FORCE_INLINE_ bool has_pending_material_transfer_uploads() const {
		return pending_material_transfer_uploads.load(std::memory_order_acquire) > 0;
	}
	// Settle or mark pending TransferWorker uploads referenced by an external
	// particle material uniform set so _submit_transfer_workers submits them and
	// clears transfer_worker_index before native_immutable_hold_acquire runs.
	bool settle_material_transfer_worker_uploads(RID p_uniform_set);

private:
	Error _check_transfer_worker_texture(Texture *p_texture);
	Error _check_transfer_worker_vertex_array(VertexArray *p_vertex_array);
	Error _check_transfer_worker_index_array(IndexArray *p_index_array);
	Error _submit_transfer_workers(RDD::CommandBufferID p_draw_command_buffer = RDD::CommandBufferID(), bool p_nonblocking = false);
	void _submit_transfer_barriers(RDD::CommandBufferID p_draw_command_buffer);
	bool _wait_for_transfer_workers();
	void _free_transfer_workers();

	/***********************/
	/**** COMMAND GRAPH ****/
	/***********************/

	bool _texture_make_mutable(Texture *p_texture, RID p_texture_id);
	struct NativeImmutableFreeFrame {
		NativeImmutableFreeFrame *previous = nullptr;
		LocalVector<RID> returned;
	};
	NativeImmutableFreeFrame *native_immutable_free_frame = nullptr;
	uint32_t native_immutable_hold_count = 0;
	std::atomic<uint32_t> native_immutable_hold_count_atomic{ 0 };
	std::atomic<uint32_t> native_immutable_retiring_count_atomic{ 0 };
	bool native_immutable_device_escaped = false;
	Buffer *_native_immutable_buffer(RID p_rid);
	void _native_immutable_retire_dependents(RID p_rid);
	uint32_t *_native_immutable_counter(RID p_rid, bool **r_retiring = nullptr, bool **r_escaped = nullptr);
	bool _native_immutable_uniform_set_writes(const UniformSet &p_set) const;
	bool _buffer_make_mutable(Buffer *p_buffer, RID p_buffer_id);
#if defined(TESTS_ENABLED) && defined(MODULE_SKINNED_MESH_CAPTURE_TESTS_ENABLED)
	void _capture_test_record_writable_uses(const Vector<RDG::ResourceTracker *> &p_trackers, const Vector<RDG::ResourceUsage> &p_usages, uint32_t p_operation);
	void _capture_test_record_writable_set(RID p_set, uint32_t p_operation);
	void _capture_test_record_buffer_usage(uint64_t p_driver, RDG::ResourceUsage p_usage, uint32_t p_operation);
#endif
	bool _vertex_array_make_mutable(VertexArray *p_vertex_array, RID p_resource_id, RDG::ResourceTracker *p_resource_tracker);
	bool _index_array_make_mutable(IndexArray *p_index_array, RDG::ResourceTracker *p_resource_tracker);
	bool _uniform_set_make_mutable(UniformSet *p_uniform_set, RID p_resource_id, RDG::ResourceTracker *p_resource_tracker);
	bool _acceleration_structure_make_mutable(AccelerationStructure *p_acceleration_structure, RID p_resource_id, RDG::ResourceTracker *p_resource_tracker);
	bool _dependency_make_mutable(RID p_id, RID p_resource_id, RDG::ResourceTracker *p_resource_tracker);
	bool _dependencies_make_mutable_recursive(RID p_id, RDG::ResourceTracker *p_resource_tracker);
	bool _dependencies_make_mutable(RID p_id, RDG::ResourceTracker *p_resource_tracker);

	RenderingDeviceGraph draw_graph;

	/**************************/
	/**** QUEUE MANAGEMENT ****/
	/**************************/

	RDD::CommandQueueFamilyID main_queue_family;
	RDD::CommandQueueFamilyID transfer_queue_family;
	RDD::CommandQueueFamilyID present_queue_family;
	RDD::CommandQueueID main_queue;
	RDD::CommandQueueID transfer_queue;
	RDD::CommandQueueID present_queue;

	/**************************/
	/**** FRAME MANAGEMENT ****/
	/**************************/

	// This is the frame structure. There are normally
	// 3 of these (used for triple buffering), or 2
	// (double buffering). They are cycled constantly.
	//
	// It contains two command buffers, one that is
	// used internally for setting up (creating stuff)
	// and another used mostly for drawing.
	//
	// They also contains a list of things that need
	// to be disposed of when deleted, which can't
	// happen immediately due to the asynchronous
	// nature of the GPU. They will get deleted
	// when the frame is cycled.

	struct AliasingPool {
		RDD::AliasingPoolID driver_id;
		uint64_t size = 0;
	};
	RID_Owner<AliasingPool> aliasing_pool_owner;

	struct Frame {
		uint64_t qualification_epoch = 0;
		LocalVector<Ref<NativeHeightRange>> native_height_ranges;
		// Cursor over the original owner queues. Counts seal this drain's cutoff;
		// callback/reentrant additions remain in the queues for the next safe epoch.
		struct DisposalCursor {
			bool active = false;
			uint32_t remaining[10] = {};
			uint32_t kind = 0;
			uint32_t phase = 0;
			uint32_t item = 0;
			uint64_t allocation_size = 0;
		} disposal;
		struct MaintenanceWait {
			uint32_t phase = 0;
			uint32_t report = 0;
			uint32_t call = 0;
			bool ready = false;
			bool fence_returned = false;
			uint32_t request = 0;
			uint32_t region = 0;
			uint64_t offset = 0;
			bool request_started = false;
			uint8_t *mapped = nullptr;
		} maintenance_wait;

		// List in usage order, from last to free to first to free.
		List<Buffer> buffers_to_dispose_of;
		List<Texture> textures_to_dispose_of;
		List<AliasingPool> aliasing_pools_to_dispose_of;
		List<Framebuffer> framebuffers_to_dispose_of;
		List<Sampler> samplers_to_dispose_of;
		List<Shader> shaders_to_dispose_of;
		List<UniformSet> uniform_sets_to_dispose_of;
		List<RenderPipeline> render_pipelines_to_dispose_of;
		List<ComputePipeline> compute_pipelines_to_dispose_of;
		List<AccelerationStructure> acceleration_structures_to_dispose_of;
		List<RaytracingPipeline> raytracing_pipelines_to_dispose_of;

		// Pending asynchronous data transfer for buffers.
		LocalVector<RDD::BufferID> download_buffer_staging_buffers;
		LocalVector<RDD::BufferCopyRegion> download_buffer_copy_regions;
		LocalVector<RDG::RecordHandle> download_buffer_copy_handles;
		LocalVector<BufferGetDataRequest> download_buffer_get_data_requests;
		// Native SETs consumed by lists submitted in this frame. Request-owned
		// retirement uses this authenticated list to avoid waiting on unrelated
		// frame slots.
		struct NativeUniformSetUse {
			RDD::UniformSetID driver_id;
			const void *physical_cell = nullptr;
			uint64_t rid = 0;
			uint64_t qualification_serial = 0;
			const GDExtensionDeviceExit::ProductionRequest *owner = nullptr;
			uint64_t owner_serial = 0;
			uint64_t frame_epoch = 0;
		};
		LocalVector<NativeUniformSetUse> native_uniform_set_uses;
		bool native_uniform_set_use_tracking_overflow = false;

		// Pending asynchronous data transfer for textures.
		LocalVector<RDD::BufferID> download_texture_staging_buffers;
		LocalVector<RDD::BufferTextureCopyRegion> download_buffer_texture_copy_regions;
		LocalVector<uint32_t> download_texture_mipmap_offsets;
		LocalVector<TextureGetDataRequest> download_texture_get_data_requests;

		// The command pool used by the command buffer.
		RDD::CommandPoolID command_pool;

		// The command buffer used by the main thread when recording the frame.
		RDD::CommandBufferID command_buffer;

		// Signaled by the command buffer submission. Present must wait on this semaphore.
		RDD::SemaphoreID semaphore;

		// Signaled by the command buffer submission. Must wait on this fence before beginning command recording for the frame.
		RDD::FenceID fence;
		bool fence_signaled = false;
		bool primary_command_buffer_begun = true;
		bool qualification_graph_closed = false, qualification_segment_closed = false, qualification_issue_busy = false;
		uint32_t qualification_issue_slot = 0;
		LocalVector<RenderingDeviceDriver::QueueCallReport> chain_reports;
		// Owns source observer references transferred by the original hidden queue.
		LocalVector<RDD::QueueCallReport> qualification_hidden_reports;
		LocalVector<GDExtensionDeviceExit::QualificationTicket *> qualification_tickets;
		RDD::QueueCallReport present_report;
		bool present_attempted = false;
		bool chain_prefix_poisoned = false;

		// Semaphores the frame must wait on before executing the command buffer.
		LocalVector<RDD::SemaphoreID> semaphores_to_wait_on;

		// Swap chains prepared for drawing during the frame that must be presented.
		LocalVector<RDD::SwapChainID> swap_chains_to_present;

		// Semaphores the transfer workers can use to wait before rendering the frame.
		// This must have the same size of the transfer worker pool.
		TightLocalVector<RDD::SemaphoreID> transfer_worker_semaphores;

		// Extra command buffer pool used for driver workarounds or to reduce GPU bubbles by
		// splitting the final render pass to the swapchain into its own cmd buffer.
		RDG::CommandBufferPool command_buffer_pool;

		struct Timestamp {
			String description;
			uint64_t value = 0;
		};

		RDD::QueryPoolID timestamp_pool;

		TightLocalVector<String> timestamp_names;
		TightLocalVector<uint64_t> timestamp_cpu_values;
		uint32_t timestamp_count = 0;
		TightLocalVector<String> timestamp_result_names;
		TightLocalVector<uint64_t> timestamp_cpu_result_values;
		TightLocalVector<uint64_t> timestamp_result_values;
		uint32_t timestamp_result_count = 0;
#ifdef ANDROID_ENABLED
		RDD::QueryPoolID adpf_timestamp_pool;
		bool adpf_timestamp_begun = false;
		bool adpf_timestamp_written = false;
#endif
		uint64_t index = 0;
	};

	void _insert_recorded_timestamp(const String &p_name);
	uint32_t max_timestamp_query_elements = 0;
	void _capture_timestamp(const String &p_name, bool p_draw_boundary);
#ifdef ANDROID_ENABLED
	std::atomic<uint64_t> last_frame_gpu_duration_ns{ 0 };
#endif

	int frame = 0;
	TightLocalVector<Frame> frames;
	uint64_t frames_drawn = 0;
	bool has_presented_frame = false;
	uint32_t idle_sync_ticks_without_draw = 0;
	bool _is_live_presenting_loop_active() const {
		return has_presented_frame && idle_sync_ticks_without_draw < 2u && !screen_swap_chains.is_empty();
	}
	std::atomic<Error> frame_wait_error = OK;
	std::atomic<int64_t> frame_wait_native_code = 0;
	std::atomic<bool> frame_wait_native_code_valid = false;
	std::atomic<Error> frame_issue_error = OK;
	int failed_wait_frame = -1;
	std::atomic<bool> frame_wait_draining = false;
	bool ensuring_production_maintenance = false;
	Error _recording_fatal_error() const {
		const Error issue_error = frame_issue_error.load();
		if (issue_error != OK) {
			return issue_error;
		}
		return frame_wait_error.load();
	}
	Error _recording_error() const {
		const Error issue_error = frame_issue_error.load();
		if (issue_error != OK) {
			return issue_error;
		}
		const Error wait_error = frame_wait_error.load();
		if (wait_error != OK) {
			return wait_error;
		}
		// Off-thread resource creation (can_create_resources_async()) never records into
		// the render thread's draw_graph or readback callbacks, and must not block on
		// (or unsafely read) render-thread-only transient frame-wait/disposal state.
		if (Thread::get_caller_id() != render_thread_id) {
			return OK;
		}
		if (!frames.is_empty() && uint32_t(frame) < frames.size() && frames[frame].qualification_graph_closed) {
			return ERR_BUSY; // A source retry cannot reopen the already closed graph.
		}
		return (frame_wait_draining.load() || qualification_frame_advance_pending.load() || native_disposal_active.load()) ? ERR_BUSY : OK;
	}
	String _recording_suspended_message(Error p_error) const {
		if (_recording_fatal_error() != OK || frame_wait_native_code_valid.load()) {
			return "Recording is suspended after a frame fence wait failure.";
		}
		const bool graph_closed = !frames.is_empty() && uint32_t(frame) < frames.size() && frames[frame].qualification_graph_closed;
		return vformat("Recording is transiently busy (error=%d graph_closed=%d draining=%d advance_pending=%d disposal_active=%d).",
				int(p_error), int(graph_closed), int(frame_wait_draining.load()),
				int(qualification_frame_advance_pending.load()), int(native_disposal_active.load()));
	}
	Error _prepare_synchronous_readback();
	Error _ensure_recording_ready();

	// Whenever logic/physics request a graphics operation (not just deleting a resource) that requires
	// us to flush all graphics commands, we must set frames_pending_resources_for_processing = frames.size().
	// This is important for when the user requested for the logic loop to still be updated while
	// graphics should not (e.g. headless Multiplayer servers, minimized windows that need to still
	// process something on the background).
	uint32_t frames_pending_resources_for_processing = 0u;

public:
	bool has_pending_resources_for_processing() const { return frames_pending_resources_for_processing != 0u || draw_graph.qualification_command_count() != 0u; }

private:
	void _free_pending_resources(int p_frame);
	Error _fail_frame_issue(Error p_error);
	void _seal_buffer_readback_records();
	void _observe_buffer_readback_issue(uint32_t p_slot, RDD::CommandBufferID p_command_buffer, Error p_error, const RDD::QueueCallReport &p_report);
	void _track_native_disposal_uniform_set_use(RID p_uniform_set);

	uint64_t texture_memory = 0;
	uint64_t buffer_memory = 0;

protected:
	bool execute_chained_cmds(bool p_present_swap_chain,
			RenderingDeviceDriver::FenceID p_draw_fence,
			RenderingDeviceDriver::SemaphoreID p_dst_draw_semaphore_to_signal);

public:
	void _free_internal(RID p_id, const MutexLock<Mutex> &p_lock);
	Error _begin_frame(bool p_presented = false, bool p_nonblocking = false);
	Error _end_frame(bool p_nonblocking = false);
	Error _execute_frame(bool p_present);
	Error _stall_for_frame(uint32_t p_frame, bool p_nonblocking = false);
	Error _stall_for_previous_frames();
	Error _flush_and_stall_for_all_frames(bool p_begin_frame = true);
	void pump_qualification_frame_if_idle();
	void poll_wave_completions_nonblocking();
	void poll_completed_production_frames_nonblocking();
	uint32_t poll_completed_split_compute_readbacks(uint32_t p_frame);
	void pump_production_compute_frame_rt(uint64_t p_wait_budget_usec);

	template <typename T>
	void _free_rids(T &p_owner, const char *p_type);

#ifdef DEV_ENABLED
	HashMap<RID, String> resource_names;
#endif

public:
	Error initialize(RenderingContextDriver *p_context, DisplayServerEnums::WindowID p_main_window = DisplayServerEnums::INVALID_WINDOW_ID);
	void finalize();

	void _set_max_fps(int p_max_fps);

	void free_rid(RID p_rid);
#ifndef DISABLE_DEPRECATED
	[[deprecated("Use `free_rid()` instead.")]] void free(RID p_rid) {
		free_rid(p_rid);
	}
#endif // DISABLE_DEPRECATED

	/****************/
	/**** Timing ****/
	/****************/

	void capture_timestamp(const String &p_name);
	// Renderer-only single-view sample. Does not interrupt the active render pass.
	void capture_draw_timestamp(const String &p_name);
	uint32_t get_captured_timestamps_count() const;
	uint64_t get_captured_timestamps_frame() const;
	uint64_t get_captured_timestamp_gpu_time(uint32_t p_index) const;
	uint64_t get_captured_timestamp_cpu_time(uint32_t p_index) const;
	String get_captured_timestamp_name(uint32_t p_index) const;
#ifdef ANDROID_ENABLED
	uint64_t get_last_frame_gpu_duration_ns() const {
		return last_frame_gpu_duration_ns.load(std::memory_order_relaxed);
	}
	uint64_t take_frame_vsync_wait_ns() const {
		return driver ? driver->take_frame_vsync_wait_ns() : 0u;
	}
#endif

	/****************/
	/**** LIMITS ****/
	/****************/

	uint64_t limit_get(Limit p_limit) const;

	bool has_pending_production_frame_maintenance() const;
	bool has_pending_ordinary_frame_advance() const;
	Error ensure_ordinary_draw_ready();
	void swap_buffers(bool p_present);
	void wait_submitted_frames_for_capture();

	uint32_t get_frame_delay() const;

	void submit();
	void sync();

	enum MemoryType {
		MEMORY_TEXTURES,
		MEMORY_BUFFERS,
		MEMORY_TOTAL
	};

	uint64_t get_memory_usage(MemoryType p_type) const;

	RenderingDevice *create_local_device();

	void set_resource_name(RID p_id, const String &p_name);

	void _draw_command_begin_label(String p_label_name, const Color &p_color = Color(1, 1, 1, 1));
	void draw_command_begin_label(const Span<char> p_label_name, const Color &p_color = Color(1, 1, 1, 1));
	void draw_command_end_label();
	void preserve_attachment_depth(RID p_texture);

	String get_device_vendor_name() const;
	String get_device_name() const;
	RenderingDeviceEnums::DeviceType get_device_type() const;
	String get_device_api_name() const;
	String get_device_api_version() const;
	String get_device_pipeline_cache_uuid() const;

	DriverWorkarounds get_driver_workarounds() const;

	uint64_t get_frames_drawn() const { return frames_drawn; }

	bool is_composite_alpha_supported() const;

	uint64_t get_driver_resource(DriverResource p_resource, RID p_rid = RID(), uint64_t p_index = 0);

	String get_driver_and_device_memory_report() const;

	String get_tracked_object_name(uint32_t p_type_index) const;
	uint64_t get_tracked_object_type_count() const;

	uint64_t get_driver_total_memory() const;
	uint64_t get_driver_allocation_count() const;
	uint64_t get_driver_memory_by_object_type(uint32_t p_type) const;
	uint64_t get_driver_allocs_by_object_type(uint32_t p_type) const;

	uint64_t get_device_total_memory() const;
	uint64_t get_device_allocation_count() const;
	uint64_t get_device_memory_by_object_type(uint32_t p_type) const;
	uint64_t get_device_allocs_by_object_type(uint32_t p_type) const;

	static RenderingDevice *get_singleton();

	void make_current();

	RenderingDevice();
	~RenderingDevice();

private:
	/*****************/
	/**** BINDERS ****/
	/*****************/

	RID _texture_create(const Ref<RDTextureFormat> &p_format, const Ref<RDTextureView> &p_view, const TypedArray<PackedByteArray> &p_data = Array());
	RID _texture_create_shared(const Ref<RDTextureView> &p_view, RID p_with_texture);
	RID _texture_create_shared_from_slice(const Ref<RDTextureView> &p_view, RID p_with_texture, uint32_t p_layer, uint32_t p_mipmap, uint32_t p_mipmaps = 1, TextureSliceType p_slice_type = TEXTURE_SLICE_2D);
	Ref<RDTextureFormat> _texture_get_format(RID p_rd_texture);
	TextureSamples _texture_get_nearest_supported_samples(const Ref<RDTextureFormat> &p_format);

	FramebufferFormatID _framebuffer_format_create(const TypedArray<RDAttachmentFormat> &p_attachments, uint32_t p_view_count);
	FramebufferFormatID _framebuffer_format_create_multipass(const TypedArray<RDAttachmentFormat> &p_attachments, const TypedArray<RDFramebufferPass> &p_passes, uint32_t p_view_count);
	RID _framebuffer_create(const TypedArray<RID> &p_textures, FramebufferFormatID p_format_check = INVALID_ID, uint32_t p_view_count = 1);
	RID _framebuffer_create_multipass(const TypedArray<RID> &p_textures, const TypedArray<RDFramebufferPass> &p_passes, FramebufferFormatID p_format_check = INVALID_ID, uint32_t p_view_count = 1);

	RID _sampler_create(const Ref<RDSamplerState> &p_state);

	VertexFormatID _vertex_format_create(const TypedArray<RDVertexAttribute> &p_vertex_formats);
	RID _vertex_array_create(uint32_t p_vertex_count, VertexFormatID p_vertex_format, const TypedArray<RID> &p_src_buffers, const Vector<int64_t> &p_offsets = Vector<int64_t>());
	void _draw_list_bind_vertex_buffers_format(DrawListID p_list, VertexFormatID p_vertex_format, uint32_t p_vertex_count, const TypedArray<RID> &p_vertex_buffers, const Vector<int64_t> &p_offsets = Vector<int64_t>());

	Ref<RDShaderSPIRV> _shader_compile_spirv_from_source(const Ref<RDShaderSource> &p_source, bool p_allow_cache = true);
	Vector<uint8_t> _shader_compile_binary_from_spirv_with_options(const Ref<RDShaderSPIRV> &p_spirv, const String &p_shader_name, BitField<ShaderCompileFlags> p_flags);
	RID _shader_create_from_spirv_with_options(const Ref<RDShaderSPIRV> &p_spirv, const String &p_shader_name, BitField<ShaderCompileFlags> p_flags);
	Vector<uint8_t> _shader_compile_binary_from_spirv(const Ref<RDShaderSPIRV> &p_bytecode, const String &p_shader_name = "");
	RID _shader_create_from_spirv(const Ref<RDShaderSPIRV> &p_spirv, const String &p_shader_name = "");

	RID _uniform_set_create(const TypedArray<RDUniform> &p_uniforms, RID p_shader, uint32_t p_shader_set);

	Error _buffer_update_bind(RID p_buffer, uint32_t p_offset, uint32_t p_size, const Vector<uint8_t> &p_data);

	RID _blas_create(const TypedArray<RDAccelerationStructureGeometry> &p_geometries, BitField<AccelerationStructureFlagBits> p_flags);
	Error _tlas_build(RID p_tlas, const TypedArray<RDAccelerationStructureInstance> &p_instances);

	Error _hit_sbt_range_update(RID p_hit_sbt, HitShaderBindingTableRange p_range, uint32_t p_offset, const Vector<int32_t> &p_hit_group_indices);

	RID _render_pipeline_create(RID p_shader, FramebufferFormatID p_framebuffer_format, VertexFormatID p_vertex_format, RenderPrimitive p_render_primitive, const Ref<RDPipelineRasterizationState> &p_rasterization_state, const Ref<RDPipelineMultisampleState> &p_multisample_state, const Ref<RDPipelineDepthStencilState> &p_depth_stencil_state, const Ref<RDPipelineColorBlendState> &p_blend_state, BitField<PipelineDynamicStateFlags> p_dynamic_state_flags, uint32_t p_for_render_pass, const TypedArray<RDPipelineSpecializationConstant> &p_specialization_constants);
	RID _compute_pipeline_create(RID p_shader, const TypedArray<RDPipelineSpecializationConstant> &p_specialization_constants);
	RID _raytracing_pipeline_create(const TypedArray<RDPipelineShader> &p_raygen_shaders, const TypedArray<RDPipelineShader> &p_miss_shaders, const TypedArray<RDHitGroup> &p_hit_groups, uint32_t p_max_trace_recursion_depth);

public:
	/// Thread-safe hook invoked on OS memory warnings (e.g. iOS didReceiveMemoryWarning).
	/// Triggers aggressive idle staging & backend heap/shader cache trim on the next frame begin.
	void request_memory_pressure_trim() { memory_pressure_trim_pending.store(true, std::memory_order_release); }

private:
	void _draw_list_set_push_constant(DrawListID p_list, const Vector<uint8_t> &p_data, uint32_t p_data_size);
	void _compute_list_set_push_constant(ComputeListID p_list, const Vector<uint8_t> &p_data, uint32_t p_data_size);
	void _raytracing_list_set_push_constant(RaytracingListID p_list, const Vector<uint8_t> &p_data, uint32_t p_data_size);
};

VARIANT_ENUM_CAST_EXT(RenderingDeviceEnums::DeviceType, RenderingDevice::DeviceType)
VARIANT_ENUM_CAST(RenderingDevice::DriverResource)
VARIANT_BITFIELD_CAST(RenderingDevice::ShaderCompileFlags)
VARIANT_ENUM_CAST(RenderingDevice::ShaderStage)
VARIANT_ENUM_CAST(RenderingDevice::ShaderLanguage)
VARIANT_ENUM_CAST(RenderingDevice::CompareOperator)
VARIANT_ENUM_CAST(RenderingDevice::DataFormat)
VARIANT_ENUM_CAST(RenderingDevice::TextureType)
VARIANT_ENUM_CAST(RenderingDevice::TextureSamples)
VARIANT_BITFIELD_CAST(RenderingDevice::TextureUsageBits)
VARIANT_ENUM_CAST(RenderingDevice::TextureSwizzle)
VARIANT_ENUM_CAST(RenderingDevice::TextureSliceType)
VARIANT_ENUM_CAST(RenderingDevice::SamplerFilter)
VARIANT_ENUM_CAST(RenderingDevice::SamplerRepeatMode)
VARIANT_ENUM_CAST(RenderingDevice::SamplerBorderColor)
VARIANT_ENUM_CAST(RenderingDevice::VertexFrequency)
VARIANT_ENUM_CAST(RenderingDevice::IndexBufferFormat)
VARIANT_BITFIELD_CAST(RenderingDevice::StorageBufferUsage)
VARIANT_BITFIELD_CAST(RenderingDevice::BufferCreationBits)
VARIANT_BITFIELD_CAST(RenderingDevice::AccelerationStructureFlagBits)
VARIANT_BITFIELD_CAST(RenderingDevice::AccelerationStructureGeometryFlagBits)
VARIANT_BITFIELD_CAST(RenderingDevice::AccelerationStructureInstanceFlagBits)
VARIANT_ENUM_CAST(RenderingDevice::UniformType)
VARIANT_ENUM_CAST(RenderingDevice::RenderPrimitive)
VARIANT_ENUM_CAST(RenderingDevice::PolygonCullMode)
VARIANT_ENUM_CAST(RenderingDevice::PolygonFrontFace)
VARIANT_ENUM_CAST(RenderingDevice::StencilOperation)
VARIANT_ENUM_CAST(RenderingDevice::LogicOperation)
VARIANT_ENUM_CAST(RenderingDevice::BlendFactor)
VARIANT_ENUM_CAST(RenderingDevice::BlendOperation)
VARIANT_BITFIELD_CAST(RenderingDevice::PipelineDynamicStateFlags)
VARIANT_ENUM_CAST(RenderingDevice::PipelineSpecializationConstantType)
VARIANT_ENUM_CAST(RenderingDevice::Limit)
VARIANT_ENUM_CAST(RenderingDevice::MemoryType)
VARIANT_ENUM_CAST(RenderingDevice::Features)
VARIANT_ENUM_CAST(RenderingDevice::BreadcrumbMarker)
VARIANT_BITFIELD_CAST(RenderingDevice::DrawFlags);

#ifndef DISABLE_DEPRECATED
VARIANT_BITFIELD_CAST(RenderingDevice::BarrierMask);
VARIANT_ENUM_CAST(RenderingDevice::InitialAction)
VARIANT_ENUM_CAST(RenderingDevice::FinalAction)
#endif

typedef RenderingDevice RD;
