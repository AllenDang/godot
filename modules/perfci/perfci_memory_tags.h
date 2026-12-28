/**************************************************************************/
/*  perfci_memory_tags.h                                                  */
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

#ifdef __cplusplus
#include <atomic>
#include <cstddef>
#include <cstdint>
#else
#include <stddef.h>
#include <stdint.h>
#endif

#if defined(__APPLE__)
#include <mach/mach.h>
#include <mach/vm_statistics.h>
#include <os/proc.h>
#define PERFCI_VM_FLAGS(subsys_tag) VM_MAKE_TAG((int)(subsys_tag))
#else
#define PERFCI_VM_FLAGS(subsys_tag) 0
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef enum PerfciMemorySubsystem {
	PERFCI_SUBSYS_TERRAIN = 240,
	PERFCI_SUBSYS_FOLIAGE = 241,
	PERFCI_SUBSYS_MESH_GEOMETRY = 242,
	PERFCI_SUBSYS_TEXTURE_STAGE = 243,
	PERFCI_SUBSYS_PHYSICS = 244,
	PERFCI_SUBSYS_ECS = 245,
	PERFCI_SUBSYS_UI = 246,
	PERFCI_SUBSYS_AUDIO = 247,
	PERFCI_SUBSYS_ANIMATION = 248,
	PERFCI_SUBSYS_SCRIPTING = 249,
	PERFCI_SUBSYS_NETWORK = 250,
	PERFCI_SUBSYS_STREAMING = 251,
	PERFCI_SUBSYS_FIRST = 240,
	PERFCI_SUBSYS_LAST = 251
} PerfciMemorySubsystem;

typedef struct PerfciProcessMemoryInfo {
	uint64_t phys_footprint_bytes;
	uint64_t resident_bytes;
	uint64_t available_headroom_bytes;
	int has_headroom;
} PerfciProcessMemoryInfo;

static inline const char *perfci_subsystem_name(PerfciMemorySubsystem tag) {
	switch (tag) {
		case PERFCI_SUBSYS_TERRAIN:
			return "Terrain";
		case PERFCI_SUBSYS_FOLIAGE:
			return "Foliage";
		case PERFCI_SUBSYS_MESH_GEOMETRY:
			return "MeshGeometry";
		case PERFCI_SUBSYS_TEXTURE_STAGE:
			return "TextureStaging";
		case PERFCI_SUBSYS_PHYSICS:
			return "Physics";
		case PERFCI_SUBSYS_ECS:
			return "ECS";
		case PERFCI_SUBSYS_UI:
			return "UI";
		case PERFCI_SUBSYS_AUDIO:
			return "Audio";
		case PERFCI_SUBSYS_ANIMATION:
			return "Animation";
		case PERFCI_SUBSYS_SCRIPTING:
			return "Scripting";
		case PERFCI_SUBSYS_NETWORK:
			return "Network";
		case PERFCI_SUBSYS_STREAMING:
			return "Streaming";
		default:
			return "Custom";
	}
}

static inline int perfci_query_process_memory(PerfciProcessMemoryInfo *out_info) {
	if (!out_info) {
		return -1;
	}
	out_info->phys_footprint_bytes = 0;
	out_info->resident_bytes = 0;
	out_info->available_headroom_bytes = 0;
	out_info->has_headroom = 0;
#if defined(__APPLE__)
	task_vm_info_data_t vm_info;
	mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
	if (task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&vm_info, &count) == KERN_SUCCESS) {
		out_info->phys_footprint_bytes = (uint64_t)vm_info.phys_footprint;
		out_info->resident_bytes = (uint64_t)vm_info.internal + (uint64_t)vm_info.compressed;
	}
#if defined(__IPHONE_OS_VERSION_MIN_REQUIRED)
	out_info->available_headroom_bytes = (uint64_t)os_proc_available_memory();
	out_info->has_headroom = 1;
#endif
	return 0;
#else
	return -1;
#endif
}

#ifdef __cplusplus
} // extern "C"

namespace perfci {
namespace mem {

inline std::atomic<int64_t> &counter_slot(PerfciMemorySubsystem tag) {
	static std::atomic<int64_t> slots[16]{};
	const int idx = (tag >= PERFCI_SUBSYS_FIRST && tag <= PERFCI_SUBSYS_LAST)
			? (static_cast<int>(tag) - static_cast<int>(PERFCI_SUBSYS_FIRST))
			: 15;
	return slots[idx];
}

inline void record_alloc(PerfciMemorySubsystem tag, size_t bytes) noexcept {
	counter_slot(tag).fetch_add(static_cast<int64_t>(bytes), std::memory_order_relaxed);
}

inline void record_free(PerfciMemorySubsystem tag, size_t bytes) noexcept {
	counter_slot(tag).fetch_sub(static_cast<int64_t>(bytes), std::memory_order_relaxed);
}

inline uint64_t current_bytes(PerfciMemorySubsystem tag) noexcept {
	const int64_t v = counter_slot(tag).load(std::memory_order_relaxed);
	return v > 0 ? static_cast<uint64_t>(v) : 0ULL;
}

} // namespace mem
} // namespace perfci
#endif
