/**************************************************************************/
/*  gdextension_qualification.cpp                                         */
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

#include "core/crypto/crypto_core.h"
#include "core/extension/gdextension.h"
#include "core/extension/gdextension_qualification_internal.h"
#include "core/object/object.h"
#include "core/os/os.h"
#include "core/os/thread.h"
#include "servers/rendering/rendering_server_default.h"
#include "servers/rendering/rendering_shader_container.h"

#ifdef __APPLE__
#include <malloc/malloc.h>

#include <atomic>
#endif

namespace GDExtensionDeviceExit {
namespace {
template <typename Bridge>
void trace_child_metadata(const Bridge &bridge, const char *kind, const char *stage, Error error = OK, uint32_t reason = 0) {
#ifdef TESTS_ENABLED
	if (OS::get_singleton() && OS::get_singleton()->has_environment("GODOT_QUALIFICATION_CAPACITY_TRACE")) {
		const auto stats = bridge.child_metadata_stats();
		print_line(vformat("QCHILD kind=%s stage=%s bridge=%d error=%d reason=%d children=%d storage_hot=%d storage_cold=%d storage_credits=%d unit_hot=%d unit_cold=%d unit_credits=%d untracked_cells=%d arena_request_bytes=%d tracked_request_bytes=%d", kind, stage, bridge.serial, int(error), reason, bridge.children, stats.storage_hot_cells, stats.storage_cold_origins, stats.storage_origin_credits, stats.unit_hot_cells, stats.unit_cold_origins, stats.unit_origin_credits, stats.untracked_test_cells, stats.origin_arena_request_bytes, stats.tracked_request_bytes()));
	}
#endif
}
GDExtensionDeviceSessionResultV1 result(Error error, uint32_t reason = 0) {
	return { int32_t(error), reason, 0, 0 };
}
template <class T>
bool aligned(const T *p) {
	return p && uintptr_t(p) % alignof(T) == 0;
}
bool separate(const void *a, size_t as, const void *b, size_t bs) {
	auto x = uintptr_t(a), y = uintptr_t(b);
	return x <= y ? as <= y - x : bs <= x - y;
}
bool valid_abi(const GDExtensionDeviceExitAbi *abi) {
	return aligned(abi) && abi->abi_version == 1 && abi->struct_size == sizeof(*abi) && !abi->reserved;
}
} //namespace
void Registry::QualificationBridge::trace_storage_child(Storage &child, const char *stage) {
#ifdef TESTS_ENABLED
	if (!OS::get_singleton() || !OS::get_singleton()->has_environment("GODOT_QUALIFICATION_CAPACITY_TRACE")) {
		return;
	}
	uint32_t slot = 0, forward_edges = 0;
	for (; slot < STORAGE_CHILD_CAPACITY && storage[slot] != &child; ++slot) {
	}
	for (const auto *ticket : live_tickets) {
		if (ticket) {
			for (const auto *cell : ticket->physical_uses) {
				if (cell == &child.physical) {
					++forward_edges;
					print_line(vformat("QCHILD_STORAGE_PIN v=1 stage=%s bridge=%d child=%d ticket=%d", stage, serial, child.serial, ticket->serial));
				}
			}
		}
	}
	for (uint32_t i = 0; i < 2; ++i) {
		const auto *ticket = tickets[i];
		if (ticket && ticket->live_ticket_index == UINT32_MAX) {
			for (const auto *cell : ticket->physical_uses) {
				if (cell == &child.physical) {
					++forward_edges;
					print_line(vformat("QCHILD_STORAGE_PIN v=1 stage=%s bridge=%d child=%d ticket=%d", stage, serial, child.serial, ticket->serial));
				}
			}
		}
	}
	bool returned;
	uint64_t rid, reserved_event, free_event;
	bool enqueued, closed, event_reserved;
	{
		MutexLock lock(child.physical.mutex);
		rid = child.physical.rid;
		reserved_event = child.physical.reserved_event;
		free_event = child.physical.free_event;
		enqueued = child.physical.enqueued;
		closed = child.physical.use_closed.load();
		event_reserved = child.physical.event_capacity_reserved;
		returned = rid ? closed && enqueued && free_event && free_event == reserved_event && !event_reserved : !event_reserved;
	}
	const QualificationRtCell *trace_rt = nullptr;
	bool rt_cleanup = false;
	for (uint32_t i = 0; i < rt_cells.size(); ++i) {
		const QualificationRtCell *cell = rt_cells[i];
		if (!cell || !cell->occupied) {
			continue;
		}
		if (!trace_rt) {
			trace_rt = cell;
		}
		if (cell->cleanup_child_serial == child.serial) {
			trace_rt = cell;
			rt_cleanup = true;
			break;
		}
	}
	print_line(vformat("QCHILD_STORAGE v=1 stage=%s bridge=%d library=%d device=%d epoch=%d cell_slot=%d child=%d history=%d origin_slot=%d generation=%d part=%d attempt=%d bytes=%d backing_rid=%d backing_serial=%d acknowledged=%d retiring=%d creating=%d queued=%d queue_credit=%d cleanup_credit=%d maintenance_error=%d rt_cleanup=%d rt_operation=%d rt_kind=%d rt_child=%d reverse_edges=%d forward_edges=%d production_use=%d dependents=%d returned=%d physical_rid=%d closed=%d enqueued=%d event_reserved=%d reserved_event=%d free_event=%d",
			stage, serial, library, device, epoch, slot, child.serial, child.history_index, child.origin.allocation_slot, child.origin.allocation_generation, child.origin.part, child.origin.create_attempt, child.origin.bytes, child.backing.rid, child.backing.backing_serial, int(child.acknowledged), int(child.retiring), int(child.creating), int(child.queued), int(child.queue_ref_credit), int(child.cleanup_serial_reserved), int(child.maintenance_error), int(rt_cleanup), trace_rt ? trace_rt->header.operation_serial : 0, trace_rt ? trace_rt->header.kind : 0, trace_rt ? trace_rt->cleanup_child_serial : 0, child.physical.uses.size(), forward_edges, int(child.physical.production_uses != nullptr), child.physical.dependent_children.load(), int(returned), rid, int(closed), int(enqueued), int(event_reserved), reserved_event, free_event));
#endif
}
Error Registry::qualification_bridge_locked(GDExtensionQualificationBridgeRefV1 ref, bool execution, bool admit, QualificationBridge *&out, RenderingDevice *&rd, uint32_t accepted_kind) {
	if (admit && is_production_metadata_entry()) {
		return ERR_UNAUTHORIZED;
	}
	if (ref.registry_instance != instance || !ref.handle_serial) {
		return ERR_INVALID_DATA;
	}
	for (auto *bridge : qualification_bridges) {
		if (!bridge || bridge->serial != ref.handle_serial) {
			continue;
		}
		auto &record = records[bridge->library];
		auto &device = device_records[bridge->device];
		if (!device.live || device.epoch != bridge->epoch || !device.object) {
			return ERR_UNAVAILABLE;
		}
		if (record.owner_thread != Thread::get_caller_id() && !execution) {
			return ERR_UNAUTHORIZED;
		}
		rd = Object::cast_to<RenderingDevice>(device.object);
		if (!rd || !rd->is_main_instance || rd != RenderingDevice::get_singleton()) {
			return ERR_INVALID_DATA;
		}
		if (execution && (device.execution_thread != Thread::get_caller_id() || rd->render_thread_id != Thread::get_caller_id())) {
			return ERR_UNAUTHORIZED;
		}
		const bool accepted = admit && execution && qualification_accepted_call_locked(bridge, accepted_kind);
		if (admit && (record.guard_enrollment != GuardEnrollment::QUALIFIED || ((bridge->closing || record.quiescing || record.close_started || rd->production_finalization_started.load(std::memory_order_acquire)) && !accepted))) {
			return ERR_BUSY;
		}
		if (!bridge->holder || bridge->holder->pending || bridge->holder->generation != record.snapshot.library_generation) {
			return ERR_INVALID_DATA;
		}
		out = bridge;
		return OK;
	}
	return ERR_DOES_NOT_EXIST;
}
GDExtensionDeviceSessionResultV1 Registry::qualification_open(const GDExtensionDeviceExitAbi *abi, GDExtensionDeviceExitSceneReadyContextRef frame, GDExtensionDeviceRegistryContextRef context, GDExtensionOriginalDeviceSessionRef session, GDExtensionDeviceExitLibraryCodeHoldRef code, GDExtensionQualificationBridgeRefV1 *out) {
	if (!valid_abi(abi) || !aligned(out) || !separate(abi, sizeof(*abi), out, sizeof(*out)) || out->registry_instance || out->handle_serial) {
		return result(ERR_INVALID_PARAMETER, 2);
	}
	Lock lock(*this);
	View *view = nullptr;
	Error error = resolve_borrow_locked(frame.registry_instance, frame.handle_serial, ViewDomain::SCENE_READY, view);
	if (error != OK) {
		return result(error, 14);
	}
	auto &record = records[view->record];
	if (!RegistrationContext::current || RegistrationContext::current->level_phase != LevelPhase::SCENE_READY || record.scene_ready_state != Record::SceneReadyState::IN_FRAME) {
		return result(ERR_UNAUTHORIZED, 14);
	}
	if (record.owner_thread != Thread::get_caller_id()) {
		return result(ERR_UNAUTHORIZED, 15);
	}
	if (record.guard_enrollment != GuardEnrollment::QUALIFIED || record.quiescing || record.close_started) {
		return result(ERR_UNAUTHORIZED, 16);
	}
	if (record.scene_ready_flavor == Record::SceneReadyFlavor::V2 &&
			(!(record.scene_install_plan.selected_features & GDEXTENSION_SCENE_INSTALL_RD_PAIR_V2) || !scene_install_plan_matches_locked(record))) {
		return { ERR_UNAVAILABLE, GDEXTENSION_DEVICE_SESSION_REASON_NATIVE_UNSUPPORTED_V1, 1, 0 };
	}

	DeviceRef *c = nullptr, *s = nullptr;
	error = device_ref_locked(context.registry_instance, context.handle_serial, false, c);
	if (error != OK) {
		return result(error, 9);
	}
	error = device_ref_locked(session.registry_instance, session.handle_serial, true, s);
	if (error != OK) {
		return result(error, 9);
	}
	if (c->library != view->record || s->library != view->record || c->device != s->device || !c->qualification_main || !s->qualification_main) {
		return result(ERR_UNAUTHORIZED, 16);
	}
	auto &device = device_records[c->device];
	auto *rd = Object::cast_to<RenderingDevice>(device.object);
	if (!rd || !rd->is_main_instance || rd != RenderingDevice::get_singleton() || !device.live || device.execution_thread != rd->render_thread_id || rd->production_finalization_started.load(std::memory_order_acquire)) {
		return result(ERR_UNAVAILABLE, 18);
	}
	HolderRetirement *holder = nullptr;
	if (code.registry_instance != instance || !code.handle_serial) {
		return result(ERR_INVALID_DATA, 9);
	}
	for (auto *h = record.holders; h; h = h->record_next) {
		if (h->typed_code_hold && h->handle_serial == code.handle_serial && !h->pending) {
			holder = h;
			break;
		}
	}
	if (!holder || holder->generation != record.snapshot.library_generation || holder->acquired_thread != record.owner_thread) {
		return result(ERR_UNAUTHORIZED, 16);
	}
	bool terminal = false;
	for (const auto &level : record.levels) {
		if (level.binding_action.serial && level.binding_action.serial == holder->terminal_action && !level.binding_action.returned && level.binding_action.generation == holder->generation && level.binding_action.owner_thread == record.owner_thread) {
			terminal = true;
		}
	}
	if (!terminal) {
		return result(ERR_UNAUTHORIZED, 16);
	}
	for (auto *bridge : qualification_bridges) {
		if (bridge && bridge->library == view->record && bridge->device == c->device) {
			return result(ERR_ALREADY_IN_USE, 16);
		}
	}
	uint32_t slot = INVALID_SLOT;
	for (uint32_t i = 0; i < RECORD_CAPACITY; ++i) {
		if (!qualification_bridges[i]) {
			slot = i;
			break;
		}
	}
	if (slot == INVALID_SLOT || record.private_refs >= private_limit || !qualification_serial_capacity(1) || holder->qualification_children == UINT32_MAX) {
		return result(ERR_PARAMETER_RANGE_ERROR, 19);
	}
	auto *bridge = memnew(QualificationBridge);
	qualification_serials.take(bridge->serial);
	bridge->library = view->record;
	bridge->device = c->device;
	bridge->epoch = device.epoch;
	bridge->holder = holder;
	++record.private_refs;
	++device.refs;
	++holder->qualification_children;
	qualification_bridges[slot] = bridge;
	*out = { instance, bridge->serial };
	return result(OK);
}
GDExtensionDeviceSessionResultV1 Registry::qualification_backing(GDExtensionQualificationBridgeRefV1 ref, uint64_t rid, GDExtensionQualificationBackingV1 *out) {
	if (!aligned(out)) {
		return result(ERR_INVALID_PARAMETER, 2);
	}
	*out = {};
	Lock lock(*this);
	QualificationBridge *bridge = nullptr;
	RenderingDevice *rd = nullptr;
	Error error = qualification_bridge_locked(ref, true, true, bridge, rd, 1);
	if (error != OK) {
		return result(error, error == ERR_UNAUTHORIZED ? 15 : 16);
	}
	auto *buffer = rd->storage_buffer_owner.get_or_null(RID::from_uint64(rid));
	if (!buffer || !buffer->backing_serial) {
		return result(ERR_DOES_NOT_EXIST, 7);
	}
	*out = { { 1, sizeof(GDExtensionDeviceExitAbi), 0 }, rid, buffer->backing_serial, buffer->size, uint64_t(buffer->usage) };
	return result(OK);
}
void Registry::qualification_trim_cleanup_ref_credits_locked(QualificationBridge *bridge) {
	if (bridge->storage_frontiers) {
		return;
	}
	if (!bridge->cleanup_refs_reserved || bridge->cleanup_slot_in_use || bridge->cleanup_queue_in_use) {
		return;
	}
	// O(1) check across all 7 bridge child arrays (BUG-149D).
	// Eliminates 270,848-pointer (2.17 MB) sweep on every retire/release.
	if (bridge->unacknowledged_children != 0) {
		return;
	}
#ifdef TESTS_ENABLED
	// Synthetic unit tests may install a child directly into bridge arrays
	// (e.g. fixture_sampler_child / fixture_texture_child) without using the
	// create API, leaving unacknowledged_children == 0 while slot 0..1 is live.
	for (uint32_t i = 0; i < 2; ++i) {
		if ((bridge->tickets.get_const(i) && !bridge->tickets.get_const(i)->acknowledged) ||
				(bridge->scene_depth[i] && !bridge->scene_depth[i]->acknowledged) ||
				(bridge->storage.get_const(i) && !bridge->storage.get_const(i)->acknowledged) ||
				(bridge->textures.get_const(i) && !bridge->textures.get_const(i)->acknowledged) ||
				(bridge->samplers.get_const(i) && !bridge->samplers.get_const(i)->acknowledged) ||
				(bridge->sets.get_const(i) && !bridge->sets.get_const(i)->acknowledged) ||
				(bridge->units.get_const(i) && !bridge->units.get_const(i)->acknowledged)) {
			return;
		}
	}
#endif
	auto &refs = records[bridge->library].private_refs;
	CRASH_COND(refs < 2);
	refs -= 2;
	bridge->cleanup_refs_reserved = false;
}

GDExtensionDeviceSessionResultV1 Registry::qualification_close(GDExtensionQualificationBridgeRefV1 ref) {
	Lock lock(*this);
	QualificationBridge *bridge = nullptr;
	RenderingDevice *rd = nullptr;
	Error error = qualification_bridge_locked(ref, false, false, bridge, rd);
	if (error != OK) {
		return result(error, error == ERR_UNAUTHORIZED ? 15 : 17);
	}
	bridge->closing = true;
	for (auto *ticket : bridge->live_tickets) {
		if (ticket) {
			ticket->admission_closed = true;
		}
	}
#ifdef TESTS_ENABLED
	for (uint32_t i = 0; i < 2; ++i) {
		if (auto *ticket = bridge->tickets.get_const(i)) {
			if (ticket->live_ticket_index == UINT32_MAX) {
				ticket->admission_closed = true;
			}
		}
	}
#endif
	if (bridge->children) {
		trace_child_metadata(*bridge, "bridge", "close_busy", ERR_BUSY, 16);
		return result(ERR_BUSY, 16);
	}
	trace_child_metadata(*bridge, "bridge", "close");
	auto library = bridge->library, device = bridge->device;
	CRASH_COND(bridge->cleanup_slot_in_use || bridge->cleanup_queue_in_use);
	if (bridge->storage_frontiers) {
		Memory::free_static(bridge->storage_frontiers, false);
		bridge->storage_frontiers = nullptr;
		CRASH_COND(!records[library].private_refs);
		--records[library].private_refs;
	}
	qualification_trim_cleanup_ref_credits_locked(bridge);
	CRASH_COND(!bridge->holder->qualification_children || !records[library].private_refs || !device_records[device].refs);
	--bridge->holder->qualification_children;
	--records[library].private_refs;
	--device_records[device].refs;
	for (auto *&entry : qualification_bridges) {
		if (entry == bridge) {
			entry = nullptr;
			bump_resource_permission_epoch();
			break;
		}
	}
	for (auto *child : bridge->scene_depth) {
		if (child) {
			CRASH_COND(!child->acknowledged || child->accepted_rt_refs || child->quoting);
			memdelete(child);
		}
	}
	while (!bridge->live_storage.is_empty()) {
		auto *child = bridge->live_storage[bridge->live_storage.size() - 1];
		CRASH_COND(!child || !child->acknowledged);
		const uint32_t storage_slot = child->storage_slot;
		bridge->unindex_storage_slot_locked(storage_slot, child);
		memdelete(child);
	}
#ifdef TESTS_ENABLED
	for (uint32_t i = 0; i < 2; ++i) {
		if (bridge->storage.is_allocated(i)) {
			if (auto *child = bridge->storage[i]) {
				CRASH_COND(!child->acknowledged);
				memdelete(child);
				bridge->storage[i] = nullptr;
			}
		}
	}
#endif
	CRASH_COND(!bridge->live_storage.is_empty());
	CRASH_COND(!bridge->storage_by_serial.is_empty());
	CRASH_COND(!bridge->storage_by_retire_serial.is_empty());
	CRASH_COND(!bridge->storage_by_origin.is_empty());
	while (!bridge->live_textures.is_empty()) {
		auto *child = bridge->live_textures[bridge->live_textures.size() - 1];
		CRASH_COND(!child || !child->acknowledged);
		const uint32_t resource_slot = child->resource_slot;
		bridge->unindex_texture_slot_locked(resource_slot, child);
		memdelete(child);
	}
	while (!bridge->live_samplers.is_empty()) {
		auto *child = bridge->live_samplers[bridge->live_samplers.size() - 1];
		CRASH_COND(!child || !child->acknowledged);
		const uint32_t resource_slot = child->resource_slot;
		bridge->unindex_sampler_slot_locked(resource_slot, child);
		memdelete(child);
	}
	while (!bridge->live_sets.is_empty()) {
		auto *child = bridge->live_sets[bridge->live_sets.size() - 1];
		CRASH_COND(!child || !child->acknowledged);
		const uint32_t resource_slot = child->resource_slot;
		bridge->unindex_set_slot_locked(resource_slot, child);
		memdelete(child);
	}
#ifdef TESTS_ENABLED
	for (uint32_t i = 0; i < 2; ++i) {
		if (bridge->textures.is_allocated(i)) {
			if (auto *child = bridge->textures[i]) {
				CRASH_COND(!child->acknowledged);
				memdelete(child);
				bridge->textures[i] = nullptr;
			}
		}
		if (bridge->samplers.is_allocated(i)) {
			if (auto *child = bridge->samplers[i]) {
				CRASH_COND(!child->acknowledged);
				memdelete(child);
				bridge->samplers[i] = nullptr;
			}
		}
		if (bridge->sets.is_allocated(i)) {
			if (auto *child = bridge->sets[i]) {
				CRASH_COND(!child->acknowledged);
				memdelete(child);
				bridge->sets[i] = nullptr;
			}
		}
	}
#endif
	CRASH_COND(!bridge->live_textures.is_empty());
	CRASH_COND(!bridge->live_samplers.is_empty());
	CRASH_COND(!bridge->live_sets.is_empty());
	CRASH_COND(!bridge->resources_by_serial.is_empty());
	while (!bridge->live_units.is_empty()) {
		auto *child = bridge->live_units[bridge->live_units.size() - 1];
		CRASH_COND(!child || !child->acknowledged);
		const uint32_t unit_slot = child->unit_slot;
		bridge->unindex_unit_slot_locked(unit_slot, child);
		if (child->raster) {
			CRASH_COND(child->raster->target_held);
			memdelete(child->raster);
		}
		memdelete(child);
	}
#ifdef TESTS_ENABLED
	for (uint32_t i = 0; i < 2; ++i) {
		if (bridge->units.is_allocated(i)) {
			if (auto *child = bridge->units[i]) {
				CRASH_COND(!child->acknowledged);
				if (child->raster) {
					CRASH_COND(child->raster->target_held);
					memdelete(child->raster);
				}
				memdelete(child);
				bridge->units[i] = nullptr;
			}
		}
	}
#endif
	CRASH_COND(!bridge->live_units.is_empty());
	CRASH_COND(!bridge->unit_slot_by_serial.is_empty());
	CRASH_COND(!bridge->unit_slot_by_retire_serial.is_empty());
	CRASH_COND(!bridge->unit_slot_by_origin.is_empty());
	const uint32_t ticket_scan_limit = MIN(QualificationBridge::TICKET_CAPACITY, MAX(bridge->ticket_next_fresh_slot, 2u));
	for (uint32_t i = 0; i < ticket_scan_limit; ++i) {
		if (!bridge->tickets.is_allocated(i)) {
			continue;
		}
		if (auto *ticket = bridge->tickets[i]) {
			CRASH_COND(!ticket->acknowledged || ticket->frame_refs);
			bridge->untrack_ticket_locked(i, ticket);
			memdelete(ticket);
		}
	}
	CRASH_COND(!bridge->ticket_slot_by_serial.is_empty());
	CRASH_COND(!bridge->ticket_slot_by_origin.is_empty());
	CRASH_COND(bridge->unacknowledged_children != 0);
	CRASH_COND(!bridge->live_tickets.is_empty());
	for (uint32_t i = 0; i < bridge->rt_cells.size(); ++i) {
		QualificationRtCell *cell = bridge->rt_cells[i];
		if (cell) {
			CRASH_COND(cell->occupied || cell->queued);
			memdelete(cell);
		}
	}
	bridge->rt_cells.clear();
	memdelete(bridge);
	reclaim_device_locked(device);
	reclaim(library);
	try_finalize();
	return result(OK);
}
GDExtensionDeviceSessionResultV1 Registry::qualification_storage_domain_install(GDExtensionQualificationBridgeRefV1 ref, const GDExtensionStorageDomainV1 *request) {
	if (!aligned(request) || !valid_abi(&request->abi) || request->reserved || !request->slot_count || request->slot_count > QualificationBridge::STORAGE_DOMAIN_MAX_SLOTS) {
		return result(ERR_INVALID_PARAMETER, 2);
	}
	Lock lock(*this);
	QualificationBridge *bridge = nullptr;
	RenderingDevice *rd = nullptr;
	const Error error = qualification_bridge_locked(ref, false, true, bridge, rd);
	if (error != OK) {
		return result(error, error == ERR_UNAUTHORIZED ? 15 : 16);
	}
	if (bridge->storage_frontiers || bridge->storage_namespace_seen || bridge->storage_origins.used_count()) {
		return result(ERR_ALREADY_IN_USE, 16);
	}
	const uint32_t refs = bridge->cleanup_refs_reserved ? 1 : 3;
	if (private_limit < refs || records[bridge->library].private_refs > private_limit - refs) {
		return result(ERR_PARAMETER_RANGE_ERROR, 19);
	}
	static_assert(QualificationBridge::STORAGE_DOMAIN_MAX_SLOTS <= SIZE_MAX / sizeof(QualificationBridge::StorageFrontier));
	auto *frontiers = static_cast<QualificationBridge::StorageFrontier *>(Memory::alloc_static(uint64_t(request->slot_count) * sizeof(QualificationBridge::StorageFrontier), false));
	if (!frontiers) {
		return result(ERR_OUT_OF_MEMORY, 19);
	}
	for (uint32_t i = 0; i < request->slot_count; ++i) {
		memnew_placement(frontiers + i, QualificationBridge::StorageFrontier);
	}
	bridge->storage_frontiers = frontiers;
	bridge->storage_slot_count = request->slot_count;
	records[bridge->library].private_refs += refs;
	bridge->cleanup_refs_reserved = true;
	return result(OK);
}
GDExtensionDeviceSessionResultV1 Registry::qualification_storage_generation_finalize(GDExtensionQualificationBridgeRefV1 ref, const GDExtensionStorageGenerationFinalizeV1 *request) {
	if (!aligned(request) || !valid_abi(&request->abi) || request->reserved || !request->closed_through_generation || !request->max_entries || request->max_entries > QualificationBridge::STORAGE_HISTORY_CAPACITY || !request->max_micros || request->max_micros > 5000) {
		return result(ERR_INVALID_PARAMETER, 2);
	}
	if (is_production_metadata_entry()) {
		return result(ERR_UNAUTHORIZED, 15);
	}
	const uint64_t start = OS::get_singleton()->get_ticks_usec();
	Lock lock(*this);
	QualificationBridge *bridge = nullptr;
	RenderingDevice *rd = nullptr;
	const Error error = qualification_bridge_locked(ref, true, false, bridge, rd);
	if (error != OK) {
		return result(error, error == ERR_UNAUTHORIZED ? 15 : 16);
	}
	if (!bridge->storage_frontiers || request->allocation_slot >= bridge->storage_slot_count) {
		return result(ERR_INVALID_PARAMETER, 2);
	}
	qualification_accepted_call_locked(bridge, GDEXTENSION_QUALIFICATION_RT_STORAGE_GENERATION_FINALIZE_V1);
	auto &frontier = bridge->storage_frontiers[request->allocation_slot];
	const uint64_t generation = request->closed_through_generation;
	if (generation < frontier.closed) {
		return result(ERR_INVALID_DATA, 16);
	}
	if (generation > frontier.closed) {
		// Original QRT cells include reserved, queued, executing and unread
		// completed create deliveries. Never cancel or reinterpret their admission.
		for (uint32_t i = 0; i < bridge->rt_cells.size(); ++i) {
			const QualificationRtCell *cell = bridge->rt_cells[i];
			if (cell && cell->occupied && cell->header.kind == 2) {
				GDExtensionStorageCreateRequestV1 origin;
				memcpy(&origin, cell->request.ptr(), sizeof(origin));
				if (origin.allocation_slot == request->allocation_slot && origin.allocation_generation <= generation) {
					return result(ERR_BUSY, 16);
				}
			}
		}
		if (OS::get_singleton()->get_ticks_usec() - start >= request->max_micros) {
			return result(ERR_BUSY, 16);
		}
		if (bridge->any_storage_locked([&](const QualificationBridge::Storage *child) {
				if (OS::get_singleton()->get_ticks_usec() - start >= request->max_micros) {
					return true;
				}
				return child->creating && child->origin.allocation_slot == request->allocation_slot && child->origin.allocation_generation <= generation;
			})) {
			return result(ERR_BUSY, 16);
		}
		if (frontier.closed != frontier.completed) {
			return result(ERR_BUSY, 16);
		}
		frontier.closed = generation; // Irreversible admission barrier.
		frontier.cursor = 0;
		++bridge->children; // Retain bridge/CodeHold through partial reclamation.
	}
	if (frontier.completed == generation) {
		return result(OK);
	}
	if (!bridge->storage_origins.retired_count()) {
		frontier.cursor = QualificationBridge::STORAGE_HISTORY_CAPACITY;
	}
	uint32_t visited = 0;
	while (frontier.cursor < QualificationBridge::STORAGE_HISTORY_CAPACITY && visited < request->max_entries && OS::get_singleton()->get_ticks_usec() - start < request->max_micros) {
		bridge->storage_origins.reclaim_cold(frontier.cursor++, [&](const auto &origin) { return origin.allocation_slot == request->allocation_slot && origin.allocation_generation <= generation; });
		++visited;
		if (!bridge->storage_origins.retired_count()) {
			frontier.cursor = QualificationBridge::STORAGE_HISTORY_CAPACITY;
			break;
		}
		if (OS::get_singleton()->get_ticks_usec() - start >= request->max_micros) {
			break;
		}
	}
	if (frontier.cursor < QualificationBridge::STORAGE_HISTORY_CAPACITY) {
		return result(ERR_BUSY, 16);
	}
	frontier.completed = generation;
	CRASH_COND(!bridge->children);
	--bridge->children;
	return result(OK);
}
GDExtensionDeviceSessionResultV1 Registry::qualification_storage_create(GDExtensionQualificationBridgeRefV1 ref, const GDExtensionStorageCreateRequestV1 *request, GDExtensionStorageBackingV1 *out) {
	if (!aligned(out) || !aligned(request) || !separate(request, sizeof(*request), out, sizeof(*out))) {
		return result(ERR_INVALID_PARAMETER, 2);
	}
	*out = {};
	if (!valid_abi(&request->abi) || request->reserved || !request->bytes || request->bytes > 268435456 || !request->allocation_generation || !request->create_attempt) {
		return result(ERR_INVALID_PARAMETER, 2);
	}
	QualificationBridge *bridge = nullptr;
	RenderingDevice *rd = nullptr;
	QualificationBridge::Storage *child = nullptr;
	uint32_t slot = 0;
	{
		Lock lock(*this);
		Error error = qualification_bridge_locked(ref, true, false, bridge, rd);
		if (error != OK) {
			return result(error, error == ERR_UNAUTHORIZED ? 15 : 16);
		}
		const bool accepted = qualification_accepted_call_locked(bridge, 2);
		if (bridge->storage_frontiers && request->allocation_slot >= bridge->storage_slot_count) {
			return result(ERR_INVALID_PARAMETER, 2);
		}
		if (bridge->storage_generation_closed(*request)) {
			return result(ERR_DOES_NOT_EXIST, GDEXTENSION_DEVICE_SESSION_REASON_STORAGE_STALE_GENERATION_V1);
		}
		const uint32_t max_retired_storage = bridge->storage_retired_cap_for(rd);
		if (bridge->storage_acknowledged_count > 0) {
			bridge->collect_retired_children_locked(max_retired_storage, bridge->has_live_swapchain(rd));
		}
		if (max_retired_storage != UINT32_MAX && bridge->storage_origins.retired_count() > max_retired_storage) {
			bridge->storage_origins.reclaim_oldest_retired(max_retired_storage);
		}
		if (auto *existing = bridge->find_storage_by_origin_locked(*request)) {
			if (memcmp(&existing->origin, request, sizeof(*request))) {
				return result(ERR_INVALID_DATA, 16);
			}
			if (existing->acknowledged) {
				return result(ERR_DOES_NOT_EXIST, 17);
			}
			if (existing->creating) {
				return result(ERR_BUSY, 16);
			}
			*out = existing->backing;
			return result(OK);
		}
		if (const auto *old = bridge->storage_origins.find_retired_by_hash(
					qualification_storage_origin_hash(*request),
					[&](const auto &origin) {
						return origin.allocation_slot == request->allocation_slot && origin.allocation_generation == request->allocation_generation && origin.part == request->part && origin.create_attempt == request->create_attempt;
					})) {
			return memcmp(&old->origin, request, sizeof(*request)) ? result(ERR_INVALID_DATA, 16) : result(ERR_DOES_NOT_EXIST, 17);
		}
		if (rd->production_finalization_started.load(std::memory_order_acquire) && !accepted) {
			return result(ERR_BUSY, GDEXTENSION_DEVICE_SESSION_REASON_NOT_ADMITTED_V1);
		}
		if ((bridge->closing || records[bridge->library].quiescing || records[bridge->library].close_started) && !accepted) {
			// Same-origin scan found no child; this call has not allocated anything.
			return result(ERR_BUSY, GDEXTENSION_DEVICE_SESSION_REASON_STORAGE_CREATE_DEFERRED_V1);
		}
		slot = bridge->alloc_storage_slot_locked();
		// A published backing must retain the two original identities needed for
		// retirement even if unrelated admissions later exhaust the sequence.
		const uint32_t refs_needed = bridge->cleanup_refs_reserved ? 1 : 3;
		if (slot == QualificationBridge::STORAGE_CHILD_CAPACITY || private_limit < refs_needed || records[bridge->library].private_refs > private_limit - refs_needed || !qualification_serial_capacity(4)) {
			trace_child_metadata(*bridge, "storage", "preflight_refused", ERR_PARAMETER_RANGE_ERROR, 19);
#ifdef TESTS_ENABLED
			if (OS::get_singleton() && OS::get_singleton()->has_environment("GODOT_QUALIFICATION_CAPACITY_TRACE")) {
				print_line(vformat("QCHILD_STORAGE_REFUSED v=1 bridge=%d origin_slot=%d generation=%d part=%d attempt=%d bytes=%d slots_full=%d private_limit=%d private_refs=%d refs_needed=%d serial_capacity=%d", bridge->serial, request->allocation_slot, request->allocation_generation, request->part, request->create_attempt, request->bytes, int(slot == QualificationBridge::STORAGE_CHILD_CAPACITY), private_limit, records[bridge->library].private_refs, refs_needed, int(qualification_serial_capacity(4))));
				bridge->any_storage_locked([&](QualificationBridge::Storage *member) {
					bridge->trace_storage_child(*member, "refusal_member");
					return false;
				});
			}
#endif
			return result(ERR_PARAMETER_RANGE_ERROR, 19);
		}
		const Error recording_error = rd->_recording_error();
		if (recording_error != OK) {
			return result(recording_error, recording_error == ERR_BUSY ? GDEXTENSION_DEVICE_SESSION_REASON_STORAGE_CREATE_DEFERRED_V1 : GDEXTENSION_DEVICE_SESSION_REASON_NOT_ADMITTED_V1);
		}
		uint32_t history_index = UINT32_MAX;
		Error history_error = bridge->storage_origins.prepare(history_index);
		if (history_error == ERR_PARAMETER_RANGE_ERROR && !bridge->storage_frontiers && !rd->screen_swap_chains.is_empty() && bridge->storage_origins.retired_count()) {
			for (uint32_t hi = 0; hi < QualificationBridge::STORAGE_HISTORY_CAPACITY; ++hi) {
				bridge->storage_origins.reclaim_cold(hi, [&](const auto &origin) {
					return origin.allocation_slot != request->allocation_slot || origin.allocation_generation < request->allocation_generation;
				});
				if (!bridge->storage_origins.retired_count()) {
					break;
				}
			}
			history_error = bridge->storage_origins.prepare(history_index);
		}
		if (history_error != OK) {
			trace_child_metadata(*bridge, "storage", "history_refused", history_error, 19);
#ifdef TESTS_ENABLED
			if (OS::get_singleton() && OS::get_singleton()->has_environment("GODOT_QUALIFICATION_CAPACITY_TRACE")) {
				print_line(vformat("QCHILD_STORAGE_HISTORY_REFUSED v=1 bridge=%d origin_slot=%d generation=%d part=%d attempt=%d bytes=%d storage_credits=%d storage_cold=%d", bridge->serial, request->allocation_slot, request->allocation_generation, request->part, request->create_attempt, request->bytes, bridge->storage_origins.used_count(), bridge->storage_origins.retired_count()));
			}
#endif
			return result(history_error, 19);
		}
		if (!bridge->cleanup_refs_reserved) {
			records[bridge->library].private_refs += 2;
			bridge->cleanup_refs_reserved = true;
		}
		child = memnew(QualificationBridge::Storage);
		qualification_serials.take(child->serial);
		qualification_serials.take(child->retire_serial);
		qualification_serials.take(child->dependency_serial);
		++qualification_cleanup_serial_reservations;
		child->cleanup_serial_reserved = true;
		child->origin = *request;
		child->history_index = history_index;
		bridge->storage_namespace_seen = true;
		bridge->storage_origins.begin(history_index, *request, child->serial);
		child->physical.bridge = bridge->serial;
		child->physical.child = child->serial;
		bridge->index_storage_slot_locked(slot, child);
		++bridge->children;
		++records[bridge->library].private_refs;
		trace_child_metadata(*bridge, "storage", "pre_native_reserved");
		bridge->trace_storage_child(*child, "reserved");
	}
	// The Registry child pins the original CodeHolder throughout the driver call;
	// do not hold Registry::mutex across callbacks into original device-loss code.
	RID rid = rd->_qualification_storage_create(uint32_t(request->bytes), &child->physical);
	Lock lock(*this);
	if (rid.is_null()) {
		bridge->trace_storage_child(*child, "native_failed");
		CRASH_COND(!child->cleanup_serial_reserved || !qualification_cleanup_serial_reservations);
		--qualification_cleanup_serial_reservations;
		bridge->storage_origins.discard(child->history_index, child->serial);
		bridge->unindex_storage_slot_locked(slot, child);
		--bridge->children;
		--records[bridge->library].private_refs;
		memdelete(child);
		qualification_trim_cleanup_ref_credits_locked(bridge);
		return result(FAILED, 16);
	}
	auto *buffer = rd->storage_buffer_owner.get_or_null(rid);
	CRASH_COND(!buffer || buffer->qualification_return != &child->physical);
	child->backing = { { 1, sizeof(GDExtensionDeviceExitAbi), 0 }, { instance, child->serial }, rid.get_id(), buffer->backing_serial, buffer->size, uint64_t(buffer->usage), OK, 1 };
	child->creating = false;
	bridge->trace_storage_child(*child, "created");
	*out = child->backing;
	return result(OK);
}
GDExtensionDeviceSessionResultV1 Registry::qualification_native_unit_create(GDExtensionQualificationBridgeRefV1 ref, const GDExtensionNativeUnitCreateRequestV1 *request, const void *bytes, uint64_t size, GDExtensionNativeUnitBackingV1 *out) {
	if (!aligned(out) || !aligned(request) || !separate(request, sizeof(*request), out, sizeof(*out))) {
		return result(ERR_INVALID_PARAMETER, 2);
	}
	*out = {};
	if (!valid_abi(&request->abi) || request->reserved32 || request->reserved64 || !request->library_generation || !request->preparation_generation || !request->operation_serial || !size || size > 67108864 || size != request->container_byte_count || !bytes || !separate(bytes, size, out, sizeof(*out)) || !separate(bytes, size, request, sizeof(*request))) {
		return result(ERR_INVALID_PARAMETER, 2);
	}
	QualificationBridge *bridge = nullptr;
	RenderingDevice *rd = nullptr;
	{
		Lock lock(*this);
		Error error = qualification_bridge_locked(ref, true, false, bridge, rd);
		if (error != OK) {
			return result(error, error == ERR_UNAUTHORIZED ? 15 : 16);
		}
		if (request->library_generation != records[bridge->library].snapshot.library_generation) {
			return result(ERR_INVALID_DATA, 16);
		}
		if (!ShaderCompilePolicy::flags_valid(request->expected_flags, rd->driver->get_shader_container_format().supported_compile_flags())) {
			return result(ERR_UNAVAILABLE, 18);
		}
	}
	Vector<uint8_t> source;
	source.resize(size);
	memcpy(source.ptrw(), bytes, size);
	uint8_t digest[32];
	Error digest_error = CryptoCore::sha256(source.ptr(), size, digest);
	if (digest_error != OK) {
		return result(digest_error, 16);
	}
	if (memcmp(digest, request->container_digest, 32)) {
		return result(ERR_INVALID_DATA, 16);
	}
	// Validate the actual container before the first native allocation.
	Ref<RenderingShaderContainer> parsed = rd->driver->get_shader_container_format().create_container();
	if (parsed.is_null() || !parsed->from_bytes(source)) {
		return result(ERR_INVALID_DATA, 16);
	}
	if (uint64_t(parsed->get_compile_flags()) != request->expected_flags || parsed->get_shader_reflection().pipeline_type != RenderingDevice::PIPELINE_TYPE_COMPUTE) {
		return result(ERR_INVALID_DATA, 16);
	}
	QualificationBridge::NativeUnit *child = nullptr;
	uint32_t slot = 0;
	RID shader_reservation, pipeline_reservation;
	{
		Lock lock(*this);
		Error error = qualification_bridge_locked(ref, true, false, bridge, rd);
		if (error != OK) {
			return result(error, 16);
		}
		const bool accepted = qualification_accepted_call_locked(bridge, 4);
		bridge->collect_retired_children_locked(bridge->storage_retired_cap_for(rd), bridge->has_live_swapchain(rd));
		if (auto *existing = bridge->find_unit_by_origin_locked(*request)) {
			if (existing->raster || memcmp(&existing->origin, request, sizeof(*request))) {
				return result(ERR_INVALID_DATA, 16);
			}
			if (existing->acknowledged) {
				return result(ERR_DOES_NOT_EXIST, 17);
			}
			if (existing->creating) {
				return result(ERR_BUSY, 16);
			}
			*out = existing->backing;
			return result(OK);
		}

		const uint64_t unit_hash = qualification_unit_origin_hash(*request);
		if (const auto *old = bridge->unit_origins.find_retired_by_hash(unit_hash, [&](const auto &origin) {
				return origin.record_slot == request->record_slot && origin.preparation_generation == request->preparation_generation && origin.operation_serial == request->operation_serial && origin.physical_unit == request->physical_unit;
			})) {
			return memcmp(&old->origin, request, sizeof(*request)) ? result(ERR_INVALID_DATA, 16) : result(ERR_DOES_NOT_EXIST, 17);
		}
		if (bridge->raster_origins.find_retired_by_hash(unit_hash, [&](const auto &origin) { return origin.unit.record_slot == request->record_slot && origin.unit.preparation_generation == request->preparation_generation && origin.unit.operation_serial == request->operation_serial && origin.unit.physical_unit == request->physical_unit; })) {
			return result(ERR_INVALID_DATA, 16);
		}
		if (rd->production_finalization_started.load(std::memory_order_acquire) && !accepted) {
			return result(ERR_BUSY, GDEXTENSION_DEVICE_SESSION_REASON_NOT_ADMITTED_V1);
		}
		if ((bridge->closing || records[bridge->library].quiescing || records[bridge->library].close_started) && !accepted) {
			return result(ERR_BUSY, 16);
		}
		slot = bridge->allocate_unit_slot_locked();
		const uint32_t refs_needed = bridge->cleanup_refs_reserved ? 1 : 3;
		if (!rd->screen_swap_chains.is_empty() && bridge->unit_origins.used_count() + bridge->raster_origins.used_count() >= QualificationBridge::UNIT_HISTORY_CAPACITY) {
			if (bridge->unit_origins.retired_count() > 0) {
				bridge->unit_origins.reclaim_oldest_retired(0);
			}
			if (bridge->unit_origins.used_count() + bridge->raster_origins.used_count() >= QualificationBridge::UNIT_HISTORY_CAPACITY && bridge->raster_origins.retired_count() > 0) {
				bridge->raster_origins.reclaim_oldest_retired(0);
			}
		}
		if (bridge->unit_origins.used_count() + bridge->raster_origins.used_count() >= QualificationBridge::UNIT_HISTORY_CAPACITY || slot == QualificationBridge::UNIT_CHILD_CAPACITY || private_limit < refs_needed || records[bridge->library].private_refs > private_limit - refs_needed || !qualification_serial_capacity(4) || !rd->_qualification_free_event_available(false) || !rd->next_qualification_object_serial || rd->next_qualification_object_serial == UINT64_MAX) {
			return result(ERR_PARAMETER_RANGE_ERROR, 19);
		}
		const Error issue_error = rd->frame_issue_error.load();
		if (issue_error != OK) {
			return result(issue_error, 16);
		}
		const Error wait_error = rd->frame_wait_error.load();
		if (wait_error != OK) {
			return result(wait_error, 16);
		}
		const bool graph_closed = !rd->frames.is_empty() && uint32_t(rd->frame) < rd->frames.size() && rd->frames[rd->frame].qualification_graph_closed;
		if (graph_closed || rd->frame_wait_draining.load() || rd->qualification_frame_advance_pending.load() || rd->native_disposal_active.load()) {
			return result(ERR_BUSY, GDEXTENSION_DEVICE_SESSION_REASON_NATIVE_UNIT_CREATE_DEFERRED_V1);
		}
		uint32_t history_index = UINT32_MAX;
		Error history_error = bridge->unit_origins.prepare(history_index);
		if (history_error == ERR_PARAMETER_RANGE_ERROR && !rd->screen_swap_chains.is_empty() && bridge->unit_origins.retired_count() > 0) {
			bridge->unit_origins.reclaim_oldest_retired(bridge->unit_origins.retired_count() - 1);
			history_error = bridge->unit_origins.prepare(history_index);
		}
		if (history_error != OK) {
			trace_child_metadata(*bridge, "unit", "history_refused", history_error, 19);
			return result(history_error, 19);
		}
		child = memnew(QualificationBridge::NativeUnit);
		if (!rd->_qualification_reserve_free_event(&child->shader) || !rd->_qualification_reserve_free_event(&child->pipeline) || !rd->_qualification_free_event_available(false)) {
			if (child->shader.event_capacity_reserved) {
				rd->_qualification_release_free_event(&child->shader);
			}
			if (child->pipeline.event_capacity_reserved) {
				rd->_qualification_release_free_event(&child->pipeline);
			}
			memdelete(child);
			return result(ERR_PARAMETER_RANGE_ERROR, 19);
		}
		if (!bridge->cleanup_refs_reserved) {
			records[bridge->library].private_refs += 2;
			bridge->cleanup_refs_reserved = true;
		}
		qualification_serials.take(child->serial);
		qualification_serials.take(child->retire_serial);
		qualification_serials.take(child->dependency_serial);
		++qualification_cleanup_serial_reservations;
		child->cleanup_serial_reserved = true;
		child->origin = *request;
		child->history_index = history_index;
		bridge->unit_origins.begin(history_index, *request, child->serial);
		child->shader.bridge = child->pipeline.bridge = bridge->serial;
		child->shader.child = child->pipeline.child = child->serial;
		child->shader.serial = rd->next_qualification_object_serial++;
		child->pipeline.serial = rd->next_qualification_object_serial++;
		child->backing.abi = { 1, sizeof(GDExtensionDeviceExitAbi), 0 };
		child->backing.unit = { instance, child->serial };
		child->backing.event_seq = rd->next_qualification_free_event++;
		shader_reservation = rd->shader_owner.allocate_rid();
		pipeline_reservation = rd->compute_pipeline_owner.allocate_rid();
		if (shader_reservation.is_null() || pipeline_reservation.is_null()) {
			if (shader_reservation.is_valid()) {
				rd->shader_owner.initialize_rid(shader_reservation, RenderingDevice::Shader());
				rd->shader_owner.free(shader_reservation);
			}
			if (pipeline_reservation.is_valid()) {
				rd->compute_pipeline_owner.initialize_rid(pipeline_reservation, RenderingDevice::ComputePipeline());
				rd->compute_pipeline_owner.free(pipeline_reservation);
			}
			rd->_qualification_release_free_event(&child->shader);
			rd->_qualification_release_free_event(&child->pipeline);
			--qualification_cleanup_serial_reservations;
			bridge->unit_origins.discard(child->history_index, child->serial);
			memdelete(child);
			qualification_trim_cleanup_ref_credits_locked(bridge);
			return result(ERR_CANT_CREATE, 19);
		}
		bridge->index_unit_slot_locked(slot, child);
		++bridge->children;
		++records[bridge->library].private_refs;
		trace_child_metadata(*bridge, "unit", "pre_native_reserved");
	}
	RID shader = rd->_qualification_shader_create(source, RID(), {}, &child->shader, shader_reservation);
	if (shader.is_null()) {
		rd->shader_owner.initialize_rid(shader_reservation, RenderingDevice::Shader());
		rd->shader_owner.free(shader_reservation);
		rd->compute_pipeline_owner.initialize_rid(pipeline_reservation, RenderingDevice::ComputePipeline());
		rd->compute_pipeline_owner.free(pipeline_reservation);
		rd->_qualification_release_free_event(&child->shader);
		rd->_qualification_release_free_event(&child->pipeline);
		Lock lock(*this);
		CRASH_COND(!child->cleanup_serial_reserved || !qualification_cleanup_serial_reservations);
		--qualification_cleanup_serial_reservations;
		bridge->unit_origins.discard(child->history_index, child->serial);
		bridge->unindex_unit_slot_locked(slot, child);
		--bridge->children;
		--records[bridge->library].private_refs;
		memdelete(child);
		qualification_trim_cleanup_ref_credits_locked(bridge);
		return result(FAILED, 16);
	}
	child->shader.rid = shader.get_id();
	child->backing.shader_rid = shader.get_id();
	child->backing.shader_serial = child->shader.serial;
	child->backing.known_mask = 1;
	child->backing.effective_flags = uint64_t(rd->shader_get_compile_flags(shader));
	RID pipeline;
	if (child->backing.effective_flags != request->expected_flags) {
		child->backing.state = 2;
		child->backing.phase = 1;
		child->backing.native_error = ERR_INVALID_DATA;
	} else {
		pipeline = rd->_qualification_pipeline_create(shader, {}, &child->pipeline, pipeline_reservation);
		if (pipeline.is_null()) {
			child->backing.state = 2;
			child->backing.phase = 2;
			child->backing.native_error = FAILED;
		}
	}
	if (pipeline.is_valid()) {
		child->pipeline.rid = pipeline.get_id();
		child->backing.pipeline_rid = pipeline.get_id();
		child->backing.pipeline_serial = child->pipeline.serial;
		child->backing.known_mask = 3;
		child->backing.state = 1;
	} else {
		rd->compute_pipeline_owner.initialize_rid(pipeline_reservation, RenderingDevice::ComputePipeline());
		rd->compute_pipeline_owner.free(pipeline_reservation);
		rd->_qualification_release_free_event(&child->pipeline);
		child->pipeline.serial = 0;
	}
	Lock lock(*this);
	child->creating = false;
	*out = child->backing;
	return result(OK);
}
void Registry::qualification_retire_step(QualificationBridge *bridge, RenderingDevice *rd, uint64_t serial, uint32_t kind) {
	if (rd->_recording_error() != OK || rd->draw_list.active || rd->compute_list.active || rd->raytracing_list.active || rd->frame_wait_draining || rd->draw_graph.has_driver_callbacks() || !rd->_thread_safe_.try_lock()) {
		return;
	}
	MutexScopeUnlock<Mutex> unlock(rd->_thread_safe_);
	auto no_dependents = [&](RID rid) { auto *set=rd->dependency_map.getptr(rid);return !set || set->is_empty(); };
	auto enqueue = [&](QualificationPhysicalReturn &cell, uint32_t type) -> uint32_t {
		if (!cell.rid || cell.enqueued) {
			return 0;
		}
		if (cell.production_uses) {
			return 3;
		}
		for (auto *ticket : cell.uses) {
			if (!ticket->physically_retired.load()) {
				return 3;
			}
		}
		if (cell.dependent_children.load()) {
			production_persistent_sets_evict_for_dependency_rt(rd, &cell);
		}
		if (cell.dependent_children.load() || !no_dependents(RID::from_uint64(cell.rid))) {
			return 4;
		}
		if (type == 1) {
			auto *buffer = rd->storage_buffer_owner.get_or_null(RID::from_uint64(cell.rid));
			if (!buffer || buffer->qualification_return != &cell || buffer->backing_serial != cell.serial) {
				return 6;
			}
			// Marked empty-create buffers never enter a legacy asynchronous worker.
			// A checked upload owns any later worker through the original ticket set.
			if (buffer->transfer_worker_index >= 0) {
				return 3;
			}
		} else if (type == 2) {
			auto *shader = rd->shader_owner.get_or_null(RID::from_uint64(cell.rid));
			if (!shader || shader->qualification_return != &cell) {
				return 6;
			}
			if (!rd->driver->shader_retire_ready_nonblocking(shader->driver_id)) {
				return 2;
			}
		} else {
			auto *pipeline = rd->compute_pipeline_owner.get_or_null(RID::from_uint64(cell.rid));
			if (!pipeline || pipeline->qualification_return != &cell) {
				return 6;
			}
		}
		if (!rd->_qualification_free_event_available(cell.event_capacity_reserved) || !rd->frames[rd->frame].qualification_epoch) {
			return 5;
		}
		// Revalidate the original read-only safe window immediately before each
		// physical enqueue, including the synchronous retire entrypoint.
		if (rd->_recording_error() != OK || rd->draw_list.active || rd->compute_list.active || rd->raytracing_list.active || rd->frame_wait_draining || rd->draw_graph.has_driver_callbacks()) {
			return 1;
		}
		const bool previous_retiring = rd->qualification_retiring;
		rd->qualification_retiring = true;
		// The original child/cleanup reference remains retained across free.
		rd->_thread_safe_.unlock();
		rd->free_rid(RID::from_uint64(cell.rid));
		rd->_thread_safe_.lock();
		rd->qualification_retiring = previous_retiring;
		return cell.enqueued ? 0 : 5;
	};
	if (kind == 4) {
		QualificationResource *child = nullptr;
		{
			Lock lock(*this);
			if (qualification_resource_locked(bridge, { instance, serial }, 0, child) != OK) {
				return;
			}
		}
		qualification_resource_retire_step(bridge, rd, child);
		return;
	}
	if (kind == 1) {
		QualificationBridge::Storage *child = nullptr;
		bool failed = false;
		{
			Lock lock(*this);
			child = bridge->find_storage_by_serial_locked(serial);
			if (!child || !child->retiring) {
				return;
			}
			failed = child->maintenance_error != OK;
		}
		uint32_t reason = failed ? 0 : enqueue(child->physical, 1);
		Lock lock(*this);
		MutexLock physical_lock(child->physical.mutex);
		auto &report = child->report;
		const auto &physical = child->physical;
		report.frame_slot = physical.frame_slot;
		report.frame_epoch = physical.frame_epoch;
		report.event_seq = physical.free_event;
		if (physical.enqueued) {
			report.dependency_set_serial = child->dependency_serial;
		}
		if (failed) {
			report.state = 2;
			report.return_status = 0;
			report.reason = 5;
			report.native_error = child->maintenance_error;
		} else if (physical.free_event) {
			report.state = 1;
			report.return_status = 1;
			report.reason = 0;
		} else if (reason >= 5) {
			report.state = 2;
			report.reason = reason;
		}
		// Keep a published Unknown well-formed until an original free event settles it.
		else if (report.state != 2) {
			report.reason = reason ? reason : 1;
		}
	} else if (kind == 2) {
		QualificationBridge::NativeUnit *child = nullptr;
		bool is_raster = false;
		bool failed = false;
		{
			Lock lock(*this);
			child = bridge->find_unit_by_serial_locked(serial);
			if (!child || !child->retiring) {
				return;
			}
			is_raster = child->raster != nullptr;
			if (!is_raster) {
				if (child->report.report_revision == UINT64_MAX) {
					return;
				}
				failed = child->maintenance_error != OK;
			}
		}
		if (is_raster) {
			qualification_raster_retire_step(bridge, rd, serial);
			return;
		}
		uint32_t reason = failed ? 0 : ((child->backing.known_mask & 2U) && !child->pipeline.rid ? 6 : enqueue(child->pipeline, 3));
		// Pipeline queueing removes its live dependency edge. The original frame
		// disposer still executes pipeline free before shader free in that frame.
		// A missing or unresolved pipeline may still depend on the shader. Do not
		// enqueue the shader until the original pipeline state is known.
		const bool pipeline_unknown = reason >= 5 || (child->backing.possible_mask & 2U);
		uint32_t shader_reason = (failed || pipeline_unknown) ? 0 : (child->pipeline.enqueued && !child->pipeline.free_event && child->pipeline.frame_slot != uint32_t(rd->frame)) ? 4
																																												   : enqueue(child->shader, 2);
		if (shader_reason) {
			reason = shader_reason;
		}
		Lock lock(*this);
		MutexLock shader_lock(child->shader.mutex);
		MutexLock pipeline_lock(child->pipeline.mutex);
		auto report = child->report;
		const auto &shader = child->shader;
		const auto &pipeline = child->pipeline;
		report.enqueued_mask = (shader.enqueued ? 1U : 0U) | (pipeline.enqueued ? 2U : 0U);
		report.freed_mask = (shader.free_event ? 1U : 0U) | (pipeline.free_event ? 2U : 0U);
		report.shader_frame_slot = shader.rid ? shader.frame_slot : 0;
		report.pipeline_frame_slot = pipeline.rid ? pipeline.frame_slot : 0;
		report.shader_frame_epoch = shader.frame_epoch;
		report.pipeline_frame_epoch = pipeline.frame_epoch;
		report.shader_free_event_seq = shader.free_event;
		report.pipeline_free_event_seq = pipeline.free_event;
		report.unresolved_mask = child->backing.possible_mask;
		if (report.enqueued_mask == child->backing.known_mask && !report.unresolved_mask) {
			report.dependency_set_serial = child->dependency_serial;
		}
		if (failed) {
			report.state = 2;
			report.return_status = 0;
			report.reason = 5;
			report.native_error = child->maintenance_error;
		} else if (reason >= 5) {
			report.state = 2;
			report.return_status = 0;
			report.reason = reason == 6 ? 6 : 5;
		} else if (report.freed_mask == child->backing.known_mask && !report.unresolved_mask) {
			report.state = 1;
			report.return_status = 1;
			report.reason = 0;
		} else if (report.unresolved_mask && report.state != 2) {
			report.state = 2;
			report.reason = 5;
		} else if (report.state != 2) {
			report.reason = reason ? reason : 1;
		}
		if (memcmp(&report, &child->report, sizeof(report))) {
			if (report.report_revision == UINT64_MAX) {
				report.state = 2;
				report.return_status = 0;
				report.reason = 5;
			} else {
				++report.report_revision;
			}
			child->report = report;
		}
	}
}

Error Registry::qualification_schedule(GDExtensionQualificationBridgeRefV1 ref, uint64_t serial, uint32_t kind, const GDExtensionQualificationBudgetV1 &budget) {
	QualificationBridge *bridge = nullptr;
	RenderingDevice *rd = nullptr;
	bool *queued = nullptr, *queue_credit = nullptr;
	{
		Lock lock(*this);
		Error error = qualification_bridge_locked(ref, false, false, bridge, rd);
		if (error != OK) {
			return error;
		}
		if (kind == 1) {
			if (auto *child = bridge->find_storage_by_serial_locked(serial); child && child->retiring) {
				if (child->report.state == 1) {
					return OK;
				}
				queued = &child->queued;
				queue_credit = &child->queue_ref_credit;
			}
		}
		if (kind == 2) {
			if (auto *child = bridge->find_unit_by_serial_locked(serial); child && child->retiring) {
				if (child->report.state == 1) {
					return OK;
				}
				queued = &child->queued;
				queue_credit = &child->queue_ref_credit;
			}
		}
		if (kind == 3) {
			if (auto *ticket = bridge->find_ticket_by_serial_locked(serial); ticket && !ticket->acknowledged) {
				if (ticket->physically_retired.load() && !ticket->continuation_pending && (!ticket->system_scalar || ticket->system_set.is_null() || ticket->system_set_physical.free_event)) {
					return OK;
				}
				queued = &ticket->queued;
				queue_credit = &ticket->queue_ref_credit;
			}
		}
		if (kind == 4) {
			QualificationResource *child = nullptr;
			if (qualification_resource_locked(bridge, { instance, serial }, 0, child) == OK && child->retiring) {
				if (child->report.state == 1) {
					return OK;
				}
				queued = &child->queued;
				queue_credit = &child->queue_ref_credit;
			}
		}
		if (!queued) {
			return ERR_DOES_NOT_EXIST;
		}
		if (*queued) {
			return OK;
		}
		const bool use_queue_credit = queue_credit && bridge->cleanup_refs_reserved;
		if (use_queue_credit) {
			if (!bridge->claim_cleanup_queue(*queued, *queue_credit)) {
				return OK;
			}
		} else {
			if (records[bridge->library].private_refs >= private_limit) {
				return OK;
			}
			*queued = true;
			++bridge->children;
			++records[bridge->library].private_refs;
		}
	}
	auto *server = Object::cast_to<RenderingServerDefault>(RenderingServer::get_singleton());
	if (server && server->_try_qualification_service(bridge->serial, serial, kind, budget.max_passes, budget.max_micros)) {
		return OK;
	}
	// A refused queue did not publish a command. Undo this one retained queue pin,
	// while preserving all original native child and possible-prefix obligations.
	Lock lock(*this);
	CRASH_COND(!*queued);
	if (queue_credit && *queue_credit) {
		bridge->release_cleanup_queue(*queued, *queue_credit);
	} else {
		*queued = false;
		--bridge->children;
		--records[bridge->library].private_refs;
	}
	qualification_trim_cleanup_ref_credits_locked(bridge);
	return OK;
}

void Registry::qualification_service(uint64_t bridge_serial, uint64_t serial, uint32_t kind, uint32_t passes, uint32_t micros) {
	QualificationBridge *bridge = nullptr;
	RenderingDevice *rd = nullptr;
	bool *queued = nullptr, *queue_credit = nullptr;
	Error admitted = OK;
	{
		Lock lock(*this);
		for (auto *entry : qualification_bridges) {
			if (entry && entry->serial == bridge_serial) {
				bridge = entry;
				break;
			}
		}
		CRASH_COND(!bridge);
		if (kind == 1) {
			if (auto *child = bridge->find_storage_by_serial_locked(serial)) {
				queued = &child->queued;
				queue_credit = &child->queue_ref_credit;
			}
		}
		if (kind == 2) {
			if (auto *child = bridge->find_unit_by_serial_locked(serial)) {
				queued = &child->queued;
				queue_credit = &child->queue_ref_credit;
			}
		}
		if (kind == 3) {
			if (auto *ticket = bridge->find_ticket_by_serial_locked(serial)) {
				queued = &ticket->queued;
				queue_credit = &ticket->queue_ref_credit;
			}
		}
		if (kind == 4) {
			QualificationResource *child = nullptr;
			if (qualification_resource_locked(bridge, { instance, serial }, 0, child) == OK) {
				queued = &child->queued;
				queue_credit = &child->queue_ref_credit;
			}
		}
		CRASH_COND(!queued || !*queued);
		admitted = qualification_bridge_locked({ instance, bridge_serial }, true, false, bridge, rd);
	}
	if (admitted == OK) {
		const uint64_t start = OS::get_singleton()->get_ticks_usec();
		for (uint32_t pass = 0; pass < passes; ++pass) {
			if (OS::get_singleton()->get_ticks_usec() - start >= micros) {
				break;
			}
			if (kind == 3) {
				QualificationTicket *ticket = nullptr;
				{
					Lock lock(*this);
					ticket = bridge->find_ticket_by_serial_locked(serial);
				}
				if (ticket) {
					qualification_ticket_step(ticket, rd);
					system_scalar_set_return_step(ticket, rd);
				}
			} else {
				qualification_retire_step(bridge, rd, serial, kind);
			}
			bool returned = false;
			bool blocked_on_cpu_dependents = false;
			{
				Lock lock(*this);
				if (kind == 3) {
					if (auto *ticket = bridge->find_ticket_by_serial_locked(serial)) {
						returned = ticket->physically_retired.load() && !ticket->continuation_pending && (!ticket->system_scalar || ticket->system_set.is_null() || ticket->system_set_physical.free_event);
					}
				}
				if (kind == 4) {
					QualificationResource *child = nullptr;
					if (qualification_resource_locked(bridge, { instance, serial }, 0, child) == OK) {
						returned = child->report.state == 1;
					}
				}
				if (kind == 1) {
					if (auto *child = bridge->find_storage_by_serial_locked(serial)) {
						returned = child->report.state == 1;
						if (!returned && child->report.reason == 4) {
							MutexLock physical_lock(child->physical.mutex);
							if (!child->physical.enqueued) {
								blocked_on_cpu_dependents = true;
							}
						}
					}
				}
				if (kind == 2) {
					if (auto *child = bridge->find_unit_by_serial_locked(serial)) {
						returned = child->report.state == 1;
					}
				}
			}
			if (returned || blocked_on_cpu_dependents) {
				break;
			}
			if (kind == 1 && pass == 0) {
				LocalVector<uint64_t> peer_serials;
				{
					Lock lock(*this);
					bridge->any_storage_locked([&](QualificationBridge::Storage *peer) {
						if (peer->serial && peer->serial != serial && peer->retiring && !peer->acknowledged && peer->report.state == 0 && peer->maintenance_error == OK) {
							MutexLock physical_lock(peer->physical.mutex);
							if (!peer->physical.enqueued) {
								peer_serials.push_back(peer->serial);
							}
						}
						return false;
					});
				}
				for (uint64_t peer_serial : peer_serials) {
					qualification_retire_step(bridge, rd, peer_serial, 1);
				}
			}
			const Error error = [&]() {
#ifdef TESTS_ENABLED
				if (kind == 3 && OS::get_singleton()->get_environment("GODOT_SYSTEM_SCALAR_TEST_SET_RETURN_ERROR") == "1") {
					Lock lock(*this);
					if (auto *ticket = bridge->find_ticket_by_serial_locked(serial); ticket && ticket->test_inject_system_set_return_error()) {
						// A controlled failure of this maintenance attempt, never a GPU error
						// or fabricated free event. The normal sticky-error path consumes it.
						print_line(vformat("SYS_SCALAR_INJECT kind=set_return_maintenance_error ticket=%d free_event=0 error=%d", ticket->serial, int(FAILED)));
						return FAILED;
					}
				}
#endif
				return rd->_qualification_maintenance();
			}();
			if (error != OK && error != ERR_BUSY && kind == 3) {
				Lock lock(*this);
				if (auto *ticket = bridge->find_ticket_by_serial_locked(serial)) {
					ticket->remember_system_set_return_error(error);
				}
			}
			// Publish a real maintenance failure before any later retirement step can
			// enqueue another driver free. Keep the first cause and the original child.
			if (error != OK && error != ERR_BUSY && kind != 3) {
				Lock lock(*this);
				if (kind == 1) {
					if (auto *child = bridge->find_storage_by_serial_locked(serial); child && child->report.state != 1 && child->maintenance_error == OK) {
						child->maintenance_error = error;
						child->report.state = 2;
						child->report.return_status = 0;
						child->report.reason = 5;
						child->report.native_error = error;
					}
				}
				if (kind == 4) {
					QualificationResource *child = nullptr;
					if (qualification_resource_locked(bridge, { instance, serial }, 0, child) == OK && child->report.state != 1 && child->maintenance_error == OK) {
						child->maintenance_error = error;
						child->report.state = 2;
						child->report.native_error = error;
						child->report.reason = 5;
						if (child->report.revision != UINT64_MAX) {
							++child->report.revision;
						}
					}
				}
				if (kind == 2) {
					if (auto *child = bridge->find_unit_by_serial_locked(serial); child && child->report.state != 1 && child->maintenance_error == OK) {
						child->maintenance_error = error;
						if (child->report.report_revision != UINT64_MAX) {
							child->report.state = 2;
							child->report.return_status = 0;
							child->report.reason = 5;
							child->report.native_error = error;
							++child->report.report_revision;
						}
					}
				}
			}
			if (kind == 3) {
				QualificationTicket *ticket = nullptr;
				{
					Lock lock(*this);
					ticket = bridge->find_ticket_by_serial_locked(serial);
				}
				if (ticket) {
					qualification_ticket_step(ticket, rd);
					system_scalar_set_return_step(ticket, rd);
				}
			} else {
				qualification_retire_step(bridge, rd, serial, kind);
				if (kind == 1 && error == OK) {
					LocalVector<uint64_t> ready_peer_serials;
					{
						Lock lock(*this);
						bridge->any_storage_locked([&](QualificationBridge::Storage *peer) {
							if (peer->serial && peer->serial != serial && peer->retiring && !peer->acknowledged && peer->report.state == 0 && peer->maintenance_error == OK) {
								MutexLock physical_lock(peer->physical.mutex);
								if (peer->physical.free_event) {
									ready_peer_serials.push_back(peer->serial);
								}
							}
							return false;
						});
					}
					for (uint64_t peer_serial : ready_peer_serials) {
						qualification_retire_step(bridge, rd, peer_serial, 1);
					}
				}
			}
			if (error != OK && error != ERR_BUSY) {
				Lock lock(*this);
				if (kind == 3) {
					if (auto *ticket = bridge->find_ticket_by_serial_locked(serial); ticket && !ticket->physically_retired.load()) {
						ticket->append_failed = true;
						if (ticket->report.native_error == OK) {
							ticket->report.native_error = error;
						}
						qualification_ticket_publish(ticket, rd);
					}
				}
			}
			if (error != OK) {
				break;
			}
		}
	}
	Lock lock(*this);
	CRASH_COND(!*queued);
	if (queue_credit && *queue_credit) {
		bridge->release_cleanup_queue(*queued, *queue_credit);
	} else {
		*queued = false;
		--bridge->children;
		--records[bridge->library].private_refs;
	}
	qualification_trim_cleanup_ref_credits_locked(bridge);
}

Error Registry::qualification_cleanup_retire_matches_original_child_locked(QualificationBridge *bridge, uint32_t kind, const void *bytes) {
	if (kind == 23) {
		GDExtensionStorageSceneDepthRetireRequestV1 q;
		memcpy(&q, bytes, sizeof(q));
		uint32_t index;
		const Error error = qualification_scene_depth_locked(bridge, q.facet, index);
		if (error != OK) {
			return error;
		}
		const auto *child = bridge->scene_depth[index];
		if (child->quoting) {
			return ERR_BUSY;
		}
		if (q.retire_attempt != 3 || q.allocation_slot != child->origin.allocation_slot || q.part != child->origin.part || q.allocation_generation != child->origin.allocation_generation ||
				(child->retiring && memcmp(&q, &child->retirement, sizeof(q)))) {
			return ERR_INVALID_DATA;
		}
		return OK;
	}
	// Read only under the original Registry lock. This authenticates existing
	// cleanup ownership; it neither reserves a retirement nor changes a child.
	if (kind == 16) {
		GDExtensionQualificationResourceRetireV1 q;
		memcpy(&q, bytes, sizeof(q));
		QualificationResource *child = nullptr;
		Error e = qualification_resource_locked(bridge, q.resource, 0, child);
		if (e != OK || child->creating) {
			return ERR_DOES_NOT_EXIST;
		}
		if (q.rid != child->rid || q.object_serial != child->object_serial) {
			return ERR_INVALID_DATA;
		}
		if (child->retiring && memcmp(&child->retirement, &q, sizeof(q))) {
			return ERR_INVALID_DATA;
		}
		return OK;
	}
	if (kind == 3) {
		GDExtensionStorageRetireRequestV1 request;
		memcpy(&request, bytes, sizeof(request));
		QualificationBridge::Storage *child = request.backing.registry_instance == instance ? bridge->find_storage_by_serial_locked(request.backing.handle_serial) : nullptr;
		if (!child || child->creating || child->acknowledged) {
			return ERR_DOES_NOT_EXIST;
		}
		if (child->retiring) {
			return memcmp(&child->retirement, &request, sizeof(request)) ? ERR_INVALID_DATA : OK;
		}
		if (child->backing.rid != request.rid || child->backing.backing_serial != request.observed_backing_serial || child->origin.allocation_slot != request.allocation_slot || child->origin.part != request.part || child->origin.allocation_generation != request.allocation_generation) {
			return ERR_INVALID_DATA;
		}
		return OK;
	}
	if (kind == 19) {
		GDExtensionQualificationRasterRetireRequestV1 q;
		memcpy(&q, bytes, sizeof(q));
		if (q.raster.registry_instance != instance) {
			return ERR_DOES_NOT_EXIST;
		}
		if (auto *child = bridge->find_unit_by_serial_locked(q.raster.handle_serial); child && child->raster && !child->creating && !child->acknowledged) {
			return child->retiring && memcmp(&child->raster->retirement, &q, sizeof(q)) ? ERR_INVALID_DATA : OK;
		}
		return ERR_DOES_NOT_EXIST;
	}
	if (kind == 5) {
		GDExtensionNativeUnitRetireRequestV1 request;
		memcpy(&request, bytes, sizeof(request));
		QualificationBridge::NativeUnit *child = request.unit.registry_instance == instance ? bridge->find_unit_by_serial_locked(request.unit.handle_serial) : nullptr;
		if (!child || child->raster || child->creating || child->acknowledged) {
			return ERR_DOES_NOT_EXIST;
		}
		if (child->retiring && child->report.retire_operation != request.retire_operation) {
			return ERR_INVALID_DATA;
		}
		return OK;
	}
	return ERR_INVALID_PARAMETER;
}

GDExtensionDeviceSessionResultV1 Registry::qualification_storage_retire(GDExtensionQualificationBridgeRefV1 ref, const GDExtensionStorageRetireRequestV1 *request, GDExtensionStorageRetireRefV1 *out, GDExtensionStorageRetireReportV1 *report) {
	if (!aligned(request) || !aligned(out) || !aligned(report) || !separate(request, sizeof(*request), out, sizeof(*out)) || !separate(request, sizeof(*request), report, sizeof(*report)) || !separate(out, sizeof(*out), report, sizeof(*report))) {
		return result(ERR_INVALID_PARAMETER, 2);
	}
	*out = {};
	*report = {};
	if (!valid_abi(&request->abi) || request->reserved || !request->retire_attempt) {
		return result(ERR_INVALID_PARAMETER, 2);
	}
	QualificationBridge *bridge = nullptr;
	RenderingDevice *rd = nullptr;
	QualificationBridge::Storage *child = nullptr;
	{
		Lock lock(*this);
		Error error = qualification_bridge_locked(ref, true, false, bridge, rd);
		if (error != OK) {
			return result(error, error == ERR_UNAUTHORIZED ? 15 : 16);
		}
		error = qualification_cleanup_retire_matches_original_child_locked(bridge, 3, request);
		if (error != OK) {
			return result(error, error == ERR_DOES_NOT_EXIST ? 17 : 16);
		}
		if (request->backing.registry_instance == instance) {
			child = bridge->find_storage_by_serial_locked(request->backing.handle_serial);
		}
		if (child->retiring) {
			*out = { instance, child->retire_serial };
			*report = child->report;
			return result(OK);
		}
		CRASH_COND(!child->retire_serial || !child->dependency_serial);
		child->retirement = *request;
		child->retiring = true;
		child->physical.use_closed.store(true);
		bump_resource_permission_epoch();
		auto &r = child->report;
		r.abi = { 1, sizeof(GDExtensionDeviceExitAbi), 0 };
		r.rid = request->rid;
		r.backing_serial = request->observed_backing_serial;
		r.retire_cell_serial = child->retire_serial;
		r.frame_slot = UINT32_MAX;
		r.allocation_generation = request->allocation_generation;
		r.retire_attempt = request->retire_attempt;
		r.allocation_slot = request->allocation_slot;
		r.part = request->part;
	}
	qualification_retire_step(bridge, rd, child->serial, 1);
	Lock lock(*this);
	*out = { instance, child->retire_serial };
	*report = child->report;
	return result(OK);
}

GDExtensionDeviceSessionResultV1 Registry::qualification_native_unit_retire(GDExtensionQualificationBridgeRefV1 ref, const GDExtensionNativeUnitRetireRequestV1 *request, GDExtensionNativeUnitRetireRefV1 *out, GDExtensionNativeUnitRetireReportV1 *report) {
	if (!aligned(request) || !aligned(out) || !aligned(report) || !separate(request, sizeof(*request), out, sizeof(*out)) || !separate(request, sizeof(*request), report, sizeof(*report)) || !separate(out, sizeof(*out), report, sizeof(*report))) {
		return result(ERR_INVALID_PARAMETER, 2);
	}
	*out = {};
	*report = {};
	if (!valid_abi(&request->abi) || request->reserved || !request->retire_operation) {
		return result(ERR_INVALID_PARAMETER, 2);
	}
	QualificationBridge *bridge = nullptr;
	RenderingDevice *rd = nullptr;
	QualificationBridge::NativeUnit *child = nullptr;
	{
		Lock lock(*this);
		Error error = qualification_bridge_locked(ref, true, false, bridge, rd);
		if (error != OK) {
			return result(error, error == ERR_UNAUTHORIZED ? 15 : 16);
		}
		error = qualification_cleanup_retire_matches_original_child_locked(bridge, 5, request);
		if (error != OK) {
			return result(error, error == ERR_DOES_NOT_EXIST ? 17 : 16);
		}
		if (request->unit.registry_instance == instance) {
			child = bridge->find_unit_by_serial_locked(request->unit.handle_serial);
		}
		if (child->retiring) {
			*out = { instance, child->retire_serial };
			*report = child->report;
			return result(OK);
		}
		CRASH_COND(!child->retire_serial || !child->dependency_serial);
		child->retiring = true;
		child->shader.use_closed.store(true);
		child->pipeline.use_closed.store(true);
		bump_resource_permission_epoch();
		auto &r = child->report;
		r.abi = { 1, sizeof(GDExtensionDeviceExitAbi), 0 };
		r.unit = request->unit;
		r.shader_rid = child->backing.shader_rid;
		r.pipeline_rid = child->backing.pipeline_rid;
		r.shader_serial = child->backing.shader_serial;
		r.pipeline_serial = child->backing.pipeline_serial;
		r.shader_frame_slot = r.shader_rid ? UINT32_MAX : 0;
		r.pipeline_frame_slot = r.pipeline_rid ? UINT32_MAX : 0;
		r.report_revision = 1;
		r.retire_operation = request->retire_operation;
	}
	qualification_retire_step(bridge, rd, child->serial, 2);
	Lock lock(*this);
	*out = { instance, child->retire_serial };
	*report = child->report;
	return result(OK);
}

GDExtensionDeviceSessionResultV1 Registry::qualification_storage_retire_observe(GDExtensionQualificationBridgeRefV1 ref, GDExtensionStorageRetireRefV1 retire, const GDExtensionQualificationBudgetV1 *budget, GDExtensionStorageRetireReportV1 *out) {
	if (!aligned(budget) || !aligned(out) || !separate(budget, sizeof(*budget), out, sizeof(*out))) {
		return result(ERR_INVALID_PARAMETER, 2);
	}
	*out = {};
	if (!valid_abi(&budget->abi) || budget->reserved || budget->max_passes < 1 || budget->max_passes > 32 || budget->max_micros < 1 || budget->max_micros > 5000) {
		return result(ERR_INVALID_PARAMETER, 2);
	}
	uint64_t serial = 0;
	{
		Lock lock(*this);
		QualificationBridge *bridge = nullptr;
		RenderingDevice *rd = nullptr;
		Error error = qualification_bridge_locked(ref, false, false, bridge, rd);
		if (error != OK) {
			return result(error, 17);
		}
		if (retire.registry_instance == instance) {
			if (auto *child = bridge->find_storage_by_retire_serial_locked(retire.handle_serial); child && child->retiring && !child->acknowledged && child->retire_serial == retire.handle_serial) {
				serial = child->serial;
			}
		}
		if (!serial) {
			return result(ERR_DOES_NOT_EXIST, 17);
		}
	}
	Error error = qualification_schedule(ref, serial, 1, *budget);
	if (error != OK) {
		return result(error, 17);
	}
	Lock lock(*this);
	QualificationBridge *bridge = nullptr;
	RenderingDevice *rd = nullptr;
	error = qualification_bridge_locked(ref, false, false, bridge, rd);
	if (error != OK) {
		return result(error, 17);
	}
	if (auto *child = bridge->find_storage_by_serial_locked(serial)) {
		*out = child->report;
		return result(OK);
	}
	return result(ERR_DOES_NOT_EXIST, 17);
}
GDExtensionDeviceSessionResultV1 Registry::qualification_native_unit_retire_observe(GDExtensionQualificationBridgeRefV1 ref, GDExtensionNativeUnitRetireRefV1 retire, const GDExtensionQualificationBudgetV1 *budget, GDExtensionNativeUnitRetireReportV1 *out) {
	if (!aligned(budget) || !aligned(out) || !separate(budget, sizeof(*budget), out, sizeof(*out))) {
		return result(ERR_INVALID_PARAMETER, 2);
	}
	*out = {};
	if (!valid_abi(&budget->abi) || budget->reserved || budget->max_passes < 1 || budget->max_passes > 32 || budget->max_micros < 1 || budget->max_micros > 5000) {
		return result(ERR_INVALID_PARAMETER, 2);
	}
	uint64_t serial = 0;
	{
		Lock lock(*this);
		QualificationBridge *bridge = nullptr;
		RenderingDevice *rd = nullptr;
		Error error = qualification_bridge_locked(ref, false, false, bridge, rd);
		if (error != OK) {
			return result(error, 17);
		}
		if (retire.registry_instance == instance) {
			if (auto *child = bridge->find_unit_by_retire_serial_locked(retire.handle_serial); child && !child->raster && child->retiring && !child->acknowledged && child->retire_serial == retire.handle_serial) {
				serial = child->serial;
			}
		}
		if (!serial) {
			return result(ERR_DOES_NOT_EXIST, 17);
		}
	}
	Error error = qualification_schedule(ref, serial, 2, *budget);
	if (error != OK) {
		return result(error, 17);
	}
	Lock lock(*this);
	QualificationBridge *bridge = nullptr;
	RenderingDevice *rd = nullptr;
	error = qualification_bridge_locked(ref, false, false, bridge, rd);
	if (error != OK) {
		return result(error, 17);
	}
	if (auto *child = bridge->find_unit_by_serial_locked(serial)) {
		*out = child->report;
		return result(OK);
	}
	return result(ERR_DOES_NOT_EXIST, 17);
}
GDExtensionDeviceSessionResultV1 Registry::qualification_storage_retire_release(GDExtensionQualificationBridgeRefV1 ref, GDExtensionStorageRetireRefV1 retire) {
	Lock lock(*this);
	QualificationBridge *bridge = nullptr;
	RenderingDevice *rd = nullptr;
	Error error = qualification_bridge_locked(ref, false, false, bridge, rd);
	if (error != OK) {
		return result(error, 17);
	}
	if (retire.registry_instance != instance || !retire.handle_serial) {
		return result(ERR_INVALID_DATA, 17);
	}
	if (auto *child = bridge->find_storage_by_retire_serial_locked(retire.handle_serial); child && child->retiring && !child->acknowledged && child->retire_serial == retire.handle_serial) {
		if (child->maintenance_error != OK || child->report.state != 1 || child->report.return_status != 1 || child->report.reason || child->report.native_error || child->report.native_code || !child->physical.free_event) {
			return result(ERR_BUSY, 16);
		}
		if (child->queued) {
			return result(ERR_BUSY, 19);
		}
		if (child->physical.production_uses) {
			return result(ERR_BUSY, 16);
		}
		if (child->cleanup_serial_reserved) {
			CRASH_COND(!qualification_cleanup_serial_reservations);
			--qualification_cleanup_serial_reservations;
			child->cleanup_serial_reserved = false;
		}
		bridge->acknowledge_child_locked(child);
		++bridge->storage_acknowledged_count;
		bridge->trace_storage_child(*child, "acknowledged");
		--bridge->children;
		--records[bridge->library].private_refs;
		qualification_trim_cleanup_ref_credits_locked(bridge);
		return result(OK);
	}
	return result(ERR_DOES_NOT_EXIST, 17);
}
GDExtensionDeviceSessionResultV1 Registry::qualification_native_unit_retire_release(GDExtensionQualificationBridgeRefV1 ref, GDExtensionNativeUnitRetireRefV1 retire) {
	Lock lock(*this);
	QualificationBridge *bridge = nullptr;
	RenderingDevice *rd = nullptr;
	Error error = qualification_bridge_locked(ref, false, false, bridge, rd);
	if (error != OK) {
		return result(error, 17);
	}
	if (retire.registry_instance != instance || !retire.handle_serial) {
		return result(ERR_INVALID_DATA, 17);
	}
	if (auto *child = bridge->find_unit_by_retire_serial_locked(retire.handle_serial); child && !child->raster && child->retiring && !child->acknowledged && child->retire_serial == retire.handle_serial) {
		if (child->maintenance_error != OK || child->report.state != 1 || child->report.return_status != 1 || child->report.reason || child->report.native_error || child->report.native_code || child->report.unresolved_mask || child->report.freed_mask != child->backing.known_mask || child->backing.possible_mask) {
			return result(ERR_BUSY, 16);
		}
		if (child->queued) {
			return result(ERR_BUSY, 19);
		}
		const auto &backing = child->backing;
		const auto &report = child->report;
		const uint32_t known = backing.known_mask;
		if (!child->retiring || (known != 1U && known != 3U) || !valid_abi(&backing.abi) || !valid_abi(&report.abi) ||
				backing.unit.registry_instance != instance || backing.unit.handle_serial != child->serial ||
				report.unit.registry_instance != backing.unit.registry_instance || report.unit.handle_serial != backing.unit.handle_serial ||
				!backing.event_seq || !report.report_revision || !report.retire_operation || !child->dependency_serial ||
				report.dependency_set_serial != child->dependency_serial || report.enqueued_mask != known || report.absent_mask) {
			return result(ERR_BUSY, 16);
		}
		MutexLock shader_lock(child->shader.mutex);
		MutexLock pipeline_lock(child->pipeline.mutex);
		auto matches = [&](const QualificationPhysicalReturn &cell, uint64_t rid, uint64_t serial, uint64_t reported_rid, uint64_t reported_serial, uint32_t frame, uint64_t epoch, uint64_t event) {
			return !cell.production_uses && rid && serial && cell.bridge == bridge->serial && cell.child == child->serial && cell.rid == rid && cell.serial == serial &&
					cell.use_closed.load() && cell.enqueued && cell.frame_slot != UINT32_MAX && cell.frame_epoch && cell.free_event &&
					cell.free_event == cell.reserved_event && cell.free_event > backing.event_seq && reported_rid == rid && reported_serial == serial &&
					frame == cell.frame_slot && epoch == cell.frame_epoch && event == cell.free_event;
		};
		auto absent = [](const QualificationPhysicalReturn &cell, uint64_t rid, uint64_t serial, uint64_t reported_rid, uint64_t reported_serial, uint32_t frame, uint64_t epoch, uint64_t event) {
			return !rid && !serial && !reported_rid && !reported_serial && !frame && !epoch && !event &&
					!cell.production_uses && !cell.rid && !cell.serial && !cell.event_capacity_reserved && !cell.enqueued && !cell.reserved_event && !cell.free_event;
		};
		if ((known & 1U) ? !matches(child->shader, backing.shader_rid, backing.shader_serial, report.shader_rid, report.shader_serial, report.shader_frame_slot, report.shader_frame_epoch, report.shader_free_event_seq) : !absent(child->shader, backing.shader_rid, backing.shader_serial, report.shader_rid, report.shader_serial, report.shader_frame_slot, report.shader_frame_epoch, report.shader_free_event_seq)) {
			return result(ERR_BUSY, 16);
		}
		if ((known & 2U) ? !matches(child->pipeline, backing.pipeline_rid, backing.pipeline_serial, report.pipeline_rid, report.pipeline_serial, report.pipeline_frame_slot, report.pipeline_frame_epoch, report.pipeline_free_event_seq) : !absent(child->pipeline, backing.pipeline_rid, backing.pipeline_serial, report.pipeline_rid, report.pipeline_serial, report.pipeline_frame_slot, report.pipeline_frame_epoch, report.pipeline_free_event_seq)) {
			return result(ERR_BUSY, 16);
		}
		if (known == 3U && child->shader.free_event == child->pipeline.free_event) {
			return result(ERR_BUSY, 16);
		}
		if (child->cleanup_serial_reserved) {
			CRASH_COND(!qualification_cleanup_serial_reservations);
			--qualification_cleanup_serial_reservations;
			child->cleanup_serial_reserved = false;
		}
		bridge->acknowledge_unit_locked(child);
		--bridge->children;
		--records[bridge->library].private_refs;
		qualification_trim_cleanup_ref_credits_locked(bridge);
		return result(OK);
	}
	return result(ERR_DOES_NOT_EXIST, 17);
}
static GDExtensionDeviceSessionResultV1 open(const GDExtensionDeviceExitAbi *a, GDExtensionDeviceExitSceneReadyContextRef f, GDExtensionDeviceRegistryContextRef c, GDExtensionOriginalDeviceSessionRef s, GDExtensionDeviceExitLibraryCodeHoldRef h, GDExtensionQualificationBridgeRefV1 *o) {
	return Registry::get_singleton().qualification_open(a, f, c, s, h, o);
}
static GDExtensionDeviceSessionResultV1 backing(GDExtensionQualificationBridgeRefV1 b, uint64_t r, GDExtensionQualificationBackingV1 *o) {
	return Registry::get_singleton().qualification_backing(b, r, o);
}
static GDExtensionDeviceSessionResultV1 close(GDExtensionQualificationBridgeRefV1 b) {
	return Registry::get_singleton().qualification_close(b);
}

static GDExtensionDeviceSessionResultV1 storage_domain_install(GDExtensionQualificationBridgeRefV1 b, const GDExtensionStorageDomainV1 *q) {
	return Registry::get_singleton().qualification_storage_domain_install(b, q);
}
static GDExtensionDeviceSessionResultV1 storage_generation_finalize(GDExtensionQualificationBridgeRefV1 b, const GDExtensionStorageGenerationFinalizeV1 *q) {
	return Registry::get_singleton().qualification_storage_generation_finalize(b, q);
}
static GDExtensionDeviceSessionResultV1 storage_create(GDExtensionQualificationBridgeRefV1 b, const GDExtensionStorageCreateRequestV1 *q, GDExtensionStorageBackingV1 *o) {
	return Registry::get_singleton().qualification_storage_create(b, q, o);
}
static GDExtensionDeviceSessionResultV1 storage_retire(GDExtensionQualificationBridgeRefV1 b, const GDExtensionStorageRetireRequestV1 *q, GDExtensionStorageRetireRefV1 *r, GDExtensionStorageRetireReportV1 *o) {
	return Registry::get_singleton().qualification_storage_retire(b, q, r, o);
}
static GDExtensionDeviceSessionResultV1 storage_retire_observe(GDExtensionQualificationBridgeRefV1 b, GDExtensionStorageRetireRefV1 r, const GDExtensionQualificationBudgetV1 *q, GDExtensionStorageRetireReportV1 *o) {
	return Registry::get_singleton().qualification_storage_retire_observe(b, r, q, o);
}
static GDExtensionDeviceSessionResultV1 storage_retire_release(GDExtensionQualificationBridgeRefV1 b, GDExtensionStorageRetireRefV1 r) {
	return Registry::get_singleton().qualification_storage_retire_release(b, r);
}
static GDExtensionDeviceSessionResultV1 raster_unit_create(GDExtensionQualificationBridgeRefV1 b, const GDExtensionQualificationRasterCreateV1 *q, const void *p, uint64_t n, GDExtensionQualificationRasterBackingV1 *o) {
	return Registry::get_singleton().qualification_raster_unit_create(b, q, p, n, o);
}
static GDExtensionDeviceSessionResultV1 raster_unit_retire(GDExtensionQualificationBridgeRefV1 b, const GDExtensionQualificationRasterRetireRequestV1 *q, GDExtensionQualificationRasterRetireRefV1 *r, GDExtensionQualificationRasterRetireReportV1 *o) {
	return Registry::get_singleton().qualification_raster_unit_retire(b, q, r, o);
}
static GDExtensionDeviceSessionResultV1 raster_unit_retire_observe(GDExtensionQualificationBridgeRefV1 b, GDExtensionQualificationRasterRetireRefV1 r, const GDExtensionQualificationBudgetV1 *q, GDExtensionQualificationRasterRetireReportV1 *o) {
	return Registry::get_singleton().qualification_raster_unit_retire_observe(b, r, q, o);
}
static GDExtensionDeviceSessionResultV1 raster_unit_retire_release(GDExtensionQualificationBridgeRefV1 b, GDExtensionQualificationRasterRetireRefV1 r) {
	return Registry::get_singleton().qualification_raster_unit_retire_release(b, r);
}
static GDExtensionDeviceSessionResultV1 native_unit_create(GDExtensionQualificationBridgeRefV1 b, const GDExtensionNativeUnitCreateRequestV1 *q, const void *p, uint64_t n, GDExtensionNativeUnitBackingV1 *o) {
	return Registry::get_singleton().qualification_native_unit_create(b, q, p, n, o);
}
static GDExtensionDeviceSessionResultV1 native_unit_retire(GDExtensionQualificationBridgeRefV1 b, const GDExtensionNativeUnitRetireRequestV1 *q, GDExtensionNativeUnitRetireRefV1 *r, GDExtensionNativeUnitRetireReportV1 *o) {
	return Registry::get_singleton().qualification_native_unit_retire(b, q, r, o);
}
static GDExtensionDeviceSessionResultV1 native_unit_retire_observe(GDExtensionQualificationBridgeRefV1 b, GDExtensionNativeUnitRetireRefV1 r, const GDExtensionQualificationBudgetV1 *q, GDExtensionNativeUnitRetireReportV1 *o) {
	return Registry::get_singleton().qualification_native_unit_retire_observe(b, r, q, o);
}
static GDExtensionDeviceSessionResultV1 native_unit_retire_release(GDExtensionQualificationBridgeRefV1 b, GDExtensionNativeUnitRetireRefV1 r) {
	return Registry::get_singleton().qualification_native_unit_retire_release(b, r);
}
static GDExtensionDeviceSessionResultV1 system_scalar_record(GDExtensionQualificationBridgeRefV1 b, const GDExtensionSystemScalarRecordV1 *q, GDExtensionSystemScalarTicketRefV1 *t, GDExtensionSystemScalarReportV1 *o) {
	return Registry::get_singleton().system_scalar_record(b, q, t, o);
}
static GDExtensionDeviceSessionResultV1 system_scalar_observe(GDExtensionQualificationBridgeRefV1 b, GDExtensionSystemScalarTicketRefV1 t, const GDExtensionQualificationBudgetV1 *q, GDExtensionSystemScalarReportV1 *o) {
	return Registry::get_singleton().system_scalar_observe(b, t, q, o);
}
static GDExtensionDeviceSessionResultV1 system_scalar_facts(GDExtensionQualificationBridgeRefV1 b, GDExtensionSystemScalarTicketRefV1 t, uint64_t r, uint32_t f, uint32_t c, GDExtensionQualificationFactV1 *o, uint32_t *n) {
	return Registry::get_singleton().system_scalar_facts(b, t, r, f, c, o, n);
}
static GDExtensionDeviceSessionResultV1 system_scalar_copy(GDExtensionQualificationBridgeRefV1 b, GDExtensionSystemScalarTicketRefV1 t, uint64_t r, void *o, uint32_t c, uint32_t *n) {
	return Registry::get_singleton().system_scalar_copy(b, t, r, o, c, n);
}
static GDExtensionDeviceSessionResultV1 system_scalar_cancel(GDExtensionQualificationBridgeRefV1 b, GDExtensionSystemScalarTicketRefV1 t) {
	return Registry::get_singleton().system_scalar_cancel(b, t);
}
static GDExtensionDeviceSessionResultV1 system_scalar_release(GDExtensionQualificationBridgeRefV1 b, GDExtensionSystemScalarTicketRefV1 t) {
	return Registry::get_singleton().system_scalar_release(b, t);
}
static GDExtensionDeviceSessionResultV1 record(GDExtensionQualificationBridgeRefV1 b, const GDExtensionQualificationRecordV1 *q, GDExtensionQualificationTicketRefV1 *t, GDExtensionQualificationReportV1 *o) {
	return Registry::get_singleton().qualification_record(b, q, t, o);
}
static GDExtensionDeviceSessionResultV1 observe(GDExtensionQualificationBridgeRefV1 b, GDExtensionQualificationTicketRefV1 t, const GDExtensionQualificationBudgetV1 *q, GDExtensionQualificationReportV1 *o) {
	return Registry::get_singleton().qualification_observe(b, t, q, o);
}
static GDExtensionDeviceSessionResultV1 facts(GDExtensionQualificationBridgeRefV1 b, GDExtensionQualificationTicketRefV1 t, uint64_t r, uint32_t f, uint32_t c, GDExtensionQualificationFactV1 *o, uint32_t *n) {
	return Registry::get_singleton().qualification_facts(b, t, r, f, c, o, n);
}
static GDExtensionDeviceSessionResultV1 copy(GDExtensionQualificationBridgeRefV1 b, GDExtensionQualificationTicketRefV1 t, uint64_t r, void *o, uint32_t c, uint32_t *n) {
	return Registry::get_singleton().qualification_copy(b, t, r, o, c, n);
}
static GDExtensionDeviceSessionResultV1 release(GDExtensionQualificationBridgeRefV1 b, GDExtensionQualificationTicketRefV1 t) {
	return Registry::get_singleton().qualification_release(b, t);
}
static GDExtensionDeviceSessionResultV1 prepare_uploads(GDExtensionQualificationBridgeRefV1 b, const GDExtensionQualificationUploadPrepareV1 *q, const GDExtensionQualificationUploadPlanV1 *p, uint32_t n, GDExtensionQualificationTicketRefV1 *t, GDExtensionQualificationReportV1 *o) {
	return Registry::get_singleton().qualification_prepare_uploads(b, q, p, n, t, o);
}
static GDExtensionDeviceSessionResultV1 upload(GDExtensionQualificationBridgeRefV1 b, GDExtensionQualificationTicketRefV1 t, const GDExtensionQualificationUploadRequestV1 *q, const void *p, uint32_t n, GDExtensionQualificationUploadSegmentV1 *s, uint32_t c, GDExtensionQualificationUploadReportV1 *o) {
	return Registry::get_singleton().qualification_upload(b, t, q, p, n, s, c, o);
}
static GDExtensionDeviceSessionResultV1 record_prepared(GDExtensionQualificationBridgeRefV1 b, GDExtensionQualificationTicketRefV1 t, const GDExtensionQualificationRecordV1 *q, GDExtensionQualificationReportV1 *o) {
	return Registry::get_singleton().qualification_record_prepared(b, t, q, o);
}
static GDExtensionDeviceSessionResultV1 prepare_uploads_v2(GDExtensionQualificationBridgeRefV1 b, const GDExtensionQualificationUploadPrepareV1 *q, const GDExtensionQualificationUploadPlanV1 *p, uint32_t n, GDExtensionQualificationTicketRefV1 *t, GDExtensionQualificationReportV2 *o) {
	return Registry::get_singleton().qualification_prepare_uploads_v2(b, q, p, n, t, o);
}
static GDExtensionDeviceSessionResultV1 record_prepared_v2(GDExtensionQualificationBridgeRefV1 b, GDExtensionQualificationTicketRefV1 t, const GDExtensionQualificationRecordV2 *q, GDExtensionQualificationReportV2 *o) {
	return Registry::get_singleton().qualification_record_prepared_v2(b, t, q, o);
}
static GDExtensionDeviceSessionResultV1 record_prepared_v3(GDExtensionQualificationBridgeRefV1 b, GDExtensionQualificationTicketRefV1 t, const GDExtensionQualificationRecordV3 *q, GDExtensionQualificationReportV2 *o) {
	return Registry::get_singleton().qualification_record_prepared_v3(b, t, q, o);
}
static GDExtensionDeviceSessionResultV1 record_method_v1(GDExtensionQualificationBridgeRefV1 b, GDExtensionQualificationTicketRefV1 t, const GDExtensionQualificationMethodRecordV1 *q, GDExtensionQualificationMethodReportV1 *o) {
	return Registry::get_singleton().qualification_record_method_v1(b, t, q, o);
}
static GDExtensionDeviceSessionResultV1 observe_method_v1(GDExtensionQualificationBridgeRefV1 b, GDExtensionQualificationTicketRefV1 t, const GDExtensionQualificationBudgetV1 *q, GDExtensionQualificationMethodReportV1 *o) {
	return Registry::get_singleton().qualification_observe_method_v1(b, t, q, o);
}
static_assert(std::is_same_v<decltype(&record_method_v1), GDExtensionInterfaceDeviceSessionQualificationRecordMethodV1>);
static_assert(std::is_same_v<decltype(&observe_method_v1), GDExtensionInterfaceDeviceSessionQualificationObserveMethodV1>);
static GDExtensionDeviceSessionResultV1 record_prepared_v4(GDExtensionQualificationBridgeRefV1 b, GDExtensionQualificationTicketRefV1 t, const GDExtensionQualificationRecordV4 *q, const GDExtensionQualificationDepthDrawV1 *d, uint32_t n, const void *p, uint64_t z, GDExtensionQualificationReportV3 *o) {
	return Registry::get_singleton().qualification_record_prepared_v4(b, t, q, d, n, p, z, o);
}
static GDExtensionDeviceSessionResultV1 observe_v3(GDExtensionQualificationBridgeRefV1 b, GDExtensionQualificationTicketRefV1 t, const GDExtensionQualificationBudgetV1 *q, GDExtensionQualificationReportV3 *o) {
	return Registry::get_singleton().qualification_observe_v3(b, t, q, o);
}
static_assert(std::is_same_v<decltype(&record_prepared_v4), GDExtensionInterfaceDeviceSessionQualificationRecordPreparedV4>);
static_assert(std::is_same_v<decltype(&observe_v3), GDExtensionInterfaceDeviceSessionQualificationObserveV3>);
static GDExtensionDeviceSessionResultV1 observe_v2(GDExtensionQualificationBridgeRefV1 b, GDExtensionQualificationTicketRefV1 t, const GDExtensionQualificationBudgetV1 *q, GDExtensionQualificationReportV2 *o) {
	return Registry::get_singleton().qualification_observe_v2(b, t, q, o);
}
static GDExtensionDeviceSessionResultV1 cancel(GDExtensionQualificationBridgeRefV1 b, GDExtensionQualificationTicketRefV1 t) {
	return Registry::get_singleton().qualification_cancel(b, t);
}
static GDExtensionDeviceSessionResultV1 rt_configure(GDExtensionQualificationBridgeRefV1 b, const GDExtensionQualificationRtConfigV1 *c) {
	return Registry::get_singleton().qualification_rt_configure(b, c);
}
static GDExtensionDeviceSessionResultV1 rt_reserve(GDExtensionQualificationBridgeRefV1 b, const GDExtensionQualificationRtRequestV1 *h, const void *q, const void *p, GDExtensionQualificationRtRefV1 *r) {
	return Registry::get_singleton().qualification_rt_reserve(b, h, q, p, r);
}
static GDExtensionDeviceSessionResultV1 rt_activate(GDExtensionQualificationBridgeRefV1 b, GDExtensionQualificationRtRefV1 r) {
	return Registry::get_singleton().qualification_rt_activate(b, r);
}
static GDExtensionDeviceSessionResultV1 rt_observe(GDExtensionQualificationBridgeRefV1 b, GDExtensionQualificationRtRefV1 r, GDExtensionQualificationRtObservationV1 *o, void *p, uint32_t n, GDExtensionQualificationUploadSegmentV1 *s, uint32_t c) {
	return Registry::get_singleton().qualification_rt_observe(b, r, o, p, n, s, c);
}
static GDExtensionDeviceSessionResultV1 rt_release(GDExtensionQualificationBridgeRefV1 b, GDExtensionQualificationRtRefV1 r) {
	return Registry::get_singleton().qualification_rt_release(b, r);
}
static GDExtensionDeviceSessionResultV1 height_service_reserve_v2(GDExtensionQualificationBridgeRefV1 b, const GDExtensionSceneDepthServiceRequestV2 *r, const GDExtensionQualificationServiceGrantV2 *g, GDExtensionQualificationRtRefV1 *o) {
	return Registry::get_singleton().qualification_scene_depth_service_reserve_v2(b, r, g, o);
}
static GDExtensionDeviceSessionResultV1 height_service_activate_v2(GDExtensionQualificationBridgeRefV1 b, GDExtensionQualificationRtRefV1 r, uint64_t g, uint64_t e) {
	return Registry::get_singleton().qualification_scene_depth_service_activate_v2(b, r, g, e);
}
static GDExtensionDeviceSessionResultV1 height_service_observe_v2(GDExtensionQualificationBridgeRefV1 b, GDExtensionQualificationRtRefV1 r, GDExtensionQualificationServiceObservationV2 *o, GDExtensionStorageSceneDepthReportV1 *a) {
	return Registry::get_singleton().qualification_scene_depth_service_observe_v2(b, r, o, a);
}
static_assert(std::is_same_v<decltype(&height_service_reserve_v2), GDExtensionInterfaceDeviceSessionQualificationSceneDepthServiceReserveV2>);
static_assert(std::is_same_v<decltype(&height_service_activate_v2), GDExtensionInterfaceDeviceSessionQualificationSceneDepthServiceActivateV2>);
static_assert(std::is_same_v<decltype(&height_service_observe_v2), GDExtensionInterfaceDeviceSessionQualificationSceneDepthServiceObserveV2>);

// BUG-215: Stateless, pure-C, thread-safe compute GLSL -> SPIR-V (+ optional
// native shader container) compiler procedure. Uses Godot core RenderingDevice
// C++ methods directly with zero GDExtension BindingLifetime wrappers so
// worker std::threads outside a RegistrationContext never trigger exit(86).
typedef void *(*GDExtensionCompileAllocFnV1)(void *p_ctx, uint64_t p_size);

typedef struct {
	uint32_t abi_version;
	uint32_t struct_size;
	const char *glsl_utf8;
	uint64_t glsl_len;
	uint64_t max_spirv_bytes;
	uint64_t max_container_bytes;
	uint32_t compile_flags;
	uint32_t spirv_only;
	GDExtensionCompileAllocFnV1 alloc_fn;
	void *alloc_ctx;
} GDExtensionCompileComputeGlslInputV1;

typedef struct {
	uint32_t abi_version;
	uint32_t struct_size;
	int32_t native_error;
	uint32_t failed_stage;
	void *spirv_ptr;
	uint64_t spirv_size;
	void *container_ptr;
	uint64_t container_size;
	void *error_ptr;
	uint64_t error_size;
} GDExtensionCompileComputeGlslOutputV1;

#if UINTPTR_MAX == UINT64_MAX
static_assert(sizeof(GDExtensionCompileComputeGlslInputV1) == 64);
static_assert(sizeof(GDExtensionCompileComputeGlslOutputV1) == 64);
#endif

static constexpr uint32_t kCompileComputeStageNoneV1 = 0u;
static constexpr uint32_t kCompileComputeStageValidationV1 = 1u;
static constexpr uint32_t kCompileComputeStageSpirvCompileV1 = 2u;
static constexpr uint32_t kCompileComputeStageSpirvLimitV1 = 3u;
static constexpr uint32_t kCompileComputeStageContainerCompileV1 = 4u;
static constexpr uint32_t kCompileComputeStageContainerLimitV1 = 5u;
static constexpr uint32_t kCompileComputeStageAllocV1 = 6u;
static constexpr uint32_t kCompileComputeStageInvalidUtf8V1 = 7u;
static constexpr uint64_t kCompileComputeMaxOutputBytesV1 = 67108864ull;

static int32_t compile_compute_glsl_v1(
		const GDExtensionCompileComputeGlslInputV1 *p_input,
		GDExtensionCompileComputeGlslOutputV1 *p_output) {
#ifdef __APPLE__
	// V53-R21: Keep compile buffers warm in libmalloc magazines across startup
	// shader compilation instead of firing periodic malloc_zone_pressure_relief
	// (which marks ~590 MB MADV_FREE_REUSABLE mid-startup and immediately
	// re-faults on the next compile or play()). Dead compile magazines are
	// reclaimed cleanly at capture/teardown boundaries.
	struct AppleCompileHeapReliefGuard {
		bool did_compile = false;
		~AppleCompileHeapReliefGuard() {
			(void)did_compile;
		}
	} apple_relief_guard;
#endif
	if (!aligned(p_output) || p_output->abi_version != 1u || p_output->struct_size != sizeof(*p_output)) {
		return int32_t(ERR_INVALID_PARAMETER);
	}
	p_output->native_error = int32_t(OK);
	p_output->failed_stage = kCompileComputeStageNoneV1;
	p_output->spirv_ptr = nullptr;
	p_output->spirv_size = 0u;
	p_output->container_ptr = nullptr;
	p_output->container_size = 0u;
	p_output->error_ptr = nullptr;
	p_output->error_size = 0u;

	const auto fail_out = [&](Error p_err, uint32_t p_stage) -> int32_t {
		p_output->native_error = int32_t(p_err);
		p_output->failed_stage = p_stage;
		return int32_t(p_err);
	};

	if (!aligned(p_input) || p_input->abi_version != 1u || p_input->struct_size != sizeof(*p_input) ||
			p_input->glsl_utf8 == nullptr || p_input->glsl_len == 0u ||
			p_input->glsl_len > uint64_t(INT32_MAX) || p_input->spirv_only > 1u ||
			p_input->alloc_fn == nullptr ||
			(p_input->compile_flags & ~uint32_t(RenderingDevice::SHADER_COMPILE_FLAG_DISABLE_FAST_MATH)) != 0u) {
		return fail_out(ERR_INVALID_PARAMETER, kCompileComputeStageValidationV1);
	}

	RenderingDevice *rd = RenderingDevice::get_singleton();
	if (rd == nullptr && RenderingServer::get_singleton() != nullptr) {
		rd = RenderingServer::get_singleton()->get_rendering_device();
	}
	if (rd == nullptr) {
		return fail_out(ERR_UNAVAILABLE, kCompileComputeStageValidationV1);
	}

	String glsl_source;
	if (glsl_source.append_utf8(p_input->glsl_utf8, int(p_input->glsl_len)) != OK) {
		return fail_out(ERR_INVALID_DATA, kCompileComputeStageInvalidUtf8V1);
	}

	String compile_error;
	const Vector<uint8_t> spirv_bytes = rd->shader_compile_spirv_from_source(
			RenderingDevice::SHADER_STAGE_COMPUTE,
			glsl_source,
			RenderingDevice::SHADER_LANGUAGE_GLSL,
			&compile_error,
			false);
#ifdef __APPLE__
	apple_relief_guard.did_compile = true;
#endif

	if (!compile_error.is_empty()) {
		const CharString err_utf8 = compile_error.utf8();
		if (err_utf8.length() > 0) {
			const uint64_t err_len = uint64_t(err_utf8.length());
			void *err_dst = p_input->alloc_fn(p_input->alloc_ctx, err_len);
			if (err_dst != nullptr) {
				memcpy(err_dst, err_utf8.get_data(), size_t(err_len));
				p_output->error_ptr = err_dst;
				p_output->error_size = err_len;
			}
		}
		return fail_out(FAILED, kCompileComputeStageSpirvCompileV1);
	}

	if (spirv_bytes.is_empty()) {
		return fail_out(FAILED, kCompileComputeStageSpirvCompileV1);
	}

	const uint64_t spirv_len = uint64_t(spirv_bytes.size());
	const uint64_t spirv_limit =
			(p_input->max_spirv_bytes > 0u) ? p_input->max_spirv_bytes : kCompileComputeMaxOutputBytesV1;
	if (spirv_len > spirv_limit) {
		p_output->spirv_size = spirv_len;
		return fail_out(ERR_PARAMETER_RANGE_ERROR, kCompileComputeStageSpirvLimitV1);
	}

	void *spirv_dst = p_input->alloc_fn(p_input->alloc_ctx, spirv_len);
	if (spirv_dst == nullptr) {
		return fail_out(ERR_OUT_OF_MEMORY, kCompileComputeStageAllocV1);
	}
	memcpy(spirv_dst, spirv_bytes.ptr(), size_t(spirv_len));
	p_output->spirv_ptr = spirv_dst;
	p_output->spirv_size = spirv_len;

	if (p_input->spirv_only != 0u) {
		return int32_t(OK);
	}

	Vector<RenderingDevice::ShaderStageSPIRVData> stages;
	RenderingDevice::ShaderStageSPIRVData compute_stage;
	compute_stage.shader_stage = RenderingDevice::SHADER_STAGE_COMPUTE;
	compute_stage.spirv = spirv_bytes;
	stages.push_back(compute_stage);

	const Vector<uint8_t> container_bytes = rd->shader_compile_binary_from_spirv_with_options(
			stages,
			String(),
			BitField<RenderingDevice::ShaderCompileFlags>(p_input->compile_flags));
	if (container_bytes.is_empty()) {
		return fail_out(FAILED, kCompileComputeStageContainerCompileV1);
	}

	const uint64_t container_len = uint64_t(container_bytes.size());
	const uint64_t container_limit = (p_input->max_container_bytes > 0u)
			? MIN(p_input->max_container_bytes, kCompileComputeMaxOutputBytesV1)
			: kCompileComputeMaxOutputBytesV1;
	if (container_len > container_limit) {
		p_output->container_size = container_len;
		return fail_out(ERR_PARAMETER_RANGE_ERROR, kCompileComputeStageContainerLimitV1);
	}

	void *container_dst = p_input->alloc_fn(p_input->alloc_ctx, container_len);
	if (container_dst == nullptr) {
		return fail_out(ERR_OUT_OF_MEMORY, kCompileComputeStageAllocV1);
	}
	memcpy(container_dst, container_bytes.ptr(), size_t(container_len));
	p_output->container_ptr = container_dst;
	p_output->container_size = container_len;
	// Horizon 2 [B-093]: Dispatch MTLLibrary prewarm asynchronously so the compile worker
	// immediately continues glslang/SPIRV-Cross for subsequent units while MTLCompilerService
	// overlaps MSL->AIR compilation across all CPU cores in parallel.
	rd->shader_prewarm_container_async(container_bytes, false);
	return int32_t(OK);
}

static int32_t prewarm_compute_container_v1(const void *p_bytes, uint64_t p_size) {
	if (p_bytes == nullptr || p_size == 0u || p_size > 67108864u) {
		return int32_t(ERR_INVALID_PARAMETER);
	}
	RenderingDevice *rd = RenderingDevice::get_singleton();
	if (rd == nullptr && RenderingServer::get_singleton() != nullptr) {
		rd = RenderingServer::get_singleton()->get_rendering_device();
	}
	if (rd == nullptr) {
		return int32_t(ERR_UNAVAILABLE);
	}
	Vector<uint8_t> bytes;
	bytes.resize(int64_t(p_size));
	memcpy(bytes.ptrw(), p_bytes, size_t(p_size));
	return int32_t(rd->shader_prewarm_container_async(bytes, true));
}

void register_qualification_scene_depth_interfaces();
void register_qualification_typed_interfaces();
void register_qualification_interfaces() {
	GDExtension::register_interface_function("device_session_qualification_compile_compute_glsl_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&compile_compute_glsl_v1));
	GDExtension::register_interface_function("device_session_qualification_prewarm_container_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&prewarm_compute_container_v1));
	register_qualification_scene_depth_interfaces();
	GDExtension::register_interface_function("device_session_qualification_scene_depth_service_reserve_v2", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&height_service_reserve_v2));
	GDExtension::register_interface_function("device_session_qualification_scene_depth_service_activate_v2", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&height_service_activate_v2));
	GDExtension::register_interface_function("device_session_qualification_scene_depth_service_observe_v2", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&height_service_observe_v2));
	register_qualification_typed_interfaces();
	GDExtension::register_interface_function("device_session_system_scalar_record_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&system_scalar_record));
	GDExtension::register_interface_function("device_session_system_scalar_observe_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&system_scalar_observe));
	GDExtension::register_interface_function("device_session_system_scalar_facts_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&system_scalar_facts));
	GDExtension::register_interface_function("device_session_system_scalar_copy_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&system_scalar_copy));
	GDExtension::register_interface_function("device_session_system_scalar_cancel_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&system_scalar_cancel));
	GDExtension::register_interface_function("device_session_system_scalar_release_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&system_scalar_release));
	GDExtension::register_interface_function("device_session_qualification_rt_configure_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&rt_configure));
	GDExtension::register_interface_function("device_session_qualification_rt_reserve_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&rt_reserve));
	GDExtension::register_interface_function("device_session_qualification_rt_activate_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&rt_activate));
	GDExtension::register_interface_function("device_session_qualification_rt_observe_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&rt_observe));
	GDExtension::register_interface_function("device_session_qualification_rt_release_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&rt_release));

	GDExtension::register_interface_function("device_session_qualification_record_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&record));
	GDExtension::register_interface_function("device_session_qualification_observe_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&observe));
	GDExtension::register_interface_function("device_session_qualification_facts_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&facts));
	GDExtension::register_interface_function("device_session_qualification_copy_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&copy));
	GDExtension::register_interface_function("device_session_qualification_release_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&release));
	GDExtension::register_interface_function("device_session_qualification_prepare_uploads_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&prepare_uploads));
	GDExtension::register_interface_function("device_session_qualification_prepare_uploads_v2", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&prepare_uploads_v2));
	GDExtension::register_interface_function("device_session_qualification_record_prepared_v2", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&record_prepared_v2));
	GDExtension::register_interface_function("device_session_qualification_record_method_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&record_method_v1));
	GDExtension::register_interface_function("device_session_qualification_observe_method_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&observe_method_v1));
	GDExtension::register_interface_function("device_session_qualification_record_prepared_v3", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&record_prepared_v3));
	GDExtension::register_interface_function("device_session_qualification_record_prepared_v4", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&record_prepared_v4));
	GDExtension::register_interface_function("device_session_qualification_observe_v3", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&observe_v3));
	GDExtension::register_interface_function("device_session_qualification_observe_v2", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&observe_v2));
	GDExtension::register_interface_function("device_session_qualification_upload_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&upload));
	GDExtension::register_interface_function("device_session_qualification_record_prepared_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&record_prepared));
	GDExtension::register_interface_function("device_session_qualification_cancel_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&cancel));

	GDExtension::register_interface_function("device_session_qualification_storage_domain_install_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&storage_domain_install));
	GDExtension::register_interface_function("device_session_qualification_storage_generation_finalize_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&storage_generation_finalize));
	GDExtension::register_interface_function("device_session_qualification_storage_create_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&storage_create));
	GDExtension::register_interface_function("device_session_qualification_storage_retire_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&storage_retire));
	GDExtension::register_interface_function("device_session_qualification_storage_retire_observe_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&storage_retire_observe));
	GDExtension::register_interface_function("device_session_qualification_storage_retire_release_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&storage_retire_release));
	GDExtension::register_interface_function("device_session_qualification_raster_unit_create_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&raster_unit_create));
	GDExtension::register_interface_function("device_session_qualification_raster_unit_retire_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&raster_unit_retire));
	GDExtension::register_interface_function("device_session_qualification_raster_unit_retire_observe_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&raster_unit_retire_observe));
	GDExtension::register_interface_function("device_session_qualification_raster_unit_retire_release_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&raster_unit_retire_release));
	GDExtension::register_interface_function("device_session_qualification_native_unit_create_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&native_unit_create));
	GDExtension::register_interface_function("device_session_qualification_native_unit_retire_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&native_unit_retire));
	GDExtension::register_interface_function("device_session_qualification_native_unit_retire_observe_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&native_unit_retire_observe));
	GDExtension::register_interface_function("device_session_qualification_native_unit_retire_release_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&native_unit_retire_release));
	GDExtension::register_interface_function("device_session_qualification_open_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&open));
	GDExtension::register_interface_function("device_session_qualification_backing_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&backing));
	GDExtension::register_interface_function("device_session_qualification_close_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&close));
}
} //namespace GDExtensionDeviceExit
