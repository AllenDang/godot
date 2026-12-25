/**************************************************************************/
/*  gdextension_production_window.cpp                                     */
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

#include "core/extension/gdextension_external_output_interface.h"
#include "core/extension/gdextension_production_legacy_projection.h"
#include "core/extension/gdextension_production_request.h"
#include "core/extension/gdextension_record_source.h"
#include "core/extension/gdextension_scene_phase_bind.h"
#include "core/os/os.h"
#include "core/os/thread.h"
#include "servers/rendering/renderer_rd/storage_rd/external_output_owner.h"
#include "servers/rendering/renderer_rd/storage_rd/particles_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/scene_connect_config.h"
#include "servers/rendering/renderer_scene_cull.h"
#include "servers/rendering/renderer_viewport.h"
#include "servers/rendering/rendering_device.h"
#include "servers/rendering/rendering_server_default.h"
#include "servers/rendering/rendering_server_globals.h" // IWYU pragma: keep

#include "modules/modules_enabled.gen.h" // IWYU pragma: keep

#include <algorithm>
#include <cstring>
#include <type_traits>

namespace GDExtensionDeviceExit {
// Defined beside the original CallableCustomExtension; no extension code runs.
bool scene_phase_callable_metadata(const Callable &, NormalRelayToken, const CleanupAction *&, const RecordRef *&);
namespace {
constexpr uint32_t PRODUCTION_DIRECT_MAX_OPERATIONS = 8192u;
uint32_t production_frame_append_limit(uint64_t p_scene_registration, uint32_t p_scene_max_operations, uint32_t p_capacity_suboperations) {
	if (p_scene_registration) {
		return p_scene_max_operations;
	}
	return p_capacity_suboperations > 1024u
			? MIN(PRODUCTION_DIRECT_MAX_OPERATIONS, p_capacity_suboperations)
			: SCENE_PHASE_MAX_OPERATIONS;
}
GDExtensionDeviceSessionResultV1 window_result(Error error) {
	return { int32_t(error), 0, 0, 0 };
}
template <class T>
bool window_aligned(const T *p) {
	return p && uintptr_t(p) % alignof(T) == 0;
}
} //namespace
struct Registry::ProductionPhysicalFrame {
	ProductionPhysicalFrame *previous = nullptr;
	Registry *registry = nullptr;
	ProductionRequest *request = nullptr;
	RenderingDevice *device = nullptr;
	const RegistrationContext *protected_entry = nullptr;
	const ProductionCameraInvocationBorrow *native_invocation = nullptr;
	uint64_t serial = 0, control = 0;
	uint32_t append_calls = 0;
	uint64_t scene_occurrence = 0;
	int profile_frame = -1;
	uint64_t profile_epoch = 0;
	uint32_t profile_id = 0;
	uint32_t profile_graph_begin = 0;
};
thread_local Registry::ProductionPhysicalFrame *Registry::production_physical_frame = nullptr;

uint64_t Registry::production_physical_frame_serial() const {
	return (production_physical_frame && production_physical_frame->registry == this) ? production_physical_frame->serial : 0;
}
#ifdef TESTS_ENABLED
void Registry::test_push_production_physical_frame(uint64_t p_serial, void *&r_saved) {
	ProductionPhysicalFrame *frame = memnew(ProductionPhysicalFrame);
	frame->previous = production_physical_frame;
	frame->registry = this;
	frame->serial = p_serial;
	production_physical_frame = frame;
	r_saved = frame;
}
void Registry::test_pop_production_physical_frame(void *p_saved) {
	ProductionPhysicalFrame *frame = static_cast<ProductionPhysicalFrame *>(p_saved);
	if (frame) {
		production_physical_frame = frame->previous;
		memdelete(frame);
	}
}
#endif

Error Registry::production_output_native_append_enter_locked() {
	auto *frame = production_physical_frame;
	if (!frame || frame->registry != this || !frame->request) {
		return ERR_UNAUTHORIZED;
	}
	ProductionRequest *request = nullptr;
	RenderingDevice *device = nullptr;
	const Error error = production_physical_request_locked({ instance, frame->serial }, { instance, frame->request->serial }, request, device, true);
	if (error != OK) {
		return error;
	}
	++frame->append_calls;
	return OK;
}

Error Registry::production_install_record_receiver(GDExtensionDeviceExitSceneReadyContextRef frame, GDExtensionProductionAttachmentRefV1 ref, ProductionRecordReceiver receiver, void *userdata, ProductionMetadataReceiver metadata_receiver) {
	if (!receiver) {
		return ERR_INVALID_PARAMETER;
	}
	Lock lock(*this);
	ProductionAttachment *attachment = nullptr;
	RenderingDevice *device = nullptr;
	Error error = production_attachment_locked(ref, true, attachment, device);
	if (error != OK) {
		return error;
	}
	View *view = nullptr;
	error = resolve_borrow_locked(frame.registry_instance, frame.handle_serial, ViewDomain::SCENE_READY, view);
	if (error != OK) {
		return error;
	}
	if (view->record != attachment->library || !RegistrationContext::current || RegistrationContext::current->level_phase != LevelPhase::SCENE_READY || records[view->record].scene_ready_state != Record::SceneReadyState::IN_FRAME) {
		return ERR_UNAUTHORIZED;
	}
	if (attachment->record_receiver) {
		return attachment->record_receiver == receiver && attachment->record_receiver_userdata == userdata && attachment->metadata_receiver == metadata_receiver ? OK : ERR_ALREADY_IN_USE;
	}
	if (attachment->opened || attachment->children) {
		return ERR_BUSY;
	}
	// The accepted arena already retains this exact original CodeHold and its
	// terminal action. No Callable copy, second code-holder or timer is made.
	attachment->record_receiver = receiver;
	attachment->record_receiver_userdata = userdata;
	attachment->metadata_receiver = metadata_receiver;
	return OK;
}

GDExtensionDeviceSessionResultV1 Registry::production_reserve(GDExtensionProductionAttachmentRefV1 ref, const GDExtensionProductionOperationV1 *operation, const GDExtensionProductionCapacityV1 *capacity, const GDExtensionProductionActionV1 *actions, uint32_t action_count, const GDExtensionProductionResourceV1 *resources, uint32_t resource_count, const GDExtensionProductionUseV1 *uses, uint32_t use_count, const GDExtensionProductionReadbackV1 *readbacks, uint32_t readback_count, GDExtensionProductionRequestRefV1 *out) {
	if (!window_aligned(operation) || !window_aligned(capacity) || !window_aligned(out) || out->registry_instance || out->handle_serial) {
		return window_result(ERR_INVALID_PARAMETER);
	}
	Lock lock(*this);
	ProductionAttachment *attachment = nullptr;
	RenderingDevice *device = nullptr;
	Error error = production_attachment_locked(ref, true, attachment, device);
	if (error != OK) {
		return window_result(error);
	}
	if (!attachment->opened || !attachment->record_receiver) {
		return window_result(ERR_UNAVAILABLE);
	}
	ProductionRequest *request = nullptr;
	error = production_reserve_metadata_locked(*attachment, *operation, *capacity, actions, action_count, resources, resource_count, uses, use_count, readbacks, readback_count, request);
	if (error == OK) {
		*out = { instance, request->serial };
	}
	return window_result(error);
}

GDExtensionDeviceSessionResultV1 Registry::production_raster_reserve(GDExtensionProductionAttachmentRefV1 ref, const GDExtensionProductionOperationV1 *operation, const GDExtensionProductionCapacityV1 *capacity, const GDExtensionProductionRasterActionV1 *action, GDExtensionProductionRequestRefV1 *out) {
	if (!window_aligned(out)) {
		return window_result(ERR_INVALID_PARAMETER);
	}
	*out = {};
	if (!window_aligned(operation) || !window_aligned(capacity) || !window_aligned(action) || !window_aligned(out) || !operation || !capacity || !action || !out || out->registry_instance || out->handle_serial || !production_dto_valid(*operation) || !production_dto_valid(*capacity) || !production_dto_valid(*action) || action->reserved || action->target_content_revision || action->action_ordinal != 0 || action->framebuffer_resource_slot != 0 || action->depth_resource_slot != 1 || action->shader_serial || action->pipeline_serial || action->framebuffer_serial || capacity->suboperations < 1 || capacity->resources < 4 || capacity->return_cells < 4 || capacity->graph_memberships < 8 || action->canonical_suboperation < operation->canonical_begin || action->canonical_suboperation >= operation->canonical_end) {
		return window_result(ERR_INVALID_PARAMETER);
	}
	Lock lock(*this);
	ProductionAttachment *attachment = nullptr;
	RenderingDevice *device = nullptr;
	Error error = production_attachment_locked(ref, true, attachment, device);
	if (error != OK) {
		return window_result(error);
	}
	if (!attachment->opened || !attachment->record_receiver) {
		return window_result(ERR_UNAVAILABLE);
	}
	// Reserve one real accepted arena request through the same metadata
	// allocator. Raster action ownership remains typed and independent; no
	// dispatch row is synthesized and no qualification ticket is consulted.
	GDExtensionProductionActionV1 no_actions[1] = {};
	GDExtensionProductionResourceV1 no_resources[1] = {};
	GDExtensionProductionUseV1 no_uses[1] = {};
	GDExtensionProductionReadbackV1 no_readbacks[1] = {};
	ProductionRequest *request = nullptr;
	error = production_reserve_metadata_rows_locked(*attachment, *operation, *capacity, { no_actions, nullptr }, 0, no_resources, 0, no_uses, 0, { no_readbacks, nullptr, operation->canonical_begin }, 0, request, 2);
	if (error != OK || !request) {
		return window_result(error);
	}
	request->raster_action = *action;
	request->raster_reserved = true;
	// A raster reservation is unfinished work, never an empty successful record.
	// Independent request-owned raster preparation must fill these exact cells;
	// no qualification resource import can prepare this action.
	request->action_count = 1;
	request->resource_count = 4;
	auto &row = request->actions[0].declaration;
	row.action_ordinal = 0;
	row.canonical_suboperation = action->canonical_suboperation;
	row.action_kind = GDEXTENSION_PRODUCTION_RASTER_FRAME_V1;
	row.list_boundary = GDEXTENSION_PRODUCTION_LIST_CLOSE_AFTER_V1;
	for (uint32_t i = 0; i < 4; ++i) {
		request->resources[i].request_serial = request->serial;
		request->resources[i].declaration.resource_kind = GDEXTENSION_PRODUCTION_RASTER_PHYSICAL_V1;
		request->resources[i].declaration.ownership = GDEXTENSION_PRODUCTION_CREATED_BY_OWNER_V1;
	}
	*out = { instance, request->serial };
	return window_result(OK);
}
GDExtensionDeviceSessionResultV1 Registry::production_raster_begin(ProductionPhysicalContextRef context, GDExtensionProductionRequestRefV1 ref, uint64_t revision) {
	Lock lock(*this);
	ProductionRequest *request = nullptr;
	RenderingDevice *rd = nullptr;
	Error error = production_physical_request_locked(context, ref, request, rd, true);
	if (error != OK) {
		return window_result(error);
	}
	if (!request->raster_reserved || request->action_count != 1 || request->resource_count != 4 || !request->frozen || !request->actions[0].prepared || request->raster_started || request->next_action || revision != request->revision || request->capture_inflight || request->effects_pending || request->source_device_lost || request->revision > UINT64_MAX - 32 || request->graph_count > request->capacity.graph_memberships || request->capacity.graph_memberships - request->graph_count < 8) {
		return window_result(ERR_INVALID_DATA);
	}
	if (!rd->_thread_safe_.try_lock()) {
		return window_result(ERR_BUSY);
	}
	if (rd->production_recording_request || rd->draw_list.active || rd->compute_list.active || rd->raytracing_list.active || rd->_recording_error() != OK || rd->draw_graph.has_driver_callbacks()) {
		rd->_thread_safe_.unlock();
		return window_result(ERR_BUSY);
	}
	for (uint32_t i = 0; i < 4; ++i) {
		const auto &slot = request->resources[i];
		if (!slot.imported || slot.declaration.ownership != GDEXTENSION_PRODUCTION_CREATED_BY_OWNER_V1 || slot.uses[0].physical != &slot.owned_physical || !slot.owned_serial || slot.owned_physical.bridge != request->attachment->serial || slot.owned_physical.child != slot.owned_serial || slot.use_count != 1 || !slot.uses[0].same_physical() || !slot.uses[0].linked() || slot.uses[0].physical->use_closed.load()) {
			rd->_thread_safe_.unlock();
			return window_result(ERR_UNAVAILABLE);
		}
	}
	const auto &fb_slot = request->resources[0];
	const auto &depth_slot = request->resources[1];
	const auto &shader_slot = request->resources[2];
	const auto &pipeline_slot = request->resources[3];
	const auto *framebuffer = rd->framebuffer_owner.get_or_null(fb_slot.primary);
	const auto *texture = rd->texture_owner.get_or_null(depth_slot.primary);
	const auto *shader = rd->shader_owner.get_or_null(shader_slot.primary);
	const auto *pipeline = rd->render_pipeline_owner.get_or_null(pipeline_slot.primary);
	if (fb_slot.backing_serial != request->raster_action.framebuffer_serial || shader_slot.backing_serial != request->raster_action.shader_serial || pipeline_slot.backing_serial != request->raster_action.pipeline_serial || !framebuffer || framebuffer->qualification_return != &fb_slot.owned_physical || framebuffer->qualification_dependency != &depth_slot.owned_physical || framebuffer->texture_ids.size() != 1 || framebuffer->texture_ids[0] != depth_slot.primary || !texture || texture->qualification_return != &depth_slot.owned_physical || texture->format != RenderingDevice::DATA_FORMAT_D32_SFLOAT || !shader || shader->qualification_return != &shader_slot.owned_physical || !pipeline || pipeline->qualification_return != &pipeline_slot.owned_physical || pipeline->qualification_dependency != &shader_slot.owned_physical) {
		rd->_thread_safe_.unlock();
		return window_result(ERR_INVALID_DATA);
	}
	// The captured begin has at most one preparation, two prefix, begin and
	// clear handles; the current checked end adds one handle. Eight prequoted
	// cells cover that entire frame before the first effect.
	++production_physical_frame->append_calls;
	++request->capture_inflight;
	production_append_effect_enter_locked(*request);
	rd->production_recording_request = request;
	const OriginalOperationIdentity identity{ request->operation.owner_request_nonce, request->attachment->library_generation, device_records[request->attachment->device].session, request->operation.record_generation, request->operation.canonical_begin, request->operation.canonical_end };
	unlock_mutex_for_call();
	const auto begun = rd->_draw_list_begin_recorded(request->resources[0].primary, RenderingDevice::DRAW_CLEAR_DEPTH, {}, 1.0f, 0, Rect2(), 0);
	relock_mutex_after_call();
	rd->production_recording_request = nullptr;
	--request->capture_inflight;
	request->draw_list_open = rd->draw_list.active;
	request->raster_started = request->draw_list_open || begun.effect != RenderingDevice::NativeAppendEffect::NoNewEffect;
	auto capture = [&](const RDG::RecordHandle &handle) {
		if (!handle.is_valid()) {
			return;
		}
		CheckedRecordAppend observed;
		observed.state = CheckedRecordAppend::State::Appended;
		observed.handle = handle;
		if (bind_checked_record_append(observed, identity) != OK || production_capture_graph_locked(*request, *rd, 0, observed) != OK) {
			request->effects_pending = true;
		}
	};
	for (uint32_t i = 0; i < begun.preparation_count; ++i) {
		capture(begun.preparation_handles[i]);
	}
	for (uint32_t i = 0; i < begun.prefix_count; ++i) {
		capture(begun.prefix_handles[i]);
	}
	capture(begun.begin_handle);
	capture(begun.clear_handle);
	if (request->raster_started && (begun.error != OK || !begun.capture_complete || begun.effect == RenderingDevice::NativeAppendEffect::Unknown || !begun.begin_handle.is_valid() || !begun.clear_handle.is_valid())) {
		request->effects_pending = true;
	}
	++request->revision;
	rd->_thread_safe_.unlock();
	return window_result(request->effects_pending ? ERR_BUSY : begun.error);
}

GDExtensionDeviceSessionResultV1 Registry::production_raster_end(ProductionPhysicalContextRef context, GDExtensionProductionRequestRefV1 ref) {
	Lock lock(*this);
	ProductionRequest *request = nullptr;
	RenderingDevice *rd = nullptr;
	Error error = production_physical_request_locked(context, ref, request, rd, false);
	if (error != OK) {
		return window_result(error);
	}
	if (!request->raster_reserved || !request->draw_list_open) {
		return window_result(ERR_INVALID_DATA);
	}
	if (!rd->_thread_safe_.try_lock()) {
		return window_result(ERR_BUSY);
	}
	error = production_raster_close_locked(*request, *rd);
	rd->_thread_safe_.unlock();
	return window_result(error);
}

Error Registry::production_raster_close_locked(ProductionRequest &request, RenderingDevice &rd) {
	if (!request.raster_reserved || !request.draw_list_open || request.capture_inflight || rd.render_thread_id != Thread::get_caller_id() || !rd.draw_list.active || rd.compute_list.active || rd.raytracing_list.active || rd.production_recording_request || request.revision > UINT64_MAX - 4 || request.graph_count >= request.capacity.graph_memberships) {
		request.effects_pending = true;
		return ERR_BUSY;
	}
	const OriginalOperationIdentity identity{ request.operation.owner_request_nonce, request.attachment->library_generation, device_records[request.attachment->device].session, request.operation.record_generation, request.operation.canonical_begin, request.operation.canonical_end };
	++request.capture_inflight;
	production_append_effect_enter_locked(request);
	rd.production_recording_request = &request;
	unlock_mutex_for_call();
	const auto ended = rd._draw_list_end_recorded();
	relock_mutex_after_call();
	rd.production_recording_request = nullptr;
	--request.capture_inflight;
	request.draw_list_open = rd.draw_list.active;
	auto capture = [&](const RDG::RecordHandle &handle) {
		if (!handle.is_valid()) {
			return;
		}
		CheckedRecordAppend observed;
		observed.state = CheckedRecordAppend::State::Appended;
		observed.handle = handle;
		if (bind_checked_record_append(observed, identity) != OK || production_capture_graph_locked(request, rd, 0, observed) != OK) {
			request.effects_pending = true;
		}
	};
	for (uint32_t i = 0; i < ended.prefix_count; ++i) {
		capture(ended.prefix_handles[i]);
	}
	capture(ended.draw_handle);
	if (ended.error != OK || ended.effect != RenderingDevice::NativeAppendEffect::Recorded || !ended.capture_complete || !ended.draw_handle.is_valid() || request.draw_list_open) {
		request.effects_pending = true;
	}
	if (!request.effects_pending) {
		request.next_action = 1;
	}
	++request.revision;
	return request.effects_pending ? ERR_BUSY : OK;
}

GDExtensionDeviceSessionResultV1 Registry::production_reserve_v2(GDExtensionProductionAttachmentRefV1 ref, const GDExtensionProductionOperationV1 *operation, const GDExtensionProductionCapacityV1 *capacity, const GDExtensionProductionActionV2 *actions, uint32_t action_count, const GDExtensionProductionResourceV1 *resources, uint32_t resource_count, const GDExtensionProductionUseV1 *uses, uint32_t use_count, const GDExtensionProductionReadbackV2 *readbacks, uint32_t readback_count, GDExtensionProductionRequestRefV1 *out) {
	if (!window_aligned(operation) || !window_aligned(capacity) || !window_aligned(out) || out->registry_instance || out->handle_serial) {
		return window_result(ERR_INVALID_PARAMETER);
	}
	Lock lock(*this);
	ProductionAttachment *attachment = nullptr;
	RenderingDevice *device = nullptr;
	Error error = production_attachment_locked(ref, true, attachment, device);
	if (error != OK) {
		return window_result(error);
	}
	if (!attachment->opened || !attachment->record_receiver) {
		return window_result(ERR_UNAVAILABLE);
	}
	ProductionRequest *request = nullptr;
	error = production_reserve_metadata_rows_locked(*attachment, *operation, *capacity, { nullptr, actions }, action_count, resources, resource_count, uses, use_count, { nullptr, readbacks, operation->canonical_begin }, readback_count, request, 2);
	if (error == OK) {
		*out = { instance, request->serial };
	}
	return window_result(error);
}

GDExtensionDeviceSessionResultV1 Registry::production_reserve_readback_sources_v1(GDExtensionProductionAttachmentRefV1 ref, const GDExtensionProductionOperationV1 *operation, const GDExtensionProductionCapacityV1 *capacity, const GDExtensionProductionActionV2 *actions, uint32_t action_count, const GDExtensionProductionResourceV1 *resources, uint32_t resource_count, const GDExtensionProductionUseV1 *uses, uint32_t use_count, const GDExtensionProductionReadbackSourceV1 *readbacks, uint32_t readback_count, GDExtensionProductionRequestRefV1 *out) {
	if (!window_aligned(operation) || !window_aligned(capacity) || !window_aligned(out) || out->registry_instance || out->handle_serial) {
		return window_result(ERR_INVALID_PARAMETER);
	}
	Lock lock(*this);
	ProductionAttachment *attachment = nullptr;
	RenderingDevice *device = nullptr;
	Error error = production_attachment_locked(ref, true, attachment, device);
	if (error != OK) {
		return window_result(error);
	}
	if (!attachment->opened || !attachment->record_receiver) {
		return window_result(ERR_UNAVAILABLE);
	}
	ProductionRequest *request = nullptr;
	error = production_reserve_metadata_rows_locked(*attachment, *operation, *capacity, { nullptr, actions }, action_count, resources, resource_count, uses, use_count, { nullptr, nullptr, operation->canonical_begin, readbacks }, readback_count, request, 2);
	if (error == OK) {
		*out = { instance, request->serial };
	}
	return window_result(error);
}

// Native attempts are monotonic request history. A later empty control cannot
// turn earlier work into a no-effect certificate. Call with Registry locked,
// immediately before the original effect-capable call, never at admission.
void Registry::production_native_effect_enter_locked(ProductionRequest &request) {
	request.native_effect_entered = true;
	if (request.control.input.kind == ProductionControlKind::RECORD && request.control.state == ProductionControlState::EXECUTING) {
		request.control.record_history.control_effect_entered = true;
	}
}

// Only original append-capable recording paths call this. Allocation, native
// preparation and disposal keep their separate native obligation history.
void Registry::production_append_effect_enter_locked(ProductionRequest &request) {
	production_native_effect_enter_locked(request);
	request.append_effect_entered = true;
	if (request.control.input.kind == ProductionControlKind::RECORD && request.control.state == ProductionControlState::EXECUTING) {
		request.control.record_history.control_append_entered = true;
	}
}

GDExtensionDeviceSessionResultV1 Registry::production_record_history(GDExtensionProductionRequestRefV1 ref, uint64_t serial, GDExtensionProductionRecordHistoryV1 *out) {
	if (!window_aligned(out)) {
		return window_result(ERR_INVALID_PARAMETER);
	}
	*out = {};
	Lock lock(*this);
	ProductionRequest *request = nullptr;
	RenderingDevice *device = nullptr;
	const Error error = production_request_locked(ref, false, request, device);
	if (error != OK) {
		return window_result(error);
	}
	const auto &cell = request->control;
	if (!serial || cell.serial != serial || cell.input.kind != ProductionControlKind::RECORD || cell.input.request_serial != request->serial || cell.input.record_generation != request->operation.record_generation) {
		return window_result(ERR_DOES_NOT_EXIST);
	}
	out->abi = production_dto_abi<GDExtensionProductionRecordHistoryV1>();
	out->request_serial = request->serial;
	out->control_serial = serial;
	out->record_generation = request->operation.record_generation;
	switch (cell.state) {
		case ProductionControlState::PENDING:
			out->state = GDEXTENSION_PRODUCTION_RECORD_HISTORY_PENDING_V1;
			break;
		case ProductionControlState::QUEUED:
			out->state = GDEXTENSION_PRODUCTION_RECORD_HISTORY_QUEUED_V1;
			break;
		case ProductionControlState::EXECUTING:
			out->state = GDEXTENSION_PRODUCTION_RECORD_HISTORY_EXECUTING_V1;
			break;
		case ProductionControlState::RETURNED:
			out->state = GDEXTENSION_PRODUCTION_RECORD_HISTORY_RETURNED_STATE_V1;
			break;
		case ProductionControlState::OWNER_CONSUMED:
			out->state = GDEXTENSION_PRODUCTION_RECORD_HISTORY_OWNER_CONSUMED_STATE_V1;
			break;
	}
	const auto &history = cell.record_history;
	const bool returned = cell.state == ProductionControlState::RETURNED || cell.state == ProductionControlState::OWNER_CONSUMED;
	if (history.schedule_attempted) {
		out->flags |= GDEXTENSION_PRODUCTION_RECORD_HISTORY_SCHEDULE_ATTEMPTED_V1;
	}
	if (history.queue_possible && !returned) {
		out->flags |= GDEXTENSION_PRODUCTION_RECORD_HISTORY_QUEUE_POSSIBLE_V1;
	}
	if (history.admitted) {
		out->flags |= GDEXTENSION_PRODUCTION_RECORD_HISTORY_ADMITTED_V1;
	}
	if (history.schedule_result_valid) {
		out->flags |= GDEXTENSION_PRODUCTION_RECORD_HISTORY_SCHEDULE_RESULT_VALID_V1;
		out->last_schedule_result = history.last_schedule_result;
	}
	if (history.control_effect_entered) {
		out->flags |= GDEXTENSION_PRODUCTION_RECORD_HISTORY_CONTROL_EFFECT_ENTERED_V1;
	}
	if (request->native_effect_entered) {
		out->flags |= GDEXTENSION_PRODUCTION_RECORD_HISTORY_REQUEST_EFFECT_ENTERED_V1;
	}
	if (history.control_append_entered) {
		out->flags |= GDEXTENSION_PRODUCTION_RECORD_HISTORY_CONTROL_APPEND_ENTERED_V1;
	}
	if (request->append_effect_entered) {
		out->flags |= GDEXTENSION_PRODUCTION_RECORD_HISTORY_REQUEST_APPEND_ENTERED_V1;
	}
	if (returned) {
		// Preparation-only effects may still require drain/release. Their native
		// latch does not imply business append, and no-append does not reset the
		// original Runtime's pre-activation AppendStarted/once transition.
		if (!history.control_append_entered && !request->append_effect_entered && !request->capture_inflight && !request->compute_list_open && !request->draw_list_open && !request->graph_count && !request->native_count) {
			out->flags |= GDEXTENSION_PRODUCTION_RECORD_HISTORY_TERMINAL_NO_APPEND_V1;
		}
		out->flags |= GDEXTENSION_PRODUCTION_RECORD_HISTORY_RETURNED_V1;
		out->record_result = cell.output.result;
		// Extra unresolved-state guards are conservative only. The affirmative
		// fact comes from the original latches and exact terminal control.
		if (!history.control_effect_entered && !request->native_effect_entered && !request->capture_inflight && !request->effects_pending && !request->source_device_lost && !request->compute_list_open && !request->draw_list_open && !request->graph_count && !request->native_count) {
			out->flags |= GDEXTENSION_PRODUCTION_RECORD_HISTORY_TERMINAL_NO_EFFECT_V1;
		}
	}
	if (cell.state == ProductionControlState::OWNER_CONSUMED) {
		out->flags |= GDEXTENSION_PRODUCTION_RECORD_HISTORY_OWNER_CONSUMED_V1;
	}
	return window_result(OK);
}

Error Registry::production_record_schedule(GDExtensionProductionRequestRefV1 ref, uint64_t *out) {
	if (is_production_metadata_entry()) {
		return ERR_UNAUTHORIZED; // Even an old PENDING record cannot republish new work here.
	}
	if (!window_aligned(out)) {
		return ERR_INVALID_PARAMETER;
	}
	uint64_t serial = 0;
	{
		Lock lock(*this);
		ProductionRequest *request = nullptr;
		RenderingDevice *device = nullptr;
		Error error = production_request_locked(ref, false, request, device);
		if (error != OK) {
			return error;
		}
		if (request->native_prepared_unread || (request->native_batch_enabled && (request->native_batch_pending_ack || request->segment.segment != request->acknowledged_segment))) {
			return ERR_BUSY;
		}
		auto &cell = request->control;
		if (cell.state != ProductionControlState::OWNER_CONSUMED) {
			if (cell.input.kind != ProductionControlKind::RECORD) {
				return ERR_BUSY;
			}
			serial = cell.serial;
		} else {
			ProductionRequest *admitted = nullptr;
			error = production_request_locked(ref, true, admitted, device, request->native_prepared_executor && request->native_static_sealed);
			if (error != OK) {
				return error;
			}
			if (!request->attachment->opened || !request->attachment->record_receiver || !request->next_control_serial) {
				return ERR_UNAVAILABLE;
			}
			error = request->native_prepared_executor && request->native_static_sealed ? OK : production_freeze_locked(*request);
			if (error != OK) {
				return error;
			}
			request->release_ready = {};
			cell = {};
			cell.serial = request->next_control_serial;
			request->next_control_serial = cell.serial == UINT64_MAX ? 0 : cell.serial + 1;
			cell.input.request_serial = request->serial;
			cell.input.record_generation = request->operation.record_generation;
			cell.input.kind = ProductionControlKind::RECORD;
			if (request->native_static_sealed) {
				cell.input.budget = request->native_stage_budget;
			}
			cell.input.resource_slot = UINT32_MAX;
			cell.state = ProductionControlState::PENDING;
			serial = cell.serial;
		}
		*out = serial;
	}
	// Even an owner who is the RT publishes through the original FIFO.
	return production_control_schedule(ref, serial);
}

Error Registry::production_output_cancel_schedule(GDExtensionProductionRequestRefV1 ref, const GDExtensionProductionServiceBudgetV1 *budget, uint64_t *out) {
	if (is_production_metadata_entry() || !window_aligned(out) || !window_aligned(budget) || !production_dto_valid(*budget) || budget->reserved) {
		return ERR_INVALID_PARAMETER;
	}
	uint64_t serial = 0;
	{
		Lock lock(*this);
		ProductionRequest *request = nullptr;
		RenderingDevice *device = nullptr;
		Error error = production_request_locked(ref, false, request, device);
		if (error != OK) {
			return error;
		}
		auto &cell = request->control;
		if (cell.state != ProductionControlState::OWNER_CONSUMED) {
			if (cell.input.kind != ProductionControlKind::RECORD || !cell.input.output_cancel) {
				return ERR_BUSY;
			}
			serial = cell.serial; // Retry this accepted cell, never replace it.
		} else {
			if (request->cancelled || request->release_started || request->capture_inflight || request->continuation_inflight ||
					request->native_prepared_unread || request->native_batch_pending_ack ||
					request->segment.segment != request->acknowledged_segment) {
				return ERR_BUSY;
			}
			if (!request->attachment->opened || !request->attachment->record_receiver || !request->next_control_serial || !device) {
				return ERR_UNAVAILABLE;
			}
			// The original slot root is the sole cleanup authority. Do not open a
			// camera/source frame, freeze a new plan or admit another request.
			const uint32_t index = request->output_owner_head;
			if (index >= request->capacity.resource_uses) {
				return ERR_DOES_NOT_EXIST;
			}
			const auto &row = request->uses[index];
			if (row.output_owner_kind != ProductionOutputOwnerKind::SLOT || row.output_next != UINT32_MAX ||
					!row.output_consumer || !production_output_pin_matches_locked(*row.output_consumer, ref, *device)) {
				return ERR_UNAUTHORIZED;
			}
			if (!budget->controls || !budget->passes || !budget->receipts || !budget->deadline_micros || OS::get_singleton()->get_ticks_usec() >= budget->deadline_micros) {
				return ERR_BUSY;
			}
			request->release_ready = {};
			cell = {};
			cell.serial = request->next_control_serial;
			request->next_control_serial = cell.serial == UINT64_MAX ? 0 : cell.serial + 1;
			cell.input.request_serial = request->serial;
			cell.input.record_generation = request->operation.record_generation;
			cell.input.kind = ProductionControlKind::RECORD;
			cell.input.output_cancel = true;
			cell.input.budget = *budget;
			cell.input.resource_slot = UINT32_MAX;
			cell.state = ProductionControlState::PENDING;
			serial = cell.serial;
		}
		*out = serial;
	}
	return production_control_schedule(ref, serial);
}

GDExtensionDeviceSessionResultV1 Registry::production_record_consume_v2(GDExtensionProductionRequestRefV1 ref, uint64_t serial, GDExtensionProductionRecordReportV2 *out, uint32_t expected_contract) {
	const Error contract = production_contract_check(ref, expected_contract);
	if (contract != OK) {
		return { int32_t(contract), 0, 0, 0 };
	}
	if (!window_aligned(out)) {
		return window_result(ERR_INVALID_PARAMETER);
	}
	*out = {};
	{
		Lock lock(*this);
		ProductionRequest *request = nullptr;
		RenderingDevice *device = nullptr;
		Error error = production_request_locked(ref, false, request, device);
		if (error != OK) {
			return window_result(error);
		}
		if (!serial || request->control.serial != serial || request->control.input.kind != ProductionControlKind::RECORD) {
			return window_result(ERR_DOES_NOT_EXIST);
		}
		if (request->native_static_sealed && !request->control.input.output_cancel &&
				(request->native_stage_controls_used >= request->native_stage_budget.controls || request->native_stage_passes_used >= request->native_stage_budget.passes ||
						request->native_stage_receipts_used >= request->native_stage_budget.receipts || !request->native_stage_budget.deadline_micros ||
						(!production_native_stage_budget_is_latched_locked(*request) && OS::get_singleton()->get_ticks_usec() >= request->native_stage_budget.deadline_micros))) {
			production_native_record_reject_wait_locked(*request);
		}
	}
	ProductionControlOutput returned = {};
	const Error error = production_control_consume(ref, serial, &returned);
	if (error != OK) {
		return window_result(error);
	}
	out->abi = production_dto_abi<GDExtensionProductionRecordReportV2>();
	out->request_serial = returned.request_serial;
	out->control_serial = returned.control_serial;
	out->result = returned.result;
	out->report = returned.report;
	out->append = returned.append;
	out->segment = returned.segment;
	static_assert(uint32_t(ProductionRecordPause::NONE) == GDEXTENSION_PRODUCTION_RECORD_PAUSE_NONE_V1);
	static_assert(uint32_t(ProductionRecordPause::SCOPE_RETURN) == GDEXTENSION_PRODUCTION_RECORD_PAUSE_SCOPE_RETURN_V1);
	static_assert(uint32_t(ProductionRecordPause::APPEND_LIMIT) == GDEXTENSION_PRODUCTION_RECORD_PAUSE_APPEND_LIMIT_V1);
	static_assert(uint32_t(ProductionRecordPause::UPLOAD_PREFIX) == GDEXTENSION_PRODUCTION_RECORD_PAUSE_UPLOAD_PREFIX_V1);
	out->pause = uint32_t(returned.record_pause);
	out->flags = (returned.append.abi.abi_version != 0 ? uint32_t(GDEXTENSION_PRODUCTION_RECORD_HAS_APPEND_V1) : 0u) | (returned.segment.segment != 0 ? uint32_t(GDEXTENSION_PRODUCTION_RECORD_HAS_SEGMENT_V1) : 0u) | (returned.report.abi.abi_version != 0 ? uint32_t(GDEXTENSION_PRODUCTION_RECORD_HAS_REPORT_V1) : 0u);
	return window_result(OK);
}

GDExtensionDeviceSessionResultV1 Registry::production_record_consume_v3(GDExtensionProductionRequestRefV1 ref, uint64_t serial, GDExtensionProductionRecordReportV3 *out) {
	const Error contract = production_contract_check(ref, 2);
	if (contract != OK) {
		return window_result(contract);
	}
	if (!window_aligned(out)) {
		return window_result(ERR_INVALID_PARAMETER);
	}
	*out = {};
	GDExtensionProductionServiceBudgetV1 offered{}, remaining{};
	ProductionServiceUsage usage{};
	{
		Lock lock(*this);
		ProductionRequest *request = nullptr;
		RenderingDevice *device = nullptr;
		const Error resolved = production_request_locked(ref, false, request, device);
		if (resolved != OK) {
			return window_result(resolved);
		}
		if (!serial || request->control.serial != serial || request->control.input.kind != ProductionControlKind::RECORD) {
			return window_result(ERR_DOES_NOT_EXIST);
		}
		// Same expiration path as V2, before copying exact original RETURNED usage.
		if (request->native_static_sealed && !request->control.input.output_cancel &&
				(request->native_stage_controls_used >= request->native_stage_budget.controls || request->native_stage_passes_used >= request->native_stage_budget.passes ||
						request->native_stage_receipts_used >= request->native_stage_budget.receipts || !request->native_stage_budget.deadline_micros ||
						(!production_native_stage_budget_is_latched_locked(*request) && OS::get_singleton()->get_ticks_usec() >= request->native_stage_budget.deadline_micros))) {
			production_native_record_reject_wait_locked(*request);
		}
		if (request->control.state != ProductionControlState::RETURNED) {
			return window_result(ERR_BUSY);
		}
		usage = request->control.output.service_usage;
		// Native offered/remaining consistently describe the ONE original stage
		// slice. Per-control input may be a different turn quote; it is not the
		// authority from which cumulative stage usage is subtracted.
		offered = request->native_static_sealed && !request->control.input.output_cancel ? request->native_stage_budget : request->control.input.budget;
		remaining = offered;
		const auto controls = request->native_static_sealed && !request->control.input.output_cancel ? request->native_stage_controls_used : usage.controls;
		const auto passes = request->native_static_sealed && !request->control.input.output_cancel ? request->native_stage_passes_used : usage.passes;
		const auto receipts = request->native_static_sealed && !request->control.input.output_cancel ? request->native_stage_receipts_used : usage.receipts;
		if (controls > offered.controls || passes > offered.passes || receipts > offered.receipts ||
				usage.controls > controls || usage.passes > passes || usage.receipts > receipts) {
			return window_result(ERR_INVALID_DATA);
		}
		remaining.controls -= controls;
		remaining.passes -= passes;
		remaining.receipts -= receipts;
	}
	GDExtensionProductionRecordReportV2 report{};
	const auto consumed = production_record_consume_v2(ref, serial, &report);
	if (consumed.native_error != OK) {
		return consumed;
	}
	out->abi = { 3, sizeof(*out), 0 };
	out->record = report;
	out->offered = offered;
	out->remaining = remaining;
	out->controls_used = usage.controls;
	out->receipts_used = usage.receipts;
	out->passes_used = usage.passes;
	return window_result(OK);
}

Error Registry::production_record_receive_locked(ProductionRequest &request, RenderingDevice &device, const ProductionCameraInvocationBorrow *p_native_invocation) {
	auto &attachment = *request.attachment;
	auto &record = records[attachment.library];
	const bool cleanup = request.control.input.output_cancel;
	if (request.native_prepared_executor && !cleanup) {
		if (!p_native_invocation || p_native_invocation->get_scope().get_device() != &device || request.next_action >= request.action_count) {
			return ERR_UNAVAILABLE;
		}
		bool anchored = false;
		for (uint32_t i = 0; i < request.action_count; ++i) {
			const auto &source = request.actions[i];
			const bool pending = request.native_static_sealed && !request.frozen && source.output_camera_pending && request.native_staged_anchor == i;
			const auto &capture = pending ? p_native_invocation->get_scope().get_capture() : source.preinput_camera_source;
			if (source.declaration.action_kind == GDEXTENSION_PRODUCTION_NATIVE_OUTPUT_V1 && source.output_source_prepared && !source.preinput_camera_returned &&
					p_native_invocation->get_scope().is_recordable(&source.camera_ready_subscriber, capture)) {
				anchored = true;
				break;
			}
		}
		if (!anchored) {
			return ERR_UNAUTHORIZED;
		}
	}
	if (is_production_metadata_entry() || !attachment.opened || ((!request.native_prepared_executor || cleanup) && !attachment.record_receiver) || !attachment.holder || attachment.holder->pending || !record.attached || record.guard_enrollment != GuardEnrollment::QUALIFIED || attachment.closing || request.cancelled || request.release_started || !device_records[attachment.device].live || device.production_finalization_started.load(std::memory_order_acquire) || device.render_thread_id != Thread::get_caller_id()) {
		return ERR_BUSY;
	}
	if (!cleanup && attachment.scene_registration && (attachment.scene_closed || (!request.native_prepared_executor && !attachment.scene_occurrence))) {
		return ERR_UNAVAILABLE;
	}
	if (record.private_refs >= private_limit || record.active_callbacks >= UINT32_MAX - record.cleanup_reservations || frame_serials.exhausted) {
		return ERR_PARAMETER_RANGE_ERROR;
	}
	const bool gate_recording_error = !cleanup && request.frozen && request.next_action < request.action_count && request.output_owner_head == UINT32_MAX;
	if (device.draw_list.active || device.raytracing_list.active || device.compute_list.active != request.compute_list_open || device.draw_graph.has_driver_callbacks() || (gate_recording_error && device._recording_error() != OK)) {
		return ERR_BUSY;
	}
	const auto receiver = attachment.record_receiver;
	void *userdata = attachment.record_receiver_userdata;
	const auto operation = request.operation;
	const uint64_t serial = request.serial, control = request.control.serial;
	const bool allow_aux_pre_append = !cleanup && request.frozen && !request.cancelled;
	++record.private_refs;
	RecordRef reference(this, attachment.library);
	unlock_mutex_for_call();
	Error error = OK;
	{
		// Original normal-entry protection surrounds the Core body or legacy invocation;
		// arena/CodeHold stay retained by this same executing fixed control cell.
		CallbackScope protected_entry(reference);
		error = protected_entry.get_error();
		if (error == OK) {
			ProductionPhysicalFrame frame;
			frame.previous = production_physical_frame;
			frame.registry = this;
			frame.request = &request;
			frame.device = &device;
			frame.native_invocation = p_native_invocation;
			frame.protected_entry = RegistrationContext::current;
			frame.serial = RegistrationContext::current->frame_id;
			frame.control = control;
			production_physical_frame = &frame;
			struct AuxPreAppendScope {
				RenderingDevice &rd;
				bool previous = false;
				AuxPreAppendScope(RenderingDevice &p_rd, bool p_enable) :
						rd(p_rd), previous(p_rd.production_output_fast_refresh.aux_pre_append_active) {
					if (p_enable) {
						rd.production_output_fast_refresh.aux_pre_append_active = true;
					}
				}
				~AuxPreAppendScope() {
					rd.production_output_fast_refresh.aux_pre_append_active = previous;
				}
			};
			if (cleanup) {
				receiver(userdata, { instance, frame.serial }, { instance, serial }, &operation);
			} else if (request.native_prepared_executor) {
				frame.scene_occurrence = attachment.scene_occurrence;
				error = production_prepared_record_body(request, device, { instance, frame.serial }, *p_native_invocation);
			} else if (attachment.scene_registration) {
				AuxPreAppendScope aux_scope(device, allow_aux_pre_append);
				frame.scene_occurrence = attachment.scene_occurrence;
				GDExtensionNativeScenePhaseV1 scene_phase{};
				scene_phase.abi = { 1, sizeof(scene_phase), 0 };
				scene_phase.device_capability = attachment.scene_config.device_capability;
				scene_phase.phase_token = scene_phase_opaque(instance, attachment.scene_registration, frame.scene_occurrence, frame.serial);
				scene_phase.physical_context = scene_phase_opaque(instance, frame.serial, serial, control);
				scene_phase.occurrence = frame.scene_occurrence;
				scene_phase.expiry_serial = frame.serial;
				error = scene_phase_call_relay(attachment.scene_relay, scene_phase, { instance, serial }, operation);
			} else {
				AuxPreAppendScope aux_scope(device, allow_aux_pre_append);
				receiver(userdata, { instance, frame.serial }, { instance, serial }, &operation);
			}
			// Actual protected frame return is a physical cutoff, not a caller
			// list split or cancellation. Keep entry/CodeHold live through closure.
			relock_mutex_after_call();
			bool deferred_close_lock = false;
			if (request.compute_list_open || request.draw_list_open) {
				if (!device._thread_safe_.try_lock()) {
					// No close was attempted; the known open list can retry through
					// cancellation. Preserve any independently returned relay error.
					deferred_close_lock = error == OK;
					if (deferred_close_lock) {
						error = ERR_BUSY;
					}
				} else {
					error = production_close_lists_locked(request, device);
					device._thread_safe_.unlock();
				}
			}
			if (error == OK && request.graph_count != request.segment_graph_begin && (request.segment.segment == request.acknowledged_segment || production_native_batch_frame_locked(request))) {
				error = production_close_segment_locked(request, request.control.output.segment, true);
			} else if (!cleanup) {
				// Cancel starts with the original segment already acknowledged.
				request.control.output.segment = request.segment;
			}
			if (!deferred_close_lock && (error != OK || (request.compute_list_open || request.draw_list_open) || device.compute_list.active || device.draw_list.active)) {
				request.effects_pending = true;
				if (error == OK) {
					error = ERR_BUSY;
				}
			}
			if (error == OK && !request.effects_pending && request.next_action < request.action_count) {
				const uint32_t append_limit = production_frame_append_limit(request.attachment->scene_registration, request.attachment->scene_config.max_operations, request.attachment->quote.capacity.suboperations);
				request.control.output.record_pause = request.control.output.append.state == GDEXTENSION_PRODUCTION_KNOWN_PREFIX_V1 ? ProductionRecordPause::UPLOAD_PREFIX : frame.append_calls >= append_limit ? ProductionRecordPause::APPEND_LIMIT
																																																				: ProductionRecordPause::SCOPE_RETURN;
			}
			const bool profile_progress = frame.profile_frame >= 0 && request.graph_count > frame.profile_graph_begin;
			unlock_mutex_for_call();
			if (profile_progress && frame.profile_frame == device.frame && uint32_t(device.frame) < device.frames.size() &&
					frame.profile_epoch == device.frames[device.frame].qualification_epoch &&
					device._recording_error() == OK && !device.compute_list.active && !device.draw_list.active &&
					!device.raytracing_list.active &&
					device.frames[device.frame].timestamp_count < device.max_timestamp_query_elements) {
				device._insert_recorded_timestamp("ange_vfx_sim_e_" + itos(frame.profile_id));
			}
			if (frame.scene_occurrence) {
				relock_mutex_after_call();
				for (uint32_t i = 0; i < request.action_count; ++i) {
					auto &attempt = request.actions[i].scene_attempt;
					if (!attempt.consumed) {
						attempt.occurrence = attempt.physical_frame = 0;
					}
				}
				unlock_mutex_for_call();
			}
			production_physical_frame = frame.previous; // This physical context expires here.
		}
	}
	// The temporary original RecordRef is returned without holding Registry's
	// nonrecursive lock; the accepted request remains live through EXECUTING.
	reference.reset();
	relock_mutex_after_call();
	CRASH_COND(request.serial != serial || request.control.serial != control || request.control.state != ProductionControlState::EXECUTING);
	return error;
}

Error Registry::scene_phase_encode_relay(NormalRelayToken token, GDExtensionNormalRelayRefV1 &out) {
	Lock lock(*this);
	const auto *relay = find_normal_relay_locked(token);
	if (!relay || relay->cancelled || relay->releasing || relay->release_requested) {
		return ERR_UNAVAILABLE;
	}
	const CleanupAction *cleanup = nullptr;
	const RecordRef *owner = nullptr;
	if (!scene_phase_callable_metadata(relay->callback, token, cleanup, owner) || !scene_phase_holder_matches_locked(*cleanup, *owner, token, false)) {
		return ERR_UNAUTHORIZED;
	}
	out.token = scene_phase_opaque(instance, relay->serial, SCENE_RELAY_KIND, relay->generation);
	return OK;
}

Error Registry::scene_phase_capability(GDExtensionProductionAttachmentRefV1 ref, GDExtensionSceneOpaque32V1 &out) {
	Lock lock(*this);
	ProductionAttachment *attachment = nullptr;
	RenderingDevice *device = nullptr;
	const Error error = production_attachment_locked(ref, true, attachment, device);
	if (error != OK) {
		return error;
	}
	out = scene_phase_opaque(instance, device_records[attachment->device].session, attachment->epoch, attachment->library_generation);
	return OK;
}

Error Registry::scene_phase_register(GDExtensionNormalRelayRefV1 relay_ref, GDExtensionProductionAttachmentRefV1 ref, const GDExtensionScenePhaseSinkConfigV1 &config, GDExtensionScenePhaseRegistrationRefV1 &out) {
	const GDExtensionScenePhaseRegistrationRefV1 empty{};
	if (!scene_phase_config_valid(config) || memcmp(&out, &empty, sizeof(out))) {
		return ERR_INVALID_PARAMETER;
	}
	Lock lock(*this);
	ProductionAttachment *attachment = nullptr;
	RenderingDevice *device = nullptr;
	Error error = production_attachment_locked(ref, true, attachment, device);
	if (error != OK) {
		return error;
	}
	const NormalRelayToken relay_token{ scene_phase_word(relay_ref.token, 0), scene_phase_word(relay_ref.token, 1) };
	auto *relay = find_normal_relay_locked(relay_token);
	const CleanupAction *cleanup = nullptr;
	const RecordRef *owner = nullptr;
	if (!relay || scene_phase_word(relay_ref.token, 2) != SCENE_RELAY_KIND || scene_phase_word(relay_ref.token, 3) != relay->generation || relay->record != attachment->library || relay->generation != attachment->library_generation || relay->cancelled || relay->releasing || relay->release_requested || relay->callback.is_null() || !scene_phase_callable_metadata(relay->callback, relay_token, cleanup, owner) || !scene_phase_holder_matches_locked(*cleanup, *owner, relay_token, false)) {
		return ERR_UNAUTHORIZED;
	}
	// Opaque bytes are compared with this original device owner, never accepted
	// as proof by themselves. Exact encoding is exposed by the registration view.
	const auto expected = scene_phase_opaque(instance, device_records[attachment->device].session, attachment->epoch, attachment->library_generation);
	if (memcmp(&config.device_capability, &expected, sizeof(expected))) {
		return ERR_INVALID_DATA;
	}
	if (const LocalVector<uint32_t> *active_att = production_active_attachment_slots(*this)) {
		for (uint32_t a_slot : *active_att) {
			ProductionAttachment *existing = production_attachments[a_slot];
			if (!existing || !existing->scene_registration || existing->scene_relay.serial != relay_token.serial || existing->held_device != device || existing->scene_config.phase != config.phase) {
				continue;
			}
			if (existing->scene_closed || memcmp(&existing->scene_config, &config, sizeof(config))) {
				return ERR_ALREADY_IN_USE;
			}
			out.token = scene_phase_opaque(instance, existing->scene_registration, SCENE_REGISTRATION_KIND, existing->library_generation);
			return OK; // Exact same relay/device/phase never installs another sink.
		}
	}
	if (attachment->scene_registration) {
		if (attachment->scene_closed || attachment->scene_relay.serial != relay_token.serial || memcmp(&attachment->scene_config, &config, sizeof(config))) {
			return ERR_ALREADY_IN_USE;
		}
		out.token = scene_phase_opaque(instance, attachment->scene_registration, SCENE_REGISTRATION_KIND, attachment->library_generation);
		return OK;
	}
	uint64_t serial = 0;
	if (!serials.take(serial)) {
		return ERR_PARAMETER_RANGE_ERROR;
	}
	attachment->scene_relay = relay_token;
	attachment->scene_config = config;
	attachment->scene_registration = serial;
	if (config.phase == SCENE_PHASE_LATE_TRANSPARENT_DEPTH) {
		late_depth_sinks_registered.fetch_add(1u, std::memory_order_release);
	}
	out.token = scene_phase_opaque(instance, serial, SCENE_REGISTRATION_KIND, attachment->library_generation);
	return OK;
}

static_assert(std::is_trivially_destructible_v<SceneConnectionRow>);
static_assert(std::is_trivially_copyable_v<SceneConnectionRow>);

void Registry::scene_owner_close_locked(ProductionAttachment &a) {
	const bool was_closed = a.scene_closed;
	a.scene_closed = true;
	if (!was_closed && a.scene_registration && a.scene_config.phase == SCENE_PHASE_LATE_TRANSPARENT_DEPTH) {
		uint32_t cur = late_depth_sinks_registered.load(std::memory_order_relaxed);
		while (cur > 0 && !late_depth_sinks_registered.compare_exchange_weak(cur, cur - 1u, std::memory_order_acq_rel, std::memory_order_relaxed)) {
		}
	}
	for (uint32_t i = 0; i < a.scene_connection_capacity; ++i) {
		a.scene_connections[i].released = true;
	}
}

Error Registry::scene_owner_initialize(GDExtensionProductionAttachmentRefV1 ref, uint32_t capacity) {
	if (!RenderingServer::get_singleton()->is_on_render_thread()) {
		return ERR_UNAVAILABLE;
	}
	Lock lock(*this);
	ProductionAttachment *a = nullptr;
	RenderingDevice *rd = nullptr;
	Error error = production_attachment_locked(ref, true, a, rd);
	if (error != OK) {
		return error;
	}
	if (!rd || rd->render_thread_id != Thread::get_caller_id()) {
		return ERR_UNAVAILABLE;
	}
	if (a->closing || a->scene_closed || a->scene_owner_initialized || a->request_reserved_once) {
		return ERR_ALREADY_IN_USE;
	}
	if (!capacity) {
		return ERR_INVALID_PARAMETER;
	}
	const uintptr_t address = uintptr_t(a->payload);
	const uint64_t padding = (alignof(SceneConnectionRow) - address % alignof(SceneConnectionRow)) % alignof(SceneConnectionRow);
	if (uint64_t(capacity) > (UINT64_MAX - padding) / sizeof(SceneConnectionRow)) {
		return ERR_PARAMETER_RANGE_ERROR;
	}
	const uint64_t bytes = padding + uint64_t(capacity) * sizeof(SceneConnectionRow);
	if (bytes > a->quote.capacity.retained_payload_bytes) {
		return ERR_OUT_OF_MEMORY;
	}
	auto *rows = reinterpret_cast<SceneConnectionRow *>(a->payload + padding);
	for (uint32_t i = 0; i < capacity; ++i) {
		new (&rows[i]) SceneConnectionRow{};
	}
	a->scene_connections = rows;
	a->scene_connection_capacity = capacity;
	a->scene_prefix_bytes = bytes;
	a->scene_owner_initialized = true;
	return OK;
}

Error Registry::scene_connect_current(RID receiver_rid, const RendererRD::SceneConnectConfig &config, GDExtensionSceneOpaque32V1 &out, uint64_t &epoch, StringName &detail) {
	out = {};
	epoch = 0;
	detail = "WaitingPhase";
	if (!RenderingServer::get_singleton()->is_on_render_thread()) {
		return ERR_UNAVAILABLE;
	}
	auto *rd = RenderingDevice::get_singleton();
	if (!rd || rd->render_thread_id != Thread::get_caller_id()) {
		return ERR_UNAVAILABLE;
	}
	auto *registry = rd->production_entity_registry.load(std::memory_order_acquire);
	detail = "WrongOwner";
	if (!registry) {
		return ERR_INVALID_DATA;
	}
	GDExtensionProductionAttachmentRefV1 attachment{};
	{
		Lock lock(*registry);
		auto *scene = RendererSceneCull::singleton;
		auto *storage = RendererRD::ParticlesStorage::get_singleton();
		if (!scene || !storage) {
			detail = "UnsupportedBackend";
			return ERR_UNAVAILABLE;
		}
		const auto *receiver = scene->instance_owner.get_or_null(receiver_rid);
		if (!receiver || receiver->base_type != RSE::INSTANCE_PARTICLES) {
			detail = "BadRidFamily";
			return ERR_INVALID_PARAMETER;
		}
		const auto *particles = storage->particles_owner.get_or_null(receiver->base);
		if (!particles || !particles->external) {
			detail = "WrongBase";
			return ERR_INVALID_PARAMETER;
		}
		const auto &owner = *particles->external;
		if (owner.generation_registry != registry) {
			detail = "WrongOwner";
			return ERR_INVALID_DATA;
		}
		if (owner.device != rd) {
			detail = "WrongDevice";
			return ERR_INVALID_DATA;
		}
		ProductionRequest *original = nullptr;
		RenderingDevice *original_device = nullptr;
		const Error error = registry->production_request_locked(owner.generation_request, false, original, original_device, false, &detail);
		if (error != OK) {
			return error;
		}
		if (original_device != rd) {
			detail = "WrongDevice";
			return ERR_INVALID_DATA;
		}
		attachment = { registry->instance, original->attachment->serial };
	}
	// Only this stable original ref crosses the lock boundary. The issuer
	// re-resolves receiver, B4 root, device, paid attachment and admission.
	return registry->scene_connection_connect(attachment, receiver_rid, config, out, epoch, &detail);
}

Error Registry::scene_connection_connect(GDExtensionProductionAttachmentRefV1 ref, RID receiver_rid, const RendererRD::SceneConnectConfig &config, GDExtensionSceneOpaque32V1 &out, uint64_t &epoch, StringName *detail) {
	if (detail) {
		*detail = StringName();
	}
	auto fail = [&](Error error, const char *cause) {
		if (detail) {
			*detail = StringName(cause);
		}
		return error;
	};
	out = {};
	epoch = 0;
	if (!RenderingServer::get_singleton()->is_on_render_thread()) {
		return fail(ERR_UNAVAILABLE, "WaitingPhase");
	}
	Lock lock(*this);
	ProductionAttachment *a = nullptr;
	RenderingDevice *rd = nullptr;
	Error error = production_attachment_locked(ref, true, a, rd, detail);
	if (error != OK) {
		return error;
	}
	if (!rd || rd->render_thread_id != Thread::get_caller_id()) {
		return fail(ERR_UNAVAILABLE, "WaitingPhase");
	}
	if (!a->scene_owner_initialized || a->closing || a->scene_closed) {
		return fail(ERR_UNAVAILABLE, "Revoked");
	}
	// Typed native callers must obey the same closed limits as wire parsing.
	if ((config.kind != RendererRD::SceneConnectConfig::SPHERE && config.kind != RendererRD::SceneConnectConfig::HEIGHT) ||
			config.max_sources < 1 || config.max_sources > (config.kind == RendererRD::SceneConnectConfig::SPHERE ? 1024u : 1u)) {
		return fail(ERR_INVALID_PARAMETER, "BadField");
	}
	if (config.kind == RendererRD::SceneConnectConfig::SPHERE ? config.max_resolution != 0 : (config.max_resolution != 256 && config.max_resolution != 512 && config.max_resolution != 1024 && config.max_resolution != 2048 && config.max_resolution != 4096 && config.max_resolution != 8192)) {
		return fail(ERR_INVALID_PARAMETER, "BadField");
	}
	auto *scene = RendererSceneCull::singleton;
	auto *storage = RendererRD::ParticlesStorage::get_singleton();
	if (!scene || !storage) {
		return fail(ERR_UNAVAILABLE, "UnsupportedBackend");
	}
	const auto *receiver = scene->instance_owner.get_or_null(receiver_rid);
	if (!receiver || receiver->base_type != RSE::INSTANCE_PARTICLES) {
		return fail(ERR_INVALID_PARAMETER, "BadRidFamily");
	}
	if (!receiver->scenario) {
		return fail(ERR_INVALID_PARAMETER, "NoScenario");
	}
	if (!receiver->visible) {
		return fail(ERR_INVALID_PARAMETER, "Revoked");
	}
	const auto *particles = storage->particles_owner.get_or_null(receiver->base);
	if (!particles || !particles->external) {
		return fail(ERR_INVALID_PARAMETER, "WrongBase");
	}
	const auto &owner = *particles->external;
	if (owner.generation != config.external_generation) {
		return fail(ERR_INVALID_DATA, "StaleGeneration");
	}
	if (owner.device != rd) {
		return fail(ERR_INVALID_DATA, "WrongDevice");
	}
	if (owner.generation_registry != this) {
		return fail(ERR_INVALID_DATA, "WrongOwner");
	}
	ProductionRequest *original = nullptr;
	RenderingDevice *original_device = nullptr;
	error = production_request_locked(owner.generation_request, false, original, original_device, false, detail);
	if (error != OK) {
		return error;
	}
	if (original->attachment != a) {
		return fail(ERR_UNAUTHORIZED, "WrongOwner");
	}
	if (original_device != rd) {
		return fail(ERR_UNAUTHORIZED, "WrongDevice");
	}
	if (!owner.admits_work()) {
		return fail(ERR_UNAUTHORIZED, "Revoked");
	}
	if (!owner.generation_root_matches(owner.generation_pin) || !production_output_pin_matches_locked(owner.generation_pin, owner.generation_request, *rd)) {
		return fail(ERR_UNAUTHORIZED, "WrongOwner");
	}
	// A live generation may connect during its original executing Scene callback.
	// Authenticate new work through the existing root lifecycle gate.
	error = production_output_pin_new_work_matches_locked(owner.generation_pin, *rd, detail);
	if (error != OK) {
		return error;
	}
	if (!owner.config.query_enabled || !owner.config.query_bounds.is_finite() || !owner.config.query_bounds.get_end().is_finite() || !owner.config.query_bounds.has_volume()) {
		return fail(ERR_INVALID_DATA, "BadField");
	}
	const uint8_t *device_tag = owner.config_tags_inline ? owner.frozen_config_tags[1] : owner.config.device_tag.ptr();
	if ((!owner.config_tags_inline && owner.config.device_tag.size() != 32) || config.device_tag.size() != 32 || memcmp(device_tag, config.device_tag.ptr(), 32)) {
		return fail(ERR_INVALID_DATA, "WrongDevice");
	}
	// owner_tag is opaque data supplied at the trusted G admission boundary.
	// This entry cannot authenticate the absent G binding association itself.
	if (config.owner_tag.size() != 32) {
		return fail(ERR_INVALID_PARAMETER, "BadField");
	}
	SceneConnectionRow *row = nullptr;
	for (uint32_t i = 0; i < a->scene_connection_capacity; ++i) {
		if (!a->scene_connections[i].serial || a->scene_connections[i].released) {
			row = &a->scene_connections[i];
			break;
		}
	}
	if (!row) {
		return fail(ERR_OUT_OF_MEMORY, "ByteBudget");
	}
	uint64_t serial = 0;
	if (!serials.take(serial)) {
		return fail(ERR_PARAMETER_RANGE_ERROR, "Arithmetic");
	}
	*row = {};
	row->serial = serial;
	row->receiver = receiver_rid.get_id();
	row->base = receiver->base.get_id();
	row->generation = owner.generation;
	row->kind = config.kind;
	row->max_sources = config.max_sources;
	row->max_resolution = config.max_resolution;
	memcpy(row->owner_tag, config.owner_tag.ptr(), 32);
	memcpy(row->device_tag, device_tag, 32);
	out = scene_phase_opaque(instance, serial, SCENE_CONNECTION_KIND, a->epoch);
	epoch = serial;
	return OK;
}

Error Registry::scene_connection_commit_query(GDExtensionProductionAttachmentRefV1 ref, const GDExtensionSceneOpaque32V1 &token,
		const Transform3D &transform, const AABB &local_envelope, const AABB &world_query, uint64_t revision, SceneConnectionQueryObservation &out) {
	if (!RenderingServer::get_singleton()->is_on_render_thread()) {
		return ERR_UNAVAILABLE;
	}
	Lock lock(*this, Lock::BLOCK_OR_BORROW);
	ProductionAttachment *a = nullptr;
	RenderingDevice *rd = nullptr;
	Error error = production_attachment_locked(ref, true, a, rd);
	if (error != OK) {
		return error;
	}
	if (!rd || rd->render_thread_id != Thread::get_caller_id() || !a->scene_owner_initialized || a->closing || a->scene_closed) {
		return ERR_UNAVAILABLE;
	}
	if (scene_phase_word(token, 0) != instance || scene_phase_word(token, 2) != SCENE_CONNECTION_KIND ||
			scene_phase_word(token, 3) != a->epoch || !scene_phase_word(token, 1)) {
		return ERR_INVALID_DATA;
	}
	const SceneConnectionRow *connection = nullptr;
	for (uint32_t i = 0; i < a->scene_connection_capacity; ++i) {
		if (a->scene_connections[i].serial == scene_phase_word(token, 1)) {
			connection = &a->scene_connections[i];
			break;
		}
	}
	if (!connection || connection->released) {
		return ERR_DOES_NOT_EXIST;
	}
	auto *scene = RendererSceneCull::singleton;
	auto *storage = RendererRD::ParticlesStorage::get_singleton();
	if (!scene || !storage) {
		return ERR_UNAVAILABLE;
	}
	const RID receiver_rid = RID::from_uint64(connection->receiver);
	const auto *receiver = scene->instance_owner.get_or_null(receiver_rid);
	if (!receiver || receiver->base_type != RSE::INSTANCE_PARTICLES || !receiver->scenario || !receiver->visible || receiver->base.get_id() != connection->base) {
		return ERR_INVALID_DATA;
	}
	const auto *particles = storage->particles_owner.get_or_null(receiver->base);
	if (!particles || !particles->external) {
		return ERR_INVALID_DATA;
	}
	const auto &owner = *particles->external;
	if (owner.generation != connection->generation || owner.device != rd || owner.generation_registry != this) {
		return ERR_INVALID_DATA;
	}
	ProductionRequest *original = nullptr;
	RenderingDevice *original_device = nullptr;
	error = production_request_locked(owner.generation_request, false, original, original_device);
	if (error != OK) {
		return error;
	}
	if (original->attachment != a || original_device != rd || !owner.admits_work() ||
			!owner.generation_root_matches(owner.generation_pin) || !production_output_pin_matches_locked(owner.generation_pin, owner.generation_request, *rd)) {
		return ERR_UNAUTHORIZED;
	}
	error = production_output_pin_new_work_matches_locked(owner.generation_pin, *rd);
	if (error != OK) {
		return error;
	}
	// The original lock spans receiver/base association and mutation. Its
	// nested root validation borrows this same read scope; no callbacks run.
	error = scene->scene_receiver_commit_query(receiver_rid, connection->generation, rd, transform, local_envelope, world_query, revision);
	if (error != OK) {
		return error;
	}
	SceneConnectionQueryObservation committed;
	committed.receiver = connection->receiver;
	committed.base = receiver->scene_query_base.get_id();
	committed.generation = receiver->scene_query_generation;
	committed.bounds_revision = receiver->scene_bounds_revision;
	committed.pose_revision = receiver->scene_pose_revision;
	committed.pair_revision = receiver->scene_pair_revision;
	committed.transform = receiver->transform;
	committed.local_envelope = *receiver->custom_aabb;
	committed.world_query = receiver->scene_query_world;
	out = committed;
	return OK;
}

Error Registry::scene_connection_release(GDExtensionProductionAttachmentRefV1 ref, const GDExtensionSceneOpaque32V1 &token) {
	if (!RenderingServer::get_singleton()->is_on_render_thread()) {
		return ERR_UNAVAILABLE;
	}
	Lock lock(*this);
	ProductionAttachment *a = nullptr;
	RenderingDevice *rd = nullptr;
	Error error = production_attachment_locked(ref, false, a, rd);
	if (error != OK) {
		return error;
	}
	if (!rd || rd->render_thread_id != Thread::get_caller_id()) {
		return ERR_UNAVAILABLE;
	}
	if (!a->scene_owner_initialized || scene_phase_word(token, 0) != instance || scene_phase_word(token, 2) != SCENE_CONNECTION_KIND || scene_phase_word(token, 3) != a->epoch || !scene_phase_word(token, 1)) {
		return ERR_INVALID_DATA;
	}
	for (uint32_t i = 0; i < a->scene_connection_capacity; ++i) {
		auto &row = a->scene_connections[i];
		if (row.serial == scene_phase_word(token, 1)) {
			row.released = true;
			return OK;
		}
	}
	return ERR_DOES_NOT_EXIST;
}

Error Registry::scene_connection_poll(GDExtensionProductionAttachmentRefV1 ref, const GDExtensionSceneOpaque32V1 &token, SceneConnectionObservation &out) {
	out = {};
	if (!RenderingServer::get_singleton()->is_on_render_thread()) {
		return ERR_UNAVAILABLE;
	}
	Lock lock(*this);
	ProductionAttachment *a = nullptr;
	RenderingDevice *rd = nullptr;
	Error error = production_attachment_locked(ref, false, a, rd);
	if (error != OK) {
		return error;
	}
	if (!rd || rd->render_thread_id != Thread::get_caller_id()) {
		return ERR_UNAVAILABLE;
	}
	if (!a->scene_owner_initialized || scene_phase_word(token, 0) != instance || scene_phase_word(token, 2) != SCENE_CONNECTION_KIND || scene_phase_word(token, 3) != a->epoch || !scene_phase_word(token, 1)) {
		return ERR_INVALID_DATA;
	}
	for (uint32_t i = 0; i < a->scene_connection_capacity; ++i) {
		const auto &row = a->scene_connections[i];
		if (row.serial == scene_phase_word(token, 1)) {
			out.released = row.released;
			out.owned = row.released ? 0 : 1;
			return OK;
		}
	}
	return ERR_DOES_NOT_EXIST;
}

Error Registry::scene_phase_unregister(GDExtensionScenePhaseRegistrationRefV1 ref, GDExtensionScenePhaseCloseV1 &out) {
	out = {};
	NormalRelayToken token;
	{
		Lock lock(*this);
		if (scene_phase_word(ref.token, 0) != instance || !scene_phase_word(ref.token, 1) || scene_phase_word(ref.token, 2) != SCENE_REGISTRATION_KIND) {
			return ERR_INVALID_DATA;
		}
		ProductionAttachment *found = nullptr;
		if (const LocalVector<uint32_t> *active_att = production_active_attachment_slots(*this)) {
			for (uint32_t a_slot : *active_att) {
				ProductionAttachment *attachment = production_attachments[a_slot];
				if (attachment && attachment->scene_registration == scene_phase_word(ref.token, 1) && attachment->library_generation == scene_phase_word(ref.token, 3)) {
					found = attachment;
					break;
				}
			}
		}
		if (!found) {
			return ERR_DOES_NOT_EXIST;
		}
		scene_owner_close_locked(*found); // Revoke rows before relay acknowledgment.
		out.abi = { 1, sizeof(out), 0 };
		out.registration_closed = 1;
		out.active_deliveries = found->scene_active;
		// Wake waiting original RECORD mailboxes through their existing FIFO.
		// They return refusal without another draw or a new control serial.
		auto *server = Object::cast_to<RenderingServerDefault>(RenderingServer::get_singleton());
		for (uint32_t i : found->active_request_slots) {
			auto &request = found->requests[i];
			if (request.serial && request.control.scene_waiting && request.control.state == ProductionControlState::QUEUED && request.control.input.kind == ProductionControlKind::RECORD) {
				if (!server || !server->_try_production_control_dispatch(instance, found->serial, request.serial, request.control.serial)) {
					return ERR_BUSY;
				}
				return ERR_BUSY; // Do not acknowledge close until every original mailbox returned.
			}
		}
		if (found->scene_relay_closed) {
			out.abi = { 1, sizeof(out), 0 };
			out.registration_closed = out.relay_cell_released = out.relay_holder_closed = 1;
			return OK; // Cached original observed acknowledgment, not a new claim.
		}
		token = found->scene_relay;
		out.abi = { 1, sizeof(out), 0 };
		out.registration_closed = 1;
		out.active_deliveries = found->scene_active;
	}
	// Reuse the original Callable/holder destruction-thread acknowledgment.
	const Error cancelled = cancel_normal_relay(token);
	if (cancelled != OK) {
		return cancelled;
	}
	const Error released = release_normal_relay_holder(token);
	NormalRelaySnapshot observation;
	const Error observed = observe_normal_relay(token, observation);
	if (observed != OK) {
		return observed;
	}
	out.active_deliveries = MAX(out.active_deliveries, observation.active_deliveries);
	out.relay_cell_released = observation.cell_released;
	out.relay_holder_closed = observation.holder_closed;
	if (released != OK || out.active_deliveries || !observation.cell_released || !observation.holder_closed) {
		return ERR_BUSY;
	}
	const Error forgotten = forget_normal_relay(token);
	if (forgotten != OK) {
		return forgotten;
	}
	Lock lock(*this);
	if (const LocalVector<uint32_t> *active_att = production_active_attachment_slots(*this)) {
		for (uint32_t a_slot : *active_att) {
			ProductionAttachment *attachment = production_attachments[a_slot];
			if (attachment && attachment->scene_registration == scene_phase_word(ref.token, 1) && attachment->library_generation == scene_phase_word(ref.token, 3)) {
				attachment->scene_relay_closed = true;
				return OK;
			}
		}
	}
	return ERR_DOES_NOT_EXIST;
}

bool Registry::has_active_scene_phase_sink(uint32_t p_phase, const RenderingDevice *p_device, RID p_viewport) {
	if (p_phase != SCENE_PHASE_BEFORE_PARTICLES && p_phase != SCENE_PHASE_LATE_TRANSPARENT_DEPTH) {
		return false;
	}
	if (p_phase == SCENE_PHASE_LATE_TRANSPARENT_DEPTH && late_depth_sinks_registered.load(std::memory_order_acquire) == 0) {
		return false;
	}
	auto resolve_vp = [](const ProductionAttachment &attachment, const ProductionRequest &request) -> RID {
		if (request.scene_target_viewport.is_valid()) {
			return request.scene_target_viewport;
		}
		for (uint32_t j = 0; j < request.action_count; ++j) {
			if (request.actions[j].camera_ready_viewport.is_valid()) {
				return request.actions[j].camera_ready_viewport;
			}
		}
		return attachment.camera_ready_viewport;
	};
	Lock lock(*this);
	const LocalVector<uint32_t> *active_att = production_active_attachment_slots(*this);
	if (!active_att) {
		return false;
	}
	for (uint32_t a_slot : *active_att) {
		const ProductionAttachment *attachment = production_attachments[a_slot];
		if (!attachment || !attachment->scene_registration || attachment->scene_closed || attachment->scene_config.phase != p_phase) {
			continue;
		}
		if (p_device && attachment->held_device != p_device) {
			continue;
		}
		if (!p_viewport.is_valid()) {
			return true;
		}
		bool any_waiting = false;
		bool matching_waiting = false;
		for (uint32_t i : attachment->active_request_slots) {
			const auto &req = attachment->requests[i];
			if (!req.serial || req.native_prepared_executor || !req.control.scene_waiting || req.control.state != ProductionControlState::QUEUED || req.control.input.kind != ProductionControlKind::RECORD) {
				continue;
			}
			any_waiting = true;
			const RID req_vp = resolve_vp(*attachment, req);
			if (req_vp.is_null() || req_vp == p_viewport) {
				matching_waiting = true;
				break;
			}
		}
		if (any_waiting) {
			if (matching_waiting) {
				return true;
			}
			continue;
		}
		if (attachment->camera_ready_viewport.is_null() || attachment->camera_ready_viewport == p_viewport) {
			return true;
		}
	}
	return false;
}

bool Registry::has_active_production_requests(const RenderingDevice *p_device) {
	Lock lock(*this);
	const LocalVector<uint32_t> *active_att = production_active_attachment_slots(*this);
	if (!active_att) {
		return false;
	}
	for (uint32_t a_slot : *active_att) {
		const ProductionAttachment *attachment = production_attachments[a_slot];
		if (!attachment || attachment->closing || (attachment->library < RECORD_CAPACITY && records[attachment->library].natural_close_draining)) {
			continue;
		}
		if (p_device && attachment->held_device != p_device) {
			continue;
		}
		if (!attachment->active_request_slots.is_empty()) {
			return true;
		}
	}
	return false;
}

bool Registry::has_pending_offscreen_production_work(const RenderingDevice *p_device) {
	Lock lock(*this);
	const LocalVector<uint32_t> *active_att = production_active_attachment_slots(*this);
	if (!active_att) {
		return false;
	}
	for (uint32_t a_slot : *active_att) {
		const ProductionAttachment *attachment = production_attachments[a_slot];
		if (!attachment || attachment->closing || (attachment->library < RECORD_CAPACITY && records[attachment->library].natural_close_draining)) {
			continue;
		}
		if (p_device && attachment->held_device != p_device) {
			continue;
		}
		if (attachment->scene_registration && !attachment->scene_closed && !attachment->scene_occurrence) {
			return true;
		}
		for (uint32_t i : attachment->active_request_slots) {
			const auto &req = attachment->requests[i];
			if (!req.serial) {
				continue;
			}
			if (req.control.state == ProductionControlState::QUEUED || req.control.state == ProductionControlState::EXECUTING || req.control.scene_waiting) {
				return true;
			}
			for (uint32_t j = 0; j < req.action_count; ++j) {
				const auto &sub = req.actions[j].camera_ready_subscriber;
				if (sub.registry != nullptr && !sub.released && !sub.closed) {
					return true;
				}
			}
		}
	}
	return false;
}

void Registry::wake_scene_waiting_for_library_locked(uint32_t p_library_slot) {
	auto *server = Object::cast_to<RenderingServerDefault>(RenderingServer::get_singleton());
	if (!server) {
		return;
	}
	const LocalVector<uint32_t> *active_att = production_active_attachment_slots(*this);
	if (!active_att) {
		return;
	}
	for (uint32_t a_slot : *active_att) {
		ProductionAttachment *attachment = production_attachments[a_slot];
		if (!attachment || attachment->library != p_library_slot) {
			continue;
		}
		for (uint32_t i : attachment->active_request_slots) {
			auto &request = attachment->requests[i];
			if (request.serial && request.control.scene_waiting && request.control.state == ProductionControlState::QUEUED && request.control.input.kind == ProductionControlKind::RECORD) {
				(void)server->_try_production_control_dispatch(instance, attachment->serial, request.serial, request.control.serial);
			}
		}
	}
}

Error Registry::scene_phase_bind_request_viewport(GDExtensionProductionRequestRefV1 ref, RID p_viewport) {
	Lock lock(*this);
	ProductionRequest *request = nullptr;
	RenderingDevice *device = nullptr;
	const Error error = production_request_locked(ref, false, request, device);
	if (error != OK) {
		return error;
	}
	if (request->cancelled || request->release_started) {
		return ERR_UNAUTHORIZED;
	}
	if (request->scene_target_viewport.is_valid() && p_viewport.is_valid() && request->scene_target_viewport != p_viewport) {
		return ERR_ALREADY_IN_USE;
	}
	request->scene_target_viewport = p_viewport;
	return OK;
}

void Registry::scene_phase_dispatch(RenderingDevice &device) {
	scene_phase_dispatch_for_phase(device, SCENE_PHASE_BEFORE_PARTICLES, RID());
}

void Registry::scene_phase_dispatch_for_phase(RenderingDevice &device, uint32_t p_phase, RID p_viewport) {
	if ((p_phase != SCENE_PHASE_BEFORE_PARTICLES && p_phase != SCENE_PHASE_LATE_TRANSPARENT_DEPTH) || device.render_thread_id != Thread::get_caller_id() || !device.is_main_instance) {
		return;
	}
	if (p_phase == SCENE_PHASE_LATE_TRANSPARENT_DEPTH && late_depth_sinks_registered.load(std::memory_order_acquire) == 0) {
		return;
	}
	Lock lock(*this);
	const Error recording_error = device._recording_error();
	if (device.production_finalization_started.load(std::memory_order_acquire) || recording_error != OK) {
		if (p_phase == SCENE_PHASE_BEFORE_PARTICLES) {
			scene_height_publish_recorded_locked(device, 0, recording_error != OK ? recording_error : ERR_UNAVAILABLE);
		}
		return;
	}
	uint64_t &phase_counter = (p_phase == SCENE_PHASE_BEFORE_PARTICLES) ? scene_phase_occurrence : late_depth_phase_occurrence;
	if (phase_counter == UINT64_MAX) {
		if (p_phase == SCENE_PHASE_BEFORE_PARTICLES) {
			scene_height_publish_recorded_locked(device, 0, ERR_PARAMETER_RANGE_ERROR);
		}
		return;
	} // Exhaustion never wraps.
	if (p_phase == SCENE_PHASE_LATE_TRANSPARENT_DEPTH) {
		bool has_matching_sink = false;
		if (const LocalVector<uint32_t> *active_att = production_active_attachment_slots(*this)) {
			for (uint32_t a_slot : *active_att) {
				const ProductionAttachment *attachment = production_attachments[a_slot];
				if (attachment && attachment->scene_registration && !attachment->scene_closed && attachment->scene_config.phase == p_phase && attachment->held_device == &device && !attachment->scene_active) {
					has_matching_sink = true;
					break;
				}
			}
		}
		if (!has_matching_sink) {
			return;
		}
	}
	const uint64_t occurrence = ++phase_counter;
	if (p_phase == SCENE_PHASE_BEFORE_PARTICLES) {
		scene_height_publish_recorded_locked(device, occurrence);
	}
	const LocalVector<uint32_t> *active_att = production_active_attachment_slots(*this);
	if (!active_att) {
		return;
	}
	auto resolve_vp = [](const ProductionAttachment &attachment, const ProductionRequest &request) -> RID {
		if (request.scene_target_viewport.is_valid()) {
			return request.scene_target_viewport;
		}
		for (uint32_t j = 0; j < request.action_count; ++j) {
			if (request.actions[j].camera_ready_viewport.is_valid()) {
				return request.actions[j].camera_ready_viewport;
			}
		}
		return attachment.camera_ready_viewport;
	};
	uint32_t att_stack[16];
	LocalVector<uint32_t> att_heap;
	uint32_t *att_slots = att_stack;
	const uint32_t att_count = active_att->size();
	if (att_count > 16u) {
		att_heap.resize(att_count);
		att_slots = att_heap.ptr();
	}
	std::memcpy(att_slots, active_att->ptr(), sizeof(uint32_t) * att_count);

	uint32_t req_stack[64];
	LocalVector<uint32_t> req_heap;
	for (uint32_t a_i = 0; a_i < att_count; ++a_i) {
		const uint32_t a_slot = att_slots[a_i];
		ProductionAttachment *attachment = production_attachments[a_slot];
		if (!attachment || !attachment->scene_registration || attachment->scene_config.phase != p_phase || attachment->held_device != &device || attachment->scene_active || attachment->active_request_slots.is_empty()) {
			continue;
		}
		const uint64_t attachment_serial = attachment->serial;
		const uint32_t req_count = attachment->active_request_slots.size();
		uint32_t *req_slots = req_stack;
		if (req_count > 64u) {
			req_heap.resize(req_count);
			req_slots = req_heap.ptr();
		}
		std::memcpy(req_slots, attachment->active_request_slots.ptr(), sizeof(uint32_t) * req_count);
		// Preserve ascending request-slot order for bounded max_operations delivery.
		for (uint32_t s = 1; s < req_count; ++s) {
			const uint32_t key = req_slots[s];
			uint32_t p = s;
			while (p > 0 && req_slots[p - 1] > key) {
				req_slots[p] = req_slots[p - 1];
				--p;
			}
			req_slots[p] = key;
		}
		uint32_t delivered = 0;
		for (uint32_t r_i = 0; r_i < req_count && delivered < attachment->scene_config.max_operations; ++r_i) {
			if (production_attachments[a_slot] != attachment || attachment->serial != attachment_serial || attachment->scene_active) {
				break;
			}
			auto &request = attachment->requests[req_slots[r_i]];
			auto &control = request.control;
			if (!request.serial || request.native_prepared_executor || !control.scene_waiting || control.state != ProductionControlState::QUEUED || control.input.kind != ProductionControlKind::RECORD) {
				continue;
			}
			if (p_viewport.is_valid()) {
				const RID req_vp = resolve_vp(*attachment, request);
				if (req_vp.is_valid() && req_vp != p_viewport) {
					continue;
				}
			}
			// Original FIFO admission has already validated and retained this
			// mailbox. Actual phase is issued only here, never by that admission.
			attachment->scene_occurrence = occurrence;
			control.scene_waiting = false;
			++attachment->scene_active;
			production_control_execute_locked(request, &device);
			--attachment->scene_active;
			attachment->scene_occurrence = 0;
			++delivered;
		}
	}
}

// Called by the original E09 FullState exporter after it has checked its actual
// FullRecordingJoin, accepted settlement cursor and mapping schedule_digest.
// D retains the exact transport postimage; it does not issue logical identity.
Error Registry::scene_phase_bind_operation(GDExtensionProductionRequestRefV1 ref, uint64_t ordinal, const GDExtensionSceneOperationKeyV1 &key) {
	const Error envelope = validate_scene_operation_key_envelope(key);
	if (envelope != OK) {
		return envelope;
	}
	Lock lock(*this);
	ProductionRequest *request = nullptr;
	RenderingDevice *device = nullptr;
	const Error error = production_request_locked(ref, true, request, device);
	if (error != OK) {
		return error;
	}
	const auto *entry = RegistrationContext::current;
	if (!entry || !entry->admitted || !entry->reference || entry->reference->registry != this || entry->reference->slot != request->attachment->library) {
		return ERR_UNAUTHORIZED;
	}
	if (ordinal >= request->action_count) {
		return ERR_INVALID_DATA;
	}
	auto &action = request->actions[ordinal];
	if (action.scene_key_bound) {
		return commit_scene_operation_key_slot(action.scene_key, action.scene_key_bound, key, false);
	}
	const uint32_t lib_slot = request->attachment->library;
	const uint64_t active_gen = (lib_slot < RECORD_CAPACITY && records[lib_slot].occupied) ? records[lib_slot].snapshot.library_generation : 0;
	const Error auth_err = validate_scene_operation_key_authority(
			key,
			request->operation,
			request->attachment->library_generation,
			active_gen,
			request->attachment->scene_registration != 0,
			request->attachment->scene_closed,
			request->frozen,
			request->cancelled,
			request->release_started,
			request->control.state == ProductionControlState::OWNER_CONSUMED);
	if (auth_err != OK) {
		return auth_err;
	}
	const Error committed = commit_scene_operation_key_slot(action.scene_key, action.scene_key_bound, key, true);
	if (committed == OK) {
		request->ever_had_scene_action = true;
	}
	return committed;
}

Error Registry::scene_phase_borrow(ProductionPhysicalContextRef context, GDExtensionProductionRequestRefV1 ref, uint64_t ordinal, const GDExtensionSceneOperationKeyV1 &key, const GDExtensionSceneOpaque32V1 &sample, const Ref<SceneReadContent> &content, GDExtensionSceneReadOutcomeV1 &out) {
	out = {};
	out.abi = { 1, sizeof(out), 0 };
	auto fail = [&](Error error) { out.native_error = error; return error; };
	Lock lock(*this);
	ProductionRequest *request = nullptr;
	RenderingDevice *device = nullptr;
	Error error = production_physical_request_locked(context, ref, request, device, false);
	if (error != OK) {
		return fail(error);
	}
	if (ordinal >= request->action_count) {
		return fail(ERR_INVALID_DATA);
	}
	auto &action = request->actions[ordinal];
	if (!action.scene_key_bound || memcmp(&action.scene_key, &key, sizeof(key))) {
		return fail(ERR_INVALID_DATA);
	}
	// Query the original accepted append before minting a phase attempt, even
	// while owner report observation/cursor settlement is delayed.
	if (action.original_append.state != CheckedRecordAppend::State::Rejected) {
		if (action.original_append.state != CheckedRecordAppend::State::Appended) {
			out.detail = 1;
			return fail(ERR_CANT_CREATE);
		} // UnknownExecutionOutcome; original failure retirement, no permit.
		out.outcome = 2; // AlreadyRecorded: only the immutable original fact.
		out.record_fact = scene_phase_opaque(instance, request->serial, ordinal, action.original_append_fact_serial);
		return OK;
	}
	error = production_physical_request_locked(context, ref, request, device, true);
	if (error != OK) {
		return fail(error);
	}
	const auto &frame = *production_physical_frame;
	if (!frame.scene_occurrence || request->attachment->scene_closed || !content.is_valid()) {
		return fail(ERR_UNAUTHORIZED);
	}
	if (ordinal != request->next_action) {
		return fail(ERR_INVALID_DATA);
	}
	auto &attempt = action.scene_attempt;
	if (attempt.content.is_valid() && (attempt.content != content || memcmp(&attempt.sample, &sample, sizeof(sample)))) {
		return fail(ERR_INVALID_DATA);
	}
	error = content->validate(request->attachment->scene_config.device_capability, sample);
	if (error != OK) {
		return fail(error);
	}
	if (attempt.consumed) {
		return fail(ERR_UNAUTHORIZED);
	}
	attempt.content = content;
	attempt.sample = sample;
	attempt.occurrence = frame.scene_occurrence;
	attempt.physical_frame = context.frame_serial;
	out.outcome = 1; // Permit: repeated exact attempt returns identical bytes.
	out.phase_borrow = scene_phase_opaque(instance, request->attachment->scene_registration, frame.scene_occurrence, frame.serial);
	out.record_permit = scene_phase_opaque(instance, request->serial, ordinal, frame.serial);
	return OK;
}

Error Registry::scene_phase_query_operation(GDExtensionProductionRequestRefV1 ref, uint64_t ordinal, const GDExtensionSceneOperationKeyV1 &key, GDExtensionSceneReadOutcomeV1 &out) {
	out = {};
	out.abi = { 1, sizeof(out), 0 };
	auto fail = [&](Error error) { out.native_error = error; return error; };
	Lock lock(*this);
	ProductionRequest *request = nullptr;
	RenderingDevice *device = nullptr;
	const Error error = production_request_locked(ref, false, request, device);
	if (error != OK) {
		return fail(error);
	}
	if (ordinal >= request->action_count) {
		return fail(ERR_INVALID_DATA);
	}
	const auto &action = request->actions[ordinal];
	if (!action.scene_key_bound || memcmp(&action.scene_key, &key, sizeof(key))) {
		return fail(ERR_INVALID_DATA);
	}
	if (action.original_append.state == CheckedRecordAppend::State::Rejected) {
		return fail(ERR_BUSY);
	} // NotIssued needs a real new phase.
	if (action.original_append.state != CheckedRecordAppend::State::Appended) {
		out.detail = 1;
		return fail(ERR_CANT_CREATE);
	}
	out.outcome = 2;
	out.record_fact = scene_phase_opaque(instance, request->serial, ordinal, action.original_append_fact_serial);
	return OK; // No permit, borrow, cursor mutation or native call.
}

Error Registry::production_output_pin_current(RenderingDevice &expected_device, ProductionOutputPin &pin) {
	if (!pin.is_empty()) {
		return ERR_ALREADY_IN_USE;
	}
	const auto *frame = production_physical_frame;
	if (!frame || frame->registry != this || !frame->request) {
		return ERR_UNAUTHORIZED;
	}
	// This thread's original executing control retains the request across the
	// callback. Do not acquire mutex here: production_output_pin owns its lock
	// and authenticates the exact protected entry, control, device and thread.
	return production_output_pin({ instance, frame->serial }, { instance, frame->request->serial }, expected_device, pin);
}

// Caller holds Registry mutex. Authenticate only; never mint another pin.
Error Registry::production_output_owner_context_locked(const ProductionOutputPin &pin, RenderingDevice &expected_device) {
	auto *frame = production_physical_frame;
	if (!frame || frame->registry != this || !frame->request) {
		return ERR_UNAUTHORIZED;
	}
	ProductionRequest *request = nullptr;
	RenderingDevice *device = nullptr;
	const Error error = production_physical_request_locked({ instance, frame->serial }, { instance, pin.request_serial }, request, device, true);
	if (error != OK) {
		return error;
	}
	return request == pin.request && device == &expected_device ? OK : ERR_UNAUTHORIZED;
}

Error Registry::production_output_pin(ProductionPhysicalContextRef context, GDExtensionProductionRequestRefV1 ref, RenderingDevice &expected_device, ProductionOutputPin &pin) {
	Lock lock(*this);
	if (!pin.is_empty()) {
		return ERR_ALREADY_IN_USE;
	}
	ProductionRequest *request = nullptr;
	RenderingDevice *device = nullptr;
	const Error error = production_physical_request_locked(context, ref, request, device, true);
	if (error != OK) {
		return error;
	}
	// Schedule already froze all prepared rows before entering this callback.
	// This reservation precedes the first native effect; no graph fact is needed.
	if (device != &expected_device || !request->frozen || request->next_action || request->graph_count || request->native_count || request->capture_inflight || !request->next_output_pin_serial || request->use_count > request->capacity.resource_uses || request->binding_used > request->capacity.resource_uses - request->use_count) {
		return ERR_BUSY;
	}
	const uint32_t i = request->find_unused_output_pin_cell(false);
	if (i != UINT32_MAX) {
		auto &cell = request->uses[i];
		const uint64_t serial = request->next_output_pin_serial;
		request->next_output_pin_serial = serial == UINT64_MAX ? 0 : serial + 1;
		pin.registry = this;
		pin.request = request;
		pin.request_serial = request->serial;
		pin.serial = serial;
		pin.cell_index = i;
		cell.output_role = ProductionUseCell::OutputRole::NATIVE_CONSUMER;
		request->set_use_output_consumer(cell, &pin);
		cell.output_pin_serial = serial;
		request->note_use_touched(i);
		return OK;
	}
	return ERR_OUT_OF_MEMORY; // No spare prequoted use cell; never allocate or borrow payload.
}

bool Registry::production_output_graph_command_locked(const ProductionRequest &request, const RenderingDevice &device, uint32_t graph, uint32_t command) const {
	uint32_t actual = UINT32_MAX;
	return graph < request.graph_count && device.draw_graph._resolve_record_command_index(request.graphs[graph].handle, actual) && actual == command;
}

bool Registry::production_output_recorded_ordered_locked(const ProductionRequest &request, const RenderingDevice &device) const {
	if (request.cancelled || request.capture_inflight || request.next_action != request.action_count || !request.graph_count || (request.compute_list_open || request.draw_list_open) || request.effects_pending) {
		return false;
	}
	for (uint32_t i = 0; i < request.graph_count; ++i) {
		uint32_t command = UINT32_MAX;
		// Require every still-pending producer graph ordered in the active draw graph;
		// graphs already submitted on prior frames (pending == false) are already ordered
		// before any subsequent frame's draw list, and output_read graphs carry no recipe.
		if (!request.graphs[i].output_read && request.graphs[i].pending &&
				!device.draw_graph._resolve_record_command_index(request.graphs[i].handle, command)) {
			return false;
		}
	}
	return true;
}

Error Registry::production_physical_request_locked(ProductionPhysicalContextRef context, GDExtensionProductionRequestRefV1 ref, ProductionRequest *&out, RenderingDevice *&device, bool append) {
	out = nullptr;
	device = nullptr;
	auto *frame = production_physical_frame;
	if (!frame || frame->registry != this || context.registry_instance != instance || context.frame_serial != frame->serial || !context.frame_serial || RegistrationContext::current != frame->protected_entry || !RegistrationContext::current->admitted || RegistrationContext::current->frame_id != context.frame_serial || ref.registry_instance != instance || !frame->request || ref.handle_serial != frame->request->serial) {
		return ERR_UNAUTHORIZED;
	}
	auto &request = *frame->request;
	auto &attachment = *request.attachment;
	auto &record = records[attachment.library];
	auto &native = device_records[attachment.device];
	if (!record.occupied || record.snapshot.library_generation != attachment.library_generation || record.producer_registration_serial != attachment.producer_serial || !attachment.holder || attachment.holder->generation != attachment.library_generation || attachment.holder->handle_serial != record.producer_code_holder || request.control.state != ProductionControlState::EXECUTING || request.control.serial != frame->control || request.control.input.kind != ProductionControlKind::RECORD || native.epoch != attachment.epoch || native.object != frame->device || native.execution_thread != Thread::get_caller_id() || frame->device->render_thread_id != Thread::get_caller_id()) {
		return ERR_INVALID_DATA;
	}
	if (append && (request.control.input.output_cancel || attachment.holder->pending || !record.attached || record.guard_enrollment != GuardEnrollment::QUALIFIED || attachment.closing || record.quiescing || record.close_started || request.cancelled || request.release_started || !native.live || frame->device->production_finalization_started.load(std::memory_order_acquire) || frame->append_calls >= production_frame_append_limit(attachment.scene_registration, attachment.scene_config.max_operations, attachment.quote.capacity.suboperations))) {
		return ERR_BUSY;
	}
	out = &request;
	device = frame->device;
	return OK;
}

bool Registry::production_native_batch_frame_locked(const ProductionRequest &request) const {
	const auto *frame = production_physical_frame;
	if (!Lock::owns(*this) || !request.native_batch_enabled || !request.native_prepared_executor || !request.native_static_sealed ||
			!frame || frame->registry != this || frame->request != &request || !frame->native_invocation ||
			frame->protected_entry != RegistrationContext::current || !RegistrationContext::current || !RegistrationContext::current->admitted ||
			RegistrationContext::current->frame_id != frame->serial || request.control.state != ProductionControlState::EXECUTING ||
			request.control.input.kind != ProductionControlKind::RECORD || frame->control != request.control.serial ||
			request.native_batch_control != frame->control || request.native_staged_anchor >= request.action_count) {
		return false;
	}
	const auto &anchor = request.actions[request.native_staged_anchor];
	const auto &scope = frame->native_invocation->get_scope();
	const auto &capture = request.frozen ? anchor.preinput_camera_source : scope.get_capture();
	// This protected frame and request already own any open compute list.
	// Joining its action batches must preserve the same camera and device.
	return scope.get_device() == frame->device && !anchor.preinput_camera_returned &&
			scope.is_recordable_with_original_compute_list(&anchor.camera_ready_subscriber, capture, request.compute_list_open);
}

ProductionNativeBatchCell *Registry::production_native_batch_cell_locked(ProductionRequest &request, uint64_t cursor) {
	if (!cursor) {
		return nullptr;
	}
	--cursor;
	if (cursor < request.capacity.graph_memberships) {
		return &request.graphs[cursor].native_batch;
	}
	cursor -= request.capacity.graph_memberships;
	return cursor < request.action_count ? &request.actions[cursor].native_batch : nullptr;
}

Error Registry::production_native_batch_result_locked(ProductionRequest &request, uint32_t ordinal, uint32_t graph_begin, const GDExtensionProductionPreparedActionResultV2 &result) {
	if (!production_native_batch_frame_locked(request) || ordinal >= request.action_count || graph_begin > request.graph_count) {
		return ERR_UNAUTHORIZED;
	}
	const uint64_t cursor = graph_begin < request.graph_count ? uint64_t(graph_begin) + 1 : uint64_t(request.capacity.graph_memberships) + ordinal + 1;
	auto *cell = production_native_batch_cell_locked(request, cursor);
	if (!cell || (cell->live && !cell->read)) {
		return ERR_BUSY;
	}
	*cell = {};
	cell->result = result;
	cell->control = request.control.serial;
	cell->live = true;
	if (request.native_batch_tail) {
		auto *tail = production_native_batch_cell_locked(request, request.native_batch_tail);
		if (!tail || !tail->live || tail->control != cell->control || tail->next) {
			return ERR_INVALID_DATA;
		}
		tail->next = cursor;
	} else {
		request.native_batch_head = cursor;
	}
	request.native_batch_tail = cursor;
	++request.native_prepared_unread;
	return OK;
}

GDExtensionDeviceSessionResultV1 Registry::production_prepare_native_batch_v2(GDExtensionProductionRequestRefV1 ref) {
	const Error contract = production_contract_check(ref, 2);
	if (contract != OK) {
		return window_result(contract);
	}
	Lock lock(*this);
	ProductionRequest *request = nullptr;
	RenderingDevice *rd = nullptr;
	const Error resolved = production_request_locked(ref, false, request, rd);
	if (resolved != OK) {
		return window_result(resolved);
	}
	if (!request->native_prepared_executor || !request->native_static_sealed || request->frozen || request->next_action || request->graph_count ||
			request->native_prepared_unread || request->control.state != ProductionControlState::OWNER_CONSUMED || !request->native_stage_budget.controls ||
			!request->native_stage_budget.passes || !request->native_stage_budget.receipts) {
		return window_result(ERR_BUSY);
	}
	request->native_batch_enabled = true;
	return window_result(OK);
}

GDExtensionDeviceSessionResultV1 Registry::production_native_batch_read_v2(GDExtensionProductionRequestRefV1 ref, uint64_t control, uint64_t cursor, GDExtensionProductionNativeBatchItemV1 *out) {
	if (!window_aligned(out)) {
		return window_result(ERR_INVALID_PARAMETER);
	}
	const Error contract = production_contract_check(ref, 2);
	if (contract != OK) {
		return window_result(contract);
	}
	Lock lock(*this);
	ProductionRequest *request = nullptr;
	RenderingDevice *rd = nullptr;
	const Error resolved = production_request_locked(ref, false, request, rd);
	if (resolved != OK) {
		return window_result(resolved);
	}
	if (!request->native_batch_enabled || !control || request->native_batch_control != control || request->control.serial != control) {
		return window_result(ERR_DOES_NOT_EXIST);
	}
	if (request->control.state != ProductionControlState::OWNER_CONSUMED || request->native_batch_pending_ack) {
		return window_result(ERR_BUSY);
	}
	if (!cursor) {
		if (request->native_batch_read_started || !request->native_batch_head) {
			return window_result(ERR_DOES_NOT_EXIST);
		}
		cursor = request->native_batch_head;
	} else if (!request->native_batch_read_started || cursor != request->native_batch_read_cursor) {
		return window_result(ERR_INVALID_DATA);
	}
	auto *cell = production_native_batch_cell_locked(*request, cursor);
	if (!cell || !cell->live || cell->control != control || cell->read || !request->native_prepared_unread) {
		return window_result(ERR_BUSY);
	}
	GDExtensionProductionNativeBatchItemV1 item{};
	item.abi = production_dto_abi<GDExtensionProductionNativeBatchItemV1>();
	item.cursor = cursor;
	item.next_cursor = cell->next;
	item.result = cell->result;
	item.flags = 1u | (cell->has_segment ? 2u : 0u);
	if (cell->has_segment) {
		item.segment = cell->segment;
	}
	cell->read = true;
	--request->native_prepared_unread;
	if (cell->has_segment) {
		request->native_batch_pending_ack = cursor;
	}
	request->native_batch_read_started = true;
	request->native_batch_read_cursor = cell->next;
	*out = item;
	return window_result(OK);
}

bool Registry::production_native_camera_prefix_locked(const ProductionRequest &request, const RenderingDevice &device, uint64_t ordinal) const {
	const auto *frame = production_physical_frame;
	if (!Lock::owns(*this) || !frame || frame->registry != this || frame->request != &request || frame->device != &device ||
			!frame->native_invocation || frame->protected_entry != RegistrationContext::current || !RegistrationContext::current ||
			!RegistrationContext::current->admitted || RegistrationContext::current->frame_id != frame->serial ||
			!request.native_prepared_executor || !request.native_static_sealed || request.frozen ||
			request.native_staged_anchor >= request.action_count || ordinal != request.next_action || ordinal >= request.native_staged_anchor ||
			request.control.state != ProductionControlState::EXECUTING || request.control.serial != frame->control ||
			request.control.input.kind != ProductionControlKind::RECORD || request.native_stage_control != frame->control) {
		return false;
	}
	const auto &anchor = request.actions[request.native_staged_anchor];
	const auto &scope = frame->native_invocation->get_scope();
	return anchor.output_camera_pending && anchor.preinput_camera_source.is_null() && !anchor.preinput_camera_returned &&
			scope.get_device() == &device && scope.is_recordable(&anchor.camera_ready_subscriber, scope.get_capture());
}

// Selection reads may refer to an older metadata request in this same original
// attachment. Authenticate the current protected RECORD first; do not pretend
// that the referenced metadata request is this thread's executing request.
Error Registry::production_output_selection_request_locked(GDExtensionProductionAttachmentRefV1 attachment_ref,
		GDExtensionProductionRequestRefV1 ref, ProductionRequest *&out, RenderingDevice *&device) {
	out = nullptr;
	device = nullptr;
	const auto *frame = production_physical_frame;
	if (!frame || frame->registry != this || !frame->request) {
		return ERR_UNAUTHORIZED;
	}
	ProductionRequest *current = nullptr;
	RenderingDevice *rd = nullptr;
	const Error authenticated = production_physical_request_locked({ instance, frame->serial }, { instance, frame->request->serial }, current, rd, true);
	if (authenticated != OK) {
		return authenticated;
	}
	if (attachment_ref.registry_instance != instance || !attachment_ref.handle_serial || ref.registry_instance != instance || !ref.handle_serial) {
		return ERR_INVALID_DATA;
	}
	auto &attachment = *current->attachment;
	if (attachment_ref.handle_serial != attachment.serial) {
		return ERR_UNAUTHORIZED;
	}
	const auto &record = records[attachment.library];
	const auto &native = device_records[attachment.device];
	if (!record.producer_attachment_identity || attachment.held_device != rd || !native.session) {
		return ERR_INVALID_DATA;
	}
	if (!attachment.opened || record.close_error != OK) {
		return ERR_BUSY;
	}
	if (!rd || rd != RenderingDevice::get_singleton() || !rd->is_main_instance || !rd->native_immutable_is_render_thread()) {
		return ERR_UNAUTHORIZED;
	}
	uint32_t req_att_slot = UINT32_MAX;
	uint32_t req_idx = UINT32_MAX;
	if (production_serial_index_lookup_request(*this, ref.handle_serial, req_att_slot, req_idx) &&
			req_att_slot < RECORD_CAPACITY && production_attachments[req_att_slot] == &attachment &&
			attachment.requests && req_idx < attachment.quote.capacity.requests) {
		auto &target = attachment.requests[req_idx];
		if (target.serial == ref.handle_serial) {
			if (target.attachment != &attachment) {
				return ERR_INVALID_DATA;
			}
			if (target.cancelled || target.release_started) {
				return ERR_UNAVAILABLE;
			}
			out = &target;
			device = rd;
			return OK;
		}
	}
	return ERR_DOES_NOT_EXIST;
}

GDExtensionDeviceSessionResultV1 Registry::production_read_revision(ProductionPhysicalContextRef context, GDExtensionProductionRequestRefV1 ref, uint64_t *out_revision) {
	if (!window_aligned(out_revision)) {
		return window_result(ERR_INVALID_PARAMETER);
	}
	Lock lock(*this);
	ProductionRequest *request = nullptr;
	RenderingDevice *device = nullptr;
	const Error error = production_physical_request_locked(context, ref, request, device, false);
	if (error != OK) {
		return window_result(error);
	}
	// A borrow of the current original callback only. No owner control, native
	// observation, append permission, service credit or state is changed here.
	*out_revision = request->revision;
	return window_result(OK);
}

GDExtensionDeviceSessionResultV1 Registry::production_append(ProductionPhysicalContextRef context, GDExtensionProductionRequestRefV1 ref, uint64_t canonical, uint64_t revision, GDExtensionProductionAppendV1 *out) {
	if (!window_aligned(out)) {
		return window_result(ERR_INVALID_PARAMETER);
	}
	uint64_t begin = 0;
	{
		Lock lock(*this);
		ProductionRequest *request = nullptr;
		RenderingDevice *device = nullptr;
		const Error error = production_physical_request_locked(context, ref, request, device, true);
		if (error != OK) {
			*out = {};
			return window_result(error);
		}
		if (request->contract_version != 1) {
			return window_result(ERR_INVALID_DATA);
		}
		begin = request->operation.canonical_begin;
	}
	GDExtensionProductionAppendV2 value = {};
	const auto result = production_append_v2(context, ref, canonical >= begin ? canonical - begin : UINT64_MAX, revision, &value, 1);
	*out = production_legacy_projection(value, begin);
	if (value.abi.abi_version) {
		out->canonical_suboperation = canonical;
	}
	return result;
}

GDExtensionDeviceSessionResultV1 Registry::production_append_v2(ProductionPhysicalContextRef context, GDExtensionProductionRequestRefV1 ref, uint64_t ordinal, uint64_t revision, GDExtensionProductionAppendV2 *out, uint32_t expected_contract) {
	if (!window_aligned(out)) {
		return window_result(ERR_INVALID_PARAMETER);
	}
	Lock lock(*this);
	ProductionRequest *request = nullptr;
	RenderingDevice *device = nullptr;
	Error error = production_physical_request_locked(context, ref, request, device, true);
	if (error != OK) {
		return window_result(error);
	}
	if (request->contract_version != expected_contract) {
		return window_result(ERR_INVALID_DATA);
	}
	*out = {};
	out->abi = production_dto_abi<GDExtensionProductionAppendV2>();
	out->action_ordinal = ordinal;
	out->revision = request->revision;
	if (request->raster_reserved || revision != request->revision || request->next_action >= request->action_count || ordinal != request->next_action) {
		return out->cause = window_result(ERR_INVALID_DATA);
	}
	out->canonical_suboperation = request->actions[ordinal].declaration.canonical_suboperation;
	out->source_recipe_substep = request->actions[ordinal].declaration.source_recipe_substep;
	if (!device->_thread_safe_.try_lock()) {
		return out->cause = window_result(ERR_BUSY);
	}
	OriginalOperationIdentity identity{ request->operation.owner_request_nonce, request->attachment->library_generation, device_records[request->attachment->device].session, request->operation.record_generation, request->operation.canonical_begin, request->operation.canonical_end };
	++production_physical_frame->append_calls;
	const uint32_t first_graph = request->graph_count;
	const uint32_t action_index = request->next_action;
	auto &original_action = request->actions[action_index];
	auto &attempt = original_action.scene_attempt;
	if (original_action.scene_key_bound && !attempt.content.is_valid()) {
		device->_thread_safe_.unlock();
		return out->cause = window_result(ERR_UNAUTHORIZED);
	}
	if (attempt.content.is_valid()) {
		if (attempt.consumed || !production_physical_frame->scene_occurrence || request->attachment->scene_closed || attempt.occurrence != production_physical_frame->scene_occurrence || attempt.physical_frame != context.frame_serial) {
			device->_thread_safe_.unlock();
			return out->cause = window_result(ERR_UNAUTHORIZED);
		}
		if (!original_action.original_append_fact_serial && !serials.take(original_action.original_append_fact_serial)) {
			device->_thread_safe_.unlock();
			return out->cause = window_result(ERR_PARAMETER_RANGE_ERROR);
		}
		attempt.consumed = true; // Same original RT bridge; no other append can race.
	}
	const auto observed = production_record_effect_locked(*request, *device, action_index, identity);
	if (attempt.content.is_valid() && observed.state == CheckedRecordAppend::State::Rejected) {
		attempt.consumed = false; // Not issued: this original attempt may retry.
	}
	device->_thread_safe_.unlock();
	out->revision = request->revision;
	out->state = observed.state == CheckedRecordAppend::State::Appended ? GDEXTENSION_PRODUCTION_APPENDED_V1 : observed.state == CheckedRecordAppend::State::Rejected ? GDEXTENSION_PRODUCTION_REJECTED_V1
			: observed.state == CheckedRecordAppend::State::KnownPrefix																								  ? GDEXTENSION_PRODUCTION_KNOWN_PREFIX_V1
																																									  : GDEXTENSION_PRODUCTION_UNKNOWN_V1;
	out->first_graph_fact = first_graph;
	out->graph_fact_count = request->graph_count - first_graph;
	if (request->actions[action_index].declaration.action_kind == GDEXTENSION_PRODUCTION_UPLOAD_V1) {
		out->parent_bytes = request->actions[action_index].upload.bytes;
		out->recorded_bytes = request->actions[action_index].recorded_bytes;
	}
	out->cause = window_result(observed.error);
	request->control.output.append = *out;
	return out->cause;
}

GDExtensionDeviceSessionResultV1 Registry::production_append_phase_separated_v1(
		ProductionPhysicalContextRef context,
		GDExtensionProductionRequestRefV1 ref,
		uint32_t p_max_actions,
		AngeProductionAppendBatchResultV1 *r_result) {
	if (!window_aligned(r_result)) {
		return window_result(ERR_INVALID_PARAMETER);
	}
	*r_result = {};
	r_result->abi = { 1u, sizeof(AngeProductionAppendBatchResultV1), 0ull };

	Lock lock(*this);
	ProductionRequest *request = nullptr;
	RenderingDevice *device = nullptr;
	Error error = production_physical_request_locked(context, ref, request, device, true);
	if (error != OK) {
		return r_result->status = window_result(error);
	}
	if (request->contract_version != 2u || request->raster_reserved) {
		return r_result->status = window_result(ERR_INVALID_DATA);
	}
	if (p_max_actions == 0u || request->next_action >= request->action_count) {
		return r_result->status = window_result(OK);
	}
	const auto &att = *request->attachment;
	const uint32_t append_limit = production_frame_append_limit(att.scene_registration, att.scene_config.max_operations, att.quote.capacity.suboperations);
	if (production_physical_frame->append_calls >= append_limit) {
		return r_result->status = window_result(ERR_BUSY);
	}
	const uint32_t remaining_budget = append_limit - production_physical_frame->append_calls;
	const uint32_t target_end = request->next_action + MIN(MIN(p_max_actions, request->action_count - request->next_action), remaining_budget);

	if (!device->_thread_safe_.try_lock()) {
		return r_result->status = window_result(ERR_BUSY);
	}
	MutexScopeUnlock<Mutex> rd_unlock(device->_thread_safe_);

	OriginalOperationIdentity identity{
		request->operation.owner_request_nonce,
		request->attachment->library_generation,
		device_records[request->attachment->device].session,
		request->operation.record_generation,
		request->operation.canonical_begin,
		request->operation.canonical_end
	};
	CheckedRecordAppend id_probe;
	if (const Error id_err = bind_checked_record_append(id_probe, identity); id_err != OK) {
		return r_result->status = window_result(id_err);
	}
	if (request->attachment->held_device != device || request->capture_inflight || request->effects_pending ||
			request->source_device_lost || device->production_recording_request || device->render_thread_id != Thread::get_caller_id()) {
		return r_result->status = window_result(ERR_UNAUTHORIZED);
	}

	auto update_control_append = [&](uint32_t p_ordinal, uint32_t p_first_graph, uint32_t p_graph_count, const CheckedRecordAppend &p_obs) {
		GDExtensionProductionAppendV2 appended = {};
		appended.abi = production_dto_abi<GDExtensionProductionAppendV2>();
		appended.action_ordinal = p_ordinal;
		appended.canonical_suboperation = request->actions[p_ordinal].declaration.canonical_suboperation;
		appended.source_recipe_substep = request->actions[p_ordinal].declaration.source_recipe_substep;
		appended.revision = request->revision;
		appended.state = p_obs.state == CheckedRecordAppend::State::Appended ? GDEXTENSION_PRODUCTION_APPENDED_V1
				: p_obs.state == CheckedRecordAppend::State::Rejected		 ? GDEXTENSION_PRODUCTION_REJECTED_V1
				: p_obs.state == CheckedRecordAppend::State::KnownPrefix	 ? GDEXTENSION_PRODUCTION_KNOWN_PREFIX_V1
																			 : GDEXTENSION_PRODUCTION_UNKNOWN_V1;
		appended.first_graph_fact = p_first_graph;
		appended.graph_fact_count = p_graph_count;
		if (request->actions[p_ordinal].declaration.action_kind == GDEXTENSION_PRODUCTION_UPLOAD_V1) {
			appended.parent_bytes = request->actions[p_ordinal].upload.bytes;
			appended.recorded_bytes = request->actions[p_ordinal].recorded_bytes;
		}
		appended.cause = window_result(p_obs.error);
		request->control.output.append = appended;
	};

	auto run_single_sequential = [&](uint32_t p_idx, bool &r_continue) -> GDExtensionDeviceSessionResultV1 {
		r_continue = false;
		const uint32_t first_graph = request->graph_count;
		auto &original_action = request->actions[p_idx];
		auto &attempt = original_action.scene_attempt;
		if (original_action.scene_key_bound && !attempt.content.is_valid()) {
			return window_result(ERR_UNAUTHORIZED);
		}
		if (attempt.content.is_valid()) {
			if (attempt.consumed || !production_physical_frame->scene_occurrence || request->attachment->scene_closed ||
					attempt.occurrence != production_physical_frame->scene_occurrence || attempt.physical_frame != context.frame_serial) {
				return window_result(ERR_UNAUTHORIZED);
			}
			if (!original_action.original_append_fact_serial && !serials.take(original_action.original_append_fact_serial)) {
				return window_result(ERR_PARAMETER_RANGE_ERROR);
			}
			attempt.consumed = true;
		}
		++production_physical_frame->append_calls;
		const bool was_open = request->compute_list_open;
		const auto observed = production_record_effect_locked(*request, *device, p_idx, identity);
		if (attempt.content.is_valid() && observed.state == CheckedRecordAppend::State::Rejected) {
			attempt.consumed = false;
		}
		if (!was_open && original_action.declaration.action_kind == GDEXTENSION_PRODUCTION_DISPATCH_V1 &&
				observed.state != CheckedRecordAppend::State::Rejected) {
			++r_result->encoder_switches;
		}
		update_control_append(p_idx, first_graph, request->graph_count - first_graph, observed);
		if (observed.state == CheckedRecordAppend::State::Appended && observed.error == OK) {
			++r_result->actions_appended;
			r_continue = true;
		}
		return window_result(observed.error);
	};

	auto range_end = [](uint64_t p_offset, uint64_t p_bytes) -> uint64_t {
		return p_bytes > UINT64_MAX - p_offset ? UINT64_MAX : p_offset + p_bytes;
	};
	auto is_write_access = [](uint32_t p_access) -> bool {
		return p_access == GDEXTENSION_PRODUCTION_WRITE_V1 ||
				p_access == GDEXTENSION_PRODUCTION_READ_WRITE_V1 ||
				p_access == GDEXTENSION_PRODUCTION_ATOMIC_V1;
	};
	auto is_read_access = [](uint32_t p_access) -> bool {
		return p_access == GDEXTENSION_PRODUCTION_READ_V1 ||
				p_access == GDEXTENSION_PRODUCTION_READ_WRITE_V1 ||
				p_access == GDEXTENSION_PRODUCTION_ATOMIC_V1;
	};
	auto spans_overlap = [](const ProductionResourceSlot::HazardSpan *p_spans, uint32_t p_count, uint64_t p_begin, uint64_t p_end) -> bool {
		for (uint32_t i = 0; i < p_count; ++i) {
			if (p_spans[i].begin < p_end && p_begin < p_spans[i].end) {
				return true;
			}
			if (p_spans[i].begin >= p_end) {
				break;
			}
		}
		return false;
	};
	auto record_span = [](uint32_t &r_epoch, uint32_t &r_count, ProductionResourceSlot::HazardSpan *p_spans, uint32_t p_epoch, uint64_t p_begin, uint64_t p_end) {
		if (r_epoch != p_epoch || r_count == 0) {
			r_epoch = p_epoch;
			r_count = 1;
			p_spans[0] = { p_begin, p_end };
			return;
		}
		uint32_t first = 0;
		while (first < r_count && p_spans[first].end < p_begin) {
			++first;
		}
		uint32_t last = first;
		uint64_t merged_begin = p_begin;
		uint64_t merged_end = p_end;
		while (last < r_count && p_spans[last].begin <= merged_end) {
			if (p_spans[last].begin < merged_begin) {
				merged_begin = p_spans[last].begin;
			}
			if (p_spans[last].end > merged_end) {
				merged_end = p_spans[last].end;
			}
			++last;
		}
		const uint32_t merged_removed = last - first;
		if (merged_removed > 0) {
			p_spans[first] = { merged_begin, merged_end };
			if (merged_removed > 1) {
				const uint32_t tail = r_count - last;
				for (uint32_t i = 0; i < tail; ++i) {
					p_spans[first + 1 + i] = p_spans[last + i];
				}
				r_count -= (merged_removed - 1);
			}
			return;
		}
		if (r_count < ProductionResourceSlot::MAX_HAZARD_SPANS) {
			for (uint32_t i = r_count; i > first; --i) {
				p_spans[i] = p_spans[i - 1];
			}
			p_spans[first] = { merged_begin, merged_end };
			++r_count;
			return;
		}
		p_spans[0] = { MIN(p_spans[0].begin, merged_begin), MAX(p_spans[r_count - 1].end, merged_end) };
		r_count = 1;
	};

	struct CompactRangeNode {
		uint64_t begin;
		uint64_t end;
		uint32_t next;
	};
	struct CompactRangeList {
		uint32_t epoch = 0;
		uint32_t count = 0;
		uint64_t b0 = 0;
		uint64_t e0 = 0;
		uint32_t head = UINT32_MAX;

		_FORCE_INLINE_ bool overlaps(uint32_t p_epoch, uint64_t p_begin, uint64_t p_end, const CompactRangeNode *p_pool) const {
			if (epoch != p_epoch || count == 0u || p_begin >= p_end) {
				return false;
			}
			if (b0 < p_end && p_begin < e0) {
				return true;
			}
			if (count > 1u && count != UINT32_MAX) {
				for (uint32_t idx = head; idx != UINT32_MAX; idx = p_pool[idx].next) {
					if (p_pool[idx].begin < p_end && p_begin < p_pool[idx].end) {
						return true;
					}
				}
			}
			return false;
		}
		void record(uint32_t p_epoch, uint64_t p_begin, uint64_t p_end, LocalVector<CompactRangeNode> &r_pool) {
			if (p_begin >= p_end) {
				return;
			}
			if (epoch != p_epoch || count == 0u) {
				epoch = p_epoch;
				count = 1u;
				b0 = p_begin;
				e0 = p_end;
				head = UINT32_MAX;
				return;
			}
			if (count == UINT32_MAX) {
				if (p_begin < b0) {
					b0 = p_begin;
				}
				if (p_end > e0) {
					e0 = p_end;
				}
				return;
			}
			if (p_begin <= e0 && b0 <= p_end) {
				if (p_begin < b0) {
					b0 = p_begin;
				}
				if (p_end > e0) {
					e0 = p_end;
				}
				return;
			}
			for (uint32_t idx = head; idx != UINT32_MAX; idx = r_pool[idx].next) {
				auto &n = r_pool[idx];
				if (p_begin <= n.end && n.begin <= p_end) {
					if (p_begin < n.begin) {
						n.begin = p_begin;
					}
					if (p_end > n.end) {
						n.end = p_end;
					}
					return;
				}
			}
			constexpr uint32_t MAX_EXACT_RANGES = 32u;
			if (count >= MAX_EXACT_RANGES) {
				uint64_t mb = MIN(b0, p_begin);
				uint64_t me = MAX(e0, p_end);
				for (uint32_t idx = head; idx != UINT32_MAX; idx = r_pool[idx].next) {
					if (r_pool[idx].begin < mb) {
						mb = r_pool[idx].begin;
					}
					if (r_pool[idx].end > me) {
						me = r_pool[idx].end;
					}
				}
				b0 = mb;
				e0 = me;
				head = UINT32_MAX;
				count = UINT32_MAX;
				return;
			}
			const uint32_t new_idx = r_pool.size();
			r_pool.push_back({ p_begin, p_end, head });
			head = new_idx;
			++count;
		}
	};
	struct WaveSpanNode {
		uint64_t begin;
		uint64_t end;
		uint32_t level;
		uint32_t next;
	};
	struct WaveSpanList {
		uint32_t epoch = 0;
		uint32_t count = 0;
		uint64_t b0 = 0;
		uint64_t e0 = 0;
		uint32_t l0 = 0;
		uint32_t head = UINT32_MAX;

		_FORCE_INLINE_ int32_t max_overlap_level(uint32_t p_epoch, uint64_t p_begin, uint64_t p_end, const WaveSpanNode *p_pool) const {
			if (epoch != p_epoch || count == 0u || p_begin >= p_end) {
				return -1;
			}
			int32_t best = -1;
			if (b0 < p_end && p_begin < e0) {
				best = int32_t(l0);
			}
			if (count > 1u && count != UINT32_MAX) {
				for (uint32_t idx = head; idx != UINT32_MAX; idx = p_pool[idx].next) {
					const auto &n = p_pool[idx];
					if (n.begin < p_end && p_begin < n.end && int32_t(n.level) > best) {
						best = int32_t(n.level);
					}
				}
			}
			return best;
		}
		void record(uint32_t p_epoch, uint64_t p_begin, uint64_t p_end, uint32_t p_level, LocalVector<WaveSpanNode> &r_pool) {
			if (p_begin >= p_end) {
				return;
			}
			if (epoch != p_epoch || count == 0u) {
				epoch = p_epoch;
				count = 1u;
				b0 = p_begin;
				e0 = p_end;
				l0 = p_level;
				head = UINT32_MAX;
				return;
			}
			if (count == UINT32_MAX) {
				if (p_begin < b0) {
					b0 = p_begin;
				}
				if (p_end > e0) {
					e0 = p_end;
				}
				if (p_level > l0) {
					l0 = p_level;
				}
				return;
			}
			if (b0 == p_begin && e0 == p_end) {
				if (p_level > l0) {
					l0 = p_level;
				}
				return;
			}
			if ((p_begin <= b0 && p_end >= e0 && p_level >= l0) ||
					(p_level == l0 && p_begin <= e0 && b0 <= p_end)) {
				if (p_begin < b0) {
					b0 = p_begin;
				}
				if (p_end > e0) {
					e0 = p_end;
				}
				if (p_level > l0) {
					l0 = p_level;
				}
				return;
			}
			for (uint32_t idx = head; idx != UINT32_MAX; idx = r_pool[idx].next) {
				auto &n = r_pool[idx];
				if (n.begin == p_begin && n.end == p_end) {
					if (p_level > n.level) {
						n.level = p_level;
					}
					return;
				}
				if ((p_begin <= n.begin && p_end >= n.end && p_level >= n.level) ||
						(p_level == n.level && p_begin <= n.end && n.begin <= p_end)) {
					if (p_begin < n.begin) {
						n.begin = p_begin;
					}
					if (p_end > n.end) {
						n.end = p_end;
					}
					if (p_level > n.level) {
						n.level = p_level;
					}
					return;
				}
			}
			constexpr uint32_t MAX_EXACT_SPANS = 32u;
			if (count >= MAX_EXACT_SPANS) {
				uint64_t mb = MIN(b0, p_begin);
				uint64_t me = MAX(e0, p_end);
				uint32_t ml = MAX(l0, p_level);
				for (uint32_t idx = head; idx != UINT32_MAX; idx = r_pool[idx].next) {
					const auto &n = r_pool[idx];
					if (n.begin < mb) {
						mb = n.begin;
					}
					if (n.end > me) {
						me = n.end;
					}
					if (n.level > ml) {
						ml = n.level;
					}
				}
				b0 = mb;
				e0 = me;
				l0 = ml;
				head = UINT32_MAX;
				count = UINT32_MAX;
				return;
			}
			const uint32_t new_idx = r_pool.size();
			r_pool.push_back({ p_begin, p_end, p_level, head });
			head = new_idx;
			++count;
		}
	};
	struct WaveSlot {
		WaveSpanList dw;
		WaveSpanList dr;
	};
	struct BatchActionExec {
		CheckedRecordAppend observed;
		uint32_t seg_offset = 0;
		uint32_t seg_count = 0;
		uint32_t first_graph = 0;
		uint32_t graph_count = 0;
		uint64_t recorded_bytes = 0;
		bool executed = false;
		bool handle_preverified = false;
	};
	static thread_local LocalVector<CompactRangeList> tls_rw_hazards;
	static thread_local LocalVector<CompactRangeList> tls_rb_hazards;
	static thread_local LocalVector<CompactRangeNode> tls_range_pool;
	static thread_local LocalVector<uint32_t> tls_tc_epoch;
	static thread_local LocalVector<RenderingDevice::Buffer *> tls_slot_buffers;
	static thread_local LocalVector<uint32_t> tls_set_checked_epoch;
	struct PipeRidCacheEntry {
		uint32_t epoch = 0u;
		uint64_t rid = 0ull;
		RenderingDevice::ComputePipeline *ptr = nullptr;
	};
	struct UsRidCacheEntry {
		uint32_t epoch = 0u;
		uint64_t rid = 0ull;
		RenderingDevice::UniformSet *ptr = nullptr;
	};
	static constexpr uint32_t kPipeRidCacheMask = 63u;
	static constexpr uint32_t kUsRidCacheMask = 1023u;
	static thread_local LocalVector<PipeRidCacheEntry> tls_pipe_rid_cache;
	static thread_local LocalVector<UsRidCacheEntry> tls_us_rid_cache;
	if (unlikely(tls_pipe_rid_cache.size() != 64u)) {
		tls_pipe_rid_cache.resize(64u);
		tls_us_rid_cache.resize(1024u);
	}
	static thread_local LocalVector<uint32_t> tls_slot_pipe_epoch;
	static thread_local LocalVector<RenderingDevice::ComputePipeline *> tls_slot_pipelines;
	static thread_local LocalVector<uint32_t> tls_slot_us_epoch;
	static thread_local LocalVector<RenderingDevice::UniformSet *> tls_slot_uniform_sets;
	static thread_local LocalVector<WaveSlot> tls_wave_slots;
	static thread_local LocalVector<WaveSpanNode> tls_wave_pool;
	static thread_local LocalVector<uint32_t> tls_disp_levels;
	static thread_local LocalVector<uint32_t> tls_level_counts;
	static thread_local LocalVector<uint32_t> tls_level_offsets;
	static thread_local LocalVector<uint32_t> tls_sched_dispatches;
	static thread_local LocalVector<uint32_t> tls_sched_levels;
	static thread_local LocalVector<uint64_t> tls_sched_pipes;
	static thread_local uint32_t tls_hazard_epoch = 0;
	static thread_local uint32_t tls_wave_epoch = 0;
	struct CompactDispUse {
		uint32_t cslot;
		uint8_t rw_flags;
		uint64_t begin;
		uint64_t end;
	};
	struct CompactDispUseRange {
		uint32_t first;
		uint32_t count;
		bool valid;
	};
	static thread_local LocalVector<uint32_t> tls_uploads;
	static thread_local LocalVector<uint32_t> tls_dispatches;
	static thread_local LocalVector<uint32_t> tls_readbacks;
	static thread_local LocalVector<CompactDispUse> tls_disp_uses;
	static thread_local LocalVector<CompactDispUseRange> tls_disp_use_ranges;
	static thread_local LocalVector<BatchActionExec> tls_exec;
	static thread_local LocalVector<BufferUploadSourceSegment> tls_segments;
	static thread_local LocalVector<BufferUploadSourceSegment> tls_scratch_segs;

	const uint32_t *canonical_slots_ptr = nullptr;
	uint32_t canonical_slots_count = 0u;
	auto canonical_slot = [&](uint32_t p_slot) -> uint32_t {
		if (likely(canonical_slots_ptr != nullptr && p_slot < canonical_slots_count)) {
			return canonical_slots_ptr[p_slot];
		}
		const uint32_t c = request->resources[p_slot].hazard_canonical_slot;
		return c < request->resource_count ? c : p_slot;
	};

	auto is_phase_separable = [&](uint32_t p_idx) -> bool {
		const auto &act = request->actions[p_idx];
		if (!act.prepared || act.scene_key_bound || act.scene_attempt.content.is_valid() ||
				act.output_plan_prepared || act.output_source_prepared || act.output_root) {
			return false;
		}
		const uint32_t kind = act.declaration.action_kind;
		if (kind == GDEXTENSION_PRODUCTION_UPLOAD_V1) {
			return act.recorded_bytes == 0;
		}
		if (kind == GDEXTENSION_PRODUCTION_DISPATCH_V1) {
			return true;
		}
		if (kind == GDEXTENSION_PRODUCTION_READBACK_V1) {
			if (act.readback_slot >= request->readback_count) {
				return false;
			}
			const auto &decl = request->readbacks[act.readback_slot].declaration;
			if (decl.source_kind == GDEXTENSION_PRODUCTION_READBACK_NATIVE_OUTPUT_GUARD_V1 ||
					decl.resource_slot >= request->resource_count ||
					request->resources[decl.resource_slot].output_alias_prepared ||
					decl.byte_offset > UINT32_MAX || decl.byte_size > UINT32_MAX) {
				return false;
			}
			return true;
		}
		return false;
	};

	uint32_t last_upload_in_batch = 0u;
	bool has_any_upload_in_batch = false;
	uint32_t last_dispatch_in_batch = 0u;
	bool has_any_dispatch_in_batch = false;
	for (uint32_t i = request->next_action; i < target_end; ++i) {
#if defined(__GNUC__) || defined(__clang__)
		if (i + 4u < target_end) {
			__builtin_prefetch(&request->actions[i + 4u], 0, 1);
		}
#endif
		const uint32_t k = request->actions[i].declaration.action_kind;
		if (k == GDEXTENSION_PRODUCTION_UPLOAD_V1) {
			last_upload_in_batch = i;
			has_any_upload_in_batch = true;
		} else if (k == GDEXTENSION_PRODUCTION_DISPATCH_V1) {
			last_dispatch_in_batch = i;
			has_any_dispatch_in_batch = true;
		}
	}

	bool incoming_validated = false;
	while (request->next_action < target_end) {
		const uint32_t win_begin = request->next_action;
		if (production_native_camera_prefix_locked(*request, *device, win_begin) || !is_phase_separable(win_begin)) {
			bool cont = false;
			const auto seq_res = run_single_sequential(win_begin, cont);
			if (!cont) {
				return r_result->status = seq_res;
			}
			continue;
		}

		if (const Error freeze_err = production_freeze_rd_locked(*request, device); freeze_err != OK) {
			return r_result->status = window_result(freeze_err);
		}
		if (!incoming_validated) {
			if (const Error inc_err = production_incoming_readbacks_validate_locked(*request, *device, win_begin); inc_err != OK) {
				return r_result->status = window_result(inc_err);
			}
			incoming_validated = true;
		}
		if (request->segment.segment != request->acknowledged_segment && !production_native_batch_frame_locked(*request)) {
			return r_result->status = window_result(ERR_BUSY);
		}
		if (device->draw_list.active || device->raytracing_list.active ||
				device->compute_list.active != request->compute_list_open || device->_recording_error() != OK) {
			return r_result->status = window_result(ERR_BUSY);
		}

		// Populate or verify whole-table static resource validation cache + canonical RID slots.
		auto &val_cache = device->production_resource_validation_cache;
		val_cache.rid_index_active = false;
		const uint64_t active_frame_serial = production_physical_frame_serial();
		const uint64_t current_permission_epoch = resource_permission_epoch.load(std::memory_order_acquire);
		const uint64_t anchor = request->native_staged_anchor;
		const uint8_t current_anchor_output_state = anchor < request->action_count ? uint8_t(request->actions[anchor].output_state) : 0u;
		const bool val_cache_hit = active_frame_serial != 0 &&
				val_cache.valid &&
				val_cache.request == request &&
				val_cache.request_serial == request->serial &&
				val_cache.frame_serial == active_frame_serial &&
				val_cache.permission_epoch == current_permission_epoch &&
				val_cache.anchor_ordinal == anchor &&
				val_cache.anchor_output_state == current_anchor_output_state &&
				!val_cache.prepared_upload_before_acquire &&
				val_cache.resource_count == request->resource_count;
		if (!val_cache_hit) {
			// Single-pass inline population of val_cache + hazard_canonical_slot when all slots
			// pass the static permission check, avoiding a sequential fallback on action 0 (seq=1 -> seq=0).
			bool inline_pop_ok = false;
			const auto &first_act = request->actions[win_begin];
			const bool prepared_upload_before_acquire = request->contract_version == 2 &&
					request->native_prepared_executor && request->native_static_sealed &&
					first_act.prepared && first_act.declaration.action_kind == GDEXTENSION_PRODUCTION_UPLOAD_V1 &&
					win_begin < anchor && anchor < request->action_count &&
					request->actions[anchor].output_plan_prepared &&
					request->actions[anchor].output_state == ProductionActionCell::OutputState::UNBOUND;
			if (likely(active_frame_serial != 0 && request->frozen && request->resource_count >= 16u && !prepared_upload_before_acquire)) {
				const uint32_t res_count = request->resource_count;
				uint32_t table_cap = 64u;
				const uint64_t target_cap = uint64_t(res_count) * 2u + 256u;
				while (uint64_t(table_cap) < target_cap && table_cap <= (1u << 24)) {
					table_cap <<= 1;
				}
				if (uint64_t(table_cap) >= target_cap) {
					val_cache.invalidate();
					val_cache.index_dependent_slots.clear();
					val_cache.canonical_slots.resize_uninitialized(res_count);
					uint32_t *canon_out = val_cache.canonical_slots.ptr();
					val_cache.rid_to_slot.resize(table_cap);
					auto *table_ptr = val_cache.rid_to_slot.ptr();
					for (uint32_t i = 0; i < table_cap; ++i) {
						table_ptr[i] = RenderingDevice::ProductionResourceValidationCache::SlotEntry{};
					}
					const uint32_t mask = table_cap - 1u;
					val_cache.rid_mask = mask;
					const uint32_t max_entries = (table_cap * 3u) / 4u;
					uint32_t inserted = 0u;
					const uint64_t req_serial = request->serial;
					ProductionResourceSlot *res_ptr = request->resources;
					bool ok = true;
					auto insert_rid = [&](uint64_t rid_id, uint32_t slot_index, bool match_primary) -> uint32_t {
						uint64_t h = rid_id;
						h ^= h >> 33;
						h *= 0xff51afd7ed558ccdULL;
						h ^= h >> 33;
						uint32_t pos = uint32_t(h) & mask;
						uint32_t first_slot = slot_index;
						while (table_ptr[pos].rid_id != 0) {
							if (match_primary && table_ptr[pos].rid_id == rid_id) {
								const uint32_t cand = table_ptr[pos].slot_index;
								if (cand < first_slot && res_ptr[cand].primary.get_id() == rid_id) {
									first_slot = cand;
								}
							}
							pos = (pos + 1u) & mask;
						}
						table_ptr[pos].rid_id = rid_id;
						table_ptr[pos].slot_index = slot_index;
						++inserted;
						return first_slot;
					};
					const bool check_pred_view = request->ever_had_output_predecessor;
					for (uint32_t i = 0; i < res_count; ++i) {
#if defined(__GNUC__) || defined(__clang__)
						if (i + 8u < res_count) {
							const uint8_t *r8 = reinterpret_cast<const uint8_t *>(&res_ptr[i + 8u]);
							__builtin_prefetch(r8, 0, 1);
							__builtin_prefetch(r8 + 128, 0, 1);
						}
						if (i + 4u < res_count) {
							const auto &u4 = res_ptr[i + 4u].uses[0];
							if (likely(u4.physical != nullptr)) {
								__builtin_prefetch(u4.physical, 0, 1);
							}
							if (u4.previous != nullptr) {
								__builtin_prefetch(u4.previous, 0, 1);
							}
							if (u4.next != nullptr) {
								__builtin_prefetch(u4.next, 0, 1);
							}
						}
#endif
						auto &resource = res_ptr[i];
						resource.hazard_canonical_slot = i;
						canon_out[i] = i;
						if (unlikely(resource.declaration.resource_kind == GDEXTENSION_PRODUCTION_OUTPUT_METADATA_V1)) {
							continue;
						}
						if (unlikely(resource.output_guard_readonly ||
									(check_pred_view && !resource.output_predecessor_view.is_empty()) ||
									resource.output_alias_prepared ||
									resource.output_set_deferred ||
									!resource.imported)) {
							ok = false;
							break;
						}
						const uint64_t prid = resource.primary.get_id();
						bool p_ok = false;
						for (uint32_t u = 0; u < resource.use_count; ++u) {
							const auto &use = resource.uses[u];
							if (likely(use.rid == prid && use.request == request && use.request_serial == req_serial &&
										use.same_physical() && use.linked() && !use.physical->use_closed.load(std::memory_order_relaxed))) {
								p_ok = true;
								break;
							}
						}
						if (unlikely(!p_ok)) {
							ok = false;
							break;
						}
						const uint64_t srid = resource.secondary.get_id();
						const bool has_distinct_sec = (srid != 0ull && srid != prid);
						if (unlikely(has_distinct_sec)) {
							bool s_ok = false;
							for (uint32_t u = 0; u < resource.use_count; ++u) {
								const auto &use = resource.uses[u];
								if (use.rid == srid && use.request == request && use.request_serial == req_serial &&
										use.same_physical() && use.linked() && !use.physical->use_closed.load(std::memory_order_relaxed)) {
									s_ok = true;
									break;
								}
							}
							if (unlikely(!s_ok)) {
								ok = false;
								break;
							}
						}
						if (unlikely(inserted + (has_distinct_sec ? 2u : 1u) > max_entries)) {
							ok = false;
							break;
						}
						if (likely(prid != 0ull)) {
							const uint32_t canon = insert_rid(prid, i, true);
							resource.hazard_canonical_slot = canon;
							canon_out[i] = canon;
						}
						if (unlikely(has_distinct_sec)) {
							insert_rid(srid, i, false);
						}
					}
					if (likely(ok)) {
						val_cache.request = request;
						val_cache.request_serial = req_serial;
						val_cache.frame_serial = active_frame_serial;
						val_cache.permission_epoch = current_permission_epoch;
						val_cache.anchor_ordinal = anchor;
						val_cache.anchor_output_state = current_anchor_output_state;
						val_cache.prepared_upload_before_acquire = false;
						val_cache.resource_count = res_count;
						val_cache.valid = true;
						val_cache.rid_index_valid = true;
						inline_pop_ok = true;
					} else {
						val_cache.invalidate();
					}
				}
			}
			if (unlikely(!inline_pop_ok)) {
				// Fall back to sequential execution for index-dependent, output-guarded, or error cases.
				bool cont = false;
				const auto seq_res = run_single_sequential(win_begin, cont);
				if (!cont) {
					return r_result->status = seq_res;
				}
				continue;
			}
		}
		if (!val_cache.index_dependent_slots.is_empty()) {
			bool cont = false;
			const auto seq_res = run_single_sequential(win_begin, cont);
			if (!cont) {
				return r_result->status = seq_res;
			}
			continue;
		}
		if (likely(val_cache.canonical_slots.size() == request->resource_count)) {
			canonical_slots_ptr = val_cache.canonical_slots.ptr();
			canonical_slots_count = request->resource_count;
		} else {
			canonical_slots_ptr = nullptr;
			canonical_slots_count = 0u;
		}

		// Build maximal hazard-free phase-separated window [win_begin .. win_end).
		if (tls_tc_epoch.size() < request->resource_count) {
			const uint32_t prev_sz = tls_tc_epoch.size();
			tls_tc_epoch.resize(request->resource_count);
			tls_slot_buffers.resize(request->resource_count);
			tls_set_checked_epoch.resize(request->resource_count);
			tls_slot_pipe_epoch.resize(request->resource_count);
			tls_slot_pipelines.resize(request->resource_count);
			tls_slot_us_epoch.resize(request->resource_count);
			tls_slot_uniform_sets.resize(request->resource_count);
			for (uint32_t r = prev_sz; r < request->resource_count; ++r) {
				tls_tc_epoch[r] = 0u;
				tls_slot_buffers[r] = nullptr;
				tls_set_checked_epoch[r] = 0u;
				tls_slot_pipe_epoch[r] = 0u;
				tls_slot_pipelines[r] = nullptr;
				tls_slot_us_epoch[r] = 0u;
				tls_slot_uniform_sets[r] = nullptr;
			}
		}
		if (tls_rw_hazards.size() < request->resource_count) {
			tls_rw_hazards.resize(request->resource_count);
		}
		if (tls_rb_hazards.size() < request->resource_count) {
			tls_rb_hazards.resize(request->resource_count);
		}
		if (++tls_hazard_epoch == 0u) {
			for (uint32_t r = 0; r < tls_rw_hazards.size(); ++r) {
				tls_rw_hazards[r].epoch = 0u;
				tls_rw_hazards[r].count = 0u;
			}
			for (uint32_t r = 0; r < tls_rb_hazards.size(); ++r) {
				tls_rb_hazards[r].epoch = 0u;
				tls_rb_hazards[r].count = 0u;
			}
			std::memset(tls_tc_epoch.ptr(), 0, sizeof(uint32_t) * tls_tc_epoch.size());
			std::memset(tls_set_checked_epoch.ptr(), 0, sizeof(uint32_t) * tls_set_checked_epoch.size());
			std::memset(tls_slot_pipe_epoch.ptr(), 0, sizeof(uint32_t) * tls_slot_pipe_epoch.size());
			std::memset(tls_slot_us_epoch.ptr(), 0, sizeof(uint32_t) * tls_slot_us_epoch.size());
			for (auto &e : tls_pipe_rid_cache) {
				e.epoch = 0u;
			}
			for (auto &e : tls_us_rid_cache) {
				e.epoch = 0u;
			}
			tls_hazard_epoch = 1u;
		}
		const uint32_t hz_epoch = tls_hazard_epoch;
		tls_range_pool.clear();
		tls_uploads.clear();
		tls_dispatches.clear();
		tls_readbacks.clear();
		tls_disp_uses.clear();
		tls_disp_use_ranges.clear();

		// Transfer worker staging guard + single-pass storage pre-validation state.
		bool transfer_effect_entered = false;
		bool any_transfer_staged = false;
		auto finish_transfer_staging = [&]() {
			if (!any_transfer_staged) {
				return;
			}
			for (uint32_t r = 0; r < request->resource_count; ++r) {
				auto &resource = request->resources[r];
				if (resource.transfer_staged) {
					if (!transfer_effect_entered) {
						if (resource.transfer_pending) {
							resource.transfer_pending = false;
							--request->pending_resource_transfer_count;
						}
					}
					resource.transfer_staged = false;
				}
			}
			any_transfer_staged = false;
		};
		struct TransferGuard {
			decltype(finish_transfer_staging) &fn;
			~TransferGuard() { fn(); }
		} transfer_guard{ finish_transfer_staging };

		bool any_retiring_or_invalid_storage = false;
		bool any_immutable_held_storage = false;
		bool any_record_ring_in_window = false;
#if defined(TESTS_ENABLED) && defined(MODULE_SKINNED_MESH_CAPTURE_TESTS_ENABLED)
		const bool allow_direct_rd_fast = false;
#else
		const bool allow_direct_rd_fast = true;
#endif
		const bool check_transfer_workers = device->transfer_worker_pool_size > 0;
		const bool check_storage_in_window = check_transfer_workers || allow_direct_rd_fast;
		uint32_t *tc_epoch_ptr = tls_tc_epoch.ptr();
		RenderingDevice::Buffer **slot_buf_ptr = tls_slot_buffers.ptr();
		uint32_t *set_checked_ptr = tls_set_checked_epoch.ptr();
		auto check_window_storage_resource = [&](uint32_t resource_slot, uint64_t act_ordinal) -> Error {
			if (unlikely(resource_slot >= request->resource_count)) {
				return OK;
			}
			if (likely(tc_epoch_ptr[resource_slot] == hz_epoch)) {
				return OK;
			}
			auto &resource = request->resources[resource_slot];
			if (unlikely(resource.declaration.resource_kind != GDEXTENSION_PRODUCTION_STORAGE_V1)) {
				tc_epoch_ptr[resource_slot] = hz_epoch;
				slot_buf_ptr[resource_slot] = nullptr;
				return OK;
			}
			const uint32_t cslot = canonical_slot(resource_slot);
			RenderingDevice::Buffer *buffer = nullptr;
			if (cslot != resource_slot && tc_epoch_ptr[cslot] == hz_epoch) {
				buffer = slot_buf_ptr[cslot];
				slot_buf_ptr[resource_slot] = buffer;
				if (likely(!check_transfer_workers || !buffer || buffer->transfer_worker_index < 0)) {
					tc_epoch_ptr[resource_slot] = hz_epoch;
					return OK;
				}
			} else {
				buffer = device->storage_buffer_owner.get_or_null(resource.primary);
				if (unlikely(!buffer)) {
					buffer = device->_get_buffer_from_owner(resource.primary);
				}
				slot_buf_ptr[resource_slot] = buffer;
				if (cslot != resource_slot) {
					slot_buf_ptr[cslot] = buffer;
					tc_epoch_ptr[cslot] = hz_epoch;
				}
				if (unlikely(!buffer || !buffer->driver_id || buffer->native_immutable_retire_requested)) {
					any_retiring_or_invalid_storage = true;
				} else if (unlikely(buffer->native_immutable_holds != 0u)) {
					any_immutable_held_storage = true;
				}
			}
			if (unlikely(check_transfer_workers && !resource.transfer_staged && buffer && buffer->transfer_worker_index >= 0)) {
				const uint32_t worker_index = uint32_t(buffer->transfer_worker_index);
				if (worker_index >= device->transfer_worker_pool_size || !device->transfer_worker_pool[worker_index]->operations_mutex.try_lock()) {
					return ERR_BUSY;
				}
				const bool already_returned = device->transfer_worker_pool[worker_index]->operations_processed >= buffer->transfer_worker_operation;
				device->transfer_worker_pool[worker_index]->operations_mutex.unlock();
				if (already_returned) {
					tc_epoch_ptr[resource_slot] = hz_epoch;
					return OK;
				}
				const bool was_pending = resource.transfer_pending;
				resource.transfer_staged = !was_pending;
				if (resource.transfer_staged) {
					any_transfer_staged = true;
				}
				request->ever_had_transfer = true;
				resource.transfer_worker = worker_index;
				resource.transfer_operation = buffer->transfer_worker_operation;
				resource.transfer_action_ordinal = act_ordinal;
				resource.transfer_pending = true;
				if (!was_pending) {
					++request->pending_resource_transfer_count;
				}
			}
			tc_epoch_ptr[resource_slot] = hz_epoch;
			return OK;
		};

		bool window_valid = true;
		bool any_unverified_dispatch = false;
		bool transfer_busy = false;
		const bool req_frozen = request->frozen;
		uint32_t win_end = win_begin;
		for (uint32_t i = win_begin; i < target_end; ++i) {
#if defined(__GNUC__) || defined(__clang__)
			if (i + 4u < target_end) {
				__builtin_prefetch(&request->actions[i + 4u], 0, 1);
			}
#endif
			if (unlikely(!is_phase_separable(i))) {
				break;
			}
			const auto &act = request->actions[i];
			const uint32_t kind = act.declaration.action_kind;
			if (kind == GDEXTENSION_PRODUCTION_UPLOAD_V1) {
				const auto &up = act.upload;
				if (!tls_dispatches.is_empty() || !tls_readbacks.is_empty()) {
					bool conflict = false;
					if (up.destination_slot < request->resource_count && up.bytes > 0) {
						const auto &rw = tls_rw_hazards[canonical_slot(up.destination_slot)];
						if (rw.overlaps(hz_epoch, up.destination_offset, range_end(up.destination_offset, up.bytes), tls_range_pool.ptr())) {
							conflict = true;
						}
					}
					for (uint32_t u = 0; !conflict && u < act.declaration.use_count; ++u) {
						const auto &use = request->uses[act.declaration.first_use + u].declaration;
						if (!use.byte_size || use.resource_slot >= request->resource_count) {
							continue;
						}
						if (likely(use.resource_slot == up.destination_slot &&
									use.byte_offset == up.destination_offset &&
									use.byte_size == up.bytes)) {
							continue;
						}
						const auto &rw = tls_rw_hazards[canonical_slot(use.resource_slot)];
						if (rw.overlaps(hz_epoch, use.byte_offset, range_end(use.byte_offset, use.byte_size), tls_range_pool.ptr())) {
							conflict = true;
						}
					}
					if (conflict) {
						break;
					}
				}
				tls_uploads.push_back(i);
				if (likely(check_storage_in_window)) {
					if (unlikely(up.destination_slot < request->resource_count && tc_epoch_ptr[up.destination_slot] != hz_epoch)) {
						if (check_window_storage_resource(up.destination_slot, act.declaration.action_ordinal) == ERR_BUSY) {
							transfer_busy = true;
							win_end = i + 1u;
							break;
						}
					}
					if (unlikely(!(req_frozen && act.prepared && act.declaration.use_count == 1u))) {
						for (uint32_t u = 0; u < act.declaration.use_count; ++u) {
							const uint32_t uslot = request->uses[act.declaration.first_use + u].declaration.resource_slot;
							if (likely(uslot == up.destination_slot || (uslot < request->resource_count && tc_epoch_ptr[uslot] == hz_epoch))) {
								continue;
							}
							if (check_window_storage_resource(uslot, act.declaration.action_ordinal) == ERR_BUSY) {
								transfer_busy = true;
								break;
							}
						}
						if (unlikely(transfer_busy)) {
							win_end = i + 1u;
							break;
						}
					}
				}
			} else if (kind == GDEXTENSION_PRODUCTION_DISPATCH_V1) {
				if (!tls_readbacks.is_empty()) {
					bool conflict = false;
					for (uint32_t u = 0; u < act.declaration.use_count; ++u) {
						const auto &use = request->uses[act.declaration.first_use + u].declaration;
						if (!use.byte_size || use.resource_slot >= request->resource_count || !is_write_access(use.access)) {
							continue;
						}
						const auto &rb = tls_rb_hazards[canonical_slot(use.resource_slot)];
						if (rb.overlaps(hz_epoch, use.byte_offset, range_end(use.byte_offset, use.byte_size), tls_range_pool.ptr())) {
							conflict = true;
							break;
						}
					}
					if (conflict) {
						break;
					}
				}
				tls_dispatches.push_back(i);
				const bool disp_static_ok = req_frozen && act.prepared && act.dispatch_closure_static_ok;
				if (unlikely(!disp_static_ok)) {
					any_unverified_dispatch = true;
				}
				const bool record_rw = has_any_upload_in_batch && i < last_upload_in_batch;
				if (likely(disp_static_ok)) {
					// Single pass over declared uses checks storage resources, records upload-vs-dispatch
					// hazards (if any), and packs compact {cslot, rw_flags, begin, end} for Phase 2 wave
					// scheduling — eliminating both 1.7 MB uses[].binding reads in p0 and duplicate
					// uses[].declaration reads in p2.
					if (unlikely(request->has_record_ring_set1)) {
						const auto &disp = act.dispatch;
						for (uint32_t si = 0; si < disp.set_count; ++si) {
							if (request->resources[disp.first_set_slot + si].record_ring_set1) {
								any_record_ring_in_window = true;
								break;
							}
						}
					}
					const uint32_t first_u = act.declaration.first_use;
					const uint32_t u_cnt = act.declaration.use_count;
					const uint32_t packed_first = tls_disp_uses.size();
					bool packed_valid = true;
					for (uint32_t u = 0; u < u_cnt; ++u) {
#if defined(__GNUC__) || defined(__clang__)
						if (u + 4u < u_cnt) {
							__builtin_prefetch(&request->uses[first_u + u + 4u].declaration, 0, 1);
						}
#endif
						const auto &use = request->uses[first_u + u].declaration;
						const uint32_t uslot = use.resource_slot;
						if (likely(check_storage_in_window && uslot < request->resource_count && tc_epoch_ptr[uslot] != hz_epoch)) {
							if (unlikely(check_window_storage_resource(uslot, act.declaration.action_ordinal) == ERR_BUSY)) {
								transfer_busy = true;
								break;
							}
						}
						if (!use.byte_size) {
							continue;
						}
						if (unlikely(uslot >= request->resource_count)) {
							packed_valid = false;
							continue;
						}
						const bool u_writes = is_write_access(use.access);
						const bool u_reads = is_read_access(use.access);
						if (!u_writes && !u_reads) {
							continue;
						}
						const uint32_t cslot = canonical_slot(uslot);
						const uint64_t u_begin = use.byte_offset;
						const uint64_t u_end = range_end(use.byte_offset, use.byte_size);
						if (unlikely(record_rw)) {
							tls_rw_hazards[cslot].record(hz_epoch, u_begin, u_end, tls_range_pool);
						}
						tls_disp_uses.push_back({ cslot, uint8_t((u_writes ? 1u : 0u) | (u_reads ? 2u : 0u)), u_begin, u_end });
					}
					tls_disp_use_ranges.push_back({ packed_first, tls_disp_uses.size() - packed_first, packed_valid && !transfer_busy });
					if (unlikely(transfer_busy)) {
						win_end = i + 1u;
						break;
					}
				} else {
					tls_disp_use_ranges.push_back({ 0u, 0u, false });
					if (record_rw) {
						for (uint32_t u = 0; u < act.declaration.use_count; ++u) {
							const auto &use = request->uses[act.declaration.first_use + u].declaration;
							if (!use.byte_size || use.resource_slot >= request->resource_count) {
								continue;
							}
							if (is_write_access(use.access) || is_read_access(use.access)) {
								tls_rw_hazards[canonical_slot(use.resource_slot)].record(hz_epoch, use.byte_offset, range_end(use.byte_offset, use.byte_size), tls_range_pool);
							}
						}
					}
					if (likely(check_storage_in_window)) {
						const auto &disp = act.dispatch;
						for (uint32_t si = 0; si < disp.set_count; ++si) {
							const uint32_t set_slot_idx = disp.first_set_slot + si;
							if (set_checked_ptr[set_slot_idx] == hz_epoch) {
								continue;
							}
							set_checked_ptr[set_slot_idx] = hz_epoch;
							const auto &set = request->resources[set_slot_idx];
							if (unlikely(set.record_ring_set1)) {
								any_record_ring_in_window = true;
							}
							const uint32_t b_start = (set.scene_depth_set1 ? set.scene_depth_lease_count : 0u) +
									(set.curve_lut_set1 ? set.curve_lut_count : 0u) +
									(set.record_ring_set1 ? 2u * set.record_ring_count : 0u);
							for (uint32_t b = b_start; b < set.binding_count; ++b) {
#if defined(__GNUC__) || defined(__clang__)
								if (b + 4u < set.binding_count) {
									__builtin_prefetch(&request->uses[set.first_binding + b + 4u].binding, 0, 1);
								}
#endif
								const uint32_t bslot = request->uses[set.first_binding + b].binding.resource_slot;
								if (likely(bslot < request->resource_count && tc_epoch_ptr[bslot] == hz_epoch)) {
									continue;
								}
								if (check_window_storage_resource(bslot, act.declaration.action_ordinal) == ERR_BUSY) {
									transfer_busy = true;
									break;
								}
							}
							if (unlikely(transfer_busy)) {
								break;
							}
						}
						if (unlikely(transfer_busy)) {
							win_end = i + 1u;
							break;
						}
					}
				}
			} else {
				// READBACK: always safe after earlier Phase 1 uploads & Phase 2 dispatches in this window.
				tls_readbacks.push_back(i);
				const auto &rb_cell = request->readbacks[act.readback_slot];
				const auto &rb_decl = rb_cell.declaration;
				const bool rb_single_prepared = req_frozen && act.prepared && act.declaration.use_count == 1u;
				if (likely(window_valid)) {
					if (likely(rb_single_prepared)) {
						if (unlikely(rb_cell.request != request || rb_decl.copy_action_ordinal != i || rb_decl.resource_slot >= request->resource_count)) {
							window_valid = false;
						}
					} else {
						bool use_ok = false;
						if (likely(act.declaration.use_count == 1u && act.declaration.first_use < request->use_count)) {
							const auto &uc = request->uses[act.declaration.first_use];
							const auto &ud = uc.declaration;
							use_ok = uc.request == request && ud.resource_slot == rb_decl.resource_slot &&
									(ud.access == GDEXTENSION_PRODUCTION_READ_V1 || ud.access == GDEXTENSION_PRODUCTION_READ_WRITE_V1) &&
									rb_decl.byte_offset >= ud.byte_offset &&
									(rb_decl.byte_offset - ud.byte_offset) <= ud.byte_size &&
									rb_decl.byte_size <= ud.byte_size - (rb_decl.byte_offset - ud.byte_offset);
						} else {
							use_ok = production_use_matches_locked(*request, act, rb_decl.resource_slot, rb_decl.byte_offset, rb_decl.byte_size, GDEXTENSION_PRODUCTION_READ_V1);
						}
						if (unlikely(rb_cell.request != request || rb_decl.copy_action_ordinal != i || rb_decl.resource_slot >= request->resource_count || !use_ok)) {
							window_valid = false;
						}
					}
				}
				const bool need_rw = has_any_upload_in_batch && i < last_upload_in_batch;
				const bool need_rb = has_any_dispatch_in_batch && i < last_dispatch_in_batch;
				if (unlikely(need_rw || need_rb)) {
					const bool has_rb_decl = rb_decl.resource_slot < request->resource_count && rb_decl.byte_size > 0;
					if (has_rb_decl) {
						const uint32_t cslot = canonical_slot(rb_decl.resource_slot);
						const uint64_t rb_end = range_end(rb_decl.byte_offset, rb_decl.byte_size);
						if (need_rw) {
							tls_rw_hazards[cslot].record(hz_epoch, rb_decl.byte_offset, rb_end, tls_range_pool);
						}
						if (need_rb) {
							tls_rb_hazards[cslot].record(hz_epoch, rb_decl.byte_offset, rb_end, tls_range_pool);
						}
					}
					for (uint32_t u = 0; u < act.declaration.use_count; ++u) {
						const auto &use = request->uses[act.declaration.first_use + u].declaration;
						if (!use.byte_size || use.resource_slot >= request->resource_count) {
							continue;
						}
						if (has_rb_decl && use.resource_slot == rb_decl.resource_slot &&
								use.byte_offset == rb_decl.byte_offset && use.byte_size == rb_decl.byte_size) {
							continue;
						}
						const uint32_t cslot = canonical_slot(use.resource_slot);
						const uint64_t u_end = range_end(use.byte_offset, use.byte_size);
						if (need_rw) {
							tls_rw_hazards[cslot].record(hz_epoch, use.byte_offset, u_end, tls_range_pool);
						}
						if (need_rb) {
							tls_rb_hazards[cslot].record(hz_epoch, use.byte_offset, u_end, tls_range_pool);
						}
					}
				}
				if (likely(check_storage_in_window)) {
					if (likely(rb_single_prepared)) {
						const uint32_t uslot = rb_decl.resource_slot;
						if (unlikely(uslot < request->resource_count && tc_epoch_ptr[uslot] != hz_epoch)) {
							if (check_window_storage_resource(uslot, act.declaration.action_ordinal) == ERR_BUSY) {
								transfer_busy = true;
							}
						}
					} else {
						for (uint32_t u = 0; u < act.declaration.use_count; ++u) {
							const uint32_t uslot = request->uses[act.declaration.first_use + u].declaration.resource_slot;
							if (likely(uslot < request->resource_count && tc_epoch_ptr[uslot] == hz_epoch)) {
								continue;
							}
							if (check_window_storage_resource(uslot, act.declaration.action_ordinal) == ERR_BUSY) {
								transfer_busy = true;
								break;
							}
						}
					}
					if (unlikely(transfer_busy)) {
						win_end = i + 1u;
						break;
					}
				}
			}
			win_end = i + 1u;
			if (unlikely(act.declaration.list_boundary == GDEXTENSION_PRODUCTION_LIST_CLOSE_AFTER_V1)) {
				break;
			}
		}

		const uint32_t win_count = win_end - win_begin;
		if (unlikely(win_count == 0u)) {
			finish_transfer_staging();
			bool cont = false;
			const auto seq_res = run_single_sequential(win_begin, cont);
			if (!cont) {
				return r_result->status = seq_res;
			}
			continue;
		}

		// Capacity, revision, and membership bound checks for the whole window.
		const uint32_t later_graphs = request->guarded_schedule_required()
				? request->actions[win_end - 1u].graph_suffix_bound
				: (request->action_count - win_end);
		if (request->graph_count >= request->capacity.graph_memberships ||
				later_graphs >= request->capacity.graph_memberships - request->graph_count ||
				(request->capacity.graph_memberships - request->graph_count - later_graphs) < win_count ||
				request->revision > UINT64_MAX - uint64_t(request->capacity.graph_memberships) * 2 - uint64_t(request->capacity.native_memberships) * 2 - request->capacity.readbacks - request->capacity.resources - 8) {
			return r_result->status = window_result(ERR_BUSY);
		}
		const uint32_t total_room = request->capacity.graph_memberships - request->graph_count - later_graphs;
		{
			const uint32_t uncaptured_graphs = (request->capacity.graph_memberships - request->graph_count) + request->pending_graph_count;
			uint32_t memberships = 0;
			const Error mb_err = production_membership_bound_locked(*device, uncaptured_graphs, request->native_workers_bound, memberships);
			if (mb_err != OK) {
				return r_result->status = window_result(mb_err);
			}
			if (request->native_count > request->capacity.native_memberships || memberships > request->capacity.native_memberships - request->native_count) {
				if (request->native_count <= request->capacity.native_memberships) {
					if (!device->screen_swap_chains.is_empty()) {
						return r_result->status = window_result(ERR_BUSY);
					}
					if (device->driver && device->driver->qualification_pending_completion_record_count() > 0) {
						uint32_t idle_memberships = 0;
						if (production_membership_bound_idle_locked(*device, uncaptured_graphs, request->native_workers_bound, idle_memberships) == OK &&
								idle_memberships <= request->capacity.native_memberships - request->native_count) {
							return r_result->status = window_result(ERR_BUSY);
						}
					}
				}
				return r_result->status = window_result(ERR_PARAMETER_RANGE_ERROR);
			}
		}

		// Finish dispatch closure check only if any dispatch in the window was not pre-verified.
		if (unlikely(any_unverified_dispatch && window_valid)) {
			for (uint32_t d_idx : tls_dispatches) {
				auto &act = request->actions[d_idx];
				if (!(req_frozen && act.prepared && act.dispatch_closure_static_ok)) {
					if (production_dispatch_closure_locked(*request, *device, act, act.dispatch) != OK) {
						window_valid = false;
						break;
					}
				}
			}
		}
		if (unlikely(!window_valid)) {
			finish_transfer_staging();
			bool cont = false;
			const auto seq_res = run_single_sequential(win_begin, cont);
			if (!cont) {
				return r_result->status = seq_res;
			}
			continue;
		}
		if (unlikely(transfer_busy)) {
			return r_result->status = window_result(ERR_BUSY);
		}
		if (unlikely(any_record_ring_in_window && !any_retiring_or_invalid_storage)) {
			const auto *stats_buf = device->storage_buffer_owner.get_or_null(device->production_record_ring_stats_scratch_buffer);
			const auto *payload_buf = device->storage_buffer_owner.get_or_null(device->production_record_ring_payload_scratch_buffer);
			if (!stats_buf || !payload_buf || stats_buf->native_immutable_retire_requested ||
					payload_buf->native_immutable_retire_requested) {
				any_retiring_or_invalid_storage = true;
			} else if (stats_buf->native_immutable_holds != 0u || payload_buf->native_immutable_holds != 0u) {
				any_immutable_held_storage = true;
			}
		}

		// Execute Phase 1 (Hoisted Uploads), Phase 2 (Wave-Scheduled Single Compute List Dispatches), Phase 3 (Deferred Readbacks).
		if (tls_exec.size() < win_count) {
			tls_exec.resize(win_count);
		}
		BatchActionExec *exec_ptr = tls_exec.ptr();
		for (uint32_t k = 0; k < win_count; ++k) {
			exec_ptr[k].executed = false;
			exec_ptr[k].handle_preverified = false;
		}
		tls_segments.clear();

		const uint64_t serial = request->serial;
		++request->capture_inflight;
		device->production_recording_request = request;
		val_cache.rid_index_active = val_cache.rid_index_valid;
		production_append_effect_enter_locked(*request);
		transfer_effect_entered = true;
		bool list_open = request->compute_list_open;

		uint32_t remaining_graph_room = total_room;
		uint32_t remaining_unexecuted = win_count;
		uint32_t commit_limit = win_end;
		bool fatal_unknown = false;
		Error first_fatal_error = OK;
		uint32_t win_encoder_switches = 0;
		uint32_t win_hoisted_uploads = 0;
		uint32_t win_deferred_readbacks = 0;

		const uint32_t first_non_upload = !tls_dispatches.is_empty() && !tls_readbacks.is_empty()
				? MIN(tls_dispatches[0], tls_readbacks[0])
				: (!tls_dispatches.is_empty() ? tls_dispatches[0] : (!tls_readbacks.is_empty() ? tls_readbacks[0] : win_end));

		auto bump_dispatch_epoch = [&]() {
			if (++request->dispatch_barrier_epoch == 0) {
				for (uint32_t r = 0; r < request->resource_count; ++r) {
					request->resources[r].last_dispatch_write_epoch = 0;
					request->resources[r].last_dispatch_write_span_count = 0;
					request->resources[r].last_dispatch_read_epoch = 0;
					request->resources[r].last_dispatch_read_span_count = 0;
				}
				request->dispatch_barrier_epoch = 1;
			}
		};

		unlock_mutex_for_call();

		// Phase 1: Hoisted uploads (recorded before compute_list_begin()).
		if (!tls_uploads.is_empty()) {
			if (list_open) {
				(void)device->_compute_list_end_recorded();
				list_open = device->compute_list.active;
			}
			// Per-upload buffer checks below validate !native_immutable_retire_requested && native_immutable_holds == 0,
			// so an immutable read-only buffer elsewhere in the window must never disable batched uploads.
			const bool can_fast_upload_base = allow_direct_rd_fast &&
					device->_recording_error() == OK &&
					!device->draw_list.active && !device->compute_list.active && !device->raytracing_list.active;
			auto &usb = device->upload_staging_buffers;
			struct QueuedUploadBatchItem {
				uint32_t u_idx = 0;
				uint32_t copy_bytes = 0;
				bool became_mutable = false;
			};
			thread_local LocalVector<RDG::RecordedBufferBatchCopy> tls_up_batch_copies;
			thread_local LocalVector<RDG::ResourceTracker *> tls_up_batch_trackers;
			thread_local LocalVector<QueuedUploadBatchItem> tls_up_batch_items;
			thread_local LocalVector<uint32_t> tls_up_trk_epoch;
			thread_local uint32_t tls_up_trk_epoch_cur = 0u;
			if (unlikely(tls_up_trk_epoch.size() < request->resource_count)) {
				const uint32_t old_sz = tls_up_trk_epoch.size();
				tls_up_trk_epoch.resize(request->resource_count);
				memset(tls_up_trk_epoch.ptr() + old_sz, 0, size_t(request->resource_count - old_sz) * sizeof(uint32_t));
			}
			auto bump_up_trk_epoch = [&]() {
				if (++tls_up_trk_epoch_cur == 0u) {
					memset(tls_up_trk_epoch.ptr(), 0, size_t(tls_up_trk_epoch.size()) * sizeof(uint32_t));
					tls_up_trk_epoch_cur = 1u;
				}
			};
			tls_up_batch_copies.clear();
			tls_up_batch_trackers.clear();
			tls_up_batch_items.clear();
			bump_up_trk_epoch();

			auto flush_upload_batch = [&]() -> bool {
				if (tls_up_batch_items.is_empty()) {
					return true;
				}
				const RDG::RecordHandle base = device->draw_graph.add_buffer_update_batch(
						VectorView(tls_up_batch_copies.ptr(), tls_up_batch_copies.size()),
						VectorView(tls_up_batch_trackers.ptr(), tls_up_batch_trackers.size()));
				const bool ok = base.is_valid();
				const bool base_verified = ok && device->draw_graph.contains_record(base);
				for (uint32_t k = 0; k < tls_up_batch_items.size(); ++k) {
					const auto &qi = tls_up_batch_items[k];
					CheckedRecordAppend obs = id_probe;
					obs.became_mutable = qi.became_mutable;
					if (ok) {
						obs.handle = { base.graph_instance, base.graph_frame, base.kind, base.index, k };
						obs.error = OK;
						obs.state = CheckedRecordAppend::State::Appended;
					} else {
						obs.error = FAILED;
						obs.state = CheckedRecordAppend::State::Unknown;
					}
					auto &slot_res = tls_exec[qi.u_idx - win_begin];
					slot_res.observed = obs;
					slot_res.seg_offset = 0;
					slot_res.seg_count = 0;
					slot_res.recorded_bytes = qi.copy_bytes;
					slot_res.executed = true;
					slot_res.handle_preverified = base_verified;
					if (ok && remaining_graph_room > 0u) {
						--remaining_graph_room;
					}
					if (remaining_unexecuted > 0u) {
						--remaining_unexecuted;
					}
					if (ok && qi.u_idx > first_non_upload) {
						++win_hoisted_uploads;
					}
				}
				const uint32_t first_fail_idx = tls_up_batch_items[0].u_idx;
				tls_up_batch_copies.clear();
				tls_up_batch_trackers.clear();
				tls_up_batch_items.clear();
				bump_up_trk_epoch();
				if (!ok) {
					commit_limit = first_fail_idx;
					fatal_unknown = true;
					first_fatal_error = FAILED;
					return false;
				}
				return true;
			};

			const uint32_t up_total = tls_uploads.size();
			const uint32_t *up_idx_ptr = tls_uploads.ptr();
			const uint8_t *payload_base = request->attachment->payload;
			for (uint32_t ui = 0; ui < up_total; ++ui) {
#if defined(__GNUC__) || defined(__clang__)
				if (ui + 4u < up_total) {
					const auto &pf_act = request->actions[up_idx_ptr[ui + 4u]];
					__builtin_prefetch(&pf_act, 0, 1);
					__builtin_prefetch(payload_base + pf_act.payload_offset, 0, 1);
				}
#endif
				const uint32_t u_idx = up_idx_ptr[ui];
				const auto &act = request->actions[u_idx];
				const auto &val = act.upload;
				if (likely(can_fast_upload_base && val.bytes > 0 && act.recorded_bytes == 0 &&
							remaining_graph_room > tls_up_batch_items.size() &&
							!usb.blocks.is_empty() && val.bytes <= uint64_t(usb.block_size))) {
					RenderingDevice::Buffer *buf = (val.destination_slot < tls_tc_epoch.size() && tls_tc_epoch[val.destination_slot] == hz_epoch)
							? tls_slot_buffers[val.destination_slot]
							: device->storage_buffer_owner.get_or_null(request->resources[val.destination_slot].primary);
					if (likely(buf && buf->driver_id && buf->draw_tracker && !buf->native_immutable_retire_requested && buf->native_immutable_holds == 0u &&
								!buf->usage.has_flag(RDD::BUFFER_USAGE_DYNAMIC_PERSISTENT_BIT) && buf->transfer_worker_index < 0 &&
								val.destination_offset <= buf->size && val.bytes <= buf->size - val.destination_offset)) {
						const uint32_t copy_bytes = uint32_t(val.bytes);
						uint32_t alloc_off = 0u;
						bool staging_ready = false;
						if (likely(usb.blocks[usb.current].frame_used == device->frames_drawn)) {
							const uint32_t aligned_off = (usb.blocks[usb.current].fill_amount + 31u) & ~31u;
							if (likely(aligned_off < usb.block_size && copy_bytes < usb.block_size - aligned_off)) {
								alloc_off = aligned_off;
								staging_ready = true;
							}
						}
						if (unlikely(!staging_ready)) {
							uint32_t alloc_sz = 0u;
							RenderingDevice::StagingRequiredAction req_act = RenderingDevice::STAGING_REQUIRED_ACTION_NONE;
							if (device->_staging_buffer_allocate(usb, copy_bytes, 32u, alloc_off, alloc_sz, req_act, false) == OK &&
									alloc_sz == copy_bytes) {
								if (req_act != RenderingDevice::STAGING_REQUIRED_ACTION_NONE) {
									if (!flush_upload_batch()) {
										break;
									}
									if (device->_staging_buffer_execute_required_action(usb, req_act) == OK) {
										staging_ready = true;
									}
								} else {
									staging_ready = true;
								}
							}
						}
						if (likely(staging_ready)) {
							auto &blk = usb.blocks.write[usb.current];
							std::memcpy(blk.data_ptr + alloc_off, payload_base + act.payload_offset, size_t(copy_bytes));
							blk.fill_amount = alloc_off + copy_bytes;
							usb.used = true;
							const uint32_t c_slot = canonical_slot(val.destination_slot);
							if (tls_up_trk_epoch[c_slot] != tls_up_trk_epoch_cur) {
								tls_up_trk_epoch[c_slot] = tls_up_trk_epoch_cur;
								tls_up_batch_trackers.push_back(buf->draw_tracker);
							}
							RDG::RecordedBufferBatchCopy copy;
							copy.source = blk.driver_id;
							copy.destination = buf->driver_id;
							copy.region = { alloc_off, uint32_t(val.destination_offset), copy_bytes };
							tls_up_batch_copies.push_back(copy);
							tls_up_batch_items.push_back({ u_idx, copy_bytes, false });
							device->copy_bytes_count += copy_bytes;
							device->gpu_copy_count++;
							continue;
						}
					}
				}
				const RID dst_rid = request->resources[val.destination_slot].primary;
				if (!flush_upload_batch()) {
					break;
				}
				const uint32_t cap = remaining_graph_room > (remaining_unexecuted - 1u)
						? (remaining_graph_room - (remaining_unexecuted - 1u))
						: 1u;
				if (unlikely(tls_scratch_segs.size() < cap)) {
					tls_scratch_segs.resize(cap);
				}
				BufferUploadSourceSegment *seg_buf = tls_scratch_segs.ptr();
				BufferUploadSourceCapture upload{};
				upload.segments = seg_buf;
				upload.segment_stride = sizeof(BufferUploadSourceSegment);
				upload.capacity = cap;
				upload.consumed = act.recorded_bytes;
				const CheckedRecordAppend obs = device->_record_source_buffer_upload(
						identity,
						dst_rid,
						uint32_t(val.destination_offset),
						uint32_t(val.bytes),
						request->attachment->payload + act.payload_offset,
						upload);
				auto &slot_res = tls_exec[u_idx - win_begin];
				slot_res.observed = obs;
				slot_res.seg_offset = tls_segments.size();
				slot_res.seg_count = upload.count;
				slot_res.recorded_bytes = upload.consumed;
				slot_res.executed = true;
				for (uint32_t s = 0; s < upload.count; ++s) {
					tls_segments.push_back(seg_buf[s]);
				}
				remaining_graph_room = remaining_graph_room > upload.count ? (remaining_graph_room - upload.count) : 0u;
				if (remaining_unexecuted > 0u) {
					--remaining_unexecuted;
				}
				if (obs.state == CheckedRecordAppend::State::Appended) {
					if (u_idx > first_non_upload) {
						++win_hoisted_uploads;
					}
				} else {
					commit_limit = u_idx;
					first_fatal_error = obs.error;
					if (obs.state == CheckedRecordAppend::State::Unknown) {
						fatal_unknown = true;
					}
					break;
				}
			}
			if (!fatal_unknown) {
				(void)flush_upload_batch();
			}
		}

		// Phase 2: Wave-level topological scheduling + per-wave pipeline grouping + direct compute list recording.
		// All independent dispatches across disjoint buffers/ranges pack into the SAME barrier wave (level),
		// eliminating ~6x unnecessary intra-pass barriers and maximizing compute pipeline reuse across systems.
		uint32_t last_dispatch_in_prefix = 0u;
		bool any_dispatch_in_prefix = false;
		uint32_t executed_disp_count = 0u;
		uint32_t last_level_start_k = 0u;
		uint32_t last_exec_level = 0u;
		const bool continuing_from_prior_list = list_open;
		if (!fatal_unknown && !tls_dispatches.is_empty()) {
			uint32_t disp_count = 0u;
			while (disp_count < tls_dispatches.size() && tls_dispatches[disp_count] < commit_limit) {
				++disp_count;
			}
			if (disp_count > 0u) {
				tls_sched_dispatches.resize_uninitialized(disp_count);
				tls_sched_levels.resize_uninitialized(disp_count);
				const uint32_t prior_req_epoch = request->dispatch_barrier_epoch;
				if (disp_count == 1u) {
					const uint32_t d_idx = tls_dispatches[0];
					uint32_t lvl = 0u;
					if (continuing_from_prior_list) {
						const auto &act = request->actions[d_idx];
						for (uint32_t si = 0; si < act.dispatch.set_count; ++si) {
							if (unlikely(request->resources[act.dispatch.first_set_slot + si].record_ring_set1)) {
								lvl = 1u;
								break;
							}
						}
						for (uint32_t use_index = 0; lvl == 0u && use_index < act.declaration.use_count; ++use_index) {
							const auto &use = request->uses[act.declaration.first_use + use_index].declaration;
							if (!use.byte_size || use.resource_slot >= request->resource_count) {
								continue;
							}
							const auto &res = request->resources[canonical_slot(use.resource_slot)];
							const uint64_t u_begin = use.byte_offset;
							const uint64_t u_end = range_end(use.byte_offset, use.byte_size);
							if ((res.last_dispatch_write_epoch == prior_req_epoch &&
										spans_overlap(res.last_dispatch_write_spans, res.last_dispatch_write_span_count, u_begin, u_end)) ||
									(is_write_access(use.access) && res.last_dispatch_read_epoch == prior_req_epoch &&
											spans_overlap(res.last_dispatch_read_spans, res.last_dispatch_read_span_count, u_begin, u_end))) {
								lvl = 1u;
								break;
							}
						}
					}
					tls_sched_dispatches[0] = d_idx;
					tls_sched_levels[0] = lvl;
				} else {
					const uint32_t record_ring_vslot = request->resource_count;
					if (tls_wave_slots.size() < record_ring_vslot + 1u) {
						tls_wave_slots.resize(record_ring_vslot + 1u);
					}
					if (++tls_wave_epoch == 0u) {
						for (uint32_t r = 0; r < tls_wave_slots.size(); ++r) {
							tls_wave_slots[r].dw.epoch = 0u;
							tls_wave_slots[r].dw.count = 0u;
							tls_wave_slots[r].dr.epoch = 0u;
							tls_wave_slots[r].dr.count = 0u;
						}
						tls_wave_epoch = 1u;
					}
					const uint32_t wave_ep = tls_wave_epoch;
					tls_wave_pool.clear();
					tls_disp_levels.resize_uninitialized(disp_count);
					uint32_t max_level = 0u;
					const bool check_record_ring = any_record_ring_in_window || request->has_record_ring_set1;
					const CompactDispUse *compact_uses_ptr = tls_disp_uses.ptr();
					const CompactDispUseRange *compact_ranges_ptr = tls_disp_use_ranges.ptr();
					const uint32_t compact_ranges_count = tls_disp_use_ranges.size();
					for (uint32_t k = 0; k < disp_count; ++k) {
						uint32_t min_level = 0u;
						bool uses_record_ring = false;
						if (unlikely(check_record_ring)) {
							const auto &act_rr = request->actions[tls_dispatches[k]];
							for (uint32_t si = 0; si < act_rr.dispatch.set_count; ++si) {
								if (request->resources[act_rr.dispatch.first_set_slot + si].record_ring_set1) {
									uses_record_ring = true;
									break;
								}
							}
						}
						const WaveSpanNode *pool_ptr = tls_wave_pool.ptr();
						if (unlikely(uses_record_ring)) {
							const auto &rws = tls_wave_slots[record_ring_vslot];
							const int32_t mw = rws.dw.max_overlap_level(wave_ep, 0, 1, pool_ptr);
							if (mw >= 0 && uint32_t(mw) + 1u > min_level) {
								min_level = uint32_t(mw) + 1u;
							}
							const int32_t mr = rws.dr.max_overlap_level(wave_ep, 0, 1, pool_ptr);
							if (mr >= 0 && uint32_t(mr) + 1u > min_level) {
								min_level = uint32_t(mr) + 1u;
							}
							if (continuing_from_prior_list && min_level == 0u) {
								min_level = 1u;
							}
						}
						if (likely(k < compact_ranges_count && compact_ranges_ptr[k].valid)) {
							const auto &rng = compact_ranges_ptr[k];
							const CompactDispUse *du = compact_uses_ptr + rng.first;
							const uint32_t du_cnt = rng.count;
							for (uint32_t u = 0; u < du_cnt; ++u) {
								const auto &entry = du[u];
								const auto &ws = tls_wave_slots[entry.cslot];
								const int32_t mw = ws.dw.max_overlap_level(wave_ep, entry.begin, entry.end, pool_ptr);
								if (mw >= 0 && uint32_t(mw) + 1u > min_level) {
									min_level = uint32_t(mw) + 1u;
								}
								if (entry.rw_flags & 1u) {
									const int32_t mr = ws.dr.max_overlap_level(wave_ep, entry.begin, entry.end, pool_ptr);
									if (mr >= 0 && uint32_t(mr) + 1u > min_level) {
										min_level = uint32_t(mr) + 1u;
									}
								}
								if (unlikely(continuing_from_prior_list && min_level == 0u)) {
									const auto &res = request->resources[entry.cslot];
									if ((res.last_dispatch_write_epoch == prior_req_epoch &&
												spans_overlap(res.last_dispatch_write_spans, res.last_dispatch_write_span_count, entry.begin, entry.end)) ||
											((entry.rw_flags & 1u) && res.last_dispatch_read_epoch == prior_req_epoch &&
													spans_overlap(res.last_dispatch_read_spans, res.last_dispatch_read_span_count, entry.begin, entry.end))) {
										min_level = 1u;
									}
								}
							}
							tls_disp_levels[k] = min_level;
							if (min_level > max_level) {
								max_level = min_level;
							}
							if (unlikely(uses_record_ring)) {
								auto &rws = tls_wave_slots[record_ring_vslot];
								rws.dw.record(wave_ep, 0, 1, min_level, tls_wave_pool);
								rws.dr.record(wave_ep, 0, 1, min_level, tls_wave_pool);
							}
							for (uint32_t u = 0; u < du_cnt; ++u) {
								const auto &entry = du[u];
								auto &ws = tls_wave_slots[entry.cslot];
								if (entry.rw_flags & 1u) {
									ws.dw.record(wave_ep, entry.begin, entry.end, min_level, tls_wave_pool);
								}
								if (entry.rw_flags & 2u) {
									ws.dr.record(wave_ep, entry.begin, entry.end, min_level, tls_wave_pool);
								}
							}
							continue;
						}
						const uint32_t d_idx = tls_dispatches[k];
						const auto &act = request->actions[d_idx];
						const uint32_t first_u = act.declaration.first_use;
						const uint32_t u_cnt = act.declaration.use_count;
						struct WaveUseTmp {
							uint32_t cslot;
							uint8_t rw_flags;
							uint64_t begin;
							uint64_t end;
						};
						WaveUseTmp stack_uses[32];
						uint32_t stack_use_count = 0u;
						bool use_stack_complete = true;
						for (uint32_t u = 0; u < u_cnt; ++u) {
#if defined(__GNUC__) || defined(__clang__)
							if (u + 4u < u_cnt) {
								__builtin_prefetch(&request->uses[first_u + u + 4u].declaration, 0, 1);
							}
#endif
							const auto &use = request->uses[first_u + u].declaration;
							if (!use.byte_size) {
								continue;
							}
							if (unlikely(use.resource_slot >= request->resource_count)) {
								min_level = MAX(min_level, max_level + 1u);
								continue;
							}
							const bool u_writes = is_write_access(use.access);
							const bool u_reads = is_read_access(use.access);
							if (!u_writes && !u_reads) {
								continue;
							}
							const uint32_t cslot = canonical_slot(use.resource_slot);
							const uint64_t u_begin = use.byte_offset;
							const uint64_t u_end = range_end(use.byte_offset, use.byte_size);
							if (likely(stack_use_count < 32u)) {
								stack_uses[stack_use_count++] = { cslot, uint8_t((u_writes ? 1u : 0u) | (u_reads ? 2u : 0u)), u_begin, u_end };
							} else {
								use_stack_complete = false;
							}
							const auto &ws = tls_wave_slots[cslot];
							const int32_t mw = ws.dw.max_overlap_level(wave_ep, u_begin, u_end, pool_ptr);
							if (mw >= 0 && uint32_t(mw) + 1u > min_level) {
								min_level = uint32_t(mw) + 1u;
							}
							if (u_writes) {
								const int32_t mr = ws.dr.max_overlap_level(wave_ep, u_begin, u_end, pool_ptr);
								if (mr >= 0 && uint32_t(mr) + 1u > min_level) {
									min_level = uint32_t(mr) + 1u;
								}
							}
							if (unlikely(continuing_from_prior_list && min_level == 0u)) {
								const auto &res = request->resources[cslot];
								if ((res.last_dispatch_write_epoch == prior_req_epoch &&
											spans_overlap(res.last_dispatch_write_spans, res.last_dispatch_write_span_count, u_begin, u_end)) ||
										(u_writes && res.last_dispatch_read_epoch == prior_req_epoch &&
												spans_overlap(res.last_dispatch_read_spans, res.last_dispatch_read_span_count, u_begin, u_end))) {
									min_level = 1u;
								}
							}
						}
						tls_disp_levels[k] = min_level;
						if (min_level > max_level) {
							max_level = min_level;
						}
						if (unlikely(uses_record_ring)) {
							auto &rws = tls_wave_slots[record_ring_vslot];
							rws.dw.record(wave_ep, 0, 1, min_level, tls_wave_pool);
							rws.dr.record(wave_ep, 0, 1, min_level, tls_wave_pool);
						}
						if (likely(use_stack_complete)) {
							for (uint32_t su = 0; su < stack_use_count; ++su) {
								const auto &entry = stack_uses[su];
								auto &ws = tls_wave_slots[entry.cslot];
								if (entry.rw_flags & 1u) {
									ws.dw.record(wave_ep, entry.begin, entry.end, min_level, tls_wave_pool);
								}
								if (entry.rw_flags & 2u) {
									ws.dr.record(wave_ep, entry.begin, entry.end, min_level, tls_wave_pool);
								}
							}
						} else {
							for (uint32_t u = 0; u < u_cnt; ++u) {
								const auto &use = request->uses[first_u + u].declaration;
								if (!use.byte_size || use.resource_slot >= request->resource_count) {
									continue;
								}
								const bool u_writes = is_write_access(use.access);
								const bool u_reads = is_read_access(use.access);
								if (!u_writes && !u_reads) {
									continue;
								}
								auto &ws = tls_wave_slots[canonical_slot(use.resource_slot)];
								const uint64_t u_begin = use.byte_offset;
								const uint64_t u_end = range_end(use.byte_offset, use.byte_size);
								if (u_writes) {
									ws.dw.record(wave_ep, u_begin, u_end, min_level, tls_wave_pool);
								}
								if (u_reads) {
									ws.dr.record(wave_ep, u_begin, u_end, min_level, tls_wave_pool);
								}
							}
						}
					}
					// Counting sort dispatches by wave level in O(D + max_level).
					const uint32_t num_levels = max_level + 1u;
					tls_level_counts.resize_uninitialized(num_levels);
					std::memset(tls_level_counts.ptr(), 0, sizeof(uint32_t) * num_levels);
					for (uint32_t k = 0; k < disp_count; ++k) {
						++tls_level_counts[tls_disp_levels[k]];
					}
					tls_level_offsets.resize_uninitialized(num_levels + 1u);
					uint32_t running = 0u;
					for (uint32_t l = 0; l < num_levels; ++l) {
						tls_level_offsets[l] = running;
						running += tls_level_counts[l];
						tls_level_counts[l] = tls_level_offsets[l]; // reuse as write cursor
					}
					tls_level_offsets[num_levels] = running;
					tls_sched_pipes.resize_uninitialized(disp_count);
					auto pipe_rid_of = [&](uint32_t p_d_idx) -> uint64_t {
						return request->resources[request->actions[p_d_idx].dispatch.unit_slot].primary.get_id();
					};
					for (uint32_t k = 0; k < disp_count; ++k) {
						const uint32_t l = tls_disp_levels[k];
						const uint32_t dst = tls_level_counts[l]++;
						const uint32_t d_idx = tls_dispatches[k];
						tls_sched_dispatches[dst] = d_idx;
						tls_sched_levels[dst] = l;
						tls_sched_pipes[dst] = pipe_rid_of(d_idx);
					}
					// Within each independent wave, group dispatches by compute pipeline RID
					// so sibling systems executing the same shader share a single pipeline bind.
					for (uint32_t l = 0; l < num_levels; ++l) {
						const uint32_t b_begin = tls_level_offsets[l];
						const uint32_t b_end = tls_level_offsets[l + 1u];
						const uint32_t b_len = b_end - b_begin;
						if (b_len < 2u) {
							continue;
						}
						uint32_t *bucket = tls_sched_dispatches.ptr() + b_begin;
						uint64_t *pbucket = tls_sched_pipes.ptr() + b_begin;
						if (b_len <= 64u) {
							for (uint32_t bi = 1u; bi < b_len; ++bi) {
								const uint64_t val_p = pbucket[bi];
								if (pbucket[bi - 1u] <= val_p) {
									continue;
								}
								const uint32_t val_d = bucket[bi];
								uint32_t bj = bi;
								while (bj > 0u && pbucket[bj - 1u] > val_p) {
									bucket[bj] = bucket[bj - 1u];
									pbucket[bj] = pbucket[bj - 1u];
									--bj;
								}
								bucket[bj] = val_d;
								pbucket[bj] = val_p;
							}
						} else {
							bool sorted = true;
							for (uint32_t bi = 1u; bi < b_len; ++bi) {
								if (pbucket[bi - 1u] > pbucket[bi]) {
									sorted = false;
									break;
								}
							}
							if (!sorted) {
								std::stable_sort(bucket, bucket + b_len, [&](uint32_t a, uint32_t b) {
									return pipe_rid_of(a) < pipe_rid_of(b);
								});
							}
						}
					}
				}

				const auto list = list_open
						? RenderingDevice::ComputeListID(RenderingDevice::ID_TYPE_COMPUTE_LIST)
						: device->compute_list_begin();
				if (list == RenderingDevice::INVALID_ID) {
					const uint32_t first_d = tls_dispatches[0];
					auto &slot_res = tls_exec[first_d - win_begin];
					slot_res.observed = id_probe;
					slot_res.observed.error = ERR_CANT_CREATE;
					slot_res.observed.state = CheckedRecordAppend::State::Rejected;
					slot_res.seg_offset = 0;
					slot_res.seg_count = 0;
					slot_res.recorded_bytes = 0;
					slot_res.executed = true;
					commit_limit = MIN(commit_limit, first_d);
					fatal_unknown = true;
					first_fatal_error = ERR_CANT_CREATE;
				} else {
					if (!list_open) {
						list_open = true;
						++win_encoder_switches;
					}
					auto &dg = device->draw_graph;
					auto &cl = device->compute_list;
					const bool use_direct_dispatch_fast = allow_direct_rd_fast &&
							!any_retiring_or_invalid_storage &&
							device->native_height_active_checked_range.is_null() &&
							device->_recording_error() == OK &&
							cl.active;
					const uint64_t shader_invalidation = use_direct_dispatch_fast
							? device->driver->api_trait_get(RDD::API_TRAIT_SHADER_CHANGE_INVALIDATION)
							: 0ull;
					const bool honors_pipeline_barriers = use_direct_dispatch_fast
							? (device->driver->api_trait_get(RDD::API_TRAIT_HONORS_PIPELINE_BARRIERS) != 0)
							: true;
					const bool desc_batching = device->descriptor_set_batching;
					const int32_t cl_list_index = dg.compute_instruction_list.index;

					if (likely(use_direct_dispatch_fast && disp_count > 0u)) {
						dg.compute_instruction_list.data.reserve(dg.compute_instruction_list.data.size() + disp_count * 192u);
						dg.compute_record_offsets.reserve(dg.compute_record_offsets.size() + disp_count);
					}
					auto add_compute_list_usages_fast = [&](const Vector<RDG::ResourceTracker *> &p_trackers, const Vector<RDG::ResourceUsage> &p_usages) {
						const uint32_t t_cnt = uint32_t(p_trackers.size());
						RDG::ResourceTracker *const *t_ptr = p_trackers.ptr();
						const RDG::ResourceUsage *u_ptr = p_usages.ptr();
						const int64_t t_frame = dg.tracking_frame;
						auto &cmd_trackers = dg.compute_instruction_list.command_trackers;
						auto &cmd_usages = dg.compute_instruction_list.command_tracker_usages;
						for (uint32_t ti = 0; ti < t_cnt; ++ti) {
#if defined(__GNUC__) || defined(__clang__)
							if (ti + 4u < t_cnt) {
								__builtin_prefetch(t_ptr[ti + 4u], 1, 1);
							}
#endif
							RDG::ResourceTracker *tracker = t_ptr[ti];
							const RDG::ResourceUsage usage = u_ptr[ti];
							if (likely(tracker->command_frame == t_frame && tracker->compute_list_index == cl_list_index)) {
								if (likely(tracker->compute_list_usage == usage ||
											tracker->compute_list_usage == RDG::RESOURCE_USAGE_STORAGE_BUFFER_READ_WRITE)) {
									continue;
								}
								if (tracker->compute_list_usage == RDG::RESOURCE_USAGE_STORAGE_BUFFER_READ &&
										usage == RDG::RESOURCE_USAGE_STORAGE_BUFFER_READ_WRITE) {
									tracker->compute_list_usage = RDG::RESOURCE_USAGE_STORAGE_BUFFER_READ_WRITE;
									const uint32_t pos = tracker->compute_list_pos;
									if (likely(pos < cmd_trackers.size() && cmd_trackers[pos] == tracker)) {
										cmd_usages[pos] = RDG::RESOURCE_USAGE_STORAGE_BUFFER_READ_WRITE;
									} else {
										for (uint32_t ri = cmd_trackers.size(); ri > 0u; --ri) {
											if (cmd_trackers[ri - 1u] == tracker) {
												cmd_usages[ri - 1u] = RDG::RESOURCE_USAGE_STORAGE_BUFFER_READ_WRITE;
												break;
											}
										}
									}
								}
								continue;
							}
							tracker->reset_if_outdated(t_frame);
							const uint32_t pos = cmd_trackers.size();
							cmd_trackers.push_back(tracker);
							cmd_usages.push_back(usage);
							tracker->compute_list_index = cl_list_index;
							tracker->compute_list_usage = usage;
							tracker->compute_list_pos = pos;
						}
					};

					uint32_t *pipe_ep_ptr = tls_slot_pipe_epoch.ptr();
					RenderingDevice::ComputePipeline **pipe_cache_ptr = tls_slot_pipelines.ptr();
					uint32_t *us_ep_ptr = tls_slot_us_epoch.ptr();
					RenderingDevice::UniformSet **us_cache_ptr = tls_slot_uniform_sets.ptr();
					uint32_t prev_exec_level = UINT32_MAX;
					for (uint32_t k = 0; k < disp_count; ++k) {
#if defined(__GNUC__) || defined(__clang__)
						if (k + 4u < disp_count) {
							__builtin_prefetch(&request->actions[tls_sched_dispatches[k + 4u]], 0, 1);
						}
						if (k + 2u < disp_count) {
							const auto &pf_d2 = request->actions[tls_sched_dispatches[k + 2u]].dispatch;
							if (likely(pf_d2.unit_slot < request->resource_count)) {
								__builtin_prefetch(&request->resources[pf_d2.unit_slot], 0, 1);
							}
							if (likely(pf_d2.first_set_slot < request->resource_count)) {
								__builtin_prefetch(&request->resources[pf_d2.first_set_slot], 0, 1);
								if (pf_d2.set_count > 1u && pf_d2.first_set_slot + 1u < request->resource_count) {
									__builtin_prefetch(&request->resources[pf_d2.first_set_slot + 1u], 0, 1);
								}
							}
						}
						if (k + 1u < disp_count) {
							const auto &pf_d1 = request->actions[tls_sched_dispatches[k + 1u]].dispatch;
							if (likely(pf_d1.first_set_slot < request->resource_count)) {
								const auto &s1 = request->resources[pf_d1.first_set_slot];
								if (likely(s1.cached_persistent_set && s1.cached_uniform_set != nullptr)) {
									const auto *us1 = static_cast<const RenderingDevice::UniformSet *>(s1.cached_uniform_set);
									__builtin_prefetch(us1, 0, 1);
									if (!us1->draw_trackers.is_empty()) {
										__builtin_prefetch(us1->draw_trackers.ptr(), 0, 1);
										__builtin_prefetch(us1->draw_trackers_usage.ptr(), 0, 1);
									}
								}
							}
						}
#endif
						const uint32_t d_idx = tls_sched_dispatches[k];
						const uint32_t cur_level = tls_sched_levels[k];
						const bool emit_barrier = (prev_exec_level == UINT32_MAX)
								? (continuing_from_prior_list && cur_level > 0u)
								: (cur_level != prev_exec_level);
						if (emit_barrier) {
							if (likely(use_direct_dispatch_fast)) {
								dg.add_compute_list_memory_barrier_compute_only();
							} else {
								device->_compute_list_add_intra_pass_barrier(list);
							}
							last_level_start_k = k;
						} else if (prev_exec_level == UINT32_MAX) {
							last_level_start_k = k;
						}
						prev_exec_level = cur_level;
						last_exec_level = cur_level;

						const auto &act = request->actions[d_idx];
						const auto &dispatch = act.dispatch;
						const auto &unit_slot = request->resources[dispatch.unit_slot];
						const RID pipeline = unit_slot.primary;
						const bool continuing_compute_list = (k > 0u) || continuing_from_prior_list;

						CheckedRecordAppend obs = id_probe;
						bool recorded_via_fast = false;
						if (likely(use_direct_dispatch_fast && dispatch.set_count <= RenderingDevice::MAX_UNIFORM_SETS)) {
							bool fast_ok = true;
							// 1. Bind pipeline (only if changed).
							if (!continuing_compute_list || cl.state.pipeline != pipeline) {
								RenderingDevice::ComputePipeline *pipe = nullptr;
								if (pipe_ep_ptr[dispatch.unit_slot] == hz_epoch) {
									pipe = pipe_cache_ptr[dispatch.unit_slot];
								} else {
									const uint64_t prid = pipeline.get_id();
									auto &pce = tls_pipe_rid_cache[uint32_t((prid ^ (prid >> 12)) & kPipeRidCacheMask)];
									if (pce.epoch == hz_epoch && pce.rid == prid) {
										pipe = pce.ptr;
									} else {
										pipe = device->compute_pipeline_owner.get_or_null(pipeline);
										pce.epoch = hz_epoch;
										pce.rid = prid;
										pce.ptr = pipe;
									}
									pipe_ep_ptr[dispatch.unit_slot] = hz_epoch;
									pipe_cache_ptr[dispatch.unit_slot] = pipe;
								}
								if (unlikely(!pipe || !pipe->driver_id || !pipe->shader_driver_id ||
											pipe->shader != unit_slot.secondary ||
											pipe->push_constant_size != dispatch.push_bytes ||
											pipe->set_formats.size() != dispatch.set_count)) {
									fast_ok = false;
								} else {
									cl.state.pipeline = pipeline;
									dg.add_compute_list_bind_pipeline(pipe->driver_id);
									if (cl.state.pipeline_shader != pipe->shader) {
										const uint32_t pcount = uint32_t(pipe->set_formats.size());
										cl.state.set_count = MAX(cl.state.set_count, pcount);
										const uint32_t *pformats = pipe->set_formats.ptr();
										uint32_t first_invalid_set = UINT32_MAX;
										switch (shader_invalidation) {
											case RDD::SHADER_CHANGE_INVALIDATION_ALL_BOUND_UNIFORM_SETS: {
												first_invalid_set = 0;
											} break;
											case RDD::SHADER_CHANGE_INVALIDATION_INCOMPATIBLE_SETS_PLUS_CASCADE: {
												for (uint32_t si = 0; si < pcount; ++si) {
													if (cl.state.sets[si].pipeline_expected_format != pformats[si]) {
														first_invalid_set = si;
														break;
													}
												}
											} break;
											case RDD::SHADER_CHANGE_INVALIDATION_ALL_OR_NONE_ACCORDING_TO_LAYOUT_HASH: {
												if (cl.state.pipeline_shader_layout_hash != pipe->shader_layout_hash) {
													first_invalid_set = 0;
												}
											} break;
										}
										for (uint32_t si = 0; si < pcount; ++si) {
											cl.state.sets[si].bound = cl.state.sets[si].bound && si < first_invalid_set;
											cl.state.sets[si].pipeline_expected_format = pformats[si];
										}
										for (uint32_t si = pcount; si < cl.state.set_count; ++si) {
											cl.state.sets[si].bound = false;
										}
										cl.state.set_count = pcount;
#ifdef DEBUG_ENABLED
										if (pipe->push_constant_size) {
											cl.validation.pipeline_push_constant_supplied = false;
										}
#endif
										cl.state.pipeline_shader = pipe->shader;
										cl.state.pipeline_shader_driver_id = pipe->shader_driver_id;
										cl.state.pipeline_shader_layout_hash = pipe->shader_layout_hash;
										cl.state.local_group_size[0] = pipe->local_group_size[0];
										cl.state.local_group_size[1] = pipe->local_group_size[1];
										cl.state.local_group_size[2] = pipe->local_group_size[2];
									}
#ifdef DEBUG_ENABLED
									cl.validation.pipeline_active = true;
									cl.validation.pipeline_push_constant_size = pipe->push_constant_size;
#endif
								}
							} else if (unlikely(cl.state.set_count != dispatch.set_count || !cl.state.pipeline_shader_driver_id)) {
								fast_ok = false;
							}
							// 2. Bind uniform sets (1 owner lookup per changed set; skip _native_immutable_uniform_set_writes & persistent _track_native_disposal).
							RenderingDevice::UniformSet *bound_sets[RenderingDevice::MAX_UNIFORM_SETS] = {};
							if (likely(fast_ok)) {
								for (uint32_t s = 0; s < dispatch.set_count; ++s) {
									const uint32_t set_slot_idx = dispatch.first_set_slot + s;
									const auto &set_slot = request->resources[set_slot_idx];
									const RID set_rid = set_slot.primary;
									if (continuing_compute_list &&
											s < cl.state.set_count &&
											cl.state.sets[s].bound &&
											cl.state.sets[s].uniform_set == set_rid) {
										continue;
									}
									RenderingDevice::UniformSet *us = nullptr;
									if (likely(set_slot.cached_persistent_set && set_slot.cached_uniform_set != nullptr)) {
										us = static_cast<RenderingDevice::UniformSet *>(set_slot.cached_uniform_set);
									} else if (us_ep_ptr[set_slot_idx] == hz_epoch) {
										us = us_cache_ptr[set_slot_idx];
									} else {
										const uint64_t srid = set_rid.get_id();
										auto &uce = tls_us_rid_cache[uint32_t((srid ^ (srid >> 12) ^ (srid >> 24)) & kUsRidCacheMask)];
										if (uce.epoch == hz_epoch && uce.rid == srid) {
											us = uce.ptr;
										} else {
											us = device->uniform_set_owner.get_or_null(set_rid);
											uce.epoch = hz_epoch;
											uce.rid = srid;
											uce.ptr = us;
										}
										us_ep_ptr[set_slot_idx] = hz_epoch;
										us_cache_ptr[set_slot_idx] = us;
									}
									if (unlikely(!us || !us->driver_id || us->shader_set != s ||
												us->format != cl.state.sets[s].pipeline_expected_format ||
												!us->shared_textures_to_update.is_empty() ||
												!us->pending_clear_textures.is_empty())) {
										fast_ok = false;
										break;
									}
									if (unlikely(any_immutable_held_storage && !us->writable_resources.is_empty())) {
										for (const RID &wr : us->writable_resources) {
											const RenderingDevice::Buffer *wbuf = device->storage_buffer_owner.get_or_null(wr);
											if (wbuf && (wbuf->native_immutable_retire_requested || wbuf->native_immutable_holds != 0u)) {
												fast_ok = false;
												break;
											}
										}
										if (!fast_ok) {
											break;
										}
									}
									if (unlikely(!set_slot.cached_persistent_set)) {
										device->_track_native_disposal_uniform_set_use(set_rid);
									}
									cl.state.sets[s].uniform_set_driver_id = us->driver_id;
									cl.state.sets[s].bound = false;
									cl.state.sets[s].uniform_set_format = us->format;
									cl.state.sets[s].uniform_set = set_rid;
									bound_sets[s] = us;
								}
							}
							// 3. Push constants + batched descriptor bind + O(1) tracker usages + dispatch.
							if (likely(fast_ok)) {
								if (dispatch.push_bytes > 0u) {
									const uint8_t *pc_data = request->attachment->payload + act.payload_offset;
									dg.add_compute_list_set_push_constant(cl.state.pipeline_shader_driver_id, pc_data, dispatch.push_bytes);
									std::memcpy(cl.state.push_constant_data, pc_data, dispatch.push_bytes);
									cl.state.push_constant_size = dispatch.push_bytes;
#ifdef DEBUG_ENABLED
									cl.validation.pipeline_push_constant_supplied = true;
#endif
								}
								RDD::UniformSetID valid_descriptor_ids[RenderingDevice::MAX_UNIFORM_SETS];
								uint32_t valid_set_count = 0u;
								uint32_t batch_first_set = 0u;
								uint32_t last_set_index = 0u;
								for (uint32_t si = 0; si < cl.state.set_count; ++si) {
									if (cl.state.sets[si].pipeline_expected_format == 0u) {
										continue;
									}
									if (!honors_pipeline_barriers) {
										dg.add_compute_list_uniform_set_prepare_for_use(cl.state.pipeline_shader_driver_id, cl.state.sets[si].uniform_set_driver_id, si);
									}
									if (!cl.state.sets[si].bound) {
										if (desc_batching) {
											if (valid_set_count > 0u && si != last_set_index + 1u) {
												dg.add_compute_list_bind_uniform_sets_static(cl.state.pipeline_shader_driver_id, VectorView(valid_descriptor_ids, valid_set_count), batch_first_set, valid_set_count);
												batch_first_set = si;
												valid_set_count = 1u;
												valid_descriptor_ids[0] = cl.state.sets[si].uniform_set_driver_id;
											} else {
												if (valid_set_count == 0u) {
													batch_first_set = si;
												}
												valid_descriptor_ids[valid_set_count++] = cl.state.sets[si].uniform_set_driver_id;
											}
											last_set_index = si;
										} else {
											dg.add_compute_list_bind_uniform_set(cl.state.pipeline_shader_driver_id, cl.state.sets[si].uniform_set_driver_id, si);
										}
										RenderingDevice::UniformSet *us = bound_sets[si];
										if (unlikely(!us)) {
											us = device->uniform_set_owner.get_or_null(cl.state.sets[si].uniform_set);
										}
										if (likely(us)) {
											if (us->fast_cl_frame != dg.tracking_frame || us->fast_cl_index != cl_list_index) {
												add_compute_list_usages_fast(us->draw_trackers, us->draw_trackers_usage);
												us->fast_cl_frame = dg.tracking_frame;
												us->fast_cl_index = cl_list_index;
											}
										}
										cl.state.sets[si].bound = true;
									}
								}
								if (valid_set_count > 0u) {
									dg.add_compute_list_bind_uniform_sets_static(cl.state.pipeline_shader_driver_id, VectorView(valid_descriptor_ids, valid_set_count), batch_first_set, valid_set_count);
								}
								obs.handle = dg.add_compute_list_dispatch(dispatch.groups_x, dispatch.groups_y, dispatch.groups_z);
#ifdef TESTS_ENABLED
								if (obs.handle.is_valid()) {
									device->test_compute_dispatch_count++;
								}
#endif
								cl.state.dispatch_count++;
								obs.state = obs.handle.is_valid() ? CheckedRecordAppend::State::Appended : CheckedRecordAppend::State::Unknown;
								obs.error = obs.handle.is_valid() ? OK : FAILED;
								recorded_via_fast = true;
							}
						}
						if (unlikely(!recorded_via_fast)) {
							if (!continuing_compute_list || cl.state.pipeline != pipeline) {
								device->compute_list_bind_compute_pipeline(list, pipeline);
							}
							for (uint32_t s = 0; s < dispatch.set_count; ++s) {
								const RID set_rid = request->resources[dispatch.first_set_slot + s].primary;
								if (!continuing_compute_list ||
										s >= cl.state.set_count ||
										!cl.state.sets[s].bound ||
										cl.state.sets[s].uniform_set != set_rid) {
									device->compute_list_bind_uniform_set(list, set_rid, s);
								}
							}
							obs = device->_record_source_dispatch(
									identity, list, dispatch.groups_x, dispatch.groups_y, dispatch.groups_z,
									request->attachment->payload + act.payload_offset, dispatch.push_bytes);
							if (obs.state == CheckedRecordAppend::State::Rejected) {
								obs.state = CheckedRecordAppend::State::Unknown;
							}
						}

						auto &slot_res = tls_exec[d_idx - win_begin];
						slot_res.observed = obs;
						slot_res.seg_offset = 0;
						slot_res.seg_count = 0;
						slot_res.recorded_bytes = 0;
						slot_res.executed = true;
						slot_res.handle_preverified = recorded_via_fast && obs.handle.is_valid();
						++executed_disp_count;
						if (obs.handle.is_valid() && remaining_graph_room > 0u) {
							--remaining_graph_room;
						}
						if (remaining_unexecuted > 0u) {
							--remaining_unexecuted;
						}
						if (obs.state != CheckedRecordAppend::State::Appended) {
							commit_limit = MIN(commit_limit, d_idx);
							fatal_unknown = true;
							first_fatal_error = obs.error;
							break;
						}
						if (!any_dispatch_in_prefix || d_idx > last_dispatch_in_prefix) {
							last_dispatch_in_prefix = d_idx;
							any_dispatch_in_prefix = true;
						}
					}
				}
			}
		}

		uint32_t rb_to_run = 0u;
		if (!fatal_unknown) {
			for (uint32_t r_idx : tls_readbacks) {
				if (r_idx < commit_limit) {
					++rb_to_run;
				} else {
					break;
				}
			}
		}

		// Close compute list ONCE before Phase 3 readbacks, at LIST_CLOSE_AFTER, on partial/error,
		// or before a non-dispatch next sub-batch.
		const bool must_close_list = rb_to_run > 0u || fatal_unknown || commit_limit < win_end ||
				request->actions[win_end - 1u].declaration.list_boundary == GDEXTENSION_PRODUCTION_LIST_CLOSE_AFTER_V1 ||
				(win_end < target_end && request->actions[win_end].declaration.action_kind != GDEXTENSION_PRODUCTION_DISPATCH_V1);
		if (list_open && must_close_list) {
			const auto closed = device->_compute_list_end_recorded();
			list_open = device->compute_list.active;
			if (fatal_unknown && commit_limit < win_end) {
				auto &fail_res = tls_exec[commit_limit - win_begin];
				if (!fail_res.observed.handle.is_valid() && closed.is_valid()) {
					fail_res.observed.handle = closed;
					fail_res.observed.state = CheckedRecordAppend::State::KnownPrefix;
				}
			}
		}
		if (list_open && executed_disp_count > 0u) {
			// Compute list remains open across return boundary: sync ONLY the final executed wave's
			// hazard spans back to request->resources in O(final wave uses) so subsequent appends stay exact.
			if (!continuing_from_prior_list || last_exec_level > 0u) {
				bump_dispatch_epoch();
			}
			const uint32_t req_epoch = request->dispatch_barrier_epoch;
			for (uint32_t k = last_level_start_k; k < executed_disp_count; ++k) {
				const auto &act = request->actions[tls_sched_dispatches[k]];
				for (uint32_t use_index = 0; use_index < act.declaration.use_count; ++use_index) {
					const auto &use = request->uses[act.declaration.first_use + use_index].declaration;
					if (!use.byte_size || use.resource_slot >= request->resource_count) {
						continue;
					}
					const bool use_writes = is_write_access(use.access);
					const bool use_reads = is_read_access(use.access);
					if (!use_writes && !use_reads) {
						continue;
					}
					auto &res = request->resources[canonical_slot(use.resource_slot)];
					const uint64_t span_begin = use.byte_offset;
					const uint64_t span_end = range_end(use.byte_offset, use.byte_size);
					if (use_writes) {
						record_span(res.last_dispatch_write_epoch, res.last_dispatch_write_span_count, res.last_dispatch_write_spans, req_epoch, span_begin, span_end);
					}
					if (use_reads) {
						record_span(res.last_dispatch_read_epoch, res.last_dispatch_read_span_count, res.last_dispatch_read_spans, req_epoch, span_begin, span_end);
					}
				}
			}
		}

		// Phase 3: Deferred readbacks in [win_begin .. commit_limit).
		if (!fatal_unknown && rb_to_run > 0u) {
			const bool can_fast_readback_base =
#if defined(TESTS_ENABLED) && defined(MODULE_SKINNED_MESH_CAPTURE_TESTS_ENABLED)
					false;
#else
					allow_direct_rd_fast &&
					device->_recording_error() == OK &&
					!device->draw_list.active && !device->compute_list.active && !device->raytracing_list.active;
#endif
			auto &dsb = device->download_staging_buffers;
			struct QueuedReadbackBatchItem {
				uint32_t r_idx = 0;
				uint32_t seg_index = 0;
				uint32_t local_idx = 0;
				bool became_mutable = false;
			};
			thread_local LocalVector<RDG::RecordedBufferBatchCopy> tls_rb_batch_copies;
			thread_local LocalVector<RDG::ResourceTracker *> tls_rb_batch_trackers;
			thread_local LocalVector<QueuedReadbackBatchItem> tls_rb_batch_items;
			thread_local LocalVector<uint32_t> tls_rb_trk_epoch;
			thread_local uint32_t tls_rb_trk_epoch_cur = 0u;
			if (unlikely(tls_rb_trk_epoch.size() < request->resource_count)) {
				const uint32_t old_sz = tls_rb_trk_epoch.size();
				tls_rb_trk_epoch.resize(request->resource_count);
				memset(tls_rb_trk_epoch.ptr() + old_sz, 0, size_t(request->resource_count - old_sz) * sizeof(uint32_t));
			}
			auto bump_rb_trk_epoch = [&]() {
				if (++tls_rb_trk_epoch_cur == 0u) {
					memset(tls_rb_trk_epoch.ptr(), 0, size_t(tls_rb_trk_epoch.size()) * sizeof(uint32_t));
					tls_rb_trk_epoch_cur = 1u;
				}
			};
			tls_rb_batch_copies.clear();
			tls_rb_batch_trackers.clear();
			tls_rb_batch_items.clear();
			bump_rb_trk_epoch();

			uint32_t rb_rem = rb_to_run;
			auto flush_readback_batch = [&]() -> bool {
				if (tls_rb_batch_items.is_empty()) {
					return true;
				}
				const RDG::RecordHandle base = device->draw_graph.add_buffer_get_data_batch(
						VectorView(tls_rb_batch_copies.ptr(), tls_rb_batch_copies.size()),
						VectorView(tls_rb_batch_trackers.ptr(), tls_rb_batch_trackers.size()));
				const bool ok = base.is_valid();
				const bool base_verified = ok && device->draw_graph.contains_record(base);
				for (uint32_t k = 0; k < tls_rb_batch_items.size(); ++k) {
					const auto &qi = tls_rb_batch_items[k];
					CheckedRecordAppend obs = id_probe;
					obs.became_mutable = qi.became_mutable;
					if (ok) {
						const RDG::RecordHandle h = { base.graph_instance, base.graph_frame, base.kind, base.index, k };
						obs.handle = h;
						obs.error = OK;
						obs.state = CheckedRecordAppend::State::Appended;
						tls_segments[qi.seg_index].handle = h;
						auto &cur_frame = device->frames[device->frame];
						if (qi.local_idx < cur_frame.download_buffer_copy_handles.size()) {
							cur_frame.download_buffer_copy_handles[qi.local_idx] = h;
						}
					} else {
						obs.error = FAILED;
						obs.state = CheckedRecordAppend::State::Unknown;
					}
					auto &slot_res = tls_exec[qi.r_idx - win_begin];
					slot_res.observed = obs;
					slot_res.seg_offset = qi.seg_index;
					slot_res.seg_count = ok ? 1u : 0u;
					slot_res.executed = true;
					slot_res.handle_preverified = base_verified;
					if (ok && remaining_graph_room > 0u) {
						--remaining_graph_room;
					}
					if (rb_rem > 0u) {
						--rb_rem;
					}
					if (ok && any_dispatch_in_prefix && qi.r_idx < last_dispatch_in_prefix) {
						++win_deferred_readbacks;
					}
				}
				const uint32_t first_fail_idx = tls_rb_batch_items[0].r_idx;
				tls_rb_batch_copies.clear();
				tls_rb_batch_trackers.clear();
				tls_rb_batch_items.clear();
				bump_rb_trk_epoch();
				if (!ok) {
					commit_limit = MIN(commit_limit, first_fail_idx);
					fatal_unknown = true;
					first_fatal_error = FAILED;
					return false;
				}
				return true;
			};

			if (likely(can_fast_readback_base && rb_to_run > 0u)) {
				auto &cur_frame = device->frames[device->frame];
				cur_frame.download_buffer_staging_buffers.reserve(cur_frame.download_buffer_staging_buffers.size() + rb_to_run);
				cur_frame.download_buffer_copy_regions.reserve(cur_frame.download_buffer_copy_regions.size() + rb_to_run);
				cur_frame.download_buffer_copy_handles.reserve(cur_frame.download_buffer_copy_handles.size() + rb_to_run);
				cur_frame.download_buffer_get_data_requests.reserve(cur_frame.download_buffer_get_data_requests.size() + rb_to_run);
			}
			const uint32_t rb_total = tls_readbacks.size();
			const uint32_t *rb_idx_ptr = tls_readbacks.ptr();
			for (uint32_t ri = 0; ri < rb_total; ++ri) {
#if defined(__GNUC__) || defined(__clang__)
				if (ri + 4u < rb_total) {
					const uint32_t pf_r = rb_idx_ptr[ri + 4u];
					if (likely(pf_r < commit_limit)) {
						const auto &pf_act = request->actions[pf_r];
						__builtin_prefetch(&pf_act, 0, 1);
						__builtin_prefetch(&request->readbacks[pf_act.readback_slot], 1, 1);
					}
				}
#endif
				const uint32_t r_idx = rb_idx_ptr[ri];
				if (r_idx >= commit_limit) {
					break;
				}
				const auto &act = request->actions[r_idx];
				auto &cell = request->readbacks[act.readback_slot];
				const auto &decl = cell.declaration;
				auto *readback = &cell.capture;
				if (likely(can_fast_readback_base && decl.byte_size > 0 && remaining_graph_room > tls_rb_batch_items.size() &&
							!dsb.blocks.is_empty() && decl.byte_size <= uint64_t(dsb.block_size) &&
							readback->state && readback->state->request_serial && readback->bytes &&
							readback->byte_capacity == decl.byte_size && readback->state->issued == 0 &&
							!readback->state->delivered && readback->state->error == OK)) {
					const RID src_rid = request->resources[decl.resource_slot].primary;
					RenderingDevice::Buffer *buf = (decl.resource_slot < tls_tc_epoch.size() && tls_tc_epoch[decl.resource_slot] == hz_epoch)
							? tls_slot_buffers[decl.resource_slot]
							: device->storage_buffer_owner.get_or_null(src_rid);
					if (likely(buf && buf->driver_id && buf->backing_serial && buf->transfer_worker_index < 0 &&
								decl.byte_offset <= buf->size && decl.byte_size <= buf->size - decl.byte_offset &&
								(readback->state->backing_serial == 0 ||
										(readback->state->backing_serial == buf->backing_serial &&
												readback->state->offset == decl.byte_offset &&
												readback->state->size == decl.byte_size)))) {
						const uint32_t copy_bytes = uint32_t(decl.byte_size);
						uint32_t alloc_off = 0u;
						bool staging_ready = false;
						if (likely(dsb.blocks[dsb.current].frame_used == device->frames_drawn)) {
							const uint32_t aligned_off = (dsb.blocks[dsb.current].fill_amount + 31u) & ~31u;
							if (likely(aligned_off < dsb.block_size && copy_bytes < dsb.block_size - aligned_off)) {
								alloc_off = aligned_off;
								staging_ready = true;
							}
						}
						if (unlikely(!staging_ready)) {
							uint32_t alloc_sz = 0u;
							RenderingDevice::StagingRequiredAction req_act = RenderingDevice::STAGING_REQUIRED_ACTION_NONE;
							if (device->_staging_buffer_allocate(dsb, copy_bytes, 32u, alloc_off, alloc_sz, req_act, false) == OK &&
									alloc_sz == copy_bytes) {
								if (req_act != RenderingDevice::STAGING_REQUIRED_ACTION_NONE) {
									if (!flush_readback_batch()) {
										break;
									}
									if (device->_staging_buffer_execute_required_action(dsb, req_act) == OK) {
										staging_ready = true;
									}
								} else {
									staging_ready = true;
								}
							}
						}
						if (likely(staging_ready)) {
							auto &state = *readback->state;
							state.backing_serial = buf->backing_serial;
							state.offset = uint32_t(decl.byte_offset);
							state.size = copy_bytes;
							state.owned_bytes = readback->byte_capacity;
							bool became_mutable = false;
							if (unlikely(buf->draw_tracker == nullptr && device->_buffer_make_mutable(buf, src_rid))) {
								if (!flush_readback_batch()) {
									break;
								}
								became_mutable = true;
								readback->became_mutable = true;
								device->draw_graph.add_synchronization();
							}
							auto &blk = dsb.blocks.write[dsb.current];
							auto &cur_frame = device->frames[device->frame];
							const uint32_t local_idx = cur_frame.download_buffer_copy_regions.size();
							const RDD::BufferCopyRegion region{ uint32_t(decl.byte_offset), alloc_off, copy_bytes };
							cur_frame.download_buffer_staging_buffers.push_back(blk.driver_id);
							cur_frame.download_buffer_copy_regions.push_back(region);
							cur_frame.download_buffer_copy_handles.push_back(RDG::RecordHandle());
							blk.fill_amount = alloc_off + copy_bytes;
							dsb.used = true;

							RenderingDevice::BufferGetDataRequest bgdr;
							bgdr.buffer = src_rid;
							bgdr.frame_local_index = local_idx;
							bgdr.frame_local_count = 1;
							bgdr.size = copy_bytes;
							bgdr.result_offset = 0;
							bgdr.final_segment = true;
							bgdr.capture = readback;
							cur_frame.download_buffer_get_data_requests.push_back(bgdr);
							state.issued += copy_bytes;

							if (buf->draw_tracker) {
								const uint32_t c_slot = canonical_slot(decl.resource_slot);
								if (tls_rb_trk_epoch[c_slot] != tls_rb_trk_epoch_cur) {
									tls_rb_trk_epoch[c_slot] = tls_rb_trk_epoch_cur;
									tls_rb_batch_trackers.push_back(buf->draw_tracker);
								}
							}
							RDG::RecordedBufferBatchCopy copy;
							copy.source = buf->driver_id;
							copy.destination = blk.driver_id;
							copy.region = region;
							tls_rb_batch_copies.push_back(copy);

							const uint32_t seg_index = tls_segments.size();
							tls_segments.push_back({ RDG::RecordHandle(), 0u, copy_bytes });
							tls_rb_batch_items.push_back({ r_idx, seg_index, local_idx, became_mutable });
							continue;
						}
					}
				}
				if (!flush_readback_batch()) {
					break;
				}
				const uint32_t cap = remaining_graph_room > (rb_rem - 1u)
						? (remaining_graph_room - (rb_rem - 1u))
						: 1u;
				if (unlikely(tls_scratch_segs.size() < cap)) {
					tls_scratch_segs.resize(cap);
				}
				BufferUploadSourceSegment *seg_buf = tls_scratch_segs.ptr();
				readback->segments = seg_buf;
				readback->segment_stride = sizeof(BufferUploadSourceSegment);
				readback->capacity = cap;
				readback->count = 0;
				CheckedRecordAppend obs = id_probe;
				obs.error = device->_buffer_get_data_async(
						request->resources[decl.resource_slot].primary,
						Callable(),
						uint32_t(decl.byte_offset),
						uint32_t(decl.byte_size),
						{},
						readback);
				if (readback->count) {
					obs.handle = readback->segment(readback->count - 1).handle;
					obs.state = readback->state->issued == decl.byte_size
							? CheckedRecordAppend::State::Appended
							: CheckedRecordAppend::State::KnownPrefix;
				}
				auto &slot_res = tls_exec[r_idx - win_begin];
				slot_res.observed = obs;
				slot_res.seg_offset = tls_segments.size();
				slot_res.seg_count = readback->count;
				slot_res.executed = true;
				for (uint32_t s = 0; s < readback->count; ++s) {
					tls_segments.push_back(seg_buf[s]);
				}
				remaining_graph_room = remaining_graph_room > readback->count ? (remaining_graph_room - readback->count) : 0u;
				readback->segments = nullptr;
				readback->capacity = 0;
				if (rb_rem > 0u) {
					--rb_rem;
				}
				if (obs.state == CheckedRecordAppend::State::Appended) {
					if (any_dispatch_in_prefix && r_idx < last_dispatch_in_prefix) {
						++win_deferred_readbacks;
					}
				} else {
					commit_limit = MIN(commit_limit, r_idx);
					first_fatal_error = obs.error;
					if (obs.state == CheckedRecordAppend::State::Unknown) {
						fatal_unknown = true;
					}
					break;
				}
			}
			if (!fatal_unknown) {
				(void)flush_readback_batch();
			}
		}

		val_cache.rid_index_active = false;
		device->production_recording_request = nullptr;
		relock_mutex_after_call();
		CRASH_COND(request->serial != serial || !request->capture_inflight);
		--request->capture_inflight;
		request->compute_list_open = list_open;

		r_result->encoder_switches += win_encoder_switches;
		r_result->hoisted_uploads += win_hoisted_uploads;
		r_result->deferred_readbacks += win_deferred_readbacks;

		// Capture graph facts in TRUE GPU execution order (Phase 1 -> Wave-Scheduled Phase 2 -> Phase 3)
		// so draw_graph RecordHandles remain monotonically ascending per kind (avoiding
		// graph_handle_index HashMap materialization on every wave).
		const bool fast_graph_capture_ok = request->frozen &&
				uint32_t(device->frame) < device->frames.size() &&
				device->frames[device->frame].qualification_epoch != 0ull;
		const uint32_t cap_dev_frame = fast_graph_capture_ok ? uint32_t(device->frame) : 0u;
		const uint64_t cap_dev_epoch = fast_graph_capture_ok ? device->frames[device->frame].qualification_epoch : 0ull;
		const uint64_t cap_dg_instance = device->draw_graph.graph_instance;
		const uint64_t cap_dg_frame = uint64_t(device->draw_graph.tracking_frame);
		const bool cap_lazy_top = request->lazy_top_cells;
		const bool cap_native_batch_enabled = request->native_batch_enabled;
		const uint32_t cap_graph_start = request->graph_count;
		uint32_t cap_fast_captured = 0;
		bool cap_any_captured = false;
		const bool can_fuse_commit = !fatal_unknown &&
				commit_limit == win_end &&
				!request->source_device_lost &&
				!request->effects_pending &&
				(tls_uploads.size() + executed_disp_count + tls_readbacks.size()) == win_count;
		bool all_fused_committed = can_fuse_commit;
		auto capture_one_graph_fast = [&](ProductionActionCell &p_act, uint64_t p_ordinal, const CheckedRecordAppend &p_append, const RDG::RecordHandle &p_handle, bool p_preverified) -> Error {
			if (unlikely(!fast_graph_capture_ok)) {
				CheckedRecordAppend seg = p_append;
				seg.handle = p_handle;
				return production_capture_graph_locked(*request, *device, p_ordinal, seg);
			}
			const auto &handle = p_handle;
			if (likely(p_preverified)) {
				if (unlikely(!handle.is_valid() ||
							handle.graph_instance != cap_dg_instance ||
							handle.graph_frame != cap_dg_frame ||
							request->graph_count >= request->capacity.graph_memberships ||
							p_ordinal >= request->action_count || p_act.request != request ||
							p_act.declaration.action_ordinal != p_ordinal)) {
					CheckedRecordAppend seg = p_append;
					seg.handle = p_handle;
					return production_capture_graph_locked(*request, *device, p_ordinal, seg);
				}
			} else if (unlikely(!p_append.operation_bound ||
							   p_append.operation.owner_request_nonce != request->operation.owner_request_nonce ||
							   p_append.operation.library_generation != request->attachment->library_generation ||
							   p_append.operation.record_generation != request->operation.record_generation ||
							   p_append.operation.record_range_begin != request->operation.canonical_begin ||
							   p_append.operation.record_range_end != request->operation.canonical_end ||
							   !handle.is_valid() || request->graph_count >= request->capacity.graph_memberships ||
							   !device->draw_graph.contains_record(handle) ||
							   p_ordinal >= request->action_count || p_act.request != request ||
							   p_act.declaration.action_ordinal != p_ordinal)) {
				CheckedRecordAppend seg = p_append;
				seg.handle = p_handle;
				return production_capture_graph_locked(*request, *device, p_ordinal, seg);
			}
			const auto &declaration = p_act.declaration;
			const uint32_t existing = request->find_graph_by_handle(handle);
			if (unlikely(existing != UINT32_MAX)) {
				const auto &old = request->graphs[existing];
				return old.fact.action_ordinal == p_ordinal &&
								old.fact.canonical_suboperation == declaration.canonical_suboperation &&
								old.fact.source_recipe_substep == declaration.source_recipe_substep
						? OK
						: ERR_INVALID_DATA;
			}
			const uint32_t g = request->graph_count++;
			auto &cell = request->graphs[g];
			if (likely(cap_lazy_top)) {
				cell.init_captured_fast(request, handle, cap_dev_frame, cap_dev_epoch, p_ordinal, declaration.canonical_suboperation, declaration.source_recipe_substep, cap_native_batch_enabled);
				++request->pending_graph_count;
			} else {
				cell.handle = handle;
				cell.device_frame = cap_dev_frame;
				cell.device_epoch = cap_dev_epoch;
				if (!cell.pending) {
					cell.pending = true;
					++request->pending_graph_count;
				}
				cell.action_next_graph = UINT32_MAX;
				cell.first_native = UINT32_MAX;
				cell.last_native = UINT32_MAX;
				cell.fact.action_ordinal = p_ordinal;
				cell.fact.canonical_suboperation = declaration.canonical_suboperation;
				cell.fact.source_recipe_substep = declaration.source_recipe_substep;
				cell.fact.graph_instance = handle.graph_instance;
				cell.fact.graph_frame = handle.graph_frame;
				cell.fact.graph_kind = handle.kind;
				cell.fact.graph_index = handle.index;
				cell.fact.graph_offset = handle.offset;
				cell.fact.command_slot = UINT32_MAX;
				cell.fact.membership_parent = UINT32_MAX;
				cell.fact.phase = 1;
			}
			if (likely(p_act.first_graph == UINT32_MAX)) {
				p_act.first_graph = g;
			} else {
				request->graphs[p_act.last_graph].action_next_graph = g;
			}
			p_act.last_graph = g;
			request->index_graph_handle(g, handle);
			++cap_fast_captured;
			cap_any_captured = true;
			return OK;
		};
		auto capture_action_graphs = [&](uint32_t p_ordinal) {
			auto &slot_res = tls_exec[p_ordinal - win_begin];
			if (unlikely(!slot_res.executed)) {
				all_fused_committed = false;
				return;
			}
			auto &act = request->actions[p_ordinal];
			slot_res.first_graph = request->graph_count;
			CheckedRecordAppend &obs = slot_res.observed;
			for (uint32_t s = 0; s < slot_res.seg_count; ++s) {
				if (unlikely(capture_one_graph_fast(act, act.declaration.action_ordinal, obs, tls_segments[slot_res.seg_offset + s].handle, slot_res.handle_preverified) != OK)) {
					obs.state = CheckedRecordAppend::State::Unknown;
				}
			}
			if (slot_res.seg_count == 0u && obs.handle.is_valid() &&
					unlikely(capture_one_graph_fast(act, act.declaration.action_ordinal, obs, obs.handle, slot_res.handle_preverified) != OK)) {
				obs.state = CheckedRecordAppend::State::Unknown;
			}
			slot_res.graph_count = request->graph_count - slot_res.first_graph;
			if (likely(all_fused_committed)) {
				if (likely(obs.state == CheckedRecordAppend::State::Appended)) {
					if (act.declaration.action_kind == GDEXTENSION_PRODUCTION_UPLOAD_V1) {
						act.recorded_bytes = slot_res.recorded_bytes;
					}
					act.original_append = obs;
				} else {
					all_fused_committed = false;
				}
			}
		};
		for (uint32_t ui = 0; ui < tls_uploads.size(); ++ui) {
#if defined(__GNUC__) || defined(__clang__)
			if (ui + 4u < tls_uploads.size()) {
				const uint32_t pf_ord = tls_uploads[ui + 4u];
				__builtin_prefetch(&request->actions[pf_ord], 1, 1);
				__builtin_prefetch(&tls_exec[pf_ord - win_begin], 0, 1);
			}
			if (request->graph_count + 4u < request->capacity.graph_memberships) {
				__builtin_prefetch(&request->graphs[request->graph_count + 4u], 1, 1);
			}
#endif
			capture_action_graphs(tls_uploads[ui]);
		}
		for (uint32_t k = 0; k < executed_disp_count; ++k) {
#if defined(__GNUC__) || defined(__clang__)
			if (k + 4u < executed_disp_count) {
				const uint32_t pf_ord = tls_sched_dispatches[k + 4u];
				__builtin_prefetch(&request->actions[pf_ord], 1, 1);
				__builtin_prefetch(&tls_exec[pf_ord - win_begin], 0, 1);
			}
			if (request->graph_count + 4u < request->capacity.graph_memberships) {
				__builtin_prefetch(&request->graphs[request->graph_count + 4u], 1, 1);
			}
#endif
			capture_action_graphs(tls_sched_dispatches[k]);
		}
		for (uint32_t ri = 0; ri < tls_readbacks.size(); ++ri) {
#if defined(__GNUC__) || defined(__clang__)
			if (ri + 4u < tls_readbacks.size()) {
				const uint32_t pf_ord = tls_readbacks[ri + 4u];
				__builtin_prefetch(&request->actions[pf_ord], 1, 1);
				__builtin_prefetch(&tls_exec[pf_ord - win_begin], 0, 1);
			}
			if (request->graph_count + 4u < request->capacity.graph_memberships) {
				__builtin_prefetch(&request->graphs[request->graph_count + 4u], 1, 1);
			}
#endif
			capture_action_graphs(tls_readbacks[ri]);
		}
		if (likely(cap_fast_captured > 0u)) {
			request->revision += uint64_t(cap_fast_captured);
		}
		if (likely(cap_lazy_top && request->graph_count > cap_graph_start)) {
			if (request->graph_count > request->graphs_touched_hwm) {
				request->graphs_touched_hwm = request->graph_count;
			}
			if (request->attachment && request->attachment->graphs) {
				const uint32_t first_idx = uint32_t(&request->graphs[cap_graph_start] - request->attachment->graphs);
				const uint32_t last_idx = uint32_t(&request->graphs[request->graph_count - 1u] - request->attachment->graphs);
				if (last_idx >= request->attachment->graphs_hwm) {
					const uint64_t reclaim_lo = MAX(uint64_t(first_idx), uint64_t(request->attachment->graphs_hwm));
					request->attachment->graphs_reclaim_top_lwm = MIN(request->attachment->graphs_reclaim_top_lwm, reclaim_lo);
				}
			}
		}
		if (cap_any_captured) {
			production_append_effect_enter_locked(*request);
			device->frames_pending_resources_for_processing = uint32_t(device->frames.size());
		}

		// If a wave-reordered failure left an earlier ordinal unexecuted, clamp commit_limit so
		// request->next_action never skips past an unexecuted ordinal.
		if (unlikely(fatal_unknown || commit_limit < win_end)) {
			for (uint32_t k = 0; k < win_count; ++k) {
				if (!tls_exec[k].executed) {
					commit_limit = MIN(commit_limit, win_begin + k);
					break;
				}
			}
		}

		// Commit action state in STRICT MONOTONIC ORDINAL ORDER [win_begin .. win_end).
		// When all_fused_committed holds, every action in [win_begin .. win_end) was already
		// committed inline while hot in L1D during capture_action_graphs, eliminating the
		// second 3 MB sweep over ProductionActionCell.
		bool stopped = false;
		Error stop_error = OK;
		if (likely(all_fused_committed)) {
			request->revision += uint64_t(win_count);
			request->next_action += win_count;
			r_result->actions_appended += win_count;
			production_physical_frame->append_calls += win_count;
			if (likely(win_count > 0u)) {
				const auto &last_res = tls_exec[win_count - 1u];
				update_control_append(win_end - 1u, last_res.first_graph, last_res.graph_count, last_res.observed);
			}
		} else {
			bool have_last_append = false;
			uint32_t last_append_k = 0;
			uint32_t commit_revisions = 0;
			uint32_t commit_appended = 0;
			uint32_t commit_append_calls = 0;
			ProductionActionCell *actions_ptr = request->actions;
			BatchActionExec *commit_exec_ptr = tls_exec.ptr();
			for (uint32_t k = 0; k < win_count; ++k) {
#if defined(__GNUC__) || defined(__clang__)
				if (k + 4u < win_count) {
					__builtin_prefetch(&actions_ptr[win_begin + k + 4u], 1, 1);
					__builtin_prefetch(&commit_exec_ptr[k + 4u], 0, 1);
				}
#endif
				const uint32_t ordinal = win_begin + k;
				auto &slot_res = commit_exec_ptr[k];
				if (unlikely(!slot_res.executed)) {
					if (!stopped) {
						stopped = true;
						stop_error = first_fatal_error != OK ? first_fatal_error : FAILED;
					}
					continue;
				}
				auto &act = actions_ptr[ordinal];
				CheckedRecordAppend &obs = slot_res.observed;
				if (act.declaration.action_kind == GDEXTENSION_PRODUCTION_UPLOAD_V1) {
					act.recorded_bytes = slot_res.recorded_bytes;
				}
				if (unlikely(obs.state == CheckedRecordAppend::State::KnownPrefix && act.declaration.action_kind != GDEXTENSION_PRODUCTION_UPLOAD_V1)) {
					request->cancelled = true;
				}
				if (unlikely(request->source_device_lost || obs.state == CheckedRecordAppend::State::Unknown)) {
					request->effects_pending = true;
					obs.state = CheckedRecordAppend::State::Unknown;
				}
				act.original_append = obs;
				++commit_revisions;
				if (likely(!stopped && ordinal < commit_limit && obs.state == CheckedRecordAppend::State::Appended && !request->effects_pending)) {
					++commit_appended;
					++commit_append_calls;
					have_last_append = true;
					last_append_k = k;
				} else if (!stopped) {
					++commit_append_calls;
					have_last_append = true;
					last_append_k = k;
					stopped = true;
					stop_error = obs.error;
				} else {
					// Extra action that was hoisted onto RD before an earlier failure:
					// its graph facts were captured above; mark effects_pending so disposal stays exact.
					request->effects_pending = true;
				}
			}
			request->revision += uint64_t(commit_revisions);
			request->next_action += commit_appended;
			r_result->actions_appended += commit_appended;
			production_physical_frame->append_calls += commit_append_calls;
			if (have_last_append) {
				const auto &last_res = commit_exec_ptr[last_append_k];
				update_control_append(win_begin + last_append_k, last_res.first_graph, last_res.graph_count, last_res.observed);
			}
		}

		if (stopped) {
			return r_result->status = window_result(stop_error);
		}
	}

	return r_result->status = window_result(OK);
}

GDExtensionDeviceSessionResultV1 Registry::production_close_segment(ProductionPhysicalContextRef context, GDExtensionProductionRequestRefV1 ref, GDExtensionProductionSegmentV1 *out) {
	if (!window_aligned(out)) {
		return window_result(ERR_INVALID_PARAMETER);
	}
	uint64_t begin = 0;
	{
		Lock lock(*this);
		ProductionRequest *request = nullptr;
		RenderingDevice *device = nullptr;
		const Error error = production_physical_request_locked(context, ref, request, device, false);
		if (error != OK) {
			return window_result(error);
		}
		if (request->contract_version != 1) {
			return window_result(ERR_INVALID_DATA);
		}
		begin = request->operation.canonical_begin;
	}
	GDExtensionProductionSegmentV2 value = {};
	const auto result = production_close_segment_v2(context, ref, &value, 1);
	if (value.abi.abi_version) {
		*out = production_legacy_projection(value, begin);
	}
	return result;
}

void Registry::production_begin_simulation_timestamp(ProductionPhysicalContextRef context, GDExtensionProductionRequestRefV1 ref, uint32_t profile_id) {
	Lock lock(*this);
	ProductionRequest *request = nullptr;
	RenderingDevice *device = nullptr;
	if (profile_id >= 64 || production_physical_request_locked(context, ref, request, device, true) != OK) {
		return;
	}
	auto &scope = *production_physical_frame;
	if (request->next_action >= request->action_count ||
			uint32_t(device->frame) >= device->frames.size() ||
			device->_recording_error() != OK || device->compute_list.active ||
			device->draw_list.active || device->raytracing_list.active) {
		return;
	}
	// If an earlier span is still open in this physical frame, only rotate to a new span
	// once the previous span actually recorded graph work (prevents duplicate empty spans).
	if (scope.profile_frame >= 0 && request->graph_count <= scope.profile_graph_begin) {
		return;
	}
	const auto &gpu_frame = device->frames[device->frame];
	if (!gpu_frame.timestamp_pool) {
		return;
	}
#if defined(ANDROID_ENABLED) || defined(IOS_ENABLED)
	// Align 1-in-4 (15 Hz) mobile Tier-1 compute timestamp cadence with Tier-2 waves and
	// render_forward_mobile's ange_vfx_frag_b/e gate.
	const uint64_t target_frame = RSG::rasterizer
			? (RSG::rasterizer->get_frame_number() +
					  ((RSG::viewport && RSG::viewport->is_camera_invocation_active()) ? 0ull : 1ull))
			: gpu_frame.index;
	if ((target_frame & 3ull) != 0ull) {
		return;
	}
	constexpr uint32_t kMaxTier1PairsPerFrame = 4u;
#else
	constexpr uint32_t kMaxTier1PairsPerFrame = 32u;
#endif
	struct Tier1TimestampFrameState {
		const Registry *registry = nullptr;
		const RenderingDevice *device = nullptr;
		int frame = -1;
		uint64_t epoch = 0;
		uint32_t used_id_mask = 0u;
		uint32_t pair_count = 0u;
		uint32_t next_id = 0u;
	};
	static Tier1TimestampFrameState s_tier1_ts_state;
	if (s_tier1_ts_state.registry != this || s_tier1_ts_state.device != device ||
			s_tier1_ts_state.frame != device->frame ||
			s_tier1_ts_state.epoch != gpu_frame.qualification_epoch ||
			gpu_frame.timestamp_count == 0) {
		s_tier1_ts_state.registry = this;
		s_tier1_ts_state.device = device;
		s_tier1_ts_state.frame = device->frame;
		s_tier1_ts_state.epoch = gpu_frame.qualification_epoch;
		s_tier1_ts_state.used_id_mask = 0u;
		s_tier1_ts_state.pair_count = 0u;
		s_tier1_ts_state.next_id = 0u;
	}
	if (s_tier1_ts_state.pair_count >= kMaxTier1PairsPerFrame) {
		return;
	}
	const bool closing_prev = scope.profile_frame >= 0 &&
			scope.profile_frame == device->frame &&
			scope.profile_epoch == gpu_frame.qualification_epoch;
	const uint32_t needed_slots = closing_prev ? 3u : 2u;
	if (gpu_frame.timestamp_count >= device->max_timestamp_query_elements ||
			device->max_timestamp_query_elements - gpu_frame.timestamp_count < needed_slots) {
		return;
	}
	// Reserve distinct Tier-1 IDs strictly in 0..31 so they never collide with Tier-2's 32..63
	// or with an earlier Tier-1 request in the same GPU frame.
	uint32_t resolved_id = UINT32_MAX;
	if (profile_id < 32u && (s_tier1_ts_state.used_id_mask & (1u << profile_id)) == 0u) {
		resolved_id = profile_id;
	} else {
		for (uint32_t k = 0u; k < 32u; ++k) {
			const uint32_t cand = (s_tier1_ts_state.next_id + k) & 31u;
			if ((s_tier1_ts_state.used_id_mask & (1u << cand)) == 0u) {
				resolved_id = cand;
				break;
			}
		}
	}
	if (resolved_id == UINT32_MAX) {
		return;
	}
	if (closing_prev) {
		device->_insert_recorded_timestamp("ange_vfx_sim_e_" + itos(scope.profile_id));
	}
	s_tier1_ts_state.used_id_mask |= (1u << resolved_id);
	s_tier1_ts_state.pair_count += 1u;
	s_tier1_ts_state.next_id = (resolved_id + 1u) & 31u;
	scope.profile_frame = device->frame;
	scope.profile_epoch = gpu_frame.qualification_epoch;
	scope.profile_id = resolved_id;
	scope.profile_graph_begin = request->graph_count;
	device->_insert_recorded_timestamp("ange_vfx_sim_b_" + itos(resolved_id));
}

GDExtensionDeviceSessionResultV1 Registry::production_close_segment_v2(ProductionPhysicalContextRef context, GDExtensionProductionRequestRefV1 ref, GDExtensionProductionSegmentV2 *out, uint32_t expected_contract) {
	if (!window_aligned(out)) {
		return window_result(ERR_INVALID_PARAMETER);
	}
	Lock lock(*this);
	ProductionRequest *request = nullptr;
	RenderingDevice *device = nullptr;
	Error error = production_physical_request_locked(context, ref, request, device, false);
	if (error == OK && request->contract_version != expected_contract) {
		return window_result(ERR_INVALID_DATA);
	}
	if (error == OK) {
		if (!device->_thread_safe_.try_lock()) {
			return window_result(ERR_BUSY);
		}
		error = production_close_lists_locked(*request, *device);
		device->_thread_safe_.unlock();
		if (error == OK) {
			error = production_close_segment_locked(*request, *out);
		}
	}
	return window_result(error);
}
GDExtensionDeviceSessionResultV1 Registry::production_ack_segment(GDExtensionProductionRequestRefV1 ref, uint64_t segment, uint64_t revision) {
	Lock lock(*this);
	ProductionRequest *request = nullptr;
	RenderingDevice *device = nullptr;
	// Exact original owner/holder/producer/device association is still required.
	// ACK returns metadata; it never admits recording or reopens sealed work.
	Error error = production_request_locked(ref, false, request, device);
	if (error == OK) {
		const auto *frame = RegistrationContext::current;
		const auto &attachment = *request->attachment;
		if (!frame || !frame->admitted || !frame->frame_id || !frame->reference || frame->reference->registry != this || frame->reference->slot != attachment.library ||
				(frame->level_phase != LevelPhase::NONE && frame->level_phase != LevelPhase::DEINITIALIZE && frame->level_phase != LevelPhase::PRODUCTION_METADATA) ||
				!records[attachment.library].active_callbacks || !attachment.holder || !attachment.holder->typed_code_hold || attachment.holder->terminal_action != attachment.terminal_action || attachment.holder->acquired_thread != records[attachment.library].owner_thread || attachment.holder->generation != records[attachment.library].snapshot.library_generation || attachment.holder->handle_serial != records[attachment.library].producer_code_holder) {
			error = ERR_UNAUTHORIZED;
		}
	}
	if (error == OK && request->control.state != ProductionControlState::OWNER_CONSUMED) {
		error = ERR_BUSY;
	}
	if (error == OK) {
		error = production_ack_segment_locked(*request, segment, revision);
	}
	return window_result(error);
}

thread_local ProductionCleanupExtent *ProductionCleanupExtent::current = nullptr;
ProductionCleanupExtent::ProductionCleanupExtent() : previous(current) {
	current = this;
}
ProductionCleanupExtent::~ProductionCleanupExtent() {
	CRASH_COND(current != this);
	current = previous;
}

bool Registry::is_production_metadata_entry() {
	if (ProductionCleanupExtent::denies_new_work()) {
		return true;
	}
	// A nested ordinary entry cannot erase this dynamic restriction; it is not
	// tied to a target RD, so changing device cannot recover normal work access.
	for (auto *frame = RegistrationContext::current; frame; frame = frame->previous) {
		if (frame->level_phase == LevelPhase::PRODUCTION_METADATA) {
			return true;
		}
	}
	return false;
}
bool Registry::production_metadata_engine_call_allowed(const StringName &class_name, const StringName &method) {
	if (!is_production_metadata_entry()) {
		return true;
	}
	// Original owner service clock and existing object/ref release remain their
	// original mechanisms. No ordinary engine work or deferred dispatch is part
	// of this accepted metadata service. Native returns use the typed ABI.
	return (class_name == "Time" && (method == "get_ticks_usec" || method == "get_ticks_msec")) ||
			(class_name == "RefCounted" && method == "unreference") || method == "free" || method == "get_instance_id";
}

void Registry::production_metadata_pump() {
	Lock lock(*this);
	const LocalVector<uint32_t> *active_att = production_active_attachment_slots(*this);
	if (!active_att) {
		return;
	}
	uint32_t att_stack[16];
	LocalVector<uint32_t> att_heap;
	uint32_t *att_slots = att_stack;
	const uint32_t att_count = active_att->size();
	if (att_count > 16u) {
		att_heap.resize(att_count);
		att_slots = att_heap.ptr();
	}
	std::memcpy(att_slots, active_att->ptr(), sizeof(uint32_t) * att_count);

	for (uint32_t a_i = 0; a_i < att_count; ++a_i) {
		const uint32_t slot = att_slots[a_i];
		auto *attachment = production_attachments[slot];
		if (!attachment || !attachment->metadata_receiver || !attachment->metadata_pending || attachment->metadata_active) {
			continue;
		}
		auto &record = records[attachment->library];
		if (record.owner_thread != Thread::get_caller_id() || !record.occupied || record.guard_enrollment != GuardEnrollment::QUALIFIED || record.snapshot.library_generation != attachment->library_generation || record.producer_registration_serial != attachment->producer_serial || !attachment->holder || attachment->holder->pending || !attachment->holder->typed_code_hold || attachment->holder->handle_serial != record.producer_code_holder || attachment->holder->generation != attachment->library_generation || attachment->holder->terminal_action != attachment->terminal_action || !attachment->holder->production_children || !attachment->metadata_reference.is_valid() || !attachment->metadata_frame || !record.cleanup_reservations) {
			continue;
		}
		const auto &action = record.levels[GDEXTENSION_INITIALIZATION_SCENE].binding_action;
		if (action.serial != attachment->terminal_action || (action.services & ~live_services)) {
			continue;
		}
		// Borrow one already reserved accepted-cleanup slot; no normal admission,
		// new private/code hold, work quota or fresh serial is requested after seal.
		attachment->metadata_pending = false;
		attachment->metadata_active = true;
		--record.cleanup_reservations;
		++record.active_callbacks;
		++record.active_cleanup_by_phase[uint8_t(CleanupPhase::BINDING)];
		const auto receiver = attachment->metadata_receiver;
		void *userdata = attachment->record_receiver_userdata;
		const auto ref = GDExtensionProductionAttachmentRefV1{ instance, attachment->serial };
		RegistrationContext frame;
		frame.enter(attachment->metadata_reference, false);
		frame.frame_id = attachment->metadata_frame;
		frame.level_phase = LevelPhase::PRODUCTION_METADATA;
		unlock_mutex_for_call();
		receiver(userdata, ref);
		// The attachment refuses Close while this accepted entry is active.
		// Original borrowed views expire before its code/private credit returns.
		frame.leave();
		relock_mutex_after_call();
		CRASH_COND(production_attachments[slot] != attachment || !attachment->metadata_active);
		--record.active_cleanup_by_phase[uint8_t(CleanupPhase::BINDING)];
		--record.active_callbacks;
		++record.cleanup_reservations;
		attachment->metadata_active = false;
		if (!attachment->active_request_slots.is_empty()) { // Accepted metadata/return work stays serviceable, including FIFO Busy retries.
			attachment->metadata_pending = true;
		}
	}
}
// Core-only execution of the same original prepared action range. This runs
// inside the original physical frame and invokes no DSO receiver/Callable.
Error Registry::production_prepared_record_body(ProductionRequest &request, RenderingDevice &device, ProductionPhysicalContextRef context, const ProductionCameraInvocationBorrow &borrow) {
	const auto &invocation = borrow.get_scope();
	uint32_t actions_at_entry = UINT32_MAX;
	for (;;) {
		uint32_t ordinal = 0, kind = 0, output_kind = 0, graph_begin = 0;
		uint64_t revision = 0, serial = 0, control_serial = 0;
		GDExtensionOutputAcquireInputV1 acquire_input{};
		GDExtensionOutputSealInputV1 seal_input{};
		GDExtensionProductionPreparedActionResultV2 emitted{};
		{
			Lock lock(*this);
			ProductionRequest *original = nullptr;
			RenderingDevice *rd = nullptr;
			const Error authenticated = production_physical_request_locked(context, { instance, request.serial }, original, rd, false);
			if (authenticated != OK || original != &request || rd != &device || !request.native_prepared_executor || (!request.frozen && !request.native_static_sealed) ||
					request.control.input.kind != ProductionControlKind::RECORD || request.control.state != ProductionControlState::EXECUTING) {
				return ERR_UNAUTHORIZED;
			}
			if (request.cancelled || request.release_started || request.source_device_lost || request.effects_pending) {
				return ERR_BUSY;
			}
			if (actions_at_entry == UINT32_MAX) {
				actions_at_entry = request.next_action;
			}
			if (request.native_static_sealed) {
				const uint64_t effective_deadline = production_native_stage_effective_deadline_locked(request);
				const uint64_t now_us = OS::get_singleton()->get_ticks_usec();
				if (!effective_deadline) {
					return OK;
				}
				if (now_us >= effective_deadline) {
					if (!production_native_stage_budget_is_latched_locked(request)) {
						return OK;
					}
					// Once admitted onto the render thread, guarantee unconditional forward
					// progress (and finish any already-frozen capture-bound writer) instead
					// of returning OK with zero actions forever (BUG-199A).
					if (request.frozen || request.next_action == actions_at_entry) {
						const uint64_t slice_us = MAX(request.native_stage_budget_duration_us, uint64_t(16000));
						request.native_stage_slice_deadline_micros = now_us + slice_us;
					} else {
						return OK;
					}
				}
			}
			if (request.next_action >= request.action_count) {
				return OK;
			}
			const uint32_t limit = production_frame_append_limit(request.attachment->scene_registration, request.attachment->scene_config.max_operations, request.attachment->quote.capacity.suboperations);
			if (production_physical_frame->append_calls >= limit) {
				request.native_batch_continue = request.native_batch_enabled;
				return OK;
			}
			if (request.segment.segment != request.acknowledged_segment && !production_native_batch_frame_locked(request)) {
				return OK;
			}
			graph_begin = request.graph_count;
			ordinal = request.next_action;
			serial = request.serial;
			control_serial = request.control.serial;
			revision = request.revision;
			auto &action = request.actions[ordinal];
			if (request.native_static_sealed && !request.frozen && request.native_staged_anchor < request.action_count) {
				const auto &anchor = request.actions[request.native_staged_anchor];
				const auto &capture = invocation.get_capture();
				if (anchor.output_camera_pending && (!anchor.scene_cull_prepared || anchor.scene_cull_capture != capture)) {
					const auto &token = capture->get_token();
					if (anchor.scene_cull_attempted &&
							anchor.scene_cull_attempted_camera.view_id == token.view_id &&
							anchor.scene_cull_attempted_camera.view_epoch == token.view_epoch &&
							anchor.scene_cull_attempted_camera.capture_ordinal == token.capture_ordinal &&
							anchor.scene_cull_error != OK && anchor.scene_cull_error != ERR_BUSY) {
						return anchor.scene_cull_error;
					}
				}
			}
			if (request.native_history_fallback && !request.frozen) {
				const Error selected = production_complete_staged_camera_locked(request, request.actions[request.native_staged_anchor], borrow);
				if (selected != OK) {
					return selected;
				}
			}
			if (action.request != &request || !action.prepared || (!request.native_batch_enabled && action.native_prepared_result_valid && !action.native_prepared_result_read)) {
				return ERR_BUSY;
			}
			if (action.camera_payload_kind && !request.frozen) {
				const Error completed = production_complete_staged_camera_locked(request, request.actions[request.native_staged_anchor], borrow);
				if (completed != OK) {
					return completed;
				}
			}
			kind = action.declaration.action_kind;
			emitted.abi = production_dto_abi<GDExtensionProductionPreparedActionResultV2>();
			emitted.ref.abi = production_dto_abi<GDExtensionProductionPreparedResultRefV2>();
			emitted.ref.registry_instance = instance;
			emitted.ref.request_serial = serial;
			emitted.ref.control_serial = control_serial;
			emitted.ref.action_ordinal = ordinal;
			emitted.ref.canonical_begin = request.operation.canonical_begin;
			emitted.ref.canonical_end = request.operation.canonical_end;
			emitted.ref.canonical_suboperation = action.declaration.canonical_suboperation;
			emitted.ref.source_recipe_substep = action.declaration.source_recipe_substep;
			emitted.action_kind = kind;
			if (kind == GDEXTENSION_PRODUCTION_NATIVE_OUTPUT_V1) {
				const uint64_t source_ordinal = action.output_source_prepared ? ordinal : action.output_acquire_action_ordinal;
				if (source_ordinal >= request.action_count) {
					return ERR_UNAUTHORIZED;
				}
				auto &source = request.actions[source_ordinal];
				if (source.output_camera_pending) {
					const Error completed = production_complete_staged_camera_locked(request, source, borrow);
					if (completed != OK) {
						return completed;
					}
				}
				if (invocation.get_device() != &device || !invocation.is_recordable(&source.camera_ready_subscriber, source.preinput_camera_source)) {
					return OK;
				} // Exact window cutoff before this action, with no new effect.
				if (action.output_source_prepared && (action.output_acquire_action_ordinal == UINT64_MAX || action.output_acquire_action_ordinal == ordinal)) {
					output_kind = 1;
					acquire_input = action.output_input;
				} else if (action.output_acquire_action_ordinal < ordinal) {
					const auto &acquire = request.actions[action.output_acquire_action_ordinal];
					if (!acquire.output_plan_prepared) {
						return ERR_UNCONFIGURED;
					}
					if (acquire.output_plan.finalize_action_ordinal == ordinal) {
						output_kind = 2;
					} else if (acquire.output_plan.seal_action_ordinal == ordinal) {
						output_kind = 3;
						auto *storage = RendererRD::ParticlesStorage::get_singleton();
						auto *particles = storage ? storage->particles_owner.get_or_null(acquire.output_particles) : nullptr;
						if (!particles || !particles->external || acquire.output_slot >= particles->external->slot_count) {
							return ERR_INVALID_DATA;
						}
						const auto &slot = particles->external->slots[acquire.output_slot];
						if (slot.lease_token.size() != sizeof(seal_input.lease_token.bytes) || slot.original_request.registry_instance != instance ||
								slot.original_request.handle_serial != serial || slot.original_action_ordinal != action.output_acquire_action_ordinal || slot.lease_serial != acquire.output_lease) {
							return ERR_INVALID_DATA;
						}
						seal_input.abi = production_dto_abi<GDExtensionOutputSealInputV1>();
						seal_input.particles = acquire.output_input.particles;
						seal_input.common = acquire.output_input.common;
						memcpy(seal_input.lease_token.bytes, slot.lease_token.ptr(), sizeof(seal_input.lease_token.bytes));
						seal_input.record_token = acquire.output_record_token;
					} else {
						return ERR_INVALID_DATA;
					}
				} else {
					return ERR_INVALID_DATA;
				}
			}
			emitted.output_kind = output_kind;
		}
		const GDExtensionProductionRequestRefV1 ref{ instance, serial };
		Error error = OK;
		GDExtensionOutputAcquireResultV2 acquire_v2{};
		const bool use_acquire_v2 = output_kind == 1;
		if (output_kind == 1) {
			production_output_acquire_v2(context, ref, ordinal, &acquire_input, &acquire_v2);
			emitted.acquire.abi = production_dto_abi<GDExtensionOutputAcquireResultV1>();
			emitted.acquire.status = acquire_v2.status;
			emitted.acquire.custody = acquire_v2.custody;
			emitted.acquire.state = acquire_v2.state;
			emitted.acquire.lease_token = acquire_v2.lease_token;
			emitted.acquire.request_serial = acquire_v2.request_serial;
			emitted.acquire.action_ordinal = acquire_v2.action_ordinal;
			emitted.acquire.writable_count = MIN(acquire_v2.writable_count, 3u);
			for (uint32_t i = 0; i < 3u; ++i) {
				if (i < emitted.acquire.writable_count) {
					emitted.acquire.writables[i] = acquire_v2.writables[i];
				}
				emitted.acquire.resource_slots[i] = acquire_v2.resource_slots[i];
				emitted.acquire.use_indices[i] = acquire_v2.use_indices[i];
			}
			error = Error(emitted.acquire.status.error);
		} else if (output_kind == 2) {
			production_finalize_output(context, ref, ordinal, &emitted.finalize);
			error = Error(emitted.finalize.status.error);
		} else if (output_kind == 3) {
			production_output_seal(context, ref, &seal_input, &emitted.seal);
			error = Error(emitted.seal.status.error);
		} else {
			const auto appended = production_append_v2(context, ref, ordinal, revision, &emitted.append);
			error = Error(appended.native_error);
		}
		emitted.result = window_result(error);
		{
			Lock lock(*this);
			CRASH_COND(request.serial != serial || request.control.serial != control_serial || request.control.state != ProductionControlState::EXECUTING);
			auto &action = request.actions[ordinal];
			if (use_acquire_v2 && error == OK) {
				// Native executor replaces the former DSO pre-shader guard. Check
				// actual factory RIDs before ANY following shader writer, while
				// preserving the actual Acquire return for original-owner cleanup.
				for (uint32_t i = 0; i < acquire_v2.writable_count; ++i) {
					const auto &destination = acquire_v2.writables[i];
					if (!destination.rid || !destination.byte_length) {
						error = ERR_INVALID_DATA;
					}
					for (uint32_t j = 0; j < i; ++j) {
						if (destination.rid == acquire_v2.writables[j].rid) {
							error = ERR_INVALID_DATA;
						}
					}
					for (uint32_t r = 0; r < request.resource_count; ++r) {
						const auto &source = request.resources[r];
						if (!source.output_alias_prepared && source.imported && source.declaration.resource_kind == GDEXTENSION_PRODUCTION_STORAGE_V1 &&
								source.primary.get_id() == destination.rid) {
							error = ERR_INVALID_DATA;
						}
					}
				}
				if (error != OK) {
					emitted.result = window_result(error);
					request.cancelled = true;
				}
			}
			if (request.native_batch_enabled) {
				const Error retained = production_native_batch_result_locked(request, ordinal, graph_begin, emitted);
				if (retained != OK) {
					request.effects_pending = true;
					return retained;
				}
			} else {
				CRASH_COND(action.native_prepared_result_valid && !action.native_prepared_result_read);
				action.native_prepared_result = emitted;
				action.native_prepared_result_valid = true;
				action.native_prepared_record_consumed = false;
				action.native_prepared_result_read = false;
				++request.native_prepared_unread;
			}
			// The original receiver was void: a safe native rejection/prefix is a
			// typed action result, not a failure of the physical camera frame.
			// Unknown effects and device loss retain their original failure state.
			if (request.effects_pending || request.source_device_lost || (!output_kind && emitted.append.state == GDEXTENSION_PRODUCTION_UNKNOWN_V1)) {
				return error != OK ? error : ERR_BUSY;
			}
			if (error != OK || (!output_kind && emitted.append.state == GDEXTENSION_PRODUCTION_KNOWN_PREFIX_V1) || request.next_action <= ordinal) {
				request.native_batch_continue = request.native_batch_enabled && request.graph_count > graph_begin &&
						((!output_kind && emitted.append.state == GDEXTENSION_PRODUCTION_KNOWN_PREFIX_V1) ||
								(output_kind == 2 && emitted.finalize.state == GDEXTENSION_PRODUCTION_KNOWN_PREFIX_V1));
				return OK;
			}
		}
	}
}

GDExtensionDeviceSessionResultV1 Registry::production_prepare_native_record_v2(GDExtensionProductionRequestRefV1 ref) {
	const Error contract = production_contract_check(ref, 2);
	if (contract != OK) {
		return window_result(contract);
	}
	Lock lock(*this);
	ProductionRequest *request = nullptr;
	RenderingDevice *rd = nullptr;
	const Error resolved = production_request_locked(ref, true, request, rd, true);
	if (resolved != OK) {
		return window_result(resolved);
	}
	if (request->native_static_sealed) {
		return window_result(request->native_prepared_executor ? OK : ERR_BUSY);
	}
	if (request->frozen || request->raster_reserved || !request->action_count || request->next_action || request->graph_count || request->native_count ||
			request->capture_inflight || request->effects_pending || request->native_prepared_unread) {
		return window_result(ERR_BUSY);
	}
	bool has_anchor = false;
	uint32_t anchors = 0;
	for (uint32_t i = 0; i < request->action_count; ++i) {
		const auto &action = request->actions[i];
		if (action.request != request || action.declaration.action_ordinal != i || !action.prepared) {
			return window_result(ERR_UNCONFIGURED);
		}
		if (action.declaration.action_kind == GDEXTENSION_PRODUCTION_NATIVE_OUTPUT_V1) {
			if (action.output_source_prepared && !action.output_roles_pending_v3 && (action.output_acquire_action_ordinal == UINT64_MAX || action.output_acquire_action_ordinal == i)) {
				has_anchor = true;
				++anchors;
				continue;
			}
			if (action.output_acquire_action_ordinal >= i) {
				return window_result(ERR_UNCONFIGURED);
			}
			const auto &acquire = request->actions[action.output_acquire_action_ordinal];
			if (!acquire.output_plan_prepared || (acquire.output_plan.finalize_action_ordinal != i && acquire.output_plan.seal_action_ordinal != i)) {
				return window_result(ERR_UNCONFIGURED);
			}
		} else if (action.declaration.action_kind != GDEXTENSION_PRODUCTION_DISPATCH_V1 && action.declaration.action_kind != GDEXTENSION_PRODUCTION_COPY_V1 &&
				action.declaration.action_kind != GDEXTENSION_PRODUCTION_UPLOAD_V1 && action.declaration.action_kind != GDEXTENSION_PRODUCTION_READBACK_V1) {
			return window_result(ERR_UNAVAILABLE);
		}
	}
	if (!has_anchor) {
		return window_result(ERR_UNCONFIGURED);
	}
	if (request->native_staged_anchor != UINT64_MAX) {
		if (anchors != 1 || request->native_staged_anchor >= request->action_count || !request->actions[request->native_staged_anchor].output_camera_pending) {
			return window_result(ERR_UNAVAILABLE);
		}
		const auto &anchor = request->actions[request->native_staged_anchor];
		const bool already_subscribed = anchor.host_view_received && anchor.camera_ready_subscriber.subscribed;
		const bool deferred_subscribe_ready = anchor.host_view_prepared && anchor.camera_ready_viewport.is_valid() && anchor.host_view_camera.is_valid() && anchor.camera_ready_subscriber.registry == this;
		if ((!already_subscribed && !deferred_subscribe_ready) || anchor.camera_ready_subscriber.closed || anchor.camera_ready_subscriber.released) {
			return window_result(ERR_UNCONFIGURED);
		}
		const uint64_t now_us = OS::get_singleton()->get_ticks_usec();
		const uint64_t effective_deadline = production_native_stage_effective_deadline_locked(*request);
		if (!effective_deadline) {
			return window_result(ERR_BUSY);
		}
		if (now_us >= effective_deadline) {
			if (!production_native_stage_budget_is_latched_locked(*request)) {
				return window_result(ERR_BUSY);
			}
			const uint64_t slice_us = MAX(request->native_stage_budget_duration_us, uint64_t(16000));
			request->native_stage_slice_deadline_micros = now_us + slice_us;
		}
		if (!rd || !rd->_thread_safe_.try_lock()) {
			return window_result(ERR_BUSY);
		}
		const Error sealed = production_freeze_rd_locked(*request, rd, true);
		rd->_thread_safe_.unlock();
		if (sealed != OK) {
			return window_result(sealed);
		}
	}
	if (request->native_history_fallback) {
		if (!rd || !rd->_thread_safe_.try_lock()) {
			return window_result(ERR_BUSY);
		}
		const Error valid = production_history_fallback_validate_locked(*request, *rd);
		rd->_thread_safe_.unlock();
		if (valid != OK) {
			return window_result(valid);
		}
	}
	request->native_prepared_executor = true;
	return window_result(OK);
}

GDExtensionDeviceSessionResultV1 Registry::production_prepared_result_read_v2(GDExtensionProductionRequestRefV1 ref,
		const GDExtensionProductionPreparedResultRefV2 *expected, GDExtensionProductionPreparedActionResultV2 *out) {
	const Error contract = production_contract_check(ref, 2);
	if (contract != OK) {
		return window_result(contract);
	}
	if (!window_aligned(expected) || !window_aligned(out) || uintptr_t(expected) > UINTPTR_MAX - sizeof(*expected) || uintptr_t(out) > UINTPTR_MAX - sizeof(*out) ||
			(uintptr_t(expected) < uintptr_t(out) + sizeof(*out) && uintptr_t(out) < uintptr_t(expected) + sizeof(*expected)) ||
			!production_dto_valid(*expected) || expected->reserved) {
		return window_result(ERR_INVALID_PARAMETER);
	}
	Lock lock(*this);
	ProductionRequest *request = nullptr;
	RenderingDevice *rd = nullptr;
	const Error resolved = production_request_locked(ref, false, request, rd);
	if (resolved != OK) {
		return window_result(resolved);
	}
	if (!request->native_prepared_executor || expected->action_ordinal >= request->action_count || expected->registry_instance != instance ||
			expected->request_serial != request->serial || !expected->control_serial || expected->canonical_begin != request->operation.canonical_begin || expected->canonical_end != request->operation.canonical_end) {
		return window_result(ERR_INVALID_DATA);
	}
	auto &action = request->actions[expected->action_ordinal];
	if (!action.native_prepared_result_valid || action.native_prepared_result_read) {
		return window_result(ERR_DOES_NOT_EXIST);
	}
	if (!action.native_prepared_record_consumed) {
		return window_result(ERR_BUSY);
	}
	const auto &stored = action.native_prepared_result.ref;
	if (!production_dto_valid(action.native_prepared_result) || !production_dto_valid(stored) || stored.registry_instance != expected->registry_instance ||
			stored.request_serial != expected->request_serial || stored.control_serial != expected->control_serial || stored.action_ordinal != expected->action_ordinal ||
			stored.canonical_begin != expected->canonical_begin || stored.canonical_end != expected->canonical_end ||
			stored.canonical_suboperation != expected->canonical_suboperation || stored.source_recipe_substep != expected->source_recipe_substep || !request->native_prepared_unread) {
		return window_result(ERR_INVALID_DATA);
	}
	*out = action.native_prepared_result;
	action.native_prepared_result_read = true;
	--request->native_prepared_unread;
	return window_result(OK);
}

} // namespace GDExtensionDeviceExit
