/**************************************************************************/
/*  gdextension_external_output_interface.h                               */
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

// Internal implementation declarations; public ABI comes only from JSON.
#include "core/extension/gdextension_interface.gen.h"

#include <cstddef>
#include <cstdint>
#include <type_traits>

typedef struct {
	uint32_t abi_version;
	uint32_t struct_size;
	uint32_t reserved;
	uint64_t particles_rid;
	uint64_t next_present_seq;
	uint32_t has_host_affine;
	uint32_t reserved2;
	float current_host_affine[12];
	float previous_host_affine[12];
} GDExtensionFastRefreshBeginInputV1;

typedef enum {
	GDEXTENSION_FAST_REFRESH_VIEW_SELECT_LEGACY_ANY = 0,
	GDEXTENSION_FAST_REFRESH_VIEW_SELECT_VIEW_ID = 1,
	GDEXTENSION_FAST_REFRESH_VIEW_SELECT_VIEWPORT_RID = 2,
	GDEXTENSION_FAST_REFRESH_VIEW_SELECT_VIEW_INDEX = 3,
} GDExtensionFastRefreshViewSelectModeV2;

typedef struct {
	uint32_t abi_version;
	uint32_t struct_size;
	uint32_t view_selector_mode;
	uint32_t target_view_index;
	uint64_t particles_rid;
	uint64_t next_present_seq;
	uint32_t has_host_affine;
	uint32_t flags;
	float current_host_affine[12];
	float previous_host_affine[12];
	uint64_t target_view_id;
	uint64_t target_viewport_rid;
} GDExtensionFastRefreshBeginInputV2;

typedef struct {
	uint32_t abi_version;
	uint32_t struct_size;
	int32_t native_error;
	uint32_t slot_index;
	uint64_t lease_serial;
	uint64_t current_present_seq;
	uint32_t profile;
	uint32_t capacity;
	uint32_t surface_count;
	uint32_t aux_params_enabled;
	uint64_t current_records_rid;
	uint64_t previous_records_rid;
	uint64_t output_meta_rid;
	uint64_t aux_params_rid;
	uint64_t indexed_staging_rid;
	uint64_t indexed_history_rid;
	uint64_t guard_status_rid;
	uint64_t protected_commands_rid;
	uint32_t motion_required;
	uint32_t reserved;
} GDExtensionFastRefreshTargetsV1;

typedef struct {
	uint32_t abi_version;
	uint32_t struct_size;
	uint32_t slot_index;
	uint32_t parity_bank;
	uint64_t particles_rid;
	uint64_t lease_serial;
	uint64_t next_present_seq;
	uint64_t source_count_rid;
	uint64_t source_gate_rids[4];
	uint32_t source_count_word_offset;
	uint32_t source_gate_word_offsets[4];
	uint32_t reserved;
} GDExtensionFastRefreshEndInputV1;

enum {
	GDEXTENSION_FAST_REFRESH_END_FLAG_TRUSTED_TIER2 = 0x1u,
};

enum {
	ANGE_RD_RELEASE_TRANSITION_FLUSH_PIPELINE_CACHE = 1u << 0,
	ANGE_RD_RELEASE_TRANSITION_RELEASE_PIPELINE_CACHE_RAM = 1u << 1,
	ANGE_RD_RELEASE_TRANSITION_PURGE_COMPILER_HEAP = 1u << 2,
	ANGE_RD_RELEASE_TRANSITION_TRIM_CACHED_SHADER_IR = 1u << 3,
};

typedef struct AngeProductionUnitImportItemV1 {
	uint32_t resource_slot;
	uint32_t reserved;
	GDExtensionNativeUnitBackingV1 backing;
} AngeProductionUnitImportItemV1;

typedef struct AngeProductionStorageImportItemV1 {
	uint32_t resource_slot;
	uint32_t reserved;
	GDExtensionStorageBackingV1 backing;
} AngeProductionStorageImportItemV1;

typedef struct AngeProductionSetCreateItemV1 {
	uint32_t resource_slot;
	uint32_t unit_slot;
	uint32_t shader_set;
	uint32_t first_binding;
	uint32_t binding_count;
	uint32_t reserved;
} AngeProductionSetCreateItemV1;

typedef struct AngeProductionUploadItemV1 {
	GDExtensionProductionUploadV2 upload;
	const void *payload;
	uint64_t payload_bytes;
} AngeProductionUploadItemV1;

typedef struct AngeProductionDispatchItemV1 {
	GDExtensionProductionDispatchV2 dispatch;
	const void *push_data;
	uint64_t push_bytes;
} AngeProductionDispatchItemV1;

typedef struct AngeProductionReadbackItemV1 {
	uint64_t copy_action_ordinal;
	uint32_t readback_slot;
	uint32_t reserved;
} AngeProductionReadbackItemV1;

typedef struct AngeProductionPrepareBatchInputV1 {
	GDExtensionDeviceExitAbi abi; // abi_version=1, struct_size=sizeof(...)
	GDExtensionProductionRequestRefV1 request;
	const AngeProductionUnitImportItemV1 *unit_imports;
	uint32_t unit_import_count;
	uint32_t pad0;
	const AngeProductionStorageImportItemV1 *storage_imports;
	uint32_t storage_import_count;
	uint32_t pad1;
	const AngeProductionSetCreateItemV1 *set_creates;
	uint32_t set_create_count;
	uint32_t pad2;
	const GDExtensionProductionSetBindingV1 *set_bindings;
	uint32_t set_binding_count;
	uint32_t pad3;
	const AngeProductionUploadItemV1 *uploads;
	uint32_t upload_count;
	uint32_t pad4;
	const AngeProductionDispatchItemV1 *dispatches;
	uint32_t dispatch_count;
	uint32_t pad5;
	const AngeProductionReadbackItemV1 *readbacks;
	uint32_t readback_count;
	uint32_t pad6;
} AngeProductionPrepareBatchInputV1;

typedef struct AngeProductionPrepareBatchResultV1 {
	GDExtensionDeviceExitAbi abi; // abi_version=1, struct_size=sizeof(...)
	GDExtensionDeviceSessionResultV1 status;
	uint32_t units_done;
	uint32_t storages_done;
	uint32_t sets_done;
	uint32_t uploads_done;
	uint32_t dispatches_done;
	uint32_t readbacks_done;
	uint32_t failed_stage; // 0=none, 1=unit, 2=storage, 3=set, 4=upload, 5=dispatch, 6=readback
	uint32_t failed_index;
} AngeProductionPrepareBatchResultV1;

typedef struct AngeProductionAppendBatchResultV1 {
	GDExtensionDeviceExitAbi abi; // abi_version=1, struct_size=sizeof(...)
	GDExtensionDeviceSessionResultV1 status;
	uint32_t actions_appended;
	uint32_t encoder_switches;
	uint32_t hoisted_uploads;
	uint32_t deferred_readbacks;
} AngeProductionAppendBatchResultV1;

typedef struct AngeProductionCopyReadbackItemV1 {
	uint32_t readback_slot;
	uint32_t reserved;
	void *dst;
	uint64_t capacity;
	uint64_t written;
} AngeProductionCopyReadbackItemV1;

typedef struct AngeProductionCopyReadbacksBatchInputV1 {
	GDExtensionDeviceExitAbi abi; // abi_version=1, struct_size=sizeof(...), reserved=0
	uint32_t count;
	uint32_t reserved;
	AngeProductionCopyReadbackItemV1 *items;
} AngeProductionCopyReadbacksBatchInputV1;

typedef struct AngeProductionCopyReadbacksBatchResultV1 {
	GDExtensionDeviceExitAbi abi; // abi_version=1, struct_size=sizeof(...), reserved=0
	GDExtensionDeviceSessionResultV1 status;
	uint32_t copied_count;
	uint32_t failed_index; // UINT32_MAX if all succeeded
} AngeProductionCopyReadbacksBatchResultV1;

typedef GDExtensionDeviceSessionResultV1 (*AngeProductionCopyReadbacksBatchFnV1)(
		GDExtensionProductionRequestRefV1 p_request,
		uint64_t p_revision,
		const AngeProductionCopyReadbacksBatchInputV1 *p_input,
		AngeProductionCopyReadbacksBatchResultV1 *r_result);

static_assert(std::is_standard_layout_v<AngeProductionCopyReadbackItemV1> && std::is_trivially_copyable_v<AngeProductionCopyReadbackItemV1>);
#if UINTPTR_MAX == UINT64_MAX
static_assert(sizeof(AngeProductionCopyReadbackItemV1) == 32);
static_assert(alignof(AngeProductionCopyReadbackItemV1) == 8);
static_assert(offsetof(AngeProductionCopyReadbackItemV1, readback_slot) == 0);
static_assert(offsetof(AngeProductionCopyReadbackItemV1, reserved) == 4);
static_assert(offsetof(AngeProductionCopyReadbackItemV1, dst) == 8);
static_assert(offsetof(AngeProductionCopyReadbackItemV1, capacity) == 16);
static_assert(offsetof(AngeProductionCopyReadbackItemV1, written) == 24);
#endif

static_assert(std::is_standard_layout_v<AngeProductionCopyReadbacksBatchInputV1> && std::is_trivially_copyable_v<AngeProductionCopyReadbacksBatchInputV1>);
#if UINTPTR_MAX == UINT64_MAX
static_assert(sizeof(AngeProductionCopyReadbacksBatchInputV1) == 32);
static_assert(alignof(AngeProductionCopyReadbacksBatchInputV1) == 8);
static_assert(offsetof(AngeProductionCopyReadbacksBatchInputV1, abi) == 0);
static_assert(offsetof(AngeProductionCopyReadbacksBatchInputV1, count) == 16);
static_assert(offsetof(AngeProductionCopyReadbacksBatchInputV1, reserved) == 20);
static_assert(offsetof(AngeProductionCopyReadbacksBatchInputV1, items) == 24);
#endif

static_assert(std::is_standard_layout_v<AngeProductionCopyReadbacksBatchResultV1> && std::is_trivially_copyable_v<AngeProductionCopyReadbacksBatchResultV1>);
static_assert(sizeof(AngeProductionCopyReadbacksBatchResultV1) == 48);
static_assert(alignof(AngeProductionCopyReadbacksBatchResultV1) == 8);
static_assert(offsetof(AngeProductionCopyReadbacksBatchResultV1, abi) == 0);
static_assert(offsetof(AngeProductionCopyReadbacksBatchResultV1, status) == 16);
static_assert(offsetof(AngeProductionCopyReadbacksBatchResultV1, copied_count) == 40);
static_assert(offsetof(AngeProductionCopyReadbacksBatchResultV1, failed_index) == 44);

namespace GDExtensionDeviceExit {
typedef struct {
	uint32_t abi_version; // 1
	uint32_t struct_size; // sizeof(GDExtensionViewportDepthPairQueryInputV1)
	uint32_t arm_capture; // 1 = keep slot.pending_capture armed for next render
	uint32_t reserved;
	uint64_t viewport_rid;
	float slab_thickness_m; // > 0 overrides slot default; <= 0 keeps existing/0.50f
	float silhouette_jump_m;
} GDExtensionViewportDepthPairQueryInputV1;

typedef struct {
	uint32_t abi_version; // 1
	uint32_t struct_size; // sizeof(GDExtensionViewportDepthPairResultV1)
	int32_t native_error;
	uint32_t populated; // 1 iff current_snapshot is valid & FLAG_PRESENT
	uint32_t width;
	uint32_t height;
	uint32_t flags;
	uint64_t snapshot_generation;
	uint64_t meta_ssbo_rid;
	uint64_t depth_texture_rid;
} GDExtensionViewportDepthPairResultV1;

typedef struct GDExtensionViewportDepthTripleQueryInputV1 {
	uint32_t struct_size;
	uint32_t flags; // bit 0: want_normal
	uint64_t viewport_rid;
} GDExtensionViewportDepthTripleQueryInputV1;

typedef struct GDExtensionViewportDepthTripleResultV1 {
	uint32_t struct_size;
	uint32_t status; // 0 = ok, non-zero = unavailable
	uint32_t flags; // bit 0: has_live_depth, bit 2: has_normal_buffer
	uint32_t width;
	uint32_t height;
	uint32_t _pad0;
	uint64_t meta_ssbo_rid;
	uint64_t depth_texture_rid;
	uint64_t normal_texture_rid;
	uint64_t revision;
} GDExtensionViewportDepthTripleResultV1;

int32_t ange_external_output_begin_fast_refresh_v1(const GDExtensionFastRefreshBeginInputV1 *p_input, GDExtensionFastRefreshTargetsV1 *p_out_targets);
int32_t ange_external_output_begin_fast_refresh_v2(const GDExtensionFastRefreshBeginInputV2 *p_input, GDExtensionFastRefreshTargetsV1 *p_out_targets);
int32_t ange_external_output_end_fast_refresh_v1(const GDExtensionFastRefreshEndInputV1 *p_input);
int32_t ange_external_output_release_fast_refresh_v1(uint64_t p_particles_rid, uint32_t p_slot_index);
int32_t ange_external_output_begin_fast_refresh_batch_v1(uint32_t p_count, const GDExtensionFastRefreshBeginInputV1 *p_inputs, GDExtensionFastRefreshTargetsV1 *p_out_targets);
int32_t ange_external_output_begin_fast_refresh_batch_v2(uint32_t p_count, const GDExtensionFastRefreshBeginInputV2 *p_inputs, GDExtensionFastRefreshTargetsV1 *p_out_targets);
int32_t ange_external_output_end_fast_refresh_batch_v1(uint32_t p_count, const GDExtensionFastRefreshEndInputV1 *p_inputs, uint32_t p_flags, int32_t *p_out_errors);
int32_t ange_external_output_query_viewport_depth_pair_v1(const GDExtensionViewportDepthPairQueryInputV1 *p_input, GDExtensionViewportDepthPairResultV1 *p_out_result);
int32_t ange_external_output_query_viewport_depth_triple_v1(const GDExtensionViewportDepthTripleQueryInputV1 *p_input, GDExtensionViewportDepthTripleResultV1 *p_out_result);
int32_t ange_external_output_warm_render_pipeline_v1(uint64_t p_material_rid, uint64_t p_mesh_rid, uint32_t p_surface_index, uint32_t p_profile, uint32_t p_pass_mask);
int32_t ange_external_output_kick_render_pipeline_shaders_v1(uint64_t p_material_rid, uint64_t p_mesh_rid, uint32_t p_surface_index, uint32_t p_profile, uint32_t p_pass_mask);
int32_t ange_external_guard_warmup_status_v1(uint32_t *r_done, uint32_t *r_completed_groups, uint32_t *r_total_groups, uint32_t *r_paused);
int32_t ange_external_guard_warmup_step_v1(uint32_t p_high_priority);
int32_t ange_poll_completed_production_frames_v1();
int32_t ange_flush_command_queue_v1();
int32_t ange_pump_compute_frame_v1(uint64_t p_wait_budget_usec);
int32_t ange_rendering_device_release_transition_memory_v1(uint32_t p_flags);
int32_t ange_rendering_device_flush_pipeline_cache_async_v1();
GDExtensionDeviceSessionResultV1 ange_production_prepare_batch_v1(
		const AngeProductionPrepareBatchInputV1 *p_input,
		AngeProductionPrepareBatchResultV1 *r_result);
GDExtensionDeviceSessionResultV1 ange_production_append_phase_separated_v1(
		GDExtensionProductionPhysicalContextRefV1 p_context,
		GDExtensionProductionRequestRefV1 p_request,
		uint32_t p_max_actions,
		AngeProductionAppendBatchResultV1 *r_result);
GDExtensionDeviceSessionResultV1 ange_production_copy_readbacks_batch_v1(
		GDExtensionProductionRequestRefV1 p_request,
		uint64_t p_revision,
		const AngeProductionCopyReadbacksBatchInputV1 *p_input,
		AngeProductionCopyReadbacksBatchResultV1 *r_result);
GDExtensionDeviceSessionResultV1 device_session_output_selection_facts_v2(GDExtensionProductionAttachmentRefV1, GDExtensionOutputMetadataSelectionRefV2, const GDExtensionOutputSelectionFactsInputV2 *, GDExtensionOutputSelectionFactsV2 *);
GDExtensionDeviceSessionResultV1 device_session_output_metadata_selection_query_v2(const GDExtensionOutputMetadataSelectionQueryV2 *, GDExtensionOutputMetadataSelectionRequirementsV2 *);
GDExtensionDeviceSessionResultV1 device_session_output_metadata_selection_prepare_v2(GDExtensionProductionPhysicalContextRefV1, GDExtensionProductionRequestRefV1, const GDExtensionOutputMetadataSelectionPrepareV2 *, GDExtensionOutputMetadataSelectionResultV2 *);
GDExtensionDeviceSessionResultV1 device_session_output_metadata_selection_read_v2(GDExtensionProductionAttachmentRefV1, GDExtensionOutputMetadataSelectionRefV2, uint32_t, GDExtensionOutputMetadataSelectionObservationV2 *);
GDExtensionDeviceSessionResultV1 device_session_output_metadata_selection_return_v2(GDExtensionProductionAttachmentRefV1, GDExtensionOutputMetadataSelectionRefV2);
GDExtensionDeviceSessionResultV1 device_session_output_create_v4(GDExtensionProductionPhysicalContextRefV1, GDExtensionProductionRequestRefV1, const GDExtensionOutputCreateInputV4 *, GDExtensionOutputCreateResultV1 *);
GDExtensionDeviceSessionResultV1 device_session_output_scene_query_commit_v2(GDExtensionProductionPhysicalContextRefV1, GDExtensionProductionRequestRefV1, const GDExtensionOutputSceneQueryCommitV2 *, GDExtensionOutputSceneQueryResultV2 *);
void device_session_output_create_v1(GDExtensionProductionPhysicalContextRefV1, GDExtensionProductionRequestRefV1, const GDExtensionOutputCreateInputV1 *, GDExtensionOutputCreateResultV1 *);
void device_session_output_metadata_query_v1(const GDExtensionOutputMetadataQueryInputV1 *, GDExtensionOutputMetadataQueryResultV1 *);
void device_session_output_create_v3(GDExtensionProductionPhysicalContextRefV1, GDExtensionProductionRequestRefV1, const GDExtensionOutputCreateInputV3 *, GDExtensionOutputCreateResultV1 *);
void device_session_output_create_v2(GDExtensionProductionPhysicalContextRefV1, GDExtensionProductionRequestRefV1, const GDExtensionOutputCreateInputV2 *, GDExtensionOutputCreateResultV1 *);
void device_session_output_acquire_v1(GDExtensionProductionPhysicalContextRefV1, GDExtensionProductionRequestRefV1, uint64_t, const GDExtensionOutputAcquireInputV1 *, GDExtensionOutputAcquireResultV1 *);
void device_session_output_acquire_v2(GDExtensionProductionPhysicalContextRefV1, GDExtensionProductionRequestRefV1, uint64_t, const GDExtensionOutputAcquireInputV1 *, GDExtensionOutputAcquireResultV2 *);
void device_session_output_poll_v1(GDExtensionProductionPhysicalContextRefV1, GDExtensionProductionRequestRefV1, const GDExtensionOutputGenerationInputV1 *, GDExtensionOutputPollResultV1 *);
void device_session_output_seal_v1(GDExtensionProductionPhysicalContextRefV1, GDExtensionProductionRequestRefV1, const GDExtensionOutputSealInputV1 *, GDExtensionOutputSealResultV1 *);
GDExtensionOutputStatusV1 device_session_output_cancel_v1(GDExtensionProductionPhysicalContextRefV1, GDExtensionProductionRequestRefV1, const GDExtensionOutputCancelInputV1 *);
GDExtensionOutputStatusV1 device_session_output_withdraw_v1(GDExtensionProductionPhysicalContextRefV1, GDExtensionProductionRequestRefV1, const GDExtensionOutputGenerationInputV1 *);
} // namespace GDExtensionDeviceExit
