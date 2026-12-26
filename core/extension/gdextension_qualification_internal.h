/**************************************************************************/
/*  gdextension_qualification_internal.h                                  */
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

#include "core/extension/gdextension_library_exit_guard.h"
#include "core/extension/gdextension_qualification_child_history.h"
#include "core/extension/gdextension_record_source.h"
#include "core/templates/hash_map.h"
#include "core/templates/local_vector.h"
#include "servers/rendering/renderer_rd/storage_rd/height_frame.h"
#include "servers/rendering/renderer_rd/storage_rd/height_frame_resources.h"
#include "servers/rendering/rendering_device.h"

#include <cstring>

namespace GDExtensionDeviceExit {
// Deterministic non-zero 64-bit origin-key hashes for O(1) retired-history indexing.
inline uint64_t qualification_hash_mix64(uint64_t p_x) {
	p_x += 0x9e3779b97f4a7c15ULL;
	p_x = (p_x ^ (p_x >> 30)) * 0xbf58476d1ce4e5b9ULL;
	p_x = (p_x ^ (p_x >> 27)) * 0x94d049bb133111ebULL;
	return p_x ^ (p_x >> 31);
}
inline uint64_t qualification_hash_nonzero(uint64_t p_h) {
	return p_h ? p_h : 1ULL;
}
inline uint64_t qualification_storage_origin_hash(uint32_t p_allocation_slot, uint64_t p_allocation_generation, uint32_t p_part, uint64_t p_create_attempt) {
	uint64_t h = 0xcbf29ce484222325ULL;
	h = qualification_hash_mix64(h ^ (uint64_t(p_allocation_slot) | (uint64_t(p_part) << 32)));
	h = qualification_hash_mix64(h ^ p_allocation_generation);
	h = qualification_hash_mix64(h ^ p_create_attempt);
	return qualification_hash_nonzero(h);
}
inline uint64_t qualification_storage_origin_hash(const GDExtensionStorageCreateRequestV1 &p_req) {
	return qualification_storage_origin_hash(p_req.allocation_slot, p_req.allocation_generation, p_req.part, p_req.create_attempt);
}
inline uint64_t qualification_unit_origin_hash(uint32_t p_record_slot, uint64_t p_preparation_generation, uint64_t p_operation_serial, uint32_t p_physical_unit) {
	uint64_t h = 0xcbf29ce484222325ULL;
	h = qualification_hash_mix64(h ^ (uint64_t(p_record_slot) | (uint64_t(p_physical_unit) << 32)));
	h = qualification_hash_mix64(h ^ p_preparation_generation);
	h = qualification_hash_mix64(h ^ p_operation_serial);
	return qualification_hash_nonzero(h);
}
inline uint64_t qualification_unit_origin_hash(const GDExtensionNativeUnitCreateRequestV1 &p_req) {
	return qualification_unit_origin_hash(p_req.record_slot, p_req.preparation_generation, p_req.operation_serial, p_req.physical_unit);
}
inline uint64_t qualification_raster_origin_hash(const GDExtensionQualificationRasterCreateV1 &p_req) {
	return qualification_unit_origin_hash(p_req.unit);
}
inline uint64_t qualification_scene_depth_origin_hash(uint32_t p_allocation_slot, uint32_t p_part, uint64_t p_allocation_generation) {
	uint64_t h = 0xcbf29ce484222325ULL;
	h = qualification_hash_mix64(h ^ (uint64_t(p_allocation_slot) | (uint64_t(p_part) << 32)));
	h = qualification_hash_mix64(h ^ p_allocation_generation);
	return qualification_hash_nonzero(h);
}
inline uint64_t qualification_scene_depth_origin_hash(const GDExtensionStorageSceneDepthQuoteRequestV1 &p_req) {
	return qualification_scene_depth_origin_hash(p_req.allocation_slot, p_req.part, p_req.allocation_generation);
}
// Shared POD validation runs on the owner before admission and again on RT.
inline Error validate_qualification_record_v2(const GDExtensionQualificationRecordV2 &q) {
	if (q.abi.abi_version != 2 || q.abi.struct_size != sizeof(GDExtensionDeviceExitAbi) || q.abi.reserved || !q.record_generation || !q.request_nonce || !q.library_generation || !q.qualification_session_serial || !q.attempt || q.sample_count > 512 || q.range_end < q.range_begin || q.range_end - q.range_begin != q.sample_count || q.body_groups_x != MAX(1u, (q.sample_count + 63) / 64) || !q.readback_size || q.readback_size > 16384 || (q.readback_count != 1 && q.readback_count != 3)) {
		return ERR_INVALID_PARAMETER;
	}
	if (!q.sample_count && (q.range_begin || q.range_end)) {
		return ERR_INVALID_PARAMETER;
	}
	if (q.capture_set_count < 1 || q.capture_set_count > 2 || q.body_set_count < 1 || q.body_set_count > 2 || bool(q.capture_set1) != (q.capture_set_count == 2) || bool(q.body_set1) != (q.body_set_count == 2) || (q.readback_count == 1 && (q.capture_set_count != 1 || q.body_set_count != 1))) {
		return ERR_INVALID_PARAMETER;
	}
	if (q.readback_count == 3 && q.readbacks[2].readback_size != sizeof(uint32_t)) {
		return ERR_INVALID_PARAMETER;
	}
	uint64_t total = 0;
	for (uint32_t i = 0; i < q.readback_count; ++i) {
		const auto &r = q.readbacks[i];
		if (!r.readback_buffer || !r.source_allocation_generation || !r.observed_backing_serial || !r.readback_size || r.readback_offset > UINT32_MAX || r.readback_size > UINT32_MAX - r.readback_offset || r.result_offset != total || r.readback_size > q.readback_size - total) {
			return ERR_INVALID_PARAMETER;
		}
		if (q.readback_count == 1 ? r.role != GDEXTENSION_QUALIFICATION_READBACK_NUMERIC_RAW_OUTPUT_V1 : i == 0 ? (r.role != GDEXTENSION_QUALIFICATION_READBACK_METHOD_RAW_RESULTS_V1 && r.role != GDEXTENSION_QUALIFICATION_READBACK_METHOD_DESTINATION_V1)
						: i == 1																				? r.role != GDEXTENSION_QUALIFICATION_READBACK_METHOD_FAULT_PLANE_V1
																												: r.role != GDEXTENSION_QUALIFICATION_READBACK_METHOD_RESULT_EPILOGUE_V1) {
			return ERR_INVALID_PARAMETER;
		}
		for (uint32_t j = 0; j < i; ++j) {
			const auto &other = q.readbacks[j];
			if (r.readback_buffer == other.readback_buffer && (r.observed_backing_serial != other.observed_backing_serial || r.source_allocation_generation != other.source_allocation_generation || (r.readback_offset < other.readback_offset + other.readback_size && other.readback_offset < r.readback_offset + r.readback_size))) {
				return ERR_INVALID_DATA;
			}
		}
		total += r.readback_size;
	}
	const GDExtensionQualificationReadbackRangeV1 empty = {};
	for (uint32_t i = q.readback_count; i < 3; ++i) {
		if (memcmp(&q.readbacks[i], &empty, sizeof(empty))) {
			return ERR_INVALID_PARAMETER;
		}
	}
	return total == q.readback_size ? OK : ERR_INVALID_PARAMETER;
}
inline GDExtensionQualificationRecordV1 qualification_record_v1(const GDExtensionQualificationRecordV2 &q) {
	GDExtensionQualificationRecordV1 old = {};
	memcpy(&old, &q, offsetof(GDExtensionQualificationRecordV1, readback_buffer));
	old.abi.abi_version = 1;
	const auto &r = q.readbacks[0];
	old.readback_buffer = r.readback_buffer;
	old.source_allocation_generation = r.source_allocation_generation;
	old.observed_backing_serial = r.observed_backing_serial;
	old.readback_offset = r.readback_offset;
	old.readback_size = r.readback_size;
	memcpy(old.capture_push, q.capture_push, sizeof(old.capture_push));
	memcpy(old.body_push, q.body_push, sizeof(old.body_push));
	return old;
}
inline OriginalOperationIdentity qualification_operation_identity(const GDExtensionQualificationRecordV3 &q) {
	return { q.record.request_nonce, q.record.library_generation, q.record.qualification_session_serial, q.record.record_generation, q.original_range_begin, q.original_range_end };
}
inline Error validate_qualification_record_v3(const GDExtensionQualificationRecordV3 &q) {
	if (q.abi.abi_version != 3 || q.abi.struct_size != sizeof(q) || q.abi.reserved || !valid_original_operation_identity(qualification_operation_identity(q))) {
		return ERR_INVALID_PARAMETER;
	}
	return validate_qualification_record_v2(q.record);
}
inline Error validate_qualification_method_record(const GDExtensionQualificationMethodRecordV1 &q) {
	if (q.abi.abi_version != 1 || q.abi.struct_size != sizeof(q) || q.abi.reserved || q.reserved || validate_qualification_record_v3(q.record) != OK || q.record.record.readback_count != 3 || q.readback_size > 16384) {
		return ERR_INVALID_PARAMETER;
	}
	uint64_t total = q.record.record.readback_size;
	const uint32_t roles[] = { GDEXTENSION_QUALIFICATION_READBACK_METHOD_INPUT_GATE_V1, GDEXTENSION_QUALIFICATION_READBACK_METHOD_INSTANCE_GATE_V1, GDEXTENSION_QUALIFICATION_READBACK_METHOD_OUTPUT_GATE_V1 };
	for (uint32_t i = 0; i < 3; ++i) {
		const auto &r = q.gates[i];
		if (!r.readback_buffer || !r.source_allocation_generation || !r.observed_backing_serial || r.readback_size != sizeof(uint32_t) || r.readback_offset > UINT32_MAX - sizeof(uint32_t) || r.result_offset != total || r.role != roles[i]) {
			return ERR_INVALID_PARAMETER;
		}
		for (uint32_t k = 0; k < 3 + i; ++k) {
			const auto &other = k < 3 ? q.record.record.readbacks[k] : q.gates[k - 3];
			if (r.readback_buffer == other.readback_buffer && (r.observed_backing_serial != other.observed_backing_serial || r.source_allocation_generation != other.source_allocation_generation || (r.readback_offset < other.readback_offset + other.readback_size && other.readback_offset < r.readback_offset + r.readback_size))) {
				return ERR_INVALID_DATA;
			}
		}
		total += r.readback_size;
	}
	return total == q.readback_size ? OK : ERR_INVALID_PARAMETER;
}
// Shared bounded-source admission. This does not authorize a caller or issue
// an operation; both consumers retain their original bridge admission gates.
Error qualification_native_capacity(RenderingDeviceDriver &driver, uint32_t current_commands, uint64_t graph_bound, uint32_t workers);
Error system_scalar_native_capacity(RenderingDeviceDriver &driver, uint32_t current_commands, uint32_t workers, uint32_t bytes, uint32_t staging_block_bytes);
struct QualificationResource;
// One original bridge child, shared by graph/frame, native source observations,
// the original async result and physical-return reverse indices. C facts are
// snapshots of these original sources, never a separate completion authority.
struct QualificationTicket {
	explicit QualificationTicket(bool p_system_scalar = false) : system_scalar(p_system_scalar), source_origin(p_system_scalar ? NativeSourceOrigin::system_scalar() : NativeSourceOrigin::qualification()) {}
	static constexpr uint32_t FACT_CAPACITY = 4096;
	bool system_scalar = false;
	GDExtensionSystemScalarRecordV1 system_origin = {};
	RID system_set;
	QualificationPhysicalReturn system_set_physical;
	bool system_set_return_requested = false;
	Error system_set_return_error = OK;
	uint64_t serial = 0, bridge_serial = 0;
	uint32_t library = 0;
	GDExtensionQualificationRecordV1 origin = {};
	GDExtensionQualificationUploadPrepareV1 preparation = {};
	GDExtensionQualificationRecordV2 range_origin = {};
	OriginalOperationIdentity operation;
	bool operation_bound = false;
	// Same original ticket owns the producer and every draw's real fact span.
	GDExtensionQualificationRecordV4 depth_origin = {};
	GDExtensionQualificationDepthReportV1 depth_report = {};
	struct DepthDraw {
		GDExtensionQualificationDepthDrawV1 origin = {};
		uint32_t first_fact = UINT32_MAX, fact_count = 0;
	};
	LocalVector<DepthDraw> depth_draws;
	Vector<uint8_t> depth_push;
	bool depth_bound = false;

	CheckedRecordAppend capture_append, body_append;
	bool multi_readback = false;
	bool method_gates_bound = false;
	GDExtensionQualificationMethodRecordV1 method_origin = {};
	uint64_t additional_readback_serials[5] = {};
	uint64_t original_readback_serial = 0;
	Ref<RenderingDevice::BufferGetDataResult> additional_results[5];
	uint32_t additional_copies_joined[5] = {};
	GDExtensionQualificationReportV1 report = {};
	GDExtensionSystemScalarReportV1 system_report = {};
	LocalVector<GDExtensionQualificationFactV1> facts;
	struct GraphMember {
		RDG::RecordHandle handle;
		uint32_t fact = 0, frame = 0, path_length = 0;
		uint64_t epoch = 0;
		bool sealed = false, returned = false;
	};
	using NativeMember = NativeSourceMember;
	const NativeSourceOrigin source_origin;
	LocalVector<GraphMember> graphs;
	LocalVector<NativeMember> natives;
	// Registry mutex owns the accounting. Facts and exact native identities
	// remain append-only until the original ACK, including completed sources.
	QualificationFactCredits credits;
	uint32_t credit_graph_plan = 0, credit_main_plan = 0, credit_copy_plan = 0;
	struct WorkerCredit {
		uint32_t worker = 0, frame = 0, remaining = 0;
		uint64_t operation = 0, epoch = 0;
	};
	LocalVector<WorkerCredit> worker_credits;
	LocalVector<uint64_t> admitted_native_serials;

	struct Upload {
		GDExtensionQualificationUploadPlanV1 plan = {};
		RenderingDevice::QualificationUploadProgress progress;
		GDExtensionQualificationUploadReportV1 report = {};
		uint64_t last_request_revision = 0;
		bool attempted = false, failed = false;
	};
	LocalVector<Upload> uploads;
	LocalVector<QualificationResource *> texture_uploads;
	Ref<RenderingDevice::BufferGetDataResult> result;
	LocalVector<RID> resource_pins;
	LocalVector<QualificationPhysicalReturn *> physical_uses;
	RDG::RecordHandle capture, body;
	uint32_t frame_refs = 0, readback_copies_joined = 0, accepted_rt_refs = 0;
	uint32_t live_ticket_index = UINT32_MAX;
	uint32_t ticket_slot = UINT32_MAX;
	bool prepared = false, recorded = false, recording = false, queued = false, acknowledged = false, queue_ref_credit = false, unacknowledged_tracked = false;
	std::atomic<bool> admission_closed{ false };
	bool stop_requested = false, continuation_pending = false;
	uint32_t ordering_path_length = 0;
	bool ordering_closed = false, append_failed = false, mapping_failed = false, observation_dirty = false;
	bool resources_returned = false;
#ifdef TESTS_ENABLED
	bool test_system_append_unknown_injected = false;
	bool test_system_set_return_error_injected = false;
	bool test_inject_system_append_unknown() {
		if (!system_scalar || test_system_append_unknown_injected || body_append.state != CheckedRecordAppend::State::Appended || !body_append.handle.is_valid()) {
			return false;
		}
		test_system_append_unknown_injected = true;
		body_append.state = CheckedRecordAppend::State::Unknown;
		body_append.handle = {};
		body_append.error = FAILED;
		return true;
	}
	bool test_inject_system_set_return_error() {
		if (!system_scalar || test_system_set_return_error_injected || !physically_retired.load() || system_set.is_null() || system_set_return_error != OK) {
			return false;
		}
		MutexLock lock(system_set_physical.mutex);
		if (system_set_physical.free_event) {
			return false;
		}
		test_system_set_return_error_injected = true;
		return true;
	}
#endif
	void remember_system_set_return_error(Error p_error) {
		if (!system_scalar || !physically_retired.load() || system_set.is_null() || p_error == OK || p_error == ERR_BUSY || system_set_return_error != OK) {
			return;
		}
		MutexLock lock(system_set_physical.mutex);
		// A completed computation can still own an unreturned internal set. Keep
		// that retirement failure separate from its immutable computation report.
		// An already returned set cannot inherit an unrelated maintenance failure.
		if (!system_set_physical.free_event) {
			system_set_return_error = p_error;
		}
	}
	void finish_system_append(Error p_error) {
		recording = false;
		if (body_append.state == CheckedRecordAppend::State::Unknown) {
			// No recoverable graph handle does not prove no native effect. Keep the
			// original physical pins quarantined; publish exposes possible_count and
			// Unknown without inventing a graph/native completion member.
			mapping_failed = true;
			observation_dirty = true;
			if (p_error == OK) {
				p_error = FAILED;
			}
		}
		if (p_error != OK) {
			append_failed = true;
			if (report.native_error == OK) {
				report.native_error = p_error;
			}
		}
	}

	uint32_t readback_count() const { return method_gates_bound ? 6 : multi_readback ? range_origin.readback_count
																					 : 1; }
	Ref<RenderingDevice::BufferGetDataResult> &readback_result(uint32_t index) { return index ? additional_results[index - 1] : result; }
	const Ref<RenderingDevice::BufferGetDataResult> &readback_result(uint32_t index) const { return index ? additional_results[index - 1] : result; }
	uint64_t readback_serial(uint32_t index) const { return index ? additional_readback_serials[index - 1] : original_readback_serial; }
	bool readback_complete(uint32_t index) const {
		const auto &owned = readback_result(index);
		if (owned.is_null()) {
			return false;
		}
		const auto range = readback_range(index);
		const ReadbackSourceState state = { owned->request_serial, owned->source_backing_serial, owned->source_offset, owned->source_size, owned->issued_size, owned->completed_size, uint64_t(owned->bytes.size()), owned->error, owned->delivered };
		return same_request_readback_complete(state, readback_serial(index), range.observed_backing_serial, range.readback_offset, range.readback_size);
	}
	uint32_t &readback_cursor(uint32_t index) { return index ? additional_copies_joined[index - 1] : readback_copies_joined; }
	GDExtensionQualificationReadbackRangeV1 readback_range(uint32_t index) const {
		if (method_gates_bound && index >= 3) {
			return method_origin.gates[index - 3];
		}
		if (multi_readback) {
			return range_origin.readbacks[index];
		}
		if (system_scalar) {
			return { system_origin.output.rid, system_origin.output_allocation_generation, system_origin.output.backing_serial, system_origin.output_offset, uint64_t(system_origin.output_word_count) * sizeof(uint32_t), 0, UINT32_MAX };
		}
		return { origin.readback_buffer, origin.source_allocation_generation, origin.observed_backing_serial, origin.readback_offset, origin.readback_size, 0, GDEXTENSION_QUALIFICATION_READBACK_NUMERIC_RAW_OUTPUT_V1 };
	}
	bool body_returned_successfully() const {
		if (mapping_failed) {
			return false;
		}
		for (const auto &graph : graphs) {
			if (facts[graph.fact].semantic_kind == 2) {
				const auto &body_fact = facts[graph.fact];
				if (!graph.sealed || !graph.returned || body_fact.issue != 1 || body_fact.completion != 2 || body_fact.error) {
					return false;
				}
				bool mapped = false;
				// Later readback frames may acquire their own pending hidden sources.
				// Only the original Body frame/slot and its hidden sources prove Body.
				for (const auto &native : natives) {
					if (native.frame == graph.frame && native.epoch == graph.epoch && (native.slot == UINT32_MAX || native.slot == body_fact.command_slot)) {
						const auto &fact = facts[native.fact];
						if (fact.issue != 1 || fact.completion != 2 || fact.error) {
							return false;
						}
						if (native.slot == body_fact.command_slot) {
							mapped = true;
						}
					}
				}
				return mapped;
			}
		}
		return false;
	}

	std::atomic<bool> physically_retired{ false };
};

// Common storage of the existing bridge children. No new registry or authority.
struct QualificationResource {
	uint64_t serial = 0, rid = 0, object_serial = 0, retire_serial = 0, dependency_serial = 0;
	uint32_t kind = 0, accepted_rt_refs = 0;
	uint32_t resource_slot = UINT32_MAX;
	uint32_t live_resource_index = UINT32_MAX;
	GDExtensionQualificationSourceV1 source = {};
	GDExtensionQualificationResourceBackingV1 backing = {};
	GDExtensionQualificationResourceRetireV1 retirement = {};
	GDExtensionQualificationResourceRetireReportV1 report = {};
	QualificationPhysicalReturn physical;
	Error maintenance_error = OK;
	bool creating = true, retiring = false, queued = false, acknowledged = false, cleanup_serial_reserved = false, queue_ref_credit = false, unacknowledged_tracked = false;
	uint64_t upload_ticket = 0, last_upload_revision = 0;
	GDExtensionQualificationTextureUploadV1 upload_origin = {};
	RenderingDevice::QualificationUploadProgress upload;
	GDExtensionQualificationUploadReportV1 upload_report = {};
	bool upload_attempted = false, upload_failed = false;
};

// Fixed transport storage owned by this same bridge. It carries API calls,
// never GPU completion truth, DSO pointers, Callables, or another ticket.
struct QualificationRtCell {
	bool height_service_v2 = false;
	GDExtensionSceneDepthServiceRequestV2 height_request = {};
	QualificationHeightPaidLedger height_paid;
	// Non-owning identities are pinned by this cell's accepted_rt_refs on the original child.
	// Reserve adds no object Ref; dispatch adds the explicit transient holds below.
	// Scene sample gates must account for these known execution holds.
	RefCounted *height_frame_identity = nullptr;
	RefCounted *height_owner_identity = nullptr;
	NativeHeightRange *height_range_identity = nullptr;
	Ref<RefCounted> height_execution_frame_hold;
	Ref<RefCounted> height_execution_owner_hold;
	Ref<NativeHeightRange> height_execution_range_hold;
	NativeHeightRange::Snapshot height_snapshot;
	GDExtensionStorageSceneDepthReportV1 height_report = {};
	bool height_row_admitted = false;
	GDExtensionQualificationRtConfigV1 config = {};
	GDExtensionQualificationRtRequestV1 header = {};
	Vector<uint8_t> request, payload, result;
	Vector<GDExtensionQualificationUploadSegmentV1> segments;
	uint64_t serial = 0, retired_operation = 0, cleanup_child_serial = 0;
	uint64_t raster_serial = 0;
	uint64_t scene_depth_serial = 0;
	QualificationTicket *ticket = nullptr;
	LocalVector<QualificationResource *> resource_refs;
	GDExtensionDeviceSessionResultV1 call_result = {};
	uint32_t state = 0, result_bytes = 0, segment_count = 0;
	bool ever_accepted = false, occupied = false, active = false, queued = false, executing = false, observed = false, admission_consumed = false, slot_ref_credit = false, queue_ref_credit = false, queue_ref_reserved = false;
};

// Storage belongs to the original Registry. Public numeric observations never
// create one of these children. The parent CodeHolder cannot return while live.
struct Registry::QualificationBridge {
	uint64_t serial = 0;
	uint32_t library = 0;
	uint32_t device = 0;
	uint64_t epoch = 0;
	HolderRetirement *holder = nullptr;
	static constexpr uint32_t MAX_RT_SLOTS = 64;
	LocalVector<QualificationRtCell *> rt_cells;
	GDExtensionQualificationRtConfigV1 rt_config = {};
	bool rt_ever_accepted = false;
	uint64_t rt_retired_highwater = 0;
	QualificationRtCell *rt_slot0() const {
		return rt_cells.is_empty() ? nullptr : rt_cells[0];
	}
	QualificationRtCell *find_rt_by_serial(uint64_t p_serial) const {
		if (!p_serial) {
			return nullptr;
		}
		for (uint32_t i = 0; i < rt_cells.size(); ++i) {
			QualificationRtCell *cell = rt_cells[i];
			if (cell && cell->occupied && cell->serial == p_serial) {
				return cell;
			}
		}
		return nullptr;
	}
	QualificationRtCell *find_rt_by_operation(uint64_t p_operation_serial) const {
		if (!p_operation_serial) {
			return nullptr;
		}
		for (uint32_t i = 0; i < rt_cells.size(); ++i) {
			QualificationRtCell *cell = rt_cells[i];
			if (cell && cell->occupied &&
					((cell->height_service_v2 && cell->height_request.operation_serial == p_operation_serial) ||
							(!cell->height_service_v2 && cell->header.operation_serial == p_operation_serial))) {
				return cell;
			}
		}
		return nullptr;
	}
	QualificationRtCell *find_free_rt_cell() const {
		for (uint32_t i = 0; i < rt_cells.size(); ++i) {
			QualificationRtCell *cell = rt_cells[i];
			if (cell && !cell->occupied) {
				return cell;
			}
		}
		return nullptr;
	}
	template <typename Pred>
	bool any_rt_occupied_matching(Pred &&p_pred) const {
		for (uint32_t i = 0; i < rt_cells.size(); ++i) {
			const QualificationRtCell *cell = rt_cells[i];
			if (cell && cell->occupied && p_pred(*cell)) {
				return true;
			}
		}
		return false;
	}
	struct StorageFrontier {
		uint64_t closed = 0, completed = 0;
		uint32_t cursor = 0, reserved = 0;
	};
	static_assert(sizeof(StorageFrontier) == 24);
	static constexpr uint32_t STORAGE_DOMAIN_MAX_SLOTS = 4096;
	StorageFrontier *storage_frontiers = nullptr;
	uint32_t storage_slot_count = 0;
	bool storage_namespace_seen = false;
	~QualificationBridge() {
		if (storage_frontiers) {
			Memory::free_static(storage_frontiers, false);
		}
	}
	bool storage_generation_closed(const GDExtensionStorageCreateRequestV1 &origin) const {
		return storage_frontiers && origin.allocation_slot < storage_slot_count && origin.allocation_generation <= storage_frontiers[origin.allocation_slot].closed;
	}
	uint64_t height_grant_highwater = 0; // Survives cell release; replay never refills quota.
	bool closing = false;
	bool cleanup_refs_reserved = false, cleanup_slot_in_use = false, cleanup_queue_in_use = false;
	uint32_t children = 0;
	// Registry mutex is held by the caller. The credit remains a real retained
	// library reference while it is transferred to the original queue work.
	bool claim_cleanup_queue(bool &queued, bool &credit) {
		if (!cleanup_refs_reserved || cleanup_queue_in_use || queued || credit) {
			return false;
		}
		queued = true;
		credit = true;
		cleanup_queue_in_use = true;
		++children;
		return true;
	}
	void release_cleanup_queue(bool &queued, bool &credit) {
		CRASH_COND(!queued || !credit || !cleanup_queue_in_use || !children);
		queued = false;
		credit = false;
		cleanup_queue_in_use = false;
		--children;
	}
	static constexpr uint32_t CHILD_CAPACITY = 512;
	static constexpr uint32_t UNIT_CHILD_CAPACITY = 4096;
	static constexpr uint32_t TICKET_CAPACITY = 65536;
	static constexpr uint32_t RESOURCE_CAPACITY = 65536;
	// Finite engineering Storage table, independent of World/System/U08 grants.
	// Original private-ref/serial/history gates still limit actual admission.
	// ACKed-but-pinned metadata keeps its slot until original collection.
	static constexpr uint32_t STORAGE_CHILD_CAPACITY = 32768;
	// Origins, including collected cold entries, retain their independent
	// finite session credit until bridge close; physical refunds do not reset it.
	static constexpr uint32_t STORAGE_HISTORY_CAPACITY = STORAGE_CHILD_CAPACITY * 4;
	// Live-window uninstalled-frontier FIFO lookback caps (B-021.2): bound retired
	// origin maps/buckets under dynamic spawn/destroy churn while preserving
	// recent-frame replay/diagnostic lookback and full headless qualification tests.
	static constexpr uint32_t STORAGE_LIVE_RETIRED_CAP = 4096;
	static constexpr uint32_t UNIT_LIVE_RETIRED_CAP = 4096;
	static constexpr uint32_t RASTER_LIVE_RETIRED_CAP = 4096;
	static constexpr uint32_t SCENE_DEPTH_LIVE_RETIRED_CAP = 1024;
	static constexpr uint32_t RESOURCE_LIVE_RETIRED_CAP = 4096;
	static constexpr uint32_t TICKET_LIVE_RETIRED_CAP = 8192;
	static constexpr uint32_t MAX_ACKNOWLEDGED_TICKET_ORIGINS = TICKET_CAPACITY;
	bool has_live_swapchain(const RenderingDevice *p_rd) const {
		return p_rd && !p_rd->screen_swap_chains.is_empty();
	}
	uint32_t storage_retired_cap_for(const RenderingDevice *p_rd) const {
		return (!storage_frontiers && has_live_swapchain(p_rd)) ? STORAGE_LIVE_RETIRED_CAP : UINT32_MAX;
	}
	// Preserve the legacy SceneDepth envelope; size NativeUnit hot/cold capacity for multi-system Full preparation.
	static constexpr uint32_t SCENE_DEPTH_HISTORY_CAPACITY = CHILD_CAPACITY * 10;
	static constexpr uint32_t UNIT_HISTORY_CAPACITY = UNIT_CHILD_CAPACITY * 8;
	QualificationChildHistory<GDExtensionStorageCreateRequestV1, STORAGE_HISTORY_CAPACITY> storage_origins;
	QualificationChildHistory<GDExtensionNativeUnitCreateRequestV1, UNIT_HISTORY_CAPACITY> unit_origins;
	QualificationChildHistory<GDExtensionQualificationRasterCreateV1, UNIT_HISTORY_CAPACITY> raster_origins;
	QualificationChildHistory<GDExtensionStorageSceneDepthQuoteRequestV1, SCENE_DEPTH_HISTORY_CAPACITY> scene_depth_origins;
	// Qualification custody of the original K owner. This same Ref is kept
	// through actual child return; it grants no producer Complete or E05 charge.
	struct SceneDepth {
		uint64_t serial = 0, retire_serial = 0, dependency_serial = 0;
		uint32_t history_index = UINT32_MAX, accepted_rt_refs = 0;
		GDExtensionStorageSceneDepthQuoteRequestV1 origin = {};
		GDExtensionStorageSceneDepthCreateRequestV1 creation = {};
		GDExtensionStorageSceneDepthRetireRequestV1 retirement = {};
		NativeDepthAllocationQuote native_quote;
		Ref<RendererRD::ParticlesStorage::HeightFrameResources> native_owner;
		RID native_scene_source;
		// Same original child retains its checked producer and failure prefix.
		Ref<RendererRD::ParticlesStorage::HeightFrame> native_frame;
		GDExtensionStorageSceneDepthQuoteV1 quote = {};
		GDExtensionStorageSceneDepthReportV1 report = {}, create_report = {};
		// Native operation in flight is distinct from retirement having started.
		bool native_operation = false;
		SceneHeightPublication publication;
		bool quoting = true, create_attempted = false, retiring = false, acknowledged = false, cleanup_serial_reserved = false, unacknowledged_tracked = false;
	};
	SceneDepth *scene_depth[CHILD_CAPACITY] = {};
	struct Storage {
		uint64_t serial = 0, retire_serial = 0, dependency_serial = 0;
		uint32_t history_index = UINT32_MAX;
		uint32_t storage_slot = UINT32_MAX;
		uint32_t live_storage_index = UINT32_MAX;
		GDExtensionStorageCreateRequestV1 origin = {};
		GDExtensionStorageBackingV1 backing = {};
		GDExtensionStorageRetireRequestV1 retirement = {};
		GDExtensionStorageRetireReportV1 report = {};
		QualificationPhysicalReturn physical;
		Error maintenance_error = OK;
		bool creating = true, retiring = false, queued = false, acknowledged = false, cleanup_serial_reserved = false, queue_ref_credit = false, unacknowledged_tracked = false;
	};
	// Original bridge child for a method texture. The producer and typed
	// retire transaction must bind this cell before it can be admitted by wire.
	struct Texture : QualificationResource {
		GDExtensionQualificationTextureCreateV1 origin = {};
		// Published only by the original complete known depth business end.
		// Pending descriptor admission never writes these content observations.
		uint64_t produced_ticket = 0, produced_raster = 0, content_revision = 0;
		OriginalOperationIdentity produced_operation;
	};
	struct Sampler : QualificationResource {
		GDExtensionQualificationSamplerCreateV1 origin = {};
	};
	struct UniformSet : QualificationResource {
		GDExtensionQualificationSetCreateV1 origin = {};
		LocalVector<GDExtensionQualificationUniformBindingV1> bindings;
	};
	struct RasterPayload {
		GDExtensionQualificationRasterCreateV1 origin = {};
		GDExtensionQualificationRasterBackingV1 backing = {};
		GDExtensionQualificationRasterRetireRequestV1 retirement = {};
		GDExtensionQualificationRasterRetireReportV1 report = {};
		QualificationPhysicalReturn framebuffer;
		QualificationResource *target = nullptr;
		bool target_held = false;
	};
	struct NativeUnit {
		// Both profiles consume the original shared unit slot and origin envelope.
		RasterPayload *raster = nullptr;
		uint32_t accepted_rt_refs = 0;
		uint64_t serial = 0, retire_serial = 0, dependency_serial = 0;
		uint32_t history_index = UINT32_MAX;
		uint32_t unit_slot = UINT32_MAX;
		uint32_t live_unit_index = UINT32_MAX;
		GDExtensionNativeUnitCreateRequestV1 origin = {};
		GDExtensionNativeUnitBackingV1 backing = {};
		GDExtensionNativeUnitRetireReportV1 report = {};
		QualificationPhysicalReturn shader, pipeline;
		Error maintenance_error = OK;
		bool creating = true, retiring = false, queued = false, acknowledged = false, cleanup_serial_reserved = false, queue_ref_credit = false, unacknowledged_tracked = false;
	};
	void collect_retired_children_locked(uint32_t p_max_retired_storage = UINT32_MAX, bool p_live_swapchain = false);
	// Additive TESTS_ENABLED diagnostics; callers hold Registry::mutex.
	void trace_storage_child(Storage &child, const char *stage);
	// Read-only component accounting under Registry::mutex. These observations
	// do not include other ticket/typed/driver owners or grant a byte reservation.
	struct ChildMetadataStats {
		uint32_t storage_origin_credits = 0, unit_origin_credits = 0;
		uint32_t storage_cold_origins = 0, unit_cold_origins = 0;
		uint32_t storage_hot_cells = 0, unit_hot_cells = 0, untracked_test_cells = 0;
		uint64_t bridge_request_bytes = 0, origin_arena_request_bytes = 0;
		uint64_t hot_cell_request_bytes = 0, physical_pin_request_bytes = 0;
		uint64_t tracked_request_bytes() const { return bridge_request_bytes + origin_arena_request_bytes + hot_cell_request_bytes + physical_pin_request_bytes; }
	};
	ChildMetadataStats child_metadata_stats() const;
	struct StorageOriginKey {
		uint32_t allocation_slot = 0;
		uint32_t part = 0;
		uint64_t allocation_generation = 0;
		uint64_t create_attempt = 0;
		bool operator==(const StorageOriginKey &p_other) const {
			return allocation_slot == p_other.allocation_slot &&
					part == p_other.part &&
					allocation_generation == p_other.allocation_generation &&
					create_attempt == p_other.create_attempt;
		}
	};
	struct StorageOriginKeyHasher {
		static uint32_t hash(const StorageOriginKey &p_key) {
			uint32_t h = hash_murmur3_one_32(p_key.allocation_slot);
			h = hash_murmur3_one_32(p_key.part, h);
			h = hash_murmur3_one_64(p_key.allocation_generation, h);
			h = hash_murmur3_one_64(p_key.create_attempt, h);
			return hash_fmix32(h);
		}
	};
	struct FlatSerialSlotMap {
		struct Entry {
			uint64_t key = 0; // 0 = empty.
			uint32_t value = 0;
			uint32_t _pad = 0;
		};
		LocalVector<Entry> entries;
		uint32_t mask = 0;
		uint32_t count = 0;

		static _FORCE_INLINE_ uint32_t hash_key(uint64_t p_key) {
			p_key ^= p_key >> 33;
			p_key *= 0xff51afd7ed558ccdULL;
			p_key ^= p_key >> 33;
			return uint32_t(p_key);
		}
		_FORCE_INLINE_ bool is_empty() const { return count == 0; }
		_FORCE_INLINE_ uint32_t size() const { return count; }
		_FORCE_INLINE_ const uint32_t *getptr(uint64_t p_key) const {
			if (!p_key || count == 0) {
				return nullptr;
			}
			const Entry *data = entries.ptr();
			uint32_t pos = hash_key(p_key) & mask;
			for (;;) {
				const uint64_t k = data[pos].key;
				if (k == p_key) {
					return &data[pos].value;
				}
				if (k == 0) {
					return nullptr;
				}
				pos = (pos + 1u) & mask;
			}
		}
		void grow() {
			const uint32_t new_cap = entries.is_empty() ? 64u : (entries.size() << 1);
			LocalVector<Entry> next;
			next.resize(new_cap);
			for (uint32_t i = 0; i < new_cap; ++i) {
				next[i] = Entry{};
			}
			const uint32_t new_mask = new_cap - 1u;
			Entry *dst = next.ptr();
			for (uint32_t i = 0; i < entries.size(); ++i) {
				if (entries[i].key != 0) {
					uint32_t pos = hash_key(entries[i].key) & new_mask;
					while (dst[pos].key != 0) {
						pos = (pos + 1u) & new_mask;
					}
					dst[pos] = entries[i];
				}
			}
			entries = std::move(next);
			mask = new_mask;
		}
		void insert(uint64_t p_key, uint32_t p_value) {
			if (!p_key) {
				return;
			}
			if (entries.is_empty() || (count + 1u) * 2u >= entries.size()) {
				grow();
			}
			Entry *data = entries.ptr();
			uint32_t pos = hash_key(p_key) & mask;
			for (;;) {
				if (data[pos].key == p_key) {
					data[pos].value = p_value;
					return;
				}
				if (data[pos].key == 0) {
					data[pos].key = p_key;
					data[pos].value = p_value;
					++count;
					return;
				}
				pos = (pos + 1u) & mask;
			}
		}
		void erase(uint64_t p_key) {
			if (!p_key || count == 0) {
				return;
			}
			Entry *data = entries.ptr();
			uint32_t pos = hash_key(p_key) & mask;
			for (;;) {
				if (data[pos].key == 0) {
					return;
				}
				if (data[pos].key == p_key) {
					break;
				}
				pos = (pos + 1u) & mask;
			}
			--count;
			uint32_t hole = pos;
			uint32_t cur = (hole + 1u) & mask;
			while (data[cur].key != 0) {
				const uint32_t ideal = hash_key(data[cur].key) & mask;
				const uint32_t dist_cur = (cur - ideal) & mask;
				const uint32_t dist_hole = (cur - hole) & mask;
				if (dist_cur >= dist_hole) {
					data[hole] = data[cur];
					hole = cur;
				}
				cur = (cur + 1u) & mask;
			}
			data[hole] = Entry{};
		}
	};
	FlatSerialSlotMap storage_by_serial;
	HashMap<uint64_t, uint32_t> storage_by_retire_serial;
	HashMap<StorageOriginKey, uint32_t, StorageOriginKeyHasher> storage_by_origin;
	LocalVector<Storage *> live_storage;
	LocalVector<uint32_t> storage_free_slots;
	uint32_t storage_next_fresh_slot = 0;
	uint32_t storage_acknowledged_count = 0;
	HashMap<uint64_t, QualificationResource *> resources_by_serial;
	LocalVector<Texture *> live_textures;
	LocalVector<uint32_t> texture_free_slots;
	uint32_t texture_next_fresh_slot = 0;
	LocalVector<Sampler *> live_samplers;
	LocalVector<uint32_t> sampler_free_slots;
	uint32_t sampler_next_fresh_slot = 0;
	LocalVector<UniformSet *> live_sets;
	LocalVector<uint32_t> set_free_slots;
	uint32_t set_next_fresh_slot = 0;
	uint32_t resource_acknowledged_count = 0;
	struct ResourceOriginKey {
		GDExtensionQualificationSourceV1 source = {};
		uint64_t create_attempt = 0;
		bool operator==(const ResourceOriginKey &p_other) const {
			return create_attempt == p_other.create_attempt &&
					source.session_serial == p_other.source.session_serial &&
					source.generation == p_other.source.generation &&
					memcmp(source.digest, p_other.source.digest, sizeof(source.digest)) == 0;
		}
	};
	struct ResourceOriginKeyHasher {
		static uint32_t hash(const ResourceOriginKey &p_key) {
			uint32_t h = hash_murmur3_one_64(p_key.create_attempt);
			h = hash_murmur3_one_64(p_key.source.session_serial, h);
			h = hash_murmur3_one_64(p_key.source.generation, h);
			uint64_t words[4] = {};
			memcpy(words, p_key.source.digest, sizeof(words));
			for (uint32_t i = 0; i < 4; ++i) {
				h = hash_murmur3_one_64(words[i], h);
			}
			return hash_fmix32(h);
		}
	};
	struct SetOriginKey {
		uint64_t create_attempt = 0;
		uint64_t ticket_serial = 0;
		uint64_t unit_serial = 0;
		uint32_t shader_set = 0;
		bool operator==(const SetOriginKey &p_other) const {
			return create_attempt == p_other.create_attempt &&
					ticket_serial == p_other.ticket_serial &&
					unit_serial == p_other.unit_serial &&
					shader_set == p_other.shader_set;
		}
	};
	struct SetOriginKeyHasher {
		static uint32_t hash(const SetOriginKey &p_key) {
			uint32_t h = hash_murmur3_one_64(p_key.create_attempt);
			h = hash_murmur3_one_64(p_key.ticket_serial, h);
			h = hash_murmur3_one_64(p_key.unit_serial, h);
			h = hash_murmur3_one_32(p_key.shader_set, h);
			return hash_fmix32(h);
		}
	};
	struct RetiredSetOrigin {
		GDExtensionQualificationSetCreateV1 origin = {};
		LocalVector<GDExtensionQualificationUniformBindingV1> bindings;
	};
	template <typename Key, typename KeyHasher, typename Entry>
	struct RetiredOriginFifo {
		HashMap<Key, Entry, KeyHasher> map;
		LocalVector<Key> fifo;
		uint32_t fifo_head = 0;

		void insert(const Key &p_key, Entry &&p_entry, uint32_t p_cap) {
			if (!map.has(p_key)) {
				fifo.push_back(p_key);
			}
			map[p_key] = std::move(p_entry);
			trim(p_cap);
		}
		void trim(uint32_t p_cap) {
			if (p_cap == UINT32_MAX) {
				return;
			}
			while (map.size() > p_cap && fifo_head < fifo.size()) {
				map.erase(fifo[fifo_head++]);
			}
			if (fifo_head > 0 && (fifo_head >= fifo.size() || (fifo_head >= 1024u && fifo_head * 2u >= fifo.size()))) {
				const uint32_t rem = fifo.size() - fifo_head;
				for (uint32_t i = 0; i < rem; ++i) {
					fifo[i] = fifo[fifo_head + i];
				}
				fifo.resize(rem);
				fifo_head = 0;
			}
		}
		const Entry *find(const Key &p_key) const {
			return map.getptr(p_key);
		}
	};
	RetiredOriginFifo<ResourceOriginKey, ResourceOriginKeyHasher, GDExtensionQualificationTextureCreateV1> retired_texture_origins;
	RetiredOriginFifo<ResourceOriginKey, ResourceOriginKeyHasher, GDExtensionQualificationSamplerCreateV1> retired_sampler_origins;
	RetiredOriginFifo<SetOriginKey, SetOriginKeyHasher, RetiredSetOrigin> retired_set_origins;
	// O(1) unacknowledged child counter across all 7 bridge child arrays (BUG-149D).
	// Always mutated under Registry::mutex. Eliminates 270,848-pointer sweep in
	// qualification_trim_cleanup_ref_credits_locked.
	uint32_t unacknowledged_children = 0;
	// Compact list of active (unacknowledged) tickets for O(live_tickets) scan
	// inside collect_retired_children_locked instead of sweeping tickets[65536].
	LocalVector<QualificationTicket *> live_tickets;
	struct TicketOriginKey {
		uint64_t record_generation = 0;
		uint64_t request_nonce = 0;
		bool system_scalar = false;
		bool operator==(const TicketOriginKey &p_other) const {
			return record_generation == p_other.record_generation &&
					request_nonce == p_other.request_nonce &&
					system_scalar == p_other.system_scalar;
		}
	};
	struct TicketOriginKeyHasher {
		static uint32_t hash(const TicketOriginKey &p_key) {
			uint32_t h = hash_murmur3_one_64(p_key.record_generation);
			h = hash_murmur3_one_64(p_key.request_nonce, h);
			h = hash_murmur3_one_32(uint32_t(p_key.system_scalar), h);
			return hash_fmix32(h);
		}
	};
	HashMap<uint64_t, uint32_t> ticket_slot_by_serial;
	HashMap<TicketOriginKey, uint32_t, TicketOriginKeyHasher> ticket_slot_by_origin;
	HashMap<TicketOriginKey, uint8_t, TicketOriginKeyHasher> acknowledged_ticket_origins;
	LocalVector<TicketOriginKey> acknowledged_ticket_origin_fifo;
	uint32_t acknowledged_ticket_origin_fifo_head = 0;
	LocalVector<uint32_t> ticket_free_slots;
	uint32_t ticket_next_fresh_slot = 0;

	struct UnitOriginKey {
		uint32_t record_slot = 0;
		uint32_t physical_unit = 0;
		uint64_t preparation_generation = 0;
		uint64_t operation_serial = 0;
		bool operator==(const UnitOriginKey &p_other) const {
			return record_slot == p_other.record_slot &&
					physical_unit == p_other.physical_unit &&
					preparation_generation == p_other.preparation_generation &&
					operation_serial == p_other.operation_serial;
		}
	};
	struct UnitOriginKeyHasher {
		static uint32_t hash(const UnitOriginKey &p_key) {
			uint32_t h = hash_murmur3_one_32(p_key.record_slot);
			h = hash_murmur3_one_32(p_key.physical_unit, h);
			h = hash_murmur3_one_64(p_key.preparation_generation, h);
			h = hash_murmur3_one_64(p_key.operation_serial, h);
			return hash_fmix32(h);
		}
	};
	FlatSerialSlotMap unit_slot_by_serial;
	HashMap<uint64_t, uint32_t> unit_slot_by_retire_serial;
	HashMap<UnitOriginKey, uint32_t, UnitOriginKeyHasher> unit_slot_by_origin;
	LocalVector<NativeUnit *> live_units;
	LocalVector<uint32_t> unit_free_slots;
	uint32_t unit_next_fresh_slot = 0;
	uint32_t unit_acknowledged_count = 0;

	static TicketOriginKey ticket_origin_key(const QualificationTicket *p_ticket) {
		if (p_ticket->system_scalar) {
			return { p_ticket->system_origin.record_generation, p_ticket->system_origin.request_nonce, true };
		}
		return { p_ticket->origin.record_generation, p_ticket->origin.request_nonce, false };
	}

	template <typename T>
	void track_unacknowledged_child_locked(T *p_child) {
		CRASH_COND(!p_child || p_child->acknowledged || p_child->unacknowledged_tracked);
		p_child->unacknowledged_tracked = true;
		++unacknowledged_children;
	}
	template <typename T>
	void untrack_unacknowledged_child_locked(T *p_child) {
		if (p_child && p_child->unacknowledged_tracked) {
			CRASH_COND(unacknowledged_children == 0);
			--unacknowledged_children;
			p_child->unacknowledged_tracked = false;
		}
	}
	template <typename T>
	void acknowledge_child_locked(T *p_child) {
		CRASH_COND(!p_child || p_child->acknowledged);
		p_child->acknowledged = true;
		if (p_child->unacknowledged_tracked) {
			CRASH_COND(unacknowledged_children == 0);
			--unacknowledged_children;
			p_child->unacknowledged_tracked = false;
		}
	}
	uint32_t allocate_ticket_slot_locked() {
		while (!ticket_free_slots.is_empty()) {
			const uint32_t slot = ticket_free_slots[ticket_free_slots.size() - 1];
			if (slot < TICKET_CAPACITY && tickets.get_const(slot) == nullptr) {
				return slot;
			}
			ticket_free_slots.resize(ticket_free_slots.size() - 1);
		}
		while (ticket_next_fresh_slot < TICKET_CAPACITY && tickets.get_const(ticket_next_fresh_slot) != nullptr) {
			++ticket_next_fresh_slot;
		}
		return ticket_next_fresh_slot;
	}
	void track_ticket_locked(uint32_t p_slot, QualificationTicket *p_ticket) {
		CRASH_COND(p_slot >= TICKET_CAPACITY || !p_ticket || tickets.get_const(p_slot) != nullptr || p_ticket->live_ticket_index != UINT32_MAX);
		if (!ticket_free_slots.is_empty() && ticket_free_slots[ticket_free_slots.size() - 1] == p_slot) {
			ticket_free_slots.resize(ticket_free_slots.size() - 1);
		} else if (p_slot == ticket_next_fresh_slot) {
			++ticket_next_fresh_slot;
		} else if (p_slot < ticket_next_fresh_slot) {
			ticket_free_slots.erase_unordered(p_slot);
		} else {
			for (uint32_t i = ticket_next_fresh_slot; i < p_slot; ++i) {
				if (tickets.get_const(i) == nullptr) {
					ticket_free_slots.push_back(i);
				}
			}
			ticket_next_fresh_slot = p_slot + 1;
		}
		tickets[p_slot] = p_ticket;
		p_ticket->ticket_slot = p_slot;
		p_ticket->live_ticket_index = live_tickets.size();
		live_tickets.push_back(p_ticket);
		if (p_ticket->serial) {
			ticket_slot_by_serial.insert(p_ticket->serial, p_slot);
		}
		const TicketOriginKey key = ticket_origin_key(p_ticket);
		if (key.record_generation || key.request_nonce) {
			ticket_slot_by_origin.insert(key, p_slot);
		}
		track_unacknowledged_child_locked(p_ticket);
	}
	void remove_live_ticket_locked(QualificationTicket *p_ticket) {
		if (!p_ticket || p_ticket->live_ticket_index == UINT32_MAX) {
			return;
		}
		const uint32_t idx = p_ticket->live_ticket_index;
		CRASH_COND(idx >= live_tickets.size() || live_tickets[idx] != p_ticket);
		const uint32_t last = live_tickets.size() - 1;
		if (idx != last) {
			QualificationTicket *moved = live_tickets[last];
			live_tickets[idx] = moved;
			moved->live_ticket_index = idx;
		}
		live_tickets.resize(last);
		p_ticket->live_ticket_index = UINT32_MAX;
	}
	void untrack_ticket_locked(uint32_t p_slot, QualificationTicket *p_ticket) {
		CRASH_COND(p_slot >= TICKET_CAPACITY || !p_ticket);
		remove_live_ticket_locked(p_ticket);
		untrack_unacknowledged_child_locked(p_ticket);
		if (p_ticket->serial) {
			const uint32_t *found = ticket_slot_by_serial.getptr(p_ticket->serial);
			if (found && *found == p_slot) {
				ticket_slot_by_serial.erase(p_ticket->serial);
			}
		}
		const TicketOriginKey key = ticket_origin_key(p_ticket);
		if (key.record_generation || key.request_nonce) {
			const uint32_t *found = ticket_slot_by_origin.getptr(key);
			if (found && *found == p_slot) {
				ticket_slot_by_origin.erase(key);
			}
		}
		if (tickets[p_slot] == p_ticket) {
			tickets[p_slot] = nullptr;
			if (p_slot + 1 == ticket_next_fresh_slot) {
				--ticket_next_fresh_slot;
			} else if (p_slot < ticket_next_fresh_slot) {
				ticket_free_slots.push_back(p_slot);
			}
		}
		p_ticket->ticket_slot = UINT32_MAX;
	}
	void trim_acknowledged_ticket_origins_locked(uint32_t p_cap) {
		const uint32_t effective_cap = MIN(p_cap, MAX_ACKNOWLEDGED_TICKET_ORIGINS);
		while (acknowledged_ticket_origins.size() > effective_cap && acknowledged_ticket_origin_fifo_head < acknowledged_ticket_origin_fifo.size()) {
			acknowledged_ticket_origins.erase(acknowledged_ticket_origin_fifo[acknowledged_ticket_origin_fifo_head++]);
		}
		if (acknowledged_ticket_origin_fifo_head > 0 &&
				(acknowledged_ticket_origin_fifo_head >= acknowledged_ticket_origin_fifo.size() ||
						(acknowledged_ticket_origin_fifo_head >= 1024u && acknowledged_ticket_origin_fifo_head * 2u >= acknowledged_ticket_origin_fifo.size()))) {
			const uint32_t rem = acknowledged_ticket_origin_fifo.size() - acknowledged_ticket_origin_fifo_head;
			for (uint32_t i = 0; i < rem; ++i) {
				acknowledged_ticket_origin_fifo[i] = acknowledged_ticket_origin_fifo[acknowledged_ticket_origin_fifo_head + i];
			}
			acknowledged_ticket_origin_fifo.resize(rem);
			acknowledged_ticket_origin_fifo_head = 0;
		}
	}
	void record_acknowledged_ticket_origin_locked(const QualificationTicket *p_ticket, uint32_t p_cap = MAX_ACKNOWLEDGED_TICKET_ORIGINS) {
		if (!p_ticket) {
			return;
		}
		const TicketOriginKey key = ticket_origin_key(p_ticket);
		if (key.record_generation || key.request_nonce) {
			if (!acknowledged_ticket_origins.has(key)) {
				acknowledged_ticket_origin_fifo.push_back(key);
			}
			acknowledged_ticket_origins.insert(key, 1);
			trim_acknowledged_ticket_origins_locked(p_cap);
		}
	}
	bool has_acknowledged_ticket_origin_locked(bool p_system_scalar, uint64_t p_record_generation, uint64_t p_request_nonce) const {
		const TicketOriginKey key{ p_record_generation, p_request_nonce, p_system_scalar };
		return acknowledged_ticket_origins.has(key);
	}
	void acknowledge_ticket_locked(QualificationTicket *p_ticket) {
		acknowledge_child_locked(p_ticket);
		remove_live_ticket_locked(p_ticket);
	}
	QualificationTicket *find_ticket_by_serial_locked(uint64_t p_serial) const {
		if (!p_serial) {
			return nullptr;
		}
		if (const uint32_t *slot = ticket_slot_by_serial.getptr(p_serial)) {
			if (*slot < TICKET_CAPACITY) {
				QualificationTicket *ticket = tickets[*slot];
				if (ticket && ticket->serial == p_serial) {
					return ticket;
				}
			}
		}
#ifdef TESTS_ENABLED
		for (uint32_t i = 0; i < 2; ++i) {
			QualificationTicket *ticket = tickets[i];
			if (ticket && ticket->serial == p_serial) {
				return ticket;
			}
		}
#endif
		return nullptr;
	}
	QualificationTicket *find_ticket_by_origin_locked(bool p_system_scalar, uint64_t p_record_generation, uint64_t p_request_nonce) const {
		const TicketOriginKey key{ p_record_generation, p_request_nonce, p_system_scalar };
		if (const uint32_t *slot = ticket_slot_by_origin.getptr(key)) {
			if (*slot < TICKET_CAPACITY) {
				QualificationTicket *ticket = tickets[*slot];
				if (ticket && ticket->system_scalar == p_system_scalar) {
					const uint64_t gen = p_system_scalar ? ticket->system_origin.record_generation : ticket->origin.record_generation;
					const uint64_t nonce = p_system_scalar ? ticket->system_origin.request_nonce : ticket->origin.request_nonce;
					if (gen == p_record_generation && nonce == p_request_nonce) {
						return ticket;
					}
				}
			}
		}
#ifdef TESTS_ENABLED
		for (uint32_t i = 0; i < 2; ++i) {
			QualificationTicket *ticket = tickets[i];
			if (ticket && ticket->system_scalar == p_system_scalar) {
				const uint64_t gen = p_system_scalar ? ticket->system_origin.record_generation : ticket->origin.record_generation;
				const uint64_t nonce = p_system_scalar ? ticket->system_origin.request_nonce : ticket->origin.request_nonce;
				if (gen == p_record_generation && nonce == p_request_nonce) {
					return ticket;
				}
			}
		}
#endif
		return nullptr;
	}

	uint32_t allocate_unit_slot_locked() {
		while (!unit_free_slots.is_empty()) {
			const uint32_t slot = unit_free_slots[unit_free_slots.size() - 1];
			if (slot < UNIT_CHILD_CAPACITY && units.get_const(slot) == nullptr) {
				return slot;
			}
			unit_free_slots.resize(unit_free_slots.size() - 1);
		}
		while (unit_next_fresh_slot < UNIT_CHILD_CAPACITY && units.get_const(unit_next_fresh_slot) != nullptr) {
			++unit_next_fresh_slot;
		}
		return unit_next_fresh_slot;
	}
	void index_unit_slot_locked(uint32_t p_slot, NativeUnit *p_child) {
		CRASH_COND(p_slot >= UNIT_CHILD_CAPACITY || !p_child || units.get_const(p_slot) != nullptr || p_child->live_unit_index != UINT32_MAX);
		if (!unit_free_slots.is_empty() && unit_free_slots[unit_free_slots.size() - 1] == p_slot) {
			unit_free_slots.resize(unit_free_slots.size() - 1);
		} else if (p_slot == unit_next_fresh_slot) {
			++unit_next_fresh_slot;
		} else if (p_slot < unit_next_fresh_slot) {
			unit_free_slots.erase_unordered(p_slot);
		} else {
			for (uint32_t i = unit_next_fresh_slot; i < p_slot; ++i) {
				if (units.get_const(i) == nullptr) {
					unit_free_slots.push_back(i);
				}
			}
			unit_next_fresh_slot = p_slot + 1;
		}
		units[p_slot] = p_child;
		p_child->unit_slot = p_slot;
		p_child->live_unit_index = live_units.size();
		live_units.push_back(p_child);
		track_unacknowledged_child_locked(p_child);
		if (p_child->serial) {
			unit_slot_by_serial.insert(p_child->serial, p_slot);
		}
		if (p_child->retire_serial) {
			unit_slot_by_retire_serial.insert(p_child->retire_serial, p_slot);
		}
		const UnitOriginKey key{ p_child->origin.record_slot, p_child->origin.physical_unit, p_child->origin.preparation_generation, p_child->origin.operation_serial };
		unit_slot_by_origin.insert(key, p_slot);
	}
	void unindex_unit_slot_locked(uint32_t p_slot, NativeUnit *p_child) {
		CRASH_COND(p_slot >= UNIT_CHILD_CAPACITY || !p_child);
		untrack_unacknowledged_child_locked(p_child);
		if (p_child->live_unit_index != UINT32_MAX) {
			const uint32_t idx = p_child->live_unit_index;
			CRASH_COND(idx >= live_units.size() || live_units[idx] != p_child);
			const uint32_t last = live_units.size() - 1;
			if (idx != last) {
				NativeUnit *moved = live_units[last];
				live_units[idx] = moved;
				moved->live_unit_index = idx;
			}
			live_units.resize(last);
			p_child->live_unit_index = UINT32_MAX;
		}
		if (p_child->serial) {
			const uint32_t *found = unit_slot_by_serial.getptr(p_child->serial);
			if (found && *found == p_slot) {
				unit_slot_by_serial.erase(p_child->serial);
			}
		}
		if (p_child->retire_serial) {
			const uint32_t *found = unit_slot_by_retire_serial.getptr(p_child->retire_serial);
			if (found && *found == p_slot) {
				unit_slot_by_retire_serial.erase(p_child->retire_serial);
			}
		}
		const UnitOriginKey key{ p_child->origin.record_slot, p_child->origin.physical_unit, p_child->origin.preparation_generation, p_child->origin.operation_serial };
		const uint32_t *found_origin = unit_slot_by_origin.getptr(key);
		if (found_origin && *found_origin == p_slot) {
			unit_slot_by_origin.erase(key);
		}
		if (p_child->acknowledged && unit_acknowledged_count) {
			--unit_acknowledged_count;
		}
		if (units[p_slot] == p_child) {
			units[p_slot] = nullptr;
			if (p_slot + 1 == unit_next_fresh_slot) {
				--unit_next_fresh_slot;
			} else if (p_slot < unit_next_fresh_slot) {
				unit_free_slots.push_back(p_slot);
			}
		}
		p_child->unit_slot = UINT32_MAX;
	}
	void acknowledge_unit_locked(NativeUnit *p_child) {
		acknowledge_child_locked(p_child);
		++unit_acknowledged_count;
	}
	NativeUnit *find_unit_by_serial_locked(uint64_t p_serial) const {
		if (!p_serial) {
			return nullptr;
		}
		if (const uint32_t *slot = unit_slot_by_serial.getptr(p_serial)) {
			if (*slot < UNIT_CHILD_CAPACITY) {
				NativeUnit *child = units[*slot];
				if (child && child->serial == p_serial) {
					return child;
				}
			}
		}
#ifdef TESTS_ENABLED
		for (uint32_t i = 0; i < 2; ++i) {
			NativeUnit *child = units[i];
			if (child && child->serial == p_serial) {
				return child;
			}
		}
#endif
		return nullptr;
	}
	NativeUnit *find_unit_by_retire_serial_locked(uint64_t p_retire_serial) const {
		if (!p_retire_serial) {
			return nullptr;
		}
		if (const uint32_t *slot = unit_slot_by_retire_serial.getptr(p_retire_serial)) {
			if (*slot < UNIT_CHILD_CAPACITY) {
				NativeUnit *child = units[*slot];
				if (child && child->retire_serial == p_retire_serial) {
					return child;
				}
			}
		}
#ifdef TESTS_ENABLED
		for (uint32_t i = 0; i < 2; ++i) {
			NativeUnit *child = units[i];
			if (child && child->retire_serial == p_retire_serial) {
				return child;
			}
		}
#endif
		return nullptr;
	}
	NativeUnit *find_unit_by_origin_locked(const GDExtensionNativeUnitCreateRequestV1 &p_req) const {
		const UnitOriginKey key{ p_req.record_slot, p_req.physical_unit, p_req.preparation_generation, p_req.operation_serial };
		if (const uint32_t *slot = unit_slot_by_origin.getptr(key)) {
			if (*slot < UNIT_CHILD_CAPACITY) {
				NativeUnit *child = units[*slot];
				if (child && child->origin.record_slot == p_req.record_slot &&
						child->origin.preparation_generation == p_req.preparation_generation &&
						child->origin.operation_serial == p_req.operation_serial &&
						child->origin.physical_unit == p_req.physical_unit) {
					return child;
				}
			}
		}
#ifdef TESTS_ENABLED
		for (uint32_t i = 0; i < 2; ++i) {
			NativeUnit *child = units[i];
			if (child && child->origin.record_slot == p_req.record_slot &&
					child->origin.preparation_generation == p_req.preparation_generation &&
					child->origin.operation_serial == p_req.operation_serial &&
					child->origin.physical_unit == p_req.physical_unit) {
				return child;
			}
		}
#endif
		return nullptr;
	}

	uint32_t alloc_storage_slot_locked() {
		while (!storage_free_slots.is_empty()) {
			const uint32_t slot = storage_free_slots[storage_free_slots.size() - 1];
			storage_free_slots.resize(storage_free_slots.size() - 1);
			if (slot < STORAGE_CHILD_CAPACITY && storage.get_const(slot) == nullptr) {
				return slot;
			}
		}
		while (storage_next_fresh_slot < STORAGE_CHILD_CAPACITY) {
			const uint32_t slot = storage_next_fresh_slot++;
			if (storage.get_const(slot) == nullptr) {
				return slot;
			}
		}
		for (uint32_t i = 0; i < STORAGE_CHILD_CAPACITY; ++i) {
			if (storage.get_const(i) == nullptr) {
				return i;
			}
		}
		return STORAGE_CHILD_CAPACITY;
	}
	void index_storage_slot_locked(uint32_t p_slot, Storage *p_child) {
		CRASH_COND(p_slot >= STORAGE_CHILD_CAPACITY || !p_child || storage.get_const(p_slot) != nullptr || p_child->live_storage_index != UINT32_MAX);
		storage[p_slot] = p_child;
		p_child->storage_slot = p_slot;
		p_child->live_storage_index = live_storage.size();
		live_storage.push_back(p_child);
		track_unacknowledged_child_locked(p_child);
		if (p_child->serial) {
			storage_by_serial.insert(p_child->serial, p_slot);
		}
		if (p_child->retire_serial) {
			storage_by_retire_serial.insert(p_child->retire_serial, p_slot);
		}
		const StorageOriginKey key{ p_child->origin.allocation_slot, p_child->origin.part, p_child->origin.allocation_generation, p_child->origin.create_attempt };
		storage_by_origin.insert(key, p_slot);
	}
	void unindex_storage_slot_locked(uint32_t p_slot, Storage *p_child) {
		CRASH_COND(p_slot >= STORAGE_CHILD_CAPACITY || !p_child);
		untrack_unacknowledged_child_locked(p_child);
		if (p_child->live_storage_index != UINT32_MAX) {
			const uint32_t idx = p_child->live_storage_index;
			CRASH_COND(idx >= live_storage.size() || live_storage[idx] != p_child);
			const uint32_t last = live_storage.size() - 1;
			if (idx != last) {
				Storage *moved = live_storage[last];
				live_storage[idx] = moved;
				moved->live_storage_index = idx;
			}
			live_storage.resize(last);
			p_child->live_storage_index = UINT32_MAX;
		}
		if (p_child->serial) {
			const uint32_t *found = storage_by_serial.getptr(p_child->serial);
			if (found && *found == p_slot) {
				storage_by_serial.erase(p_child->serial);
			}
		}
		if (p_child->retire_serial) {
			const uint32_t *found = storage_by_retire_serial.getptr(p_child->retire_serial);
			if (found && *found == p_slot) {
				storage_by_retire_serial.erase(p_child->retire_serial);
			}
		}
		const StorageOriginKey key{ p_child->origin.allocation_slot, p_child->origin.part, p_child->origin.allocation_generation, p_child->origin.create_attempt };
		const uint32_t *found_origin = storage_by_origin.getptr(key);
		if (found_origin && *found_origin == p_slot) {
			storage_by_origin.erase(key);
		}
		if (p_child->acknowledged && storage_acknowledged_count) {
			--storage_acknowledged_count;
		}
		storage[p_slot] = nullptr;
		storage_free_slots.push_back(p_slot);
		p_child->storage_slot = UINT32_MAX;
	}
	Storage *find_storage_by_serial_locked(uint64_t p_serial) const {
		if (!p_serial) {
			return nullptr;
		}
		if (const uint32_t *slot = storage_by_serial.getptr(p_serial)) {
			if (*slot < STORAGE_CHILD_CAPACITY) {
				Storage *child = storage[*slot];
				if (child && child->serial == p_serial) {
					return child;
				}
			}
		}
#ifdef TESTS_ENABLED
		for (uint32_t i = 0; i < 2; ++i) {
			Storage *child = storage[i];
			if (child && child->serial == p_serial) {
				return child;
			}
		}
#endif
		return nullptr;
	}
	Storage *find_storage_by_retire_serial_locked(uint64_t p_retire_serial) const {
		if (!p_retire_serial) {
			return nullptr;
		}
		if (const uint32_t *slot = storage_by_retire_serial.getptr(p_retire_serial)) {
			if (*slot < STORAGE_CHILD_CAPACITY) {
				Storage *child = storage[*slot];
				if (child && child->retire_serial == p_retire_serial) {
					return child;
				}
			}
		}
#ifdef TESTS_ENABLED
		for (uint32_t i = 0; i < 2; ++i) {
			Storage *child = storage[i];
			if (child && child->retire_serial == p_retire_serial) {
				return child;
			}
		}
#endif
		return nullptr;
	}
	Storage *find_storage_by_origin_locked(const GDExtensionStorageCreateRequestV1 &p_req) const {
		const StorageOriginKey key{ p_req.allocation_slot, p_req.part, p_req.allocation_generation, p_req.create_attempt };
		if (const uint32_t *slot = storage_by_origin.getptr(key)) {
			if (*slot < STORAGE_CHILD_CAPACITY) {
				Storage *child = storage[*slot];
				if (child && child->origin.allocation_slot == p_req.allocation_slot &&
						child->origin.allocation_generation == p_req.allocation_generation &&
						child->origin.part == p_req.part &&
						child->origin.create_attempt == p_req.create_attempt) {
					return child;
				}
			}
		}
#ifdef TESTS_ENABLED
		for (uint32_t i = 0; i < 2; ++i) {
			Storage *child = storage[i];
			if (child && child->origin.allocation_slot == p_req.allocation_slot &&
					child->origin.allocation_generation == p_req.allocation_generation &&
					child->origin.part == p_req.part &&
					child->origin.create_attempt == p_req.create_attempt) {
				return child;
			}
		}
#endif
		return nullptr;
	}
	template <typename T, uint32_t BlockSize>
	static uint32_t allocate_resource_slot_impl(PagedSlotArray<T *, RESOURCE_CAPACITY, BlockSize> &p_array, LocalVector<uint32_t> &r_free_slots, uint32_t &r_next_fresh_slot) {
		while (!r_free_slots.is_empty()) {
			const uint32_t slot = r_free_slots[r_free_slots.size() - 1];
			if (slot < RESOURCE_CAPACITY && p_array.get_const(slot) == nullptr) {
				return slot;
			}
			r_free_slots.resize(r_free_slots.size() - 1);
		}
		while (r_next_fresh_slot < RESOURCE_CAPACITY && p_array.get_const(r_next_fresh_slot) != nullptr) {
			++r_next_fresh_slot;
		}
		return r_next_fresh_slot;
	}
	template <typename T, uint32_t BlockSize>
	void index_resource_slot_impl(PagedSlotArray<T *, RESOURCE_CAPACITY, BlockSize> &p_array, LocalVector<T *> &r_live, LocalVector<uint32_t> &r_free_slots, uint32_t &r_next_fresh_slot, uint32_t p_slot, T *p_child) {
		CRASH_COND(p_slot >= RESOURCE_CAPACITY || !p_child || p_array.get_const(p_slot) != nullptr || p_child->live_resource_index != UINT32_MAX);
		if (!r_free_slots.is_empty() && r_free_slots[r_free_slots.size() - 1] == p_slot) {
			r_free_slots.resize(r_free_slots.size() - 1);
		} else if (p_slot == r_next_fresh_slot) {
			++r_next_fresh_slot;
		} else if (p_slot < r_next_fresh_slot) {
			r_free_slots.erase_unordered(p_slot);
		} else {
			for (uint32_t i = r_next_fresh_slot; i < p_slot; ++i) {
				if (p_array.get_const(i) == nullptr) {
					r_free_slots.push_back(i);
				}
			}
			r_next_fresh_slot = p_slot + 1;
		}
		p_array[p_slot] = p_child;
		p_child->resource_slot = p_slot;
		p_child->live_resource_index = r_live.size();
		r_live.push_back(p_child);
		track_unacknowledged_child_locked(p_child);
		if (p_child->serial) {
			resources_by_serial.insert(p_child->serial, p_child);
		}
	}
	template <typename T, uint32_t BlockSize>
	void unindex_resource_slot_impl(PagedSlotArray<T *, RESOURCE_CAPACITY, BlockSize> &p_array, LocalVector<T *> &r_live, LocalVector<uint32_t> &r_free_slots, uint32_t &r_next_fresh_slot, uint32_t p_slot, T *p_child) {
		CRASH_COND(p_slot >= RESOURCE_CAPACITY || !p_child);
		untrack_unacknowledged_child_locked(p_child);
		if (p_child->live_resource_index != UINT32_MAX) {
			const uint32_t idx = p_child->live_resource_index;
			CRASH_COND(idx >= r_live.size() || r_live[idx] != p_child);
			const uint32_t last = r_live.size() - 1;
			if (idx != last) {
				T *moved = r_live[last];
				r_live[idx] = moved;
				moved->live_resource_index = idx;
			}
			r_live.resize(last);
			p_child->live_resource_index = UINT32_MAX;
		}
		if (p_child->serial) {
			QualificationResource *const *found = resources_by_serial.getptr(p_child->serial);
			if (found && *found == p_child) {
				resources_by_serial.erase(p_child->serial);
			}
		}
		if (p_child->acknowledged && resource_acknowledged_count) {
			--resource_acknowledged_count;
		}
		if (p_array.is_allocated(p_slot) && p_array[p_slot] == p_child) {
			p_array[p_slot] = nullptr;
			if (p_slot + 1 == r_next_fresh_slot) {
				--r_next_fresh_slot;
			} else if (p_slot < r_next_fresh_slot) {
				r_free_slots.push_back(p_slot);
			}
		}
		p_child->resource_slot = UINT32_MAX;
	}
	uint32_t allocate_texture_slot_locked() {
		return allocate_resource_slot_impl(textures, texture_free_slots, texture_next_fresh_slot);
	}
	void index_texture_slot_locked(uint32_t p_slot, Texture *p_child) {
		index_resource_slot_impl(textures, live_textures, texture_free_slots, texture_next_fresh_slot, p_slot, p_child);
	}
	void unindex_texture_slot_locked(uint32_t p_slot, Texture *p_child) {
		unindex_resource_slot_impl(textures, live_textures, texture_free_slots, texture_next_fresh_slot, p_slot, p_child);
	}
	uint32_t allocate_sampler_slot_locked() {
		return allocate_resource_slot_impl(samplers, sampler_free_slots, sampler_next_fresh_slot);
	}
	void index_sampler_slot_locked(uint32_t p_slot, Sampler *p_child) {
		index_resource_slot_impl(samplers, live_samplers, sampler_free_slots, sampler_next_fresh_slot, p_slot, p_child);
	}
	void unindex_sampler_slot_locked(uint32_t p_slot, Sampler *p_child) {
		unindex_resource_slot_impl(samplers, live_samplers, sampler_free_slots, sampler_next_fresh_slot, p_slot, p_child);
	}
	uint32_t allocate_set_slot_locked() {
		return allocate_resource_slot_impl(sets, set_free_slots, set_next_fresh_slot);
	}
	void index_set_slot_locked(uint32_t p_slot, UniformSet *p_child) {
		index_resource_slot_impl(sets, live_sets, set_free_slots, set_next_fresh_slot, p_slot, p_child);
	}
	void unindex_set_slot_locked(uint32_t p_slot, UniformSet *p_child) {
		unindex_resource_slot_impl(sets, live_sets, set_free_slots, set_next_fresh_slot, p_slot, p_child);
	}
	QualificationResource *find_resource_by_serial_locked(uint64_t p_serial, uint32_t p_kind = 0) const {
		if (!p_serial) {
			return nullptr;
		}
		if (QualificationResource *const *found = resources_by_serial.getptr(p_serial)) {
			QualificationResource *child = *found;
			if (child && child->serial == p_serial && (!p_kind || child->kind == p_kind)) {
				return child;
			}
		}
#ifdef TESTS_ENABLED
		for (uint32_t i = 0; i < 2; ++i) {
			if (textures[i] && textures[i]->serial == p_serial && (!p_kind || textures[i]->kind == p_kind)) {
				return textures[i];
			}
		}
		for (uint32_t i = 0; i < 2; ++i) {
			if (samplers[i] && samplers[i]->serial == p_serial && (!p_kind || samplers[i]->kind == p_kind)) {
				return samplers[i];
			}
		}
		for (uint32_t i = 0; i < 2; ++i) {
			if (sets[i] && sets[i]->serial == p_serial && (!p_kind || sets[i]->kind == p_kind)) {
				return sets[i];
			}
		}
#endif
		return nullptr;
	}
	template <typename Fn>
	bool any_storage_locked(Fn &&p_fn) const {
		for (Storage *child : live_storage) {
			if (child && p_fn(child)) {
				return true;
			}
		}
#ifdef TESTS_ENABLED
		for (uint32_t i = 0; i < 2; ++i) {
			Storage *child = storage[i];
			if (child && child->live_storage_index == UINT32_MAX && p_fn(child)) {
				return true;
			}
		}
#endif
		return false;
	}
	template <typename Fn>
	bool any_texture_locked(Fn &&p_fn) const {
		for (Texture *child : live_textures) {
			if (child && p_fn(child)) {
				return true;
			}
		}
#ifdef TESTS_ENABLED
		for (uint32_t i = 0; i < 2; ++i) {
			Texture *child = textures[i];
			if (child && child->live_resource_index == UINT32_MAX && p_fn(child)) {
				return true;
			}
		}
#endif
		return false;
	}
	template <typename Fn>
	bool any_sampler_locked(Fn &&p_fn) const {
		for (Sampler *child : live_samplers) {
			if (child && p_fn(child)) {
				return true;
			}
		}
#ifdef TESTS_ENABLED
		for (uint32_t i = 0; i < 2; ++i) {
			Sampler *child = samplers[i];
			if (child && child->live_resource_index == UINT32_MAX && p_fn(child)) {
				return true;
			}
		}
#endif
		return false;
	}
	template <typename Fn>
	bool any_set_locked(Fn &&p_fn) const {
		for (UniformSet *child : live_sets) {
			if (child && p_fn(child)) {
				return true;
			}
		}
#ifdef TESTS_ENABLED
		for (uint32_t i = 0; i < 2; ++i) {
			UniformSet *child = sets[i];
			if (child && child->live_resource_index == UINT32_MAX && p_fn(child)) {
				return true;
			}
		}
#endif
		return false;
	}
	template <typename Fn>
	bool any_unit_locked(Fn &&p_fn) const {
		for (NativeUnit *child : live_units) {
			if (child && p_fn(child)) {
				return true;
			}
		}
#ifdef TESTS_ENABLED
		for (uint32_t i = 0; i < 2; ++i) {
			NativeUnit *child = units[i];
			if (child && child->live_unit_index == UINT32_MAX && p_fn(child)) {
				return true;
			}
		}
#endif
		return false;
	}
	PagedSlotArray<QualificationTicket *, TICKET_CAPACITY, 256> tickets;
	PagedSlotArray<Storage *, STORAGE_CHILD_CAPACITY, 256> storage;
	PagedSlotArray<Texture *, RESOURCE_CAPACITY, 256> textures;
	PagedSlotArray<Sampler *, RESOURCE_CAPACITY, 256> samplers;
	PagedSlotArray<UniformSet *, RESOURCE_CAPACITY, 256> sets;
	PagedSlotArray<NativeUnit *, UNIT_CHILD_CAPACITY, 256> units;
};
inline void Registry::QualificationBridge::collect_retired_children_locked(uint32_t p_max_retired_storage, bool p_live_swapchain) {
	auto *bridge = this;
	const bool live_window = p_live_swapchain || p_max_retired_storage != UINT32_MAX;
	const uint32_t resource_retired_cap = live_window ? RESOURCE_LIVE_RETIRED_CAP : UINT32_MAX;
	// Registry::mutex excludes original forward/reverse ticket-pin writers.
	// Native ACK alone is insufficient: a retired ticket can still retain this
	// exact metadata address until its original release unlinks both directions.
	const auto referenced = [&](const QualificationPhysicalReturn &cell) {
		if (!cell.uses.is_empty() || cell.production_uses || cell.dependent_children.load()) {
			return true;
		}
		for (const auto *ticket : bridge->live_tickets) {
			if (ticket) {
				for (const auto *forward : ticket->physical_uses) {
					if (forward == &cell) {
						return true;
					}
				}
			}
		}
#ifdef TESTS_ENABLED
		// Synthetic unit tests may install a ticket directly into tickets[0..1]
		// without going through track_ticket_locked.
		for (uint32_t i = 0; i < 2; ++i) {
			const auto *ticket = bridge->tickets.get_const(i);
			if (ticket && ticket->live_ticket_index == UINT32_MAX) {
				for (const auto *forward : ticket->physical_uses) {
					if (forward == &cell) {
						return true;
					}
				}
			}
		}
#endif
		return false;
	};
	const auto referenced_resource = [&](const QualificationResource *child) {
		if (referenced(child->physical)) {
			return true;
		}
		if (child->kind == 1) {
			for (const auto *ticket : bridge->live_tickets) {
				if (ticket && ticket->texture_uploads.has(const_cast<QualificationResource *>(child))) {
					return true;
				}
			}
#ifdef TESTS_ENABLED
			for (uint32_t i = 0; i < 2; ++i) {
				const auto *ticket = bridge->tickets.get_const(i);
				if (ticket && ticket->live_ticket_index == UINT32_MAX && ticket->texture_uploads.has(const_cast<QualificationResource *>(child))) {
					return true;
				}
			}
#endif
		}
		return false;
	};
	const auto returned = [](const QualificationPhysicalReturn &cell) {
		return cell.rid ? cell.use_closed.load() && cell.enqueued && cell.free_event && cell.free_event == cell.reserved_event && !cell.event_capacity_reserved : !cell.event_capacity_reserved;
	};
	for (auto *&child : bridge->scene_depth) {
		if (!child || !child->acknowledged || child->quoting || child->native_operation || child->native_frame.is_valid() || child->accepted_rt_refs || child->cleanup_serial_reserved ||
				bridge->any_rt_occupied_matching([&](const QualificationRtCell &p_cell) { return p_cell.scene_depth_serial == child->serial; })) {
			continue;
		}
		bridge->scene_depth_origins.archive_retired_origin(child->history_index, child->serial, child->retire_serial, qualification_scene_depth_origin_hash(child->origin));
		if (live_window && bridge->scene_depth_origins.retired_count() > SCENE_DEPTH_LIVE_RETIRED_CAP) {
			bridge->scene_depth_origins.reclaim_oldest_retired(SCENE_DEPTH_LIVE_RETIRED_CAP);
		}
		memdelete(child);
		child = nullptr;
	}
	auto try_collect_storage = [&](Storage *child) -> bool {
		if (child && child->acknowledged) {
			trace_storage_child(*child, "collect_candidate");
		}
		if (!child || !child->acknowledged || child->history_index == UINT32_MAX || bridge->any_rt_occupied_matching([&](const QualificationRtCell &p_cell) { return p_cell.cleanup_child_serial == child->serial; }) || child->creating || child->queued || child->queue_ref_credit || child->cleanup_serial_reserved || child->maintenance_error != OK || referenced(child->physical)) {
			return false;
		}
		{
			MutexLock lock(child->physical.mutex);
			if (!returned(child->physical)) {
				return false;
			}
		}
		trace_storage_child(*child, "collect");
		if (bridge->storage_generation_closed(child->origin)) {
			bridge->storage_origins.release_collected(child->history_index, child->serial);
		} else {
			bridge->storage_origins.archive_retired_origin(child->history_index, child->serial, child->retire_serial, qualification_storage_origin_hash(child->origin));
			if (!bridge->storage_frontiers && p_max_retired_storage != UINT32_MAX && bridge->storage_origins.retired_count() > p_max_retired_storage) {
				bridge->storage_origins.reclaim_oldest_retired(p_max_retired_storage);
			}
		}
		return true;
	};
	if (bridge->storage_acknowledged_count > 0) {
		for (uint32_t i = bridge->live_storage.size(); i-- > 0;) {
			auto *child = bridge->live_storage[i];
			if (try_collect_storage(child)) {
				const uint32_t s = child->storage_slot;
				bridge->unindex_storage_slot_locked(s, child);
				memdelete(child);
			}
		}
	}
#ifdef TESTS_ENABLED
	for (uint32_t s = 0; s < 2; ++s) {
		if (!bridge->storage.is_allocated(s)) {
			continue;
		}
		auto *&child = bridge->storage[s];
		if (child && child->live_storage_index == UINT32_MAX && try_collect_storage(child)) {
			memdelete(child);
			child = nullptr;
		}
	}
#endif
	auto can_collect_resource = [&](QualificationResource *child) -> bool {
		if (!child || !child->acknowledged || child->creating || child->queued || child->queue_ref_credit || child->cleanup_serial_reserved || child->accepted_rt_refs || child->maintenance_error != OK ||
				bridge->any_rt_occupied_matching([&](const QualificationRtCell &p_cell) { return p_cell.cleanup_child_serial == child->serial || p_cell.resource_refs.has(child); }) ||
				referenced_resource(child)) {
			return false;
		}
		{
			MutexLock lock(child->physical.mutex);
			if (!returned(child->physical)) {
				return false;
			}
		}
		return true;
	};
	if (bridge->resource_acknowledged_count > 0) {
		for (uint32_t i = bridge->live_textures.size(); i-- > 0;) {
			auto *child = bridge->live_textures[i];
			if (can_collect_resource(child)) {
				const ResourceOriginKey key{ child->source, child->origin.create_attempt };
				GDExtensionQualificationTextureCreateV1 origin_copy = child->origin;
				bridge->retired_texture_origins.insert(key, std::move(origin_copy), resource_retired_cap);
				const uint32_t slot = child->resource_slot;
				bridge->unindex_texture_slot_locked(slot, child);
				memdelete(child);
			}
		}
		for (uint32_t i = bridge->live_samplers.size(); i-- > 0;) {
			auto *child = bridge->live_samplers[i];
			if (can_collect_resource(child)) {
				const ResourceOriginKey key{ child->source, child->origin.create_attempt };
				GDExtensionQualificationSamplerCreateV1 origin_copy = child->origin;
				bridge->retired_sampler_origins.insert(key, std::move(origin_copy), resource_retired_cap);
				const uint32_t slot = child->resource_slot;
				bridge->unindex_sampler_slot_locked(slot, child);
				memdelete(child);
			}
		}
		for (uint32_t i = bridge->live_sets.size(); i-- > 0;) {
			auto *child = bridge->live_sets[i];
			if (can_collect_resource(child)) {
				const SetOriginKey key{ child->origin.create_attempt, child->origin.ticket.handle_serial, child->origin.unit.handle_serial, child->origin.shader_set };
				RetiredSetOrigin archived{ child->origin, std::move(child->bindings) };
				bridge->retired_set_origins.insert(key, std::move(archived), resource_retired_cap);
				const uint32_t slot = child->resource_slot;
				bridge->unindex_set_slot_locked(slot, child);
				memdelete(child);
			}
		}
	}
	auto try_collect_unit = [&](NativeUnit *child) -> bool {
		if (!child || !child->acknowledged || child->history_index == UINT32_MAX || bridge->any_rt_occupied_matching([&](const QualificationRtCell &p_cell) { return p_cell.cleanup_child_serial == child->serial; }) || child->creating || child->queued || child->queue_ref_credit || child->cleanup_serial_reserved || child->maintenance_error != OK || child->accepted_rt_refs || referenced(child->shader) || referenced(child->pipeline) || (child->raster && referenced(child->raster->framebuffer))) {
			return false;
		}
		{
			MutexLock shader_lock(child->shader.mutex);
			MutexLock pipeline_lock(child->pipeline.mutex);
			if (!returned(child->shader) || !returned(child->pipeline)) {
				return false;
			}
		}
		if (child->raster) {
			{
				MutexLock framebuffer_lock(child->raster->framebuffer.mutex);
				if (!returned(child->raster->framebuffer) || child->raster->target_held) {
					return false;
				}
			}
			bridge->raster_origins.archive_retired_origin(child->history_index, child->serial, child->retire_serial, qualification_raster_origin_hash(child->raster->origin));
			if (live_window && bridge->raster_origins.retired_count() > RASTER_LIVE_RETIRED_CAP) {
				bridge->raster_origins.reclaim_oldest_retired(RASTER_LIVE_RETIRED_CAP);
			}
			memdelete(child->raster);
		} else {
			bridge->unit_origins.archive_retired_origin(child->history_index, child->serial, child->retire_serial, qualification_unit_origin_hash(child->origin));
			if (live_window && bridge->unit_origins.retired_count() > UNIT_LIVE_RETIRED_CAP) {
				bridge->unit_origins.reclaim_oldest_retired(UNIT_LIVE_RETIRED_CAP);
			}
		}
		return true;
	};
	if (bridge->unit_acknowledged_count > 0) {
		for (uint32_t i = bridge->live_units.size(); i-- > 0;) {
			auto *child = bridge->live_units[i];
			if (try_collect_unit(child)) {
				const uint32_t slot = child->unit_slot;
				bridge->unindex_unit_slot_locked(slot, child);
				memdelete(child);
			}
		}
	}
#ifdef TESTS_ENABLED
	for (uint32_t i = 0; i < 2; ++i) {
		if (!bridge->units.is_allocated(i)) {
			continue;
		}
		auto *&child = bridge->units[i];
		if (child && child->live_unit_index == UINT32_MAX && try_collect_unit(child)) {
			memdelete(child);
			child = nullptr;
		}
	}
#endif
	if (live_window) {
		if (bridge->unit_origins.retired_count() > UNIT_LIVE_RETIRED_CAP) {
			bridge->unit_origins.reclaim_oldest_retired(UNIT_LIVE_RETIRED_CAP);
		}
		if (bridge->raster_origins.retired_count() > RASTER_LIVE_RETIRED_CAP) {
			bridge->raster_origins.reclaim_oldest_retired(RASTER_LIVE_RETIRED_CAP);
		}
		if (bridge->scene_depth_origins.retired_count() > SCENE_DEPTH_LIVE_RETIRED_CAP) {
			bridge->scene_depth_origins.reclaim_oldest_retired(SCENE_DEPTH_LIVE_RETIRED_CAP);
		}
		bridge->retired_texture_origins.trim(RESOURCE_LIVE_RETIRED_CAP);
		bridge->retired_sampler_origins.trim(RESOURCE_LIVE_RETIRED_CAP);
		bridge->retired_set_origins.trim(RESOURCE_LIVE_RETIRED_CAP);
		bridge->trim_acknowledged_ticket_origins_locked(TICKET_LIVE_RETIRED_CAP);
	}
}

inline Registry::QualificationBridge::ChildMetadataStats Registry::QualificationBridge::child_metadata_stats() const {
	ChildMetadataStats stats;
#ifdef DEBUG_ENABLED
	constexpr uint64_t allocator_header = Memory::DATA_OFFSET;
#else
	constexpr uint64_t allocator_header = 0;
#endif
	stats.bridge_request_bytes = sizeof(*this) + allocator_header +
			(storage_frontiers ? uint64_t(storage_slot_count) * sizeof(StorageFrontier) + allocator_header : 0) +
			tickets.allocated_bytes() + storage.allocated_bytes() + textures.allocated_bytes() +
			samplers.allocated_bytes() + sets.allocated_bytes() + units.allocated_bytes();
	stats.storage_origin_credits = storage_origins.used_count() + scene_depth_origins.used_count();
	stats.unit_origin_credits = unit_origins.used_count() + raster_origins.used_count();
	stats.storage_cold_origins = storage_origins.retired_count() + scene_depth_origins.retired_count();
	stats.unit_cold_origins = unit_origins.retired_count() + raster_origins.retired_count();
	stats.origin_arena_request_bytes = storage_origins.allocated_bytes() + scene_depth_origins.allocated_bytes() + unit_origins.allocated_bytes() + raster_origins.allocated_bytes();
	const auto pin_bytes = [&](const QualificationPhysicalReturn &cell) {
		const uint64_t capacity = cell.uses.get_capacity();
		return capacity ? capacity * sizeof(QualificationTicket *) + allocator_header : 0;
	};
	for (const auto *child : scene_depth) {
		if (child) {
			++stats.storage_hot_cells;
			stats.hot_cell_request_bytes += sizeof(*child) + allocator_header;
		}
	}
	for (const auto *child : storage) {
		if (!child) {
			continue;
		}
		if (child->history_index == UINT32_MAX) {
			++stats.untracked_test_cells;
			continue;
		}
		++stats.storage_hot_cells;
		stats.hot_cell_request_bytes += sizeof(*child) + allocator_header;
		stats.physical_pin_request_bytes += pin_bytes(child->physical);
	}
	for (const auto *child : units) {
		if (!child) {
			continue;
		}
		if (child->history_index == UINT32_MAX) {
			++stats.untracked_test_cells;
			continue;
		}
		++stats.unit_hot_cells;
		stats.hot_cell_request_bytes += sizeof(*child) + allocator_header;
		stats.physical_pin_request_bytes += pin_bytes(child->shader) + pin_bytes(child->pipeline);
		if (child->raster) {
			stats.hot_cell_request_bytes += sizeof(*child->raster) + allocator_header;
			stats.physical_pin_request_bytes += pin_bytes(child->raster->framebuffer);
		}
	}
	return stats;
}

} //namespace GDExtensionDeviceExit
