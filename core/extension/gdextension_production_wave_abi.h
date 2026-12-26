/**************************************************************************/
/*  gdextension_production_wave_abi.h                                     */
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

// Phase 3B M0 Lockstep Additive C ABI for Resident Compiled Command Graph,
// Single FrameParamRing, DispatchIndirect, and Coalesced StatusRing.
// Must remain byte-for-byte ABI-identical to:
//   ANGE_p0_joint/src/godot/particle/ange_production_wave_abi.h

#include "core/extension/gdextension_external_output_interface.h"

#include <cstddef>
#include <cstdint>
#include <type_traits>

inline constexpr uint32_t ANGE_PRODUCTION_WAVE_ABI_VERSION_V1 = 1u;
inline constexpr uint32_t ANGE_WAVE_STATUS_HEADER_MAGIC_V1 = 0x41575331u; // 'AWS1'

enum AngeProductionWaveCompileFlagsV1 : uint32_t {
	ANGE_WAVE_COMPILE_DUAL_PARITY_V1 = 1u << 0,
	ANGE_WAVE_COMPILE_STATUS_RING_V1 = 1u << 1,
};

enum AngeProductionWaveDispatchFlagsV1 : uint32_t {
	ANGE_WAVE_DISPATCH_INDIRECT_V1 = 1u << 0, // groups_x=indirect_res_slot, groups_y=byte_offset
	ANGE_WAVE_DISPATCH_DYNAMIC_SET1_V1 = 1u << 1,
	ANGE_WAVE_DISPATCH_PUSH_PATCH_V1 = 1u << 2,
};

enum AngeProductionWaveStatusGatherFlagsV1 : uint32_t {
	ANGE_WAVE_STATUS_OR_FAULT_V1 = 1u << 0, // atomicOr into header.fault_or_accumulator
	ANGE_WAVE_STATUS_BANK0_V1 = 1u << 1,
	ANGE_WAVE_STATUS_BANK1_V1 = 1u << 2,
};

enum AngeProductionWaveExecStateV1 : uint32_t {
	ANGE_WAVE_EXEC_OK_V1 = 0u,
	ANGE_WAVE_EXEC_STALE_PHYSICAL_EPOCH_V1 = 1u,
	ANGE_WAVE_EXEC_STALE_DEVICE_EPOCH_V1 = 2u,
	ANGE_WAVE_EXEC_STALE_REBIND_EPOCH_V1 = 3u,
	ANGE_WAVE_EXEC_RING_FULL_BUSY_V1 = 4u,
	ANGE_WAVE_EXEC_FALLBACK_REQUIRED_V1 = 5u,
};

enum AngeProductionWaveOverrideKindV1 : uint32_t {
	ANGE_WAVE_OVERRIDE_NONE_V1 = 0u,
	ANGE_WAVE_OVERRIDE_SCENE_DEPTH_PAIR_V1 = 1u,
	ANGE_WAVE_OVERRIDE_SCENE_DEPTH_TRIPLE_V1 = 2u,
	ANGE_WAVE_OVERRIDE_EXTERNAL_SET_RID_V1 = 3u,
	ANGE_WAVE_OVERRIDE_BUFFER_CLEAR_RID_V1 = 4u, // rid0=storage buffer RID, compiled_set_slot=byte_size
};

typedef struct AngeWaveStatusHeaderV1 {
	uint32_t magic; // ANGE_WAVE_STATUS_HEADER_MAGIC_V1 ('AWS1')
	uint32_t reserved0;
	uint64_t wave_exec_seq; // stamped by GPU gather kernel / host fallback
	uint32_t fault_or_accumulator; // bitwise OR of all OR_FAULT words
	uint32_t fault_count;
	uint32_t gate_count;
	uint32_t count_count;
} AngeWaveStatusHeaderV1;

typedef struct AngeProductionWaveHandleV1 {
	uint64_t registry_instance; // offset 0
	uint64_t wave_serial; // offset 8
} AngeProductionWaveHandleV1; // sizeof=16, align=8

typedef struct AngeProductionWaveScatterCopyItemV1 {
	uint32_t dst_resource_slot; // offset 0
	uint32_t src_slab_offset; // offset 4
	uint64_t dst_byte_offset; // offset 8
	uint32_t byte_size; // offset 16
	uint32_t parity_mask; // offset 20 (bit0=bank0, bit1=bank1)
} AngeProductionWaveScatterCopyItemV1; // sizeof=24, align=8

typedef struct AngeProductionWaveDispatchItemV1 {
	uint32_t unit_slot; // offset 0
	uint32_t first_set_slot; // offset 4
	uint32_t set_count; // offset 8
	uint32_t wave_level; // offset 12 (UINT32_MAX => Godot computes via WaveSpanList)
	uint32_t groups_x; // offset 16 (or indirect_res_slot if INDIRECT)
	uint32_t groups_y; // offset 20 (or indirect_byte_offset if INDIRECT)
	uint32_t groups_z; // offset 24
	uint32_t flags; // offset 28 (AngeProductionWaveDispatchFlagsV1)
	uint32_t push_blob_offset; // offset 32 (UINT32_MAX if push_bytes==0)
	uint32_t push_bytes; // offset 36
	uint32_t parity_mask; // offset 40 (bit0=bank0, bit1=bank1)
	uint32_t reserved; // offset 44
} AngeProductionWaveDispatchItemV1; // sizeof=48, align=8

typedef struct AngeProductionWaveStatusGatherItemV1 {
	uint32_t src_resource_slot; // offset 0
	uint32_t dst_status_offset; // offset 4 (byte offset in StatusRing slot)
	uint64_t src_byte_offset; // offset 8
	uint32_t byte_size; // offset 16 (4..32)
	uint32_t flags; // offset 20 (AngeProductionWaveStatusGatherFlagsV1)
} AngeProductionWaveStatusGatherItemV1; // sizeof=24, align=8

typedef struct AngeProductionWavePushPatchV1 {
	uint32_t dispatch_index; // offset 0
	uint32_t push_byte_offset; // offset 4
	uint32_t byte_size; // offset 8 (<= 16)
	uint32_t reserved; // offset 12
	uint8_t data[16]; // offset 16
} AngeProductionWavePushPatchV1; // sizeof=32, align=8

typedef struct AngeProductionWaveDynamicSetOverrideV1 {
	uint32_t compiled_set_slot; // offset 0
	uint32_t override_kind; // offset 4 (AngeProductionWaveOverrideKindV1)
	uint64_t primary_rid; // offset 8
	uint64_t secondary_rid; // offset 16
} AngeProductionWaveDynamicSetOverrideV1; // sizeof=24, align=8

typedef struct AngeProductionWaveCompileInputV1 {
	GDExtensionDeviceExitAbi abi; // offset 0
	GDExtensionProductionAttachmentRefV1 attachment; // offset 16
	uint64_t static_storage_rebind_epoch; // offset 32
	uint32_t flags; // offset 40
	uint32_t param_slab_bytes; // offset 44
	uint32_t status_ring_slot_bytes; // offset 48
	uint32_t status_ring_depth; // offset 52 (default 3)
	const AngeProductionUnitImportItemV1 *units; // offset 56
	uint32_t unit_count; // offset 64
	uint32_t pad0; // offset 68
	const AngeProductionStorageImportItemV1 *storages; // offset 72
	uint32_t storage_count; // offset 80
	uint32_t pad1; // offset 84
	const AngeProductionSetCreateItemV1 *sets; // offset 88
	uint32_t set_count; // offset 96
	uint32_t pad2; // offset 100
	const GDExtensionProductionSetBindingV1 *set_bindings; // offset 104
	uint32_t set_binding_count; // offset 112
	uint32_t pad3; // offset 116
	const AngeProductionWaveScatterCopyItemV1 *scatter_copies; // offset 120
	uint32_t scatter_copy_count; // offset 128
	uint32_t pad4; // offset 132
	const AngeProductionWaveDispatchItemV1 *dispatches; // offset 136
	uint32_t dispatch_count; // offset 144
	uint32_t pad5; // offset 148
	const uint8_t *default_push_blob; // offset 152
	uint32_t default_push_blob_bytes; // offset 160
	uint32_t pad6; // offset 164
	const AngeProductionWaveStatusGatherItemV1 *status_gathers; // offset 168
	uint32_t status_gather_count; // offset 176
	uint32_t pad7; // offset 180
} AngeProductionWaveCompileInputV1; // sizeof=184, align=8

typedef struct AngeProductionWaveCompileResultV1 {
	GDExtensionDeviceExitAbi abi; // offset 0
	GDExtensionDeviceSessionResultV1 status; // offset 16
	AngeProductionWaveHandleV1 wave; // offset 40
	uint64_t compiled_retained_physical_epoch; // offset 56
	uint64_t compiled_device_epoch; // offset 64
	uint32_t compiled_barrier_count; // offset 72
	uint32_t failed_stage; // offset 76
} AngeProductionWaveCompileResultV1; // sizeof=80, align=8

typedef struct AngeProductionWaveExecuteInputV1 {
	GDExtensionDeviceExitAbi abi; // offset 0
	AngeProductionWaveHandleV1 wave; // offset 16
	uint64_t static_storage_rebind_epoch; // offset 32
	uint64_t wave_exec_seq; // offset 40
	uint32_t parity_bank; // offset 48 (0 or 1)
	uint32_t flags; // offset 52
	const void *param_slab; // offset 56
	uint32_t param_slab_bytes; // offset 64
	uint32_t pad0; // offset 68
	const AngeProductionWavePushPatchV1 *push_patches; // offset 72
	uint32_t push_patch_count; // offset 80
	uint32_t pad1; // offset 84
	const AngeProductionWaveDynamicSetOverrideV1 *set_overrides; // offset 88
	uint32_t set_override_count; // offset 96
	uint32_t pad2; // offset 100
} AngeProductionWaveExecuteInputV1; // sizeof=104, align=8

typedef struct AngeProductionWaveExecuteResultV1 {
	GDExtensionDeviceExitAbi abi; // offset 0
	GDExtensionDeviceSessionResultV1 status; // offset 16
	uint64_t submitted_exec_seq; // offset 40
	uint32_t exec_state; // offset 48 (AngeProductionWaveExecStateV1)
	uint32_t status_ring_slot; // offset 52
	uint32_t dispatches_recorded; // offset 56
	uint32_t scatter_copies_recorded; // offset 60
} AngeProductionWaveExecuteResultV1; // sizeof=64, align=8

typedef struct AngeProductionWavePollStatusResultV1 {
	GDExtensionDeviceExitAbi abi; // offset 0
	GDExtensionDeviceSessionResultV1 status; // offset 16
	uint64_t completed_exec_seq; // offset 40
	const void *mapped_status_ptr; // offset 48
	uint32_t mapped_status_bytes; // offset 56
	uint32_t fault_or_accumulator; // offset 60
	uint32_t ready; // offset 64
	uint32_t reserved; // offset 68
} AngeProductionWavePollStatusResultV1; // sizeof=72, align=8

typedef struct AngeProductionWaveExecuteBatchInputV1 {
	GDExtensionDeviceExitAbi abi; // offset 0
	uint32_t count; // offset 16
	uint32_t flags; // offset 20 (must be 0)
	const AngeProductionWaveExecuteInputV1 *inputs; // offset 24
} AngeProductionWaveExecuteBatchInputV1; // sizeof=32, align=8

typedef struct AngeProductionWavePollStatusBatchInputV1 {
	GDExtensionDeviceExitAbi abi; // offset 0
	uint32_t count; // offset 16
	uint32_t flags; // offset 20 (must be 0)
	const AngeProductionWaveHandleV1 *waves; // offset 24
} AngeProductionWavePollStatusBatchInputV1; // sizeof=32, align=8

// Standard-layout, trivial-copyability, sizeof, alignof, and offsetof lockstep assertions.
static_assert(std::is_standard_layout_v<AngeWaveStatusHeaderV1> && std::is_trivially_copyable_v<AngeWaveStatusHeaderV1>);
static_assert(sizeof(AngeWaveStatusHeaderV1) == 32 && alignof(AngeWaveStatusHeaderV1) == 8);
static_assert(offsetof(AngeWaveStatusHeaderV1, wave_exec_seq) == 8);
static_assert(offsetof(AngeWaveStatusHeaderV1, fault_or_accumulator) == 16);

static_assert(std::is_standard_layout_v<AngeProductionWaveHandleV1> && std::is_trivially_copyable_v<AngeProductionWaveHandleV1>);
static_assert(sizeof(AngeProductionWaveHandleV1) == 16 && alignof(AngeProductionWaveHandleV1) == 8);
static_assert(offsetof(AngeProductionWaveHandleV1, wave_serial) == 8);

static_assert(std::is_standard_layout_v<AngeProductionWaveScatterCopyItemV1> && std::is_trivially_copyable_v<AngeProductionWaveScatterCopyItemV1>);
static_assert(sizeof(AngeProductionWaveScatterCopyItemV1) == 24 && alignof(AngeProductionWaveScatterCopyItemV1) == 8);
static_assert(offsetof(AngeProductionWaveScatterCopyItemV1, dst_byte_offset) == 8);
static_assert(offsetof(AngeProductionWaveScatterCopyItemV1, parity_mask) == 20);

static_assert(std::is_standard_layout_v<AngeProductionWaveDispatchItemV1> && std::is_trivially_copyable_v<AngeProductionWaveDispatchItemV1>);
static_assert(sizeof(AngeProductionWaveDispatchItemV1) == 48 && alignof(AngeProductionWaveDispatchItemV1) == 4);
static_assert(offsetof(AngeProductionWaveDispatchItemV1, groups_x) == 16);
static_assert(offsetof(AngeProductionWaveDispatchItemV1, push_blob_offset) == 32);
static_assert(offsetof(AngeProductionWaveDispatchItemV1, parity_mask) == 40);

static_assert(std::is_standard_layout_v<AngeProductionWaveStatusGatherItemV1> && std::is_trivially_copyable_v<AngeProductionWaveStatusGatherItemV1>);
static_assert(sizeof(AngeProductionWaveStatusGatherItemV1) == 24 && alignof(AngeProductionWaveStatusGatherItemV1) == 8);
static_assert(offsetof(AngeProductionWaveStatusGatherItemV1, src_byte_offset) == 8);
static_assert(offsetof(AngeProductionWaveStatusGatherItemV1, flags) == 20);

static_assert(std::is_standard_layout_v<AngeProductionWavePushPatchV1> && std::is_trivially_copyable_v<AngeProductionWavePushPatchV1>);
static_assert(sizeof(AngeProductionWavePushPatchV1) == 32 && alignof(AngeProductionWavePushPatchV1) == 4);
static_assert(offsetof(AngeProductionWavePushPatchV1, data) == 16);

static_assert(std::is_standard_layout_v<AngeProductionWaveDynamicSetOverrideV1> && std::is_trivially_copyable_v<AngeProductionWaveDynamicSetOverrideV1>);
static_assert(sizeof(AngeProductionWaveDynamicSetOverrideV1) == 24 && alignof(AngeProductionWaveDynamicSetOverrideV1) == 8);
static_assert(offsetof(AngeProductionWaveDynamicSetOverrideV1, primary_rid) == 8);
static_assert(offsetof(AngeProductionWaveDynamicSetOverrideV1, secondary_rid) == 16);

static_assert(std::is_standard_layout_v<AngeProductionWaveCompileInputV1> && std::is_trivially_copyable_v<AngeProductionWaveCompileInputV1>);
#if UINTPTR_MAX == UINT64_MAX
static_assert(sizeof(AngeProductionWaveCompileInputV1) == 184 && alignof(AngeProductionWaveCompileInputV1) == 8);
static_assert(offsetof(AngeProductionWaveCompileInputV1, attachment) == 16);
static_assert(offsetof(AngeProductionWaveCompileInputV1, static_storage_rebind_epoch) == 32);
static_assert(offsetof(AngeProductionWaveCompileInputV1, units) == 56);
static_assert(offsetof(AngeProductionWaveCompileInputV1, storages) == 72);
static_assert(offsetof(AngeProductionWaveCompileInputV1, sets) == 88);
static_assert(offsetof(AngeProductionWaveCompileInputV1, set_bindings) == 104);
static_assert(offsetof(AngeProductionWaveCompileInputV1, scatter_copies) == 120);
static_assert(offsetof(AngeProductionWaveCompileInputV1, dispatches) == 136);
static_assert(offsetof(AngeProductionWaveCompileInputV1, default_push_blob) == 152);
static_assert(offsetof(AngeProductionWaveCompileInputV1, status_gathers) == 168);
#endif

static_assert(std::is_standard_layout_v<AngeProductionWaveCompileResultV1> && std::is_trivially_copyable_v<AngeProductionWaveCompileResultV1>);
static_assert(sizeof(AngeProductionWaveCompileResultV1) == 80 && alignof(AngeProductionWaveCompileResultV1) == 8);
static_assert(offsetof(AngeProductionWaveCompileResultV1, wave) == 40);
static_assert(offsetof(AngeProductionWaveCompileResultV1, compiled_retained_physical_epoch) == 56);
static_assert(offsetof(AngeProductionWaveCompileResultV1, compiled_barrier_count) == 72);

static_assert(std::is_standard_layout_v<AngeProductionWaveExecuteInputV1> && std::is_trivially_copyable_v<AngeProductionWaveExecuteInputV1>);
#if UINTPTR_MAX == UINT64_MAX
static_assert(sizeof(AngeProductionWaveExecuteInputV1) == 104 && alignof(AngeProductionWaveExecuteInputV1) == 8);
static_assert(offsetof(AngeProductionWaveExecuteInputV1, wave) == 16);
static_assert(offsetof(AngeProductionWaveExecuteInputV1, wave_exec_seq) == 40);
static_assert(offsetof(AngeProductionWaveExecuteInputV1, param_slab) == 56);
static_assert(offsetof(AngeProductionWaveExecuteInputV1, push_patches) == 72);
static_assert(offsetof(AngeProductionWaveExecuteInputV1, set_overrides) == 88);
#endif

static_assert(std::is_standard_layout_v<AngeProductionWaveExecuteResultV1> && std::is_trivially_copyable_v<AngeProductionWaveExecuteResultV1>);
static_assert(sizeof(AngeProductionWaveExecuteResultV1) == 64 && alignof(AngeProductionWaveExecuteResultV1) == 8);
static_assert(offsetof(AngeProductionWaveExecuteResultV1, submitted_exec_seq) == 40);
static_assert(offsetof(AngeProductionWaveExecuteResultV1, exec_state) == 48);
static_assert(offsetof(AngeProductionWaveExecuteResultV1, scatter_copies_recorded) == 60);

static_assert(std::is_standard_layout_v<AngeProductionWavePollStatusResultV1> && std::is_trivially_copyable_v<AngeProductionWavePollStatusResultV1>);
#if UINTPTR_MAX == UINT64_MAX
static_assert(sizeof(AngeProductionWavePollStatusResultV1) == 72 && alignof(AngeProductionWavePollStatusResultV1) == 8);
static_assert(offsetof(AngeProductionWavePollStatusResultV1, completed_exec_seq) == 40);
static_assert(offsetof(AngeProductionWavePollStatusResultV1, mapped_status_ptr) == 48);
static_assert(offsetof(AngeProductionWavePollStatusResultV1, fault_or_accumulator) == 60);
static_assert(offsetof(AngeProductionWavePollStatusResultV1, ready) == 64);
#endif

static_assert(std::is_standard_layout_v<AngeProductionWaveExecuteBatchInputV1> && std::is_trivially_copyable_v<AngeProductionWaveExecuteBatchInputV1>);
#if UINTPTR_MAX == UINT64_MAX
static_assert(sizeof(AngeProductionWaveExecuteBatchInputV1) == 32 && alignof(AngeProductionWaveExecuteBatchInputV1) == 8);
static_assert(offsetof(AngeProductionWaveExecuteBatchInputV1, abi) == 0);
static_assert(offsetof(AngeProductionWaveExecuteBatchInputV1, count) == 16);
static_assert(offsetof(AngeProductionWaveExecuteBatchInputV1, flags) == 20);
static_assert(offsetof(AngeProductionWaveExecuteBatchInputV1, inputs) == 24);
#endif

static_assert(std::is_standard_layout_v<AngeProductionWavePollStatusBatchInputV1> && std::is_trivially_copyable_v<AngeProductionWavePollStatusBatchInputV1>);
#if UINTPTR_MAX == UINT64_MAX
static_assert(sizeof(AngeProductionWavePollStatusBatchInputV1) == 32 && alignof(AngeProductionWavePollStatusBatchInputV1) == 8);
static_assert(offsetof(AngeProductionWavePollStatusBatchInputV1, abi) == 0);
static_assert(offsetof(AngeProductionWavePollStatusBatchInputV1, count) == 16);
static_assert(offsetof(AngeProductionWavePollStatusBatchInputV1, flags) == 20);
static_assert(offsetof(AngeProductionWavePollStatusBatchInputV1, waves) == 24);
#endif

// Additive GDExtension Entrypoints (zero breaking changes to v1/v2).
using AngeProductionWaveCompileFnV1 = GDExtensionDeviceSessionResultV1 (*)(
		const AngeProductionWaveCompileInputV1 *p_input,
		AngeProductionWaveCompileResultV1 *r_result);

using AngeProductionWaveExecuteFnV1 = GDExtensionDeviceSessionResultV1 (*)(
		const AngeProductionWaveExecuteInputV1 *p_input,
		AngeProductionWaveExecuteResultV1 *r_result);

using AngeProductionWaveExecuteBatchFnV1 = GDExtensionDeviceSessionResultV1 (*)(
		const AngeProductionWaveExecuteBatchInputV1 *p_input,
		AngeProductionWaveExecuteResultV1 *r_results);

using AngeProductionWavePollStatusFnV1 = GDExtensionDeviceSessionResultV1 (*)(
		AngeProductionWaveHandleV1 p_wave,
		AngeProductionWavePollStatusResultV1 *r_result);

using AngeProductionWavePollStatusBatchFnV1 = GDExtensionDeviceSessionResultV1 (*)(
		const AngeProductionWavePollStatusBatchInputV1 *p_input,
		AngeProductionWavePollStatusResultV1 *r_results);

using AngeProductionWaveDestroyFnV1 = GDExtensionDeviceSessionResultV1 (*)(
		AngeProductionWaveHandleV1 p_wave);

using AngeProductionWaveAuxCallbackV1 = void (*)(void *p_userdata);

constexpr uint32_t ANGE_WAVE_EXEC_INTERNAL_RUN_AUX_V1 = 1u << 31;

using AngeProductionWaveRunAuxFnV1 = GDExtensionDeviceSessionResultV1 (*)(
		GDExtensionProductionAttachmentRefV1 p_attachment,
		AngeProductionWaveAuxCallbackV1 p_callback,
		void *p_userdata);

GDExtensionDeviceSessionResultV1 ange_production_wave_compile_v1(
		const AngeProductionWaveCompileInputV1 *p_input,
		AngeProductionWaveCompileResultV1 *r_result);

GDExtensionDeviceSessionResultV1 ange_production_wave_execute_v1(
		const AngeProductionWaveExecuteInputV1 *p_input,
		AngeProductionWaveExecuteResultV1 *r_result);

GDExtensionDeviceSessionResultV1 ange_production_wave_execute_batch_v1(
		const AngeProductionWaveExecuteBatchInputV1 *p_input,
		AngeProductionWaveExecuteResultV1 *r_results);

GDExtensionDeviceSessionResultV1 ange_production_wave_poll_status_v1(
		AngeProductionWaveHandleV1 p_wave,
		AngeProductionWavePollStatusResultV1 *r_result);

GDExtensionDeviceSessionResultV1 ange_production_wave_poll_status_batch_v1(
		const AngeProductionWavePollStatusBatchInputV1 *p_input,
		AngeProductionWavePollStatusResultV1 *r_results);

GDExtensionDeviceSessionResultV1 ange_production_wave_destroy_v1(
		AngeProductionWaveHandleV1 p_wave);

GDExtensionDeviceSessionResultV1 ange_production_wave_run_aux_v1(
		GDExtensionProductionAttachmentRefV1 p_attachment,
		AngeProductionWaveAuxCallbackV1 p_callback,
		void *p_userdata);
