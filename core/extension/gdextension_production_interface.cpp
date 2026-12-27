/**************************************************************************/
/*  gdextension_production_interface.cpp                                  */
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

#include "core/extension/gdextension.h"
#include "core/extension/gdextension_camera_ready.h"
#include "core/extension/gdextension_external_output_interface.h"
#include "core/extension/gdextension_production_request.h" // IWYU pragma: keep
#include "core/extension/gdextension_production_wave_abi.h"
#include "servers/rendering/rendering_device.h"

#include <cstddef>
#include <cstring>
#include <type_traits>

GDExtensionDeviceSessionResultV1 ange_production_wave_compile_v1(
		const AngeProductionWaveCompileInputV1 *p_input,
		AngeProductionWaveCompileResultV1 *r_result) {
	return GDExtensionDeviceExit::Registry::get_singleton().production_wave_compile_v1(p_input, r_result);
}

GDExtensionDeviceSessionResultV1 ange_production_wave_execute_v1(
		const AngeProductionWaveExecuteInputV1 *p_input,
		AngeProductionWaveExecuteResultV1 *r_result) {
	return GDExtensionDeviceExit::Registry::get_singleton().production_wave_execute_v1(p_input, r_result);
}

GDExtensionDeviceSessionResultV1 ange_production_wave_execute_batch_v1(
		const AngeProductionWaveExecuteBatchInputV1 *p_input,
		AngeProductionWaveExecuteResultV1 *r_results) {
	return GDExtensionDeviceExit::Registry::get_singleton().production_wave_execute_batch_v1(p_input, r_results);
}

GDExtensionDeviceSessionResultV1 ange_production_wave_poll_status_v1(
		AngeProductionWaveHandleV1 p_wave,
		AngeProductionWavePollStatusResultV1 *r_result) {
	return GDExtensionDeviceExit::Registry::get_singleton().production_wave_poll_status_v1(p_wave, r_result);
}

GDExtensionDeviceSessionResultV1 ange_production_wave_poll_status_batch_v1(
		const AngeProductionWavePollStatusBatchInputV1 *p_input,
		AngeProductionWavePollStatusResultV1 *r_results) {
	return GDExtensionDeviceExit::Registry::get_singleton().production_wave_poll_status_batch_v1(p_input, r_results);
}

GDExtensionDeviceSessionResultV1 ange_production_wave_destroy_v1(
		AngeProductionWaveHandleV1 p_wave) {
	return GDExtensionDeviceExit::Registry::get_singleton().production_wave_destroy_v1(p_wave);
}

GDExtensionDeviceSessionResultV1 ange_production_wave_run_aux_v1(
		GDExtensionProductionAttachmentRefV1 p_attachment,
		AngeProductionWaveAuxCallbackV1 p_callback,
		void *p_userdata) {
	AngeProductionWaveExecuteInputV1 in{};
	in.abi = { ANGE_PRODUCTION_WAVE_ABI_VERSION_V1, uint32_t(sizeof(AngeProductionWaveExecuteInputV1)), 0 };
	in.wave.registry_instance = p_attachment.registry_instance;
	in.wave.wave_serial = p_attachment.handle_serial;
	in.flags = ANGE_WAVE_EXEC_INTERNAL_RUN_AUX_V1;
	in.param_slab = reinterpret_cast<const void *>(p_callback);
	in.set_overrides = reinterpret_cast<const AngeProductionWaveDynamicSetOverrideV1 *>(p_userdata);
	AngeProductionWaveExecuteResultV1 out{};
	return GDExtensionDeviceExit::Registry::get_singleton().production_wave_execute_v1(&in, &out);
}

static_assert(std::is_same_v<decltype(&::ange_production_wave_compile_v1), AngeProductionWaveCompileFnV1>);
static_assert(std::is_same_v<decltype(&::ange_production_wave_execute_v1), AngeProductionWaveExecuteFnV1>);
static_assert(std::is_same_v<decltype(&::ange_production_wave_execute_batch_v1), AngeProductionWaveExecuteBatchFnV1>);
static_assert(std::is_same_v<decltype(&::ange_production_wave_poll_status_v1), AngeProductionWavePollStatusFnV1>);
static_assert(std::is_same_v<decltype(&::ange_production_wave_poll_status_batch_v1), AngeProductionWavePollStatusBatchFnV1>);
static_assert(std::is_same_v<decltype(&::ange_production_wave_destroy_v1), AngeProductionWaveDestroyFnV1>);
static_assert(std::is_same_v<decltype(&::ange_production_wave_run_aux_v1), AngeProductionWaveRunAuxFnV1>);

namespace GDExtensionDeviceExit {
namespace {
struct SceneMemoryRange {
	uintptr_t begin = 0, end = 0;
};
bool scene_object_range(const void *data, size_t bytes, size_t alignment, SceneMemoryRange &range) {
	const uintptr_t begin = reinterpret_cast<uintptr_t>(data);
	if (!begin || begin % alignment || bytes > UINTPTR_MAX - begin) {
		return false;
	}
	range = { begin, begin + bytes };
	return true;
}
template <class T>
bool scene_object_range(const T *value, SceneMemoryRange &range) {
	return scene_object_range(value, sizeof(T), alignof(T), range);
}
bool scene_ranges_overlap(const SceneMemoryRange &a, const SceneMemoryRange &b) {
	return a.begin < b.end && b.begin < a.end;
}
} // namespace
GDExtensionDeviceSessionResultV1 device_session_scene_operation_query_v1(GDExtensionProductionRequestRefV1 request, uint64_t ordinal, const GDExtensionSceneOperationKeyV1 *key, GDExtensionSceneReadOutcomeV1 *out) {
	SceneMemoryRange input, output;
	if (!scene_object_range(key, input) || !scene_object_range(out, output) || scene_ranges_overlap(input, output)) {
		return { ERR_INVALID_PARAMETER, 0, 0, 0 };
	}
	return { Registry::get_singleton().scene_phase_query_operation(request, ordinal, *key, *out), 0, 0, 0 };
}
GDExtensionDeviceSessionResultV1 device_session_scene_operation_bind_v1(GDExtensionProductionRequestRefV1 request, uint64_t ordinal, const GDExtensionSceneOperationKeyV1 *key) {
	SceneMemoryRange input;
	if (!scene_object_range(key, input)) {
		return { ERR_INVALID_PARAMETER, 0, 0, 0 };
	}
	return { Registry::get_singleton().scene_phase_bind_operation(request, ordinal, *key), 0, 0, 0 };
}
GDExtensionDeviceSessionResultV1 scene_phase_bind_operation(GDExtensionProductionRequestRefV1 request, uint64_t ordinal, const GDExtensionSceneOperationKeyV1 *key) {
	return device_session_scene_operation_bind_v1(request, ordinal, key);
}
GDExtensionDeviceSessionResultV1 device_session_scene_phase_capability_v1(GDExtensionProductionAttachmentRefV1 attachment, GDExtensionSceneOpaque32V1 *out) {
	SceneMemoryRange output;
	if (!scene_object_range(out, output)) {
		return { ERR_INVALID_PARAMETER, 0, 0, 0 };
	}
	return { Registry::get_singleton().scene_phase_capability(attachment, *out), 0, 0, 0 };
}
GDExtensionDeviceSessionResultV1 device_session_scene_phase_relay_v1(GDExtensionConstTypePtr callable, GDExtensionScenePhaseReceiverV1 receiver, GDExtensionNormalRelayRefV1 *out) {
	SceneMemoryRange input, output;
	if (!receiver || !scene_object_range(callable, sizeof(Callable), alignof(Callable), input) || !scene_object_range(out, output) || scene_ranges_overlap(input, output)) {
		return { ERR_INVALID_PARAMETER, 0, 0, 0 };
	}
	const GDExtensionNormalRelayRefV1 empty{};
	if (memcmp(out, &empty, sizeof(empty))) {
		return { ERR_INVALID_PARAMETER, 0, 0, 0 };
	}
	NormalRelayToken token;
	const Error error = Registry::get_singleton().scene_phase_install_relay(*reinterpret_cast<const Callable *>(callable), receiver, token);
	if (error == OK) {
		return { Registry::get_singleton().scene_phase_encode_relay(token, *out), 0, 0, 0 };
	}
	return { error, 0, 0, 0 };
}
GDExtensionDeviceSessionResultV1 device_session_camera_ready_relay_v1(GDExtensionConstTypePtr callable, ProductionCameraReadyReceiver receiver, GDExtensionNormalRelayRefV1 *out) {
	SceneMemoryRange input, output;
	if (!receiver || !scene_object_range(callable, sizeof(Callable), alignof(Callable), input) || !scene_object_range(out, output) || scene_ranges_overlap(input, output)) {
		return { ERR_INVALID_PARAMETER, 0, 0, 0 };
	}
	const GDExtensionNormalRelayRefV1 empty{};
	if (memcmp(out, &empty, sizeof(empty))) {
		return { ERR_INVALID_PARAMETER, 0, 0, 0 };
	}
	NormalRelayToken token;
	const Error error = Registry::get_singleton().camera_ready_install_relay(*reinterpret_cast<const Callable *>(callable), receiver, token);
	return { error == OK ? Registry::get_singleton().camera_ready_encode_relay(token, *out) : error, 0, 0, 0 };
}
GDExtensionDeviceSessionResultV1 device_session_production_retain_camera_ready_v1(GDExtensionProductionRequestRefV1 request, uint64_t action_ordinal) {
	return Registry::get_singleton().production_retain_camera_ready(request, action_ordinal);
}
GDExtensionDeviceSessionResultV1 device_session_camera_ready_bind_relay_v1(GDExtensionProductionAttachmentRefV1 attachment, GDExtensionNormalRelayRefV1 relay) {
	NormalRelayToken token{ scene_phase_word(relay.token, 0), scene_phase_word(relay.token, 1) };
	GDExtensionNormalRelayRefV1 original{};
	auto &registry = Registry::get_singleton();
	const Error error = registry.camera_ready_encode_relay(token, original);
	if (error != OK) {
		return { error, 0, 0, 0 };
	}
	if (memcmp(&relay, &original, sizeof(relay))) {
		return { ERR_INVALID_DATA, 0, 0, 0 };
	}
	return { registry.camera_ready_bind_relay(attachment, token), 0, 0, 0 };
}
GDExtensionDeviceSessionResultV1 device_session_camera_ready_bind_viewport_v1(GDExtensionProductionAttachmentRefV1 attachment, GDExtensionNormalRelayRefV1 relay, uint64_t viewport_rid) {
	NormalRelayToken token{ scene_phase_word(relay.token, 0), scene_phase_word(relay.token, 1) };
	GDExtensionNormalRelayRefV1 original{};
	auto &registry = Registry::get_singleton();
	const Error error = registry.camera_ready_encode_relay(token, original);
	if (error != OK) {
		return { error, 0, 0, 0 };
	}
	if (memcmp(&relay, &original, sizeof(relay))) {
		return { ERR_INVALID_DATA, 0, 0, 0 };
	}
	return { registry.camera_ready_bind_viewport(attachment, token, RID::from_uint64(viewport_rid)), 0, 0, 0 };
}
GDExtensionDeviceSessionResultV1 device_session_camera_ready_bind_request_v1(GDExtensionProductionRequestRefV1 request, uint64_t action_ordinal, GDExtensionNormalRelayRefV1 relay, uint64_t viewport_rid) {
	NormalRelayToken token{ scene_phase_word(relay.token, 0), scene_phase_word(relay.token, 1) };
	GDExtensionNormalRelayRefV1 original{};
	auto &registry = Registry::get_singleton();
	const Error error = registry.camera_ready_encode_relay(token, original);
	if (error != OK) {
		return { error, 0, 0, 0 };
	}
	if (memcmp(&relay, &original, sizeof(relay))) {
		return { ERR_INVALID_DATA, 0, 0, 0 };
	}
	return registry.camera_ready_bind_request(request, action_ordinal, token, RID::from_uint64(viewport_rid));
}
GDExtensionDeviceSessionResultV1 device_session_camera_ready_close_v1(GDExtensionProductionAttachmentRefV1 attachment, GDExtensionNormalRelayRefV1 relay, GDExtensionCameraReadyCloseV1 *out) {
	SceneMemoryRange output;
	if (!scene_object_range(out, output)) {
		return { ERR_INVALID_PARAMETER, 0, 0, 0 };
	}
	return { Registry::get_singleton().camera_ready_close(attachment, relay, *out), 0, 0, 0 };
}
GDExtensionDeviceSessionResultV1 device_session_production_read_camera_ready_v1(GDExtensionProductionRequestRefV1 request, uint64_t action_ordinal, GDExtensionProductionCameraSampleV1 *out) {
	return Registry::get_singleton().production_read_camera_ready(request, action_ordinal, out);
}
GDExtensionDeviceSessionResultV1 device_session_scene_phase_register_v1(GDExtensionNormalRelayRefV1 relay, GDExtensionProductionAttachmentRefV1 attachment, const GDExtensionScenePhaseSinkConfigV1 *config, GDExtensionScenePhaseRegistrationRefV1 *out) {
	SceneMemoryRange input, output;
	if (!scene_object_range(config, input) || !scene_object_range(out, output) || scene_ranges_overlap(input, output)) {
		return { ERR_INVALID_PARAMETER, 0, 0, 0 };
	}
	return { Registry::get_singleton().scene_phase_register(relay, attachment, *config, *out), 0, 0, 0 };
}
GDExtensionDeviceSessionResultV1 device_session_scene_phase_unregister_v1(GDExtensionScenePhaseRegistrationRefV1 registration, GDExtensionScenePhaseCloseV1 *out) {
	SceneMemoryRange output;
	if (!scene_object_range(out, output)) {
		return { ERR_INVALID_PARAMETER, 0, 0, 0 };
	}
	return { Registry::get_singleton().scene_phase_unregister(registration, *out), 0, 0, 0 };
}
GDExtensionDeviceSessionResultV1 device_session_scene_depth_snapshot_arm_v1(GDExtensionProductionAttachmentRefV1 attachment, const GDExtensionSceneDepthSnapshotArmV1 *input) {
	SceneMemoryRange input_range;
	if (!scene_object_range(input, input_range)) {
		return { ERR_INVALID_PARAMETER, 0, 0, 0 };
	}
	return { Registry::get_singleton().scene_depth_snapshot_arm(attachment, *input), 0, 0, 0 };
}
GDExtensionDeviceSessionResultV1 device_session_scene_depth_snapshot_borrow_v1(GDExtensionProductionPhysicalContextRefV1 context, GDExtensionProductionRequestRefV1 request, uint64_t action_ordinal, uint64_t viewport_rid, const GDExtensionSceneOperationKeyV1 *key, GDExtensionSceneDepthSnapshotBorrowResultV1 *out) {
	SceneMemoryRange key_range, out_range;
	if (!scene_object_range(key, key_range) || !scene_object_range(out, out_range) || scene_ranges_overlap(key_range, out_range)) {
		return { ERR_INVALID_PARAMETER, 0, 0, 0 };
	}
	return { Registry::get_singleton().scene_depth_snapshot_borrow(context, request, action_ordinal, RID::from_uint64(viewport_rid), *key, *out), 0, 0, 0 };
}

static_assert(std::is_standard_layout_v<GDExtensionSceneDepthSnapshotArmV1> && std::is_trivially_copyable_v<GDExtensionSceneDepthSnapshotArmV1>);
static_assert(sizeof(GDExtensionSceneDepthSnapshotArmV1) == 32);
static_assert(std::is_standard_layout_v<GDExtensionSceneDepthSnapshotBorrowResultV1> && std::is_trivially_copyable_v<GDExtensionSceneDepthSnapshotBorrowResultV1>);
static_assert(sizeof(GDExtensionSceneDepthSnapshotBorrowResultV1) == 216);
static_assert(std::is_same_v<decltype(&device_session_scene_depth_snapshot_arm_v1), GDExtensionInterfaceDeviceSessionSceneDepthSnapshotArmV1>);
static_assert(std::is_same_v<decltype(&device_session_scene_depth_snapshot_borrow_v1), GDExtensionInterfaceDeviceSessionSceneDepthSnapshotBorrowV1>);

static_assert(std::is_same_v<decltype(&device_session_scene_operation_query_v1), GDExtensionInterfaceDeviceSessionSceneOperationQueryV1>);
static_assert(std::is_same_v<decltype(&device_session_scene_operation_bind_v1), GDExtensionInterfaceDeviceSessionSceneOperationBindV1>);
static_assert(std::is_same_v<decltype(&scene_phase_bind_operation), GDExtensionInterfaceScenePhaseBindOperation>);
static_assert(sizeof(GDExtensionSceneOperationKeyV1) == 200);
static_assert(std::is_standard_layout_v<GDExtensionSceneOperationKeyV1> && std::is_trivially_copyable_v<GDExtensionSceneOperationKeyV1>);
static_assert(std::is_standard_layout_v<GDExtensionProductionOutputPrepareV3> && std::is_trivially_copyable_v<GDExtensionProductionOutputPrepareV3>);
static_assert(std::is_standard_layout_v<GDExtensionOutputAcquireResultV2> && std::is_trivially_copyable_v<GDExtensionOutputAcquireResultV2>);
static_assert(std::is_same_v<decltype(&device_session_scene_phase_capability_v1), GDExtensionInterfaceDeviceSessionScenePhaseCapabilityV1>);
static_assert(std::is_same_v<decltype(&device_session_scene_phase_relay_v1), GDExtensionInterfaceDeviceSessionScenePhaseRelayV1>);
static_assert(std::is_same_v<decltype(&device_session_camera_ready_relay_v1), GDExtensionInterfaceDeviceSessionCameraReadyRelayV1>);
static_assert(std::is_same_v<decltype(&device_session_camera_ready_bind_relay_v1), GDExtensionInterfaceDeviceSessionCameraReadyBindRelayV1>);
static_assert(std::is_same_v<decltype(&device_session_camera_ready_bind_viewport_v1), GDExtensionInterfaceDeviceSessionCameraReadyBindViewportV1>);
static_assert(std::is_same_v<decltype(&device_session_camera_ready_bind_request_v1), GDExtensionInterfaceDeviceSessionCameraReadyBindRequestV1>);
static_assert(std::is_same_v<decltype(&device_session_camera_ready_close_v1), GDExtensionInterfaceDeviceSessionCameraReadyCloseV1>);
static_assert(std::is_same_v<decltype(&device_session_production_retain_camera_ready_v1), GDExtensionInterfaceDeviceSessionProductionRetainCameraReadyV1>);
static_assert(std::is_same_v<decltype(&device_session_production_read_camera_ready_v1), GDExtensionInterfaceDeviceSessionProductionReadCameraReadyV1>);
static_assert(std::is_same_v<decltype(&device_session_scene_phase_register_v1), GDExtensionInterfaceDeviceSessionScenePhaseRegisterV1>);
static_assert(std::is_same_v<decltype(&device_session_scene_phase_unregister_v1), GDExtensionInterfaceDeviceSessionScenePhaseUnregisterV1>);

namespace {
static_assert(std::is_standard_layout_v<GDExtensionProductionCapacityV1> && std::is_trivially_copyable_v<GDExtensionProductionCapacityV1>);
static_assert(std::is_standard_layout_v<GDExtensionProductionRasterActionV1> && std::is_trivially_copyable_v<GDExtensionProductionRasterActionV1>);
static_assert(std::is_standard_layout_v<GDExtensionProductionMetadataQuoteV1> && std::is_trivially_copyable_v<GDExtensionProductionMetadataQuoteV1>);
static_assert(std::is_standard_layout_v<GDExtensionProductionInstallationReportV1> && std::is_trivially_copyable_v<GDExtensionProductionInstallationReportV1>);
static_assert(std::is_standard_layout_v<GDExtensionProductionOperationV1> && std::is_trivially_copyable_v<GDExtensionProductionOperationV1>);
static_assert(std::is_standard_layout_v<GDExtensionProductionSetBindingV1> && std::is_trivially_copyable_v<GDExtensionProductionSetBindingV1>);
static_assert(std::is_standard_layout_v<GDExtensionProductionDispatchV1> && std::is_trivially_copyable_v<GDExtensionProductionDispatchV1>);
static_assert(std::is_standard_layout_v<GDExtensionProductionCopyV1> && std::is_trivially_copyable_v<GDExtensionProductionCopyV1>);
static_assert(std::is_standard_layout_v<GDExtensionProductionUploadV1> && std::is_trivially_copyable_v<GDExtensionProductionUploadV1>);
static_assert(std::is_standard_layout_v<GDExtensionProductionAppendV1> && std::is_trivially_copyable_v<GDExtensionProductionAppendV1>);
static_assert(std::is_standard_layout_v<GDExtensionProductionReportV1> && std::is_trivially_copyable_v<GDExtensionProductionReportV1>);
static_assert(std::is_standard_layout_v<GDExtensionProductionSegmentV1> && std::is_trivially_copyable_v<GDExtensionProductionSegmentV1>);
static_assert(std::is_standard_layout_v<GDExtensionProductionServiceBudgetV1> && std::is_trivially_copyable_v<GDExtensionProductionServiceBudgetV1>);
static_assert(std::is_standard_layout_v<GDExtensionProductionRecordReportV1> && std::is_trivially_copyable_v<GDExtensionProductionRecordReportV1>);
static_assert(std::is_standard_layout_v<GDExtensionProductionPhysicalContextRefV1> && std::is_trivially_copyable_v<GDExtensionProductionPhysicalContextRefV1>);
GDExtensionDeviceSessionResultV1 device_session_production_quote_v1(const GDExtensionDeviceExitAbi *abi, GDExtensionDeviceExitSceneReadyContextRef scene_ready, GDExtensionProducerRegistrationRefV1 producer, GDExtensionDeviceRegistryContextRef device_context, GDExtensionOriginalDeviceSessionRef device_session, const GDExtensionProductionCapacityV1 *capacity, GDExtensionProductionMetadataQuoteV1 *out_quote) {
	return Registry::get_singleton().production_quote(abi, scene_ready, producer, device_context, device_session, capacity, out_quote);
}
static_assert(std::is_same_v<decltype(&device_session_production_quote_v1), GDExtensionInterfaceDeviceSessionProductionQuoteV1>);
GDExtensionDeviceSessionResultV1 device_session_production_accept_v1(const GDExtensionDeviceExitAbi *abi, GDExtensionDeviceExitSceneReadyContextRef scene_ready, GDExtensionProducerRegistrationRefV1 producer, GDExtensionDeviceRegistryContextRef device_context, GDExtensionOriginalDeviceSessionRef device_session, GDExtensionDeviceExitLibraryCodeHoldRef code_hold, const GDExtensionProductionMetadataQuoteV1 *quote, GDExtensionProductionAttachmentRefV1 *out_attachment, GDExtensionProductionInstallationReportV1 *out_report) {
	return Registry::get_singleton().production_accept(abi, scene_ready, producer, device_context, device_session, code_hold, quote, out_attachment, out_report);
}
static_assert(std::is_same_v<decltype(&device_session_production_accept_v1), GDExtensionInterfaceDeviceSessionProductionAcceptV1>);
int32_t device_session_production_install_record_receiver_v1(GDExtensionDeviceExitSceneReadyContextRef scene_ready, GDExtensionProductionAttachmentRefV1 attachment, GDExtensionProductionRecordReceiverV1 record_receiver, void *userdata, GDExtensionProductionMetadataReceiverV1 metadata_receiver) {
	if (!metadata_receiver) {
		return ERR_INVALID_PARAMETER; // Both protected RT and late owner return lanes are installed together.
	}
	return int32_t(Registry::get_singleton().production_install_record_receiver(scene_ready, attachment, record_receiver, userdata, metadata_receiver));
}
static_assert(std::is_same_v<decltype(&device_session_production_install_record_receiver_v1), GDExtensionInterfaceDeviceSessionProductionInstallRecordReceiverV1>);
GDExtensionDeviceSessionResultV1 device_session_production_reserve_v1(GDExtensionProductionAttachmentRefV1 attachment, const GDExtensionProductionOperationV1 *operation, const GDExtensionProductionCapacityV1 *capacity, const GDExtensionProductionActionV1 *actions, uint32_t action_count, const GDExtensionProductionResourceV1 *resources, uint32_t resource_count, const GDExtensionProductionUseV1 *uses, uint32_t use_count, const GDExtensionProductionReadbackV1 *readbacks, uint32_t readback_count, GDExtensionProductionRequestRefV1 *out_request) {
	return Registry::get_singleton().production_reserve(attachment, operation, capacity, actions, action_count, resources, resource_count, uses, use_count, readbacks, readback_count, out_request);
}
static_assert(std::is_same_v<decltype(&device_session_production_reserve_v1), GDExtensionInterfaceDeviceSessionProductionReserveV1>);
GDExtensionDeviceSessionResultV1 device_session_production_raster_reserve_v1(GDExtensionProductionAttachmentRefV1 attachment, const GDExtensionProductionOperationV1 *operation, const GDExtensionProductionCapacityV1 *capacity, const GDExtensionProductionRasterActionV1 *action, GDExtensionProductionRequestRefV1 *out_request) {
	return Registry::get_singleton().production_raster_reserve(attachment, operation, capacity, action, out_request);
}
static_assert(std::is_same_v<decltype(&device_session_production_raster_reserve_v1), GDExtensionInterfaceDeviceSessionProductionRasterReserveV1>);
GDExtensionDeviceSessionResultV1 device_session_production_raster_prepare_v1(GDExtensionProductionRequestRefV1 request, const GDExtensionProductionRasterPrepareV1 *prepare, const void *shader_binary, uint64_t bytes, GDExtensionProductionRasterPrepareReportV1 *out_report) {
	return Registry::get_singleton().production_raster_prepare(request, prepare, shader_binary, bytes, out_report);
}
static_assert(std::is_same_v<decltype(&device_session_production_raster_prepare_v1), GDExtensionInterfaceDeviceSessionProductionRasterPrepareV1>);
GDExtensionDeviceSessionResultV1 device_session_production_raster_prepare_report_v1(GDExtensionProductionRequestRefV1 request, GDExtensionProductionRasterPrepareReportV1 *out_report) {
	return Registry::get_singleton().production_raster_prepare_report(request, out_report);
}
static_assert(std::is_same_v<decltype(&device_session_production_raster_prepare_report_v1), GDExtensionInterfaceDeviceSessionProductionRasterPrepareReportV1>);
GDExtensionDeviceSessionResultV1 device_session_production_raster_begin_v1(GDExtensionProductionPhysicalContextRefV1 context, GDExtensionProductionRequestRefV1 request, uint64_t revision) {
	return Registry::get_singleton().production_raster_begin(context, request, revision);
}
static_assert(std::is_same_v<decltype(&device_session_production_raster_begin_v1), GDExtensionInterfaceDeviceSessionProductionRasterBeginV1>);

GDExtensionDeviceSessionResultV1 device_session_production_raster_end_v1(GDExtensionProductionPhysicalContextRefV1 context, GDExtensionProductionRequestRefV1 request) {
	return Registry::get_singleton().production_raster_end(context, request);
}
static_assert(std::is_same_v<decltype(&device_session_production_raster_end_v1), GDExtensionInterfaceDeviceSessionProductionRasterEndV1>);

GDExtensionDeviceSessionResultV1 device_session_production_control_receipt_v1(GDExtensionProductionRequestRefV1 request, uint64_t expected_control_serial, GDExtensionProductionControlReceiptV1 *out_receipt) {
	return Registry::get_singleton().production_control_receipt(request, expected_control_serial, out_receipt);
}
static_assert(std::is_same_v<decltype(&device_session_production_control_receipt_v1), GDExtensionInterfaceDeviceSessionProductionControlReceiptV1>);
GDExtensionDeviceSessionResultV1 device_session_production_record_history_v1(GDExtensionProductionRequestRefV1 request, uint64_t control_serial, GDExtensionProductionRecordHistoryV1 *out_history) {
	return Registry::get_singleton().production_record_history(request, control_serial, out_history);
}
static_assert(std::is_same_v<decltype(&device_session_production_record_history_v1), GDExtensionInterfaceDeviceSessionProductionRecordHistoryV1>);

int32_t device_session_production_record_schedule_v1(GDExtensionProductionRequestRefV1 request, uint64_t *out_control_serial) {
	return int32_t(Registry::get_singleton().production_record_schedule(request, out_control_serial));
}
static_assert(std::is_same_v<decltype(&device_session_production_record_schedule_v1), GDExtensionInterfaceDeviceSessionProductionRecordScheduleV1>);
int32_t device_session_production_output_cancel_schedule_v1(GDExtensionProductionRequestRefV1 request, const GDExtensionProductionServiceBudgetV1 *budget, uint64_t *out_control_serial) {
	return Registry::get_singleton().production_output_cancel_schedule(request, budget, out_control_serial);
}
static_assert(std::is_same_v<decltype(&device_session_production_output_cancel_schedule_v1), GDExtensionInterfaceDeviceSessionProductionOutputCancelScheduleV1>);
GDExtensionDeviceSessionResultV1 device_session_production_record_consume_v1(GDExtensionProductionRequestRefV1 request, uint64_t control_serial, GDExtensionProductionRecordReportV1 *out_report) {
	return Registry::get_singleton().production_record_consume(request, control_serial, out_report);
}
static_assert(std::is_same_v<decltype(&device_session_production_record_consume_v1), GDExtensionInterfaceDeviceSessionProductionRecordConsumeV1>);
GDExtensionDeviceSessionResultV1 device_session_production_append_v1(GDExtensionProductionPhysicalContextRefV1 physical_context, GDExtensionProductionRequestRefV1 request, uint64_t canonical_suboperation, uint64_t revision, GDExtensionProductionAppendV1 *out_append) {
	return Registry::get_singleton().production_append(physical_context, request, canonical_suboperation, revision, out_append);
}
static_assert(std::is_same_v<decltype(&device_session_production_append_v1), GDExtensionInterfaceDeviceSessionProductionAppendV1>);
GDExtensionDeviceSessionResultV1 device_session_production_close_segment_v1(GDExtensionProductionPhysicalContextRefV1 physical_context, GDExtensionProductionRequestRefV1 request, GDExtensionProductionSegmentV1 *out_segment) {
	return Registry::get_singleton().production_close_segment(physical_context, request, out_segment);
}
static_assert(std::is_same_v<decltype(&device_session_production_close_segment_v1), GDExtensionInterfaceDeviceSessionProductionCloseSegmentV1>);
GDExtensionDeviceSessionResultV1 device_session_production_ack_segment_v1(GDExtensionProductionRequestRefV1 request, uint64_t segment, uint64_t segment_revision) {
	return Registry::get_singleton().production_ack_segment(request, segment, segment_revision);
}
static_assert(std::is_same_v<decltype(&device_session_production_ack_segment_v1), GDExtensionInterfaceDeviceSessionProductionAckSegmentV1>);
GDExtensionDeviceSessionResultV1 device_session_production_open_v1(GDExtensionDeviceExitSceneReadyContextRef scene_ready, GDExtensionProductionAttachmentRefV1 attachment) {
	return Registry::get_singleton().production_open(scene_ready, attachment);
}
static_assert(std::is_same_v<decltype(&device_session_production_open_v1), GDExtensionInterfaceDeviceSessionProductionOpenV1>);
GDExtensionDeviceSessionResultV1 device_session_production_set_create_v1(GDExtensionProductionRequestRefV1 request, uint32_t resource_slot, uint32_t unit_slot, uint32_t shader_set, const GDExtensionProductionSetBindingV1 *bindings, uint32_t binding_count) {
	return Registry::get_singleton().production_set_create(request, resource_slot, unit_slot, shader_set, bindings, binding_count);
}
static_assert(std::is_same_v<decltype(&device_session_production_set_create_v1), GDExtensionInterfaceDeviceSessionProductionSetCreateV1>);
GDExtensionDeviceSessionResultV1 device_session_production_storage_create_v1(GDExtensionProductionRequestRefV1 request, uint32_t resource_slot, const GDExtensionStorageCreateRequestV1 *origin, GDExtensionStorageBackingV1 *out_backing) {
	return Registry::get_singleton().production_storage_create(request, resource_slot, origin, out_backing);
}
static_assert(std::is_same_v<decltype(&device_session_production_storage_create_v1), GDExtensionInterfaceDeviceSessionProductionStorageCreateV1>);
GDExtensionDeviceSessionResultV1 device_session_production_storage_retire_v1(GDExtensionProductionRequestRefV1 request, uint32_t resource_slot, const GDExtensionStorageRetireRequestV1 *origin, GDExtensionStorageRetireRefV1 *out_retire, GDExtensionStorageRetireReportV1 *out_report) {
	return Registry::get_singleton().production_storage_retire(request, resource_slot, origin, out_retire, out_report);
}
static_assert(std::is_same_v<decltype(&device_session_production_storage_retire_v1), GDExtensionInterfaceDeviceSessionProductionStorageRetireV1>);
GDExtensionDeviceSessionResultV1 device_session_production_storage_observe_v1(GDExtensionProductionRequestRefV1 request, GDExtensionStorageRetireRefV1 retire, const GDExtensionProductionServiceBudgetV1 *budget, GDExtensionStorageRetireReportV1 *out_report) {
	return Registry::get_singleton().production_storage_observe(request, retire, budget, out_report);
}
static_assert(std::is_same_v<decltype(&device_session_production_storage_observe_v1), GDExtensionInterfaceDeviceSessionProductionStorageObserveV1>);
GDExtensionDeviceSessionResultV1 device_session_production_storage_release_v1(GDExtensionProductionRequestRefV1 request, GDExtensionStorageRetireRefV1 retire) {
	return Registry::get_singleton().production_storage_release(request, retire);
}
static_assert(std::is_same_v<decltype(&device_session_production_storage_release_v1), GDExtensionInterfaceDeviceSessionProductionStorageReleaseV1>);
GDExtensionDeviceSessionResultV1 device_session_production_import_unit_v1(GDExtensionProductionRequestRefV1 request, uint32_t resource_slot, const GDExtensionNativeUnitBackingV1 *backing) {
	return Registry::get_singleton().production_import_unit(request, resource_slot, backing);
}
static_assert(std::is_same_v<decltype(&device_session_production_import_unit_v1), GDExtensionInterfaceDeviceSessionProductionImportUnitV1>);
GDExtensionDeviceSessionResultV1 device_session_production_import_storage_v1(GDExtensionProductionRequestRefV1 request, uint32_t resource_slot, const GDExtensionStorageBackingV1 *backing) {
	return Registry::get_singleton().production_import_storage(request, resource_slot, backing);
}
static_assert(std::is_same_v<decltype(&device_session_production_import_storage_v1), GDExtensionInterfaceDeviceSessionProductionImportStorageV1>);
GDExtensionDeviceSessionResultV1 device_session_production_import_set_v1(GDExtensionProductionRequestRefV1 request, uint32_t resource_slot, const GDExtensionQualificationResourceBackingV1 *backing, uint32_t unit_slot, uint32_t shader_set, const GDExtensionProductionSetBindingV1 *bindings, uint32_t binding_count) {
	return Registry::get_singleton().production_import_set(request, resource_slot, backing, unit_slot, shader_set, bindings, binding_count);
}
static_assert(std::is_same_v<decltype(&device_session_production_import_set_v1), GDExtensionInterfaceDeviceSessionProductionImportSetV1>);
GDExtensionDeviceSessionResultV1 device_session_production_prepare_dispatch_v1(GDExtensionProductionRequestRefV1 request, const GDExtensionProductionDispatchV1 *dispatch, const void *push, uint32_t push_bytes) {
	return Registry::get_singleton().production_prepare_dispatch(request, dispatch, push, push_bytes);
}
static_assert(std::is_same_v<decltype(&device_session_production_prepare_dispatch_v1), GDExtensionInterfaceDeviceSessionProductionPrepareDispatchV1>);
GDExtensionDeviceSessionResultV1 device_session_production_prepare_copy_v1(GDExtensionProductionRequestRefV1 request, const GDExtensionProductionCopyV1 *copy) {
	return Registry::get_singleton().production_prepare_copy(request, copy);
}
static_assert(std::is_same_v<decltype(&device_session_production_prepare_copy_v1), GDExtensionInterfaceDeviceSessionProductionPrepareCopyV1>);
GDExtensionDeviceSessionResultV1 device_session_production_prepare_upload_v1(GDExtensionProductionRequestRefV1 request, const GDExtensionProductionUploadV1 *upload, const void *payload, uint64_t payload_bytes) {
	return Registry::get_singleton().production_prepare_upload(request, upload, payload, payload_bytes);
}
static_assert(std::is_same_v<decltype(&device_session_production_prepare_upload_v1), GDExtensionInterfaceDeviceSessionProductionPrepareUploadV1>);
GDExtensionDeviceSessionResultV1 device_session_production_prepare_material_qualification_v1(GDExtensionProductionRequestRefV1 request, const GDExtensionMaterialQualificationPrepareV1 *prepare, const uint8_t *payload, uint32_t payload_bytes) {
	return Registry::get_singleton().production_prepare_material_qualification(request, prepare, payload, payload_bytes);
}
static_assert(std::is_same_v<decltype(&device_session_production_prepare_material_qualification_v1), GDExtensionInterfaceDeviceSessionProductionPrepareMaterialQualificationV1>);
GDExtensionDeviceSessionResultV1 device_session_production_read_material_selection_v1(GDExtensionProductionRequestRefV1 request, uint64_t action_ordinal, GDExtensionMaterialQualificationSelectionFactsV1 *out) {
	return Registry::get_singleton().production_read_material_selection(request, action_ordinal, out);
}
static_assert(std::is_same_v<decltype(&device_session_production_read_material_selection_v1), GDExtensionInterfaceDeviceSessionProductionReadMaterialSelectionV1>);
GDExtensionDeviceSessionResultV1 device_session_production_prepare_material_recipe_v1(GDExtensionProductionRequestRefV1 request, uint64_t action_ordinal, GDExtensionMaterialQualificationFixedOracleV1 *out) {
	return Registry::get_singleton().production_prepare_material_recipe(request, action_ordinal, out);
}
static_assert(std::is_same_v<decltype(&device_session_production_prepare_material_recipe_v1), GDExtensionInterfaceDeviceSessionProductionPrepareMaterialRecipeV1>);
GDExtensionDeviceSessionResultV1 device_session_production_record_material_qualification_v1(GDExtensionProductionPhysicalContextRefV1 context, GDExtensionProductionRequestRefV1 request, uint64_t action_ordinal) {
	return Registry::get_singleton().production_record_material_qualification(context, request, action_ordinal);
}
static_assert(std::is_same_v<decltype(&device_session_production_record_material_qualification_v1), GDExtensionInterfaceDeviceSessionProductionRecordMaterialQualificationV1>);
GDExtensionDeviceSessionResultV1 device_session_production_read_material_qualification_v1(GDExtensionProductionRequestRefV1 request, uint64_t action_ordinal, GDExtensionMaterialQualificationResultMetadataV1 *out_metadata, uint32_t metadata_bytes, uint32_t *out_raw_words, uint32_t raw_word_capacity) {
	return Registry::get_singleton().production_read_material_qualification(request, action_ordinal, out_metadata, metadata_bytes, out_raw_words, raw_word_capacity);
}
static_assert(std::is_same_v<decltype(&device_session_production_read_material_qualification_v1), GDExtensionInterfaceDeviceSessionProductionReadMaterialQualificationV1>);
GDExtensionDeviceSessionResultV1 device_session_production_prepare_readback_v1(GDExtensionProductionRequestRefV1 request, uint64_t canonical_suboperation, uint32_t readback_slot) {
	return Registry::get_singleton().production_prepare_readback(request, canonical_suboperation, readback_slot);
}
static_assert(std::is_same_v<decltype(&device_session_production_prepare_readback_v1), GDExtensionInterfaceDeviceSessionProductionPrepareReadbackV1>);
GDExtensionDeviceSessionResultV1 device_session_production_observe_v1(GDExtensionProductionRequestRefV1 request, const GDExtensionProductionServiceBudgetV1 *budget, GDExtensionProductionReportV1 *out_report) {
	return Registry::get_singleton().production_observe(request, budget, out_report);
}
static_assert(std::is_same_v<decltype(&device_session_production_observe_v1), GDExtensionInterfaceDeviceSessionProductionObserveV1>);
GDExtensionDeviceSessionResultV1 device_session_production_facts_v1(GDExtensionProductionRequestRefV1 request, uint64_t revision, uint32_t first, GDExtensionProductionFactV1 *out_facts, uint32_t fact_capacity, uint32_t *out_written) {
	return Registry::get_singleton().production_facts(request, revision, first, out_facts, fact_capacity, out_written);
}
static_assert(std::is_same_v<decltype(&device_session_production_facts_v1), GDExtensionInterfaceDeviceSessionProductionFactsV1>);
GDExtensionDeviceSessionResultV1 device_session_production_copy_v1(GDExtensionProductionRequestRefV1 request, uint64_t revision, uint32_t readback_slot, void *destination, uint64_t destination_capacity, uint64_t *out_written) {
	return Registry::get_singleton().production_copy(request, revision, readback_slot, destination, destination_capacity, out_written);
}
static_assert(std::is_same_v<decltype(&device_session_production_copy_v1), GDExtensionInterfaceDeviceSessionProductionCopyV1>);
GDExtensionDeviceSessionResultV1 device_session_production_cancel_v1(GDExtensionProductionRequestRefV1 request) {
	return Registry::get_singleton().production_cancel(request);
}
static_assert(std::is_same_v<decltype(&device_session_production_cancel_v1), GDExtensionInterfaceDeviceSessionProductionCancelV1>);
GDExtensionDeviceSessionResultV1 device_session_production_release_v1(GDExtensionProductionRequestRefV1 request, const GDExtensionProductionServiceBudgetV1 *input, GDExtensionProductionServiceBudgetV1 *out_remaining, GDExtensionProductionReportV1 *out_report) {
	return Registry::get_singleton().production_release(request, input, out_remaining, out_report);
}
static_assert(std::is_same_v<decltype(&device_session_production_release_v1), GDExtensionInterfaceDeviceSessionProductionReleaseV1>);
GDExtensionDeviceSessionResultV1 device_session_production_close_v1(GDExtensionProductionAttachmentRefV1 attachment) {
	return Registry::get_singleton().production_close(attachment);
}
static_assert(std::is_same_v<decltype(&device_session_production_close_v1), GDExtensionInterfaceDeviceSessionProductionCloseV1>);
GDExtensionDeviceSessionResultV1 device_session_production_installation_observe_v1(GDExtensionProductionAttachmentRefV1 attachment, const GDExtensionProductionServiceBudgetV1 *budget, GDExtensionProductionInstallationReportV1 *out_report) {
	return Registry::get_singleton().production_installation_observe(attachment, budget, out_report);
}
static_assert(std::is_same_v<decltype(&device_session_production_installation_observe_v1), GDExtensionInterfaceDeviceSessionProductionInstallationObserveV1>);
GDExtensionDeviceSessionResultV1 device_session_production_request_requirements_v1(GDExtensionProductionAttachmentRefV1 ref, const GDExtensionProductionActionV2 *actions, uint32_t action_count, const GDExtensionProductionResourceV1 *resources, uint32_t resource_count, const GDExtensionProductionUseV1 *uses, uint32_t use_count, const GDExtensionProductionUploadV2 *uploads, uint32_t upload_count, const GDExtensionProductionReadbackSourceV1 *readbacks, uint32_t readback_count, uint32_t binding_count, uint64_t payload_bytes, GDExtensionProductionMetadataQuoteV1 *out) {
	return Registry::get_singleton().production_request_requirements(ref, actions, action_count, resources, resource_count, uses, use_count, uploads, upload_count, readbacks, readback_count, binding_count, payload_bytes, out);
}
static_assert(std::is_same_v<decltype(&device_session_production_request_requirements_v1), GDExtensionInterfaceDeviceSessionProductionRequestRequirementsV1>);
GDExtensionDeviceSessionResultV1 device_session_production_reserve_v2(GDExtensionProductionAttachmentRefV1 attachment, const GDExtensionProductionOperationV1 *operation, const GDExtensionProductionCapacityV1 *capacity, const GDExtensionProductionActionV2 *actions, uint32_t action_count, const GDExtensionProductionResourceV1 *resources, uint32_t resource_count, const GDExtensionProductionUseV1 *uses, uint32_t use_count, const GDExtensionProductionReadbackV2 *readbacks, uint32_t readback_count, GDExtensionProductionRequestRefV1 *out_request) {
	return Registry::get_singleton().production_reserve_v2(attachment, operation, capacity, actions, action_count, resources, resource_count, uses, use_count, readbacks, readback_count, out_request);
}
static_assert(std::is_same_v<decltype(&device_session_production_reserve_v2), GDExtensionInterfaceDeviceSessionProductionReserveV2>);
GDExtensionDeviceSessionResultV1 device_session_production_reserve_readback_sources_v1(GDExtensionProductionAttachmentRefV1 attachment, const GDExtensionProductionOperationV1 *operation, const GDExtensionProductionCapacityV1 *capacity, const GDExtensionProductionActionV2 *actions, uint32_t action_count, const GDExtensionProductionResourceV1 *resources, uint32_t resource_count, const GDExtensionProductionUseV1 *uses, uint32_t use_count, const GDExtensionProductionReadbackSourceV1 *readbacks, uint32_t readback_count, GDExtensionProductionRequestRefV1 *out_request) {
	return Registry::get_singleton().production_reserve_readback_sources_v1(attachment, operation, capacity, actions, action_count, resources, resource_count, uses, use_count, readbacks, readback_count, out_request);
}
static_assert(std::is_same_v<decltype(&device_session_production_reserve_readback_sources_v1), GDExtensionInterfaceDeviceSessionProductionReserveReadbackSourcesV1>);
GDExtensionDeviceSessionResultV1 device_session_production_capture_camera_v1(GDExtensionProductionRequestRefV1 request, uint64_t action_ordinal, uint64_t viewport_rid) {
	return Registry::get_singleton().production_capture_camera(request, action_ordinal, viewport_rid);
}
static_assert(std::is_same_v<decltype(&device_session_production_capture_camera_v1), GDExtensionInterfaceDeviceSessionProductionCaptureCameraV1>);
GDExtensionDeviceSessionResultV1 device_session_production_read_camera_v1(GDExtensionProductionRequestRefV1 request, uint64_t action_ordinal, GDExtensionProductionCameraSampleV1 *out_sample) {
	return Registry::get_singleton().production_read_camera(request, action_ordinal, out_sample);
}
static_assert(std::is_same_v<decltype(&device_session_production_read_camera_v1), GDExtensionInterfaceDeviceSessionProductionReadCameraV1>);
GDExtensionDeviceSessionResultV1 device_session_production_prepare_output_v1(GDExtensionProductionRequestRefV1 request, const GDExtensionProductionOutputPrepareV1 *prepare) {
	return Registry::get_singleton().production_prepare_output(request, prepare);
}
static_assert(std::is_same_v<decltype(&device_session_production_prepare_output_v1), GDExtensionInterfaceDeviceSessionProductionPrepareOutputV1>);
GDExtensionDeviceSessionResultV1 device_session_production_prepare_dispatch_v2(GDExtensionProductionRequestRefV1 request, const GDExtensionProductionDispatchV2 *dispatch, const void *push, uint32_t push_bytes) {
	return Registry::get_singleton().production_prepare_dispatch_v2(request, dispatch, push, push_bytes);
}
static_assert(std::is_same_v<decltype(&device_session_production_prepare_dispatch_v2), GDExtensionInterfaceDeviceSessionProductionPrepareDispatchV2>);
GDExtensionDeviceSessionResultV1 device_session_production_prepare_copy_v2(GDExtensionProductionRequestRefV1 request, const GDExtensionProductionCopyV2 *copy) {
	return Registry::get_singleton().production_prepare_copy_v2(request, copy);
}
static_assert(std::is_same_v<decltype(&device_session_production_prepare_copy_v2), GDExtensionInterfaceDeviceSessionProductionPrepareCopyV2>);
GDExtensionDeviceSessionResultV1 device_session_production_prepare_upload_v2(GDExtensionProductionRequestRefV1 request, const GDExtensionProductionUploadV2 *upload, const void *payload, uint64_t payload_bytes) {
	return Registry::get_singleton().production_prepare_upload_v2(request, upload, payload, payload_bytes);
}
static_assert(std::is_same_v<decltype(&device_session_production_prepare_upload_v2), GDExtensionInterfaceDeviceSessionProductionPrepareUploadV2>);
GDExtensionDeviceSessionResultV1 device_session_production_prepare_readback_v2(GDExtensionProductionRequestRefV1 request, uint64_t action_ordinal, uint32_t readback_slot) {
	return Registry::get_singleton().production_prepare_readback_v2(request, action_ordinal, readback_slot);
}
static_assert(std::is_same_v<decltype(&device_session_production_prepare_readback_v2), GDExtensionInterfaceDeviceSessionProductionPrepareReadbackV2>);
GDExtensionDeviceSessionResultV1 device_session_production_read_revision_v1(GDExtensionProductionPhysicalContextRefV1 context, GDExtensionProductionRequestRefV1 request, uint64_t *out_revision) {
	return Registry::get_singleton().production_read_revision(context, request, out_revision);
}
static_assert(std::is_same_v<decltype(&device_session_production_read_revision_v1), GDExtensionInterfaceDeviceSessionProductionReadRevisionV1>);
GDExtensionDeviceSessionResultV1 device_session_production_append_v2(GDExtensionProductionPhysicalContextRefV1 physical_context, GDExtensionProductionRequestRefV1 request, uint64_t action_ordinal, uint64_t revision, GDExtensionProductionAppendV2 *out_append) {
	return Registry::get_singleton().production_append_v2(physical_context, request, action_ordinal, revision, out_append);
}
static_assert(std::is_same_v<decltype(&device_session_production_append_v2), GDExtensionInterfaceDeviceSessionProductionAppendV2>);
void device_session_production_begin_simulation_timestamp_v1(GDExtensionProductionPhysicalContextRefV1 context, GDExtensionProductionRequestRefV1 request, uint32_t profile_id) {
	Registry::get_singleton().production_begin_simulation_timestamp(context, request, profile_id);
}
static_assert(std::is_same_v<decltype(&device_session_production_begin_simulation_timestamp_v1), GDExtensionInterfaceDeviceSessionProductionBeginSimulationTimestampV1>);
GDExtensionDeviceSessionResultV1 device_session_production_close_segment_v2(GDExtensionProductionPhysicalContextRefV1 physical_context, GDExtensionProductionRequestRefV1 request, GDExtensionProductionSegmentV2 *out_segment) {
	return Registry::get_singleton().production_close_segment_v2(physical_context, request, out_segment);
}
static_assert(std::is_same_v<decltype(&device_session_production_close_segment_v2), GDExtensionInterfaceDeviceSessionProductionCloseSegmentV2>);
GDExtensionDeviceSessionResultV1 device_session_production_record_consume_v2(GDExtensionProductionRequestRefV1 request, uint64_t control_serial, GDExtensionProductionRecordReportV2 *out_report) {
	return Registry::get_singleton().production_record_consume_v2(request, control_serial, out_report);
}
static_assert(std::is_same_v<decltype(&device_session_production_record_consume_v2), GDExtensionInterfaceDeviceSessionProductionRecordConsumeV2>);
GDExtensionDeviceSessionResultV1 device_session_production_observe_v3(GDExtensionProductionRequestRefV1 request, const GDExtensionProductionServiceBudgetV1 *budget, GDExtensionProductionObserveResultV3 *out_result) {
	return Registry::get_singleton().production_observe_v3(request, budget, out_result);
}
static_assert(std::is_same_v<decltype(&device_session_production_observe_v3), GDExtensionInterfaceDeviceSessionProductionObserveV3>);
GDExtensionDeviceSessionResultV1 device_session_production_output_return_consume_v1(GDExtensionProductionRequestRefV1 request, const GDExtensionProductionOutputGenerationRefV1 *expected, GDExtensionProductionOutputGenerationResultV1 *out_result) {
	return Registry::get_singleton().production_output_return_consume(request, expected, out_result);
}
static_assert(std::is_same_v<decltype(&device_session_production_output_return_consume_v1), GDExtensionInterfaceDeviceSessionProductionOutputReturnConsumeV1>);
GDExtensionDeviceSessionResultV1 device_session_production_observe_v2(GDExtensionProductionRequestRefV1 request, const GDExtensionProductionServiceBudgetV1 *budget, GDExtensionProductionReportV2 *out_report) {
	return Registry::get_singleton().production_observe_v2(request, budget, out_report);
}
static_assert(std::is_same_v<decltype(&device_session_production_observe_v2), GDExtensionInterfaceDeviceSessionProductionObserveV2>);
GDExtensionDeviceSessionResultV1 device_session_production_facts_v2(GDExtensionProductionRequestRefV1 request, uint64_t revision, uint32_t first, GDExtensionProductionFactV2 *out_facts, uint32_t fact_capacity, uint32_t *out_written) {
	return Registry::get_singleton().production_facts_v2(request, revision, first, out_facts, fact_capacity, out_written);
}
static_assert(std::is_same_v<decltype(&device_session_production_facts_v2), GDExtensionInterfaceDeviceSessionProductionFactsV2>);
GDExtensionDeviceSessionResultV1 device_session_production_release_v2(GDExtensionProductionRequestRefV1 request, const GDExtensionProductionServiceBudgetV1 *input, GDExtensionProductionServiceBudgetV1 *out_remaining, GDExtensionProductionReportV2 *out_report) {
	return Registry::get_singleton().production_release_v2(request, input, out_remaining, out_report);
}
static_assert(std::is_same_v<decltype(&device_session_production_release_v2), GDExtensionInterfaceDeviceSessionProductionReleaseV2>);
} // namespace

// Installed by the original device-session aggregator after fixed B source review.
// This publishes checked physical mechanics, not Runtime logical authority.
GDExtensionDeviceSessionResultV1 device_session_production_prepare_host_view_v1(GDExtensionProductionRequestRefV1 request, uint64_t ordinal, const GDExtensionProductionHostViewInputV1 *value) {
	return Registry::get_singleton().production_prepare_host_view(request, ordinal, value);
}
static_assert(std::is_same_v<decltype(&device_session_production_prepare_host_view_v1), GDExtensionInterfaceDeviceSessionProductionPrepareHostViewV1>);

GDExtensionDeviceSessionResultV1 device_session_production_read_host_view_v1(GDExtensionProductionRequestRefV1 request, uint64_t ordinal, GDExtensionProductionHostViewAssociationV1 *value) {
	return Registry::get_singleton().production_read_host_view(request, ordinal, value);
}
static_assert(std::is_same_v<decltype(&device_session_production_read_host_view_v1), GDExtensionInterfaceDeviceSessionProductionReadHostViewV1>);

GDExtensionDeviceSessionResultV1 device_session_production_prepare_output_scene_v1(GDExtensionProductionRequestRefV1 request, uint64_t ordinal, const GDExtensionProductionOutputSceneInputV1 *input) {
	return Registry::get_singleton().production_prepare_output_scene(request, ordinal, input);
}
static_assert(std::is_same_v<decltype(&device_session_production_prepare_output_scene_v1), GDExtensionInterfaceDeviceSessionProductionPrepareOutputSceneV1>);

GDExtensionDeviceSessionResultV1 device_session_production_prepare_host_transform_v1(GDExtensionProductionRequestRefV1 request, uint64_t ordinal, const GDExtensionProductionHostTransformInputV1 *input) {
	return Registry::get_singleton().production_prepare_host_transform(request, ordinal, input);
}
static_assert(std::is_same_v<decltype(&device_session_production_prepare_host_transform_v1), GDExtensionInterfaceDeviceSessionProductionPrepareHostTransformV1>);
GDExtensionDeviceSessionResultV1 device_session_production_read_host_transform_v1(GDExtensionProductionRequestRefV1 request, uint64_t ordinal, GDExtensionProductionHostTransformV1 *out) {
	return Registry::get_singleton().production_read_host_transform(request, ordinal, out);
}
static_assert(std::is_same_v<decltype(&device_session_production_read_host_transform_v1), GDExtensionInterfaceDeviceSessionProductionReadHostTransformV1>);
GDExtensionDeviceSessionResultV1 device_session_production_prepare_output_plan_v1(GDExtensionProductionRequestRefV1 request, const GDExtensionProductionOutputPlanV1 *plan) {
	return Registry::get_singleton().production_prepare_output_plan(request, plan);
}
static_assert(std::is_same_v<decltype(&device_session_production_prepare_output_plan_v1), GDExtensionInterfaceDeviceSessionProductionPrepareOutputPlanV1>);
void device_session_production_finalize_output_v1(GDExtensionProductionPhysicalContextRefV1 context, GDExtensionProductionRequestRefV1 request, uint64_t ordinal, GDExtensionProductionOutputFinalizeResultV1 *out) {
	Registry::get_singleton().production_finalize_output(context, request, ordinal, out);
}
static_assert(std::is_same_v<decltype(&device_session_production_finalize_output_v1), GDExtensionInterfaceDeviceSessionProductionFinalizeOutputV1>);

GDExtensionDeviceSessionResultV1 device_session_production_request_requirements_v2(GDExtensionProductionAttachmentRefV1 ref, const GDExtensionProductionActionV2 *actions, uint32_t action_count, const GDExtensionProductionResourceV1 *resources, uint32_t resource_count, const GDExtensionProductionUseV1 *uses, uint32_t use_count, const GDExtensionProductionUploadV2 *uploads, uint32_t upload_count, const GDExtensionProductionReadbackSourceV1 *readbacks, uint32_t readback_count, uint32_t binding_count, uint64_t payload_bytes, const GDExtensionProductionOutputDemandInputV1 *outputs, uint32_t output_count, GDExtensionProductionOutputGuardDemandV1 *demands, uint32_t demand_capacity, GDExtensionProductionMetadataQuoteV1 *out) {
	return Registry::get_singleton().production_request_requirements_v2(ref, actions, action_count, resources, resource_count, uses, use_count, uploads, upload_count, readbacks, readback_count, binding_count, payload_bytes, outputs, output_count, demands, demand_capacity, out);
}
static_assert(std::is_same_v<decltype(&device_session_production_request_requirements_v2), GDExtensionInterfaceDeviceSessionProductionRequestRequirementsV2>);

GDExtensionDeviceSessionResultV1 device_session_output_consumed_prepare_v2(GDExtensionProductionRequestRefV1 request, const GDExtensionOutputConsumedSelectorV2 *selector) {
	return Registry::get_singleton().output_consumed_prepare_v2(request, selector);
}
GDExtensionDeviceSessionResultV1 device_session_output_consumed_borrow_v2(GDExtensionProductionRequestRefV1 request, const GDExtensionOutputConsumedSelectorV2 *selector, const GDExtensionProductionServiceBudgetV1 *budget, GDExtensionOutputConsumedBorrowResultV2 *out) {
	return Registry::get_singleton().output_consumed_borrow_v2(request, selector, budget, out);
}
GDExtensionDeviceSessionResultV1 device_session_output_consumed_read_v2(GDExtensionProductionRequestRefV1 request, const GDExtensionOutputConsumedProofRefV2 *expected, GDExtensionOutputConsumedProofV2 *out) {
	return Registry::get_singleton().output_consumed_read_v2(request, expected, out);
}
GDExtensionDeviceSessionResultV1 device_session_output_consumed_return_v2(GDExtensionProductionRequestRefV1 request, const GDExtensionOutputConsumedProofRefV2 *expected, const GDExtensionProductionServiceBudgetV1 *budget, GDExtensionProductionReportV2 *out) {
	return Registry::get_singleton().output_consumed_return_v2(request, expected, budget, out);
}

GDExtensionDeviceSessionResultV1 device_session_production_prepare_output_v2(GDExtensionProductionRequestRefV1 request, const GDExtensionProductionOutputPrepareV2 *prepare, const GDExtensionProductionServiceBudgetV1 *budget) {
	return Registry::get_singleton().production_prepare_output_v2(request, prepare, budget);
}
static_assert(std::is_same_v<decltype(&device_session_production_prepare_output_v2), GDExtensionInterfaceDeviceSessionProductionPrepareOutputV2>);
GDExtensionDeviceSessionResultV1 device_session_production_prepare_output_v3(GDExtensionProductionRequestRefV1 request, const GDExtensionProductionOutputPrepareV3 *prepare) {
	return Registry::get_singleton().production_prepare_output_v3(request, prepare);
}
static_assert(std::is_same_v<decltype(&device_session_production_prepare_output_v3), GDExtensionInterfaceDeviceSessionProductionPrepareOutputV3>);
GDExtensionDeviceSessionResultV1 device_session_production_prepare_output_plan_v2(GDExtensionProductionRequestRefV1 request, const GDExtensionProductionOutputPlanV2 *plan, const GDExtensionProductionServiceBudgetV1 *budget) {
	return Registry::get_singleton().production_prepare_output_plan_v2(request, plan, budget);
}
static_assert(std::is_same_v<decltype(&device_session_production_prepare_output_plan_v2), GDExtensionInterfaceDeviceSessionProductionPrepareOutputPlanV2>);

GDExtensionDeviceSessionResultV1 device_session_production_stage_output_plan_with_predecessor_v2(GDExtensionProductionRequestRefV1 request, const GDExtensionProductionOutputPlanV2 *input, const GDExtensionProductionServiceBudgetV1 *stage, const GDExtensionProductionServiceBudgetV1 *turn) {
	return Registry::get_singleton().production_stage_output_plan_with_predecessor_v2(request, input, stage, turn);
}
static_assert(std::is_same_v<decltype(&device_session_production_stage_output_plan_with_predecessor_v2), GDExtensionInterfaceDeviceSessionProductionStageOutputPlanWithPredecessorV2>);
GDExtensionDeviceSessionResultV1 device_session_production_stage_output_plan_with_history_guard_v2(GDExtensionProductionRequestRefV1 request, const GDExtensionProductionOutputPlanV2 *input, uint32_t guard, const GDExtensionProductionServiceBudgetV1 *stage, const GDExtensionProductionServiceBudgetV1 *turn) {
	return Registry::get_singleton().production_stage_output_plan_with_history_guard_v2(request, input, guard, stage, turn);
}
static_assert(std::is_same_v<decltype(&device_session_production_stage_output_plan_with_history_guard_v2), GDExtensionInterfaceDeviceSessionProductionStageOutputPlanWithHistoryGuardV2>);

GDExtensionDeviceSessionResultV1 device_session_production_prepare_native_batch_v2(GDExtensionProductionRequestRefV1 request) {
	return Registry::get_singleton().production_prepare_native_batch_v2(request);
}
static_assert(std::is_same_v<decltype(&device_session_production_prepare_native_batch_v2), GDExtensionInterfaceDeviceSessionProductionPrepareNativeBatchV2>);
GDExtensionDeviceSessionResultV1 device_session_production_native_batch_read_v2(GDExtensionProductionRequestRefV1 request, uint64_t control, uint64_t cursor, GDExtensionProductionNativeBatchItemV1 *out) {
	return Registry::get_singleton().production_native_batch_read_v2(request, control, cursor, out);
}
static_assert(std::is_same_v<decltype(&device_session_production_native_batch_read_v2), GDExtensionInterfaceDeviceSessionProductionNativeBatchReadV2>);

GDExtensionDeviceSessionResultV1 device_session_production_read_staged_output_input_v2(GDExtensionProductionRequestRefV1 request, uint64_t ordinal, GDExtensionProductionOutputPrepareV1 *out) {
	return Registry::get_singleton().production_read_staged_output_input_v2(request, ordinal, out);
}
static_assert(std::is_same_v<decltype(&device_session_production_read_staged_output_input_v2), GDExtensionInterfaceDeviceSessionProductionReadStagedOutputInputV2>);

GDExtensionDeviceSessionResultV1 device_session_production_record_consume_v3(GDExtensionProductionRequestRefV1 request, uint64_t serial, GDExtensionProductionRecordReportV3 *out) {
	return Registry::get_singleton().production_record_consume_v3(request, serial, out);
}
static_assert(std::is_same_v<decltype(&device_session_production_record_consume_v3), GDExtensionInterfaceDeviceSessionProductionRecordConsumeV3>);

GDExtensionDeviceSessionResultV1 device_session_production_stage_camera_payload_v2(GDExtensionProductionRequestRefV1 request, const GDExtensionProductionCameraPayloadV1 *input) {
	return Registry::get_singleton().production_stage_camera_payload_v2(request, input);
}
static_assert(std::is_same_v<decltype(&device_session_production_stage_camera_payload_v2), GDExtensionInterfaceDeviceSessionProductionStageCameraPayloadV2>);

GDExtensionDeviceSessionResultV1 device_session_production_stage_output_plan_v2(GDExtensionProductionRequestRefV1 request, const GDExtensionProductionOutputPlanV1 *plan, const GDExtensionProductionServiceBudgetV1 *budget) {
	return Registry::get_singleton().production_stage_output_plan_v2(request, plan, budget);
}
static_assert(std::is_same_v<decltype(&device_session_production_stage_output_plan_v2), GDExtensionInterfaceDeviceSessionProductionStageOutputPlanV2>);

GDExtensionDeviceSessionResultV1 device_session_production_prepare_native_record_v2(GDExtensionProductionRequestRefV1 request) {
	return Registry::get_singleton().production_prepare_native_record_v2(request);
}
GDExtensionDeviceSessionResultV1 device_session_production_prepared_result_read_v2(GDExtensionProductionRequestRefV1 request, const GDExtensionProductionPreparedResultRefV2 *expected, GDExtensionProductionPreparedActionResultV2 *out) {
	return Registry::get_singleton().production_prepared_result_read_v2(request, expected, out);
}

GDExtensionDeviceSessionResultV1 device_session_production_stage_output_history_fallback_v2(GDExtensionProductionRequestRefV1 request, const GDExtensionProductionOutputPlanV1 *plan, const GDExtensionProductionActionV2 *actions, uint32_t count) {
	return Registry::get_singleton().production_stage_output_history_fallback_v2(request, plan, actions, count);
}
GDExtensionDeviceSessionResultV1 device_session_production_prepare_history_fallback_dispatch_v2(GDExtensionProductionRequestRefV1 request, const GDExtensionProductionDispatchV2 *input, const void *data, uint32_t bytes) {
	return Registry::get_singleton().production_prepare_dispatch_v2(request, input, data, bytes, 2, true);
}
GDExtensionDeviceSessionResultV1 device_session_production_prepare_history_fallback_upload_v2(GDExtensionProductionRequestRefV1 request, const GDExtensionProductionUploadV2 *input, const void *data, uint64_t bytes) {
	return Registry::get_singleton().production_prepare_upload_v2(request, input, data, bytes, 2, true);
}
static_assert(std::is_same_v<decltype(&device_session_production_stage_output_history_fallback_v2), GDExtensionInterfaceDeviceSessionProductionStageOutputHistoryFallbackV2>);
static_assert(std::is_same_v<decltype(&device_session_production_prepare_history_fallback_dispatch_v2), GDExtensionInterfaceDeviceSessionProductionPrepareHistoryFallbackDispatchV2>);
static_assert(std::is_same_v<decltype(&device_session_production_prepare_history_fallback_upload_v2), GDExtensionInterfaceDeviceSessionProductionPrepareHistoryFallbackUploadV2>);

GDExtensionDeviceSessionResultV1 device_session_production_stage_output_history_static_v2(GDExtensionProductionRequestRefV1 request, uint64_t ordinal, const GDExtensionProductionOutputHistoryStaticV2 *input, GDExtensionProductionOutputHistoryStateV2 *out) {
	return Registry::get_singleton().production_stage_output_history_static_v2(request, ordinal, input, out);
}
static_assert(std::is_same_v<decltype(&device_session_production_stage_output_history_static_v2), GDExtensionInterfaceDeviceSessionProductionStageOutputHistoryStaticV2>);

GDExtensionDeviceSessionResultV1 ange_production_prepare_batch_v1(
		const AngeProductionPrepareBatchInputV1 *p_input,
		AngeProductionPrepareBatchResultV1 *r_result) {
	return Registry::get_singleton().production_prepare_batch_v1(p_input, r_result);
}

GDExtensionDeviceSessionResultV1 ange_production_append_phase_separated_v1(
		GDExtensionProductionPhysicalContextRefV1 p_context,
		GDExtensionProductionRequestRefV1 p_request,
		uint32_t p_max_actions,
		AngeProductionAppendBatchResultV1 *r_result) {
	return Registry::get_singleton().production_append_phase_separated_v1(p_context, p_request, p_max_actions, r_result);
}

GDExtensionDeviceSessionResultV1 ange_production_copy_readbacks_batch_v1(
		GDExtensionProductionRequestRefV1 p_request,
		uint64_t p_revision,
		const AngeProductionCopyReadbacksBatchInputV1 *p_input,
		AngeProductionCopyReadbacksBatchResultV1 *r_result) {
	return Registry::get_singleton().production_copy_readbacks_batch_v1(p_request, p_revision, p_input, r_result);
}
static_assert(std::is_same_v<decltype(&ange_production_copy_readbacks_batch_v1), AngeProductionCopyReadbacksBatchFnV1>);

int32_t ange_rendering_device_release_transition_memory_v1(uint32_t p_flags) {
#if defined(ANDROID_ENABLED) || defined(APPLE_EMBEDDED_ENABLED)
	RenderingDevice *rd = RenderingDevice::get_singleton();
	if (rd == nullptr) {
		return int32_t(ERR_UNAVAILABLE);
	}
	const bool flush_cache = (p_flags & ANGE_RD_RELEASE_TRANSITION_FLUSH_PIPELINE_CACHE) != 0;
	const bool release_ram = (p_flags & ANGE_RD_RELEASE_TRANSITION_RELEASE_PIPELINE_CACHE_RAM) != 0;
	const bool purge_heap = (p_flags & ANGE_RD_RELEASE_TRANSITION_PURGE_COMPILER_HEAP) != 0;
	const bool trim_ir = (p_flags & ANGE_RD_RELEASE_TRANSITION_TRIM_CACHED_SHADER_IR) != 0;
	return rd->release_transition_memory(flush_cache, release_ram, purge_heap, trim_ir) ? int32_t(OK) : int32_t(ERR_BUSY);
#else
	(void)p_flags;
	return int32_t(ERR_UNAVAILABLE);
#endif
}

int32_t ange_rendering_device_flush_pipeline_cache_async_v1() {
	RenderingDevice *rd = RenderingDevice::get_singleton();
	if (rd == nullptr) {
		return int32_t(ERR_UNAVAILABLE);
	}
	return int32_t(rd->flush_pipeline_cache_async());
}

void register_production_interfaces() {
	GDExtension::register_interface_function("device_session_production_stage_output_history_static_v2", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_stage_output_history_static_v2));
	GDExtension::register_interface_function("device_session_production_prepare_output_v2", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_prepare_output_v2));
	GDExtension::register_interface_function("device_session_production_prepare_output_v3", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_prepare_output_v3));
	GDExtension::register_interface_function("device_session_production_stage_output_plan_with_predecessor_v2", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_stage_output_plan_with_predecessor_v2));
	GDExtension::register_interface_function("device_session_production_stage_output_plan_with_history_guard_v2", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_stage_output_plan_with_history_guard_v2));
	GDExtension::register_interface_function("device_session_production_stage_output_history_fallback_v2", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_stage_output_history_fallback_v2));
	GDExtension::register_interface_function("device_session_production_prepare_history_fallback_dispatch_v2", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_prepare_history_fallback_dispatch_v2));
	GDExtension::register_interface_function("device_session_production_prepare_history_fallback_upload_v2", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_prepare_history_fallback_upload_v2));
	GDExtension::register_interface_function("device_session_production_prepare_native_batch_v2", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_prepare_native_batch_v2));
	GDExtension::register_interface_function("device_session_production_native_batch_read_v2", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_native_batch_read_v2));
	GDExtension::register_interface_function("device_session_production_read_staged_output_input_v2", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_read_staged_output_input_v2));
	GDExtension::register_interface_function("device_session_production_record_consume_v3", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_record_consume_v3));
	GDExtension::register_interface_function("device_session_production_stage_camera_payload_v2", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_stage_camera_payload_v2));
	GDExtension::register_interface_function("device_session_production_stage_output_plan_v2", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_stage_output_plan_v2));
	GDExtension::register_interface_function("device_session_production_prepare_output_plan_v2", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_prepare_output_plan_v2));
	static_assert(std::is_same_v<decltype(&device_session_output_consumed_prepare_v2), GDExtensionInterfaceDeviceSessionOutputConsumedPrepareV2>);
	GDExtension::register_interface_function("device_session_output_consumed_prepare_v2", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_output_consumed_prepare_v2));
	static_assert(std::is_same_v<decltype(&device_session_output_consumed_borrow_v2), GDExtensionInterfaceDeviceSessionOutputConsumedBorrowV2>);
	GDExtension::register_interface_function("device_session_output_consumed_borrow_v2", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_output_consumed_borrow_v2));
	static_assert(std::is_same_v<decltype(&device_session_output_consumed_read_v2), GDExtensionInterfaceDeviceSessionOutputConsumedReadV2>);
	GDExtension::register_interface_function("device_session_output_consumed_read_v2", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_output_consumed_read_v2));
	static_assert(std::is_same_v<decltype(&device_session_output_consumed_return_v2), GDExtensionInterfaceDeviceSessionOutputConsumedReturnV2>);
	GDExtension::register_interface_function("device_session_output_consumed_return_v2", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_output_consumed_return_v2));
	static_assert(std::is_same_v<decltype(&device_session_production_prepare_native_record_v2), GDExtensionInterfaceDeviceSessionProductionPrepareNativeRecordV2>);
	GDExtension::register_interface_function("device_session_production_prepare_native_record_v2", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_prepare_native_record_v2));
	static_assert(std::is_same_v<decltype(&device_session_production_prepared_result_read_v2), GDExtensionInterfaceDeviceSessionProductionPreparedResultReadV2>);
	GDExtension::register_interface_function("device_session_production_prepared_result_read_v2", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_prepared_result_read_v2));

	GDExtension::register_interface_function("device_session_production_prepare_host_view_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_prepare_host_view_v1));
	GDExtension::register_interface_function("device_session_production_read_host_view_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_read_host_view_v1));
	GDExtension::register_interface_function("device_session_production_prepare_output_scene_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_prepare_output_scene_v1));
	GDExtension::register_interface_function("device_session_production_prepare_host_transform_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_prepare_host_transform_v1));
	GDExtension::register_interface_function("device_session_production_read_host_transform_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_read_host_transform_v1));
	GDExtension::register_interface_function("device_session_production_prepare_output_plan_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_prepare_output_plan_v1));
	GDExtension::register_interface_function("device_session_production_finalize_output_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_finalize_output_v1));

	static_assert(std::is_same_v<decltype(&device_session_output_create_v1), GDExtensionInterfaceDeviceSessionOutputCreateV1>);
	GDExtension::register_interface_function("device_session_output_create_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_output_create_v1));
	static_assert(std::is_same_v<decltype(&device_session_output_metadata_selection_query_v2), GDExtensionInterfaceDeviceSessionOutputMetadataSelectionQueryV2>);
	GDExtension::register_interface_function("device_session_output_selection_facts_v2", (GDExtensionInterfaceFunctionPtr)&device_session_output_selection_facts_v2);
	GDExtension::register_interface_function("device_session_output_metadata_selection_query_v2", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_output_metadata_selection_query_v2));
	static_assert(std::is_same_v<decltype(&device_session_output_metadata_selection_prepare_v2), GDExtensionInterfaceDeviceSessionOutputMetadataSelectionPrepareV2>);
	GDExtension::register_interface_function("device_session_output_metadata_selection_prepare_v2", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_output_metadata_selection_prepare_v2));
	static_assert(std::is_same_v<decltype(&device_session_output_metadata_selection_read_v2), GDExtensionInterfaceDeviceSessionOutputMetadataSelectionReadV2>);
	GDExtension::register_interface_function("device_session_output_metadata_selection_read_v2", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_output_metadata_selection_read_v2));
	static_assert(std::is_same_v<decltype(&device_session_output_metadata_selection_return_v2), GDExtensionInterfaceDeviceSessionOutputMetadataSelectionReturnV2>);
	GDExtension::register_interface_function("device_session_output_metadata_selection_return_v2", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_output_metadata_selection_return_v2));
	static_assert(std::is_same_v<decltype(&device_session_output_create_v4), GDExtensionInterfaceDeviceSessionOutputCreateV4>);
	GDExtension::register_interface_function("device_session_output_create_v4", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_output_create_v4));
	static_assert(std::is_same_v<decltype(&device_session_output_scene_query_commit_v2), GDExtensionInterfaceDeviceSessionOutputSceneQueryCommitV2>);
	GDExtension::register_interface_function("device_session_output_scene_query_commit_v2", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_output_scene_query_commit_v2));
	static_assert(std::is_same_v<decltype(&device_session_output_metadata_query_v1), GDExtensionInterfaceDeviceSessionOutputMetadataQueryV1>);
	GDExtension::register_interface_function("device_session_output_metadata_query_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_output_metadata_query_v1));
	static_assert(std::is_same_v<decltype(&device_session_output_create_v3), GDExtensionInterfaceDeviceSessionOutputCreateV3>);
	GDExtension::register_interface_function("device_session_output_create_v3", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_output_create_v3));
	static_assert(std::is_same_v<decltype(&device_session_output_create_v2), GDExtensionInterfaceDeviceSessionOutputCreateV2>);
	GDExtension::register_interface_function("device_session_output_create_v2", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_output_create_v2));
	static_assert(std::is_same_v<decltype(&device_session_output_acquire_v1), GDExtensionInterfaceDeviceSessionOutputAcquireV1>);
	GDExtension::register_interface_function("device_session_output_acquire_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_output_acquire_v1));
	static_assert(std::is_same_v<decltype(&device_session_output_acquire_v2), GDExtensionInterfaceDeviceSessionOutputAcquireV2>);
	GDExtension::register_interface_function("device_session_output_acquire_v2", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_output_acquire_v2));
	static_assert(std::is_same_v<decltype(&device_session_output_poll_v1), GDExtensionInterfaceDeviceSessionOutputPollV1>);
	GDExtension::register_interface_function("device_session_output_poll_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_output_poll_v1));
	GDExtension::register_interface_function("device_session_production_capture_camera_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_capture_camera_v1));
	GDExtension::register_interface_function("device_session_camera_ready_relay_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_camera_ready_relay_v1));
	GDExtension::register_interface_function("device_session_camera_ready_bind_relay_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_camera_ready_bind_relay_v1));
	GDExtension::register_interface_function("device_session_camera_ready_bind_viewport_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_camera_ready_bind_viewport_v1));
	GDExtension::register_interface_function("device_session_camera_ready_bind_request_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_camera_ready_bind_request_v1));
	GDExtension::register_interface_function("device_session_camera_ready_close_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_camera_ready_close_v1));
	GDExtension::register_interface_function("device_session_production_retain_camera_ready_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_retain_camera_ready_v1));
	GDExtension::register_interface_function("device_session_production_read_camera_ready_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_read_camera_ready_v1));
	GDExtension::register_interface_function("device_session_production_read_camera_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_read_camera_v1));
	GDExtension::register_interface_function("device_session_production_prepare_output_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_prepare_output_v1));
	static_assert(std::is_same_v<decltype(&device_session_output_seal_v1), GDExtensionInterfaceDeviceSessionOutputSealV1>);
	GDExtension::register_interface_function("device_session_output_seal_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_output_seal_v1));
	static_assert(std::is_same_v<decltype(&device_session_output_cancel_v1), GDExtensionInterfaceDeviceSessionOutputCancelV1>);
	GDExtension::register_interface_function("device_session_output_cancel_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_output_cancel_v1));
	static_assert(std::is_same_v<decltype(&device_session_output_withdraw_v1), GDExtensionInterfaceDeviceSessionOutputWithdrawV1>);
	GDExtension::register_interface_function("device_session_output_withdraw_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_output_withdraw_v1));

	GDExtension::register_interface_function("device_session_scene_operation_query_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_scene_operation_query_v1));
	GDExtension::register_interface_function("device_session_scene_operation_bind_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_scene_operation_bind_v1));
	GDExtension::register_interface_function("scene_phase_bind_operation", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&scene_phase_bind_operation));
	GDExtension::register_interface_function("device_session_scene_phase_capability_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_scene_phase_capability_v1));
	GDExtension::register_interface_function("device_session_scene_phase_relay_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_scene_phase_relay_v1));
	GDExtension::register_interface_function("device_session_scene_phase_register_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_scene_phase_register_v1));
	GDExtension::register_interface_function("device_session_scene_phase_unregister_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_scene_phase_unregister_v1));
	GDExtension::register_interface_function("device_session_scene_depth_snapshot_arm_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_scene_depth_snapshot_arm_v1));
	GDExtension::register_interface_function("device_session_scene_depth_snapshot_borrow_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_scene_depth_snapshot_borrow_v1));
	GDExtension::register_interface_function("device_session_production_request_requirements_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_request_requirements_v1));
	GDExtension::register_interface_function("device_session_production_request_requirements_v2", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_request_requirements_v2));
	GDExtension::register_interface_function("device_session_production_reserve_v2", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_reserve_v2));
	GDExtension::register_interface_function("device_session_production_reserve_readback_sources_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_reserve_readback_sources_v1));
	GDExtension::register_interface_function("device_session_production_prepare_dispatch_v2", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_prepare_dispatch_v2));
	GDExtension::register_interface_function("device_session_production_prepare_copy_v2", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_prepare_copy_v2));
	GDExtension::register_interface_function("device_session_production_prepare_upload_v2", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_prepare_upload_v2));
	GDExtension::register_interface_function("device_session_production_prepare_readback_v2", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_prepare_readback_v2));
	GDExtension::register_interface_function("device_session_production_read_revision_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_read_revision_v1));
	GDExtension::register_interface_function("device_session_production_append_v2", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_append_v2));
	GDExtension::register_interface_function("device_session_production_begin_simulation_timestamp_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_begin_simulation_timestamp_v1));
	GDExtension::register_interface_function("device_session_production_close_segment_v2", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_close_segment_v2));
	GDExtension::register_interface_function("device_session_production_record_consume_v2", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_record_consume_v2));
	GDExtension::register_interface_function("device_session_production_observe_v3", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_observe_v3));
	GDExtension::register_interface_function("device_session_production_output_return_consume_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_output_return_consume_v1));
	GDExtension::register_interface_function("device_session_production_observe_v2", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_observe_v2));
	GDExtension::register_interface_function("device_session_production_facts_v2", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_facts_v2));
	GDExtension::register_interface_function("device_session_production_release_v2", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_release_v2));
	GDExtension::register_interface_function("device_session_production_quote_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_quote_v1));
	GDExtension::register_interface_function("device_session_production_accept_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_accept_v1));
	GDExtension::register_interface_function("device_session_production_install_record_receiver_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_install_record_receiver_v1));
	GDExtension::register_interface_function("device_session_production_reserve_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_reserve_v1));
	GDExtension::register_interface_function("device_session_production_raster_prepare_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_raster_prepare_v1));
	GDExtension::register_interface_function("device_session_production_raster_prepare_report_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_raster_prepare_report_v1));
	GDExtension::register_interface_function("device_session_production_raster_begin_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_raster_begin_v1));
	GDExtension::register_interface_function("device_session_production_raster_end_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_raster_end_v1));
	GDExtension::register_interface_function("device_session_production_raster_reserve_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_raster_reserve_v1));
	GDExtension::register_interface_function("device_session_production_control_receipt_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_control_receipt_v1));
	GDExtension::register_interface_function("device_session_production_record_history_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_record_history_v1));
	GDExtension::register_interface_function("device_session_production_record_schedule_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_record_schedule_v1));
	GDExtension::register_interface_function("device_session_production_output_cancel_schedule_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_output_cancel_schedule_v1));
	GDExtension::register_interface_function("device_session_production_record_consume_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_record_consume_v1));
	GDExtension::register_interface_function("device_session_production_append_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_append_v1));
	GDExtension::register_interface_function("device_session_production_close_segment_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_close_segment_v1));
	GDExtension::register_interface_function("device_session_production_ack_segment_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_ack_segment_v1));
	GDExtension::register_interface_function("device_session_production_open_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_open_v1));
	GDExtension::register_interface_function("device_session_production_set_create_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_set_create_v1));
	GDExtension::register_interface_function("device_session_production_storage_create_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_storage_create_v1));
	GDExtension::register_interface_function("device_session_production_storage_retire_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_storage_retire_v1));
	GDExtension::register_interface_function("device_session_production_storage_observe_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_storage_observe_v1));
	GDExtension::register_interface_function("device_session_production_storage_release_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_storage_release_v1));
	GDExtension::register_interface_function("device_session_production_import_unit_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_import_unit_v1));
	GDExtension::register_interface_function("device_session_production_import_storage_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_import_storage_v1));
	GDExtension::register_interface_function("device_session_production_import_set_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_import_set_v1));
	GDExtension::register_interface_function("device_session_production_prepare_dispatch_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_prepare_dispatch_v1));
	GDExtension::register_interface_function("device_session_production_prepare_copy_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_prepare_copy_v1));
	GDExtension::register_interface_function("device_session_production_prepare_upload_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_prepare_upload_v1));
	GDExtension::register_interface_function("device_session_production_prepare_readback_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_prepare_readback_v1));
	GDExtension::register_interface_function("device_session_production_prepare_material_qualification_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_prepare_material_qualification_v1));
	GDExtension::register_interface_function("device_session_production_read_material_selection_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_read_material_selection_v1));
	GDExtension::register_interface_function("device_session_production_prepare_material_recipe_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_prepare_material_recipe_v1));
	GDExtension::register_interface_function("device_session_production_record_material_qualification_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_record_material_qualification_v1));
	GDExtension::register_interface_function("device_session_production_read_material_qualification_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_read_material_qualification_v1));
	GDExtension::register_interface_function("device_session_production_observe_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_observe_v1));
	GDExtension::register_interface_function("device_session_production_facts_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_facts_v1));
	GDExtension::register_interface_function("device_session_production_copy_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_copy_v1));
	GDExtension::register_interface_function("device_session_production_cancel_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_cancel_v1));
	GDExtension::register_interface_function("device_session_production_release_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_release_v1));
	GDExtension::register_interface_function("device_session_production_close_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_close_v1));
	GDExtension::register_interface_function("device_session_production_installation_observe_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&device_session_production_installation_observe_v1));

	static_assert(std::is_standard_layout_v<GDExtensionFastRefreshBeginInputV1> && std::is_trivially_copyable_v<GDExtensionFastRefreshBeginInputV1>);
	static_assert(sizeof(GDExtensionFastRefreshBeginInputV1) == 136);
	static_assert(std::is_standard_layout_v<GDExtensionFastRefreshBeginInputV2> && std::is_trivially_copyable_v<GDExtensionFastRefreshBeginInputV2>);
	static_assert(sizeof(GDExtensionFastRefreshBeginInputV2) == 152);
	static_assert(alignof(GDExtensionFastRefreshBeginInputV2) == 8);
	static_assert(offsetof(GDExtensionFastRefreshBeginInputV2, abi_version) == 0);
	static_assert(offsetof(GDExtensionFastRefreshBeginInputV2, struct_size) == 4);
	static_assert(offsetof(GDExtensionFastRefreshBeginInputV2, view_selector_mode) == 8);
	static_assert(offsetof(GDExtensionFastRefreshBeginInputV2, target_view_index) == 12);
	static_assert(offsetof(GDExtensionFastRefreshBeginInputV2, particles_rid) == 16);
	static_assert(offsetof(GDExtensionFastRefreshBeginInputV2, next_present_seq) == 24);
	static_assert(offsetof(GDExtensionFastRefreshBeginInputV2, has_host_affine) == 32);
	static_assert(offsetof(GDExtensionFastRefreshBeginInputV2, flags) == 36);
	static_assert(offsetof(GDExtensionFastRefreshBeginInputV2, current_host_affine) == 40);
	static_assert(offsetof(GDExtensionFastRefreshBeginInputV2, previous_host_affine) == 88);
	static_assert(offsetof(GDExtensionFastRefreshBeginInputV2, target_view_id) == 136);
	static_assert(offsetof(GDExtensionFastRefreshBeginInputV2, target_viewport_rid) == 144);
	static_assert(std::is_standard_layout_v<GDExtensionFastRefreshTargetsV1> && std::is_trivially_copyable_v<GDExtensionFastRefreshTargetsV1>);
	static_assert(sizeof(GDExtensionFastRefreshTargetsV1) == 120);
	static_assert(std::is_standard_layout_v<GDExtensionFastRefreshEndInputV1> && std::is_trivially_copyable_v<GDExtensionFastRefreshEndInputV1>);
	static_assert(sizeof(GDExtensionFastRefreshEndInputV1) == 104);
	static_assert(std::is_standard_layout_v<GDExtensionViewportDepthPairQueryInputV1> && std::is_trivially_copyable_v<GDExtensionViewportDepthPairQueryInputV1>);
	static_assert(sizeof(GDExtensionViewportDepthPairQueryInputV1) == 32);
	static_assert(std::is_standard_layout_v<GDExtensionViewportDepthPairResultV1> && std::is_trivially_copyable_v<GDExtensionViewportDepthPairResultV1>);
	static_assert(sizeof(GDExtensionViewportDepthPairResultV1) == 56);
	static_assert(std::is_standard_layout_v<GDExtensionViewportDepthTripleQueryInputV1> && std::is_trivially_copyable_v<GDExtensionViewportDepthTripleQueryInputV1>);
	static_assert(sizeof(GDExtensionViewportDepthTripleQueryInputV1) == 16);
	static_assert(std::is_standard_layout_v<GDExtensionViewportDepthTripleResultV1> && std::is_trivially_copyable_v<GDExtensionViewportDepthTripleResultV1>);
	static_assert(sizeof(GDExtensionViewportDepthTripleResultV1) == 56);
	static_assert(std::is_standard_layout_v<AngeProductionUnitImportItemV1> && std::is_trivially_copyable_v<AngeProductionUnitImportItemV1>);
	static_assert(sizeof(AngeProductionUnitImportItemV1) == 104);
	static_assert(alignof(AngeProductionUnitImportItemV1) == 8);
	static_assert(offsetof(AngeProductionUnitImportItemV1, backing) == 8);
	static_assert(std::is_standard_layout_v<AngeProductionStorageImportItemV1> && std::is_trivially_copyable_v<AngeProductionStorageImportItemV1>);
	static_assert(sizeof(AngeProductionStorageImportItemV1) == 80);
	static_assert(alignof(AngeProductionStorageImportItemV1) == 8);
	static_assert(offsetof(AngeProductionStorageImportItemV1, backing) == 8);
	static_assert(std::is_standard_layout_v<AngeProductionSetCreateItemV1> && std::is_trivially_copyable_v<AngeProductionSetCreateItemV1>);
	static_assert(sizeof(AngeProductionSetCreateItemV1) == 24);
	static_assert(alignof(AngeProductionSetCreateItemV1) == 4);
	static_assert(std::is_standard_layout_v<AngeProductionUploadItemV1> && std::is_trivially_copyable_v<AngeProductionUploadItemV1>);
#if UINTPTR_MAX == UINT64_MAX
	static_assert(sizeof(AngeProductionUploadItemV1) == 80);
	static_assert(alignof(AngeProductionUploadItemV1) == 8);
	static_assert(offsetof(AngeProductionUploadItemV1, payload) == 64);
	static_assert(offsetof(AngeProductionUploadItemV1, payload_bytes) == 72);
#endif
	static_assert(std::is_standard_layout_v<AngeProductionDispatchItemV1> && std::is_trivially_copyable_v<AngeProductionDispatchItemV1>);
#if UINTPTR_MAX == UINT64_MAX
	static_assert(sizeof(AngeProductionDispatchItemV1) == 88);
	static_assert(alignof(AngeProductionDispatchItemV1) == 8);
	static_assert(offsetof(AngeProductionDispatchItemV1, push_data) == 72);
	static_assert(offsetof(AngeProductionDispatchItemV1, push_bytes) == 80);
#endif
	static_assert(std::is_standard_layout_v<AngeProductionReadbackItemV1> && std::is_trivially_copyable_v<AngeProductionReadbackItemV1>);
	static_assert(sizeof(AngeProductionReadbackItemV1) == 16);
	static_assert(alignof(AngeProductionReadbackItemV1) == 8);
	static_assert(std::is_standard_layout_v<AngeProductionPrepareBatchInputV1> && std::is_trivially_copyable_v<AngeProductionPrepareBatchInputV1>);
#if UINTPTR_MAX == UINT64_MAX
	static_assert(sizeof(AngeProductionPrepareBatchInputV1) == 144);
	static_assert(alignof(AngeProductionPrepareBatchInputV1) == 8);
	static_assert(offsetof(AngeProductionPrepareBatchInputV1, request) == 16);
	static_assert(offsetof(AngeProductionPrepareBatchInputV1, unit_imports) == 32);
	static_assert(offsetof(AngeProductionPrepareBatchInputV1, storage_imports) == 48);
	static_assert(offsetof(AngeProductionPrepareBatchInputV1, set_creates) == 64);
	static_assert(offsetof(AngeProductionPrepareBatchInputV1, set_bindings) == 80);
	static_assert(offsetof(AngeProductionPrepareBatchInputV1, uploads) == 96);
	static_assert(offsetof(AngeProductionPrepareBatchInputV1, dispatches) == 112);
	static_assert(offsetof(AngeProductionPrepareBatchInputV1, readbacks) == 128);
#endif
	static_assert(std::is_standard_layout_v<AngeProductionPrepareBatchResultV1> && std::is_trivially_copyable_v<AngeProductionPrepareBatchResultV1>);
	static_assert(sizeof(AngeProductionPrepareBatchResultV1) == 72);
	static_assert(alignof(AngeProductionPrepareBatchResultV1) == 8);
	static_assert(offsetof(AngeProductionPrepareBatchResultV1, status) == 16);
	static_assert(offsetof(AngeProductionPrepareBatchResultV1, units_done) == 40);
	static_assert(offsetof(AngeProductionPrepareBatchResultV1, failed_stage) == 64);
	static_assert(offsetof(AngeProductionPrepareBatchResultV1, failed_index) == 68);
	static_assert(std::is_standard_layout_v<AngeProductionAppendBatchResultV1> && std::is_trivially_copyable_v<AngeProductionAppendBatchResultV1>);
	static_assert(sizeof(AngeProductionAppendBatchResultV1) == 56);
	static_assert(alignof(AngeProductionAppendBatchResultV1) == 8);
	static_assert(offsetof(AngeProductionAppendBatchResultV1, status) == 16);
	static_assert(offsetof(AngeProductionAppendBatchResultV1, actions_appended) == 40);
	static_assert(offsetof(AngeProductionAppendBatchResultV1, encoder_switches) == 44);
	static_assert(offsetof(AngeProductionAppendBatchResultV1, hoisted_uploads) == 48);
	static_assert(offsetof(AngeProductionAppendBatchResultV1, deferred_readbacks) == 52);
	GDExtension::register_interface_function("ange_external_output_begin_fast_refresh_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&ange_external_output_begin_fast_refresh_v1));
	GDExtension::register_interface_function("ange_external_output_begin_fast_refresh_v2", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&ange_external_output_begin_fast_refresh_v2));
	GDExtension::register_interface_function("ange_external_output_end_fast_refresh_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&ange_external_output_end_fast_refresh_v1));
	GDExtension::register_interface_function("ange_external_output_release_fast_refresh_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&ange_external_output_release_fast_refresh_v1));
	GDExtension::register_interface_function("ange_external_output_begin_fast_refresh_batch_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&ange_external_output_begin_fast_refresh_batch_v1));
	GDExtension::register_interface_function("ange_external_output_begin_fast_refresh_batch_v2", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&ange_external_output_begin_fast_refresh_batch_v2));
	GDExtension::register_interface_function("ange_external_output_end_fast_refresh_batch_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&ange_external_output_end_fast_refresh_batch_v1));
	static_assert(std::is_same_v<decltype(&ange_external_output_fast_refresh_execute_batch_v1), int32_t (*)(const AngeFastRefreshExecuteBatchInputV1 *, AngeFastRefreshExecuteItemResultV1 *)>);
	GDExtension::register_interface_function("ange_external_output_fast_refresh_execute_batch_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&ange_external_output_fast_refresh_execute_batch_v1));
	GDExtension::register_interface_function("ange_external_output_query_viewport_depth_pair_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&ange_external_output_query_viewport_depth_pair_v1));
	GDExtension::register_interface_function("ange_external_output_query_viewport_depth_triple_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&ange_external_output_query_viewport_depth_triple_v1));
	GDExtension::register_interface_function("ange_external_output_warm_render_pipeline_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&ange_external_output_warm_render_pipeline_v1));
	GDExtension::register_interface_function("ange_external_output_kick_render_pipeline_shaders_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&ange_external_output_kick_render_pipeline_shaders_v1));
	GDExtension::register_interface_function("ange_external_guard_warmup_status_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&ange_external_guard_warmup_status_v1));
	GDExtension::register_interface_function("ange_external_guard_warmup_step_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&ange_external_guard_warmup_step_v1));
	GDExtension::register_interface_function("ange_poll_completed_production_frames_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&ange_poll_completed_production_frames_v1));
	GDExtension::register_interface_function("ange_flush_command_queue_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&ange_flush_command_queue_v1));
	GDExtension::register_interface_function("ange_pump_compute_frame_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&ange_pump_compute_frame_v1));
	static_assert(std::is_same_v<decltype(&ange_rendering_device_release_transition_memory_v1), int32_t (*)(uint32_t)>);
	GDExtension::register_interface_function("ange_rendering_device_release_transition_memory_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&ange_rendering_device_release_transition_memory_v1));
	static_assert(std::is_same_v<decltype(&ange_rendering_device_flush_pipeline_cache_async_v1), int32_t (*)()>);
	GDExtension::register_interface_function("ange_rendering_device_flush_pipeline_cache_async_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&ange_rendering_device_flush_pipeline_cache_async_v1));
	static_assert(std::is_same_v<decltype(&ange_invoke_frame_start_camera_v1), int32_t (*)(uint64_t, uint64_t)>);
	GDExtension::register_interface_function("ange_invoke_frame_start_camera_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&ange_invoke_frame_start_camera_v1));
	GDExtension::register_interface_function("ange_production_prepare_batch_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&ange_production_prepare_batch_v1));
	GDExtension::register_interface_function("ange_production_append_phase_separated_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&ange_production_append_phase_separated_v1));
	GDExtension::register_interface_function("ange_production_copy_readbacks_batch_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&ange_production_copy_readbacks_batch_v1));
	GDExtension::register_interface_function("ange_production_wave_compile_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&::ange_production_wave_compile_v1));
	GDExtension::register_interface_function("ange_production_wave_execute_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&::ange_production_wave_execute_v1));
	GDExtension::register_interface_function("ange_production_wave_execute_batch_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&::ange_production_wave_execute_batch_v1));
	GDExtension::register_interface_function("ange_production_wave_poll_status_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&::ange_production_wave_poll_status_v1));
	GDExtension::register_interface_function("ange_production_wave_poll_status_batch_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&::ange_production_wave_poll_status_batch_v1));
	GDExtension::register_interface_function("ange_production_wave_destroy_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&::ange_production_wave_destroy_v1));
	GDExtension::register_interface_function("ange_production_wave_run_aux_v1", reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&::ange_production_wave_run_aux_v1));
}
} // namespace GDExtensionDeviceExit
