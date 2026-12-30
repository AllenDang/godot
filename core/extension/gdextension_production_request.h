/**************************************************************************/
/*  gdextension_production_request.h                                      */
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

#include "core/extension/gdextension_camera_ready.h"
#include "core/extension/gdextension_library_exit_guard.h"
#include "core/extension/gdextension_production_resource_use.h"
#include "core/extension/gdextension_record_source.h"
#include "core/extension/gdextension_scene_phase.h"
#include "core/templates/hash_set.h"
#include "servers/rendering/native_disposal_witness.h"
#include "servers/rendering/renderer_rd/storage_rd/external_output_packet.h"
#include "servers/rendering/renderer_viewport.h"
#include "servers/rendering/rendering_device.h"

#include <atomic>
#include <cstring>

class TestProductionResourceUseAccess;
class TestNativeDisposalAccess;
#ifdef TESTS_ENABLED
class TestParticleP0DeviceAccess;
#endif
namespace TestProductionNativeObserve {
struct Access;
}
namespace TestProductionRequest {
struct Access;
}
namespace GDExtensionDeviceExit {
// The actual native source observer lends this scope to one protected typed
// delivery. Numeric camera identity is only a projection of its retained Ref.
class ProductionCameraReadySourceScope {
	friend class Registry;
	Registry *registry = nullptr;
	GDExtensionProductionAttachmentRefV1 attachment{};
	Ref<RendererViewport::Viewport::CameraCapture> source;
	GDExtensionProductionCameraSampleV1 sample{};
	// The original renderer drain pins this observer for the whole scope.
	const bool *admissions_closed = nullptr;
	ProductionCameraReadySourceScope *previous = nullptr;
	static thread_local ProductionCameraReadySourceScope *current;
	ProductionCameraReadySourceScope(Registry &, GDExtensionProductionAttachmentRefV1, const Ref<RendererViewport::Viewport::CameraCapture> &, const GDExtensionProductionCameraSampleV1 &, const bool *);

public:
	ProductionCameraReadySourceScope(const ProductionCameraReadySourceScope &) = delete;
	ProductionCameraReadySourceScope &operator=(const ProductionCameraReadySourceScope &) = delete;
	~ProductionCameraReadySourceScope();
	static const ProductionCameraReadySourceScope *get() { return current; }
	const Registry *get_registry() const { return registry; }
	GDExtensionProductionAttachmentRefV1 get_attachment() const { return attachment; }
	const Ref<RendererViewport::Viewport::CameraCapture> &get_source() const { return source; }
	const GDExtensionProductionCameraSampleV1 &get_sample() const { return sample; }
};
Error production_camera_sample(const RendererViewport::Viewport::CameraCapture &, GDExtensionProductionCameraSampleV1 &);
Error production_host_transform(const GDExtensionProductionHostTransformInputV1 &, GDExtensionProductionHostTransformV1 &);
// Production candidate DTO headers describe the containing DTO. The installed
// common DeviceExit header and qualification DTO rules are separate contracts.
template <class T>
constexpr GDExtensionDeviceExitAbi production_dto_abi() {
	return { 1, sizeof(T), 0 };
}
template <>
constexpr GDExtensionDeviceExitAbi production_dto_abi<GDExtensionProductionObserveResultV3>() {
	return { 3, sizeof(GDExtensionProductionObserveResultV3), 0 };
}
template <>
constexpr GDExtensionDeviceExitAbi production_dto_abi<GDExtensionProductionDispatchV2>() {
	return { 2, sizeof(GDExtensionProductionDispatchV2), 0 };
}
template <>
constexpr GDExtensionDeviceExitAbi production_dto_abi<GDExtensionProductionCopyV2>() {
	return { 2, sizeof(GDExtensionProductionCopyV2), 0 };
}
template <>
constexpr GDExtensionDeviceExitAbi production_dto_abi<GDExtensionProductionUploadV2>() {
	return { 2, sizeof(GDExtensionProductionUploadV2), 0 };
}
template <>
constexpr GDExtensionDeviceExitAbi production_dto_abi<GDExtensionProductionAppendV2>() {
	return { 2, sizeof(GDExtensionProductionAppendV2), 0 };
}
template <>
constexpr GDExtensionDeviceExitAbi production_dto_abi<GDExtensionProductionReportV2>() {
	return { 2, sizeof(GDExtensionProductionReportV2), 0 };
}
template <>
constexpr GDExtensionDeviceExitAbi production_dto_abi<GDExtensionProductionSegmentV2>() {
	return { 2, sizeof(GDExtensionProductionSegmentV2), 0 };
}
template <>
constexpr GDExtensionDeviceExitAbi production_dto_abi<GDExtensionProductionRecordReportV2>() {
	return { 2, sizeof(GDExtensionProductionRecordReportV2), 0 };
}
template <>
constexpr GDExtensionDeviceExitAbi production_dto_abi<GDExtensionProductionOutputPredecessorV2>() {
	return { 2, sizeof(GDExtensionProductionOutputPredecessorV2), 0 };
}
template <>
constexpr GDExtensionDeviceExitAbi production_dto_abi<GDExtensionProductionOutputPrepareV2>() {
	return { 2, sizeof(GDExtensionProductionOutputPrepareV2), 0 };
}
template <>
constexpr GDExtensionDeviceExitAbi production_dto_abi<GDExtensionProductionOutputPrepareV3>() {
	return { 3, sizeof(GDExtensionProductionOutputPrepareV3), 0 };
}
template <>
constexpr GDExtensionDeviceExitAbi production_dto_abi<GDExtensionOutputAcquireResultV2>() {
	return { 2, sizeof(GDExtensionOutputAcquireResultV2), 0 };
}
template <>
constexpr GDExtensionDeviceExitAbi production_dto_abi<GDExtensionProductionOutputPlanV2>() {
	return { 2, sizeof(GDExtensionProductionOutputPlanV2), 0 };
}
template <>
constexpr GDExtensionDeviceExitAbi production_dto_abi<GDExtensionOutputConsumedSelectorV2>() {
	return { 2, sizeof(GDExtensionOutputConsumedSelectorV2), 0 };
}
template <>
constexpr GDExtensionDeviceExitAbi production_dto_abi<GDExtensionOutputConsumedProofRefV2>() {
	return { 2, sizeof(GDExtensionOutputConsumedProofRefV2), 0 };
}
template <>
constexpr GDExtensionDeviceExitAbi production_dto_abi<GDExtensionOutputConsumedProofV2>() {
	return { 2, sizeof(GDExtensionOutputConsumedProofV2), 0 };
}
template <>
constexpr GDExtensionDeviceExitAbi production_dto_abi<GDExtensionOutputConsumedBorrowResultV2>() {
	return { 2, sizeof(GDExtensionOutputConsumedBorrowResultV2), 0 };
}
template <>
constexpr GDExtensionDeviceExitAbi production_dto_abi<GDExtensionProductionPreparedResultRefV2>() {
	return { 2, sizeof(GDExtensionProductionPreparedResultRefV2), 0 };
}
template <>
constexpr GDExtensionDeviceExitAbi production_dto_abi<GDExtensionProductionPreparedActionResultV2>() {
	return { 2, sizeof(GDExtensionProductionPreparedActionResultV2), 0 };
}
template <>
constexpr GDExtensionDeviceExitAbi production_dto_abi<GDExtensionProductionOutputHistoryStaticV2>() {
	return { 2, sizeof(GDExtensionProductionOutputHistoryStaticV2), 0 };
}
template <>
constexpr GDExtensionDeviceExitAbi production_dto_abi<GDExtensionProductionOutputHistoryStateV2>() {
	return { 2, sizeof(GDExtensionProductionOutputHistoryStateV2), 0 };
}
template <class T>
bool production_dto_valid(const T &value) {
	const auto expected = production_dto_abi<T>();
	return value.abi.abi_version == expected.abi_version && value.abi.struct_size == expected.struct_size && value.abi.reserved == 0;
}

inline constexpr uint32_t SCENE_DEPTH_SNAPSHOT_PAIR_RESOURCE_SLOT = 0xFFFFFFFEu;
inline constexpr uint32_t MAX_SCENE_DEPTH_SET1_PAIRS = 8u;
inline constexpr uint32_t CURVE_LUT_READONLY_RESOURCE_SLOT = 0xFFFFFFFDu;
inline constexpr uint32_t CURVE_LUT_READONLY_BYTES = 65568u;
inline constexpr uint32_t MAX_CURVE_LUT_SET1_SLOTS = 16u;
inline constexpr uint32_t RECORD_RING_STATS_RESOURCE_SLOT = 0xFFFFFFFCu;
inline constexpr uint32_t RECORD_RING_STATS_BYTES = 16u;
inline constexpr uint32_t RECORD_RING_PAYLOAD_RESOURCE_SLOT = 0xFFFFFFFBu;
inline constexpr uint32_t RECORD_RING_PAYLOAD_BYTES = 262144u;
inline constexpr uint32_t RECORD_RING_PAYLOAD_MAX_BYTES = 524288u;
inline constexpr uint32_t RECORD_RING_SPAWN_ACCUM_BYTES = 16384u;
inline constexpr uint32_t MAX_RECORD_RING_SET1_SLOTS = 8u;
inline constexpr uint32_t SCENE_DEPTH_SNAPSHOT_TRIPLE_RESOURCE_SLOT = 0xFFFFFFFAu;

inline constexpr bool is_valid_record_ring_payload_bytes(uint64_t p_bytes) {
	return p_bytes == RECORD_RING_PAYLOAD_BYTES ||
			p_bytes == RECORD_RING_PAYLOAD_MAX_BYTES ||
			p_bytes == RECORD_RING_SPAWN_ACCUM_BYTES;
}

inline bool is_scene_depth_snapshot_resource_slot(uint32_t p_resource_slot) {
	return p_resource_slot == SCENE_DEPTH_SNAPSHOT_PAIR_RESOURCE_SLOT ||
			p_resource_slot == SCENE_DEPTH_SNAPSHOT_TRIPLE_RESOURCE_SLOT;
}

inline uint32_t scene_depth_snapshot_slot_binding_stride(uint32_t p_resource_slot) {
	return (p_resource_slot == SCENE_DEPTH_SNAPSHOT_TRIPLE_RESOURCE_SLOT) ? 3u : 2u;
}

inline bool decode_scene_depth_pair_params(uint64_t p_packed_bytes, float &r_slab_thickness_m, float &r_silhouette_jump_m) {
	const uint32_t slab_bits = uint32_t(p_packed_bytes >> 32u);
	const uint32_t jump_bits = uint32_t(p_packed_bytes & 0xFFFFFFFFu);
	std::memcpy(&r_slab_thickness_m, &slab_bits, sizeof(float));
	std::memcpy(&r_silhouette_jump_m, &jump_bits, sizeof(float));
	return Math::is_finite(r_slab_thickness_m) && Math::is_finite(r_silhouette_jump_m) &&
			r_slab_thickness_m >= 0.01f && r_slab_thickness_m <= 10.0f &&
			r_silhouette_jump_m >= 0.01f && r_silhouette_jump_m <= 10.0f;
}

// Synchronous input views only. Rows copy into the original accepted arena.
// V1 is explicitly normalized; no ordinal is stored in a V1 canonical field.
struct ProductionActionRows {
	const GDExtensionProductionActionV1 *legacy = nullptr;
	const GDExtensionProductionActionV2 *ordinal = nullptr;
	bool aligned() const {
		if (legacy) {
			return uintptr_t(legacy) % alignof(GDExtensionProductionActionV1) == 0;
		}
		return ordinal && uintptr_t(ordinal) % alignof(GDExtensionProductionActionV2) == 0;
	}
	GDExtensionProductionActionV2 operator[](uint32_t index) const {
		if (ordinal) {
			return ordinal[index];
		}
		const auto &v = legacy[index];
		GDExtensionProductionActionV2 r = {};
		r.action_ordinal = index;
		r.canonical_suboperation = v.canonical_suboperation;
		r.action_kind = v.action_kind;
		r.physical_unit = v.physical_unit;
		r.first_use = v.first_use;
		r.use_count = v.use_count;
		r.list_boundary = v.list_boundary;
		r.readback_slot = v.readback_slot;
		return r;
	}
};
// Core normalization only, never a wire layout. Keep the legacy reserved
// field until validation so adapting an old row cannot erase a bad input.
struct ProductionReadbackDeclaration {
	uint32_t resource_slot = 0, reserved = 0;
	uint64_t producer_action_ordinal = 0, copy_action_ordinal = 0;
	uint64_t byte_offset = 0, byte_size = 0;
	uint32_t source_kind = GDEXTENSION_PRODUCTION_READBACK_REQUEST_WRITER_V1;
	GDExtensionProductionReadbackIncomingSourceV1 incoming = {};
};
struct ProductionReadbackRows {
	const GDExtensionProductionReadbackV1 *legacy = nullptr;
	const GDExtensionProductionReadbackV2 *ordinal = nullptr;
	uint64_t canonical_begin = 0;
	const GDExtensionProductionReadbackSourceV1 *sources = nullptr;
	bool aligned() const {
		if (sources) {
			return uintptr_t(sources) % alignof(GDExtensionProductionReadbackSourceV1) == 0;
		}
		if (legacy) {
			return uintptr_t(legacy) % alignof(GDExtensionProductionReadbackV1) == 0;
		}
		return ordinal && uintptr_t(ordinal) % alignof(GDExtensionProductionReadbackV2) == 0;
	}
	ProductionReadbackDeclaration operator[](uint32_t index) const {
		if (sources) {
			const auto &v = sources[index];
			return { v.resource_slot, 0, v.writer.producer_action_ordinal, v.copy_action_ordinal, v.byte_offset, v.byte_size, v.source_kind, v.incoming };
		}
		if (ordinal) {
			const auto &v = ordinal[index];
			return { v.resource_slot, v.reserved, v.producer_action_ordinal, v.copy_action_ordinal, v.byte_offset, v.byte_size, GDEXTENSION_PRODUCTION_READBACK_REQUEST_WRITER_V1, {} };
		}
		const auto &v = legacy[index];
		return { v.resource_slot, v.reserved, v.canonical_producer >= canonical_begin ? v.canonical_producer - canonical_begin : UINT64_MAX, v.canonical_copy >= canonical_begin ? v.canonical_copy - canonical_begin : UINT64_MAX, v.byte_offset, v.byte_size, GDEXTENSION_PRODUCTION_READBACK_REQUEST_WRITER_V1, {} };
	}
};

class ProductionRequest;

// Core-only custody of one original accepted arena cell, never a record grant.
// Explicit last-use return is mandatory; destruction cannot invent it.
class ProductionOutputPin {
	friend class ::RendererRD::ExternalOutputOwner;
#ifdef TESTS_ENABLED
	friend class ::RendererRD::TestParticleP0OwnerAccess;
#endif
	friend class Registry;
	friend class ::RenderingDevice;
	Registry *registry = nullptr;
	ProductionRequest *request = nullptr;
	uint64_t request_serial = 0, serial = 0;
	uint32_t cell_index = UINT32_MAX;

public:
	ProductionOutputPin() = default;
	ProductionOutputPin(const ProductionOutputPin &) = delete;
	ProductionOutputPin &operator=(const ProductionOutputPin &) = delete;
	ProductionOutputPin(ProductionOutputPin &&) noexcept;
	ProductionOutputPin &operator=(ProductionOutputPin &&) noexcept;
	~ProductionOutputPin();
	bool is_empty() const { return registry == nullptr; }
};

// A synchronous native-owner continuation of an originally reserved output
// action. It is neither an extension physical context nor a new reservation.
class ProductionOutputPreparationScope final {
	friend class Registry;
	friend class ::RenderingDevice;
	friend class ::RendererRD::ParticlesStorage;
	friend class ::RendererRD::ExternalPipelinePreparation;
#ifdef TESTS_ENABLED
	friend struct ::TestProductionRequest::Access;
#endif
	ProductionOutputPreparationScope() = default;
	Registry *registry = nullptr;
	ProductionRequest *request = nullptr;
	ProductionOutputPin *pin = nullptr;
	RenderingDevice *device = nullptr;
	ProductionOutputPreparationScope *previous = nullptr;
	RID *original_root = nullptr;
	::RendererRD::ExternalPipelinePreparation *row = nullptr;
	ProductionResourceSlot *original_source = nullptr;
	const void *original_geometry = nullptr;
	RID original_particles, original_material;
	uint64_t original_generation = 0, original_lease = 0, original_material_generation = 0, source_generation = 0;
	uint32_t original_slot = UINT32_MAX, source_use = UINT32_MAX, first_source_use = UINT32_MAX, source_use_count = 0;
	uint64_t request_serial = 0, root_serial = 0, group = 0, thread = 0;
	uint32_t action_ordinal = UINT32_MAX, surface_ordinal = UINT32_MAX, preparation_index = UINT32_MAX;
	const ::RendererRD::ExternalPacketViewLease *selected_view = nullptr;

public:
	ProductionOutputPreparationScope(const ProductionOutputPreparationScope &) = delete;
	ProductionOutputPreparationScope &operator=(const ProductionOutputPreparationScope &) = delete;
	ProductionOutputPreparationScope(ProductionOutputPreparationScope &&) = delete;
	ProductionOutputPreparationScope &operator=(ProductionOutputPreparationScope &&) = delete;
	~ProductionOutputPreparationScope();
	// Synchronous observation of one exact accepted READ-use row. The original
	// scope retains arena/source custody; the copied values issue no lifetime,
	// semantic role, append permission or producer selected-version authority.
	// Valid only while this original scope remains current. Failure preserves out.
	struct ReadonlySource {
		RID buffer;
		uint64_t request_serial = 0, output_generation = 0, allocation_generation = 0;
		uint64_t byte_offset = 0, byte_size = 0;
		uint32_t action_ordinal = UINT32_MAX, use_index = UINT32_MAX, resource_slot = UINT32_MAX, source_count = 0;
	};
	Error get_readonly_source(uint32_t p_source_index, ReadonlySource &r_source) const;
};

// One actual byte-bounded CPU metadata resource in an original accepted row.
// This lease proves physical allocation/custody only, never logical U08/source
// admission. Explicit return after all readers and the linked root are gone.
class ProductionOutputMetadataLease {
	friend class Registry;
	Registry *registry = nullptr;
	ProductionRequest *request = nullptr;
	uint64_t request_serial = 0;
	uint32_t resource_slot = UINT32_MAX;
	void *data = nullptr;
	uint64_t bytes = 0;

public:
	ProductionOutputMetadataLease() = default;
	ProductionOutputMetadataLease(const ProductionOutputMetadataLease &) = delete;
	ProductionOutputMetadataLease &operator=(const ProductionOutputMetadataLease &) = delete;
	ProductionOutputMetadataLease(ProductionOutputMetadataLease &&) noexcept;
	ProductionOutputMetadataLease &operator=(ProductionOutputMetadataLease &&) noexcept;
	~ProductionOutputMetadataLease();
	bool is_empty() const { return registry == nullptr; }
	void *get_data() const { return data; }
	uint64_t get_size() const { return bytes; }
};

#ifdef TESTS_ENABLED
// Component fixture only, on the genuine original OBSERVE dispatch. The
// original arena capture pin remains held across this callback boundary.
extern thread_local Error (*test_production_before_maintenance)(ProductionRequest &, RenderingDevice &);
#endif

class ProductionAttachment;
class ProductionRequest;

// These cells are constructed only in the accepted attachment's finite arena.
// A copied DTO or address never enrolls a cell into the Registry.
class ProductionResourceSlot {
	friend class ProductionOutputPreparationScope;
	friend class Registry;
	friend class ::RenderingDevice;
#ifdef TESTS_ENABLED
	friend class ::TestProductionResourceUseAccess;
	friend struct ::TestProductionRequest::Access;
	friend struct ::TestProductionNativeObserve::Access;
#endif
	friend class ProductionRequest;
	ProductionResourceSlot() = default;
	ProductionRequest *request = nullptr;
	uint64_t request_serial = 0;
	GDExtensionProductionResourceV1 declaration = {};
	// Hot fields grouped at the top of ProductionResourceSlot so Stage 2,
	// val_cache, report, release, unpin, and fast reset touch only 2 cache
	// lines (CL0: identity + decl + RIDs + hot flags; CL1: uses[0]) instead
	// of 4-13 across ~1.6 KB.
	RID primary, secondary;
	uint64_t backing_serial = 0;
	void *cached_uniform_set = nullptr;
	uint32_t use_count = 0;
	uint32_t hazard_canonical_slot = UINT32_MAX;
	bool imported = false;
	bool creating = false, creating_set_counted = false, batched_set_create = false, cached_persistent_set = false, was_cached_persistent_set = false, owned_physical_used = false, retiring = false, returned = false;
	bool output_alias_prepared = false;
	bool output_set_deferred = false;
	bool output_guard_readonly = false;
	bool output_guard_history = false;
	bool scene_depth_set1 = false;
	bool curve_lut_set1 = false;
	bool record_ring_set1 = false;
	bool transfer_pending = false, transfer_staged = false;
	ProductionResourceUse uses[2];
	uint32_t imported_unit_slot = UINT32_MAX;
	uint32_t shader_set = UINT32_MAX;
	uint32_t first_binding = UINT32_MAX, binding_count = 0;
	uint64_t owned_serial = 0, retire_serial = 0;
	uint32_t scene_depth_lease_count = 0;
	uint32_t curve_lut_count = 0;
	uint32_t record_ring_count = 0;
	Error handoff_error = OK;
	uint32_t last_dispatch_write_epoch = 0;
	uint32_t last_dispatch_write_span_count = 0;
	uint32_t last_dispatch_read_epoch = 0;
	uint32_t last_dispatch_read_span_count = 0;
	// Independent CPU allocation pointers & material hold check fields kept in
	// the warm prefix so report/release/reset avoid touching the cold tail.
	ProductionOutputMetadataLease *metadata_consumer = nullptr;
	void *metadata_data = nullptr;
	RID material_pipeline_reservation;
	// Readonly predecessor custody; distinct from writable current-slot aliases.
	// The original paid ViewCell pins both its arena and slot incarnation.
	RendererRD::ExternalPacketViewLease output_predecessor_view;
	// Original request storage; never a borrowed stack address or Output cell.
	RenderingDevice::NativeImmutableHold material_pipeline_shader_hold;
	// --- Cold tail (never read/written on steady-state compute/upload/readback/persistent-set slots) ---
	// Per-resource bounded disjoint multi-span RAW/WAW/WAR hazard tracker within
	// the active compute list (BUG-195A, BUG-196A). Storing up to MAX_HAZARD_SPANS
	// sorted disjoint spans avoids false-positive bounding-hull splits across
	// independent sub-allocations in a shared storage buffer.
	static constexpr uint32_t MAX_HAZARD_SPANS = 8u;
	struct HazardSpan {
		uint64_t begin = 0;
		uint64_t end = 0;
	};
	HazardSpan last_dispatch_write_spans[MAX_HAZARD_SPANS] = {};
	HazardSpan last_dispatch_read_spans[MAX_HAZARD_SPANS] = {};
	Ref<SceneReadContent> scene_depth_leases[MAX_SCENE_DEPTH_SET1_PAIRS];
	RID scene_depth_normal_textures[MAX_SCENE_DEPTH_SET1_PAIRS];
	// Nonowning alias of an actual output DISPOSAL_MEMBER. The native group
	// remains the sole free owner; owned_physical is never populated for this.
	NativeDisposalWitness output_witness;
	uint64_t output_action_ordinal = UINT64_MAX;
	uint64_t output_group_serial = 0, output_root_serial = 0;
	uint32_t output_member_ordinal = UINT32_MAX;
	uint32_t output_member_use_index = UINT32_MAX;
	bool output_predecessor_no_records = false; // Explicit cap0 old-status retention anchor, never a records source.
	NativeDisposalWitness output_predecessor_witness;
	GDExtensionOutputTokenV1 output_predecessor_token = {};
	GDExtensionOutputConsumedProofRefV2 output_predecessor_ref = {};
	GDExtensionOutputAcquireInputV1 output_predecessor_input = {};
	GDExtensionProductionHostTransformV1 output_predecessor_host = {};
	uint32_t output_predecessor_use = UINT32_MAX;
	uint64_t output_predecessor_action = UINT64_MAX;
	// K-owned GuardStatus32, never one of the producer-writable output roles.
	// One prior K status association. All declared physical consumers are checked;
	// no singleton gather, semantic shader tag, or independent view pin.
	uint32_t output_guard_anchor = UINT32_MAX;
	uint64_t output_guard_consumer = UINT64_MAX, output_guard_finalizer = UINT64_MAX;
	uint32_t transfer_worker = UINT32_MAX;
	uint64_t transfer_operation = 0, transfer_action_ordinal = 0;
	QualificationPhysicalReturn owned_physical;
	GDExtensionStorageCreateRequestV1 create_origin = {};
	GDExtensionStorageBackingV1 owned_backing = {};
	GDExtensionStorageRetireRequestV1 retire_origin = {};
	GDExtensionStorageRetireReportV1 retire_report = {};
	uint64_t metadata_root_serial = 0;
	bool metadata_created = false, metadata_returned = false;
	uint32_t metadata_kind = 0; // 0: original output allocation; 2: early CPU native selection slab.
	// Set only by successful real GENERATION owner installation. Survives root
	// unpin until the actual placement allocation returns at particles_free.
	bool metadata_generation_bound = false;
	// Exact original terminal consumed by the owner; survives control reuse.
	uint64_t metadata_consumed_control_serial = 0;
	uint64_t metadata_consumed_particles = 0;
	uint64_t metadata_consumed_generation = 0;
	void reset_fast(bool p_clean_cold_request = false) {
		const bool hot_clean = !scene_depth_set1 && scene_depth_lease_count == 0 &&
				!curve_lut_set1 && curve_lut_count == 0 &&
				!record_ring_set1 && record_ring_count == 0 &&
				output_predecessor_view.is_empty() &&
				!output_guard_readonly && !output_guard_history &&
				!output_alias_prepared && !output_set_deferred &&
				!transfer_pending && !transfer_staged &&
				!material_pipeline_reservation.is_valid() && !material_pipeline_shader_hold.is_active() &&
				!creating && !creating_set_counted && !retiring &&
				metadata_consumer == nullptr && metadata_data == nullptr;
		if (likely(hot_clean && (p_clean_cold_request || (output_action_ordinal == UINT64_MAX && output_group_serial == 0 && output_root_serial == 0 && output_member_ordinal == UINT32_MAX && output_member_use_index == UINT32_MAX && !output_predecessor_no_records && output_predecessor_use == UINT32_MAX && output_predecessor_action == UINT64_MAX && output_guard_anchor == UINT32_MAX && output_guard_consumer == UINT64_MAX && output_guard_finalizer == UINT64_MAX && transfer_worker == UINT32_MAX && transfer_operation == 0 && transfer_action_ordinal == 0 && metadata_root_serial == 0 && !metadata_created && !metadata_returned && metadata_kind == 0 && !metadata_generation_bound && metadata_consumed_control_serial == 0 && metadata_consumed_particles == 0 && metadata_consumed_generation == 0 && owned_backing.abi.struct_size == 0 && create_origin.abi.struct_size == 0 && retire_origin.abi.struct_size == 0 && retire_report.abi.struct_size == 0)))) {
			request = nullptr;
			request_serial = 0;
			declaration = {};
			if (unlikely(uses[0].physical || uses[0].request)) {
				uses[0].~ProductionResourceUse();
				new (&uses[0]) ProductionResourceUse();
			}
			if (unlikely(uses[1].physical || uses[1].request)) {
				uses[1].~ProductionResourceUse();
				new (&uses[1]) ProductionResourceUse();
			}
			use_count = 0;
			primary = RID();
			secondary = RID();
			backing_serial = 0;
			cached_uniform_set = nullptr;
			imported_unit_slot = UINT32_MAX;
			shader_set = UINT32_MAX;
			first_binding = UINT32_MAX;
			binding_count = 0;
			if (last_dispatch_write_epoch || last_dispatch_write_span_count) {
				last_dispatch_write_epoch = 0;
				last_dispatch_write_span_count = 0;
			}
			if (last_dispatch_read_epoch || last_dispatch_read_span_count) {
				last_dispatch_read_epoch = 0;
				last_dispatch_read_span_count = 0;
			}
			hazard_canonical_slot = UINT32_MAX;
			imported = false;
			if (unlikely(owned_physical_used || (owned_serial && !was_cached_persistent_set))) {
				owned_physical.~QualificationPhysicalReturn();
				new (&owned_physical) QualificationPhysicalReturn();
			}
			owned_serial = 0;
			retire_serial = 0;
			batched_set_create = false;
			cached_persistent_set = false;
			was_cached_persistent_set = false;
			owned_physical_used = false;
			returned = false;
			handoff_error = OK;
			return;
		}
		this->~ProductionResourceSlot();
		new (this) ProductionResourceSlot();
	}
};
// Stack-only original-source borrow for the native guard consumer. Valid only
// while original Registry/RD context is held; it issues no pin or identity.
struct ProductionOutputHistoryBorrow {
	const RendererRD::ExternalPacketViewLease *previous_view = nullptr;
	const GDExtensionProductionHostTransformV1 *current_host = nullptr, *previous_host = nullptr;
	const NativeDisposalWitness *previous_records_witness = nullptr;
	const GDExtensionOutputConsumedProofRefV2 *consumed_proof = nullptr;
	const GDExtensionOutputTokenV1 *consumed_tuple = nullptr;
	RID previous_records, previous_guard_status;
	const NativeDisposalWitness *previous_guard_witness = nullptr;
	uint64_t previous_guard_backing = 0, previous_guard_sequence = 0;
	uint32_t previous_guard_bytes = 0, previous_guard_profile = 0;
	bool previous_no_records = false;
};
// Finite exact native return custody, embedded in original quoted graph/action
// rows. A partial action with progress owns its first new graph row; a terminal
// no-graph action owns its original action row. No renderer allocation or ACK.
struct ProductionNativeBatchCell {
	uint64_t next = 0, control = 0;
	bool live = false, read = false, has_segment = false;
	GDExtensionProductionPreparedActionResultV2 result{};
	GDExtensionProductionSegmentV2 segment{};
};
struct ProductionOutputGuardSource {
	RID buffer;
	const NativeDisposalWitness *witness = nullptr;
	const ProductionRequest *request = nullptr;
	uint64_t root = 0, group = 0, backing = 0, sequence = 0;
	uint32_t member = UINT32_MAX;
};
class ProductionActionCell {
	friend class ProductionRequest;
	friend class Registry;
	friend class ::RenderingDevice;
#ifdef TESTS_ENABLED
	friend struct ::TestProductionRequest::Access;
	friend struct ::TestProductionNativeObserve::Access;
#endif
	ProductionActionCell() = default;
	// Hot fields grouped at offset 0 so prepare_batch, phase_separated, readback copy,
	// release validation, and reset_fast() stay in the opening 2-3 cache lines
	// instead of skipping past the ~240B native_batch and touching all ~1.2 KB.
	ProductionRequest *request = nullptr;
	GDExtensionProductionActionV2 declaration = {};
	GDExtensionProductionDispatchV2 dispatch = {};
	GDExtensionProductionCopyV2 copy = {};
	GDExtensionProductionUploadV2 upload = {};
	uint64_t payload_offset = 0, payload_bytes = 0;
	uint32_t graph_schedule_bound = 0, graph_suffix_bound = 0;
	uint32_t recorded_bytes = 0;
	uint32_t readback_slot = UINT32_MAX;
	uint32_t first_graph = UINT32_MAX, last_graph = UINT32_MAX;
	bool prepared = false;
	bool dispatch_closure_static_ok = false;
	bool scene_key_bound = false;
	bool output_plan_prepared = false;
	bool output_source_prepared = false;
	bool preinput_host_prepared = false, preinput_host_returned = false;
	bool material_qualification_constructed = false;
	enum class OutputState : uint8_t { UNBOUND,
		RESERVING,
		BOUND,
		RETIRING,
		RETURNED,
		UNKNOWN };
	OutputState output_state = OutputState::UNBOUND;
	uint64_t output_root = 0;
	MaterialQualificationState *material_qualification = nullptr;
	// Original existing camera / scene refs kept in the hot prefix so release
	// and fast-reset checks stay cache-local even under direct test injection.
	Ref<RendererViewport::Viewport::CameraCapture> preinput_camera_source;
	Ref<RendererViewport::Viewport::CameraCapture> scene_cull_capture;
	ScenePhaseAttempt scene_attempt;
	// Original checked append fact, stored in its original action row. No once table.
	CheckedRecordAppend original_append;
	uint64_t original_append_fact_serial = 0;
	// --- Cold tail (native batch, camera/host/output/scene-cull metadata) ---
	ProductionNativeBatchCell native_batch;
	GDExtensionSceneOperationKeyV1 scene_key = {};
	// Same original arena quote pays every result variant; never a DSO payload write.
	GDExtensionProductionPreparedActionResultV2 native_prepared_result = {};
	bool native_prepared_result_valid = false;
	bool native_prepared_record_consumed = false;
	bool native_prepared_result_read = false;
	struct OutputRole {
		uint32_t role = 0, resource_slot = UINT32_MAX, use_index = UINT32_MAX;
		uint64_t generation = 0, bytes = 0;
	};
	GDExtensionOutputAcquireInputV1 output_input = {};
	GDExtensionOutputConsumedProofRefV2 consumed_read_ref = {};
	bool consumed_proof_returned = false;
	bool consumed_proof_requested = false;
	// Original existing camera source only; never creates a sample/identity.
	// Both fields are paid by sizeof(ProductionActionCell) in the arena quote.
	GDExtensionProductionCameraSampleV1 preinput_camera_sample = {};
	bool preinput_camera_returned = false;
	ProductionCameraReadySubscriber camera_ready_subscriber;
	RID camera_ready_viewport;
	// Finite original paid action association. No separate view registry.
	RID host_view_camera;
	RendererViewport::Viewport::ViewPresentationKey host_view_key;
	bool host_view_prepared = false, host_view_received = false;
	GDExtensionProductionHostTransformV1 preinput_host_transform = {};
	// Paid by the existing sizeof(ProductionActionCell) metadata quote.
	// Original E09 retains the actual scene instance through native release.
	GDExtensionProductionOutputSceneInputV1 output_scene = {};
	bool output_scene_prepared = false;
	// Original selected-view pre-cull observation, paid by the ActionCell quote.
	// SceneCull owns the synchronous window. This Ref retains only its capture.
	GDExtensionOutputCameraV1 scene_cull_attempted_camera = {};
	uint64_t scene_cull_version = 0;
	AABB scene_cull_local, scene_cull_world, scene_cull_required_world;
	Error scene_cull_error = ERR_UNCONFIGURED;
	bool scene_cull_prepared = false;
	bool scene_cull_attempted = false;
	GDExtensionProductionOutputPlanV1 output_plan = {};
	bool output_roles_pending_v3 = false;
	uint64_t output_acquire_action_ordinal = UINT64_MAX;
	CheckedRecordAppend output_guard_append;
	GDExtensionOutputTokenV1 output_record_token = {}, output_packet_token = {};
	bool output_guard_entered = false, output_guard_complete = false;
	bool staged_predecessor_intent = false;
	uint32_t staged_history_guard = UINT32_MAX;
	uint32_t output_guard_upload_bytes = 0, output_guard_dispatch_cursor = 0, output_guard_graph_begin = 0;
	uint64_t output_guard_record_serial = 0;
	OutputRole output_roles[8];
	uint32_t output_role_count = 3;
	uint32_t output_prepare_version = 1;
	ProductionResourceSlot *output_source = nullptr;
	uint32_t output_source_use = UINT32_MAX;
	uint32_t output_first_source_use = UINT32_MAX, output_source_use_count = 0;
	uint64_t output_source_generation = 0;
	RID output_particles;
	uint64_t output_generation = 0, output_lease = 0;
	uint32_t output_slot = UINT32_MAX;
	uint32_t output_read_capacity = 0, output_read_graph_capacity = 0, output_read_cursor = 0;
	uint64_t output_preparation_borrower_headroom = 0; // Paid simultaneous L, never an issued pin or a read grant.
	uint32_t camera_payload_kind = 0; // Explicit staged upload codec: 1 view24, 2 sort18, 3 control3.
	bool output_camera_pending = false; // Only explicit staged preparation may leave camera fields unresolved.
	void reset_fast(bool p_clean_cold_request = false) {
		const bool hot_clean = !scene_key_bound && !scene_attempt.content.is_valid() &&
				scene_attempt.occurrence == 0 && scene_attempt.physical_frame == 0 && !scene_attempt.consumed &&
				output_state == OutputState::UNBOUND &&
				!preinput_camera_source.is_valid() && !scene_cull_capture.is_valid() &&
				!preinput_host_prepared && !preinput_host_returned &&
				!output_plan_prepared && !output_source_prepared && output_root == 0 &&
				!material_qualification_constructed && material_qualification == nullptr;
		if (likely(hot_clean && (p_clean_cold_request || (!native_batch.live && !native_batch.read && !native_batch.has_segment && native_batch.next == 0 && native_batch.control == 0 && !native_prepared_result_valid && !native_prepared_record_consumed && !native_prepared_result_read && !consumed_proof_returned && !consumed_proof_requested && !preinput_camera_returned && !camera_ready_viewport.is_valid() && !host_view_camera.is_valid() && !host_view_prepared && !host_view_received && !output_scene_prepared && !scene_cull_prepared && !scene_cull_attempted && !output_roles_pending_v3 && output_acquire_action_ordinal == UINT64_MAX && !output_guard_entered && !output_guard_complete && !staged_predecessor_intent && staged_history_guard == UINT32_MAX && output_guard_upload_bytes == 0 && output_guard_dispatch_cursor == 0 && output_guard_graph_begin == 0 && output_guard_record_serial == 0 && output_source == nullptr && output_source_use == UINT32_MAX && output_first_source_use == UINT32_MAX && output_source_use_count == 0 && output_source_generation == 0 && !output_particles.is_valid() && output_generation == 0 && output_lease == 0 && output_slot == UINT32_MAX && output_read_capacity == 0 && output_read_graph_capacity == 0 && output_read_cursor == 0 && output_preparation_borrower_headroom == 0 && camera_payload_kind == 0 && !output_camera_pending)))) {
			const uint32_t kind = declaration.action_kind;
			request = nullptr;
			declaration = {};
			if (kind == GDEXTENSION_PRODUCTION_DISPATCH_V1) {
				dispatch = {};
			} else if (kind == GDEXTENSION_PRODUCTION_COPY_V1 || kind == GDEXTENSION_PRODUCTION_READBACK_V1) {
				copy = {};
			} else if (kind == GDEXTENSION_PRODUCTION_UPLOAD_V1) {
				upload = {};
			} else {
				dispatch = {};
				copy = {};
				upload = {};
			}
			payload_offset = 0;
			payload_bytes = 0;
			graph_schedule_bound = 0;
			graph_suffix_bound = 0;
			recorded_bytes = 0;
			readback_slot = UINT32_MAX;
			original_append = CheckedRecordAppend{};
			original_append_fact_serial = 0;
			prepared = false;
			dispatch_closure_static_ok = false;
			first_graph = UINT32_MAX;
			last_graph = UINT32_MAX;
			return;
		}
		this->~ProductionActionCell();
		new (this) ProductionActionCell();
	}
};
struct ProductionOutputDemandSnapshot {
	uint32_t capacity = 0, surfaces = 0, view_capacity = 0, read_capacity = 0, surface_capacity = 0;
	uint32_t profile = 1, motion_required = 0;
};
class ProductionUseCell {
	friend class ProductionOutputPreparationScope;
	friend class ProductionRequest;
	friend class ::RendererRD::ExternalOutputOwner;
	friend class Registry;
	friend class ::RenderingDevice;
#ifdef TESTS_ENABLED
	friend class ::TestNativeDisposalAccess;
	friend class ::TestParticleP0DeviceAccess;
	friend struct ::TestProductionRequest::Access;
	friend struct ::TestProductionNativeObserve::Access;
	friend class ::TestProductionResourceUseAccess;
#endif
	ProductionUseCell() = default;
	// Hot fields grouped inside the opening 128B cache line so reserve, PB, PS,
	// and steady-state teardown touch 1 cache line per ProductionUseCell instead of 3.
	ProductionRequest *request = nullptr;
	enum class OutputRole : uint8_t { UNUSED,
		NATIVE_CONSUMER,
		DISPOSAL_GROUP,
		DISPOSAL_MEMBER,
		DISPOSAL_STAGED,
		DISPOSAL_RESERVED };
	OutputRole output_role = OutputRole::UNUSED;
	ProductionOutputPin *output_consumer = nullptr;
	GDExtensionProductionUseV1 declaration = {};
	GDExtensionProductionSetBindingV1 binding = {};
	ProductionResourceUse dependency;
	// Spare resource-use cells may retain one exact native consumer after
	// immutable preparation freezes. Declaration and binding rows stay intact.
	uint64_t output_pin_serial = 0;
	// Exact native owner locator on the ORIGINAL root pin row. Borrow rows
	// remain unlinked. No wrapper/owner address is retained here.
	ProductionOutputOwnerKind output_owner_kind = ProductionOutputOwnerKind::NONE;
	RID output_particles;
	uint64_t output_generation = 0, output_lease = 0;
	uint32_t output_slot = UINT32_MAX;
	// Original generation RT publishes once under Registry after real selection
	// completes. Withdrawal only clears live; no owner field is read by quote.
	ProductionOutputDemandSnapshot output_demand;
	bool output_demand_ready = false;
	std::atomic<bool> output_demand_live{ false };
	uint32_t output_prev = UINT32_MAX, output_next = UINT32_MAX;
	uint32_t disposal_group_prev = UINT32_MAX, disposal_group_next = UINT32_MAX;
	ProductionDisposalUse disposal;
	uint64_t disposal_group_serial = 0, disposal_group_pin_serial = 0;
	uint32_t disposal_group_count = 0, disposal_ordinal = UINT32_MAX;
	uint32_t disposal_group_native_hold_count = 0;
	bool disposal_group_release = false, disposal_group_dropped = false, disposal_group_native_hold = false;
	void reset_fast(bool p_clean_cold_uses = false, bool p_is_decl_slot = false, bool p_is_binding_slot = false) {
		if (likely(output_role == OutputRole::UNUSED && !output_consumer &&
					(p_clean_cold_uses ||
							(!output_pin_serial &&
									output_owner_kind == ProductionOutputOwnerKind::NONE && !output_particles.is_valid() &&
									output_generation == 0 && output_lease == 0 && output_slot == UINT32_MAX &&
									!output_demand_ready && !output_demand_live.load(std::memory_order_relaxed) &&
									output_prev == UINT32_MAX && output_next == UINT32_MAX &&
									disposal_group_prev == UINT32_MAX && disposal_group_next == UINT32_MAX &&
									disposal_group_serial == 0 && disposal_group_pin_serial == 0 &&
									disposal_group_count == 0 && disposal_ordinal == UINT32_MAX &&
									disposal_group_native_hold_count == 0 &&
									!disposal_group_release && !disposal_group_dropped && !disposal_group_native_hold)))) {
			request = nullptr;
			if (!p_is_binding_slot) {
				declaration = {};
			}
			if (!p_is_decl_slot) {
				binding = {};
			}
			if (unlikely(dependency.physical || dependency.request)) {
				dependency.~ProductionResourceUse();
				new (&dependency) ProductionResourceUse();
			}
			return;
		}
		this->~ProductionUseCell();
		new (this) ProductionUseCell();
	}
};
class ProductionReadbackCell {
	friend class Registry;
	friend class ::RenderingDevice;
#ifdef TESTS_ENABLED
	friend struct ::TestProductionRequest::Access;
	friend struct ::TestProductionNativeObserve::Access;
#endif
	ProductionReadbackCell() = default;
	ProductionRequest *request = nullptr;
	ProductionReadbackDeclaration declaration = {};
	ReadbackSourceState source;
	BufferReadbackSourceCapture capture;
	uint64_t bytes_offset = 0;
};
class ProductionGraphCell {
	friend class ProductionRequest;
	friend class Registry;
	friend class ::RenderingDevice;
#ifdef TESTS_ENABLED
	friend struct ::TestProductionRequest::Access;
	friend struct ::TestProductionNativeObserve::Access;
#endif
public:
	static constexpr uint32_t MAX_OUTPUT_READ_TRANSFERS = 32;

private:
	ProductionGraphCell() = default;
	ProductionRequest *request = nullptr;
	RDG::RecordHandle handle;
	GDExtensionProductionFactV2 fact = {};
	uint64_t device_epoch = 0;
	uint32_t device_frame = UINT32_MAX;
	uint32_t output_read_transfer_count = 0;
	uint32_t action_next_graph = UINT32_MAX, first_native = UINT32_MAX, last_native = UINT32_MAX;
	bool pending = false;
	bool output_read = false; // Actual native read graph; no shader recipe credit.
	BufferUploadSourceSegment captured;
	// Cold fields placed at the tail so capture/seal/issue touch only the hot prefix.
	ProductionNativeBatchCell native_batch;
	struct OutputReadTransfer {
		uint64_t operation = 0;
		uint32_t worker = UINT32_MAX;
		bool pending = false;
	};
	OutputReadTransfer output_read_transfers[MAX_OUTPUT_READ_TRANSFERS];
	_FORCE_INLINE_ void init_fast(ProductionRequest *p_request) {
		request = p_request;
		handle = RDG::RecordHandle();
		fact = {};
		device_epoch = 0;
		device_frame = UINT32_MAX;
		output_read_transfer_count = 0;
		action_next_graph = UINT32_MAX;
		first_native = UINT32_MAX;
		last_native = UINT32_MAX;
		pending = false;
		output_read = false;
		native_batch.next = 0;
		native_batch.control = 0;
		native_batch.live = false;
		native_batch.read = false;
		native_batch.has_segment = false;
	}
	_FORCE_INLINE_ void init_captured_fast(ProductionRequest *p_request, const RDG::RecordHandle &p_handle, uint32_t p_dev_frame, uint64_t p_dev_epoch, uint64_t p_ordinal, uint64_t p_canonical_subop, uint32_t p_recipe_substep, bool p_native_batch_enabled = false) {
		request = p_request;
		handle = p_handle;
		fact = {};
		fact.action_ordinal = p_ordinal;
		fact.canonical_suboperation = p_canonical_subop;
		fact.source_recipe_substep = p_recipe_substep;
		fact.graph_instance = p_handle.graph_instance;
		fact.graph_frame = p_handle.graph_frame;
		fact.graph_kind = p_handle.kind;
		fact.graph_index = p_handle.index;
		fact.graph_offset = p_handle.offset;
		fact.command_slot = UINT32_MAX;
		fact.membership_parent = UINT32_MAX;
		fact.phase = 1;
		device_epoch = p_dev_epoch;
		device_frame = p_dev_frame;
		output_read_transfer_count = 0;
		action_next_graph = UINT32_MAX;
		first_native = UINT32_MAX;
		last_native = UINT32_MAX;
		pending = true;
		output_read = false;
		if (unlikely(p_native_batch_enabled)) {
			native_batch.next = 0;
			native_batch.control = 0;
			native_batch.live = false;
			native_batch.read = false;
			native_batch.has_segment = false;
		}
	}
	_FORCE_INLINE_ void reset_fast() {
		if (likely(output_read_transfer_count == 0u && !native_batch.live && !native_batch.read && !native_batch.has_segment &&
					native_batch.next == 0ull && native_batch.control == 0ull)) {
			request = nullptr;
			handle = RDG::RecordHandle();
			fact = {};
			device_epoch = 0;
			device_frame = UINT32_MAX;
			action_next_graph = UINT32_MAX;
			first_native = UINT32_MAX;
			last_native = UINT32_MAX;
			pending = false;
			output_read = false;
			captured = BufferUploadSourceSegment{};
			return;
		}
		new (this) ProductionGraphCell();
	}
};
class ProductionNativeCell {
	friend class ProductionRequest;
	friend class Registry;
	friend class ::RenderingDevice;
#ifdef TESTS_ENABLED
	friend struct ::TestProductionRequest::Access;
	friend struct ::TestProductionNativeObserve::Access;
#endif
	ProductionNativeCell() { fact.membership_parent = UINT32_MAX; }
	ProductionRequest *request = nullptr;
	NativeSourceMember member;
	// Only original source capture populates these rows; no public numeric writer.
	// Aliases retain each membership edge but only the first cell owns a ref.
	GDExtensionProductionFactV2 fact = {};
	NativeSourceObservation observation;
	uint32_t owner_index = UINT32_MAX;
	uint32_t graph_next_native = UINT32_MAX;
	Error release_error = OK;
};
class ProductionReturnCell {
	friend class Registry;
	friend class ::RenderingDevice;
#ifdef TESTS_ENABLED
	friend struct ::TestProductionRequest::Access;
	friend struct ::TestProductionNativeObserve::Access;
#endif
	ProductionReturnCell() = default;
	ProductionRequest *request = nullptr;
	uint64_t serial = 0;
	bool pending = false;
	void reset_fast() {
		request = nullptr;
		serial = 0;
		pending = false;
	}
};
class ProductionCaptureCell {
	friend class Registry;
	friend class ::RenderingDevice;
#ifdef TESTS_ENABLED
	friend struct ::TestProductionRequest::Access;
	friend struct ::TestProductionNativeObserve::Access;
#endif
	ProductionCaptureCell() = default;
	ProductionRequest *request = nullptr;
	uint64_t graph_instance = 0, frame_epoch = 0;
	uint32_t command_slot = UINT32_MAX, first_native = UINT32_MAX;
};
// Core-owned maintenance only; this is not an extension ABI or execution grant.
enum class ProductionControlKind : uint32_t { OBSERVE,
	CANCEL,
	RELEASE,
	STORAGE_CREATE,
	SET_CREATE,
	RASTER_CREATE,
	RECORD };
enum class ProductionControlState : uint32_t { OWNER_CONSUMED,
	PENDING,
	QUEUED,
	EXECUTING,
	RETURNED };
struct ProductionControlInput {
	uint64_t request_serial;
	uint64_t record_generation;
	ProductionControlKind kind;
	GDExtensionProductionServiceBudgetV1 budget;
	uint32_t resource_slot;
	bool release_owner_only = false; // Immutable local owner continuation, never an RT ACK.
	bool predecessor_bind = false, predecessor_staged = false;
	GDExtensionProductionOutputPredecessorV2 predecessor = {};
	GDExtensionProductionOutputPrepareV1 predecessor_prepare = {};
	// Charged with the original fixed control cell; no second queue or owner.
	uint32_t consumed_operation = 0; // 1 borrow, 2 return, both original OBSERVE.
	uint64_t consumed_action_ordinal = UINT64_MAX;
	GDExtensionOutputConsumedProofRefV2 consumed_expected = {};
	bool output_cancel = false; // Same original SLOT cleanup RECORD; never append authority.
};
struct ProductionServiceUsage {
	uint32_t controls, receipts, passes;
};
enum class ProductionRecordPause : uint32_t { NONE,
	SCOPE_RETURN,
	APPEND_LIMIT,
	UPLOAD_PREFIX };
// One immutable native-generation closure per dispatched original owner turn.
// This is charged with ProductionRequest, not a public Poll DTO or E05/U09 ACK.
// Source counters describe only this exact root request, never other requests.
struct ProductionOutputGenerationResult {
	uint64_t registry_instance, request_serial, control_serial, root_serial;
	uint64_t particles, generation;
	GDExtensionProductionReportV2 root_source;
	uint32_t unused_slots, returned_slots;
	bool native_released;
};
struct ProductionControlOutput {
	uint64_t request_serial;
	uint64_t control_serial;
	GDExtensionDeviceSessionResultV1 result;
	GDExtensionProductionReportV2 report;
	GDExtensionProductionSegmentV2 segment;
	GDExtensionProductionAppendV2 append;
	ProductionRecordPause record_pause;
	ProductionServiceUsage service_usage;
	ProductionOutputGenerationResult output_generation;
	GDExtensionOutputConsumedProofV2 consumed_proof;
	bool consumed_result = false;
	// Owner reference return is distinct from the immutable RT result.
	GDExtensionDeviceSessionResultV1 owner_return;
	ProductionServiceUsage owner_usage;
};
// Kept in the original fixed control cell, including after owner consumption.
struct ProductionRecordHistory {
	GDExtensionDeviceSessionResultV1 last_schedule_result = {};
	bool schedule_attempted = false;
	bool queue_possible = false;
	bool admitted = false;
	bool schedule_result_valid = false;
	bool control_effect_entered = false;
	bool control_append_entered = false;
};
struct ProductionControlCell {
	ProductionRecordHistory record_history;
	ProductionControlInput input;
	ProductionControlOutput output;
	uint64_t serial;
	ProductionControlState state;
	bool scene_waiting = false;
};
struct ProductionGraphHandleKey {
	uint64_t graph_instance = 0;
	uint64_t graph_frame = 0;
	uint32_t kind = 0;
	uint32_t index = 0;
	uint32_t offset = 0;
	bool operator==(const ProductionGraphHandleKey &p_other) const {
		return graph_instance == p_other.graph_instance &&
				graph_frame == p_other.graph_frame &&
				kind == p_other.kind &&
				index == p_other.index &&
				offset == p_other.offset;
	}
};

struct ProductionGraphHandleKeyHasher {
	static uint32_t hash(const ProductionGraphHandleKey &p_key) {
		uint32_t h = hash_murmur3_one_64(p_key.graph_instance);
		h = hash_murmur3_one_64(p_key.graph_frame, h);
		h = hash_murmur3_one_32(p_key.kind, h);
		h = hash_murmur3_one_32(p_key.index, h);
		h = hash_murmur3_one_32(p_key.offset, h);
		return hash_fmix32(h);
	}
};

struct ProductionNativeOwnerKey {
	uint64_t serial = 0;
	uint64_t queue_index = 0;
	uint64_t completion_serial = 0;
	bool operator==(const ProductionNativeOwnerKey &p_other) const {
		return serial == p_other.serial &&
				queue_index == p_other.queue_index &&
				completion_serial == p_other.completion_serial;
	}
};

struct ProductionNativeOwnerKeyHasher {
	static uint32_t hash(const ProductionNativeOwnerKey &p_key) {
		uint32_t h = hash_murmur3_one_64(p_key.serial);
		h = hash_murmur3_one_64(p_key.queue_index, h);
		h = hash_murmur3_one_64(p_key.completion_serial, h);
		return hash_fmix32(h);
	}
};

class ProductionRequest {
	friend class ProductionAttachment;
	friend class ProductionOutputPreparationScope;
	friend class Registry;
	friend class ::RendererRD::ExternalOutputOwner;
	friend class ::RenderingDevice;
#ifdef TESTS_ENABLED
	friend class ::TestNativeDisposalAccess;
	friend class ::TestParticleP0DeviceAccess;
	friend struct ::TestProductionRequest::Access;
	friend struct ::TestProductionNativeObserve::Access;
	friend class ::TestProductionResourceUseAccess;
#endif
	ProductionRequest() = default;
	ProductionAttachment *attachment = nullptr;
	uint64_t serial = 0;
	uint32_t active_list_index = UINT32_MAX;
	GDExtensionProductionOperationV1 operation = {};
	uint32_t contract_version = 1;
	bool native_prepared_executor = false;
	bool native_batch_enabled = false;
	uint64_t native_batch_control = 0, native_batch_head = 0, native_batch_tail = 0, native_batch_read_cursor = 0;
	bool native_batch_read_started = false, native_batch_continue = false;
	uint64_t native_batch_pending_ack = 0, native_batch_last_ack_revision = 0;
	bool native_static_sealed = false; // Structural validation and schedule pricing completed before draw.
	uint64_t native_staged_anchor = UINT64_MAX;
	// Exactly one WithoutPrevious fallback, stored in the paid spare action
	// cells [action_count,2*action_count). These are preparation, never actions.
	bool native_history_fallback = false, native_history_selected = false;
	bool native_history_used_fallback = false;
	GDExtensionProductionOutputPlanV1 native_history_fallback_plan{};
	bool native_history_static_prepared = false, native_history_has_tuple = false;
	GDExtensionProductionOutputHistoryStaticV2 native_history_static{};
	GDExtensionProductionOutputHistoryStateV2 native_history_state{};
	GDExtensionOutputCameraV1 native_history_previous_camera{};
	uint64_t native_history_previous_present = 0, native_history_previous_epoch = 0;
	uint64_t native_camera_uploads[3] = { UINT64_MAX, UINT64_MAX, UINT64_MAX };
	uint32_t native_camera_needs_inverse = 0;
	GDExtensionProductionServiceBudgetV1 native_stage_budget = {};
	uint64_t native_stage_latched_deadline_micros = 0;
	uint64_t native_stage_budget_duration_us = 0;
	uint64_t native_stage_slice_deadline_micros = 0;
	uint64_t native_stage_slice_capture_ordinal = 0;
	uint32_t native_stage_slice_view_id = 0;
	uint64_t native_stage_slice_view_epoch = 0;
	uint32_t native_stage_deferral_count = 0;
	uint64_t native_stage_control = 0;
	uint32_t native_stage_controls_used = 0, native_stage_passes_used = 0, native_stage_receipts_used = 0;
	uint32_t native_prepared_unread = 0;
	GDExtensionProductionCapacityV1 capacity = {};
	ProductionActionCell *actions = nullptr;
	MaterialQualificationState *material_qualifications = nullptr;
	ProductionResourceSlot *resources = nullptr;
	ProductionUseCell *uses = nullptr;
	ProductionReadbackCell *readbacks = nullptr;
	ProductionGraphCell *graphs = nullptr;
	ProductionNativeCell *natives = nullptr;
	ProductionReturnCell *returns = nullptr;
	ProductionCaptureCell *commands = nullptr, *frames = nullptr;
	uint32_t action_count = 0, resource_count = 0, use_count = 0, readback_count = 0;
	uint32_t binding_used = 0;
	uint32_t natives_offset = 0;
	size_t natives_owned_mmap_bytes = 0;
	bool natives_owned = false;
	uint64_t payload_offset = 0, readback_offset = 0, payload_used = 0;
	uint32_t command_count = 0, frame_count = 0;
	uint64_t revision = 1;
	uint32_t graph_count = 0, native_count = 0;
	bool lazy_top_cells = false;
	uint32_t graphs_touched_hwm = 0;
	uint32_t pending_seal_graph_begin = 0;
	uint32_t pending_issue_graph_begin = 0;
	uint32_t pending_graph_count = 0;
	uint32_t pending_resource_transfer_count = 0;
	bool has_incoming_readbacks = false;
	bool has_guarded_output_action = false;
	// Sticky cold-feature flags for O(1) teardown/reset fast paths (never cleared until request reset).
	bool has_native_output_action = false;
	bool has_output_alias_or_metadata = false;
	bool has_created_non_set_resource = false;
	bool ever_had_transfer = false;
	bool ever_had_material_qualification = false;
	bool ever_had_output_predecessor = false;
	bool ever_had_scene_action = false;
	bool has_record_ring_set1 = false;
	uint32_t material_qualification_action_count = 0;
	uint32_t material_qualification_constructed_count = 0;
	uint32_t creating_set_count = 0;
	void set_slot_creating(ProductionResourceSlot &p_slot, bool p_creating) {
		p_slot.creating = p_creating;
		if (p_slot.declaration.resource_kind == GDEXTENSION_PRODUCTION_SET_V1) {
			if (p_creating) {
				if (!p_slot.creating_set_counted) {
					p_slot.creating_set_counted = true;
					++creating_set_count;
				}
			} else if (p_slot.creating_set_counted) {
				p_slot.creating_set_counted = false;
				CRASH_COND(!creating_set_count);
				--creating_set_count;
			}
		}
	}
	static constexpr uint32_t GRAPH_LOOKUP_LINEAR_THRESHOLD = 8u;
	HashMap<ProductionGraphHandleKey, uint32_t, ProductionGraphHandleKeyHasher> graph_handle_index;
	bool graph_mono_active = false;
	uint8_t graph_mono_kind_seen = 0;
	uint64_t graph_mono_instance = 0;
	uint64_t graph_mono_frame = 0;
	uint64_t graph_mono_kind_max[8] = {};
	uint32_t find_graph_by_handle(const RDG::RecordHandle &p_handle) const {
		if (graph_count == 0) {
			return UINT32_MAX;
		}
		if (graph_mono_active && p_handle.kind < 8u &&
				p_handle.graph_instance == graph_mono_instance &&
				p_handle.graph_frame == graph_mono_frame) {
			const uint64_t ord = (uint64_t(p_handle.index) << 32) | uint64_t(p_handle.offset);
			if ((graph_mono_kind_seen & (1u << p_handle.kind)) == 0u || ord > graph_mono_kind_max[p_handle.kind]) {
				return UINT32_MAX;
			}
		}
		if (!graph_handle_index.is_empty()) {
			const ProductionGraphHandleKey key{ p_handle.graph_instance, p_handle.graph_frame, p_handle.kind, p_handle.index, p_handle.offset };
			if (const uint32_t *idx = graph_handle_index.getptr(key)) {
				if (*idx < graph_count) {
					const auto &old = graphs[*idx];
					if (old.handle.graph_instance == p_handle.graph_instance && old.handle.graph_frame == p_handle.graph_frame && old.handle.kind == p_handle.kind && old.handle.index == p_handle.index && old.handle.offset == p_handle.offset) {
						return *idx;
					}
				}
			}
			return UINT32_MAX;
		}
		for (uint32_t i = 0; i < graph_count; ++i) {
			const auto &old = graphs[i];
			if (old.handle.graph_instance == p_handle.graph_instance && old.handle.graph_frame == p_handle.graph_frame && old.handle.kind == p_handle.kind && old.handle.index == p_handle.index && old.handle.offset == p_handle.offset) {
				return i;
			}
		}
		return UINT32_MAX;
	}
	void index_graph_handle(uint32_t p_graph_index, const RDG::RecordHandle &p_handle) {
		if (p_graph_index == 0) {
			if (!graph_handle_index.is_empty()) {
				graph_handle_index.clear();
			}
			if (p_handle.kind < 8u) {
				graph_mono_active = true;
				graph_mono_instance = p_handle.graph_instance;
				graph_mono_frame = p_handle.graph_frame;
				graph_mono_kind_seen = uint8_t(1u << p_handle.kind);
				graph_mono_kind_max[p_handle.kind] = (uint64_t(p_handle.index) << 32) | uint64_t(p_handle.offset);
				return;
			}
			graph_mono_active = false;
			graph_mono_kind_seen = 0;
		} else if (graph_mono_active) {
			if (p_handle.kind < 8u &&
					p_handle.graph_instance == graph_mono_instance &&
					p_handle.graph_frame == graph_mono_frame) {
				const uint64_t ord = (uint64_t(p_handle.index) << 32) | uint64_t(p_handle.offset);
				const uint8_t bit = uint8_t(1u << p_handle.kind);
				if ((graph_mono_kind_seen & bit) == 0u || ord > graph_mono_kind_max[p_handle.kind]) {
					graph_mono_kind_seen |= bit;
					graph_mono_kind_max[p_handle.kind] = ord;
					return;
				}
			}
			// Non-monotonic or cross-frame handle arrived: materialize HashMap lazily.
			graph_mono_active = false;
			if (graphs && graph_count > GRAPH_LOOKUP_LINEAR_THRESHOLD) {
				for (uint32_t i = 0; i < graph_count; ++i) {
					const auto &h = graphs[i].handle;
					graph_handle_index.insert({ h.graph_instance, h.graph_frame, h.kind, h.index, h.offset }, i);
				}
				return;
			}
		}
		if (!graph_handle_index.is_empty()) {
			graph_handle_index.insert({ p_handle.graph_instance, p_handle.graph_frame, p_handle.kind, p_handle.index, p_handle.offset }, p_graph_index);
		} else if (graph_count > GRAPH_LOOKUP_LINEAR_THRESHOLD && graphs) {
			for (uint32_t i = 0; i < graph_count; ++i) {
				const auto &h = graphs[i].handle;
				graph_handle_index.insert({ h.graph_instance, h.graph_frame, h.kind, h.index, h.offset }, i);
			}
		}
	}
	static constexpr uint32_t NATIVE_OWNER_INLINE_CAP = 64;
	static constexpr uint32_t NATIVE_OWNER_MAP_THRESHOLD = 8u;
	uint32_t native_owner_indices[NATIVE_OWNER_INLINE_CAP] = {};
	uint32_t native_owner_count = 0;
	bool native_owners_overflowed = false;
	HashMap<ProductionNativeOwnerKey, uint32_t, ProductionNativeOwnerKeyHasher> native_owner_map;
	uint32_t find_native_owner_by_source(uint64_t p_serial, uint64_t p_queue_index, uint64_t p_completion_serial) const {
		if (!native_owner_map.is_empty()) {
			if (const uint32_t *idx = native_owner_map.getptr({ p_serial, p_queue_index, p_completion_serial })) {
				if (*idx < native_count) {
					const auto &old = natives[*idx];
					if (old.member.source.serial == p_serial && old.member.source.queue_index == p_queue_index && old.member.source.completion_serial == p_completion_serial) {
						return *idx;
					}
				}
			}
			return UINT32_MAX;
		}
		for (uint32_t k = 0; k < native_owner_count; ++k) {
			const uint32_t idx = native_owner_indices[k];
			if (idx < native_count) {
				const auto &old = natives[idx];
				if (old.member.source.serial == p_serial && old.member.source.queue_index == p_queue_index && old.member.source.completion_serial == p_completion_serial) {
					return idx;
				}
			}
		}
		return UINT32_MAX;
	}
	void note_native_owner(uint32_t index) {
		if (native_owner_count < NATIVE_OWNER_INLINE_CAP) {
			native_owner_indices[native_owner_count++] = index;
		} else {
			native_owners_overflowed = true;
		}
		if (natives && index < capacity.native_memberships) {
			if (!native_owner_map.is_empty()) {
				const auto &src = natives[index].member.source;
				native_owner_map.insert({ uint64_t(src.serial), uint64_t(src.queue_index), uint64_t(src.completion_serial) }, index);
			} else if (native_owners_overflowed || native_owner_count > NATIVE_OWNER_MAP_THRESHOLD) {
				for (uint32_t k = 0; k < native_owner_count; ++k) {
					const uint32_t oi = native_owner_indices[k];
					if (oi < capacity.native_memberships) {
						const auto &src = natives[oi].member.source;
						native_owner_map.insert({ uint64_t(src.serial), uint64_t(src.queue_index), uint64_t(src.completion_serial) }, oi);
					}
				}
				if (native_owners_overflowed) {
					const auto &src = natives[index].member.source;
					native_owner_map.insert({ uint64_t(src.serial), uint64_t(src.queue_index), uint64_t(src.completion_serial) }, index);
				}
			}
		}
	}
	uint32_t observe_cursor = 0, release_cursor = 0;
	// Original request's RT readiness fact, not completion of owner references.
	struct ReleaseReady {
		uint64_t request_serial = 0, control_serial = 0, revision = 0;
		uint64_t record_generation = 0, device_epoch = 0, next_pin_serial = 0;
		uint32_t native_count = 0, graph_count = 0;
	} release_ready;
	bool source_device_lost = false, release_started = false;
	uint32_t capture_inflight = 0;
	uint32_t continuation_inflight = 0;
	// One fixed mailbox per request, included by sizeof(ProductionRequest) in
	// the checked arena Quote. Never aliases retained payload or return cells.
	ProductionControlCell control = {};
	// Only an original inactive-to-active maintenance call owns this cursor.
	uint64_t maintenance_serial = 0;
	uint32_t retire_cursor = 0;
	uint64_t next_control_serial = 1;
	uint64_t next_output_pin_serial = 1;
	uint32_t output_owner_head = UINT32_MAX, output_owner_cursor = UINT32_MAX;
	uint32_t disposal_group_head = UINT32_MAX;
	uint32_t disposal_use_high_water = 0;
	uint32_t uses_touched_hwm = 0;
	uint32_t output_pin_search_cursor = 0;
	uint32_t output_consumer_count = 0;
	uint64_t next_disposal_group_serial = 1;
	void set_use_output_consumer(ProductionUseCell &p_cell, ProductionOutputPin *p_pin) {
		if (p_pin != nullptr && p_cell.output_consumer == nullptr) {
			++output_consumer_count;
		} else if (p_pin == nullptr && p_cell.output_consumer != nullptr) {
			CRASH_COND(!output_consumer_count);
			--output_consumer_count;
		}
		p_cell.output_consumer = p_pin;
	}
	void note_use_touched(uint32_t index) {
		if (index + 1 > uses_touched_hwm) {
			uses_touched_hwm = index + 1;
		}
	}
	void note_output_pin_freed(uint32_t index) {
		if (output_pin_search_cursor == 0 || index < output_pin_search_cursor) {
			output_pin_search_cursor = index;
		}
	}
	uint32_t find_unused_output_pin_cell(bool require_no_disposal_group) {
		const uint32_t begin = use_count + binding_used;
		const uint32_t cap = capacity.resource_uses;
		if (begin >= cap) {
			return UINT32_MAX;
		}
		uint32_t start = output_pin_search_cursor;
		if (start < begin || start >= cap) {
			start = begin;
		}
		const auto is_free = [&](uint32_t idx) -> bool {
			const auto &cell = uses[idx];
			return cell.request == this && !cell.dependency.physical &&
					cell.output_role == ProductionUseCell::OutputRole::UNUSED &&
					!cell.output_consumer && !cell.output_pin_serial &&
					(!require_no_disposal_group || !cell.disposal_group_serial);
		};
		for (uint32_t i = start; i < cap; ++i) {
			if (is_free(i)) {
				output_pin_search_cursor = (i + 1 < cap) ? (i + 1) : begin;
				return i;
			}
		}
		for (uint32_t i = begin; i < start; ++i) {
			if (is_free(i)) {
				output_pin_search_cursor = (i + 1 < cap) ? (i + 1) : begin;
				return i;
			}
		}
		return UINT32_MAX;
	}
	void note_use_touched_end(uint32_t end) {
		if (end > uses_touched_hwm) {
			uses_touched_hwm = end;
		}
	}
	uint32_t uses_touched_end() const {
		const uint32_t base_end = (use_count <= capacity.resource_uses && binding_used <= capacity.resource_uses - use_count)
				? (use_count + binding_used)
				: capacity.resource_uses;
		return MIN(MAX(base_end, MAX(disposal_use_high_water, uses_touched_hwm)), capacity.resource_uses);
	}
	void note_disposal_use_index(uint32_t index) {
		if (index + 1 > disposal_use_high_water) {
			disposal_use_high_water = index + 1;
		}
		note_use_touched(index);
	}
	void link_disposal_group(uint32_t index) {
		auto &g = uses[index];
		g.disposal_group_prev = UINT32_MAX;
		g.disposal_group_next = disposal_group_head;
		if (disposal_group_head != UINT32_MAX) {
			uses[disposal_group_head].disposal_group_prev = index;
		}
		disposal_group_head = index;
		note_disposal_use_index(index);
	}
	void unlink_disposal_group(uint32_t index) {
		auto &g = uses[index];
		if (g.disposal_group_prev != UINT32_MAX) {
			uses[g.disposal_group_prev].disposal_group_next = g.disposal_group_next;
		} else if (disposal_group_head == index) {
			disposal_group_head = g.disposal_group_next;
		}
		if (g.disposal_group_next != UINT32_MAX) {
			uses[g.disposal_group_next].disposal_group_prev = g.disposal_group_prev;
		}
		g.disposal_group_prev = UINT32_MAX;
		g.disposal_group_next = UINT32_MAX;
	}
	bool frozen = false, cancelled = false, effects_pending = false;
	bool compute_list_open = false;
	uint32_t dispatch_barrier_epoch = 1;
	bool draw_list_open = false;
	bool raster_started = false;
	// Monotonic across every control; empty later RECORDs cannot erase effects.
	bool native_effect_entered = false;
	// Resource allocation/retirement alone does not enter business append.
	bool append_effect_entered = false;
	// Independent typed raster declaration retained with the accepted request
	// arena. It does not alias qualification or dispatch ownership.
	GDExtensionProductionRasterActionV1 raster_action = {};
	GDExtensionProductionRasterPrepareV1 raster_prepare_origin = {};
	uint64_t raster_prepare_control = 0;
	uint32_t raster_prepare_phase = 0;
	bool raster_shader_retire_ready = false;
	bool raster_reserved = false;
	bool guarded_schedule_required() const;
	uint32_t next_action = 0;
	uint32_t native_workers_bound = 0;
	GDExtensionProductionSegmentV2 segment = {};
	uint64_t acknowledged_segment = 0;
	uint32_t segment_graph_begin = 0, segment_action_begin = 0;
	RID scene_target_viewport;
	// No numeric field or DTO populates original scope/window/K03 authority.
};
// Normalize a binding byte range against its backing buffer size.
// Returns false if the range overflows or has an invalid non-zero offset with unknown/whole size.
// Full-buffer and unknown-size (0 / UINT64_MAX) ranges normalize to (0, 0) conservatively.
static _FORCE_INLINE_ bool normalize_persistent_set_range(uint64_t p_offset, uint64_t p_bytes, uint64_t p_buffer_size, uint64_t &r_offset, uint64_t &r_size) {
	if (p_offset == 0ull && (p_bytes == 0ull || p_bytes == UINT64_MAX || (p_buffer_size > 0ull && p_bytes == p_buffer_size))) {
		r_offset = 0ull;
		r_size = 0ull;
		return true;
	}
	if (p_bytes == 0ull || p_bytes == UINT64_MAX) {
		return false;
	}
	if (p_bytes > UINT64_MAX - p_offset) {
		return false;
	}
	if (p_buffer_size > 0ull && (p_offset > p_buffer_size || p_bytes > p_buffer_size - p_offset)) {
		return false;
	}
	r_offset = p_offset;
	r_size = p_bytes;
	return true;
}

static _FORCE_INLINE_ bool wave_ranges_overlap(uint64_t p_off_a, uint64_t p_size_a, uint64_t p_off_b, uint64_t p_size_b) {
	if (p_size_a == 0ull || p_size_b == 0ull || p_size_a == UINT64_MAX || p_size_b == UINT64_MAX ||
			p_size_a > UINT64_MAX - p_off_a || p_size_b > UINT64_MAX - p_off_b) {
		return true;
	}
	return p_off_a < (p_off_b + p_size_b) && p_off_b < (p_off_a + p_size_a);
}

struct PersistentSetBindingKey {
	uint32_t binding = 0;
	uint64_t rid = 0;
	uint64_t backing_serial = 0;
	uint64_t offset = 0;
	uint64_t size = 0; // 0 == whole buffer (conservative).
	bool operator==(const PersistentSetBindingKey &p_other) const {
		return binding == p_other.binding && rid == p_other.rid && backing_serial == p_other.backing_serial &&
				offset == p_other.offset && size == p_other.size;
	}
};

struct PersistentSetKey {
	static constexpr uint32_t INLINE_CAP = 16u;
	uint64_t shader_rid = 0;
	uint64_t shader_serial = 0;
	mutable uint64_t cached_hash64 = 0;
	uint32_t shader_set = 0;
	uint32_t binding_count = 0;
	PersistentSetBindingKey inline_bindings[INLINE_CAP] = {}; // Sorted ascending by binding.
	LocalVector<PersistentSetBindingKey> overflow_bindings; // Only used when binding_count > INLINE_CAP.

	static _FORCE_INLINE_ uint64_t hash_begin(uint64_t p_shader_rid, uint64_t p_shader_serial, uint32_t p_shader_set, uint32_t p_binding_count) {
		return p_shader_rid ^ (p_shader_serial * 0x9e3779b97f4a7c15ull) ^ (uint64_t(p_shader_set) << 32) ^ uint64_t(p_binding_count);
	}
	static _FORCE_INLINE_ uint64_t hash_mix_binding(uint64_t p_h, uint32_t p_binding, uint64_t p_rid, uint64_t p_backing_serial, uint64_t p_offset = 0ull, uint64_t p_size = 0ull) {
		uint64_t k = p_rid ^ (p_backing_serial * 0xbf58476d1ce4e5b9ull) ^ (uint64_t(p_binding) * 0x94d049bb133111ebull);
		if (unlikely(p_offset != 0ull || p_size != 0ull)) {
			k ^= (p_offset * 0xd6e8feb86659fd93ull) ^ (p_size * 0xa0761d6478bd642full);
		}
		return p_h ^ (k + 0x9e3779b97f4a7c15ull + (p_h << 6) + (p_h >> 2));
	}
	static _FORCE_INLINE_ uint64_t hash_finish(uint64_t p_h) {
		p_h ^= p_h >> 33;
		p_h *= 0xff51afd7ed558ccdull;
		p_h ^= p_h >> 33;
		return p_h ? p_h : 1ull;
	}
	_FORCE_INLINE_ uint64_t get_hash64() const {
		if (likely(cached_hash64 != 0ull)) {
			return cached_hash64;
		}
		uint64_t h = hash_begin(shader_rid, shader_serial, shader_set, binding_count);
		const uint32_t n = binding_count;
		const PersistentSetBindingKey *b = data();
		for (uint32_t i = 0; i < n; ++i) {
			h = hash_mix_binding(h, b[i].binding, b[i].rid, b[i].backing_serial, b[i].offset, b[i].size);
		}
		cached_hash64 = hash_finish(h);
		return cached_hash64;
	}
	_FORCE_INLINE_ uint32_t size() const { return binding_count; }
	_FORCE_INLINE_ const PersistentSetBindingKey *data() const {
		return binding_count <= INLINE_CAP ? inline_bindings : overflow_bindings.ptr();
	}
	_FORCE_INLINE_ PersistentSetBindingKey *data() {
		return binding_count <= INLINE_CAP ? inline_bindings : overflow_bindings.ptr();
	}
	_FORCE_INLINE_ void clear_bindings() {
		binding_count = 0;
		cached_hash64 = 0;
		if (unlikely(!overflow_bindings.is_empty())) {
			overflow_bindings.clear();
		}
	}
	_FORCE_INLINE_ PersistentSetBindingKey *prepare_bindings(uint32_t p_count) {
		binding_count = p_count;
		cached_hash64 = 0;
		if (likely(p_count <= INLINE_CAP)) {
			if (unlikely(!overflow_bindings.is_empty())) {
				overflow_bindings.clear();
			}
			return inline_bindings;
		}
		overflow_bindings.resize(p_count);
		return overflow_bindings.ptr();
	}
	bool operator==(const PersistentSetKey &p_other) const {
		if (shader_rid != p_other.shader_rid || shader_serial != p_other.shader_serial || shader_set != p_other.shader_set || binding_count != p_other.binding_count) {
			return false;
		}
		const PersistentSetBindingKey *a = data();
		const PersistentSetBindingKey *b = p_other.data();
		for (uint32_t i = 0; i < binding_count; ++i) {
			if (!(a[i] == b[i])) {
				return false;
			}
		}
		return true;
	}
};

struct PersistentSetKeyHasher {
	static uint32_t hash(const PersistentSetKey &p_key) {
		const uint64_t h = p_key.get_hash64();
		return uint32_t(h ^ (h >> 32));
	}
};

struct PersistentSetEntry {
	// Hot lookup/hit fields grouped in the opening cache lines so 500+ persistent
	// set hits per batch touch 2-4 cache lines instead of 9-10 across ~4.5 MB.
	uint64_t serial = 0;
	RID rid;
	void *cached_uniform_set = nullptr;
	uint64_t cached_shader_rid = 0;
	uint32_t cached_set_format = 0;
	bool cached_set_fast_valid = false;
	bool evicted = false;
	bool in_lru = false;
	bool retire_enqueued = false;
	uint32_t pin_count = 0;
	uint64_t last_used_tick = 0;
	uint64_t last_used_frame = 0;
	QualificationPhysicalReturn physical;
	PersistentSetKey key;
	// Cold eviction/reap fields at the tail.
	LocalVector<QualificationPhysicalReturn *> dependencies;
	LocalVector<uint32_t> dep_bucket_indices;
	LocalVector<uint64_t> external_rids; // Non-qualification RD RIDs (e.g. scene depth meta/depth/normal) for eviction before free_rid.
	LocalVector<uint32_t> external_rid_bucket_indices;
	PersistentSetEntry *lru_prev = nullptr;
	PersistentSetEntry *lru_next = nullptr;
	uint32_t list_index = UINT32_MAX;
	uint32_t pending_reap_index = UINT32_MAX;
};

// Compact flat open-addressed lookup table for persistent UniformSet cache.
// Stores 16 bytes/slot (hash64 + entry*) instead of heap HashMapElement nodes
// duplicating 432-byte PersistentSetKey copies (~12x smaller footprint, 1 chase).
struct PersistentSetTable {
	struct Slot {
		uint64_t hash64 = 0;
		PersistentSetEntry *entry = nullptr;
	};
	static _FORCE_INLINE_ PersistentSetEntry *tombstone() {
		return reinterpret_cast<PersistentSetEntry *>(uintptr_t(1));
	}
	LocalVector<Slot> slots;
	uint32_t mask = 0;
	uint32_t live_count = 0;
	uint32_t used_count = 0;

	_FORCE_INLINE_ uint32_t size() const { return live_count; }
	_FORCE_INLINE_ bool is_empty() const { return live_count == 0; }
	void clear() {
		for (uint32_t i = 0; i < slots.size(); ++i) {
			slots[i] = Slot{};
		}
		live_count = 0;
		used_count = 0;
	}
	void rehash(uint32_t p_new_cap) {
		LocalVector<Slot> next;
		next.resize(p_new_cap);
		for (uint32_t i = 0; i < p_new_cap; ++i) {
			next[i] = Slot{};
		}
		const uint32_t next_mask = p_new_cap - 1u;
		PersistentSetEntry *const tomb = tombstone();
		for (uint32_t i = 0; i < slots.size(); ++i) {
			PersistentSetEntry *e = slots[i].entry;
			if (!e || e == tomb) {
				continue;
			}
			const uint64_t h = slots[i].hash64;
			uint32_t pos = uint32_t(h ^ (h >> 32)) & next_mask;
			while (next[pos].entry != nullptr) {
				pos = (pos + 1u) & next_mask;
			}
			next[pos] = { h, e };
		}
		slots = std::move(next);
		mask = next_mask;
		used_count = live_count;
	}
	_FORCE_INLINE_ void prefetch_slot(uint64_t p_hash64) const {
#if defined(__GNUC__) || defined(__clang__)
		if (likely(live_count != 0u && !slots.is_empty())) {
			const uint32_t pos = uint32_t(p_hash64 ^ (p_hash64 >> 32)) & mask;
			__builtin_prefetch(&slots.ptr()[pos], 0, 1);
		}
#else
		(void)p_hash64;
#endif
	}
	// Stage B probe for software-pipelined batch lookups: returns the first
	// entry whose 64-bit hash matches p_hash64 (at ~0% false positive rate)
	// and outputs the slot index so Stage C can verify exact key equality or
	// continue probing on a rare 64-bit hash collision.
	_FORCE_INLINE_ PersistentSetEntry *probe_first_hash_match(uint64_t p_hash64, uint32_t &r_pos) const {
		if (unlikely(live_count == 0u || slots.is_empty())) {
			r_pos = UINT32_MAX;
			return nullptr;
		}
		const uint32_t m = mask;
		const Slot *ptr = slots.ptr();
		PersistentSetEntry *const tomb = tombstone();
		uint32_t pos = uint32_t(p_hash64 ^ (p_hash64 >> 32)) & m;
		for (;;) {
			const Slot &s = ptr[pos];
			PersistentSetEntry *e = s.entry;
			if (unlikely(e == nullptr)) {
				r_pos = UINT32_MAX;
				return nullptr;
			}
			if (likely(s.hash64 == p_hash64) && likely(e != tomb)) {
				r_pos = pos;
				return e;
			}
			pos = (pos + 1u) & m;
		}
	}
	_FORCE_INLINE_ PersistentSetEntry **getptr(const PersistentSetKey &p_key) {
		if (unlikely(live_count == 0u || slots.is_empty())) {
			return nullptr;
		}
		const uint64_t h = p_key.get_hash64();
		const uint32_t m = mask;
		Slot *ptr = slots.ptr();
		PersistentSetEntry *const tomb = tombstone();
		uint32_t pos = uint32_t(h ^ (h >> 32)) & m;
		for (;;) {
			Slot &s = ptr[pos];
			PersistentSetEntry *e = s.entry;
			if (unlikely(e == nullptr)) {
				return nullptr;
			}
			// Tombstones always clear hash64 to 0 while hash_finish() is non-zero,
			// so checking hash64 == h first rejects both tombstones and misses in 1 test.
			if (likely(s.hash64 == h) && likely(e != tomb && e->key == p_key)) {
				return &s.entry;
			}
			pos = (pos + 1u) & m;
		}
	}
	_FORCE_INLINE_ bool has(const PersistentSetKey &p_key) {
		return getptr(p_key) != nullptr;
	}
	void insert(const PersistentSetKey &p_key, PersistentSetEntry *p_entry) {
		if (!p_entry) {
			return;
		}
		if (slots.is_empty()) {
			rehash(256u);
		} else if ((used_count + 1u) * 5u > slots.size() * 2u) {
			// Keep open-addressing load factor <= 40% so probe chains stay ~1.1
			// even at ps=7000+ persistent sets.
			const uint32_t next_cap = (live_count * 5u >= slots.size()) ? (slots.size() * 2u) : slots.size();
			rehash(next_cap);
		}
		const uint64_t h = p_key.get_hash64();
		p_entry->key.cached_hash64 = h;
		const uint32_t m = mask;
		Slot *ptr = slots.ptr();
		PersistentSetEntry *const tomb = tombstone();
		uint32_t pos = uint32_t(h ^ (h >> 32)) & m;
		uint32_t first_tomb = UINT32_MAX;
		for (;;) {
			Slot &s = ptr[pos];
			PersistentSetEntry *e = s.entry;
			if (e == nullptr) {
				if (first_tomb != UINT32_MAX) {
					ptr[first_tomb] = { h, p_entry };
				} else {
					s = { h, p_entry };
					++used_count;
				}
				++live_count;
				return;
			}
			if (e == tomb) {
				if (first_tomb == UINT32_MAX) {
					first_tomb = pos;
				}
			} else if (s.hash64 == h && e->key == p_key) {
				s.entry = p_entry;
				return;
			}
			pos = (pos + 1u) & m;
		}
	}
	bool erase(const PersistentSetKey &p_key) {
		if (live_count == 0u || slots.is_empty()) {
			return false;
		}
		const uint64_t h = p_key.get_hash64();
		const uint32_t m = mask;
		Slot *ptr = slots.ptr();
		PersistentSetEntry *const tomb = tombstone();
		uint32_t pos = uint32_t(h ^ (h >> 32)) & m;
		for (;;) {
			Slot &s = ptr[pos];
			PersistentSetEntry *e = s.entry;
			if (e == nullptr) {
				return false;
			}
			if (e != tomb && s.hash64 == h && e->key == p_key) {
				s.entry = tomb;
				s.hash64 = 0;
				--live_count;
				return true;
			}
			pos = (pos + 1u) & m;
		}
	}
	bool erase_if_match(PersistentSetEntry *p_entry) {
		if (!p_entry || live_count == 0u || slots.is_empty()) {
			return false;
		}
		const uint64_t h = p_entry->key.get_hash64();
		const uint32_t m = mask;
		Slot *ptr = slots.ptr();
		PersistentSetEntry *const tomb = tombstone();
		uint32_t pos = uint32_t(h ^ (h >> 32)) & m;
		for (;;) {
			Slot &s = ptr[pos];
			PersistentSetEntry *e = s.entry;
			if (e == nullptr) {
				return false;
			}
			if (e == p_entry) {
				s.entry = tomb;
				s.hash64 = 0;
				--live_count;
				return true;
			}
			pos = (pos + 1u) & m;
		}
	}
};

struct ResidentWavePool;

class ProductionAttachment {
	friend class Registry;
	friend class ::RenderingDevice;
#ifdef TESTS_ENABLED
	friend struct ::TestProductionRequest::Access;
	friend struct ::TestProductionNativeObserve::Access;
	friend class ::TestProductionResourceUseAccess;
#endif
	ProductionAttachment() = default;
	uint64_t serial = 0, epoch = 0, producer_serial = 0, library_generation = 0;
	uint32_t library = 0, device = 0;
	HolderRetirement *holder = nullptr;
	// Intrusive entity edge owned by this same accepted arena. RD destructive
	// finalize and Object destruction consult the reverse link before teardown.
	RenderingDevice *held_device = nullptr;
	ProductionAttachment *entity_previous = nullptr, *entity_next = nullptr;
	uint64_t terminal_action = 0;
	GDExtensionProductionMetadataQuoteV1 quote = {};
	void *arena = nullptr;
	size_t arena_mmap_bytes = 0;
	bool natives_lazy = false;
	ProductionRequest *requests = nullptr;
	ProductionActionCell *actions = nullptr;
	MaterialQualificationState *material_qualifications = nullptr;
	ProductionResourceSlot *resources = nullptr;
	ProductionUseCell *uses = nullptr;
	ProductionReadbackCell *readbacks = nullptr;
	ProductionGraphCell *graphs = nullptr;
	ProductionNativeCell *natives = nullptr;
	ProductionReturnCell *returns = nullptr;
	ProductionCaptureCell *commands = nullptr, *frames = nullptr;
	uint8_t *payload = nullptr, *readback_bytes = nullptr;
	uint32_t children = 0;
	ProductionRecordReceiver record_receiver = nullptr;
	ProductionMetadataReceiver metadata_receiver = nullptr;
	RecordRef metadata_reference;
	uint64_t metadata_frame = 0;
	bool metadata_active = false, metadata_pending = false;
	void *record_receiver_userdata = nullptr;
	// Paid exclusive payload prefix, initialized before any request reserve.
	SceneConnectionRow *scene_connections = nullptr;
	uint64_t scene_prefix_bytes = 0;
	uint32_t scene_connection_capacity = 0;
	bool scene_owner_initialized = false, request_reserved_once = false;
	NormalRelayToken scene_relay;
	GDExtensionScenePhaseSinkConfigV1 scene_config = {};
	uint64_t scene_registration = 0, scene_occurrence = 0;
	uint32_t scene_active = 0;
	bool scene_closed = false, scene_relay_closed = false;
	NormalRelayToken camera_ready_relay;
	// Exact renderer subscription retained by the attachment. The source Ref is
	// delivered only through the existing post-draw observer drain.
	Ref<RendererViewport::Viewport::CameraSourceObserver> camera_ready_observer;
	RID camera_ready_viewport;
	uint32_t camera_ready_active = 0;
	bool camera_ready_closed = false, camera_ready_relay_closed = false, camera_ready_close_active = false;
	bool opened = false;
	bool closing = false;
	uint32_t actions_hwm = 0, resources_hwm = 0, uses_hwm = 0, readbacks_hwm = 0;
	uint32_t graphs_hwm = 0, returns_hwm = 0, commands_hwm = 0, frames_hwm = 0;
	uint32_t actions_top_lwm = UINT32_MAX, resources_top_lwm = UINT32_MAX, uses_top_lwm = UINT32_MAX, readbacks_top_lwm = UINT32_MAX;
	uint32_t graphs_top_lwm = UINT32_MAX, returns_top_lwm = UINT32_MAX, commands_top_lwm = UINT32_MAX, frames_top_lwm = UINT32_MAX;
	uint32_t actions_free_cursor = 0, resources_free_cursor = 0, uses_free_cursor = 0, readbacks_free_cursor = 0;
	uint32_t graphs_free_cursor = 0, returns_free_cursor = 0, commands_free_cursor = 0, frames_free_cursor = 0;
	uint32_t registry_slot = UINT32_MAX;
	LocalVector<uint32_t> active_request_slots;
	uint32_t next_request_slot_hint = 0;
	void track_active_request(uint32_t p_slot) {
		CRASH_COND(!requests || p_slot >= quote.capacity.requests);
		auto &req = requests[p_slot];
		if (req.active_list_index == UINT32_MAX) {
			req.active_list_index = active_request_slots.size();
			active_request_slots.push_back(p_slot);
		}
	}
	void untrack_active_request(uint32_t p_slot) {
		if (!requests || p_slot >= quote.capacity.requests) {
			return;
		}
		auto &req = requests[p_slot];
		const uint32_t idx = req.active_list_index;
		if (idx < active_request_slots.size() && active_request_slots[idx] == p_slot) {
			active_request_slots.remove_at_unordered(idx);
			if (idx < active_request_slots.size()) {
				requests[active_request_slots[idx]].active_list_index = idx;
			}
			req.active_list_index = UINT32_MAX;
			if (p_slot < next_request_slot_hint) {
				next_request_slot_hint = p_slot;
			}
		}
	}
	uint32_t material_qualifications_live = 0, material_qualifications_constructed_total = 0;
	uint64_t payload_reclaim_hwm = 0, readback_reclaim_hwm = 0, natives_reclaim_hwm = 0;
	uint64_t payload_reclaim_top_lwm = UINT64_MAX, readback_reclaim_top_lwm = UINT64_MAX, natives_reclaim_top_lwm = UINT64_MAX, graphs_reclaim_top_lwm = UINT64_MAX;
	uint32_t mq_reclaim_hwm = 0, mq_reclaim_top_lwm = UINT32_MAX;
	uint32_t cached_bridge_slot = UINT32_MAX;
	bool rd_limits_cached = false;
	uint64_t cached_max_push_constant = 0;
	uint64_t cached_max_wg_x = 0, cached_max_wg_y = 0, cached_max_wg_z = 0;
#if defined(IOS_ENABLED)
	static constexpr uint32_t ARENA_IDLE_RECLAIM_FRAMES = 15u;
	static constexpr uint32_t ARENA_TAIL_RECLAIM_FRAMES = 8u;
	static constexpr size_t ARENA_TAIL_RECLAIM_CUSHION_BYTES = 16u * 1024u;
#elif defined(ANDROID_ENABLED)
	static constexpr uint32_t ARENA_IDLE_RECLAIM_FRAMES = 15u;
	static constexpr uint32_t ARENA_TAIL_RECLAIM_FRAMES = 15u;
	static constexpr size_t ARENA_TAIL_RECLAIM_CUSHION_BYTES = 32u * 1024u;
#else
	static constexpr uint32_t ARENA_IDLE_RECLAIM_FRAMES = 120u;
	static constexpr uint32_t ARENA_TAIL_RECLAIM_FRAMES = 120u;
	static constexpr size_t ARENA_TAIL_RECLAIM_CUSHION_BYTES = 32u * 1024u;
#endif
	static constexpr size_t ARENA_TAIL_LARGE_RECLAIM_MIN_BYTES = 64u * 1024u;
	uint32_t idle_reclaim_frames = 0;
	uint64_t arena_reclaimed_bytes_total = 0;
	struct TailReclaimWindow {
		uint32_t actions_peak = 0, resources_peak = 0, uses_peak = 0, readbacks_peak = 0;
		uint32_t graphs_peak = 0, returns_peak = 0, commands_peak = 0, frames_peak = 0;
		uint32_t actions_top_valley = UINT32_MAX, resources_top_valley = UINT32_MAX, uses_top_valley = UINT32_MAX, readbacks_top_valley = UINT32_MAX;
		uint32_t graphs_top_valley = UINT32_MAX, returns_top_valley = UINT32_MAX, commands_top_valley = UINT32_MAX, frames_top_valley = UINT32_MAX;
		uint32_t mq_peak = 0, mq_top_valley = UINT32_MAX;
		uint64_t payload_peak = 0, readback_low_peak = 0, natives_low_peak = 0;
		uint64_t payload_top_valley = UINT64_MAX, readback_top_valley = UINT64_MAX, natives_top_valley = UINT64_MAX;
		uint32_t frames = 0;
		void reset() {
			*this = TailReclaimWindow{};
		}
		void note_reservation(uint32_t p_actions_start, uint32_t p_actions_end,
				uint32_t p_resources_start, uint32_t p_resources_end,
				uint32_t p_uses_start, uint32_t p_uses_end,
				uint32_t p_readbacks_start, uint32_t p_readbacks_end,
				uint32_t p_graphs_start, uint32_t p_graphs_end,
				uint32_t p_returns_start, uint32_t p_returns_end,
				uint32_t p_commands_start, uint32_t p_commands_end,
				uint32_t p_frames_start, uint32_t p_frames_end,
				uint64_t p_payload_start, uint64_t p_payload_end,
				uint64_t p_readback_end, uint64_t p_readback_start,
				uint64_t p_natives_end, uint64_t p_natives_start, bool p_top_down) {
			if (p_top_down) {
				actions_top_valley = MIN(actions_top_valley, p_actions_start);
				resources_top_valley = MIN(resources_top_valley, p_resources_start);
				uses_top_valley = MIN(uses_top_valley, p_uses_start);
				readbacks_top_valley = MIN(readbacks_top_valley, p_readbacks_start);
				graphs_top_valley = MIN(graphs_top_valley, p_graphs_start);
				returns_top_valley = MIN(returns_top_valley, p_returns_start);
				commands_top_valley = MIN(commands_top_valley, p_commands_start);
				frames_top_valley = MIN(frames_top_valley, p_frames_start);
				payload_top_valley = MIN(payload_top_valley, p_payload_start);
				readback_top_valley = MIN(readback_top_valley, p_readback_start);
				natives_top_valley = MIN(natives_top_valley, p_natives_start);
			} else {
				actions_peak = MAX(actions_peak, p_actions_end);
				resources_peak = MAX(resources_peak, p_resources_end);
				uses_peak = MAX(uses_peak, p_uses_end);
				readbacks_peak = MAX(readbacks_peak, p_readbacks_end);
				graphs_peak = MAX(graphs_peak, p_graphs_end);
				returns_peak = MAX(returns_peak, p_returns_end);
				commands_peak = MAX(commands_peak, p_commands_end);
				frames_peak = MAX(frames_peak, p_frames_end);
				payload_peak = MAX(payload_peak, p_payload_end);
				readback_low_peak = MAX(readback_low_peak, p_readback_end);
				natives_low_peak = MAX(natives_low_peak, p_natives_end);
			}
		}
	};
	TailReclaimWindow tail_reclaim;
	bool has_reclaimable_arena_pages() const {
		return (actions && (actions_hwm > 0 || actions_top_lwm < quote.capacity.suboperations)) ||
				(resources && (resources_hwm > 0 || resources_top_lwm < quote.capacity.resources)) ||
				(uses && (uses_hwm > 0 || uses_top_lwm < quote.capacity.resource_uses)) ||
				(readbacks && (readbacks_hwm > 0 || readbacks_top_lwm < quote.capacity.readbacks)) ||
				(graphs && (graphs_hwm > 0 || graphs_top_lwm < quote.capacity.graph_memberships)) ||
				(returns && (returns_hwm > 0 || returns_top_lwm < quote.capacity.return_cells)) ||
				(commands && (commands_hwm > 0 || commands_top_lwm < quote.graph_slots)) ||
				(frames && (frames_hwm > 0 || frames_top_lwm < quote.graph_frames)) ||
				(payload && (payload_reclaim_hwm > scene_prefix_bytes || payload_reclaim_top_lwm < quote.capacity.retained_payload_bytes)) ||
				(readback_bytes && (readback_reclaim_hwm > 0 || readback_reclaim_top_lwm < quote.capacity.readback_bytes)) ||
				(natives && (natives_reclaim_hwm > 0 || natives_reclaim_top_lwm < quote.capacity.native_memberships)) ||
				(material_qualifications && material_qualifications_live == 0 && (mq_reclaim_hwm > 0 || mq_reclaim_top_lwm < quote.capacity.suboperations));
	}
	void reclaim_pod_pages();
	void reclaim_unused_tail_pod_pages();
	// Attachment-scoped persistent UniformSet cache for long-lived retained storage bindings (BUG-195D-1).
#if defined(IOS_ENABLED)
	static constexpr uint32_t PERSISTENT_SET_MAX_LIVE = 4096u;
	static constexpr uint32_t PERSISTENT_SET_SOFT_MAX_LIVE = 3584u;
	static constexpr uint32_t PERSISTENT_SET_IDLE_TTL_TRIGGER_LIVE = 512u;
	static constexpr uint64_t PERSISTENT_SET_IDLE_TTL_FRAMES = 120u;
#else
	static constexpr uint32_t PERSISTENT_SET_MAX_LIVE = 32768u;
	static constexpr uint32_t PERSISTENT_SET_SOFT_MAX_LIVE = 28672u;
	static constexpr uint32_t PERSISTENT_SET_IDLE_TTL_TRIGGER_LIVE = 1024u;
	static constexpr uint64_t PERSISTENT_SET_IDLE_TTL_FRAMES = 600u;
#endif
	static constexpr uint32_t PERSISTENT_SET_FREE_BUDGET_PER_FRAME = 256u;
	PersistentSetTable persistent_set_lookup;
	HashSet<const QualificationPhysicalReturn *> persistent_set_physicals;
	HashMap<QualificationPhysicalReturn *, LocalVector<PersistentSetEntry *>> persistent_sets_by_dep;
	HashMap<uint64_t, LocalVector<PersistentSetEntry *>> persistent_sets_by_external_rid;
	HashMap<uint64_t, PersistentSetEntry *> persistent_sets_by_serial;
	ResidentWavePool *resident_waves = nullptr;
	uint64_t cached_curve_lut_zero_rid = 0;
	uint64_t cached_ring_stats_rid = 0;
	uint64_t cached_ring_payload_rid = 0;
	LocalVector<PersistentSetEntry *> persistent_sets;
	LocalVector<PersistentSetEntry *> persistent_sets_pending_reap;
	PersistentSetEntry *persistent_set_lru_head = nullptr; // Most recently used.
	PersistentSetEntry *persistent_set_lru_tail = nullptr; // Least recently used (O(1) eviction tail).
	uint64_t persistent_set_tick = 0;
	uint64_t persistent_set_frame = 0;
	uint64_t persistent_set_last_engine_frame = UINT64_MAX;
	uint64_t persistent_set_reap_entries_scanned = 0;
	uint32_t persistent_set_freed_this_frame = 0;
	uint32_t persistent_set_reap_cursor = 0;
	bool persistent_set_close_drain_queued = false;
	void persistent_set_lru_unlink(PersistentSetEntry *p_entry) {
		if (!p_entry || !p_entry->in_lru) {
			return;
		}
		if (p_entry->lru_prev) {
			p_entry->lru_prev->lru_next = p_entry->lru_next;
		} else {
			persistent_set_lru_head = p_entry->lru_next;
		}
		if (p_entry->lru_next) {
			p_entry->lru_next->lru_prev = p_entry->lru_prev;
		} else {
			persistent_set_lru_tail = p_entry->lru_prev;
		}
		p_entry->lru_prev = nullptr;
		p_entry->lru_next = nullptr;
		p_entry->in_lru = false;
	}
	_FORCE_INLINE_ void persistent_set_lru_touch(PersistentSetEntry *p_entry) {
		if (unlikely(!p_entry || p_entry->evicted)) {
			return;
		}
		const uint64_t prev_frame = p_entry->last_used_frame;
		p_entry->last_used_frame = persistent_set_frame;
		if (likely(p_entry->in_lru && (persistent_set_lru_head == p_entry || (persistent_set_frame > 0u && persistent_set_frame >= prev_frame && (persistent_set_frame - prev_frame) < 8u && persistent_set_lookup.size() <= PERSISTENT_SET_IDLE_TTL_TRIGGER_LIVE)))) {
			return;
		}
		if (p_entry->in_lru) {
			persistent_set_lru_unlink(p_entry);
		}
		p_entry->lru_prev = nullptr;
		p_entry->lru_next = persistent_set_lru_head;
		if (persistent_set_lru_head) {
			persistent_set_lru_head->lru_prev = p_entry;
		} else {
			persistent_set_lru_tail = p_entry;
		}
		persistent_set_lru_head = p_entry;
		p_entry->in_lru = true;
	}
	void persistent_set_push_live(PersistentSetEntry *p_entry) {
		if (!p_entry) {
			return;
		}
		p_entry->list_index = persistent_sets.size();
		persistent_sets.push_back(p_entry);
		persistent_set_physicals.insert(&p_entry->physical);
		if (p_entry->serial != 0ull) {
			persistent_sets_by_serial.insert(p_entry->serial, p_entry);
		}
	}
	void persistent_set_lookup_erase_if_match(PersistentSetEntry *p_entry) {
		persistent_set_lookup.erase_if_match(p_entry);
	}
	void persistent_set_mark_evicted(PersistentSetEntry *p_entry) {
		if (!p_entry) {
			return;
		}
		p_entry->cached_uniform_set = nullptr;
		p_entry->cached_set_fast_valid = false;
		if (!p_entry->evicted) {
			p_entry->evicted = true;
			persistent_set_lookup_erase_if_match(p_entry);
		}
		persistent_set_lru_unlink(p_entry);
		if (p_entry->pending_reap_index == UINT32_MAX) {
			p_entry->pending_reap_index = persistent_sets_pending_reap.size();
			persistent_sets_pending_reap.push_back(p_entry);
		}
	}
	void persistent_set_remove_owned(PersistentSetEntry *p_entry) {
		if (!p_entry) {
			return;
		}
		persistent_set_lru_unlink(p_entry);
		persistent_set_physicals.erase(&p_entry->physical);
		if (p_entry->serial != 0ull) {
			persistent_sets_by_serial.erase(p_entry->serial);
		}
		if (p_entry->pending_reap_index < persistent_sets_pending_reap.size() && persistent_sets_pending_reap[p_entry->pending_reap_index] == p_entry) {
			const uint32_t idx = p_entry->pending_reap_index;
			persistent_sets_pending_reap.remove_at_unordered(idx);
			if (idx < persistent_sets_pending_reap.size() && persistent_sets_pending_reap[idx]) {
				persistent_sets_pending_reap[idx]->pending_reap_index = idx;
			}
			p_entry->pending_reap_index = UINT32_MAX;
		}
		if (p_entry->list_index < persistent_sets.size() && persistent_sets[p_entry->list_index] == p_entry) {
			const uint32_t idx = p_entry->list_index;
			persistent_sets.remove_at_unordered(idx);
			if (idx < persistent_sets.size() && persistent_sets[idx]) {
				persistent_sets[idx]->list_index = idx;
			}
			p_entry->list_index = UINT32_MAX;
		}
	}
	// Open must acquire the original device holder and operation-window receiver.
	// Metadata reservations do not satisfy those two obligations.
};

struct ProductionBatchPrepCache {
	static constexpr uint32_t MAX_SETS = 16u;
	static constexpr uint32_t FLAG_RETAINED_STORAGE = 1u << 0;
	static constexpr uint32_t FLAG_PERSISTENT_SET_VERIFIED = 1u << 1;
	static constexpr uint32_t FLAG_RETAINED_UNIT = 1u << 2;
	static constexpr uint32_t PIPE_CACHE_SETS = 256u;
	static constexpr uint32_t PIPE_CACHE_SET_MASK = PIPE_CACHE_SETS - 1u;
	static constexpr uint32_t PIPE_CACHE_SIZE = PIPE_CACHE_SETS * 2u;
	static constexpr uint32_t SET_PTR_CACHE_SIZE = 2048u;
	static constexpr uint32_t SET_PTR_CACHE_MASK = SET_PTR_CACHE_SIZE - 1u;
	// 2-way set-associative retained storage serial cache (2048 sets * 2 = 4096 slots, 256 KB L2-resident).
	static constexpr uint32_t STORAGE_SERIAL_SETS = 2048u;
	static constexpr uint32_t STORAGE_SERIAL_SET_MASK = STORAGE_SERIAL_SETS - 1u;
	static constexpr uint32_t STORAGE_SERIAL_CACHE_SIZE = STORAGE_SERIAL_SETS * 2u;
	// 2-way set-associative retained unit serial cache (256 sets * 2 = 512 slots).
	static constexpr uint32_t UNIT_SERIAL_SETS = 256u;
	static constexpr uint32_t UNIT_SERIAL_SET_MASK = UNIT_SERIAL_SETS - 1u;
	static constexpr uint32_t UNIT_SERIAL_CACHE_SIZE = UNIT_SERIAL_SETS * 2u;
	struct StorageSerialSummary {
		uint32_t epoch = 0;
		uint32_t origin_slot = 0;
		uint32_t origin_part = 0;
		uint32_t usage_bits = 0;
		uint64_t handle_serial = 0;
		uint64_t origin_generation = 0;
		uint64_t rid = 0;
		uint64_t backing_serial = 0;
		uint64_t byte_size = 0;
		QualificationPhysicalReturn *phys = nullptr;
	};
	static_assert(sizeof(StorageSerialSummary) == 64, "StorageSerialSummary must fit 2 ways per 128B cache line");
	struct UnitSerialSummary {
		uint32_t epoch = 0;
		uint32_t bridge_slot = 0;
		uint32_t origin_slot = 0;
		uint32_t origin_part = 0;
		uint64_t handle_serial = 0;
		uint64_t library_generation = 0;
		uint64_t origin_generation = 0;
		uint64_t shader_rid = 0;
		uint64_t pipeline_rid = 0;
		uint64_t shader_serial = 0;
		uint64_t pipeline_serial = 0;
		uint64_t effective_flags = 0;
		uint32_t phase = 0;
		uint64_t event_seq = 0;
		QualificationPhysicalReturn *shader_phys = nullptr;
		QualificationPhysicalReturn *pipeline_phys = nullptr;
	};
	struct SlotSummary {
		uint32_t epoch = 0;
		uint32_t flags = 0;
		uint64_t physical_bytes = 0;
		uint64_t primary_rid = 0;
		uint64_t backing_serial = 0;
	};
	static_assert(sizeof(SlotSummary) == 32, "SlotSummary must stay compact (4 per 128B cache line)");
	struct VerifiedSetSummary {
		uint32_t epoch = 0;
		uint32_t cached_set_format = 0;
		uint32_t batch_binding_count = 0;
		uint32_t imported_unit_slot = UINT32_MAX;
		uint32_t first_binding = UINT32_MAX;
		uint16_t shader_set = UINT16_MAX;
		uint8_t cached_set_fast_valid = 0;
		uint8_t is_normal_set = 0;
		uint64_t primary_rid = 0;
		uint64_t backing_serial = 0;
		uint64_t cached_shader_rid = 0;
		void *set_ptr = nullptr;
		const GDExtensionProductionSetBindingV1 *batch_bindings = nullptr;
	};
	static_assert(sizeof(VerifiedSetSummary) <= 64, "VerifiedSetSummary must fit 2 per 128B cache line");
	struct PipeSummary {
		uint32_t epoch = 0;
		uint32_t push_constant_size = 0;
		uint32_t set_count = 0;
		uint64_t pipe_rid = 0;
		uint64_t shader_rid = 0;
		const void *shader_ptr = nullptr;
		uint32_t set_formats[MAX_SETS] = {};
		uint32_t set_uniform_counts[MAX_SETS] = {};
		uint64_t writable_masks[MAX_SETS] = {};
		uint64_t storage_masks[MAX_SETS] = {};
		uint64_t storage_writable_masks[MAX_SETS] = {};
		uint16_t set_masks_built_bits = 0;
	};
	struct SetPtrSummary {
		uint32_t epoch = 0;
		uint64_t set_rid = 0;
		const void *set_ptr = nullptr;
	};
	LocalVector<SlotSummary> slots;
	LocalVector<QualificationPhysicalReturn *> slot_phys0;
	LocalVector<uint8_t> slot_storage_bits;
	LocalVector<VerifiedSetSummary> verified_sets;
	// Compact per-slot pointer into pipe_cache (replaces 2.14 MB per-slot UnitSummary array).
	LocalVector<uint32_t> unit_pipe_epochs;
	LocalVector<PipeSummary *> unit_pipe_ptrs;
	LocalVector<uint8_t> unit_retiring_flags;
	PipeSummary pipe_cache[PIPE_CACHE_SIZE];
	SetPtrSummary set_ptr_cache[SET_PTR_CACHE_SIZE];
	alignas(128) StorageSerialSummary storage_serial_cache[STORAGE_SERIAL_CACHE_SIZE];
	UnitSerialSummary unit_serial_cache[UNIT_SERIAL_CACHE_SIZE];
	uint32_t pipe_replace_cursor = 0;
	uint32_t storage_serial_replace_cursor = 0;
	uint32_t unit_serial_replace_cursor = 0;
	uint32_t slot_epoch = 0;
	uint32_t unit_epoch = 0;
	// Cross-batch persistent epochs for retained storage/unit serials and compute pipelines
	// (valid across batches as long as registry, rd, attachment, and retained_physical_epoch match).
	const void *serial_cache_registry = nullptr;
	const void *serial_cache_rd = nullptr;
	uint64_t serial_cache_attachment = 0;
	uint64_t serial_cache_perm_epoch = 0;
	uint32_t serial_cache_epoch = 0;
	const void *pipe_cache_registry = nullptr;
	const void *pipe_cache_rd = nullptr;
	uint64_t pipe_cache_attachment = 0;
	uint64_t pipe_cache_perm_epoch = 0;
	uint32_t pipe_cache_epoch = 0;
	bool slots_survived_unlock = false;

	void begin_slots(uint32_t p_resource_count, const void *p_registry = nullptr, const void *p_rd = nullptr, uint64_t p_attachment_serial = 0, uint64_t p_phys_epoch = 0) {
		if (slots.size() < p_resource_count) {
			slots.resize(p_resource_count);
			slot_phys0.resize(p_resource_count);
			slot_storage_bits.resize(p_resource_count);
			verified_sets.resize(p_resource_count);
		}
		if (p_resource_count > 0u) {
			std::memset(slot_storage_bits.ptr(), 0, p_resource_count);
		}
		slots_survived_unlock = false;
		if (++slot_epoch == 0u) {
			for (uint32_t i = 0; i < slots.size(); ++i) {
				slots[i].epoch = 0u;
				verified_sets[i].epoch = 0u;
			}
			slot_epoch = 1u;
		}
		const bool serial_cache_valid = p_phys_epoch != 0ull &&
				serial_cache_epoch != 0u &&
				serial_cache_registry == p_registry &&
				serial_cache_rd == p_rd &&
				serial_cache_attachment == p_attachment_serial &&
				serial_cache_perm_epoch == p_phys_epoch;
		if (!serial_cache_valid) {
			serial_cache_registry = p_registry;
			serial_cache_rd = p_rd;
			serial_cache_attachment = p_attachment_serial;
			serial_cache_perm_epoch = p_phys_epoch;
			if (++serial_cache_epoch == 0u) {
				for (uint32_t i = 0; i < STORAGE_SERIAL_CACHE_SIZE; ++i) {
					storage_serial_cache[i].epoch = 0u;
				}
				for (uint32_t i = 0; i < UNIT_SERIAL_CACHE_SIZE; ++i) {
					unit_serial_cache[i].epoch = 0u;
				}
				serial_cache_epoch = 1u;
			}
		}
	}
	void invalidate_slots(bool p_invalidate_physical = true) {
		slots_survived_unlock = false;
		if (!slot_storage_bits.is_empty()) {
			std::memset(slot_storage_bits.ptr(), 0, slot_storage_bits.size());
		}
		if (++slot_epoch == 0u) {
			for (uint32_t i = 0; i < slots.size(); ++i) {
				slots[i].epoch = 0u;
				verified_sets[i].epoch = 0u;
			}
			slot_epoch = 1u;
		}
		if (p_invalidate_physical) {
			serial_cache_perm_epoch = 0;
			if (++serial_cache_epoch == 0u) {
				for (uint32_t i = 0; i < STORAGE_SERIAL_CACHE_SIZE; ++i) {
					storage_serial_cache[i].epoch = 0u;
				}
				for (uint32_t i = 0; i < UNIT_SERIAL_CACHE_SIZE; ++i) {
					unit_serial_cache[i].epoch = 0u;
				}
				serial_cache_epoch = 1u;
			}
			pipe_cache_perm_epoch = 0;
		}
	}
	_FORCE_INLINE_ void invalidate_slot(uint32_t p_slot) {
		if (likely(p_slot < slots.size())) {
			slots[p_slot].epoch = 0u;
			slot_storage_bits[p_slot] = 0u;
			verified_sets[p_slot].epoch = 0u;
		}
	}
	static _FORCE_INLINE_ uint32_t storage_serial_set_index(uint64_t p_handle_serial) {
		return uint32_t(((p_handle_serial * 0x9e3779b97f4a7c15ull) >> 53) & STORAGE_SERIAL_SET_MASK);
	}
	static _FORCE_INLINE_ uint32_t unit_serial_set_index(uint64_t p_handle_serial) {
		return uint32_t(((p_handle_serial * 0x9e3779b97f4a7c15ull) >> 56) & UNIT_SERIAL_SET_MASK);
	}
	_FORCE_INLINE_ void prefetch_storage_serial(uint64_t p_handle_serial) const {
#if defined(__GNUC__) || defined(__clang__)
		const uint32_t base = storage_serial_set_index(p_handle_serial) * 2u;
		__builtin_prefetch(&storage_serial_cache[base], 0, 1);
#endif
	}
	_FORCE_INLINE_ const StorageSerialSummary *find_storage_serial(uint64_t p_handle_serial) const {
		if (unlikely(slots_survived_unlock || serial_cache_epoch == 0u)) {
			return nullptr;
		}
		const uint32_t base = storage_serial_set_index(p_handle_serial) * 2u;
		const uint32_t ep = serial_cache_epoch;
		const auto &e0 = storage_serial_cache[base];
		if (e0.epoch == ep && e0.handle_serial == p_handle_serial) {
			return &e0;
		}
		const auto &e1 = storage_serial_cache[base + 1u];
		if (e1.epoch == ep && e1.handle_serial == p_handle_serial) {
			return &e1;
		}
		return nullptr;
	}
	_FORCE_INLINE_ void record_storage_serial(uint64_t p_handle_serial, uint32_t p_bridge_slot, uint32_t p_origin_slot, uint32_t p_origin_part, uint64_t p_origin_gen, uint64_t p_rid, uint64_t p_backing_serial, uint64_t p_byte_size, uint64_t p_usage_bits, QualificationPhysicalReturn *p_phys) {
		(void)p_bridge_slot;
		if (unlikely((p_usage_bits >> 32) != 0ull)) {
			return;
		}
		const uint32_t base = storage_serial_set_index(p_handle_serial) * 2u;
		const uint32_t ep = serial_cache_epoch;
		uint32_t way = 0u;
		if (storage_serial_cache[base].epoch == ep && storage_serial_cache[base].handle_serial == p_handle_serial) {
			way = 0u;
		} else if (storage_serial_cache[base + 1u].epoch == ep && storage_serial_cache[base + 1u].handle_serial == p_handle_serial) {
			way = 1u;
		} else if (storage_serial_cache[base].epoch != ep) {
			way = 0u;
		} else if (storage_serial_cache[base + 1u].epoch != ep) {
			way = 1u;
		} else {
			way = (storage_serial_replace_cursor++) & 1u;
		}
		auto &e = storage_serial_cache[base + way];
		e.epoch = ep;
		e.origin_slot = p_origin_slot;
		e.origin_part = p_origin_part;
		e.usage_bits = uint32_t(p_usage_bits);
		e.handle_serial = p_handle_serial;
		e.origin_generation = p_origin_gen;
		e.rid = p_rid;
		e.backing_serial = p_backing_serial;
		e.byte_size = p_byte_size;
		e.phys = p_phys;
	}
	_FORCE_INLINE_ const UnitSerialSummary *find_unit_serial(uint64_t p_handle_serial) const {
		if (unlikely(slots_survived_unlock || serial_cache_epoch == 0u)) {
			return nullptr;
		}
		const uint32_t base = unit_serial_set_index(p_handle_serial) * 2u;
		const uint32_t ep = serial_cache_epoch;
		const auto &e0 = unit_serial_cache[base];
		if (e0.epoch == ep && e0.handle_serial == p_handle_serial) {
			return &e0;
		}
		const auto &e1 = unit_serial_cache[base + 1u];
		if (e1.epoch == ep && e1.handle_serial == p_handle_serial) {
			return &e1;
		}
		return nullptr;
	}
	_FORCE_INLINE_ void record_unit_serial(uint64_t p_handle_serial, uint32_t p_bridge_slot, uint64_t p_lib_gen, uint32_t p_origin_slot, uint32_t p_origin_part, uint64_t p_origin_gen, uint64_t p_shader_rid, uint64_t p_pipeline_rid, uint64_t p_shader_serial, uint64_t p_pipeline_serial, uint64_t p_effective_flags, uint32_t p_phase, uint64_t p_event_seq, QualificationPhysicalReturn *p_shader_phys, QualificationPhysicalReturn *p_pipeline_phys) {
		const uint32_t base = unit_serial_set_index(p_handle_serial) * 2u;
		const uint32_t ep = serial_cache_epoch;
		uint32_t way = 0u;
		if (unit_serial_cache[base].epoch == ep && unit_serial_cache[base].handle_serial == p_handle_serial) {
			way = 0u;
		} else if (unit_serial_cache[base + 1u].epoch == ep && unit_serial_cache[base + 1u].handle_serial == p_handle_serial) {
			way = 1u;
		} else if (unit_serial_cache[base].epoch != ep) {
			way = 0u;
		} else if (unit_serial_cache[base + 1u].epoch != ep) {
			way = 1u;
		} else {
			way = (unit_serial_replace_cursor++) & 1u;
		}
		auto &e = unit_serial_cache[base + way];
		e.epoch = ep;
		e.bridge_slot = p_bridge_slot;
		e.origin_slot = p_origin_slot;
		e.origin_part = p_origin_part;
		e.handle_serial = p_handle_serial;
		e.library_generation = p_lib_gen;
		e.origin_generation = p_origin_gen;
		e.shader_rid = p_shader_rid;
		e.pipeline_rid = p_pipeline_rid;
		e.shader_serial = p_shader_serial;
		e.pipeline_serial = p_pipeline_serial;
		e.effective_flags = p_effective_flags;
		e.phase = p_phase;
		e.event_seq = p_event_seq;
		e.shader_phys = p_shader_phys;
		e.pipeline_phys = p_pipeline_phys;
	}
	_FORCE_INLINE_ void record_retained_unit(uint32_t p_slot, uint64_t p_shader_rid, uint64_t p_shader_serial, QualificationPhysicalReturn *p_shader_phys) {
		if (likely(p_slot < slots.size())) {
			auto &s = slots[p_slot];
			s.epoch = slot_epoch;
			s.flags = FLAG_RETAINED_UNIT;
			s.physical_bytes = 0;
			s.primary_rid = p_shader_rid;
			s.backing_serial = p_shader_serial;
			slot_phys0[p_slot] = p_shader_phys;
			slot_storage_bits[p_slot] = 0u;
		}
	}
	_FORCE_INLINE_ const SlotSummary *get_retained_unit(uint32_t p_slot) const {
		if (likely(!slots_survived_unlock && p_slot < slots.size())) {
			const auto &s = slots[p_slot];
			if (s.epoch == slot_epoch && (s.flags & FLAG_RETAINED_UNIT) != 0u) {
				return &s;
			}
		}
		return nullptr;
	}
	_FORCE_INLINE_ void record_verified_persistent_set(uint32_t p_slot, uint64_t p_set_rid, uint64_t p_backing_serial, void *p_set_ptr = nullptr, uint64_t p_cached_shader_rid = 0, uint32_t p_cached_set_format = 0, bool p_cached_set_fast_valid = false, const GDExtensionProductionSetBindingV1 *p_batch_bindings = nullptr, uint32_t p_batch_binding_count = 0, uint32_t p_imported_unit_slot = UINT32_MAX, uint32_t p_shader_set = UINT32_MAX, uint32_t p_first_binding = UINT32_MAX, bool p_is_normal_set = false) {
		if (likely(p_slot < slots.size())) {
			auto &s = slots[p_slot];
			s.epoch = slot_epoch;
			s.flags = FLAG_PERSISTENT_SET_VERIFIED;
			s.primary_rid = p_set_rid;
			s.backing_serial = p_backing_serial;
			slot_storage_bits[p_slot] = 0u;
			auto &vs = verified_sets[p_slot];
			vs.epoch = slot_epoch;
			vs.cached_set_format = p_cached_set_format;
			vs.batch_binding_count = p_batch_binding_count;
			vs.imported_unit_slot = p_imported_unit_slot;
			vs.first_binding = p_first_binding;
			vs.shader_set = p_shader_set < UINT16_MAX ? uint16_t(p_shader_set) : UINT16_MAX;
			vs.cached_set_fast_valid = p_cached_set_fast_valid ? 1u : 0u;
			vs.is_normal_set = p_is_normal_set ? 1u : 0u;
			vs.primary_rid = p_set_rid;
			vs.backing_serial = p_backing_serial;
			vs.cached_shader_rid = p_cached_shader_rid;
			vs.set_ptr = p_set_ptr;
			vs.batch_bindings = p_batch_bindings;
		}
	}
	_FORCE_INLINE_ const VerifiedSetSummary *get_verified_persistent_set_fast(uint32_t p_slot) const {
		if (likely(!slots_survived_unlock && p_slot < verified_sets.size())) {
			const auto &vs = verified_sets[p_slot];
			if (likely(vs.epoch == slot_epoch && vs.is_normal_set != 0u && vs.cached_set_fast_valid != 0u)) {
				return &vs;
			}
		}
		return nullptr;
	}
	_FORCE_INLINE_ const VerifiedSetSummary *get_verified_persistent_set(uint32_t p_slot, uint64_t p_set_rid, uint64_t p_backing_serial) const {
		if (likely(!slots_survived_unlock && p_slot < verified_sets.size())) {
			const auto &vs = verified_sets[p_slot];
			if (vs.epoch == slot_epoch && vs.primary_rid == p_set_rid && vs.backing_serial == p_backing_serial) {
				return &vs;
			}
		}
		return nullptr;
	}
	_FORCE_INLINE_ bool is_verified_persistent_set(uint32_t p_slot, uint64_t p_set_rid, uint64_t p_backing_serial, const void **r_set_ptr = nullptr) const {
		const VerifiedSetSummary *vs = get_verified_persistent_set(p_slot, p_set_rid, p_backing_serial);
		if (vs) {
			if (r_set_ptr) {
				*r_set_ptr = vs->set_ptr;
			}
			return true;
		}
		return false;
	}
	_FORCE_INLINE_ QualificationPhysicalReturn *get_slot_phys0(uint32_t p_slot) const {
		return likely(p_slot < slot_phys0.size()) ? slot_phys0[p_slot] : nullptr;
	}
	void _bump_unit_epoch() {
		if (++unit_epoch == 0u) {
			if (!unit_pipe_epochs.is_empty()) {
				std::memset(unit_pipe_epochs.ptr(), 0, sizeof(uint32_t) * unit_pipe_epochs.size());
			}
			for (uint32_t i = 0; i < SET_PTR_CACHE_SIZE; ++i) {
				set_ptr_cache[i].epoch = 0u;
			}
			unit_epoch = 1u;
		}
	}
	void begin_units(uint32_t p_resource_count, const void *p_registry = nullptr, const void *p_rd = nullptr, uint64_t p_attachment_serial = 0, uint64_t p_perm_epoch = 0) {
		if (unit_pipe_epochs.size() < p_resource_count) {
			const uint32_t prev_sz = unit_pipe_epochs.size();
			unit_pipe_epochs.resize(p_resource_count);
			unit_pipe_ptrs.resize(p_resource_count);
			unit_retiring_flags.resize(p_resource_count);
			std::memset(unit_pipe_epochs.ptr() + prev_sz, 0, sizeof(uint32_t) * (p_resource_count - prev_sz));
			std::memset(unit_pipe_ptrs.ptr() + prev_sz, 0, sizeof(PipeSummary *) * (p_resource_count - prev_sz));
			std::memset(unit_retiring_flags.ptr() + prev_sz, 0, p_resource_count - prev_sz);
		}
		_bump_unit_epoch();
		const bool pipe_cache_valid = p_perm_epoch != 0ull &&
				pipe_cache_epoch != 0u &&
				pipe_cache_registry == p_registry &&
				pipe_cache_rd == p_rd &&
				pipe_cache_attachment == p_attachment_serial &&
				pipe_cache_perm_epoch == p_perm_epoch;
		if (!pipe_cache_valid) {
			pipe_cache_registry = p_registry;
			pipe_cache_rd = p_rd;
			pipe_cache_attachment = p_attachment_serial;
			pipe_cache_perm_epoch = p_perm_epoch;
			if (++pipe_cache_epoch == 0u) {
				for (uint32_t i = 0; i < PIPE_CACHE_SIZE; ++i) {
					pipe_cache[i].epoch = 0u;
				}
				pipe_cache_epoch = 1u;
			}
		}
	}
	_FORCE_INLINE_ PipeSummary *find_unit_pipe(uint32_t p_unit_slot, bool &r_retiring) const {
		if (likely(p_unit_slot < unit_pipe_epochs.size() && unit_pipe_epochs[p_unit_slot] == unit_epoch)) {
			r_retiring = unit_retiring_flags[p_unit_slot] != 0u;
			return unit_pipe_ptrs[p_unit_slot];
		}
		return nullptr;
	}
	_FORCE_INLINE_ void record_unit_pipe(uint32_t p_unit_slot, PipeSummary *p_pipe, bool p_retiring) {
		if (likely(p_unit_slot < unit_pipe_epochs.size())) {
			unit_pipe_epochs[p_unit_slot] = unit_epoch;
			unit_pipe_ptrs[p_unit_slot] = p_pipe;
			unit_retiring_flags[p_unit_slot] = p_retiring ? 1u : 0u;
		}
	}
	static _FORCE_INLINE_ uint32_t pipe_cache_set_base(uint64_t p_pipe_rid, uint64_t p_shader_rid) {
		return uint32_t((p_pipe_rid ^ (p_pipe_rid >> 16) ^ (p_shader_rid * 0x9e3779b97f4a7c15ull)) & PIPE_CACHE_SET_MASK) * 2u;
	}
	_FORCE_INLINE_ PipeSummary *find_pipe(uint64_t p_pipe_rid, uint64_t p_shader_rid) {
		const uint32_t base = pipe_cache_set_base(p_pipe_rid, p_shader_rid);
		const uint32_t ep = pipe_cache_epoch;
		auto &e0 = pipe_cache[base];
		if (e0.epoch == ep && e0.pipe_rid == p_pipe_rid && e0.shader_rid == p_shader_rid) {
			return &e0;
		}
		auto &e1 = pipe_cache[base + 1u];
		if (e1.epoch == ep && e1.pipe_rid == p_pipe_rid && e1.shader_rid == p_shader_rid) {
			return &e1;
		}
		return nullptr;
	}
	_FORCE_INLINE_ PipeSummary &slot_pipe(uint64_t p_pipe_rid, uint64_t p_shader_rid) {
		const uint32_t base = pipe_cache_set_base(p_pipe_rid, p_shader_rid);
		const uint32_t ep = pipe_cache_epoch;
		auto &e0 = pipe_cache[base];
		if (e0.epoch != ep || (e0.pipe_rid == p_pipe_rid && e0.shader_rid == p_shader_rid)) {
			return e0;
		}
		auto &e1 = pipe_cache[base + 1u];
		if (e1.epoch != ep || (e1.pipe_rid == p_pipe_rid && e1.shader_rid == p_shader_rid)) {
			return e1;
		}
		// Evicting a live pipe entry: invalidate unit_pipe_ptrs so no stale pointer can alias.
		_bump_unit_epoch();
		return pipe_cache[base + ((pipe_replace_cursor++) & 1u)];
	}
	_FORCE_INLINE_ const void *find_set_ptr(uint64_t p_set_rid) const {
		const uint32_t idx = uint32_t((p_set_rid ^ (p_set_rid >> 12) ^ (p_set_rid >> 24)) & SET_PTR_CACHE_MASK);
		const auto &e = set_ptr_cache[idx];
		if (e.epoch == unit_epoch && e.set_rid == p_set_rid) {
			return e.set_ptr;
		}
		return nullptr;
	}
	_FORCE_INLINE_ void record_set_ptr(uint64_t p_set_rid, const void *p_set_ptr) {
		const uint32_t idx = uint32_t((p_set_rid ^ (p_set_rid >> 12) ^ (p_set_rid >> 24)) & SET_PTR_CACHE_MASK);
		auto &e = set_ptr_cache[idx];
		e.epoch = unit_epoch;
		e.set_rid = p_set_rid;
		e.set_ptr = p_set_ptr;
	}
	_FORCE_INLINE_ void record_retained_storage(uint32_t p_slot, uint64_t p_physical_bytes, uint64_t p_primary_rid, uint64_t p_backing_serial, QualificationPhysicalReturn *p_phys0) {
		if (likely(p_slot < slots.size())) {
			auto &s = slots[p_slot];
			s.epoch = slot_epoch;
			s.flags = FLAG_RETAINED_STORAGE;
			s.physical_bytes = p_physical_bytes;
			s.primary_rid = p_primary_rid;
			s.backing_serial = p_backing_serial;
			slot_phys0[p_slot] = p_phys0;
			slot_storage_bits[p_slot] = 1u;
		}
	}
	_FORCE_INLINE_ const SlotSummary *get_retained_storage(uint32_t p_slot) const {
		if (likely(p_slot < slots.size())) {
			const auto &s = slots[p_slot];
			if (s.epoch == slot_epoch && (s.flags & FLAG_RETAINED_STORAGE) != 0u) {
				if (unlikely(slots_survived_unlock)) {
					QualificationPhysicalReturn *phys = slot_phys0[p_slot];
					if (!phys || phys->use_closed.load(std::memory_order_acquire)) {
						return nullptr;
					}
				}
				return &s;
			}
		}
		return nullptr;
	}
};

bool production_serial_index_has_attachment(const Registry &p_registry, uint64_t p_serial);
bool production_serial_index_has_request(const Registry &p_registry, uint64_t p_serial);
uint32_t production_serial_index_attachment_count(const Registry &p_registry);
uint32_t production_serial_index_request_count(const Registry &p_registry);
const LocalVector<uint32_t> *production_active_attachment_slots(const Registry &p_registry);
bool production_serial_index_lookup_attachment_slot(const Registry &p_registry, uint64_t p_serial, uint32_t &r_slot);
bool production_serial_index_lookup_request(const Registry &p_registry, uint64_t p_serial, uint32_t &r_attachment_slot, uint32_t &r_request_index);
} // namespace GDExtensionDeviceExit
