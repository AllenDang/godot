/**************************************************************************/
/*  gdextension_camera_ready.cpp                                          */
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

#include "gdextension_camera_ready.h"

#include "core/extension/gdextension_production_request.h"
#include "core/io/native_drain_diagnostic.h"
#include "core/object/callable_mp.h"
#include "core/os/os.h"
#include "servers/rendering/renderer_scene_cull.h"
#include "servers/rendering/rendering_device.h"
#include "servers/rendering/rendering_server.h"
#include "servers/rendering/rendering_server_globals.h"

#include <cstdlib>
#include <cstring>

namespace GDExtensionDeviceExit {
void ProductionCameraReadyObserver::camera_source_retained(const Ref<RendererViewport::Viewport::CameraCapture> &p_capture) {
	if (closed || delivery.is_valid() || p_capture.is_null()) {
		return;
	}
	// The renderer pins this observer and source across the complete callback.
	// Any delayed original request must explicitly retain into its paid action.
	delivery = p_capture;
	last_error = registry.camera_ready_source_retained(*this);
	delivery.unref();
}

void ProductionCameraReadyObserver::camera_source_closed() {
	closed = true;
	// No DSO close callback or deferred draw is necessary. An executing native
	// delivery remains locally pinned; accepted actions own their separate Ref.
}

void ProductionCameraReadySubscriber::camera_source_retained(const Ref<RendererViewport::Viewport::CameraCapture> &p_capture) {
	if (!registry || closed || released || delivery.is_valid() || p_capture.is_null()) {
		return;
	}
	delivery = p_capture;
	last_error = registry->camera_ready_source_retained(*this);
	delivery.unref();
	// Last member access: releasing this pin may permit owner arena reclaim.
	registry->camera_ready_finish_delivery(*this);
}

void ProductionCameraReadySubscriber::camera_source_native_invocation(const RendererViewport::CameraInvocationScope &invocation) {
	if (!registry || closed || released || !subscribed) {
		return;
	}
	// The original registration and executing RECORD control retain the arena.
	// This entry calls only the Core executor; it never delivers the DSO relay.
	ProductionCameraInvocationBorrow borrow(invocation);
	last_error = registry->camera_ready_native_invocation(*this, borrow);
}

void ProductionCameraReadySubscriber::camera_source_native_pre_cull(const RendererViewport::CameraInvocationScope &invocation) {
	if (!registry || closed || released || !subscribed) {
		return;
	}
	ProductionCameraInvocationBorrow borrow(invocation);
	last_error = registry->camera_ready_native_pre_cull(*this, borrow);
}

Error Registry::camera_ready_native_pre_cull(ProductionCameraReadySubscriber &observer, const ProductionCameraInvocationBorrow &borrow) {
	const auto &invocation = borrow.get_scope();
	const auto &capture = invocation.get_capture();
	RenderingDevice *device = invocation.get_device();
	if (!device || device != RenderingDevice::get_singleton() || !device->native_immutable_is_render_thread() ||
			!invocation.is_pre_cull() || !invocation.is_current(&observer, capture) || invocation.is_recordable(&observer, capture)) {
		return ERR_UNAUTHORIZED;
	}
	// Keep an older cull-only capture alive until both original locks return.
	Ref<RendererViewport::Viewport::CameraCapture> returning;
	MutexLock device_lock(device->_thread_safe_);
	Lock lock(*this);
	if (observer.registry != this || observer.closed || observer.released || !observer.subscribed ||
			observer.request.registry_instance != instance || observer.attachment.registry_instance != instance ||
			!invocation.is_current(&observer, capture)) {
		return ERR_UNAUTHORIZED;
	}
	ProductionAttachment *attachment = nullptr;
	for (auto *candidate : production_attachments) {
		if (candidate && candidate->serial == observer.attachment.handle_serial) {
			attachment = candidate;
			break;
		}
	}
	if (!attachment || attachment->held_device != device || attachment->camera_ready_closed || attachment->camera_ready_close_active) {
		return ERR_UNAVAILABLE;
	}
	ProductionRequest *request = nullptr;
	for (uint32_t i = 0; i < attachment->quote.capacity.requests; ++i) {
		if (attachment->requests[i].serial == observer.request.handle_serial) {
			request = &attachment->requests[i];
			break;
		}
	}
	if (!request || request->attachment != attachment || observer.action_ordinal >= request->action_count) {
		return ERR_INVALID_DATA;
	}
	// Other subscribers and already recorded prefixes do not mutate this cull.
	if (request->native_static_sealed) {
		if (!request->native_prepared_executor) {
			return OK;
		}
		if (request->frozen) {
			// Track 3A-2: When a Frame-Start Direct Camera capture already pre-culled
			// and sealed this request during frame_pre_draw, draw_viewports() reuses the
			// exact same Ref<CameraCapture> and opens a fresh NativeOutputCullScope.
			// Re-attach the unchanged committed cull envelope to the live scope so
			// ExternalOutputOwner::validate_scene_cull() passes during rasterization.
			auto &action = request->actions[observer.action_ordinal];
			if (action.request == request && action.declaration.action_ordinal == observer.action_ordinal &&
					action.declaration.action_kind == GDEXTENSION_PRODUCTION_NATIVE_OUTPUT_V1 &&
					&action.camera_ready_subscriber == &observer &&
					!request->cancelled && !request->release_started && !request->source_device_lost &&
					action.output_state == ProductionActionCell::OutputState::BOUND &&
					action.output_scene_prepared && action.preinput_host_prepared && !action.preinput_host_returned &&
					action.scene_cull_prepared && action.scene_cull_error == OK &&
					action.scene_cull_capture == capture && action.preinput_camera_source == capture &&
					!action.preinput_camera_returned) {
				if (auto *scene = static_cast<RendererSceneCull *>(RSG::scene)) {
					Transform3D transform;
					for (uint32_t row = 0; row < 3; ++row) {
						for (uint32_t column = 0; column < 3; ++column) {
							transform.basis[row][column] = action.preinput_host_transform.affine[row * 4 + column];
						}
						transform.origin[row] = action.preinput_host_transform.affine[row * 4 + 3];
					}
					(void)scene->instance_rebind_frame_start_particle_output_cull(
							RID::from_uint64(action.output_scene.instance),
							RID::from_uint64(action.output_scene.particles),
							RID::from_uint64(action.output_scene.scenario),
							action.output_scene.generation,
							action.scene_cull_version,
							transform,
							action.scene_cull_local,
							action.scene_cull_world);
				}
			}
			return OK;
		}
		auto &action = request->actions[observer.action_ordinal];
		if (action.request != request || action.declaration.action_ordinal != observer.action_ordinal ||
				action.declaration.action_kind != GDEXTENSION_PRODUCTION_NATIVE_OUTPUT_V1 || &action.camera_ready_subscriber != &observer ||
				request->native_staged_anchor != observer.action_ordinal || !action.output_camera_pending) {
			return ERR_INVALID_DATA;
		}
		returning = action.scene_cull_capture;
		action.scene_cull_prepared = false;
		action.scene_cull_attempted = false;
		action.scene_cull_attempted_camera = {};
		if (request->cancelled || request->release_started || request->effects_pending || request->source_device_lost ||
				request->capture_inflight || request->continuation_inflight || request->native_prepared_unread ||
				request->control.state != ProductionControlState::QUEUED || request->control.input.kind != ProductionControlKind::RECORD ||
				request->control.input.output_cancel ||
				request->control.input.request_serial != request->serial || request->control.input.record_generation != request->operation.record_generation) {
			action.scene_cull_error = ERR_BUSY;
			return ERR_BUSY;
		}
		const auto &token = capture->get_token();
		production_native_stage_refresh_slice_locked(*request, token.view_id, token.view_epoch, token.capture_ordinal);
		action.scene_cull_attempted = true;
		action.scene_cull_attempted_camera = { token.view_id, token.view_epoch, token.capture_ordinal };
		action.scene_cull_error = production_prepare_staged_cull_locked(*request, action, *device, borrow);
		return action.scene_cull_error;
	}
	auto &action = request->actions[observer.action_ordinal];
	if (action.request != request || action.declaration.action_ordinal != observer.action_ordinal ||
			action.declaration.action_kind != GDEXTENSION_PRODUCTION_NATIVE_OUTPUT_V1 || &action.camera_ready_subscriber != &observer) {
		return ERR_INVALID_DATA;
	}
	// Ordinary Acquire-only subscribers, incomplete plans, subscribers retained on
	// another capture, and already-recorded prefixes do not mutate this cull.
	if (action.output_state == ProductionActionCell::OutputState::BOUND &&
			!request->cancelled && !request->release_started && !request->source_device_lost &&
			action.output_scene_prepared && action.preinput_host_prepared && !action.preinput_host_returned &&
			action.scene_cull_prepared && action.scene_cull_error == OK &&
			action.scene_cull_capture == capture && action.preinput_camera_source == capture &&
			!action.preinput_camera_returned) {
		if (auto *scene = static_cast<RendererSceneCull *>(RSG::scene)) {
			Transform3D transform;
			for (uint32_t row = 0; row < 3; ++row) {
				for (uint32_t column = 0; column < 3; ++column) {
					transform.basis[row][column] = action.preinput_host_transform.affine[row * 4 + column];
				}
				transform.origin[row] = action.preinput_host_transform.affine[row * 4 + 3];
			}
			(void)scene->instance_rebind_frame_start_particle_output_cull(
					RID::from_uint64(action.output_scene.instance),
					RID::from_uint64(action.output_scene.particles),
					RID::from_uint64(action.output_scene.scenario),
					action.output_scene.generation,
					action.scene_cull_version,
					transform,
					action.scene_cull_local,
					action.scene_cull_world);
		}
		return OK;
	}
	if (!action.output_source_prepared || !action.output_plan_prepared || !action.output_scene_prepared ||
			action.output_roles_pending_v3 || action.output_camera_pending ||
			action.preinput_camera_returned || action.preinput_camera_source != capture ||
			action.output_state != ProductionActionCell::OutputState::UNBOUND ||
			request->next_action > observer.action_ordinal) {
		return OK;
	}
	returning = action.scene_cull_capture;
	action.scene_cull_prepared = false;
	action.scene_cull_attempted = false;
	action.scene_cull_attempted_camera = {};
	if (request->cancelled || request->release_started || request->effects_pending || request->source_device_lost ||
			request->capture_inflight || request->continuation_inflight || request->native_prepared_unread ||
			request->control.state != ProductionControlState::QUEUED || request->control.input.kind != ProductionControlKind::RECORD ||
			request->control.input.output_cancel ||
			request->control.input.request_serial != request->serial || request->control.input.record_generation != request->operation.record_generation) {
		action.scene_cull_error = ERR_BUSY;
		return ERR_BUSY;
	}
	const auto &token = capture->get_token();
	action.scene_cull_attempted = true;
	action.scene_cull_attempted_camera = { token.view_id, token.view_epoch, token.capture_ordinal };
	action.scene_cull_error = production_prepare_staged_cull_locked(*request, action, *device, borrow);
	return action.scene_cull_error;
}

Error Registry::camera_ready_native_invocation(ProductionCameraReadySubscriber &observer, const ProductionCameraInvocationBorrow &borrow) {
	const auto &invocation = borrow.get_scope();
	const auto &capture = invocation.get_capture();
	RenderingDevice *device = invocation.get_device();
	if (!device || device != RenderingDevice::get_singleton() || !device->native_immutable_is_render_thread() ||
			!invocation.is_recordable(&observer, capture)) {
		return ERR_UNAUTHORIZED;
	}
	// Match the renderer and native executor lock order. No mutable DSO code
	// executes while the renderer owns this exact selected invocation.
	MutexLock device_lock(device->_thread_safe_);
	Lock lock(*this);
	if (observer.registry != this || observer.closed || observer.released || !observer.subscribed ||
			observer.request.registry_instance != instance || observer.attachment.registry_instance != instance ||
			!invocation.is_recordable(&observer, capture)) {
		return ERR_UNAUTHORIZED;
	}
	ProductionAttachment *attachment = nullptr;
	for (auto *candidate : production_attachments) {
		if (candidate && candidate->serial == observer.attachment.handle_serial) {
			attachment = candidate;
			break;
		}
	}
	if (!attachment || attachment->held_device != device || attachment->camera_ready_closed || attachment->camera_ready_close_active) {
		return ERR_UNAVAILABLE;
	}
	ProductionRequest *request = nullptr;
	for (uint32_t i = 0; i < attachment->quote.capacity.requests; ++i) {
		if (attachment->requests[i].serial == observer.request.handle_serial) {
			request = &attachment->requests[i];
			break;
		}
	}
	if (!request || request->attachment != attachment || !request->native_prepared_executor || (!request->frozen && !request->native_static_sealed) ||
			request->cancelled || request->release_started || request->effects_pending || request->source_device_lost ||
			request->capture_inflight || request->continuation_inflight || request->native_prepared_unread ||
			request->control.state != ProductionControlState::QUEUED || request->control.input.kind != ProductionControlKind::RECORD ||
			request->control.input.request_serial != request->serial || request->control.input.record_generation != request->operation.record_generation ||
			observer.action_ordinal >= request->action_count) {
		return ERR_BUSY;
	}
	auto &action = request->actions[observer.action_ordinal];
	if (action.request != request || action.declaration.action_ordinal != observer.action_ordinal ||
			action.declaration.action_kind != GDEXTENSION_PRODUCTION_NATIVE_OUTPUT_V1 || &action.camera_ready_subscriber != &observer ||
			action.preinput_camera_returned || (!action.output_camera_pending && action.preinput_camera_source.is_null()) ||
			action.camera_ready_viewport != capture->get_viewport()) {
		return ERR_INVALID_DATA;
	}
	if (action.host_view_prepared && (!action.host_view_received || capture->get_invocation().camera != action.host_view_camera || capture->get_presentation_key().view_id != action.host_view_key.view_id || capture->get_presentation_key().view_epoch != action.host_view_key.view_epoch)) {
		return ERR_INVALID_DATA;
	}
	if (action.output_camera_pending) {
		if (!request->native_static_sealed || request->frozen || request->native_staged_anchor != observer.action_ordinal ||
				!action.output_plan_prepared || action.preinput_camera_source.is_valid() || !action.preinput_host_prepared || action.preinput_host_returned) {
			return ERR_INVALID_DATA;
		}
		// Prefix turns use the actual native scope, but do not bind its camera.
		// Original owner consume/apply/ACK may therefore occur between captures.
		if (!action.scene_cull_prepared || action.scene_cull_capture != capture) {
			const auto &token = capture->get_token();
			const bool attempted_this_capture = action.scene_cull_attempted &&
					action.scene_cull_attempted_camera.view_id == token.view_id &&
					action.scene_cull_attempted_camera.view_epoch == token.view_epoch &&
					action.scene_cull_attempted_camera.capture_ordinal == token.capture_ordinal;
			if (!attempted_this_capture) {
				// Genuine race: RECORD was queued after pre_cull ran for this capture.
				// Defer without charging the stage budget or consuming the queued RECORD control.
				return ERR_BUSY;
			}
			if (action.scene_cull_error == ERR_BUSY) {
				// Transient pre_cull busy on this capture: charge one pass/receipt against
				// the stage budget so a stuck ERR_BUSY terminates deterministically instead
				// of spinning uncharged until deadline_micros.
				const auto &budget = request->native_stage_budget;
				const bool latched = production_native_stage_budget_is_latched_locked(*request);
				const uint64_t effective_deadline = production_native_stage_effective_deadline_locked(*request);
				if (!effective_deadline || (!latched && OS::get_singleton()->get_ticks_usec() >= effective_deadline) ||
						request->native_stage_controls_used >= budget.controls ||
						request->native_stage_passes_used >= budget.passes ||
						request->native_stage_receipts_used >= budget.receipts) {
					production_native_record_reject_wait_locked(*request);
					return ERR_BUSY;
				}
				++request->native_stage_passes_used;
				++request->native_stage_receipts_used;
				if (request->native_stage_passes_used >= budget.passes || request->native_stage_receipts_used >= budget.receipts) {
					production_native_record_reject_wait_locked(*request);
				}
				return ERR_BUSY;
			}
			// Permanent pre_cull failure on this capture (e.g. ERR_INVALID_DATA,
			// ERR_UNAUTHORIZED, ERR_INVALID_PARAMETER): fall through to charge and
			// execute the control so RETURNED immediately reports action.scene_cull_error.
		}
	}

	// Every genuine staged RECORD control spends the same immutable native
	// slice, including continuation controls after the current camera was bound.
	if (request->native_static_sealed) {
		if (request->native_staged_anchor != observer.action_ordinal) {
			return ERR_INVALID_DATA;
		}
		const auto &token = capture->get_token();
		production_native_stage_refresh_slice_locked(*request, token.view_id, token.view_epoch, token.capture_ordinal);
		if (production_native_stage_charge_locked(*request, true) != OK) {
			production_native_record_reject_wait_locked(*request);
			return ERR_BUSY;
		}
	}

	// Execute the accepted original control even when its retained capture has
	// expired. The receiver authenticates that exact source before any action
	// and returns the real rejection through RETURNED, so owner consume/cancel
	// remains possible. This does not authorize recording with the new capture.
	request->control.scene_waiting = false;
	production_control_execute_locked(*request, device, &borrow);
	return Error(request->control.output.result.native_error);
}

void Registry::production_native_stage_latch_budget_locked(ProductionRequest &p_request, const GDExtensionProductionServiceBudgetV1 &p_budget) {
	const uint64_t now_us = OS::get_singleton()->get_ticks_usec();
	const bool same_latched = p_request.native_stage_latched_deadline_micros != 0 &&
			p_request.native_stage_latched_deadline_micros == p_budget.deadline_micros;
	p_request.native_stage_budget = p_budget;
	if (!same_latched) {
		constexpr uint64_t kMinLatchedBudgetSliceUs = 16000u;
		p_request.native_stage_latched_deadline_micros = p_budget.deadline_micros;
		if (p_budget.deadline_micros == 0) {
			p_request.native_stage_budget_duration_us = 0;
			p_request.native_stage_slice_deadline_micros = 0;
		} else if (p_budget.deadline_micros > now_us) {
			p_request.native_stage_budget_duration_us = p_budget.deadline_micros - now_us;
			p_request.native_stage_slice_deadline_micros = p_budget.deadline_micros;
		} else {
			// A wall-clock stall on the main thread or GPU crossed deadline_micros
			// between entry validation and latch; preserve latching with a minimum
			// positive slice so staged RECORD requests still get one valid attempt.
			p_request.native_stage_budget_duration_us = kMinLatchedBudgetSliceUs;
			p_request.native_stage_slice_deadline_micros = now_us + kMinLatchedBudgetSliceUs;
		}
		p_request.native_stage_slice_capture_ordinal = 0;
		p_request.native_stage_slice_view_id = 0;
		p_request.native_stage_slice_view_epoch = 0;
		p_request.native_stage_deferral_count = 0;
	}
}

bool Registry::production_native_stage_budget_is_latched_locked(const ProductionRequest &p_request) const {
	return p_request.native_stage_budget.deadline_micros != 0 &&
			p_request.native_stage_latched_deadline_micros == p_request.native_stage_budget.deadline_micros &&
			p_request.native_stage_budget_duration_us > 0;
}

uint64_t Registry::production_native_stage_effective_deadline_locked(const ProductionRequest &p_request) const {
	if (!p_request.native_stage_budget.deadline_micros) {
		return 0;
	}
	if (!production_native_stage_budget_is_latched_locked(p_request)) {
		return p_request.native_stage_budget.deadline_micros;
	}
	return MAX(p_request.native_stage_budget.deadline_micros, p_request.native_stage_slice_deadline_micros);
}

void Registry::production_native_stage_refresh_slice_locked(ProductionRequest &p_request, uint32_t p_view_id, uint64_t p_view_epoch, uint64_t p_capture_ordinal) {
	if (!production_native_stage_budget_is_latched_locked(p_request)) {
		return;
	}
	const uint64_t now_us = OS::get_singleton()->get_ticks_usec();
	const bool new_capture = p_capture_ordinal != 0 &&
			(p_request.native_stage_slice_capture_ordinal != p_capture_ordinal ||
					p_request.native_stage_slice_view_id != p_view_id ||
					p_request.native_stage_slice_view_epoch != p_view_epoch);
	if (new_capture) {
		p_request.native_stage_slice_view_id = p_view_id;
		p_request.native_stage_slice_view_epoch = p_view_epoch;
		p_request.native_stage_slice_capture_ordinal = p_capture_ordinal;
		const uint64_t current_deadline = MAX(p_request.native_stage_budget.deadline_micros, p_request.native_stage_slice_deadline_micros);
		if (now_us >= current_deadline) {
			++p_request.native_stage_deferral_count;
			const uint64_t slice_us = MAX(p_request.native_stage_budget_duration_us, uint64_t(16000));
			p_request.native_stage_slice_deadline_micros = now_us + slice_us;
		}
	}
}

Error Registry::production_native_stage_charge_locked(ProductionRequest &request, bool control) {
	if (!Lock::owns(*this) || !request.native_static_sealed || request.control.input.kind != ProductionControlKind::RECORD ||
			(control ? request.control.state != ProductionControlState::QUEUED : request.control.state != ProductionControlState::EXECUTING)) {
		return ERR_UNAUTHORIZED;
	}
	const auto &budget = request.native_stage_budget;
	const uint64_t effective_deadline = production_native_stage_effective_deadline_locked(request);
	if ((control && request.native_stage_controls_used >= budget.controls) || request.native_stage_passes_used >= budget.passes ||
			request.native_stage_receipts_used >= budget.receipts || !effective_deadline || OS::get_singleton()->get_ticks_usec() >= effective_deadline) {
		return ERR_BUSY;
	}
	if (control) {
		++request.native_stage_controls_used;
		request.native_stage_control = request.control.serial;
	}
	++request.native_stage_passes_used;
	++request.native_stage_receipts_used;
	return OK;
}

Error Registry::production_complete_staged_camera_locked(ProductionRequest &request, ProductionActionCell &action, const ProductionCameraInvocationBorrow &borrow) {
	const auto &invocation = borrow.get_scope();
	const auto &capture = invocation.get_capture();
	if (!Lock::owns(*this) || !request.native_prepared_executor || !request.native_static_sealed || request.frozen ||
			request.native_staged_anchor != action.declaration.action_ordinal || request.next_action > action.declaration.action_ordinal ||
			action.request != &request || !action.output_camera_pending || !action.output_plan_prepared ||
			action.preinput_camera_source.is_valid() || action.preinput_camera_returned || !action.preinput_host_prepared || action.preinput_host_returned ||
			request.control.state != ProductionControlState::EXECUTING || request.native_stage_control != request.control.serial ||
			request.control.input.kind != ProductionControlKind::RECORD || invocation.get_device() != request.attachment->held_device ||
			!invocation.is_recordable(&action.camera_ready_subscriber, capture) || capture->get_viewport() != action.camera_ready_viewport ||
			!action.host_view_received || capture->get_invocation().camera != action.host_view_camera ||
			capture->get_presentation_key().view_id != action.host_view_key.view_id || capture->get_presentation_key().view_epoch != action.host_view_key.view_epoch) {
		return ERR_UNAUTHORIZED;
	}
	if (!action.scene_cull_prepared || action.scene_cull_capture != capture) {
		return action.scene_cull_error == OK ? ERR_UNAVAILABLE : action.scene_cull_error;
	}
	const Error scene = production_output_scene_validate_locked(action, action.output_input);
	if (scene != OK) {
		return scene;
	}
	GDExtensionProductionCameraSampleV1 sample{};
	const Error sampled = production_camera_sample(*capture.ptr(), sample);
	if (sampled != OK) {
		return sampled;
	}
	auto input = action.output_input;
	const auto &token = capture->get_token();
	const auto &key = capture->get_presentation_key();
	const auto &previous = capture->get_previous_camera_token();
	input.common.current_camera = { token.view_id, token.view_epoch, token.capture_ordinal };
	input.common.present_seq = key.present_seq;
	input.view_epoch = key.view_epoch;
	input.common.has_actual_previous_camera = previous.is_valid() && capture->get_previous_camera_data();
	input.common.actual_previous_camera = input.common.has_actual_previous_camera ? GDExtensionOutputCameraV1{ previous.view_id, previous.view_epoch, previous.capture_ordinal } : GDExtensionOutputCameraV1{};

	const Error chosen = production_history_choose_locked(request, action, *request.attachment->held_device, input);
	if (chosen != OK) {
		return chosen;
	}

	// Codec revision 1 is the existing ANGE OutputPresentationPayload wire:
	// view24=[eye,forward,host affine12,right,up], sort18=first18,
	// control3=[needs_inverse,present low,present high]. Exact original paid
	// upload rows only; no allocation, new buffer, changed extent or DSO call.
	uint32_t view[24]{};
	for (uint32_t i = 0; i < 3; ++i) {
		memcpy(&view[i], &sample.eye[i], 4);
		memcpy(&view[3 + i], &sample.forward[i], 4);
		memcpy(&view[18 + i], &sample.right[i], 4);
		memcpy(&view[21 + i], &sample.up[i], 4);
	}
	for (uint32_t i = 0; i < 12; ++i) {
		memcpy(&view[6 + i], &action.preinput_host_transform.affine[i], 4);
	}
	const uint32_t control[] = { request.native_camera_needs_inverse, uint32_t(sample.present_seq), uint32_t(sample.present_seq >> 32) };
	const void *payloads[] = { view, view, control };
	const uint32_t bytes[] = { 96, 72, 12 };
	for (uint32_t i = 0; i < 3; ++i) {
		const auto ordinal = request.native_camera_uploads[i];
		if (ordinal == UINT64_MAX) {
			continue;
		}
		if (ordinal >= request.action_count || request.next_action > ordinal || request.actions[ordinal].recorded_bytes ||
				request.actions[ordinal].camera_payload_kind != i + 1 || request.actions[ordinal].upload.bytes != bytes[i]) {
			return ERR_INVALID_DATA;
		}
	}
	if (input.common.has_previous_consumed_tuple) {
		const Error history = production_output_history_validate_locked(request, action, *request.attachment->held_device, input);
		if (history != OK) {
			return history;
		}
	}
	for (uint32_t i = 0; i < 3; ++i) {
		const auto ordinal = request.native_camera_uploads[i];
		if (ordinal != UINT64_MAX) {
			memcpy(request.attachment->payload + request.actions[ordinal].payload_offset, payloads[i], bytes[i]);
		}
	}
	// Structural rows and finite graph/native suffix were sealed before draw.
	// Only when the original range actually reaches Acquire does this real
	// current capture become its fixed source; no old capture is ever rebound.
	action.output_input = input;
	action.output_plan.acquire.input = input;
	action.preinput_camera_sample = sample;
	action.preinput_camera_source = capture;
	action.output_camera_pending = false;
	request.frozen = true;
	return OK;
}

void ProductionCameraReadySubscriber::camera_source_closed() {
	closed = true;
	if (registry) {
		registry->camera_ready_source_closed(*this);
	}
	// Last member access: the original owner can consume/release after return.
}

void Registry::camera_ready_source_closed(ProductionCameraReadySubscriber &observer) {
	Lock lock(*this);
	if (observer.registry != this || !observer.closed || observer.request.registry_instance != instance || observer.attachment.registry_instance != instance) {
		return;
	}
	for (auto *attachment : production_attachments) {
		if (!attachment || attachment->serial != observer.attachment.handle_serial) {
			continue;
		}
		for (uint32_t i = 0; i < attachment->quote.capacity.requests; ++i) {
			auto &request = attachment->requests[i];
			if (request.serial != observer.request.handle_serial || observer.action_ordinal >= request.action_count) {
				continue;
			}
			auto &action = request.actions[observer.action_ordinal];
			if (request.attachment != attachment || action.request != &request || action.declaration.action_ordinal != observer.action_ordinal ||
					action.declaration.action_kind != GDEXTENSION_PRODUCTION_NATIVE_OUTPUT_V1 || !action.output_source_prepared || &action.camera_ready_subscriber != &observer) {
				return;
			}
			production_native_record_reject_wait_locked(request);
			return; // No DSO, driver operation, completion fact, or new schedule.
		}
		return;
	}
}

Error Registry::camera_ready_source_retained(ProductionCameraReadyObserver &observer) {
	if (&observer.registry != this || observer.closed || observer.delivery.is_null()) {
		return ERR_UNAUTHORIZED;
	}
	RenderingDevice *device = RenderingDevice::get_singleton();
	if (!device || !device->native_immutable_is_render_thread()) {
		return ERR_UNAUTHORIZED;
	}
	// The renderer callback pins the original main RD on its own execution
	// thread. Acquire RD before any Registry admission that reads RD state.
	MutexLock device_lock(device->_thread_safe_);
	GDExtensionProductionCameraSampleV1 sample{};
	const Error error = production_camera_sample(*observer.delivery.ptr(), sample);
	if (error != OK) {
		return error;
	}
	// The exact original Ref, not its numeric token, is the synchronous borrow.
	// The typed relay independently authenticates attachment/device/code owner.
	ProductionCameraReadySourceScope source(*this, observer.attachment, observer.delivery, sample, &observer.closed);
	return camera_ready_call_relay(observer.attachment, sample);
}

Error Registry::camera_ready_source_retained(ProductionCameraReadySubscriber &observer) {
	if (observer.registry != this || observer.closed || observer.delivery.is_null()) {
		return ERR_UNAUTHORIZED;
	}
	RenderingDevice *device = RenderingDevice::get_singleton();
	if (!device || !device->native_immutable_is_render_thread()) {
		return ERR_UNAUTHORIZED;
	}
	// The renderer callback pins the original main RD on its own execution
	// thread. Acquire RD before any Registry admission that reads RD state.
	MutexLock device_lock(device->_thread_safe_);
	GDExtensionProductionCameraSampleV1 sample{};
	const Error error = production_camera_sample(*observer.delivery.ptr(), sample);
	if (error != OK) {
		return error;
	}
	// The exact original Ref, not its numeric token, is the synchronous borrow.
	// The typed relay independently authenticates attachment/device/code owner.
	ProductionCameraReadySourceScope source(*this, observer.attachment, observer.delivery, sample, &observer.closed);
	return camera_ready_dispatch_observer(observer, sample);
}

GDExtensionDeviceSessionResultV1 Registry::production_prepare_host_view(GDExtensionProductionRequestRefV1 ref, uint64_t ordinal, const GDExtensionProductionHostViewInputV1 *input) {
	auto status = [](Error e) -> GDExtensionDeviceSessionResultV1 { return { int32_t(e), e == OK ? 0u : 16u, 0, 0 }; };
	if (!input || uintptr_t(input) % alignof(GDExtensionProductionHostViewInputV1) || !production_dto_valid(*input) || !input->viewport_rid || !input->camera_rid) {
		return status(ERR_INVALID_PARAMETER);
	}
	Lock lock(*this);
	ProductionRequest *request = nullptr;
	RenderingDevice *device = nullptr;
	const Error error = production_request_locked(ref, true, request, device);
	if (error != OK) {
		return status(error);
	}
	const auto *entry = RegistrationContext::current;
	if (is_production_metadata_entry() || !entry || !entry->admitted || !entry->reference || entry->reference->registry != this || !request->attachment || entry->reference->slot != request->attachment->library) {
		return status(ERR_UNAUTHORIZED);
	}
	if (request->contract_version != 2 || ordinal >= request->action_count || request->source_device_lost) {
		return status(ERR_INVALID_DATA);
	}
	if (request->cancelled || request->release_started || request->frozen || request->append_effect_entered || request->effects_pending || request->capture_inflight || request->continuation_inflight || request->control.state != ProductionControlState::OWNER_CONSUMED) {
		return status(ERR_BUSY);
	}
	auto &action = request->actions[ordinal];
	if (action.request != request || action.declaration.action_ordinal != ordinal || action.declaration.action_kind != GDEXTENSION_PRODUCTION_NATIVE_OUTPUT_V1) {
		return status(ERR_INVALID_DATA);
	}
	const RID viewport = RID::from_uint64(input->viewport_rid), camera = RID::from_uint64(input->camera_rid);
	if (action.preinput_camera_returned || action.camera_ready_subscriber.closed || action.camera_ready_subscriber.released) {
		return status(ERR_UNAVAILABLE);
	}
	if (action.host_view_prepared) {
		return status(action.camera_ready_viewport == viewport && action.host_view_camera == camera ? OK : ERR_ALREADY_IN_USE);
	}
	if (action.prepared || action.output_state != ProductionActionCell::OutputState::UNBOUND || action.camera_ready_subscriber.subscribed || action.preinput_camera_source.is_valid()) {
		return status(ERR_BUSY);
	}
	if (action.camera_ready_viewport.is_valid() && action.camera_ready_viewport != viewport) {
		return status(ERR_ALREADY_IN_USE);
	}
	// Original admitted Runtime library retains HostControlService/U05 typed custody.
	// Numeric RIDs attest none of that custody. Native relation is checked on RT.
	action.camera_ready_viewport = viewport;
	action.host_view_camera = camera;
	action.host_view_prepared = true;
	return status(OK);
}

GDExtensionDeviceSessionResultV1 Registry::production_read_host_view(GDExtensionProductionRequestRefV1 ref, uint64_t ordinal, GDExtensionProductionHostViewAssociationV1 *out) {
	auto status = [](Error e) -> GDExtensionDeviceSessionResultV1 { return { int32_t(e), e == OK ? 0u : 16u, 0, 0 }; };
	if (!out || uintptr_t(out) % alignof(GDExtensionProductionHostViewAssociationV1)) {
		return status(ERR_INVALID_PARAMETER);
	}
	Lock lock(*this);
	ProductionRequest *request = nullptr;
	RenderingDevice *device = nullptr;
	const Error error = production_request_locked(ref, true, request, device);
	if (error != OK) {
		return status(error);
	}
	const auto *entry = RegistrationContext::current;
	if (is_production_metadata_entry() || !entry || !entry->admitted || !entry->reference || entry->reference->registry != this || !request->attachment || entry->reference->slot != request->attachment->library) {
		return status(ERR_UNAUTHORIZED);
	}
	if (request->contract_version != 2 || ordinal >= request->action_count || request->source_device_lost) {
		return status(ERR_INVALID_DATA);
	}
	if (request->cancelled || request->release_started || request->effects_pending || request->capture_inflight || request->continuation_inflight || request->control.state != ProductionControlState::OWNER_CONSUMED) {
		return status(ERR_BUSY);
	}
	const auto &action = request->actions[ordinal];
	const auto &subscriber = action.camera_ready_subscriber;
	if (action.request != request || action.declaration.action_ordinal != ordinal || action.declaration.action_kind != GDEXTENSION_PRODUCTION_NATIVE_OUTPUT_V1) {
		return status(ERR_INVALID_DATA);
	}
	if (!action.host_view_prepared || !action.host_view_received || subscriber.registry != this || subscriber.closed || subscriber.released || !subscriber.subscribed || action.preinput_camera_returned) {
		return status(ERR_UNAVAILABLE);
	}
	GDExtensionProductionHostViewAssociationV1 result{};
	result.abi = production_dto_abi<GDExtensionProductionHostViewAssociationV1>();
	result.viewport_rid = action.camera_ready_viewport.get_id();
	result.camera_rid = action.host_view_camera.get_id();
	result.view_id = action.host_view_key.view_id;
	result.view_epoch = action.host_view_key.view_epoch;
	// Pre-first-capture association deliberately has zero sequence/ordinal. Once
	// delivered use the exact retained source, never a newer live viewport key.
	if (action.preinput_camera_source.is_valid()) {
		const auto &sample = action.preinput_camera_sample;
		if (sample.camera.view_id != result.view_id || sample.camera.view_epoch != result.view_epoch) {
			return status(ERR_INVALID_DATA);
		}
		result.present_seq = sample.present_seq;
		result.capture_ordinal = sample.camera.capture_ordinal;
	}
	*out = result;
	return status(OK);
}

GDExtensionDeviceSessionResultV1 Registry::camera_ready_bind_request(GDExtensionProductionRequestRefV1 ref, uint64_t ordinal, NormalRelayToken token, RID viewport) {
	auto status = [](Error e) -> GDExtensionDeviceSessionResultV1 { return { int32_t(e), e == OK ? 0u : 16u, 0, 0 }; };
	if (!viewport.is_valid()) {
		return status(ERR_INVALID_PARAMETER);
	}
	{
		Lock lock(*this);
		ProductionRequest *request = nullptr;
		RenderingDevice *device = nullptr;
		const Error error = production_request_locked(ref, true, request, device);
		if (error != OK) {
			return status(error);
		}
		if (!request || !request->attachment || request->contract_version != 2 || ordinal >= request->action_count || request->cancelled || request->release_started || request->frozen || request->append_effect_entered || request->source_device_lost || request->effects_pending || request->capture_inflight == UINT32_MAX) {
			return status(ERR_BUSY);
		}
		ProductionAttachment *attachment = request->attachment;
		if (attachment->camera_ready_closed || attachment->camera_ready_close_active || !attachment->camera_ready_relay.serial || attachment->camera_ready_relay.registry_instance != token.registry_instance || attachment->camera_ready_relay.serial != token.serial) {
			return status(ERR_UNAVAILABLE);
		}
		// The relay was independently authenticated and bound to this attachment
		// by camera_ready_bind_relay_v1. Do not re-enter its Callable internals
		// while holding the Registry lock.
		auto &action = request->actions[ordinal];
		if (action.request != request || action.declaration.action_ordinal != ordinal || action.declaration.action_kind != GDEXTENSION_PRODUCTION_NATIVE_OUTPUT_V1 || action.preinput_camera_returned) {
			return status(ERR_INVALID_DATA);
		}
		if (action.host_view_prepared && action.camera_ready_viewport != viewport) {
			return status(ERR_ALREADY_IN_USE);
		}
		if (action.camera_ready_subscriber.registry) {
			if (action.camera_ready_viewport == viewport) {
				return status(OK);
			}
			return status(ERR_ALREADY_IN_USE);
		}
		request->has_native_output_action = true;
		auto &subscriber = action.camera_ready_subscriber;
		subscriber.registry = this;
		subscriber.attachment = { instance, attachment->serial };
		subscriber.request = ref;
		subscriber.action_ordinal = ordinal;
		action.camera_ready_viewport = viewport;
	}
	// Association only: the original bounded OBSERVE control installs this
	// observer on RT. Owner-thread admission never touches renderer lists.
	return status(OK);
}

Error Registry::camera_ready_subscribe_request_locked(ProductionRequest &request, RenderingDevice &device, const GDExtensionProductionServiceBudgetV1 &budget, ProductionServiceUsage &usage) {
	if (request.cancelled || request.release_started) {
		return OK; // RELEASE closes even an observer never installed on RT.
	}
	for (uint32_t i = 0; i < request.action_count; ++i) {
		auto &action = request.actions[i];
		auto *observer = &action.camera_ready_subscriber;
		if (!observer->registry || observer->released || observer->subscribed) {
			continue;
		}
		if (!device.native_immutable_is_render_thread() || !RSG::viewport || !request.attachment || request.attachment->held_device != &device || request.control.state != ProductionControlState::EXECUTING || request.control.input.kind != ProductionControlKind::OBSERVE) {
			return ERR_UNAUTHORIZED;
		}
		if (observer->closed || observer->request.registry_instance != instance || observer->request.handle_serial != request.serial || observer->action_ordinal != i || action.request != &request) {
			return ERR_UNAVAILABLE;
		}
		if (!budget.controls || !budget.passes || !budget.receipts || usage.passes >= MIN(budget.passes, 64u) || usage.receipts >= MIN(budget.receipts, 128u) || !budget.deadline_micros || OS::get_singleton()->get_ticks_usec() >= budget.deadline_micros || request.capture_inflight || request.continuation_inflight) {
			return ERR_BUSY;
		}
		const RID viewport = action.camera_ready_viewport;
		++request.capture_inflight;
		usage.controls = 1; // The same original OBSERVE dispatch.
		++usage.passes;
		++usage.receipts;
		unlock_mutex_for_call();
		RendererViewport::Viewport::ViewPresentationKey native_key;
		const Error received = action.host_view_prepared ? RSG::viewport->viewport_receive_host_view(viewport, action.host_view_camera, native_key) : OK;
		const bool subscribed = received == OK && RSG::viewport->viewport_subscribe_camera_source(viewport, observer);
		relock_mutex_after_call();
		CRASH_COND(request.serial != observer->request.handle_serial || !request.capture_inflight || &action.camera_ready_subscriber != observer);
		if (subscribed && action.host_view_prepared) {
			action.host_view_key = native_key;
			action.host_view_received = true;
		}
		observer->subscribed = subscribed;
		--request.capture_inflight;
		return subscribed ? ERR_BUSY : ERR_UNAVAILABLE; // One paid installation per turn.
	}
	return OK;
}

Error Registry::camera_ready_dispatch_observer(ProductionCameraReadySubscriber &observer, const GDExtensionProductionCameraSampleV1 &sample) {
	// The embedded facet always names its original request and never falls
	// back to the legacy attachment relay after close or arena reuse.
	ProductionRequest *request = nullptr;
	{
		Lock lock(*this);
		if (observer.registry != this || observer.closed || observer.delivery.is_null() || observer.request.registry_instance != instance) {
			return ERR_UNAUTHORIZED;
		}
		ProductionAttachment *attachment = nullptr;
		for (auto *candidate : production_attachments) {
			if (candidate && candidate->serial == observer.attachment.handle_serial) {
				attachment = candidate;
				break;
			}
		}
		if (!attachment) {
			return ERR_DOES_NOT_EXIST;
		}
		for (uint32_t i = 0; i < attachment->quote.capacity.requests; ++i) {
			if (attachment->requests[i].serial == observer.request.handle_serial) {
				request = &attachment->requests[i];
				break;
			}
		}
		if (!request || request->attachment != attachment || request->cancelled || request->release_started || request->frozen || request->append_effect_entered || request->effects_pending || request->source_device_lost || request->continuation_inflight || request->control.state != ProductionControlState::OWNER_CONSUMED || observer.action_ordinal >= request->action_count) {
			return ERR_BUSY;
		}
		auto &action = request->actions[observer.action_ordinal];
		if (action.output_camera_pending || action.staged_predecessor_intent) {
			return ERR_BUSY;
		} // Explicit stage owns camera binding; never run the compatibility DSO relay.
		if (action.request != request || action.declaration.action_ordinal != observer.action_ordinal || action.declaration.action_kind != GDEXTENSION_PRODUCTION_NATIVE_OUTPUT_V1 || &action.camera_ready_subscriber != &observer || action.preinput_camera_returned || observer.delivery->get_viewport() != action.camera_ready_viewport) {
			return ERR_INVALID_DATA;
		}
		if (action.host_view_prepared && (!action.host_view_received || observer.delivery->get_invocation().camera != action.host_view_camera || sample.camera.view_id != action.host_view_key.view_id || sample.camera.view_epoch != action.host_view_key.view_epoch || !sample.present_seq)) {
			return ERR_INVALID_DATA;
		}
		if (request->capture_inflight == UINT32_MAX) {
			return ERR_BUSY;
		}
		// Pin the original arena across CallbackScope admission and DSO delivery.
		// Only production_retain_camera_ready writes the source, after admission.
		++request->capture_inflight;
		observer.delivery_pinned = true;
	}
	return camera_ready_call_relay(observer.attachment, sample, observer.request, observer.action_ordinal);
}

void Registry::camera_ready_finish_delivery(ProductionCameraReadySubscriber &observer) {
	Lock lock(*this);
	if (!observer.delivery_pinned) {
		return;
	}
	for (auto *attachment : production_attachments) {
		if (!attachment || attachment->serial != observer.attachment.handle_serial) {
			continue;
		}
		for (uint32_t i = 0; i < attachment->quote.capacity.requests; ++i) {
			auto &request = attachment->requests[i];
			if (request.serial != observer.request.handle_serial) {
				continue;
			}
			CRASH_COND(!request.capture_inflight || observer.action_ordinal >= request.action_count || &request.actions[observer.action_ordinal].camera_ready_subscriber != &observer);
			observer.delivery_pinned = false;
			--request.capture_inflight;
			return; // Do not access observer after releasing its final arena pin.
		}
	}
	CRASH_NOW_MSG("Original camera subscriber arena disappeared while delivery was pinned.");
}

namespace {
bool is_frame_start_camera_disabled_by_env() {
	const NativeDrainDiagnostic::EnvironmentValue env_val("ANGE_DISABLE_FRAME_START_CAMERA");
	const char *env = env_val.get();
	return env != nullptr && env[0] != '\0' && std::strcmp(env, "0") != 0 &&
			std::strcmp(env, "false") != 0 && std::strcmp(env, "FALSE") != 0;
}

struct FrameStartCameraSyncCall {
	RID viewport;
	RID camera;
	Error result = ERR_UNAVAILABLE;
};

void ange_invoke_frame_start_camera_rt_trampoline(int64_t p_state_addr) {
	auto *state = reinterpret_cast<FrameStartCameraSyncCall *>(static_cast<intptr_t>(p_state_addr));
	if (!state || !RSG::scene) {
		return;
	}
	state->result = static_cast<RendererSceneCull *>(RSG::scene)->publish_and_invoke_frame_start_camera(state->viewport, state->camera);
}
} // namespace

int32_t ange_invoke_frame_start_camera_v1(uint64_t p_viewport_rid, uint64_t p_camera_rid) {
	if (is_frame_start_camera_disabled_by_env()) {
		return int32_t(ERR_UNAVAILABLE);
	}
	if (!p_viewport_rid || !p_camera_rid) {
		return int32_t(ERR_INVALID_PARAMETER);
	}
	RenderingServer *rs = RenderingServer::get_singleton();
	if (!rs || !RSG::viewport || !RSG::scene) {
		return int32_t(ERR_UNAVAILABLE);
	}
	if (!RSG::viewport->is_frame_pre_draw_active()) {
		return int32_t(ERR_UNAVAILABLE);
	}
	// Flush any just-queued RECORD / OBSERVE controls so RT receives
	// viewport_receive_host_view + viewport_subscribe_camera_source first.
	rs->flush_command_queue_only();
	const RID viewport = RID::from_uint64(p_viewport_rid);
	const RID camera = RID::from_uint64(p_camera_rid);
	if (rs->is_on_render_thread()) {
		return int32_t(static_cast<RendererSceneCull *>(RSG::scene)->publish_and_invoke_frame_start_camera(viewport, camera));
	}
	FrameStartCameraSyncCall state{ viewport, camera, ERR_UNAVAILABLE };
	rs->call_on_render_thread(callable_mp_static(&ange_invoke_frame_start_camera_rt_trampoline).bind(static_cast<int64_t>(reinterpret_cast<intptr_t>(&state))));
	rs->flush_command_queue_only();
	return int32_t(state.result);
}
} // namespace GDExtensionDeviceExit
