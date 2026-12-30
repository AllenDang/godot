/**************************************************************************/
/*  gdextension_production_request.cpp                                    */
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

#include "core/extension/gdextension_production_request.h"

#include "core/extension/gdextension_camera_ready.h"
#include "core/extension/gdextension_external_output_interface.h"
#include "core/extension/gdextension_production_legacy_projection.h"
#include "core/extension/gdextension_production_material_qualification.h"
#include "core/extension/gdextension_production_wave.h"
#include "core/io/native_drain_diagnostic.h"
#include "core/os/os.h"
#include "core/os/thread.h"
#include "servers/rendering/renderer_rd/storage_rd/external_output_owner.h"
#include "servers/rendering/renderer_rd/storage_rd/particles_storage.h"
#include "servers/rendering/rendering_device.h"
#include "servers/rendering/rendering_server_default.h"

#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <optional>
#include <type_traits>

#if defined(__APPLE__) || defined(__linux__)
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace GDExtensionDeviceExit {
namespace {
bool compute_aligned_pod_page_range(void *p_base, size_t p_byte_len, uintptr_t &r_aligned_start, size_t &r_aligned_len) {
	r_aligned_start = 0;
	r_aligned_len = 0;
	if (!p_base || p_byte_len == 0) {
		return false;
	}
#if (defined(__APPLE__) && defined(MADV_FREE_REUSABLE)) || (defined(__linux__) && defined(MADV_DONTNEED))
	const long raw_page = sysconf(_SC_PAGESIZE);
	if (raw_page <= 0) {
		return false;
	}
	const uintptr_t page_size = uintptr_t(raw_page);
	const uintptr_t start = reinterpret_cast<uintptr_t>(p_base);
	if (UINTPTR_MAX - start < p_byte_len) {
		return false;
	}
	const uintptr_t end = start + p_byte_len;
	const uintptr_t rem = start % page_size;
	const uintptr_t aligned_start = rem == 0 ? start : (start <= UINTPTR_MAX - (page_size - rem) ? start + (page_size - rem) : end);
	const uintptr_t aligned_end = end - (end % page_size);
	if (aligned_end <= aligned_start) {
		return false;
	}
	r_aligned_start = aligned_start;
	r_aligned_len = size_t(aligned_end - aligned_start);
	return true;
#else
	return false;
#endif
}
size_t reclaim_arena_pod_pages(void *p_base, size_t p_byte_len) {
	uintptr_t aligned_start = 0;
	size_t aligned_len = 0;
	if (!compute_aligned_pod_page_range(p_base, p_byte_len, aligned_start, aligned_len)) {
		return 0;
	}
#if defined(__APPLE__)
	// Use MADV_FREE_REUSABLE instead of MAP_FIXED interior remapping so XNU
	// immediately releases physical frames from phys_footprint (Jetsam RSS)
	// without splitting vm_map_entry regions or bloating virtual address space.
#if defined(MADV_FREE_REUSABLE)
	if (madvise(reinterpret_cast<void *>(aligned_start), aligned_len, MADV_FREE_REUSABLE) == 0) {
		return aligned_len;
	}
#endif
#elif defined(__linux__) && defined(MADV_DONTNEED)
	if (madvise(reinterpret_cast<void *>(aligned_start), aligned_len, MADV_DONTNEED) == 0) {
		return aligned_len;
	}
#endif
	return 0;
}
void *alloc_production_arena(size_t p_bytes, size_t &r_mmap_bytes) {
	r_mmap_bytes = 0;
	if (p_bytes == 0) {
		return nullptr;
	}
#if (defined(__APPLE__) || defined(__linux__)) && (defined(MAP_ANONYMOUS) || defined(MAP_ANON))
	constexpr size_t kProductionMmapThresholdBytes = 64u * 1024u;
	if (p_bytes >= kProductionMmapThresholdBytes) {
		const long raw_page = sysconf(_SC_PAGESIZE);
		if (raw_page > 0) {
			const size_t page_size = size_t(raw_page);
			if (p_bytes <= SIZE_MAX - (page_size - 1)) {
				const size_t mapped_bytes = (p_bytes + page_size - 1) & ~(page_size - 1);
#if defined(MAP_ANONYMOUS)
				constexpr int anon_flag = MAP_ANONYMOUS;
#else
				constexpr int anon_flag = MAP_ANON;
#endif
				void *mapped = mmap(nullptr, mapped_bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | anon_flag, -1, 0);
				if (mapped != MAP_FAILED) {
					r_mmap_bytes = mapped_bytes;
					return mapped;
				}
				return nullptr;
			}
		}
	}
#endif
	return Memory::alloc_static_zeroed(p_bytes);
}
void free_production_arena(void *p_arena, size_t p_mmap_bytes) {
	if (!p_arena) {
		return;
	}
#if (defined(__APPLE__) || defined(__linux__)) && (defined(MAP_ANONYMOUS) || defined(MAP_ANON))
	if (p_mmap_bytes > 0) {
		munmap(p_arena, p_mmap_bytes);
		return;
	}
#endif
	Memory::free_static(p_arena);
}
template <typename ActionArrayT>
uint32_t count_max_action_storage_uses(const ActionArrayT &p_actions, uint32_t p_action_count, const GDExtensionProductionResourceV1 *p_resources, uint32_t p_resource_count, const GDExtensionProductionUseV1 *p_uses) {
	if (!p_action_count || !p_resource_count) {
		return 0;
	}
	constexpr uint32_t STACK_CAP = 512;
	uint32_t seen_stack[STACK_CAP];
	LocalVector<uint32_t> seen_heap;
	uint32_t *seen = seen_stack;
	if (p_resource_count <= STACK_CAP) {
		std::memset(seen_stack, 0, sizeof(uint32_t) * p_resource_count);
	} else {
		seen_heap.resize(p_resource_count);
		std::memset(seen_heap.ptr(), 0, sizeof(uint32_t) * p_resource_count);
		seen = seen_heap.ptr();
	}
	uint32_t max_storages = 0;
	uint32_t stamp = 0;
	for (uint32_t i = 0; i < p_action_count; ++i) {
		const auto &action = p_actions[i];
		if (!action.use_count) {
			continue;
		}
		if (++stamp == 0) {
			std::memset(seen, 0, sizeof(uint32_t) * p_resource_count);
			stamp = 1;
		}
		uint32_t storages = 0;
		for (uint32_t u = 0; u < action.use_count; ++u) {
			const uint32_t slot = p_uses[action.first_use + u].resource_slot;
			if (p_resources[slot].resource_kind == GDEXTENSION_PRODUCTION_STORAGE_V1 && seen[slot] != stamp) {
				seen[slot] = stamp;
				++storages;
			}
		}
		if (storages > max_storages) {
			max_storages = storages;
		}
	}
	return max_storages;
}
GDExtensionDeviceSessionResultV1 result(Error e, uint32_t reason = 0) {
	return { int32_t(e), reason, 0, 0 };
}
template <class T>
bool aligned(const T *p) {
	return p && uintptr_t(p) % alignof(T) == 0;
}
bool abi(const GDExtensionDeviceExitAbi &p) {
	return p.abi_version == 1 && p.struct_size == sizeof(p) && !p.reserved;
}
bool separate(const void *a, size_t an, const void *b, size_t bn) {
	auto x = uintptr_t(a), y = uintptr_t(b);
	return x <= y ? an <= y - x : bn <= x - y;
}
bool add_layout(uint64_t &offset, uint64_t count, uint64_t bytes, uint64_t alignment) {
	const uint64_t padding = (alignment - offset % alignment) % alignment;
	if (padding > UINT64_MAX - offset) {
		return false;
	}
	offset += padding;
	if (count > (UINT64_MAX - offset) / bytes) {
		return false;
	}
	offset += count * bytes;
	return offset <= SIZE_MAX && offset <= INT64_MAX;
}
bool capacity_fits(const GDExtensionProductionCapacityV1 &a, const GDExtensionProductionCapacityV1 &b) {
	return a.requests <= b.requests && a.suboperations <= b.suboperations && a.resources <= b.resources && a.resource_uses <= b.resource_uses && a.graph_memberships <= b.graph_memberships && a.native_memberships <= b.native_memberships && a.readbacks <= b.readbacks && a.return_cells <= b.return_cells && a.retained_payload_bytes <= b.retained_payload_bytes && a.readback_bytes <= b.readback_bytes;
}
using RdUnlock = MutexScopeUnlock<Mutex>;
bool range(uint64_t offset, uint64_t bytes, uint64_t extent) {
	return offset <= extent && bytes <= extent - offset;
}
bool before_service_deadline(const GDExtensionProductionServiceBudgetV1 &budget) {
	return budget.deadline_micros && OS::get_singleton() && OS::get_singleton()->get_ticks_usec() < budget.deadline_micros;
}
bool service_budget_active(const GDExtensionProductionServiceBudgetV1 &budget) {
	return budget.controls && budget.receipts && budget.passes && before_service_deadline(budget);
}
bool same_service_budget(const GDExtensionProductionServiceBudgetV1 &a, const GDExtensionProductionServiceBudgetV1 &b) {
	return a.deadline_micros == b.deadline_micros && a.controls == b.controls && a.receipts == b.receipts && a.passes == b.passes;
}
bool retainable_native_source(const RDD::NativeCallFact &s) {
	return s.serial && s.queue_index && s.completion_serial && s.completion != RDD::CompletionCapability::Disabled && !s.presentation_only;
}
bool same_native_source(const RDD::NativeCallFact &a, const RDD::NativeCallFact &b) {
	return a.serial == b.serial && a.issue == b.issue && a.error == b.error && a.native_code == b.native_code && a.completion == b.completion && a.completion_serial == b.completion_serial && a.queue_index == b.queue_index && a.present == b.present && a.presentation_only == b.presentation_only && a.source_owner_returned == b.source_owner_returned && a.frame_observer_owned == b.frame_observer_owned;
}
bool same_native_observation(const NativeSourceObservation &a, const NativeSourceObservation &b) {
	return a.state == b.state && a.error == b.error && a.native_code == b.native_code && a.completion_native_code == b.completion_native_code && a.resolved_issue == b.resolved_issue && a.retention_error == b.retention_error && a.completion_error == b.completion_error;
}
} //namespace
Error Registry::production_layout(const GDExtensionProductionCapacityV1 &c, GDExtensionProductionMetadataQuoteV1 &out, uint32_t current_commands, uint32_t workers) {
	if (!production_dto_valid(c) || !c.requests || (c.suboperations && c.requests > c.suboperations) || (c.resources && c.requests > c.resources) || c.resource_uses < c.resources || c.graph_memberships < c.suboperations || c.native_memberships < c.suboperations || c.return_cells < c.resources || c.readbacks > c.suboperations) {
		return ERR_INVALID_PARAMETER;
	}
	// Report counters and the paged graph/native fact index use uint32_t.
	if (uint64_t(c.graph_memberships) + c.native_memberships + c.readbacks + c.return_cells + 2 > UINT32_MAX) {
		return ERR_PARAMETER_RANGE_ERROR;
	}
	// Each reserved request owns its command slice. Its pre-existing RD prefix
	// cannot be shared with another request, even when both observe the same
	// current frame. Keep that prefix once per request in the attachment pool.
	const uint64_t prefixes = uint64_t(current_commands) * c.requests;
	if (prefixes > UINT32_MAX) {
		return ERR_PARAMETER_RANGE_ERROR;
	}
	uint32_t commands = 0, frames = 0;
	Error e = c.graph_memberships ? record_source_slot_bound(c.requests, c.graph_memberships, uint32_t(prefixes), workers, commands, frames) : OK;
	if (e != OK) {
		return e;
	}
	uint64_t bytes = 0;
#define LAYOUT(type, count) \
	if (!add_layout(bytes, count, sizeof(type), alignof(type))) \
	return ERR_PARAMETER_RANGE_ERROR
	LAYOUT(ProductionAttachment, 1);
	// Includes the fixed OBSERVE generation result; use the actual new sizeof.
	LAYOUT(ProductionRequest, c.requests);
	// Includes the full embedded native subscriber, immutable camera sample
	// and existing-source Ref; no request observer heap allocation.
	LAYOUT(ProductionActionCell, c.suboperations);
	LAYOUT(MaterialQualificationState, c.suboperations);
	LAYOUT(ProductionResourceSlot, c.resources);
	LAYOUT(ProductionUseCell, c.resource_uses);
	LAYOUT(ProductionReadbackCell, c.readbacks);
	LAYOUT(ProductionGraphCell, c.graph_memberships);
	LAYOUT(ProductionNativeCell, c.native_memberships);
	LAYOUT(ProductionReturnCell, c.return_cells);
	LAYOUT(ProductionCaptureCell, commands);
	LAYOUT(ProductionCaptureCell, frames);
	LAYOUT(uint8_t, c.retained_payload_bytes);
	LAYOUT(uint8_t, c.readback_bytes);
#undef LAYOUT
	out = { production_dto_abi<GDExtensionProductionMetadataQuoteV1>(), c, bytes, alignof(std::max_align_t), commands, frames, uint64_t(c.return_cells) + 1 }; // One accepted metadata entry credit.
	return OK;
}
Error Registry::production_membership_bound_idle_locked(RenderingDevice &rd, uint32_t graphs, uint32_t workers, uint32_t &out) const {
	out = 0;
	if (!graphs) {
		return OK;
	}
	if (!rd.driver) {
		return ERR_UNAVAILABLE;
	}
	uint32_t post_graph = 0;
	const uint32_t per_graph = rd.driver->qualification_native_call_bound_for_profile_idle(1, workers, 1);
	if (!per_graph || !rd.driver->native_issue_bound(RDD::NativeIssueKind::PREPARE_SEGMENT, 0, post_graph)) {
		return ERR_UNAVAILABLE;
	}
	const uint64_t per_edge = uint64_t(per_graph) + post_graph;
	if (graphs && per_edge > UINT32_MAX / graphs) {
		return ERR_PARAMETER_RANGE_ERROR;
	}
	out = uint32_t(uint64_t(graphs) * per_edge);
	return OK;
}
Error Registry::production_membership_bound_locked(RenderingDevice &rd, uint32_t graphs, uint32_t workers, uint32_t &out) const {
	out = 0;
	if (!graphs) {
		return OK;
	}
	if (!rd.driver) {
		return ERR_UNAVAILABLE;
	}
	// A graph belongs to exactly one main slot, plus only the workers used by
	// its canonical action. The profile includes already committed wrapper
	// records and the pre-graph hidden source. Reserve the second post-graph
	// prepare source explicitly, preserving the original qualification profile.
	uint32_t post_graph = 0;
	if (!rd.driver->native_issue_bound(RDD::NativeIssueKind::PREPARE_SEGMENT, 0, post_graph)) {
		return ERR_UNAVAILABLE;
	}
	const uint32_t per_graph = rd.driver->qualification_native_call_bound_for_profile(1, workers, 1);
	if (!per_graph) {
		uint32_t idle_memberships = 0;
		if (rd.driver->qualification_pending_completion_record_count() > 0 &&
				production_membership_bound_idle_locked(rd, graphs, workers, idle_memberships) == OK) {
			return ERR_BUSY;
		}
		return ERR_UNAVAILABLE;
	}
	const uint64_t per_edge = uint64_t(per_graph) + post_graph;
	if (graphs && per_edge > UINT32_MAX / graphs) {
		uint32_t idle_memberships = 0;
		if (rd.driver->qualification_pending_completion_record_count() > 0 &&
				production_membership_bound_idle_locked(rd, graphs, workers, idle_memberships) == OK) {
			return ERR_BUSY;
		}
		return ERR_PARAMETER_RANGE_ERROR;
	}
	out = uint32_t(uint64_t(graphs) * per_edge);
	return OK;
}
Error Registry::production_device_quote_locked(RenderingDevice &rd, const GDExtensionProductionCapacityV1 &capacity, GDExtensionProductionMetadataQuoteV1 &out, uint32_t worker_bound) {
	if (!rd._thread_safe_.try_lock()) {
		return ERR_BUSY;
	}
	RdUnlock unlock{ rd._thread_safe_ };
	if (!rd.driver || rd.frames.is_empty()) {
		return ERR_UNAVAILABLE;
	}
	const uint32_t current = rd.draw_graph.qualification_command_count();
	GDExtensionProductionMetadataQuoteV1 quote = {};
	Error e = production_layout(capacity, quote, current, rd.transfer_worker_pool_max_size);
	if (e != OK) {
		if (e == ERR_PARAMETER_RANGE_ERROR && current > 0) {
			GDExtensionProductionMetadataQuoteV1 idle_quote = {};
			if (production_layout(capacity, idle_quote, 0, rd.transfer_worker_pool_max_size) == OK) {
				return ERR_BUSY;
			}
		}
		return e;
	}
	const uint32_t effective_workers = MIN(worker_bound == UINT32_MAX ? capacity.resources : worker_bound, rd.transfer_worker_pool_max_size);
	uint32_t memberships = 0;
	e = production_membership_bound_locked(rd, capacity.graph_memberships, effective_workers, memberships);
	if (e != OK) {
		return e;
	}
	if (memberships > capacity.native_memberships) {
		if (rd.driver->qualification_pending_completion_record_count() > 0) {
			uint32_t idle_memberships = 0;
			if (production_membership_bound_idle_locked(rd, capacity.graph_memberships, effective_workers, idle_memberships) == OK &&
					idle_memberships <= capacity.native_memberships) {
				return ERR_BUSY;
			}
		}
		return ERR_PARAMETER_RANGE_ERROR;
	}
	out = quote;
	return OK;
}
// Read-only sizing, never a reservation or source/operation grant. Inputs remain
// synchronous; actual reserve/prepare/append validate the original frozen closure.
GDExtensionDeviceSessionResultV1 Registry::production_request_requirements(GDExtensionProductionAttachmentRefV1 ref, const GDExtensionProductionActionV2 *actions, uint32_t action_count, const GDExtensionProductionResourceV1 *resources, uint32_t resource_count, const GDExtensionProductionUseV1 *uses, uint32_t use_count, const GDExtensionProductionUploadV2 *uploads, uint32_t upload_count, const GDExtensionProductionReadbackSourceV1 *readbacks, uint32_t readback_count, uint32_t binding_count, uint64_t payload_bytes, GDExtensionProductionMetadataQuoteV1 *out) {
	return production_request_requirements_internal(ref, actions, action_count, resources, resource_count, uses, use_count, uploads, upload_count, readbacks, readback_count, binding_count, payload_bytes, nullptr, 0, nullptr, 0, out);
}
GDExtensionDeviceSessionResultV1 Registry::production_request_requirements_v2(GDExtensionProductionAttachmentRefV1 ref, const GDExtensionProductionActionV2 *actions, uint32_t action_count, const GDExtensionProductionResourceV1 *resources, uint32_t resource_count, const GDExtensionProductionUseV1 *uses, uint32_t use_count, const GDExtensionProductionUploadV2 *uploads, uint32_t upload_count, const GDExtensionProductionReadbackSourceV1 *readbacks, uint32_t readback_count, uint32_t binding_count, uint64_t payload_bytes, const GDExtensionProductionOutputDemandInputV1 *outputs, uint32_t output_count, GDExtensionProductionOutputGuardDemandV1 *demands, uint32_t demand_capacity, GDExtensionProductionMetadataQuoteV1 *out) {
	return production_request_requirements_internal(ref, actions, action_count, resources, resource_count, uses, use_count, uploads, upload_count, readbacks, readback_count, binding_count, payload_bytes, outputs, output_count, demands, demand_capacity, out);
}
GDExtensionDeviceSessionResultV1 Registry::production_request_requirements_internal(GDExtensionProductionAttachmentRefV1 ref, const GDExtensionProductionActionV2 *actions, uint32_t action_count, const GDExtensionProductionResourceV1 *resources, uint32_t resource_count, const GDExtensionProductionUseV1 *uses, uint32_t use_count, const GDExtensionProductionUploadV2 *uploads, uint32_t upload_count, const GDExtensionProductionReadbackSourceV1 *readbacks, uint32_t readback_count, uint32_t binding_count, uint64_t payload_bytes, const GDExtensionProductionOutputDemandInputV1 *outputs, uint32_t output_count, GDExtensionProductionOutputGuardDemandV1 *demands, uint32_t demand_capacity, GDExtensionProductionMetadataQuoteV1 *out) {
	if (!aligned(out)) {
		return result(ERR_INVALID_PARAMETER);
	}
	// Validate every address/extent before reading rows. Zero-length spans do
	// not dereference their pointer. Output may not overwrite an input span.
	auto span = [&](auto *p, uint32_t count) {
		using T = std::remove_cv_t<std::remove_pointer_t<decltype(p)>>;
		return !count || (aligned(p) && count <= SIZE_MAX / sizeof(T) && uint64_t(count) * sizeof(T) <= UINTPTR_MAX - uintptr_t(p) && separate(p, size_t(count) * sizeof(T), out, sizeof(*out)));
	};
	if (!span(actions, action_count) || !span(resources, resource_count) || !span(uses, use_count) || !span(uploads, upload_count) || !span(readbacks, readback_count) || !span(outputs, output_count) || !span(demands, output_count) || output_count > demand_capacity || sizeof(*out) > UINTPTR_MAX - uintptr_t(out)) {
		return result(ERR_INVALID_PARAMETER);
	}
	if (output_count) {
		auto demand_separate = [&](auto *p, uint32_t count) {
			using T = std::remove_cv_t<std::remove_pointer_t<decltype(p)>>;
			return !count || separate(p, size_t(count) * sizeof(T), demands, size_t(output_count) * sizeof(*demands));
		};
		if (!demand_separate(actions, action_count) || !demand_separate(resources, resource_count) || !demand_separate(uses, use_count) || !demand_separate(uploads, upload_count) || !demand_separate(readbacks, readback_count) || !demand_separate(outputs, output_count)) {
			return result(ERR_INVALID_PARAMETER);
		}
	}
	Lock lock(*this);
	ProductionAttachment *attachment = nullptr;
	RenderingDevice *rd = nullptr;
	Error error = production_attachment_locked(ref, true, attachment, rd);
	if (error != OK) {
		return result(error);
	}
	const auto &pool = attachment->quote.capacity;
	// Bound both scanning and nested closure work by the accepted finite pool.
	if (output_count > action_count / 3 || action_count > pool.suboperations || resource_count > pool.resources || use_count > pool.resource_uses || readback_count > pool.readbacks || upload_count > action_count || binding_count > pool.resource_uses || payload_bytes > pool.retained_payload_bytes - attachment->scene_prefix_bytes || binding_count > UINT32_MAX - use_count) {
		return result(ERR_PARAMETER_RANGE_ERROR);
	}
	GDExtensionProductionCapacityV1 capacity = {};
	capacity.abi = production_dto_abi<GDExtensionProductionCapacityV1>();
	capacity.requests = 1;
	capacity.suboperations = action_count;
	capacity.resources = resource_count;
	capacity.resource_uses = MAX(resource_count, use_count + binding_count);
	capacity.readbacks = readback_count;
	// Original returns[] is resource-slot indexed, including retained slots.
	capacity.return_cells = resource_count;
	capacity.retained_payload_bytes = payload_bytes;
	for (uint32_t i = 0; i < resource_count; ++i) {
		if (resources[i].resource_kind < GDEXTENSION_PRODUCTION_STORAGE_V1 || resources[i].resource_kind > GDEXTENSION_PRODUCTION_SET_V1 || (!output_count && resources[i].ownership == GDEXTENSION_PRODUCTION_OUTPUT_ALIAS_V1)) {
			return result(ERR_UNAVAILABLE);
		}
	}
	for (uint32_t i = 0; i < use_count; ++i) {
		if (uses[i].resource_slot >= resource_count || !range(uses[i].byte_offset, uses[i].byte_size, resources[uses[i].resource_slot].physical_bytes)) {
			return result(ERR_INVALID_DATA);
		}
	}
	for (uint32_t i = 0; i < action_count; ++i) {
		const auto &action = actions[i];
		if (action.action_ordinal != i || action.source_recipe_reserved || action.first_use > use_count || action.use_count > use_count - action.first_use) {
			return result(ERR_INVALID_DATA);
		}
		const uint32_t max_action_kind = output_count ? static_cast<uint32_t>(GDEXTENSION_PRODUCTION_NATIVE_OUTPUT_V1) : static_cast<uint32_t>(GDEXTENSION_PRODUCTION_READBACK_V1);
		if (action.action_kind < GDEXTENSION_PRODUCTION_DISPATCH_V1 ||
				(action.action_kind > max_action_kind &&
						action.action_kind != GDEXTENSION_PRODUCTION_MATERIAL_QUALIFICATION_V1)) {
			return result(ERR_UNAVAILABLE);
		}
		if (action.action_kind == GDEXTENSION_PRODUCTION_MATERIAL_QUALIFICATION_V1 &&
				(action.physical_unit != UINT32_MAX || action.readback_slot != UINT32_MAX || action.use_count != 0 || action.list_boundary > GDEXTENSION_PRODUCTION_LIST_CLOSE_AFTER_V1)) {
			return result(ERR_INVALID_DATA);
		}
	}
	uint32_t worker_bound = count_max_action_storage_uses(actions, action_count, resources, resource_count, uses);
	if (!rd || !rd->_thread_safe_.try_lock()) {
		return result(ERR_BUSY);
	}
	RdUnlock unlock{ rd->_thread_safe_ };
	if (!rd->driver || rd->frames.is_empty()) {
		return result(ERR_UNAVAILABLE);
	}
	Vector<GDExtensionProductionOutputGuardDemandV1> projected;
	projected.resize(output_count);
	for (uint32_t i = 0; i < output_count; ++i) {
		const auto &input = outputs[i];
		if (input.generation_request.registry_instance != instance || !input.generation_request.handle_serial) {
			return result(ERR_UNAUTHORIZED);
		}
		if (input.acquire_action_ordinal >= input.finalize_action_ordinal || input.finalize_action_ordinal >= input.seal_action_ordinal || input.seal_action_ordinal >= action_count) {
			return result(ERR_INVALID_DATA);
		}
		const uint64_t ordinals[] = { input.acquire_action_ordinal, input.finalize_action_ordinal, input.seal_action_ordinal };
		const uint64_t canonicals[] = { input.acquire_canonical_suboperation, input.finalize_canonical_suboperation, input.seal_canonical_suboperation };
		const uint32_t substeps[] = { input.acquire_source_recipe_substep, input.finalize_source_recipe_substep, input.seal_source_recipe_substep };
		for (uint32_t k = 0; k < 3; ++k) {
			const auto &action = actions[ordinals[k]];
			if (action.action_kind != GDEXTENSION_PRODUCTION_NATIVE_OUTPUT_V1 || action.canonical_suboperation != canonicals[k] || action.source_recipe_substep != substeps[k]) {
				return result(ERR_INVALID_DATA);
			}
		}
		uint32_t occupied_uses = 0;
		for (uint32_t r_idx : attachment->active_request_slots) {
			const auto &live_req = attachment->requests[r_idx];
			if (live_req.serial) {
				occupied_uses += live_req.capacity.resource_uses;
			}
		}
		const uint32_t remaining_pool_uses = pool.resource_uses > occupied_uses ? (pool.resource_uses - occupied_uses) : 0u;
		const uint64_t avail_use_cells = remaining_pool_uses > capacity.resource_uses ? uint64_t(remaining_pool_uses - capacity.resource_uses) : 0ull;
		uint32_t acquire_alias_uses = 0;
		const auto &acquire_action = actions[input.acquire_action_ordinal];
		if (acquire_action.first_use <= use_count && acquire_action.use_count <= use_count - acquire_action.first_use) {
			for (uint32_t u = 0; u < acquire_action.use_count; ++u) {
				const auto &use = uses[acquire_action.first_use + u];
				if (use.resource_slot < resource_count && resources[use.resource_slot].ownership == GDEXTENSION_PRODUCTION_OUTPUT_ALIAS_V1) {
					++acquire_alias_uses;
				}
			}
		}
		error = production_output_demand_locked(*attachment, *rd, input, projected.write[i], avail_use_cells, acquire_alias_uses >= 4u, acquire_alias_uses);
		if (error != OK) {
			return result(error);
		}
		for (uint32_t j = 0; j < i; ++j) {
			const uint64_t a[] = { outputs[i].acquire_action_ordinal, outputs[i].finalize_action_ordinal, outputs[i].seal_action_ordinal };
			const uint64_t b[] = { outputs[j].acquire_action_ordinal, outputs[j].finalize_action_ordinal, outputs[j].seal_action_ordinal };
			for (auto x : a) {
				for (auto y : b) {
					if (x == y) {
						return result(ERR_INVALID_DATA);
					}
				}
			}
		}
		if (projected[i].required_output_use_cells > UINT32_MAX - capacity.resource_uses) {
			return result(ERR_PARAMETER_RANGE_ERROR);
		}
		capacity.resource_uses += projected[i].required_output_use_cells;
	}
	bool uploads_sorted = true;
	for (uint32_t j = 1; j < upload_count; ++j) {
		if (uploads[j].action_ordinal < uploads[j - 1].action_ordinal) {
			uploads_sorted = false;
			break;
		}
	}
	uint32_t upload_cursor = 0;
	uint64_t upload_bytes = 0;
	for (uint32_t i = 0; i < action_count; ++i) {
		const auto &action = actions[i];
		uint32_t graphs = 1;
		if (action.action_kind == GDEXTENSION_PRODUCTION_UPLOAD_V1) {
			const GDExtensionProductionUploadV2 *upload = nullptr;
			if (uploads_sorted) {
				while (upload_cursor < upload_count && uploads[upload_cursor].action_ordinal < i) {
					++upload_cursor;
				}
				while (upload_cursor < upload_count && uploads[upload_cursor].action_ordinal == i) {
					if (upload) {
						return result(ERR_INVALID_DATA);
					}
					upload = &uploads[upload_cursor];
					++upload_cursor;
				}
			} else {
				for (uint32_t j = 0; j < upload_count; ++j) {
					if (uploads[j].action_ordinal == i) {
						if (upload) {
							return result(ERR_INVALID_DATA);
						}
						upload = &uploads[j];
					}
				}
			}
			if (!upload || !production_dto_valid(*upload) || upload->reserved || upload->source_recipe_reserved || upload->canonical_suboperation != action.canonical_suboperation || upload->source_recipe_substep != action.source_recipe_substep || upload->destination_slot >= resource_count || resources[upload->destination_slot].resource_kind != GDEXTENSION_PRODUCTION_STORAGE_V1 || !range(upload->destination_offset, upload->bytes, resources[upload->destination_slot].physical_bytes) || upload->bytes > payload_bytes - upload_bytes) {
				return result(ERR_INVALID_DATA);
			}
			upload_bytes += upload->bytes;
			error = production_staging_graph_bound(upload->bytes, rd->upload_staging_buffers.block_size, graphs);
		} else if (action.action_kind == GDEXTENSION_PRODUCTION_READBACK_V1) {
			if (action.readback_slot >= readback_count) {
				return result(ERR_INVALID_DATA);
			}
			const auto &readback = readbacks[action.readback_slot];
			if (readback.copy_action_ordinal != i || readback.resource_slot >= resource_count || resources[readback.resource_slot].resource_kind != GDEXTENSION_PRODUCTION_STORAGE_V1 || !range(readback.byte_offset, readback.byte_size, resources[readback.resource_slot].physical_bytes) || readback.byte_size > UINT64_MAX - capacity.readback_bytes) {
				return result(ERR_INVALID_DATA);
			}
			capacity.readback_bytes += readback.byte_size;
			error = production_readback_graph_bound(readback.byte_size, rd->download_staging_buffers.block_size, graphs);
		}
		if (action.action_kind == GDEXTENSION_PRODUCTION_MATERIAL_QUALIFICATION_V1) {
			graphs = 4;
			const uint64_t avail_payload = pool.retained_payload_bytes - attachment->scene_prefix_bytes;
			if (MaterialQualificationState::MQ_RETAINED_RESULT_BYTES > avail_payload - capacity.retained_payload_bytes) {
				return result(ERR_PARAMETER_RANGE_ERROR);
			}
			capacity.retained_payload_bytes += MaterialQualificationState::MQ_RETAINED_RESULT_BYTES;
		}
		if (action.action_kind == GDEXTENSION_PRODUCTION_NATIVE_OUTPUT_V1) {
			bool found = false;
			for (uint32_t j = 0; j < output_count; ++j) {
				if (outputs[j].acquire_action_ordinal == i) {
					graphs = 0;
					found = true;
				}
				if (outputs[j].finalize_action_ordinal == i) {
					projected.write[j].prefix_graphs = capacity.graph_memberships;
					graphs = projected[j].guard_graphs;
					found = true;
				}
				if (outputs[j].seal_action_ordinal == i) {
					graphs = projected[j].read_graphs;
					found = true;
				}
			}
			if (!found) {
				return result(ERR_INVALID_DATA);
			}
		}
		if (error != OK || graphs > UINT32_MAX - capacity.graph_memberships) {
			return result(error == OK ? ERR_PARAMETER_RANGE_ERROR : error);
		}
		capacity.graph_memberships += graphs;
	}
	// Reject orphan upload/readback rows, including repeated readback slots.
	for (uint32_t i = 0; i < upload_count; ++i) {
		if (uploads[i].action_ordinal >= action_count || actions[uint32_t(uploads[i].action_ordinal)].action_kind != GDEXTENSION_PRODUCTION_UPLOAD_V1) {
			return result(ERR_INVALID_DATA);
		}
	}
	for (uint32_t i = 0; i < readback_count; ++i) {
		if (readbacks[i].copy_action_ordinal >= action_count || actions[uint32_t(readbacks[i].copy_action_ordinal)].action_kind != GDEXTENSION_PRODUCTION_READBACK_V1 || actions[uint32_t(readbacks[i].copy_action_ordinal)].readback_slot != i) {
			return result(ERR_INVALID_DATA);
		}
	}
	worker_bound = output_count ? rd->transfer_worker_pool_max_size : MIN(worker_bound, rd->transfer_worker_pool_max_size);
	error = production_membership_bound_locked(*rd, capacity.graph_memberships, worker_bound, capacity.native_memberships);
	if (error != OK) {
		return result(error);
	}
	const uint32_t current_commands = rd->draw_graph.qualification_command_count();
	GDExtensionProductionMetadataQuoteV1 quote = {};
	// Use the existing command arena layout (max workers), matching reserve.
	error = production_layout(capacity, quote, current_commands, rd->transfer_worker_pool_max_size);
	if (error != OK || !capacity_fits(capacity, pool)) {
		const bool has_transient = current_commands > 0 || (rd->driver && rd->driver->qualification_pending_completion_record_count() > 0);
		if (has_transient && (error == OK || error == ERR_PARAMETER_RANGE_ERROR)) {
			GDExtensionProductionCapacityV1 idle_capacity = capacity;
			GDExtensionProductionMetadataQuoteV1 idle_quote = {};
			if (production_membership_bound_idle_locked(*rd, idle_capacity.graph_memberships, worker_bound, idle_capacity.native_memberships) == OK &&
					capacity_fits(idle_capacity, pool) &&
					production_layout(idle_capacity, idle_quote, 0, rd->transfer_worker_pool_max_size) == OK) {
				return result(ERR_BUSY);
			}
		}
		return result(error == OK ? ERR_PARAMETER_RANGE_ERROR : error);
	}
	for (uint32_t i = 0; i < output_count; ++i) {
		auto &demand = projected.write[i];
		demand.total_graphs = capacity.graph_memberships;
		demand.suffix_graphs = capacity.graph_memberships - demand.prefix_graphs - demand.guard_graphs;
		demand.total_native_memberships = capacity.native_memberships;
		demands[i] = demand;
	}
	*out = quote;
	return result(OK);
}
Error Registry::production_installation_locked(GDExtensionDeviceExitSceneReadyContextRef frame, GDExtensionProducerRegistrationRefV1 producer, GDExtensionDeviceRegistryContextRef context, GDExtensionOriginalDeviceSessionRef session, uint32_t &library, uint32_t &device, HolderRetirement *&holder) {
	View *view = nullptr;
	Error e = resolve_borrow_locked(frame.registry_instance, frame.handle_serial, ViewDomain::SCENE_READY, view);
	if (e != OK) {
		return e;
	}
	library = view->record;
	auto &record = records[library];
	const auto *current = RegistrationContext::current;
	if (!current || !current->reference || current->reference->registry != this || current->reference->slot != library || !current->admitted || current->ack || current->level_phase != LevelPhase::SCENE_READY || record.scene_ready_state != Record::SceneReadyState::IN_FRAME || record.owner_thread != Thread::get_caller_id()) {
		return ERR_UNAUTHORIZED;
	}
	if (!record.attached || record.quiescing || record.close_started || record.close_error != OK || record.guard_enrollment != GuardEnrollment::QUALIFIED) {
		return ERR_UNAVAILABLE;
	}
	if (record.scene_ready_flavor == Record::SceneReadyFlavor::V2 && (!(record.scene_install_plan.selected_features & GDEXTENSION_SCENE_INSTALL_RD_PAIR_V2) || !scene_install_plan_matches_locked(record))) {
		return ERR_UNAVAILABLE;
	}
	uint32_t producer_view = INVALID_SLOT;
	e = producer_view_locked(producer, producer_view);
	if (e != OK) {
		return e;
	}
	if (views[producer_view].record != library || !record.producer_attachment_identity || !record.producer_registration_serial) {
		return ERR_UNAUTHORIZED;
	}
	DeviceRef *c = nullptr, *s = nullptr;
	e = device_ref_locked(context.registry_instance, context.handle_serial, false, c);
	if (e != OK) {
		return e;
	}
	e = device_ref_locked(session.registry_instance, session.handle_serial, true, s);
	if (e != OK) {
		return e;
	}
	if (c->library != library || s->library != library || c->device != s->device) {
		return ERR_UNAUTHORIZED;
	}
	device = c->device;
	auto &d = device_records[device];
	auto *rd = Object::cast_to<RenderingDevice>(d.object);
	// Physical main-device comparison is independent of qualification_main.
	if (!d.live || !d.epoch || !d.session || !rd || rd != RenderingDevice::get_singleton() || !rd->is_main_instance || d.execution_thread != rd->render_thread_id || rd->production_finalization_started.load(std::memory_order_acquire) || rd->native_finalization_returned) {
		return ERR_UNAVAILABLE;
	}
	if (!(live_services & (1u << 5))) {
		return ERR_UNAVAILABLE;
	}
	Registry *entity_owner = rd->production_entity_registry.load(std::memory_order_acquire);
	if (entity_owner && entity_owner != this) {
		return ERR_UNAUTHORIZED;
	}
	holder = nullptr;
	for (auto *h = record.holders; h; h = h->record_next) {
		if (!h->typed_code_hold || h->pending || h->handle_serial != record.producer_code_holder || h->generation != record.snapshot.library_generation || h->acquired_thread != record.owner_thread) {
			continue;
		}
		const auto &scene = record.levels[GDEXTENSION_INITIALIZATION_SCENE];
		if (!scene.initialized || scene.finalized) {
			continue;
		}
		// The original Host currently acquires its SCENE USER terminal hold.
		// Either original action is valid only with its own declared RD service.
		for (const auto *action : { &scene.user_action, &scene.binding_action }) {
			if (action->serial && h->terminal_action == action->serial && !action->returned &&
					action->generation == h->generation && action->owner_thread == record.owner_thread &&
					action->level == GDEXTENSION_INITIALIZATION_SCENE &&
					action->kind == (action == &scene.user_action ? TerminalActionKind::LEVEL_USER : TerminalActionKind::LEVEL_BINDING) &&
					(action->services & (1u << 5)) &&
					action->wrapper && action->wrapper == record.original_initialization.deinitialize &&
					action->userdata == record.original_initialization.userdata) {
				holder = h;
			}
		}
	}
	return holder ? OK : ERR_UNAUTHORIZED;
}
GDExtensionDeviceSessionResultV1 Registry::production_quote(const GDExtensionDeviceExitAbi *a, GDExtensionDeviceExitSceneReadyContextRef frame, GDExtensionProducerRegistrationRefV1 producer, GDExtensionDeviceRegistryContextRef context, GDExtensionOriginalDeviceSessionRef session, const GDExtensionProductionCapacityV1 *capacity, GDExtensionProductionMetadataQuoteV1 *out) {
	if (!aligned(a) || !abi(*a) || !aligned(capacity) || !aligned(out)) {
		return result(ERR_INVALID_PARAMETER, 2);
	}
	// SceneReady's synchronous main-owner Engine stack keeps the original
	// main RD Object alive. Take RD before Registry so a concurrent RD owner
	// can finish its Registry work; never wait for RD while holding Registry.
	// This TLS filter is only a lifetime/lock-order preflight. The original
	// installation check below remains the authority for every input.
	RenderingDevice *locked_main_rd = nullptr;
	std::optional<MutexLock<Mutex>> main_rd_lock;
	const auto *current = RegistrationContext::current;
	if (Thread::is_main_thread() && current && current->reference &&
			current->reference->registry == this && current->admitted && !current->ack &&
			current->level_phase == LevelPhase::SCENE_READY) {
		locked_main_rd = RenderingDevice::get_singleton();
		if (locked_main_rd) {
			main_rd_lock.emplace(locked_main_rd->_thread_safe_);
		}
	}
	// Other original owner-thread paths retain their nonblocking contract.
	Lock lock(*this);
	uint32_t library = 0, device = 0;
	HolderRetirement *holder = nullptr;
	Error e = production_installation_locked(frame, producer, context, session, library, device, holder);
	if (e != OK) {
		return result(e, 16);
	}
	if (locked_main_rd && device_records[device].object != locked_main_rd) {
		return result(ERR_UNAVAILABLE, 16);
	}
	GDExtensionProductionMetadataQuoteV1 quote = {};
	e = production_device_quote_locked(*Object::cast_to<RenderingDevice>(device_records[device].object), *capacity, quote);
	if (e != OK) {
		return result(e, 19);
	}
	*out = quote;
	return result(OK);
}
struct ProductionRequestLoc {
	uint32_t attachment_slot = UINT32_MAX;
	uint32_t request_index = UINT32_MAX;
};

struct ProductionSerialIndex {
	HashMap<uint64_t, uint32_t> attachment_slot_by_serial;
	HashMap<uint64_t, ProductionRequestLoc> request_loc_by_serial;
	LocalVector<uint32_t> active_attachment_slots;
	void track_attachment_slot(uint32_t p_slot) {
		for (uint32_t i = 0; i < active_attachment_slots.size(); ++i) {
			if (active_attachment_slots[i] == p_slot) {
				return;
			}
			if (active_attachment_slots[i] > p_slot) {
				active_attachment_slots.insert(i, p_slot);
				return;
			}
		}
		active_attachment_slots.push_back(p_slot);
	}
	void untrack_attachment_slot(uint32_t p_slot) {
		for (uint32_t i = 0; i < active_attachment_slots.size(); ++i) {
			if (active_attachment_slots[i] == p_slot) {
				active_attachment_slots.remove_at(i);
				return;
			}
		}
	}
};

static HashMap<const Registry *, ProductionSerialIndex> &production_non_singleton_serial_indices() {
	static HashMap<const Registry *, ProductionSerialIndex> map;
	return map;
}

static ProductionSerialIndex &production_serial_index_for(const Registry &p_registry) {
	static ProductionSerialIndex singleton_index;
	if (&p_registry == &Registry::get_singleton()) {
		return singleton_index;
	}
	return production_non_singleton_serial_indices()[&p_registry];
}

static ProductionSerialIndex *production_serial_index_find(const Registry &p_registry) {
	if (&p_registry == &Registry::get_singleton()) {
		return &production_serial_index_for(p_registry);
	}
	return production_non_singleton_serial_indices().getptr(&p_registry);
}

static void production_serial_index_prune_if_empty(const Registry &p_registry) {
	if (&p_registry == &Registry::get_singleton()) {
		return;
	}
	auto &map = production_non_singleton_serial_indices();
	if (ProductionSerialIndex *idx = map.getptr(&p_registry)) {
		if (idx->attachment_slot_by_serial.is_empty() && idx->request_loc_by_serial.is_empty() && idx->active_attachment_slots.is_empty()) {
			map.erase(&p_registry);
		}
	}
}

bool production_serial_index_has_attachment(const Registry &p_registry, uint64_t p_serial) {
	const ProductionSerialIndex *idx = production_serial_index_find(p_registry);
	return idx && idx->attachment_slot_by_serial.has(p_serial);
}

bool production_serial_index_has_request(const Registry &p_registry, uint64_t p_serial) {
	const ProductionSerialIndex *idx = production_serial_index_find(p_registry);
	return idx && idx->request_loc_by_serial.has(p_serial);
}

uint32_t production_serial_index_attachment_count(const Registry &p_registry) {
	const ProductionSerialIndex *idx = production_serial_index_find(p_registry);
	return idx ? idx->attachment_slot_by_serial.size() : 0u;
}

uint32_t production_serial_index_request_count(const Registry &p_registry) {
	const ProductionSerialIndex *idx = production_serial_index_find(p_registry);
	return idx ? idx->request_loc_by_serial.size() : 0u;
}

const LocalVector<uint32_t> *production_active_attachment_slots(const Registry &p_registry) {
	const ProductionSerialIndex *idx = production_serial_index_find(p_registry);
	return (idx && !idx->active_attachment_slots.is_empty()) ? &idx->active_attachment_slots : nullptr;
}

bool production_serial_index_lookup_attachment_slot(const Registry &p_registry, uint64_t p_serial, uint32_t &r_slot) {
	r_slot = UINT32_MAX;
	if (!p_serial) {
		return false;
	}
	const ProductionSerialIndex *idx = production_serial_index_find(p_registry);
	if (!idx) {
		return false;
	}
	const uint32_t *slot = idx->attachment_slot_by_serial.getptr(p_serial);
	if (!slot) {
		return false;
	}
	r_slot = *slot;
	return true;
}

bool production_serial_index_lookup_request(const Registry &p_registry, uint64_t p_serial, uint32_t &r_attachment_slot, uint32_t &r_request_index) {
	r_attachment_slot = UINT32_MAX;
	r_request_index = UINT32_MAX;
	if (!p_serial) {
		return false;
	}
	const ProductionSerialIndex *idx = production_serial_index_find(p_registry);
	if (!idx) {
		return false;
	}
	const ProductionRequestLoc *loc = idx->request_loc_by_serial.getptr(p_serial);
	if (!loc) {
		return false;
	}
	r_attachment_slot = loc->attachment_slot;
	r_request_index = loc->request_index;
	return true;
}

GDExtensionDeviceSessionResultV1 Registry::production_accept(const GDExtensionDeviceExitAbi *a, GDExtensionDeviceExitSceneReadyContextRef frame, GDExtensionProducerRegistrationRefV1 producer, GDExtensionDeviceRegistryContextRef context, GDExtensionOriginalDeviceSessionRef session, GDExtensionDeviceExitLibraryCodeHoldRef code, const GDExtensionProductionMetadataQuoteV1 *input, GDExtensionProductionAttachmentRefV1 *out, GDExtensionProductionInstallationReportV1 *report) {
	if (!aligned(a) || !abi(*a) || !aligned(input) || !production_dto_valid(*input) || !aligned(out) || !aligned(report) || !separate(out, sizeof(*out), report, sizeof(*report)) || out->registry_instance || out->handle_serial) {
		return result(ERR_INVALID_PARAMETER, 2);
	}
	// SceneReady's synchronous main-owner Engine stack keeps the original
	// main RD Object alive. Take RD before Registry so a concurrent RD owner
	// can finish its Registry work; never wait for RD while holding Registry.
	// This TLS filter is only a lifetime/lock-order preflight. The original
	// installation check below remains the authority for every input.
	RenderingDevice *locked_main_rd = nullptr;
	std::optional<MutexLock<Mutex>> main_rd_lock;
	const auto *current = RegistrationContext::current;
	if (Thread::is_main_thread() && current && current->reference &&
			current->reference->registry == this && current->admitted && !current->ack &&
			current->level_phase == LevelPhase::SCENE_READY) {
		locked_main_rd = RenderingDevice::get_singleton();
		if (locked_main_rd) {
			main_rd_lock.emplace(locked_main_rd->_thread_safe_);
		}
	}
	// Other original owner-thread paths retain their nonblocking contract.
	Lock lock(*this);
	uint32_t library = 0, device = 0;
	HolderRetirement *holder = nullptr;
	Error e = production_installation_locked(frame, producer, context, session, library, device, holder);
	if (e != OK) {
		return result(e, 16);
	}
	if (locked_main_rd && device_records[device].object != locked_main_rd) {
		return result(ERR_UNAVAILABLE, 16);
	}
	if (code.registry_instance != instance || code.handle_serial != holder->handle_serial) {
		return result(ERR_UNAUTHORIZED, 16);
	}
	GDExtensionProductionMetadataQuoteV1 quote = {};
	e = production_device_quote_locked(*Object::cast_to<RenderingDevice>(device_records[device].object), input->capacity, quote);
	if (e != OK) {
		return result(e, 19);
	}
	if (input->allocation_bytes != quote.allocation_bytes || input->allocation_alignment != quote.allocation_alignment || input->graph_slots != quote.graph_slots || input->graph_frames != quote.graph_frames || input->cleanup_slots != quote.cleanup_slots) {
		return result(ERR_INVALID_DATA, 19);
	}
	uint32_t slot = INVALID_SLOT;
	for (uint32_t i = 0; i < RECORD_CAPACITY; ++i) {
		if (production_attachments[i] && production_attachments[i]->library == library && production_attachments[i]->device == device) {
			return result(ERR_ALREADY_IN_USE, 16);
		}
		if (slot == INVALID_SLOT && !production_attachments[i]) {
			slot = i;
		}
	}
	auto &record = records[library];
	auto &d = device_records[device];
	if (slot == INVALID_SLOT || production_serials.exhausted || frame_serials.exhausted || record.private_refs >= private_limit || d.refs == UINT32_MAX || holder->production_children == UINT32_MAX || quote.cleanup_slots > UINT32_MAX - record.cleanup_reservations || uint64_t(record.active_callbacks) + record.cleanup_reservations + quote.cleanup_slots > UINT32_MAX || quote.cleanup_slots > UINT32_MAX - record.cleanup_by_phase[uint8_t(CleanupPhase::BINDING)]) {
		return result(ERR_PARAMETER_RANGE_ERROR, 19);
	}
	// Allocate demand-paged anonymous virtual memory (mmap on macOS/Linux, calloc
	// fallback elsewhere) so large contiguous production arenas do not pre-fault
	// RSS or bloat DefaultMallocZone Malloc Large. When the ProductionNativeCell
	// pool is >= 1 MiB (e.g. ~750 MiB mobile / ~1.5 GiB desktop), omit it from
	// the upfront boot mmap and allocate each request's exact native_memberships
	// slice on demand during production_reserve (freed immediately on release),
	// reclaiming ~80% of boot VA while preserving quote.allocation_bytes & ABI.
	const bool lazy_natives = (uint64_t(quote.capacity.native_memberships) * sizeof(ProductionNativeCell)) >= (1ull << 20);
	uint64_t arena_alloc_bytes = quote.allocation_bytes;
	if (lazy_natives) {
		uint64_t layout_bytes = 0;
		auto add_actual = [&](auto *type, uint64_t count) {
			using T = std::remove_pointer_t<decltype(type)>;
			add_layout(layout_bytes, count, sizeof(T), alignof(T));
		};
		add_actual(static_cast<ProductionAttachment *>(nullptr), 1);
		add_actual(static_cast<ProductionRequest *>(nullptr), quote.capacity.requests);
		add_actual(static_cast<ProductionActionCell *>(nullptr), quote.capacity.suboperations);
		add_actual(static_cast<MaterialQualificationState *>(nullptr), quote.capacity.suboperations);
		add_actual(static_cast<ProductionResourceSlot *>(nullptr), quote.capacity.resources);
		add_actual(static_cast<ProductionUseCell *>(nullptr), quote.capacity.resource_uses);
		add_actual(static_cast<ProductionReadbackCell *>(nullptr), quote.capacity.readbacks);
		add_actual(static_cast<ProductionGraphCell *>(nullptr), quote.capacity.graph_memberships);
		add_actual(static_cast<ProductionReturnCell *>(nullptr), quote.capacity.return_cells);
		add_actual(static_cast<ProductionCaptureCell *>(nullptr), quote.graph_slots);
		add_actual(static_cast<ProductionCaptureCell *>(nullptr), quote.graph_frames);
		add_actual(static_cast<uint8_t *>(nullptr), quote.capacity.retained_payload_bytes);
		add_actual(static_cast<uint8_t *>(nullptr), quote.capacity.readback_bytes);
		arena_alloc_bytes = layout_bytes;
	}
	size_t arena_mmap_bytes = 0;
	void *arena = alloc_production_arena(size_t(arena_alloc_bytes), arena_mmap_bytes);
	if (!arena) {
		return result(ERR_OUT_OF_MEMORY, 19);
	}
	uint64_t offset = 0;
	auto reserve_lazy = [&](auto *type, uint64_t count) {
		using T = std::remove_pointer_t<decltype(type)>;
		offset += (alignof(T) - offset % alignof(T)) % alignof(T);
		T *p = reinterpret_cast<T *>(static_cast<uint8_t *>(arena) + offset);
		offset += count * sizeof(T);
		return p;
	};
	auto allocate_eager = [&](auto *type, uint64_t count) {
		using T = std::remove_pointer_t<decltype(type)>;
		T *p = reserve_lazy(type, count);
		for (uint64_t i = 0; i < count; ++i) {
			new (&p[i]) T();
		}
		return p;
	};
	auto *attachment = allocate_eager(static_cast<ProductionAttachment *>(nullptr), 1);
	attachment->requests = allocate_eager(static_cast<ProductionRequest *>(nullptr), quote.capacity.requests);
	attachment->actions = reserve_lazy(static_cast<ProductionActionCell *>(nullptr), quote.capacity.suboperations);
	attachment->material_qualifications = reserve_lazy(static_cast<MaterialQualificationState *>(nullptr), quote.capacity.suboperations);
	attachment->resources = reserve_lazy(static_cast<ProductionResourceSlot *>(nullptr), quote.capacity.resources);
	attachment->uses = reserve_lazy(static_cast<ProductionUseCell *>(nullptr), quote.capacity.resource_uses);
	attachment->readbacks = reserve_lazy(static_cast<ProductionReadbackCell *>(nullptr), quote.capacity.readbacks);
	attachment->graphs = reserve_lazy(static_cast<ProductionGraphCell *>(nullptr), quote.capacity.graph_memberships);
	attachment->natives_lazy = lazy_natives;
	attachment->natives = lazy_natives ? nullptr : reserve_lazy(static_cast<ProductionNativeCell *>(nullptr), quote.capacity.native_memberships);
	attachment->returns = reserve_lazy(static_cast<ProductionReturnCell *>(nullptr), quote.capacity.return_cells);
	attachment->commands = reserve_lazy(static_cast<ProductionCaptureCell *>(nullptr), quote.graph_slots);
	attachment->frames = reserve_lazy(static_cast<ProductionCaptureCell *>(nullptr), quote.graph_frames);
	attachment->payload = reserve_lazy(static_cast<uint8_t *>(nullptr), quote.capacity.retained_payload_bytes);
	attachment->readback_bytes = reserve_lazy(static_cast<uint8_t *>(nullptr), quote.capacity.readback_bytes);
	CRASH_COND(offset != arena_alloc_bytes);
	production_serials.take(attachment->serial);
	attachment->library = library;
	attachment->device = device;
	attachment->epoch = d.epoch;
	attachment->producer_serial = record.producer_registration_serial;
	attachment->library_generation = record.snapshot.library_generation;
	attachment->holder = holder;
	attachment->metadata_reference = RecordRef(this, library);
	CRASH_COND(!frame_serials.take(attachment->metadata_frame));
	attachment->quote = quote;
	attachment->arena = arena;
	attachment->arena_mmap_bytes = arena_mmap_bytes;
	attachment->held_device = Object::cast_to<RenderingDevice>(d.object);
	attachment->terminal_action = holder->terminal_action;
	attachment->entity_next = attachment->held_device->production_entity_holds;
	if (attachment->entity_next) {
		attachment->entity_next->entity_previous = attachment;
	}
	attachment->held_device->production_entity_holds = attachment;
	attachment->held_device->production_entity_registry.store(this, std::memory_order_release);
	++record.private_refs;
	++d.refs;
	++holder->production_children;
	record.cleanup_reservations += uint32_t(quote.cleanup_slots);
	record.cleanup_by_phase[uint8_t(CleanupPhase::BINDING)] += uint32_t(quote.cleanup_slots);
	record.last_attachment_serial = attachment->serial;
	attachment->registry_slot = slot;
	production_attachments[slot] = attachment;
	ProductionSerialIndex &serial_index = production_serial_index_for(*this);
	serial_index.attachment_slot_by_serial[attachment->serial] = slot;
	serial_index.track_attachment_slot(slot);
	*out = { instance, attachment->serial };
	*report = { production_dto_abi<GDExtensionProductionInstallationReportV1>(), GDEXTENSION_PRODUCTION_INSTALL_ACCEPTED_V1, 0, quote.allocation_bytes, 0, result(OK) };
	return result(OK);
}
Error Registry::production_attachment_locked(GDExtensionProductionAttachmentRefV1 ref, bool admit, ProductionAttachment *&out, RenderingDevice *&rd, StringName *detail) {
	if (detail) {
		*detail = StringName();
	}
	auto fail = [&](Error error, const char *cause) {
		if (detail) {
			*detail = StringName(cause);
		}
		return error;
	};
	out = nullptr;
	rd = nullptr;
	if (ref.registry_instance != instance || !ref.handle_serial) {
		return fail(ERR_INVALID_DATA, "WrongOwner");
	}
	ProductionAttachment *a = nullptr;
	ProductionSerialIndex *idx = production_serial_index_find(*this);
	if (idx) {
		if (const uint32_t *slot = idx->attachment_slot_by_serial.getptr(ref.handle_serial)) {
			if (*slot < RECORD_CAPACITY && production_attachments[*slot] && production_attachments[*slot]->serial == ref.handle_serial) {
				a = production_attachments[*slot];
			} else {
				idx->attachment_slot_by_serial.erase(ref.handle_serial);
			}
		}
	}
	if (!a) {
		for (auto *candidate : production_attachments) {
			if (candidate && candidate->serial == ref.handle_serial) {
				a = candidate;
				break;
			}
		}
	}
	if (!a) {
		return fail(ERR_DOES_NOT_EXIST, "WrongOwner");
	}
	auto &r = records[a->library];
	auto &d = device_records[a->device];
	if (!r.occupied || r.snapshot.library_generation != a->library_generation || r.producer_registration_serial != a->producer_serial || !a->holder || a->holder->pending || a->holder->generation != a->library_generation || a->holder->handle_serial != r.producer_code_holder || !r.producer_attachment_identity) {
		return fail(ERR_INVALID_DATA, "WrongOwner");
	}
	if (r.owner_thread != Thread::get_caller_id()) {
		return fail(ERR_UNAUTHORIZED, "WrongOwner");
	}
	if (admit && is_production_metadata_entry()) {
		return fail(ERR_UNAUTHORIZED, "WrongOwner");
	}
	if (admit && (a->closing || !r.attached || r.quiescing || r.close_started || r.close_error != OK || r.guard_enrollment != GuardEnrollment::QUALIFIED)) {
		return fail(ERR_BUSY, "Revoked");
	}
	if (d.epoch != a->epoch) {
		return fail(ERR_INVALID_DATA, "WrongDevice");
	}
	rd = Object::cast_to<RenderingDevice>(d.object);
	if (admit && (!d.live || !rd || rd != RenderingDevice::get_singleton() || !rd->is_main_instance)) {
		return fail(ERR_UNAVAILABLE, "WrongDevice");
	}
	if (admit && rd->production_finalization_started.load(std::memory_order_acquire)) {
		return fail(ERR_BUSY, "Revoked");
	}
	out = a;
	return OK;
}
Error Registry::production_request_locked(GDExtensionProductionRequestRefV1 ref, bool admit, ProductionRequest *&out, RenderingDevice *&rd, bool p_allow_static_sealed, StringName *detail) {
	if (detail) {
		*detail = StringName();
	}
	auto fail = [&](Error error, const char *cause) {
		if (detail) {
			*detail = StringName(cause);
		}
		return error;
	};
	out = nullptr;
	rd = nullptr;
	if (ref.registry_instance != instance || !ref.handle_serial) {
		return fail(ERR_INVALID_DATA, "WrongOwner");
	}
	auto validate_match = [&](ProductionAttachment *a, ProductionRequest &r) -> Error {
		ProductionAttachment *checked = nullptr;
		Error e = production_attachment_locked({ instance, a->serial }, admit, checked, rd, detail);
		if (e != OK) {
			return e;
		}
		if (checked != a || r.attachment != a || (admit && (r.cancelled || r.release_started || (r.native_static_sealed && !r.frozen && !p_allow_static_sealed) || r.continuation_inflight || r.control.state != ProductionControlState::OWNER_CONSUMED))) {
			return fail(ERR_BUSY, (checked != a || r.attachment != a) ? "WrongOwner" : "Revoked");
		}
		out = &r;
		return OK;
	};
	ProductionSerialIndex *idx = production_serial_index_find(*this);
	if (idx) {
		if (const ProductionRequestLoc *loc = idx->request_loc_by_serial.getptr(ref.handle_serial)) {
			if (loc->attachment_slot < RECORD_CAPACITY) {
				ProductionAttachment *cand_att = production_attachments[loc->attachment_slot];
				if (cand_att && cand_att->requests && loc->request_index < cand_att->quote.capacity.requests) {
					ProductionRequest &cand_req = cand_att->requests[loc->request_index];
					if (cand_req.serial == ref.handle_serial && cand_req.attachment == cand_att) {
						return validate_match(cand_att, cand_req);
					}
				}
			}
			idx->request_loc_by_serial.erase(ref.handle_serial);
		}
	}
	bool has_live_indexed_attachment = false;
	if (idx) {
		for (const KeyValue<uint64_t, uint32_t> &kv : idx->attachment_slot_by_serial) {
			if (kv.value < RECORD_CAPACITY && production_attachments[kv.value] && production_attachments[kv.value]->serial == kv.key) {
				has_live_indexed_attachment = true;
				break;
			}
		}
	}
	if (!has_live_indexed_attachment) {
		for (auto *a : production_attachments) {
			if (!a) {
				continue;
			}
			for (uint32_t i = 0; i < a->quote.capacity.requests; ++i) {
				auto &r = a->requests[i];
				if (r.serial != ref.handle_serial) {
					continue;
				}
				return validate_match(a, r);
			}
		}
	}
	return fail(ERR_DOES_NOT_EXIST, "WrongOwner");
}
Error Registry::production_resource_slot_locked(ProductionRequest &r, uint32_t index, ProductionResourceSlot *&out) {
	out = nullptr;
	if (index >= r.resource_count || !r.serial || !r.attachment) {
		return ERR_INVALID_PARAMETER;
	}
	auto &cell = r.resources[index];
	if (cell.request != &r || cell.request_serial != r.serial) {
		return ERR_INVALID_DATA;
	}
	out = &cell;
	return OK;
}
GDExtensionDeviceSessionResultV1 Registry::production_open(GDExtensionDeviceExitSceneReadyContextRef frame, GDExtensionProductionAttachmentRefV1 ref) {
	Lock lock(*this);
	ProductionAttachment *a = nullptr;
	RenderingDevice *rd = nullptr;
	Error e = production_attachment_locked(ref, true, a, rd);
	if (e != OK) {
		return result(e, 16);
	}
	View *view = nullptr;
	e = resolve_borrow_locked(frame.registry_instance, frame.handle_serial, ViewDomain::SCENE_READY, view);
	if (e != OK) {
		return result(e, 14);
	}
	if (view->record != a->library || !RegistrationContext::current || RegistrationContext::current->level_phase != LevelPhase::SCENE_READY || records[a->library].scene_ready_state != Record::SceneReadyState::IN_FRAME) {
		return result(ERR_UNAUTHORIZED, 14);
	}
	if (!a->record_receiver) {
		return result(ERR_UNAVAILABLE, GDEXTENSION_DEVICE_SESSION_REASON_NATIVE_UNSUPPORTED_V1);
	}
	// This opens only the installed native transport. The original logical
	// operation and Runtime record window remain the receiver owner's duty.
	a->opened = true;
	a->metadata_pending = a->metadata_receiver != nullptr;
	return result(OK);
}
Error Registry::production_reserve_metadata_locked(ProductionAttachment &a, const GDExtensionProductionOperationV1 &op, const GDExtensionProductionCapacityV1 &c, const GDExtensionProductionActionV1 *actions, uint32_t action_count, const GDExtensionProductionResourceV1 *resources, uint32_t resource_count, const GDExtensionProductionUseV1 *uses, uint32_t use_count, const GDExtensionProductionReadbackV1 *readbacks, uint32_t readback_count, ProductionRequest *&out) {
	return production_reserve_metadata_rows_locked(a, op, c, { actions, nullptr }, action_count, resources, resource_count, uses, use_count, { readbacks, nullptr, op.canonical_begin }, readback_count, out, 1);
}
Error Registry::production_reserve_metadata_rows_locked(ProductionAttachment &a, const GDExtensionProductionOperationV1 &op, const GDExtensionProductionCapacityV1 &c, const ProductionActionRows &actions, uint32_t action_count, const GDExtensionProductionResourceV1 *resources, uint32_t resource_count, const GDExtensionProductionUseV1 *uses, uint32_t use_count, const ProductionReadbackRows &readbacks, uint32_t readback_count, ProductionRequest *&out, uint32_t contract_version) {
	out = nullptr;
	// The private staging caller must already have authenticated this actual
	// attachment. This method stores associations; it does not import B's scope.
	ProductionAttachment *checked = nullptr;
	RenderingDevice *rd = nullptr;
	Error e = production_attachment_locked({ instance, a.serial }, true, checked, rd);
	if (e != OK || checked != &a) {
		return e == OK ? ERR_INVALID_DATA : e;
	}
	if (contract_version == 1 && (!c.suboperations || !c.resources)) {
		return ERR_INVALID_PARAMETER;
	}
	GDExtensionProductionMetadataQuoteV1 unused = {};
	e = production_layout(c, unused);
	if (e != OK) {
		return e;
	}
	if (!production_dto_valid(c) || c.requests != 1 || !capacity_fits(c, a.quote.capacity) || !production_dto_valid(op) || !op.owner_request_nonce || !op.record_generation || op.canonical_end <= op.canonical_begin || (action_count && !actions.aligned()) || (resource_count && !aligned(resources)) || (use_count && !aligned(uses)) || (readback_count && !readbacks.aligned()) || (contract_version == 1 && (!action_count || !resource_count || op.canonical_end - op.canonical_begin != action_count)) || (contract_version != 1 && contract_version != 2) || action_count > c.suboperations || resource_count > c.resources || use_count > c.resource_uses || readback_count > c.readbacks) {
		return ERR_INVALID_PARAMETER;
	}
	for (uint32_t i = 0; i < resource_count; ++i) {
		const auto &r = resources[i];
		if (r.ownership == GDEXTENSION_PRODUCTION_OUTPUT_ALIAS_V1 && (contract_version != 2 || r.resource_kind != GDEXTENSION_PRODUCTION_STORAGE_V1)) {
			return ERR_INVALID_DATA;
		}
		if (r.resource_kind == GDEXTENSION_PRODUCTION_OUTPUT_METADATA_V1 &&
				(r.ownership != GDEXTENSION_PRODUCTION_CREATED_BY_OWNER_V1 || r.required_usage || !r.physical_bytes || r.physical_bytes > UINT32_MAX)) {
			return ERR_INVALID_DATA;
		}
		if (((r.resource_kind < GDEXTENSION_PRODUCTION_STORAGE_V1 || r.resource_kind > GDEXTENSION_PRODUCTION_SET_V1) && r.resource_kind != GDEXTENSION_PRODUCTION_OUTPUT_METADATA_V1) || r.ownership < GDEXTENSION_PRODUCTION_CREATED_BY_OWNER_V1 || r.ownership > GDEXTENSION_PRODUCTION_OUTPUT_ALIAS_V1 || !r.original_generation || (r.resource_kind == GDEXTENSION_PRODUCTION_UNIT_V1 && r.ownership != GDEXTENSION_PRODUCTION_RETAINED_PREPARED_V1) || (r.resource_kind == GDEXTENSION_PRODUCTION_STORAGE_V1 && !r.physical_bytes)) {
			return ERR_INVALID_DATA;
		}
	}
	for (uint32_t i = 0; i < use_count; ++i) {
		const auto &u = uses[i];
		if (u.resource_slot >= resource_count || resources[u.resource_slot].resource_kind == GDEXTENSION_PRODUCTION_OUTPUT_METADATA_V1 || u.access < GDEXTENSION_PRODUCTION_READ_V1 || u.access > GDEXTENSION_PRODUCTION_ATOMIC_V1 || (u.required_usage & ~resources[u.resource_slot].required_usage) || !range(u.byte_offset, u.byte_size, resources[u.resource_slot].physical_bytes)) {
			return ERR_INVALID_DATA;
		}
	}
	uint64_t readback_bytes = 0;
	for (uint32_t i = 0; i < readback_count; ++i) {
		const auto &r = readbacks[i];
		if (r.reserved || r.resource_slot >= resource_count || resources[r.resource_slot].resource_kind != GDEXTENSION_PRODUCTION_STORAGE_V1 || !r.byte_size || !range(r.byte_offset, r.byte_size, resources[r.resource_slot].physical_bytes) || r.copy_action_ordinal >= action_count || r.byte_size > c.readback_bytes - readback_bytes) {
			return ERR_INVALID_DATA;
		}
		if (r.source_kind == GDEXTENSION_PRODUCTION_READBACK_REQUEST_WRITER_V1) {
			if (r.incoming.original_generation || r.incoming.backing_serial || r.producer_action_ordinal >= r.copy_action_ordinal) {
				return ERR_INVALID_DATA;
			}
		} else if (r.source_kind == GDEXTENSION_PRODUCTION_READBACK_NATIVE_OUTPUT_GUARD_V1) {
			if (contract_version != 2 || r.incoming.original_generation || r.incoming.backing_serial || r.producer_action_ordinal >= r.copy_action_ordinal ||
					resources[r.resource_slot].ownership != GDEXTENSION_PRODUCTION_OUTPUT_ALIAS_V1 || resources[r.resource_slot].physical_bytes != 32 || r.byte_offset || r.byte_size != 32) {
				return ERR_INVALID_DATA;
			}
		} else if (r.source_kind == GDEXTENSION_PRODUCTION_READBACK_RETAINED_INCOMING_V1) {
			if (contract_version != 2 || r.producer_action_ordinal || !r.incoming.original_generation || !r.incoming.backing_serial ||
					resources[r.resource_slot].ownership != GDEXTENSION_PRODUCTION_RETAINED_PREPARED_V1 ||
					resources[r.resource_slot].original_generation != r.incoming.original_generation) {
				return ERR_INVALID_DATA;
			}
		} else {
			return ERR_INVALID_DATA;
		}
		readback_bytes += r.byte_size;
	}
	for (uint32_t i = 0; i < action_count; ++i) {
		const auto &v = actions[i];
		if (v.physical_unit < resource_count && resources[v.physical_unit].resource_kind == GDEXTENSION_PRODUCTION_OUTPUT_METADATA_V1) {
			return ERR_INVALID_DATA;
		}
		if (v.action_ordinal != i || v.source_recipe_reserved || v.canonical_suboperation < op.canonical_begin || v.canonical_suboperation >= op.canonical_end || (contract_version == 1 && v.canonical_suboperation != op.canonical_begin + i) || v.action_kind < GDEXTENSION_PRODUCTION_DISPATCH_V1 || (v.action_kind > GDEXTENSION_PRODUCTION_READBACK_V1 && (contract_version != 2 || (v.action_kind != GDEXTENSION_PRODUCTION_NATIVE_OUTPUT_V1 && v.action_kind != GDEXTENSION_PRODUCTION_MATERIAL_QUALIFICATION_V1))) || v.list_boundary > GDEXTENSION_PRODUCTION_LIST_CLOSE_AFTER_V1 || v.first_use > use_count || v.use_count > use_count - v.first_use) {
			return ERR_INVALID_DATA;
		}
		if (v.action_kind == GDEXTENSION_PRODUCTION_MATERIAL_QUALIFICATION_V1 && (v.physical_unit != UINT32_MAX || v.readback_slot != UINT32_MAX || v.use_count != 0)) {
			return ERR_INVALID_DATA;
		}
		if (v.action_kind == GDEXTENSION_PRODUCTION_NATIVE_OUTPUT_V1 && (v.physical_unit != UINT32_MAX || v.readback_slot != UINT32_MAX || v.list_boundary != GDEXTENSION_PRODUCTION_LIST_CONTINUE_V1)) {
			return ERR_INVALID_DATA;
		}
		if (v.action_kind == GDEXTENSION_PRODUCTION_DISPATCH_V1 && (v.physical_unit >= resource_count || resources[v.physical_unit].resource_kind != GDEXTENSION_PRODUCTION_UNIT_V1)) {
			return ERR_INVALID_DATA;
		}
		if (v.action_kind == GDEXTENSION_PRODUCTION_READBACK_V1 && (v.readback_slot >= readback_count || readbacks[v.readback_slot].copy_action_ordinal != v.action_ordinal)) {
			return ERR_INVALID_DATA;
		}
	}
	bool has_guard_readback = false;
	for (uint32_t i = 0; i < readback_count; ++i) {
		if (readbacks[i].source_kind == GDEXTENSION_PRODUCTION_READBACK_NATIVE_OUTPUT_GUARD_V1) {
			has_guard_readback = true;
			break;
		}
	}
	LocalVector<uint32_t> guard_use_ref_count;
	LocalVector<uint32_t> guard_action_use_ref_count;
	LocalVector<uint32_t> guard_readback_slot_count;
	if (has_guard_readback) {
		guard_use_ref_count.resize(resource_count);
		guard_action_use_ref_count.resize(resource_count);
		guard_readback_slot_count.resize(resource_count);
		std::memset(guard_use_ref_count.ptr(), 0, sizeof(uint32_t) * resource_count);
		std::memset(guard_action_use_ref_count.ptr(), 0, sizeof(uint32_t) * resource_count);
		std::memset(guard_readback_slot_count.ptr(), 0, sizeof(uint32_t) * resource_count);
		for (uint32_t u = 0; u < use_count; ++u) {
			++guard_use_ref_count[uses[u].resource_slot];
		}
		for (uint32_t a_idx = 0; a_idx < action_count; ++a_idx) {
			const auto &act = actions[a_idx];
			for (uint32_t u = 0; u < act.use_count; ++u) {
				++guard_action_use_ref_count[uses[act.first_use + u].resource_slot];
			}
		}
		for (uint32_t i = 0; i < readback_count; ++i) {
			++guard_readback_slot_count[readbacks[i].resource_slot];
		}
	}
	for (uint32_t i = 0; i < readback_count; ++i) {
		const auto &readback = readbacks[i];
		const bool incoming = readback.source_kind == GDEXTENSION_PRODUCTION_READBACK_RETAINED_INCOMING_V1;
		// actions[j].action_ordinal == j and copy_action_ordinal < action_count are already validated above.
		const bool producer = incoming || readback.producer_action_ordinal < action_count;
		const auto &copy_action = actions[uint32_t(readback.copy_action_ordinal)];
		const bool copy = copy_action.action_kind == GDEXTENSION_PRODUCTION_READBACK_V1 && copy_action.readback_slot == i;
		if (!producer || !copy) {
			return ERR_INVALID_DATA;
		}
		if (readback.source_kind == GDEXTENSION_PRODUCTION_READBACK_NATIVE_OUTPUT_GUARD_V1) {
			if (actions[uint32_t(readback.producer_action_ordinal)].action_kind != GDEXTENSION_PRODUCTION_NATIVE_OUTPUT_V1) {
				return ERR_INVALID_DATA;
			}
			if (guard_readback_slot_count[readback.resource_slot] != 1u) {
				return ERR_INVALID_DATA;
			}
			uint32_t matching_in_copy = 0;
			for (uint32_t u = 0; u < copy_action.use_count; ++u) {
				const auto &use = uses[copy_action.first_use + u];
				if (use.resource_slot != readback.resource_slot) {
					continue;
				}
				if (use.access != GDEXTENSION_PRODUCTION_READ_V1 || use.byte_offset || use.byte_size != 32) {
					return ERR_INVALID_DATA;
				}
				++matching_in_copy;
			}
			if (matching_in_copy == 0 ||
					matching_in_copy != guard_use_ref_count[readback.resource_slot] ||
					matching_in_copy != guard_action_use_ref_count[readback.resource_slot]) {
				return ERR_INVALID_DATA;
			}
			continue;
		}
		if (incoming) {
			bool covered = false;
			for (uint32_t u = 0; u < copy_action.use_count; ++u) {
				const auto &use = uses[copy_action.first_use + u];
				covered |= use.resource_slot == readback.resource_slot &&
						(use.access == GDEXTENSION_PRODUCTION_READ_V1 || use.access == GDEXTENSION_PRODUCTION_READ_WRITE_V1) &&
						readback.byte_offset >= use.byte_offset && range(readback.byte_offset - use.byte_offset, readback.byte_size, use.byte_size);
			}
			if (!covered) {
				return ERR_INVALID_DATA;
			}
			continue;
		}
		if (contract_version == 2) {
			const auto &writer = actions[uint32_t(readback.producer_action_ordinal)];
			bool covered = false;
			for (uint32_t u = 0; u < writer.use_count; ++u) {
				const auto &use = uses[writer.first_use + u];
				covered |= use.resource_slot == readback.resource_slot &&
						(use.access == GDEXTENSION_PRODUCTION_WRITE_V1 || use.access == GDEXTENSION_PRODUCTION_READ_WRITE_V1 || use.access == GDEXTENSION_PRODUCTION_ATOMIC_V1) &&
						readback.byte_offset >= use.byte_offset && range(readback.byte_offset - use.byte_offset, readback.byte_size, use.byte_size);
			}
			if (!covered || writer.action_kind == GDEXTENSION_PRODUCTION_READBACK_V1 ||
					(resources[readback.resource_slot].ownership == GDEXTENSION_PRODUCTION_OUTPUT_ALIAS_V1 && writer.action_kind != GDEXTENSION_PRODUCTION_NATIVE_OUTPUT_V1) ||
					(resources[readback.resource_slot].ownership != GDEXTENSION_PRODUCTION_OUTPUT_ALIAS_V1 && writer.action_kind == GDEXTENSION_PRODUCTION_NATIVE_OUTPUT_V1)) {
				return ERR_INVALID_DATA;
			}
		}
	}
	// Check this request's own slice, not just the accepted attachment pool.
	// Distinct declared storage uses bound exact worker dependencies per action.
	uint32_t worker_bound = count_max_action_storage_uses(actions, action_count, resources, resource_count, uses);
	bool is_native_output = false;
	for (uint32_t i = 0; i < action_count; ++i) {
		is_native_output |= actions[i].action_kind == GDEXTENSION_PRODUCTION_NATIVE_OUTPUT_V1;
	}
	if (!rd || !rd->_thread_safe_.try_lock()) {
		return ERR_BUSY;
	}
	{
		RdUnlock unlock{ rd->_thread_safe_ };
		worker_bound = is_native_output ? rd->transfer_worker_pool_max_size : MIN(worker_bound, rd->transfer_worker_pool_max_size);
		uint32_t memberships = 0;
		e = production_membership_bound_locked(*rd, c.graph_memberships, worker_bound, memberships);
		if (e != OK) {
			return e;
		}
		if (memberships > c.native_memberships) {
			if (rd->driver && rd->driver->qualification_pending_completion_record_count() > 0) {
				uint32_t idle_memberships = 0;
				if (production_membership_bound_idle_locked(*rd, c.graph_memberships, worker_bound, idle_memberships) == OK &&
						idle_memberships <= c.native_memberships) {
					return ERR_BUSY;
				}
			}
			return ERR_PARAMETER_RANGE_ERROR;
		}
	}
	for (uint32_t i : a.active_request_slots) {
		const auto &candidate = a.requests[i];
		if (candidate.serial && candidate.operation.owner_request_nonce == op.owner_request_nonce && candidate.operation.record_generation == op.record_generation) {
			return ERR_ALREADY_IN_USE;
		}
	}
	ProductionRequest *r = nullptr;
	const uint32_t req_cap = a.quote.capacity.requests;
	if (a.active_request_slots.size() < req_cap) {
		const uint32_t start = a.next_request_slot_hint < req_cap ? a.next_request_slot_hint : 0u;
		for (uint32_t step = 0; step < req_cap; ++step) {
			const uint32_t slot = (start + step) % req_cap;
			if (!a.requests[slot].serial) {
				r = &a.requests[slot];
				break;
			}
		}
	}
	if (production_serials.exhausted) {
		return ERR_PARAMETER_RANGE_ERROR;
	}
	if (!r) {
		return ERR_BUSY;
	}
	// O(active_requests) interval allocator for typed arena pools (actions, resources,
	// uses, readbacks, returns). Avoids scanning thousands of 1-1.6 KB cells per reserve.
	auto find_free_cell_interval = [&](auto *base, uint32_t count, uint32_t total, uint32_t hwm, uint32_t top_lwm, uint32_t free_cursor, bool top_down, auto &&get_range, uint32_t &out_need_hwm, uint32_t &out_need_top_lwm) {
		using T = std::remove_pointer_t<decltype(base)>;
		out_need_hwm = hwm;
		out_need_top_lwm = top_lwm;
		if (!count) {
			return base;
		}
		if (!base || count > total) {
			return static_cast<T *>(nullptr);
		}
		const uint32_t top_begin = top_lwm < total ? top_lwm : total;
		if (top_down) {
			uint32_t offset = total - count;
			for (;;) {
				bool moved = false;
				for (uint32_t i : a.active_request_slots) {
					const auto &q = a.requests[i];
					if (!q.serial) {
						continue;
					}
					uint64_t start = 0, len = 0;
					get_range(q, start, len);
					if (!len) {
						continue;
					}
					const uint64_t end = start + len;
					if (uint64_t(offset) < end && start < uint64_t(offset) + count) {
						if (start < count) {
							return static_cast<T *>(nullptr);
						}
						offset = uint32_t(start - count);
						moved = true;
						break;
					}
				}
				if (!moved) {
					if (offset >= hwm) {
						if (offset < top_begin) {
							out_need_top_lwm = offset;
						}
					} else if (offset + count > hwm) {
						out_need_hwm = (offset + count <= top_begin) ? (offset + count) : top_begin;
					}
					return &base[offset];
				}
			}
		}
		const uint32_t start_hint = (free_cursor <= total - count) ? MIN(free_cursor, hwm) : 0u;
		for (int pass = 0; pass < 2; ++pass) {
			uint32_t offset = (pass == 0) ? start_hint : 0u;
			const uint32_t limit = (pass == 0) ? (total - count) : (start_hint > 0u ? MIN(start_hint - 1u, total - count) : 0u);
			if (pass == 1 && start_hint == 0u) {
				break;
			}
			for (;;) {
				if (offset > limit) {
					break;
				}
				bool moved = false;
				for (uint32_t i : a.active_request_slots) {
					const auto &q = a.requests[i];
					if (!q.serial) {
						continue;
					}
					uint64_t start = 0, len = 0;
					get_range(q, start, len);
					if (!len) {
						continue;
					}
					const uint64_t end = start + len;
					if (uint64_t(offset) < end && start < uint64_t(offset) + count) {
						if (end > total) {
							return static_cast<T *>(nullptr);
						}
						offset = uint32_t(end);
						moved = true;
						break;
					}
				}
				if (!moved) {
					if (offset < top_begin && offset + count > hwm) {
						out_need_hwm = (offset + count <= top_begin) ? (offset + count) : top_begin;
					}
					return &base[offset];
				}
			}
		}
		return static_cast<T *>(nullptr);
	};
	auto free_natives = [&](uint32_t count, uint32_t total, bool top_down, uint32_t &offset) {
		offset = 0;
		if (!count) {
			return true;
		}
		if (count > total) {
			return false;
		}
		if (top_down) {
			offset = total - count;
			for (;;) {
				bool moved = false;
				for (uint32_t i : a.active_request_slots) {
					const auto &q = a.requests[i];
					if (!q.serial || !q.capacity.native_memberships) {
						continue;
					}
					const uint64_t start = q.natives_offset;
					const uint64_t end = start + q.capacity.native_memberships;
					if (uint64_t(offset) < end && start < uint64_t(offset) + count) {
						if (start < count) {
							return false;
						}
						offset = uint32_t(start - count);
						moved = true;
						break;
					}
				}
				if (!moved) {
					return true;
				}
			}
		}
		for (;;) {
			if (offset > total - count) {
				return false;
			}
			bool moved = false;
			for (uint32_t i : a.active_request_slots) {
				const auto &q = a.requests[i];
				if (!q.serial || !q.capacity.native_memberships) {
					continue;
				}
				const uint64_t start = q.natives_offset;
				const uint64_t end = start + q.capacity.native_memberships;
				if (uint64_t(offset) < end && start < uint64_t(offset) + count) {
					if (end > total) {
						return false;
					}
					offset = uint32_t(end);
					moved = true;
					break;
				}
			}
			if (!moved) {
				return true;
			}
		}
	};
	auto free_interval = [&](uint32_t count, uint32_t total, uint32_t hwm, uint32_t top_lwm, uint32_t free_cursor, bool top_down, auto &&get_range, uint32_t &offset, uint32_t &out_need_hwm, uint32_t &out_need_top_lwm) -> bool {
		offset = 0;
		out_need_hwm = hwm;
		out_need_top_lwm = top_lwm;
		if (!count) {
			return true;
		}
		if (count > total) {
			return false;
		}
		const uint32_t top_begin = top_lwm < total ? top_lwm : total;
		if (top_down) {
			offset = total - count;
			for (;;) {
				bool moved = false;
				for (uint32_t i : a.active_request_slots) {
					const auto &q = a.requests[i];
					if (!q.serial) {
						continue;
					}
					uint64_t start = 0, len = 0;
					get_range(q, start, len);
					if (!len) {
						continue;
					}
					const uint64_t end = start + len;
					if (uint64_t(offset) < end && start < uint64_t(offset) + count) {
						if (start < count) {
							return false;
						}
						offset = uint32_t(start - count);
						moved = true;
						break;
					}
				}
				if (!moved) {
					if (offset >= hwm) {
						if (offset < top_begin) {
							out_need_top_lwm = offset;
						}
					} else if (offset + count > hwm) {
						out_need_hwm = (offset + count <= top_begin) ? (offset + count) : top_begin;
					}
					return true;
				}
			}
		}
		const uint32_t start_hint = (free_cursor <= total - count) ? MIN(free_cursor, hwm) : 0u;
		for (int pass = 0; pass < 2; ++pass) {
			offset = (pass == 0) ? start_hint : 0u;
			const uint32_t limit = (pass == 0) ? (total - count) : (start_hint > 0u ? MIN(start_hint - 1u, total - count) : 0u);
			if (pass == 1 && start_hint == 0u) {
				break;
			}
			for (;;) {
				if (offset > limit) {
					break;
				}
				bool moved = false;
				for (uint32_t i : a.active_request_slots) {
					const auto &q = a.requests[i];
					if (!q.serial) {
						continue;
					}
					uint64_t start = 0, len = 0;
					get_range(q, start, len);
					if (!len) {
						continue;
					}
					const uint64_t end = start + len;
					if (uint64_t(offset) < end && start < uint64_t(offset) + count) {
						if (end > total) {
							return false;
						}
						offset = uint32_t(end);
						moved = true;
						break;
					}
				}
				if (!moved) {
					if (offset < top_begin && offset + count > hwm) {
						out_need_hwm = (offset + count <= top_begin) ? (offset + count) : top_begin;
					}
					return true;
				}
			}
		}
		return false;
	};
	uint32_t need_actions_hwm = a.actions_hwm, need_resources_hwm = a.resources_hwm, need_uses_hwm = a.uses_hwm;
	uint32_t need_readbacks_hwm = a.readbacks_hwm, need_graphs_hwm = a.graphs_hwm, need_returns_hwm = a.returns_hwm;
	uint32_t need_commands_hwm = a.commands_hwm, need_frames_hwm = a.frames_hwm;
	uint32_t need_actions_top_lwm = a.actions_top_lwm, need_resources_top_lwm = a.resources_top_lwm, need_uses_top_lwm = a.uses_top_lwm;
	uint32_t need_readbacks_top_lwm = a.readbacks_top_lwm, need_graphs_top_lwm = a.graphs_top_lwm, need_returns_top_lwm = a.returns_top_lwm;
	uint32_t need_commands_top_lwm = a.commands_top_lwm, need_frames_top_lwm = a.frames_top_lwm;
	auto *ac = find_free_cell_interval(
			a.actions, c.suboperations, a.quote.capacity.suboperations, a.actions_hwm, a.actions_top_lwm, a.actions_free_cursor, is_native_output,
			[&](const ProductionRequest &q, uint64_t &start, uint64_t &len) {
				len = q.capacity.suboperations;
				start = (len && q.actions && a.actions) ? uint64_t(q.actions - a.actions) : 0u;
			},
			need_actions_hwm, need_actions_top_lwm);
	auto *rc = find_free_cell_interval(
			a.resources, c.resources, a.quote.capacity.resources, a.resources_hwm, a.resources_top_lwm, a.resources_free_cursor, is_native_output,
			[&](const ProductionRequest &q, uint64_t &start, uint64_t &len) {
				len = q.capacity.resources;
				start = (len && q.resources && a.resources) ? uint64_t(q.resources - a.resources) : 0u;
			},
			need_resources_hwm, need_resources_top_lwm);
	auto *uc = find_free_cell_interval(
			a.uses, c.resource_uses, a.quote.capacity.resource_uses, a.uses_hwm, a.uses_top_lwm, a.uses_free_cursor, is_native_output,
			[&](const ProductionRequest &q, uint64_t &start, uint64_t &len) {
				len = q.capacity.resource_uses;
				start = (len && q.uses && a.uses) ? uint64_t(q.uses - a.uses) : 0u;
			},
			need_uses_hwm, need_uses_top_lwm);
	auto *bc = find_free_cell_interval(
			a.readbacks, c.readbacks, a.quote.capacity.readbacks, a.readbacks_hwm, a.readbacks_top_lwm, a.readbacks_free_cursor, is_native_output,
			[&](const ProductionRequest &q, uint64_t &start, uint64_t &len) {
				len = q.capacity.readbacks;
				start = (len && q.readbacks && a.readbacks) ? uint64_t(q.readbacks - a.readbacks) : 0u;
			},
			need_readbacks_hwm, need_readbacks_top_lwm);
	uint32_t graphs_offset = 0;
	auto *gc = free_interval(
					   c.graph_memberships, a.quote.capacity.graph_memberships, a.graphs_hwm, a.graphs_top_lwm, a.graphs_free_cursor, is_native_output,
					   [&](const ProductionRequest &q, uint64_t &start, uint64_t &len) {
						   len = q.capacity.graph_memberships;
						   start = (len && q.graphs && a.graphs) ? uint64_t(q.graphs - a.graphs) : 0u;
					   },
					   graphs_offset, need_graphs_hwm, need_graphs_top_lwm)
			? (c.graph_memberships ? &a.graphs[graphs_offset] : a.graphs)
			: nullptr;
	uint32_t natives_offset = 0;
	const bool natives_ok = free_natives(c.native_memberships, a.quote.capacity.native_memberships, is_native_output, natives_offset);
	ProductionNativeCell *nc = (!a.natives_lazy && natives_ok) ? (c.native_memberships ? &a.natives[natives_offset] : a.natives) : nullptr;
	auto *tc = find_free_cell_interval(
			a.returns, c.return_cells, a.quote.capacity.return_cells, a.returns_hwm, a.returns_top_lwm, a.returns_free_cursor, is_native_output,
			[&](const ProductionRequest &q, uint64_t &start, uint64_t &len) {
				len = q.capacity.return_cells;
				start = (len && q.returns && a.returns) ? uint64_t(q.returns - a.returns) : 0u;
			},
			need_returns_hwm, need_returns_top_lwm);
	GDExtensionProductionMetadataQuoteV1 request_quote = {};
	e = production_device_quote_locked(*rd, c, request_quote, worker_bound);
	if (e != OK) {
		return e;
	}
	uint32_t commands_offset = 0;
	auto *cc = free_interval(
					   uint32_t(request_quote.graph_slots), uint32_t(a.quote.graph_slots), a.commands_hwm, a.commands_top_lwm, a.commands_free_cursor, is_native_output,
					   [&](const ProductionRequest &q, uint64_t &start, uint64_t &len) {
						   len = q.command_count;
						   start = (len && q.commands && a.commands) ? uint64_t(q.commands - a.commands) : 0u;
					   },
					   commands_offset, need_commands_hwm, need_commands_top_lwm)
			? (request_quote.graph_slots ? &a.commands[commands_offset] : a.commands)
			: nullptr;
	uint32_t frames_offset = 0;
	auto *fc = free_interval(
					   uint32_t(request_quote.graph_frames), uint32_t(a.quote.graph_frames), a.frames_hwm, a.frames_top_lwm, a.frames_free_cursor, is_native_output,
					   [&](const ProductionRequest &q, uint64_t &start, uint64_t &len) {
						   len = q.frame_count;
						   start = (len && q.frames && a.frames) ? uint64_t(q.frames - a.frames) : 0u;
					   },
					   frames_offset, need_frames_hwm, need_frames_top_lwm)
			? (request_quote.graph_frames ? &a.frames[frames_offset] : a.frames)
			: nullptr;
	if ((c.suboperations && !ac) || (c.resources && !rc) || (c.resource_uses && !uc) || (c.readbacks && !bc) || (c.graph_memberships && !gc) || (c.native_memberships && !natives_ok) || (c.return_cells && !tc) || (request_quote.graph_slots && !cc) || (request_quote.graph_frames && !fc)) {
		// Declared cell counts already fit the accepted pool. A changed RD
		// prefix can still make this request's derived capture slice too large.
		if (request_quote.graph_slots > a.quote.graph_slots || request_quote.graph_frames > a.quote.graph_frames) {
			GDExtensionProductionMetadataQuoteV1 idle_quote = {};
			if (production_layout(c, idle_quote, 0, rd->transfer_worker_pool_max_size) == OK &&
					idle_quote.graph_slots <= a.quote.graph_slots &&
					idle_quote.graph_frames <= a.quote.graph_frames) {
				return ERR_BUSY;
			}
			return ERR_PARAMETER_RANGE_ERROR;
		}
		return ERR_BUSY;
	}
	auto free_bytes = [&](uint64_t bytes, uint64_t total, bool readback, bool top_down, uint64_t &offset) {
		const uint64_t min_offset = readback ? 0 : a.scene_prefix_bytes;
		if (top_down) {
			if (!bytes) {
				offset = total;
				return true;
			}
			if (total < min_offset || bytes > total - min_offset) {
				return false;
			}
			offset = total - bytes;
			for (;;) {
				bool moved = false;
				for (uint32_t i : a.active_request_slots) {
					const auto &q = a.requests[i];
					if (!q.serial) {
						continue;
					}
					const uint64_t start = readback ? q.readback_offset : q.payload_offset;
					const uint64_t size = readback ? q.capacity.readback_bytes : q.capacity.retained_payload_bytes;
					if (size && offset < start + size && start < offset + bytes) {
						if (start < min_offset || start - min_offset < bytes) {
							return false;
						}
						offset = start - bytes;
						moved = true;
						break;
					}
				}
				if (!moved) {
					return true;
				}
			}
		}
		offset = min_offset;
		for (;;) {
			if (!range(offset, bytes, total)) {
				return false;
			}
			bool moved = false;
			for (uint32_t i : a.active_request_slots) {
				const auto &q = a.requests[i];
				if (!q.serial) {
					continue;
				}
				uint64_t start = readback ? q.readback_offset : q.payload_offset, size = readback ? q.capacity.readback_bytes : q.capacity.retained_payload_bytes;
				if (bytes && size && offset < start + size && start < offset + bytes) {
					offset = start + size;
					moved = true;
					break;
				}
			}
			if (!moved) {
				return true;
			}
		}
	};
	const uint64_t avail_payload = a.quote.capacity.retained_payload_bytes >= a.scene_prefix_bytes
			? (a.quote.capacity.retained_payload_bytes - a.scene_prefix_bytes)
			: 0u;
	if (c.retained_payload_bytes > avail_payload || c.readback_bytes > a.quote.capacity.readback_bytes) {
		return ERR_PARAMETER_RANGE_ERROR;
	}
	uint64_t payload = 0, readback = 0;
	if (!free_bytes(c.retained_payload_bytes, a.quote.capacity.retained_payload_bytes, false, is_native_output, payload) ||
			!free_bytes(c.readback_bytes, a.quote.capacity.readback_bytes, true, is_native_output, readback)) {
		return ERR_BUSY;
	}
	size_t nc_owned_mmap_bytes = 0;
	bool nc_owned = false;
	if (a.natives_lazy && c.native_memberships > 0) {
		const size_t req_bytes = size_t(c.native_memberships) * sizeof(ProductionNativeCell);
		nc = static_cast<ProductionNativeCell *>(alloc_production_arena(req_bytes, nc_owned_mmap_bytes));
		if (!nc) {
			return ERR_OUT_OF_MEMORY;
		}
		nc_owned = true;
	}
	// All validation and every finite slice succeed before publishing any cell.
	auto extend_pool = [](auto *cells, uint32_t total, uint32_t &hwm, uint32_t &top_lwm, uint32_t need_hwm, uint32_t need_top_lwm) {
		using T = std::remove_pointer_t<decltype(cells)>;
		for (uint32_t i = hwm; i < need_hwm; ++i) {
			new (&cells[i]) T();
		}
		hwm = need_hwm;
		const uint32_t old_top = top_lwm < total ? top_lwm : total;
		const uint32_t new_top = need_top_lwm < total ? need_top_lwm : total;
		if (new_top < old_top) {
			for (uint32_t i = new_top; i < old_top; ++i) {
				new (&cells[i]) T();
			}
			top_lwm = new_top;
		}
	};
	// Demand-paged pools (graphs, commands, frames) are trivially destructible and
	// lazily initialized per touched cell under r->lazy_top_cells, so advance
	// watermarks without faulting unused headroom pages into physical RAM.
	auto extend_pool_lazy = [](auto *cells, uint32_t total, uint32_t &hwm, uint32_t &top_lwm, uint32_t need_hwm, uint32_t need_top_lwm) {
		using T = std::remove_pointer_t<decltype(cells)>;
		static_assert(std::is_trivially_destructible_v<T>);
		(void)cells;
		if (need_hwm > hwm) {
			hwm = need_hwm;
		}
		const uint32_t old_top = top_lwm < total ? top_lwm : total;
		const uint32_t new_top = need_top_lwm < total ? need_top_lwm : total;
		if (new_top < old_top) {
			top_lwm = new_top;
		}
	};
	extend_pool(a.actions, a.quote.capacity.suboperations, a.actions_hwm, a.actions_top_lwm, need_actions_hwm, need_actions_top_lwm);
	extend_pool(a.resources, a.quote.capacity.resources, a.resources_hwm, a.resources_top_lwm, need_resources_hwm, need_resources_top_lwm);
	extend_pool(a.uses, a.quote.capacity.resource_uses, a.uses_hwm, a.uses_top_lwm, need_uses_hwm, need_uses_top_lwm);
	extend_pool(a.readbacks, a.quote.capacity.readbacks, a.readbacks_hwm, a.readbacks_top_lwm, need_readbacks_hwm, need_readbacks_top_lwm);
	extend_pool_lazy(a.graphs, a.quote.capacity.graph_memberships, a.graphs_hwm, a.graphs_top_lwm, need_graphs_hwm, need_graphs_top_lwm);
	extend_pool(a.returns, a.quote.capacity.return_cells, a.returns_hwm, a.returns_top_lwm, need_returns_hwm, need_returns_top_lwm);
	extend_pool_lazy(a.commands, uint32_t(a.quote.graph_slots), a.commands_hwm, a.commands_top_lwm, need_commands_hwm, need_commands_top_lwm);
	extend_pool_lazy(a.frames, uint32_t(a.quote.graph_frames), a.frames_hwm, a.frames_top_lwm, need_frames_hwm, need_frames_top_lwm);
	auto advance_free_cursor = [](const auto *base, const auto *slice, uint32_t count, uint32_t &cursor) {
		if (count && slice && base) {
			const uint32_t start = uint32_t(slice - base);
			if (start == cursor) {
				cursor = start + count;
			}
		}
	};
	advance_free_cursor(a.actions, ac, c.suboperations, a.actions_free_cursor);
	advance_free_cursor(a.resources, rc, c.resources, a.resources_free_cursor);
	advance_free_cursor(a.uses, uc, c.resource_uses, a.uses_free_cursor);
	advance_free_cursor(a.readbacks, bc, c.readbacks, a.readbacks_free_cursor);
	advance_free_cursor(a.graphs, gc, c.graph_memberships, a.graphs_free_cursor);
	advance_free_cursor(a.returns, tc, c.return_cells, a.returns_free_cursor);
	advance_free_cursor(a.commands, cc, uint32_t(request_quote.graph_slots), a.commands_free_cursor);
	advance_free_cursor(a.frames, fc, uint32_t(request_quote.graph_frames), a.frames_free_cursor);
	a.request_reserved_once = true;
	production_serials.take(r->serial);
	const uint32_t req_slot = uint32_t(r - a.requests);
	a.track_active_request(req_slot);
	a.next_request_slot_hint = (req_slot + 1u) < a.quote.capacity.requests ? (req_slot + 1u) : 0u;
	if (a.registry_slot < RECORD_CAPACITY && a.requests) {
		production_serial_index_for(*this).request_loc_by_serial[r->serial] = { a.registry_slot, req_slot };
	}
	r->attachment = &a;
	r->operation = op;
	r->contract_version = contract_version;
	r->capacity = c;
	r->native_workers_bound = worker_bound;
	r->actions = ac;
	r->material_qualifications = c.suboperations ? &a.material_qualifications[ac - a.actions] : nullptr;
	r->resources = rc;
	r->uses = uc;
	r->readbacks = bc;
	r->graphs = gc;
	r->natives = nc;
	r->natives_offset = natives_offset;
	r->natives_owned = nc_owned;
	r->natives_owned_mmap_bytes = nc_owned_mmap_bytes;
	r->returns = tc;
	r->commands = cc;
	r->frames = fc;
	r->command_count = uint32_t(request_quote.graph_slots);
	r->frame_count = uint32_t(request_quote.graph_frames);
	r->lazy_top_cells = true;
	r->graphs_touched_hwm = 0;
	r->action_count = action_count;
	r->resource_count = resource_count;
	r->use_count = use_count;
	r->uses_touched_hwm = use_count;
	r->output_pin_search_cursor = 0;
	r->readback_count = readback_count;
	r->creating_set_count = 0;
	r->payload_offset = payload;
	r->readback_offset = readback;
	if (c.retained_payload_bytes) {
		if (is_native_output) {
			a.payload_reclaim_top_lwm = MIN(a.payload_reclaim_top_lwm, payload);
		} else {
			a.payload_reclaim_hwm = MAX(a.payload_reclaim_hwm, payload + c.retained_payload_bytes);
		}
	}
	if (c.readback_bytes) {
		if (is_native_output) {
			a.readback_reclaim_top_lwm = MIN(a.readback_reclaim_top_lwm, readback);
		} else {
			a.readback_reclaim_hwm = MAX(a.readback_reclaim_hwm, readback + c.readback_bytes);
		}
	}
	if (c.native_memberships) {
		if (is_native_output) {
			a.natives_reclaim_top_lwm = MIN(a.natives_reclaim_top_lwm, uint64_t(natives_offset));
		} else {
			a.natives_reclaim_hwm = MAX(a.natives_reclaim_hwm, uint64_t(natives_offset) + c.native_memberships);
		}
	}
	a.tail_reclaim.note_reservation(
			c.suboperations ? uint32_t(ac - a.actions) : UINT32_MAX,
			c.suboperations ? uint32_t((ac - a.actions) + c.suboperations) : 0u,
			c.resources ? uint32_t(rc - a.resources) : UINT32_MAX,
			c.resources ? uint32_t((rc - a.resources) + c.resources) : 0u,
			c.resource_uses ? uint32_t(uc - a.uses) : UINT32_MAX,
			c.resource_uses ? uint32_t((uc - a.uses) + c.resource_uses) : 0u,
			c.readbacks ? uint32_t(bc - a.readbacks) : UINT32_MAX,
			c.readbacks ? uint32_t((bc - a.readbacks) + c.readbacks) : 0u,
			c.graph_memberships ? uint32_t(gc - a.graphs) : UINT32_MAX,
			c.graph_memberships ? uint32_t((gc - a.graphs) + c.graph_memberships) : 0u,
			c.return_cells ? uint32_t(tc - a.returns) : UINT32_MAX,
			c.return_cells ? uint32_t((tc - a.returns) + c.return_cells) : 0u,
			r->command_count ? uint32_t(cc - a.commands) : UINT32_MAX,
			r->command_count ? uint32_t((cc - a.commands) + r->command_count) : 0u,
			r->frame_count ? uint32_t(fc - a.frames) : UINT32_MAX,
			r->frame_count ? uint32_t((fc - a.frames) + r->frame_count) : 0u,
			c.retained_payload_bytes ? payload : UINT64_MAX,
			c.retained_payload_bytes ? (payload + c.retained_payload_bytes) : 0u,
			c.readback_bytes ? (readback + c.readback_bytes) : 0u,
			c.readback_bytes ? readback : UINT64_MAX,
			c.native_memberships ? (uint64_t(natives_offset) + c.native_memberships) : 0u,
			c.native_memberships ? uint64_t(natives_offset) : UINT64_MAX,
			is_native_output);
	auto claim_tail = [&](auto *cells, uint32_t from, uint32_t count) {
		for (uint32_t i = from; i < count; ++i) {
			cells[i].request = r;
		}
	};
	if (!r->lazy_top_cells) {
		claim_tail(gc, 0, c.graph_memberships);
	}
	// natives (and lazy graph/command/frame cells) use interval-tracked
	// zero-backed allocation to avoid faulting unused headroom pages.
	claim_tail(tc, 0, c.return_cells);
	if (!r->lazy_top_cells) {
		claim_tail(cc, 0, r->command_count);
		claim_tail(fc, 0, r->frame_count);
	}
	r->pending_graph_count = 0;
	r->has_incoming_readbacks = false;
	r->has_guarded_output_action = false;
	r->has_native_output_action = is_native_output;
	r->has_output_alias_or_metadata = is_native_output;
	r->has_created_non_set_resource = false;
	r->ever_had_transfer = false;
	r->ever_had_material_qualification = false;
	r->ever_had_output_predecessor = false;
	r->ever_had_scene_action = false;
	r->has_record_ring_set1 = false;
	r->material_qualification_action_count = 0;
	r->material_qualification_constructed_count = 0;
	for (uint32_t i = 0; i < action_count; ++i) {
#if defined(__GNUC__) || defined(__clang__)
		if (i + 4u < action_count) {
			__builtin_prefetch(&ac[i + 4u], 1, 1);
		}
#endif
		const auto act_decl = actions[i];
		ac[i].request = r;
		ac[i].declaration = act_decl;
		if (unlikely(act_decl.action_kind == GDEXTENSION_PRODUCTION_NATIVE_OUTPUT_V1)) {
			r->has_native_output_action = true;
		} else if (unlikely(act_decl.action_kind == GDEXTENSION_PRODUCTION_MATERIAL_QUALIFICATION_V1)) {
			r->ever_had_material_qualification = true;
			new (&r->material_qualifications[i]) MaterialQualificationState();
			ac[i].material_qualification_constructed = true;
			++r->material_qualification_constructed_count;
			++a.material_qualifications_live;
			++a.material_qualifications_constructed_total;
			const uint32_t mq_idx = uint32_t((ac - a.actions) + i);
			if (is_native_output) {
				a.mq_reclaim_top_lwm = MIN(a.mq_reclaim_top_lwm, mq_idx);
				a.tail_reclaim.mq_top_valley = MIN(a.tail_reclaim.mq_top_valley, mq_idx);
			} else {
				const uint32_t mq_end = mq_idx + 1u;
				a.mq_reclaim_hwm = MAX(a.mq_reclaim_hwm, mq_end);
				a.tail_reclaim.mq_peak = MAX(a.tail_reclaim.mq_peak, mq_end);
			}
		}
	}
	claim_tail(ac, action_count, c.suboperations);
	const uint64_t r_serial = r->serial;
	for (uint32_t i = 0; i < resource_count; ++i) {
#if defined(__GNUC__) || defined(__clang__)
		if (i + 4u < resource_count) {
			__builtin_prefetch(&rc[i + 4u], 1, 1);
		}
#endif
		const auto &res_decl = resources[i];
		rc[i].request = r;
		rc[i].request_serial = r_serial;
		rc[i].declaration = res_decl;
		if (unlikely(res_decl.ownership == GDEXTENSION_PRODUCTION_OUTPUT_ALIAS_V1 || res_decl.resource_kind == GDEXTENSION_PRODUCTION_OUTPUT_METADATA_V1)) {
			r->has_output_alias_or_metadata = true;
		}
		if (unlikely((res_decl.ownership == GDEXTENSION_PRODUCTION_CREATED_BY_OWNER_V1 && res_decl.resource_kind != GDEXTENSION_PRODUCTION_SET_V1) || res_decl.resource_kind == GDEXTENSION_PRODUCTION_RASTER_PHYSICAL_V1)) {
			r->has_created_non_set_resource = true;
		}
	}
	claim_tail(rc, resource_count, c.resources);
	for (uint32_t i = 0; i < use_count; ++i) {
#if defined(__GNUC__) || defined(__clang__)
		if (i + 8u < use_count) {
			__builtin_prefetch(&uc[i + 8u], 1, 1);
		}
#endif
		uc[i].request = r;
		uc[i].declaration = uses[i];
	}
	claim_tail(uc, use_count, c.resource_uses);
	uint64_t rb = readback;
	for (uint32_t i = 0; i < readback_count; ++i) {
#if defined(__GNUC__) || defined(__clang__)
		if (i + 4u < readback_count) {
			__builtin_prefetch(&bc[i + 4u], 1, 1);
		}
#endif
		const auto rb_decl = readbacks[i];
		bc[i].request = r;
		bc[i].declaration = rb_decl;
		if (unlikely(rb_decl.source_kind == GDEXTENSION_PRODUCTION_READBACK_RETAINED_INCOMING_V1)) {
			r->has_incoming_readbacks = true;
		}
		bc[i].bytes_offset = rb;
		bc[i].capture.state = &bc[i].source;
		bc[i].capture.registry = this;
		bc[i].capture.request_serial = r_serial;
		bc[i].capture.bytes = a.readback_bytes + rb;
		bc[i].capture.byte_capacity = rb_decl.byte_size;
		bc[i].source.request_serial = r_serial;
		rb += rb_decl.byte_size;
	}
	claim_tail(bc, readback_count, c.readbacks);
	++a.children;
	a.idle_reclaim_frames = 0;
	out = r;
	return OK;
}
Error Registry::production_contract_check(GDExtensionProductionRequestRefV1 ref, uint32_t expected, uint64_t *begin, bool *resolved, bool admit) {
	if (resolved) {
		*resolved = false;
	}
	Lock lock(*this);
	ProductionRequest *request = nullptr;
	RenderingDevice *device = nullptr;
	const Error error = production_request_locked(ref, admit, request, device);
	if (error != OK) {
		// Preserve the original V1 admission error for V1 requests, while an
		// authenticated request from the other wire contract is always rejected
		// as a version mismatch, even while its immutable control is returned.
		if (admit) {
			ProductionRequest *retained = nullptr;
			RenderingDevice *retained_device = nullptr;
			if (production_request_locked(ref, false, retained, retained_device) == OK && retained->contract_version != expected) {
				if (resolved) {
					*resolved = true;
				}
				return ERR_INVALID_DATA;
			}
		}
		return error;
	}
	if (resolved) {
		*resolved = true;
	}
	if (request->contract_version != expected) {
		return ERR_INVALID_DATA;
	}
	if (begin) {
		*begin = request->operation.canonical_begin;
	}
	return OK;
}

Error Registry::production_action_locked(ProductionRequest &r, uint64_t ordinal, uint32_t kind, ProductionActionCell *&out) {
	out = nullptr;
	if (r.cancelled || r.frozen || r.native_static_sealed) {
		return ERR_BUSY;
	}
	if (ordinal >= r.action_count) {
		return ERR_DOES_NOT_EXIST;
	}
	auto &a = r.actions[uint32_t(ordinal)];
	if (a.request != &r || a.declaration.action_ordinal != ordinal || a.declaration.action_kind != kind) {
		return ERR_INVALID_DATA;
	}
	out = &a;
	return OK;
}
bool Registry::production_use_matches_locked(const ProductionRequest &r, const ProductionActionCell &a, uint32_t slot, uint64_t offset, uint64_t bytes, uint32_t access) const {
	const auto &d = a.declaration;
	if (d.first_use > r.use_count || d.use_count > r.use_count - d.first_use) {
		return false;
	}
	for (uint32_t i = 0; i < d.use_count; ++i) {
		const auto &cell = r.uses[d.first_use + i];
		const auto &u = cell.declaration;
		if (cell.request != &r || u.resource_slot != slot || (u.access != access && u.access != GDEXTENSION_PRODUCTION_READ_WRITE_V1) || offset < u.byte_offset) {
			continue;
		}
		if (range(offset - u.byte_offset, bytes, u.byte_size)) {
			return true;
		}
	}
	return false;
}
bool Registry::production_has_incoming_readbacks_locked(const ProductionRequest &r) const {
	return r.has_incoming_readbacks;
}

Error Registry::production_freeze_locked(ProductionRequest &r) {
	// The original schedule path holds Registry only. Incoming reflection and
	// physical identity inspection additionally require this exact RD lock.
	if ((r.contract_version != 2 && !production_has_incoming_readbacks_locked(r)) || r.frozen || r.cancelled) {
		return production_freeze_rd_locked(r, nullptr);
	}
	RenderingDevice *rd = r.attachment ? r.attachment->held_device : nullptr;
	if (!rd || !rd->_thread_safe_.try_lock()) {
		return ERR_BUSY;
	}
	RdUnlock unlock{ rd->_thread_safe_ };
	return production_freeze_rd_locked(r, rd);
}

// Strict graph suffix pricing is required only for the prepared guard path.
bool ProductionRequest::guarded_schedule_required() const {
	return contract_version == 2 && has_guarded_output_action;
}

// Registry is held; rd, when supplied, is already locked by the original
// schedule or append caller. This helper never takes a recursive RD lock.
Error Registry::production_freeze_rd_locked(ProductionRequest &r, RenderingDevice *rd, bool p_stage_only) {
	if (r.cancelled) {
		return ERR_BUSY;
	}
	if (r.frozen) {
		return OK;
	}
	for (uint32_t i = 0; i < r.action_count; ++i) {
#if defined(__GNUC__) || defined(__clang__)
		if (i + 4u < r.action_count) {
			__builtin_prefetch(&r.actions[i + 4u], 0, 1);
		}
#endif
		const auto &act = r.actions[i];
		if (unlikely(!act.prepared || act.output_roles_pending_v3 || (!p_stage_only && act.output_camera_pending))) {
			return ERR_UNCONFIGURED;
		}
	}
	if (likely(!r.has_output_alias_or_metadata)) {
		for (uint32_t i = 0; i < r.resource_count; ++i) {
#if defined(__GNUC__) || defined(__clang__)
			if (i + 4u < r.resource_count) {
				__builtin_prefetch(&r.resources[i + 4u], 0, 1);
			}
#endif
			const auto &resource = r.resources[i];
			if (likely(resource.imported && !resource.output_guard_readonly && !resource.output_alias_prepared && !resource.output_set_deferred)) {
				continue;
			}
			if (resource.output_guard_readonly) {
				if (resource.output_guard_history) {
					if (!production_output_guard_matches_locked(r, resource, *rd)) {
						return ERR_INVALID_DATA;
					}
					continue;
				}
				if (resource.output_alias_prepared || resource.owned_serial || resource.use_count || resource.declaration.physical_bytes != 32) {
					return ERR_INVALID_DATA;
				}
				if (resource.imported || resource.output_guard_finalizer >= r.action_count) {
					return ERR_INVALID_DATA;
				}
				const auto &finalizer = r.actions[resource.output_guard_finalizer];
				if (finalizer.output_acquire_action_ordinal >= resource.output_guard_finalizer) {
					return ERR_INVALID_DATA;
				}
				const auto &acquire = r.actions[finalizer.output_acquire_action_ordinal];
				if (!acquire.output_plan_prepared || acquire.output_plan.finalize_action_ordinal != resource.output_guard_finalizer ||
						!production_output_guard_origin_matches_locked(r, resource, acquire)) {
					return ERR_INVALID_DATA;
				}
				continue;
			}
			if (resource.output_alias_prepared || resource.output_set_deferred) {
				return ERR_INVALID_DATA;
			}
			if (!resource.imported && resource.declaration.resource_kind != GDEXTENSION_PRODUCTION_OUTPUT_METADATA_V1) {
				return ERR_UNCONFIGURED;
			}
		}
	} else {
		for (uint32_t i = 0; i < r.resource_count; ++i) {
#if defined(__GNUC__) || defined(__clang__)
			if (i + 4u < r.resource_count) {
				__builtin_prefetch(&r.resources[i + 4u], 0, 1);
			}
#endif
			const auto &resource = r.resources[i];
			if (resource.output_guard_readonly) {
				if (resource.output_guard_history) {
					if (!production_output_guard_matches_locked(r, resource, *rd)) {
						return ERR_INVALID_DATA;
					}
					continue;
				}
				if (resource.output_alias_prepared || resource.owned_serial || resource.use_count || resource.declaration.physical_bytes != 32) {
					return ERR_INVALID_DATA;
				}
				{
					if (resource.imported || resource.output_guard_finalizer >= r.action_count) {
						return ERR_INVALID_DATA;
					}
					const auto &finalizer = r.actions[resource.output_guard_finalizer];
					if (finalizer.output_acquire_action_ordinal >= resource.output_guard_finalizer) {
						return ERR_INVALID_DATA;
					}
					const auto &acquire = r.actions[finalizer.output_acquire_action_ordinal];
					if (!acquire.output_plan_prepared || acquire.output_plan.finalize_action_ordinal != resource.output_guard_finalizer ||
							!production_output_guard_origin_matches_locked(r, resource, acquire)) {
						return ERR_INVALID_DATA;
					}
				}
				continue;
			}
			if (resource.output_alias_prepared) {
				if (resource.declaration.ownership != GDEXTENSION_PRODUCTION_OUTPUT_ALIAS_V1 || resource.output_action_ordinal >= r.action_count || !r.actions[resource.output_action_ordinal].prepared || resource.imported || resource.owned_serial || resource.use_count) {
					return ERR_INVALID_DATA;
				}
				bool exact_role = false;
				for (const auto &role : r.actions[resource.output_action_ordinal].output_roles) {
					exact_role |= role.bytes && role.resource_slot == i && role.bytes == resource.declaration.physical_bytes && role.generation == resource.declaration.original_generation;
				}
				if (!exact_role) {
					return ERR_INVALID_DATA;
				}
				continue;
			}
			if (resource.output_set_deferred) {
				if (resource.declaration.resource_kind != GDEXTENSION_PRODUCTION_SET_V1 || resource.declaration.ownership != GDEXTENSION_PRODUCTION_CREATED_BY_OWNER_V1 || !resource.owned_serial || resource.imported || resource.creating || resource.use_count || resource.first_binding > r.capacity.resource_uses || resource.binding_count > r.capacity.resource_uses - resource.first_binding) {
					return ERR_INVALID_DATA;
				}
				bool has_alias = false;
				for (uint32_t b = 0; b < resource.binding_count; ++b) {
					const auto slot = r.uses[resource.first_binding + b].binding.resource_slot;
					if (slot >= r.resource_count || (!r.resources[slot].imported && !r.resources[slot].output_alias_prepared)) {
						return ERR_INVALID_DATA;
					}
					has_alias |= r.resources[slot].output_alias_prepared;
				}
				if (!has_alias) {
					return ERR_INVALID_DATA;
				}
				continue;
			}
			if (!resource.imported && resource.declaration.resource_kind != GDEXTENSION_PRODUCTION_OUTPUT_METADATA_V1) {
				return ERR_UNCONFIGURED;
			}
		}
	}
	if (r.contract_version == 2) {
		for (uint32_t i = 0; i < r.readback_count; ++i) {
			const auto &readback = r.readbacks[i].declaration;
			if (readback.source_kind == GDEXTENSION_PRODUCTION_READBACK_RETAINED_INCOMING_V1) {
				continue; // Real incoming validation below, before frozen publishes.
			}
			if (readback.producer_action_ordinal >= readback.copy_action_ordinal || readback.copy_action_ordinal >= r.action_count || readback.resource_slot >= r.resource_count) {
				return ERR_INVALID_DATA;
			}
			const auto &writer = r.actions[readback.producer_action_ordinal];
			const auto &resource = r.resources[readback.resource_slot];
			if (readback.source_kind == GDEXTENSION_PRODUCTION_READBACK_NATIVE_OUTPUT_GUARD_V1) {
				if (!resource.output_guard_readonly || resource.output_guard_history || resource.output_guard_finalizer != readback.producer_action_ordinal || resource.output_guard_consumer != readback.copy_action_ordinal || readback.byte_offset || readback.byte_size != 32) {
					return ERR_INVALID_DATA;
				}
				continue;
			}
			if (resource.output_alias_prepared) {
				// Freeze validates only the original unbound alias plan. READBACK
				// recording stays gated pending real factory/witness integration.
				const auto &copy = r.actions[readback.copy_action_ordinal];
				if (resource.request != &r || resource.request_serial != r.serial ||
						resource.declaration.resource_kind != GDEXTENSION_PRODUCTION_STORAGE_V1 ||
						resource.declaration.ownership != GDEXTENSION_PRODUCTION_OUTPUT_ALIAS_V1 ||
						resource.output_action_ordinal != readback.producer_action_ordinal ||
						writer.request != &r || writer.declaration.action_ordinal != readback.producer_action_ordinal ||
						writer.declaration.action_kind != GDEXTENSION_PRODUCTION_NATIVE_OUTPUT_V1 || !writer.output_source_prepared ||
						copy.request != &r || copy.declaration.action_ordinal != readback.copy_action_ordinal ||
						copy.declaration.action_kind != GDEXTENSION_PRODUCTION_READBACK_V1 || copy.readback_slot != i ||
						copy.declaration.readback_slot != i || !readback.byte_size ||
						!range(readback.byte_offset, readback.byte_size, resource.declaration.physical_bytes) ||
						!production_use_matches_locked(r, copy, readback.resource_slot, readback.byte_offset, readback.byte_size, GDEXTENSION_PRODUCTION_READ_V1)) {
					return ERR_INVALID_DATA;
				}
				bool covered = false;
				for (const auto &role : writer.output_roles) {
					if (!role.bytes || role.resource_slot != readback.resource_slot || role.use_index >= r.use_count ||
							role.use_index < writer.declaration.first_use || role.use_index - writer.declaration.first_use >= writer.declaration.use_count) {
						continue;
					}
					const auto &use = r.uses[role.use_index];
					covered |= role.bytes == resource.declaration.physical_bytes && role.generation == resource.declaration.original_generation &&
							use.request == &r && use.declaration.resource_slot == readback.resource_slot &&
							use.declaration.access == GDEXTENSION_PRODUCTION_WRITE_V1 && !use.declaration.byte_offset &&
							use.declaration.byte_size == role.bytes && range(readback.byte_offset, readback.byte_size, role.bytes);
				}
				if (!covered) {
					return ERR_INVALID_DATA;
				}
				continue;
			}
			// Original import/create already authenticated storage generation,
			// RID and backing serial and retained the exact physical dependency.
			// Native record rechecks that same RID/backing before any effect.
			if (resource.request != &r || resource.request_serial != r.serial || !resource.imported || !resource.primary.is_valid() || !resource.backing_serial || resource.use_count != 1 || !resource.uses[0].linked() || !resource.uses[0].same_physical()) {
				return ERR_INVALID_DATA;
			}
			bool covered = false;
			if (writer.declaration.action_kind == GDEXTENSION_PRODUCTION_UPLOAD_V1) {
				const auto &v = writer.upload;
				covered = v.destination_slot == readback.resource_slot && readback.byte_offset >= v.destination_offset && range(readback.byte_offset - v.destination_offset, readback.byte_size, v.bytes);
			} else if (writer.declaration.action_kind == GDEXTENSION_PRODUCTION_COPY_V1) {
				const auto &v = writer.copy;
				covered = v.destination_slot == readback.resource_slot && readback.byte_offset >= v.destination_offset && range(readback.byte_offset - v.destination_offset, readback.byte_size, v.bytes);
			} else if (writer.declaration.action_kind == GDEXTENSION_PRODUCTION_DISPATCH_V1) {
				// Exact writable set/shader closure was checked by prepare_dispatch.
				// This does not claim that the shader produced a logical source value.
				for (uint32_t u = 0; u < writer.declaration.use_count; ++u) {
					const auto &use = r.uses[writer.declaration.first_use + u].declaration;
					covered |= use.resource_slot == readback.resource_slot && (use.access == GDEXTENSION_PRODUCTION_WRITE_V1 || use.access == GDEXTENSION_PRODUCTION_READ_WRITE_V1 || use.access == GDEXTENSION_PRODUCTION_ATOMIC_V1) && readback.byte_offset >= use.byte_offset && range(readback.byte_offset - use.byte_offset, readback.byte_size, use.byte_size);
				}
			}
			if (!covered) {
				return ERR_INVALID_DATA;
			}
		}
	}
	if (production_has_incoming_readbacks_locked(r)) {
		if (!rd) {
			return ERR_UNAVAILABLE;
		}
		const Error incoming = production_incoming_readbacks_validate_locked(r, *rd, 0);
		if (incoming != OK) {
			return incoming;
		}
	}
	if (r.guarded_schedule_required()) {
		if (!rd) {
			return ERR_UNAVAILABLE;
		}
		const Error schedule = production_schedule_locked(r, *rd, true);
		if (schedule != OK) {
			return schedule;
		}
	}
	if (p_stage_only) {
		r.native_static_sealed = true;
	} else {
		r.frozen = true;
	}
	return OK;
}
GDExtensionDeviceSessionResultV1 Registry::production_prepare_dispatch_locked(ProductionRequest &request, RenderingDevice &rd, const GDExtensionProductionDispatchV2 &value, const void *push, uint32_t bytes, bool history_fallback, ProductionBatchPrepCache *p_batch_cache) {
	ProductionRequest *r = &request;
	if (!production_dto_valid(value) || value.source_recipe_reserved || value.reserved || value.push_bytes != bytes || (bytes && !push) || !value.groups_x || !value.groups_y || !value.groups_z) {
		return result(ERR_INVALID_PARAMETER, 2);
	}
	ProductionActionCell *a = nullptr;
	Error e = production_action_locked(*r, value.action_ordinal, GDEXTENSION_PRODUCTION_DISPATCH_V1, a);
	if (e != OK) {
		return result(e, 16);
	}
	if (history_fallback) {
		if (!r->native_history_fallback || r->native_static_sealed || r->native_history_selected || r->action_count > r->capacity.suboperations / 2) {
			return result(ERR_INVALID_DATA);
		}
		a = &r->actions[r->action_count + value.action_ordinal];
		if (a->request != r || a->declaration.action_kind != GDEXTENSION_PRODUCTION_DISPATCH_V1) {
			return result(ERR_INVALID_DATA);
		}
	}
	if (value.canonical_suboperation != a->declaration.canonical_suboperation || value.source_recipe_substep != a->declaration.source_recipe_substep) {
		return result(ERR_INVALID_DATA);
	}
	if (unlikely(value.unit_slot >= r->resource_count || value.unit_slot != a->declaration.physical_unit || value.first_set_slot > r->resource_count || value.set_count > r->resource_count - value.first_set_slot)) {
		return result(ERR_INVALID_DATA, 2);
	}
	if (unlikely(!p_batch_cache || p_batch_cache->get_retained_unit(value.unit_slot) == nullptr)) {
		if (r->resources[value.unit_slot].declaration.resource_kind != GDEXTENSION_PRODUCTION_UNIT_V1) {
			return result(ERR_INVALID_DATA, 2);
		}
	}
	for (uint32_t i = 0; i < value.set_count; ++i) {
		const uint32_t set_slot = value.first_set_slot + i;
		if (likely(p_batch_cache && !p_batch_cache->slots_survived_unlock && set_slot < p_batch_cache->verified_sets.size() &&
					p_batch_cache->verified_sets[set_slot].epoch == p_batch_cache->slot_epoch)) {
			continue;
		}
		if (r->resources[set_slot].declaration.resource_kind != GDEXTENSION_PRODUCTION_SET_V1) {
			return result(ERR_INVALID_DATA, 2);
		}
	}
	auto *att = r->attachment;
	if (!att->rd_limits_cached) {
		att->cached_max_push_constant = rd.limit_get(RD::LIMIT_MAX_PUSH_CONSTANT_SIZE);
		att->cached_max_wg_x = rd.limit_get(RD::LIMIT_MAX_COMPUTE_WORKGROUP_COUNT_X);
		att->cached_max_wg_y = rd.limit_get(RD::LIMIT_MAX_COMPUTE_WORKGROUP_COUNT_Y);
		att->cached_max_wg_z = rd.limit_get(RD::LIMIT_MAX_COMPUTE_WORKGROUP_COUNT_Z);
		att->rd_limits_cached = true;
	}
	if (bytes > att->cached_max_push_constant || bytes > RenderingDevice::MAX_PUSH_CONSTANT_SIZE || value.groups_x > att->cached_max_wg_x || value.groups_y > att->cached_max_wg_y || value.groups_z > att->cached_max_wg_z) {
		return result(ERR_PARAMETER_RANGE_ERROR, 19);
	}
	bool closure_static_ok = false;
	e = production_dispatch_closure_locked(*r, rd, *a, value, &closure_static_ok, p_batch_cache);
	if (e != OK) {
		return result(e, 2);
	}
	if (a->prepared) {
		const auto &v = a->dispatch;
		bool same = v.unit_slot == value.unit_slot && v.first_set_slot == value.first_set_slot && v.set_count == value.set_count && v.groups_x == value.groups_x && v.groups_y == value.groups_y && v.groups_z == value.groups_z && v.push_bytes == bytes && (!bytes || !std::memcmp(r->attachment->payload + a->payload_offset, push, bytes));
		return result(same ? OK : ERR_INVALID_DATA, same ? 0 : 2);
	}
	if (!range(r->payload_used, bytes, r->capacity.retained_payload_bytes)) {
		return result(ERR_PARAMETER_RANGE_ERROR, 19);
	}
	a->payload_offset = r->payload_offset + r->payload_used;
	a->payload_bytes = bytes;
	if (bytes) {
		std::memcpy(r->attachment->payload + a->payload_offset, push, bytes);
	}
	r->payload_used += bytes;
	a->dispatch = value;
	a->prepared = true;
	a->dispatch_closure_static_ok = !history_fallback && !r->native_history_fallback && closure_static_ok;
	return result(OK);
}
GDExtensionDeviceSessionResultV1 Registry::production_prepare_dispatch_v2(GDExtensionProductionRequestRefV1 ref, const GDExtensionProductionDispatchV2 *input, const void *push, uint32_t bytes, uint32_t expected_contract, bool history_fallback) {
	Lock lock(*this);
	ProductionRequest *r = nullptr;
	RenderingDevice *rd = nullptr;
	Error e = production_request_locked(ref, true, r, rd);
	if (e != OK) {
		ProductionRequest *retained = nullptr;
		RenderingDevice *retained_device = nullptr;
		if (production_request_locked(ref, false, retained, retained_device) == OK && retained->contract_version != expected_contract) {
			return { int32_t(ERR_INVALID_DATA), 0, 0, 0 };
		}
		return { int32_t(e), 0, 0, 0 };
	}
	if (r->contract_version != expected_contract) {
		return { int32_t(ERR_INVALID_DATA), 0, 0, 0 };
	}
	if (!aligned(input) || !production_dto_valid(*input) || input->source_recipe_reserved || input->reserved || input->push_bytes != bytes || (bytes && !push) || !input->groups_x || !input->groups_y || !input->groups_z) {
		return result(ERR_INVALID_PARAMETER, 2);
	}
	const auto value = *input;
	if (!rd->_thread_safe_.try_lock()) {
		return result(ERR_BUSY, 16);
	}
	RdUnlock unlock{ rd->_thread_safe_ };
	return production_prepare_dispatch_locked(*r, *rd, value, push, bytes, history_fallback);
}
GDExtensionDeviceSessionResultV1 Registry::production_prepare_copy_v2(GDExtensionProductionRequestRefV1 ref, const GDExtensionProductionCopyV2 *input, uint32_t expected_contract) {
	const Error contract = production_contract_check(ref, expected_contract);
	if (contract != OK) {
		return { int32_t(contract), 0, 0, 0 };
	}
	if (!aligned(input) || !production_dto_valid(*input) || input->source_recipe_reserved || !input->bytes) {
		return result(ERR_INVALID_PARAMETER, 2);
	}
	const auto value = *input;
	Lock lock(*this);
	ProductionRequest *r = nullptr;
	RenderingDevice *rd = nullptr;
	Error e = production_request_locked(ref, true, r, rd);
	if (e != OK) {
		return result(e, 16);
	}
	ProductionActionCell *a = nullptr;
	e = production_action_locked(*r, value.action_ordinal, GDEXTENSION_PRODUCTION_COPY_V1, a);
	if (e != OK) {
		return result(e, 16);
	}
	if (value.canonical_suboperation != a->declaration.canonical_suboperation || value.source_recipe_substep != a->declaration.source_recipe_substep) {
		return result(ERR_INVALID_DATA);
	}
	if (value.source_slot >= r->resource_count || value.destination_slot >= r->resource_count) {
		return result(ERR_INVALID_DATA, 2);
	}
	const auto &source = r->resources[value.source_slot].declaration, &dest = r->resources[value.destination_slot].declaration;
	if (source.resource_kind != GDEXTENSION_PRODUCTION_STORAGE_V1 || dest.resource_kind != GDEXTENSION_PRODUCTION_STORAGE_V1 || !range(value.source_offset, value.bytes, source.physical_bytes) || !range(value.destination_offset, value.bytes, dest.physical_bytes)) {
		return result(ERR_INVALID_DATA, 2);
	}
	if (!production_use_matches_locked(*r, *a, value.source_slot, value.source_offset, value.bytes, GDEXTENSION_PRODUCTION_READ_V1) || !production_use_matches_locked(*r, *a, value.destination_slot, value.destination_offset, value.bytes, GDEXTENSION_PRODUCTION_WRITE_V1)) {
		return result(ERR_INVALID_DATA, 2);
	}
	if (value.source_slot == value.destination_slot && value.source_offset < value.destination_offset + value.bytes && value.destination_offset < value.source_offset + value.bytes) {
		return result(ERR_INVALID_DATA, 2);
	}
	if (a->prepared) {
		const auto &v = a->copy;
		return result(v.source_slot == value.source_slot && v.destination_slot == value.destination_slot && v.source_offset == value.source_offset && v.destination_offset == value.destination_offset && v.bytes == value.bytes ? OK : ERR_INVALID_DATA);
	}
	a->copy = value;
	a->prepared = true;
	return result(OK);
}
GDExtensionDeviceSessionResultV1 Registry::production_prepare_upload_v2(GDExtensionProductionRequestRefV1 ref, const GDExtensionProductionUploadV2 *input, const void *data, uint64_t bytes, uint32_t expected_contract, bool history_fallback) {
	Lock lock(*this);
	ProductionRequest *r = nullptr;
	RenderingDevice *rd = nullptr;
	Error e = production_request_locked(ref, true, r, rd);
	if (e != OK) {
		ProductionRequest *retained = nullptr;
		RenderingDevice *retained_device = nullptr;
		if (production_request_locked(ref, false, retained, retained_device) == OK && retained->contract_version != expected_contract) {
			return { int32_t(ERR_INVALID_DATA), 0, 0, 0 };
		}
		return { int32_t(e), 0, 0, 0 };
	}
	if (r->contract_version != expected_contract) {
		return { int32_t(ERR_INVALID_DATA), 0, 0, 0 };
	}
	if (!aligned(input) || !production_dto_valid(*input) || input->source_recipe_reserved || input->reserved || !bytes || !data || bytes != input->bytes || bytes > SIZE_MAX) {
		return result(ERR_INVALID_PARAMETER, 2);
	}
	const auto value = *input;
	return production_prepare_upload_locked(*r, value, data, bytes, history_fallback);
}
GDExtensionDeviceSessionResultV1 Registry::production_prepare_upload_locked(ProductionRequest &request, const GDExtensionProductionUploadV2 &value, const void *data, uint64_t bytes, bool history_fallback, ProductionBatchPrepCache *p_batch_cache) {
	ProductionRequest *r = &request;
	if (unlikely(!production_dto_valid(value) || value.reserved || value.source_recipe_reserved || !bytes || !data || bytes != value.bytes || bytes > SIZE_MAX)) {
		return result(ERR_INVALID_PARAMETER, 2);
	}
	ProductionActionCell *a = nullptr;
	Error e = production_action_locked(*r, value.action_ordinal, GDEXTENSION_PRODUCTION_UPLOAD_V1, a);
	if (unlikely(e != OK)) {
		return result(e, 16);
	}
	if (unlikely(history_fallback)) {
		if (!r->native_history_fallback || r->native_static_sealed || r->native_history_selected || r->action_count > r->capacity.suboperations / 2) {
			return result(ERR_INVALID_DATA);
		}
		a = &r->actions[r->action_count + value.action_ordinal];
		if (a->request != r || a->declaration.action_kind != GDEXTENSION_PRODUCTION_UPLOAD_V1) {
			return result(ERR_INVALID_DATA);
		}
	}
	if (unlikely(value.canonical_suboperation != a->declaration.canonical_suboperation || value.source_recipe_substep != a->declaration.source_recipe_substep)) {
		return result(ERR_INVALID_DATA);
	}
	if (unlikely(value.destination_slot >= r->resource_count)) {
		return result(ERR_INVALID_DATA, 2);
	}
	uint64_t dest_physical_bytes = 0;
	if (likely(p_batch_cache != nullptr && !p_batch_cache->slots_survived_unlock && value.destination_slot < p_batch_cache->slots.size())) {
		const auto &bs = p_batch_cache->slots[value.destination_slot];
		if (likely(bs.epoch == p_batch_cache->slot_epoch && (bs.flags & ProductionBatchPrepCache::FLAG_RETAINED_STORAGE) != 0u)) {
			dest_physical_bytes = bs.physical_bytes;
		}
	}
	if (unlikely(dest_physical_bytes == 0ull)) {
		const auto &dest_res = r->resources[value.destination_slot];
		if (unlikely(dest_res.declaration.resource_kind != GDEXTENSION_PRODUCTION_STORAGE_V1)) {
			return result(ERR_INVALID_DATA, 2);
		}
		dest_physical_bytes = dest_res.declaration.physical_bytes;
	}
	if (unlikely(!range(value.destination_offset, bytes, dest_physical_bytes))) {
		return result(ERR_INVALID_DATA, 2);
	}
	bool use_ok = false;
	const auto &ad = a->declaration;
	if (likely(ad.use_count == 1u && ad.first_use < r->use_count)) {
		const auto &cell = r->uses[ad.first_use];
		const auto &u = cell.declaration;
		if (likely(cell.request == r && u.resource_slot == value.destination_slot &&
					(u.access == GDEXTENSION_PRODUCTION_WRITE_V1 || u.access == GDEXTENSION_PRODUCTION_READ_WRITE_V1) &&
					value.destination_offset >= u.byte_offset &&
					range(value.destination_offset - u.byte_offset, bytes, u.byte_size))) {
			use_ok = true;
		}
	} else {
		use_ok = production_use_matches_locked(*r, *a, value.destination_slot, value.destination_offset, bytes, GDEXTENSION_PRODUCTION_WRITE_V1);
	}
	if (unlikely(!use_ok)) {
		return result(ERR_INVALID_DATA, 2);
	}
	if (unlikely(a->prepared)) {
		const auto &v = a->upload;
		return result(v.destination_slot == value.destination_slot && v.destination_offset == value.destination_offset && v.bytes == bytes && !std::memcmp(r->attachment->payload + a->payload_offset, data, size_t(bytes)) ? OK : ERR_INVALID_DATA);
	}
	if (unlikely(!range(r->payload_used, bytes, r->capacity.retained_payload_bytes))) {
		return result(ERR_PARAMETER_RANGE_ERROR, 19);
	}
	a->payload_offset = r->payload_offset + r->payload_used;
	a->payload_bytes = bytes;
	std::memcpy(r->attachment->payload + a->payload_offset, data, size_t(bytes));
	r->payload_used += bytes;
	a->upload = value;
	a->prepared = true;
	return result(OK);
}
GDExtensionDeviceSessionResultV1 Registry::production_prepare_readback_locked(ProductionRequest &request, uint64_t ordinal, uint32_t slot) {
	ProductionRequest *r = &request;
	ProductionActionCell *a = nullptr;
	Error e = production_action_locked(*r, ordinal, GDEXTENSION_PRODUCTION_READBACK_V1, a);
	if (e != OK) {
		return result(e, 16);
	}
	if (slot >= r->readback_count || a->declaration.readback_slot != slot || r->readbacks[slot].declaration.copy_action_ordinal != ordinal) {
		return result(ERR_INVALID_DATA, 2);
	}
	const auto &readback = r->readbacks[slot].declaration;
	if (!production_use_matches_locked(*r, *a, readback.resource_slot, readback.byte_offset, readback.byte_size, GDEXTENSION_PRODUCTION_READ_V1)) {
		return result(ERR_INVALID_DATA, 2);
	}
	if (a->prepared) {
		return result(a->readback_slot == slot ? OK : ERR_INVALID_DATA);
	}
	if (readback.source_kind == GDEXTENSION_PRODUCTION_READBACK_NATIVE_OUTPUT_GUARD_V1) {
		auto &resource = r->resources[readback.resource_slot];
		if (resource.imported || resource.owned_serial || resource.use_count || resource.output_alias_prepared ||
				(resource.output_guard_readonly && (resource.output_guard_finalizer != readback.producer_action_ordinal || resource.output_guard_consumer != ordinal))) {
			return result(ERR_INVALID_DATA, 2);
		}
		if (resource.output_guard_history) {
			return result(ERR_INVALID_DATA);
		}
		resource.output_guard_readonly = true;
		resource.output_guard_finalizer = readback.producer_action_ordinal;
		resource.output_guard_consumer = ordinal;
	}
	a->readback_slot = slot;
	a->prepared = true;
	return result(OK);
}
GDExtensionDeviceSessionResultV1 Registry::production_prepare_readback_v2(GDExtensionProductionRequestRefV1 ref, uint64_t ordinal, uint32_t slot, uint32_t expected_contract) {
	Lock lock(*this);
	ProductionRequest *r = nullptr;
	RenderingDevice *rd = nullptr;
	Error e = production_request_locked(ref, true, r, rd);
	if (e != OK) {
		ProductionRequest *retained = nullptr;
		RenderingDevice *retained_device = nullptr;
		if (production_request_locked(ref, false, retained, retained_device) == OK && retained->contract_version != expected_contract) {
			return { int32_t(ERR_INVALID_DATA), 0, 0, 0 };
		}
		return { int32_t(e), 0, 0, 0 };
	}
	if (r->contract_version != expected_contract) {
		return { int32_t(ERR_INVALID_DATA), 0, 0, 0 };
	}
	return production_prepare_readback_locked(*r, ordinal, slot);
}
GDExtensionDeviceSessionResultV1 Registry::production_prepare_batch_v1(const AngeProductionPrepareBatchInputV1 *p_input, AngeProductionPrepareBatchResultV1 *r_result) {
	if (!aligned(r_result)) {
		return result(ERR_INVALID_PARAMETER, 2);
	}
	*r_result = {};
	r_result->abi = { 1u, sizeof(AngeProductionPrepareBatchResultV1), 0ull };
	if (!aligned(p_input) || p_input->abi.abi_version != 1u || p_input->abi.struct_size != sizeof(AngeProductionPrepareBatchInputV1) || p_input->abi.reserved != 0ull ||
			p_input->pad0 || p_input->pad1 || p_input->pad2 || p_input->pad3 || p_input->pad4 || p_input->pad5 || p_input->pad6 ||
			(p_input->unit_import_count && !aligned(p_input->unit_imports)) ||
			(p_input->storage_import_count && !aligned(p_input->storage_imports)) ||
			(p_input->set_create_count && !aligned(p_input->set_creates)) ||
			(p_input->set_binding_count && !aligned(p_input->set_bindings)) ||
			(p_input->upload_count && !aligned(p_input->uploads)) ||
			(p_input->dispatch_count && !aligned(p_input->dispatches)) ||
			(p_input->readback_count && !aligned(p_input->readbacks))) {
		r_result->status = result(ERR_INVALID_PARAMETER, 2);
		return r_result->status;
	}
	auto fail = [&](uint32_t p_stage, uint32_t p_index, GDExtensionDeviceSessionResultV1 p_status) {
		r_result->failed_stage = p_stage;
		r_result->failed_index = p_index;
		r_result->status = p_status;
		return p_status;
	};
	Lock lock(*this);
	ProductionRequest *request = nullptr;
	RenderingDevice *rd = nullptr;
	Error error = production_request_locked(p_input->request, true, request, rd);
	if (error != OK) {
		ProductionRequest *retained = nullptr;
		RenderingDevice *retained_device = nullptr;
		if (production_request_locked(p_input->request, false, retained, retained_device) == OK && retained->contract_version != 2u) {
			return fail(0, 0, { int32_t(ERR_INVALID_DATA), 0, 0, 0 });
		}
		return fail(0, 0, result(error, 16));
	}
	if (request->contract_version != 2u) {
		return fail(0, 0, { int32_t(ERR_INVALID_DATA), 0, 0, 0 });
	}
	const bool need_rd_initial = p_input->unit_import_count > 0u || p_input->storage_import_count > 0u;
	bool rd_locked = false;
	if (need_rd_initial) {
		if (!rd->_thread_safe_.try_lock()) {
			return fail(0, 0, result(ERR_BUSY, 16));
		}
		rd_locked = true;
	}
	struct ConditionalRdUnlock {
		RenderingDevice *&rd;
		bool &locked;
		~ConditionalRdUnlock() {
			if (locked && rd) {
				rd->_thread_safe_.unlock();
				locked = false;
			}
		}
	} rd_unlock{ rd, rd_locked };

	static thread_local std::unique_ptr<ProductionBatchPrepCache> tls_batch_cache_ptr;
	if (unlikely(!tls_batch_cache_ptr)) {
		tls_batch_cache_ptr = std::make_unique<ProductionBatchPrepCache>();
	}
	ProductionBatchPrepCache &tls_batch_cache = *tls_batch_cache_ptr;
	const uint64_t batch_phys_epoch = retained_physical_epoch.load(std::memory_order_acquire);
	tls_batch_cache.begin_slots(request->resource_count, this, rd, request->attachment->serial, batch_phys_epoch);

	// Stage 1: Unit imports.
	for (uint32_t i = 0; i < p_input->unit_import_count; ++i) {
		const auto &item = p_input->unit_imports[i];
		if (unlikely(item.reserved)) {
			return fail(1, i, result(ERR_INVALID_PARAMETER, 2));
		}
		const auto res = production_import_unit_locked(*request, *rd, item.resource_slot, item.backing, &tls_batch_cache);
		if (unlikely(res.native_error != OK)) {
			return fail(1, i, res);
		}
		++r_result->units_done;
	}

	// Stage 2: Storage imports (single-lookup 8-entry lookahead pipeline).
	if (p_input->storage_import_count > 0u) {
		const auto s_res = production_import_storage_batch_locked(
				*request, *rd, p_input->storage_imports, p_input->storage_import_count, r_result->storages_done, &tls_batch_cache);
		if (unlikely(s_res.native_error != OK)) {
			return fail(2, r_result->storages_done, s_res);
		}
	}

	// Stage 3: Set creates (8-way software-pipelined persistent cache hits directly under Lock;
	// inline RT scene-depth persistent hit fast path + normal misses without control-cell roundtrips).
	for (uint32_t i = 0; i < p_input->set_create_count;) {
		uint32_t batch_consumed = 0u;
		uint32_t batch_failed_idx = 0u;
		const auto batch_res = production_set_create_batch_fast_locked(
				*request, p_input->set_creates, p_input->set_create_count, p_input->set_bindings, p_input->set_binding_count, i, batch_consumed, batch_failed_idx, &tls_batch_cache);
		if (batch_consumed > 0u) {
			r_result->sets_done += batch_consumed;
			i += batch_consumed;
		}
		if (unlikely(batch_res.native_error != OK)) {
			return fail(3, batch_failed_idx, batch_res);
		}
		if (i >= p_input->set_create_count) {
			break;
		}
		const auto &item = p_input->set_creates[i];
		if (item.reserved || !item.binding_count || item.first_binding > p_input->set_binding_count ||
				item.binding_count > p_input->set_binding_count - item.first_binding) {
			return fail(3, i, result(ERR_INVALID_PARAMETER, 2));
		}
		const GDExtensionProductionSetBindingV1 *bindings = p_input->set_bindings + item.first_binding;
		bool handled = false;
		uint32_t miss_kind = 0u;
		GDExtensionDeviceSessionResultV1 res = production_set_create_try_fast_locked(
				*request, item.resource_slot, item.unit_slot, item.shader_set, bindings, item.binding_count, handled, &miss_kind, &tls_batch_cache);
		if (!handled) {
			// On the render thread, handle scene-depth Set-1 persistent hits inline without
			// cycling ProductionControl 4x per frame.
			if (miss_kind == 2u && rd && rd->render_thread_id == Thread::get_caller_id() &&
					request->control.state == ProductionControlState::OWNER_CONSUMED &&
					request->creating_set_count == 0) {
				const uint64_t saved_perm_epoch = resource_permission_epoch.load(std::memory_order_acquire);
				const uint64_t saved_phys_epoch = retained_physical_epoch.load(std::memory_order_acquire);
				const ProductionRequest *saved_req_ptr = request;
				const uint64_t saved_req_serial = request->serial;
				res = production_set_create_scene_depth_rt_locked(
						*request, *rd, item.resource_slot, item.unit_slot, item.shader_set, bindings, item.binding_count, handled, rd_locked);
				const bool phys_changed = retained_physical_epoch.load(std::memory_order_acquire) != saved_phys_epoch;
				const bool perm_changed = resource_permission_epoch.load(std::memory_order_acquire) != saved_perm_epoch;
				if (unlikely(phys_changed || perm_changed || request != saved_req_ptr || request->serial != saved_req_serial ||
							request->cancelled || request->release_started || request->frozen ||
							!request->attachment || request->attachment->closing ||
							request->control.state != ProductionControlState::OWNER_CONSUMED)) {
					tls_batch_cache.invalidate_slots(phys_changed || request != saved_req_ptr || request->serial != saved_req_serial || !request->attachment || request->attachment->closing);
					error = production_request_locked(p_input->request, true, request, rd);
					if (error != OK) {
						if (handled && res.native_error == OK) {
							++r_result->sets_done;
							return fail(3, i + 1u, result(error, 16));
						}
						return fail(3, i, result(error, 16));
					}
				} else if (handled) {
					tls_batch_cache.invalidate_slot(item.resource_slot);
				}
				if (handled && res.native_error != OK) {
					return fail(3, i, res);
				}
			}
			// On the render thread, handle cacheable normal-set misses directly under
			// Registry::Lock + RD lock without dropping/reacquiring RD lock or cycling
			// the control cell 4x per miss.
			if (!handled && miss_kind == 1u && rd && rd->render_thread_id == Thread::get_caller_id() &&
					request->control.state == ProductionControlState::OWNER_CONSUMED &&
					request->creating_set_count == 0) {
				if (!rd_locked && rd->_thread_safe_.try_lock()) {
					rd_locked = true;
				}
				if (rd_locked) {
					res = production_set_create_miss_rt_locked(
							*request, *rd, item.resource_slot, item.unit_slot, item.shader_set, bindings, item.binding_count, handled);
					if (handled) {
						if (res.native_error != OK) {
							return fail(3, i, res);
						}
						if (unlikely(request->cancelled || request->release_started || request->frozen ||
									request->attachment->closing || request->control.state != ProductionControlState::OWNER_CONSUMED)) {
							tls_batch_cache.invalidate_slots();
							error = production_request_locked(p_input->request, true, request, rd);
							if (error != OK) {
								++r_result->sets_done;
								return fail(3, i + 1u, result(error, 16));
							}
						}
					}
				}
			}
			if (!handled) {
				if (rd_locked) {
					rd->_thread_safe_.unlock();
					rd_locked = false;
				}
				const uint64_t saved_perm_epoch = resource_permission_epoch.load(std::memory_order_acquire);
				const uint64_t saved_phys_epoch = retained_physical_epoch.load(std::memory_order_acquire);
				const ProductionRequest *saved_req_ptr = request;
				const uint64_t saved_req_serial = request->serial;
				unlock_mutex_for_call();
				res = production_set_create(p_input->request, item.resource_slot, item.unit_slot, item.shader_set, bindings, item.binding_count);
				relock_mutex_after_call();
				if (res.native_error != OK) {
					tls_batch_cache.invalidate_slots(true);
					return fail(3, i, res);
				}
				// Re-resolve request; RD lock will be re-acquired once before Stage 5 if needed.
				error = production_request_locked(p_input->request, true, request, rd);
				const bool phys_changed = retained_physical_epoch.load(std::memory_order_acquire) != saved_phys_epoch;
				if (error != OK || request != saved_req_ptr || request->serial != saved_req_serial ||
						phys_changed ||
						resource_permission_epoch.load(std::memory_order_acquire) != saved_perm_epoch ||
						request->cancelled || request->frozen || request->attachment->closing) {
					tls_batch_cache.invalidate_slots(phys_changed || error != OK || request != saved_req_ptr || request->serial != saved_req_serial || request->attachment->closing);
				} else {
					// resource_permission_epoch did not advance while unlocked, so no
					// physical resource or persistent set was closed/retired; preserve
					// previously verified slots and only clear the newly created slot.
					tls_batch_cache.invalidate_slot(item.resource_slot);
				}
				if (error != OK) {
					++r_result->sets_done;
					return fail(3, i + 1u, result(error, 16));
				}
			}
		} else if (res.native_error != OK) {
			return fail(3, i, res);
		}
		++r_result->sets_done;
		++i;
	}

	// Stage 4: Context / data uploads.
	for (uint32_t i = 0; i < p_input->upload_count; ++i) {
#if defined(__GNUC__) || defined(__clang__)
		if (i + 4u < p_input->upload_count) {
			const auto &pf_up = p_input->uploads[i + 4u].upload;
			if (likely(pf_up.action_ordinal < request->action_count)) {
				const auto &pf_act = request->actions[pf_up.action_ordinal];
				__builtin_prefetch(&pf_act, 1, 1);
				if (likely(pf_act.declaration.first_use < request->use_count)) {
					__builtin_prefetch(&request->uses[pf_act.declaration.first_use], 0, 1);
				}
			}
		}
#endif
		const auto &item = p_input->uploads[i];
		const auto res = production_prepare_upload_locked(*request, item.upload, item.payload, item.payload_bytes, false, &tls_batch_cache);
		if (unlikely(res.native_error != OK)) {
			return fail(4, i, res);
		}
		++r_result->uploads_done;
	}

	// Stage 5: Dispatches (acquire RD lock once here if not already held).
	if (p_input->dispatch_count > 0u) {
		if (!rd_locked) {
			if (!rd->_thread_safe_.try_lock()) {
				return fail(5, 0, result(ERR_BUSY, 16));
			}
			rd_locked = true;
		}
		tls_batch_cache.begin_units(request->resource_count, this, rd, request->attachment->serial, retained_physical_epoch.load(std::memory_order_acquire));
	}
	for (uint32_t i = 0; i < p_input->dispatch_count; ++i) {
#if defined(__GNUC__) || defined(__clang__)
		if (i + 4u < p_input->dispatch_count) {
			const auto &pf_d = p_input->dispatches[i + 4u].dispatch;
			if (likely(pf_d.action_ordinal < request->action_count)) {
				__builtin_prefetch(&request->actions[pf_d.action_ordinal], 1, 1);
			}
			if (likely(pf_d.first_set_slot < tls_batch_cache.verified_sets.size())) {
				__builtin_prefetch(&tls_batch_cache.verified_sets[pf_d.first_set_slot], 0, 1);
			}
		}
		if (i + 2u < p_input->dispatch_count) {
			const auto &pf_d2 = p_input->dispatches[i + 2u].dispatch;
			if (likely(pf_d2.action_ordinal < request->action_count)) {
				const auto &pf_act2 = request->actions[pf_d2.action_ordinal];
				const uint32_t fu = pf_act2.declaration.first_use;
				const uint32_t uc = pf_act2.declaration.use_count;
				if (likely(fu < request->use_count)) {
					const uint32_t lim = MIN(uc, MIN(12u, request->use_count - fu));
					for (uint32_t u = 0; u < lim; ++u) {
						__builtin_prefetch(&request->uses[fu + u].declaration, 0, 1);
					}
				}
			}
		}
#endif
		const auto &item = p_input->dispatches[i];
		if (unlikely(item.push_bytes > UINT32_MAX)) {
			return fail(5, i, result(ERR_INVALID_PARAMETER, 2));
		}
		const auto res = production_prepare_dispatch_locked(*request, *rd, item.dispatch, item.push_data, uint32_t(item.push_bytes), false, &tls_batch_cache);
		if (unlikely(res.native_error != OK)) {
			return fail(5, i, res);
		}
		++r_result->dispatches_done;
	}
	if (rd_locked) {
		rd->_thread_safe_.unlock();
		rd_locked = false;
	}

	// Stage 6: Readbacks.
	for (uint32_t i = 0; i < p_input->readback_count; ++i) {
		const auto &item = p_input->readbacks[i];
		if (item.reserved) {
			return fail(6, i, result(ERR_INVALID_PARAMETER, 2));
		}
		const auto res = production_prepare_readback_locked(*request, item.copy_action_ordinal, item.readback_slot);
		if (res.native_error != OK) {
			return fail(6, i, res);
		}
		++r_result->readbacks_done;
	}

	r_result->failed_stage = 0;
	r_result->failed_index = 0;
	r_result->status = result(OK);
	return r_result->status;
}
GDExtensionDeviceSessionResultV1 Registry::production_control_receipt(GDExtensionProductionRequestRefV1 ref, uint64_t expected, GDExtensionProductionControlReceiptV1 *out) {
	if (!aligned(out)) {
		return result(ERR_INVALID_PARAMETER);
	}
	*out = {};
	Lock lock(*this);
	ProductionRequest *request = nullptr;
	RenderingDevice *rd = nullptr;
	const Error error = production_request_locked(ref, false, request, rd);
	if (error != OK) {
		return result(error);
	}
	const auto &cell = request->control;
	if (expected && cell.serial != expected) {
		return result(ERR_DOES_NOT_EXIST);
	}
	GDExtensionProductionControlReceiptV1 receipt{};
	receipt.abi = production_dto_abi<GDExtensionProductionControlReceiptV1>();
	receipt.registry_instance = instance;
	receipt.request_serial = request->serial;
	receipt.control_serial = cell.serial;
	if (!cell.serial) {
		*out = receipt; // NONE: reservation alone never admitted a control.
		return result(OK);
	}
	if (cell.input.request_serial != request->serial) {
		return result(ERR_INVALID_DATA);
	}
	switch (cell.input.kind) {
		case ProductionControlKind::OBSERVE:
			receipt.kind = GDEXTENSION_PRODUCTION_CONTROL_RECEIPT_KIND_OBSERVE_V1;
			break;
		case ProductionControlKind::CANCEL:
			receipt.kind = GDEXTENSION_PRODUCTION_CONTROL_RECEIPT_KIND_CANCEL_V1;
			break;
		case ProductionControlKind::RELEASE:
			receipt.kind = GDEXTENSION_PRODUCTION_CONTROL_RECEIPT_KIND_RELEASE_V1;
			break;
		case ProductionControlKind::STORAGE_CREATE:
			receipt.kind = GDEXTENSION_PRODUCTION_CONTROL_RECEIPT_KIND_STORAGE_CREATE_V1;
			break;
		case ProductionControlKind::SET_CREATE:
			receipt.kind = GDEXTENSION_PRODUCTION_CONTROL_RECEIPT_KIND_SET_CREATE_V1;
			break;
		case ProductionControlKind::RASTER_CREATE:
			receipt.kind = GDEXTENSION_PRODUCTION_CONTROL_RECEIPT_KIND_RASTER_CREATE_V1;
			break;
		case ProductionControlKind::RECORD:
			receipt.kind = GDEXTENSION_PRODUCTION_CONTROL_RECEIPT_KIND_RECORD_V1;
			break;
	}
	switch (cell.state) {
		case ProductionControlState::PENDING:
			receipt.state = GDEXTENSION_PRODUCTION_CONTROL_RECEIPT_PENDING_V1;
			break;
		case ProductionControlState::QUEUED:
			receipt.state = GDEXTENSION_PRODUCTION_CONTROL_RECEIPT_QUEUED_V1;
			break;
		case ProductionControlState::EXECUTING:
			receipt.state = GDEXTENSION_PRODUCTION_CONTROL_RECEIPT_EXECUTING_V1;
			break;
		case ProductionControlState::RETURNED:
			receipt.state = GDEXTENSION_PRODUCTION_CONTROL_RECEIPT_RETURNED_V1;
			break;
		case ProductionControlState::OWNER_CONSUMED:
			receipt.state = GDEXTENSION_PRODUCTION_CONTROL_RECEIPT_OWNER_CONSUMED_V1;
			break;
	}
	if (cell.record_history.schedule_result_valid) {
		receipt.schedule_result_valid = 1;
		receipt.last_schedule_result = cell.record_history.last_schedule_result;
	}
	if (cell.state == ProductionControlState::RETURNED || cell.state == ProductionControlState::OWNER_CONSUMED) {
		if (cell.output.request_serial != request->serial || cell.output.control_serial != cell.serial) {
			return result(ERR_INVALID_DATA);
		}
		receipt.result_valid = 1;
		receipt.control_result = cell.output.result;
	}
	*out = receipt;
	return result(OK);
}

Error Registry::production_observe_service(GDExtensionProductionRequestRefV1 ref, const GDExtensionProductionServiceBudgetV1 &budget, GDExtensionProductionReportV2 *r_fast_report, bool *r_fast_report_ready) {
	if (r_fast_report_ready) {
		*r_fast_report_ready = false;
	}
	// Zero query has no queue admission, ref retention, or native service.
	if (!budget.controls || !budget.receipts || !budget.passes || !budget.deadline_micros) {
		return OK;
	}
	auto try_fast_observe_locked = [&](const ProductionRequest &p_request, GDExtensionProductionReportV2 &r_snap) -> bool {
		if (p_request.capture_inflight || p_request.continuation_inflight ||
				p_request.effects_pending || p_request.source_device_lost ||
				p_request.compute_list_open || p_request.draw_list_open ||
				p_request.maintenance_serial ||
				p_request.disposal_group_head != UINT32_MAX ||
				p_request.output_owner_cursor != UINT32_MAX ||
				p_request.output_owner_head != UINT32_MAX ||
				p_request.native_prepared_unread || p_request.native_batch_pending_ack ||
				p_request.attachment->closing ||
				!device_records[p_request.attachment->device].live ||
				production_material_qualification_needs_maintenance_locked(p_request)
#ifdef TESTS_ENABLED
				|| test_production_before_maintenance
#endif
		) {
			return false;
		}
		if (!p_request.cancelled && !p_request.release_started && p_request.has_native_output_action) {
			for (uint32_t i = 0; i < p_request.action_count; ++i) {
				const auto &observer = p_request.actions[i].camera_ready_subscriber;
				if (observer.registry && !observer.released && !observer.subscribed) {
					return false;
				}
			}
		}
		const uint32_t res_count = p_request.resource_count;
		const ProductionResourceSlot *const res_ptr = p_request.resources;
		for (uint32_t i = 0; i < res_count; ++i) {
#if defined(__GNUC__) || defined(__clang__)
			if (i + 4u < res_count) {
				__builtin_prefetch(&res_ptr[i + 4u], 0, 1);
			}
#endif
			if (unlikely(res_ptr[i].retiring && !res_ptr[i].returned)) {
				return false;
			}
		}
		GDExtensionProductionReportV2 snap = {};
		production_report_locked(p_request, snap);
		if (snap.cause.native_error == OK &&
				p_request.action_count > 0 &&
				snap.recorded_action_end == p_request.action_count &&
				snap.captured_segment > 0 &&
				snap.possible_obligations == 0 &&
				snap.known_obligations == snap.complete_obligations &&
				snap.physical_returns_pending == 0 &&
				snap.ready_readbacks == p_request.readback_count &&
				snap.captured_segment == snap.acknowledged_segment) {
			r_snap = snap;
			return true;
		}
		return false;
	};
	uint64_t serial = 0;
	bool returned = false;
	{
		Lock lock(*this);
		ProductionRequest *request = nullptr;
		RenderingDevice *rd = nullptr;
		const Error error = production_request_locked(ref, false, request, rd);
		if (error != OK) {
			return error;
		}
		auto &cell = request->control;
		if (cell.state != ProductionControlState::OWNER_CONSUMED) {
			if (cell.input.kind != ProductionControlKind::OBSERVE || cell.input.consumed_operation) {
				return ERR_BUSY;
			}
			serial = cell.serial;
			if (cell.state == ProductionControlState::PENDING && !service_budget_active(cell.input.budget)) {
				// This exact turn never published. Return only its proven no-effect
				// result; a retry cannot renew the original immutable authorization.
				cell.output = {};
				cell.output.request_serial = request->serial;
				cell.output.control_serial = cell.serial;
				cell.output.result = result(OK);
				production_report_locked(*request, cell.output.report);
				cell.state = ProductionControlState::RETURNED;
			}
			returned = cell.state == ProductionControlState::RETURNED;
			if (returned && cell.output.output_generation.native_released) {
				// Only an exact original consumer accepting the full internal result
				// may consume it. The current public observe DTO has no such field.
				return ERR_UNAVAILABLE;
			}
		} else {
			GDExtensionProductionReportV2 snap = {};
			if (try_fast_observe_locked(*request, snap)) {
				if (r_fast_report && r_fast_report_ready) {
					*r_fast_report = snap;
					*r_fast_report_ready = true;
				}
				return OK;
			}
		}
	}
	if (returned) {
		ProductionControlOutput output = {};
		const Error error = production_control_consume(ref, serial, &output);
		if (error != OK) {
			return error;
		}
		// If a stale async OBSERVE turn returned earlier (e.g. ERR_BUSY while readbacks were
		// still in flight) and the request now satisfies fast-path completion under an active
		// budget, deliver the fresh completed snapshot in this same call instead of wasting a frame.
		if (output.result.native_error == OK ||
				(output.result.native_error == ERR_BUSY && service_budget_active(budget))) {
			Lock lock(*this);
			ProductionRequest *request = nullptr;
			RenderingDevice *rd = nullptr;
			if (production_request_locked(ref, false, request, rd) == OK &&
					request->control.state == ProductionControlState::OWNER_CONSUMED) {
				GDExtensionProductionReportV2 snap = {};
				if (try_fast_observe_locked(*request, snap)) {
					if (r_fast_report && r_fast_report_ready) {
						*r_fast_report = snap;
						*r_fast_report_ready = true;
					}
					return OK;
				}
			}
		}
		// A nonzero retry consumes only the original turn, regardless of its
		// offered deadline/reduction. A fresh turn requires a subsequent call.
		return Error(output.result.native_error);
	}
	// Expiry cannot report a successful service return while an original turn
	// remains outstanding. Zero queries above deliberately preserve custody.
	if (!service_budget_active(budget)) {
		return serial ? ERR_BUSY : OK;
	}
	if (!serial) {
		const Error error = production_control_accept(ref, ProductionControlKind::OBSERVE, &serial, &budget);
		if (error != OK) {
			return error;
		}
	}
	// A live caller reduction may retry the retained immutable pending turn.
	// Even owner == RT publishes to the original FIFO and never executes inline.
	const Error scheduled = production_control_schedule(ref, serial);
	if (scheduled != OK) {
		return scheduled;
	}
	return ERR_BUSY;
}

namespace {
template <typename Input, typename Output>
bool production_observe_disjoint(const Input *p_input, const Output *p_output) {
	const uintptr_t a = uintptr_t(p_input), b = uintptr_t(p_output);
	return a <= UINTPTR_MAX - sizeof(Input) && b <= UINTPTR_MAX - sizeof(Output) &&
			(a + sizeof(Input) <= b || b + sizeof(Output) <= a);
}
GDExtensionProductionOutputGenerationResultV1 project_output_generation(const ProductionOutputGenerationResult &p_original) {
	GDExtensionProductionOutputGenerationResultV1 out{};
	out.abi = production_dto_abi<GDExtensionProductionOutputGenerationResultV1>();
	if (!p_original.native_released) {
		return out;
	}
	out.registry_instance = p_original.registry_instance;
	out.request_serial = p_original.request_serial;
	out.control_serial = p_original.control_serial;
	out.root_serial = p_original.root_serial;
	out.particles = p_original.particles;
	out.generation = p_original.generation;
	out.root_source = p_original.root_source;
	out.unused_slots = p_original.unused_slots;
	out.returned_slots = p_original.returned_slots;
	out.terminal_kind = 1; // Original generation Released, never per-slot/E05 ACK.
	out.native_released = 1;
	return out;
}
} // namespace

GDExtensionDeviceSessionResultV1 Registry::production_observe_v3(GDExtensionProductionRequestRefV1 ref, const GDExtensionProductionServiceBudgetV1 *budget, GDExtensionProductionObserveResultV3 *out) {
	const Error contract = production_contract_check(ref, 2);
	if (contract != OK) {
		return result(contract);
	}
	if (!aligned(budget) || !production_dto_valid(*budget) || budget->reserved || !aligned(out) || !production_observe_disjoint(budget, out)) {
		return result(ERR_INVALID_PARAMETER);
	}
	// Existing service keeps terminal results RETURNED for this exact consumer.
	// It continues to consume ordinary nonterminal turns with the old rules.
	GDExtensionProductionReportV2 fast_report{};
	bool fast_report_ready = false;
	const Error service = production_observe_service(ref, *budget, &fast_report, &fast_report_ready);
	if (likely(fast_report_ready && service == OK)) {
		GDExtensionProductionObserveResultV3 projected{};
		projected.abi = production_dto_abi<GDExtensionProductionObserveResultV3>();
		projected.report = fast_report;
		projected.output_generation.abi = production_dto_abi<GDExtensionProductionOutputGenerationResultV1>();
		*out = projected;
		return result(OK);
	}
	Lock lock(*this);
	ProductionRequest *request = nullptr;
	RenderingDevice *rd = nullptr;
	const Error resolved = production_request_locked(ref, false, request, rd);
	if (resolved != OK) {
		return result(resolved);
	}
	GDExtensionProductionObserveResultV3 projected{};
	projected.abi = production_dto_abi<GDExtensionProductionObserveResultV3>();
	production_report_locked(*request, projected.report);
	projected.output_generation.abi = production_dto_abi<GDExtensionProductionOutputGenerationResultV1>();
	const auto &cell = request->control;
	if (cell.state == ProductionControlState::RETURNED && cell.input.kind == ProductionControlKind::OBSERVE && cell.output.output_generation.native_released) {
		projected.output_generation = project_output_generation(cell.output.output_generation);
		*out = projected;
		return cell.output.result;
	}
	*out = projected;
	return result(service);
}

GDExtensionDeviceSessionResultV1 Registry::production_output_return_consume(GDExtensionProductionRequestRefV1 ref, const GDExtensionProductionOutputGenerationRefV1 *expected, GDExtensionProductionOutputGenerationResultV1 *out) {
	const Error contract = production_contract_check(ref, 2);
	if (contract != OK) {
		return result(contract);
	}
	if (!aligned(expected) || !production_dto_valid(*expected) || !aligned(out) || !production_observe_disjoint(expected, out)) {
		return result(ERR_INVALID_PARAMETER);
	}
	Lock lock(*this);
	ProductionRequest *request = nullptr;
	RenderingDevice *rd = nullptr;
	const Error resolved = production_request_locked(ref, false, request, rd);
	if (resolved != OK) {
		return result(resolved);
	}
	auto &cell = request->control;
	if (!expected->control_serial || cell.serial != expected->control_serial || cell.state == ProductionControlState::OWNER_CONSUMED) {
		return result(ERR_DOES_NOT_EXIST);
	}
	if (cell.state != ProductionControlState::RETURNED) {
		return result(ERR_BUSY);
	}
	const auto &terminal = cell.output.output_generation;
	if (cell.input.kind != ProductionControlKind::OBSERVE || cell.input.request_serial != request->serial ||
			cell.output.request_serial != request->serial || cell.output.control_serial != cell.serial || !terminal.native_released ||
			terminal.registry_instance != instance || terminal.request_serial != request->serial || terminal.control_serial != cell.serial ||
			!terminal.root_serial || !terminal.particles || !terminal.generation ||
			expected->registry_instance != terminal.registry_instance || expected->request_serial != terminal.request_serial ||
			expected->control_serial != terminal.control_serial || expected->root_serial != terminal.root_serial ||
			expected->particles != terminal.particles || expected->generation != terminal.generation) {
		return result(ERR_INVALID_DATA);
	}
	// Bind the real consumed terminal to its original paid placement row before
	// a subsequent control replaces this OBSERVE cell. No numeric caller grant.
	for (uint32_t i = 0; i < request->resource_count; ++i) {
		auto &resource = request->resources[i];
		if (resource.metadata_generation_bound && resource.metadata_root_serial == terminal.root_serial) {
			resource.metadata_consumed_control_serial = terminal.control_serial;
			resource.metadata_consumed_particles = terminal.particles;
			resource.metadata_consumed_generation = terminal.generation;
		}
	}
	const auto projected = project_output_generation(terminal);
	// Same original RETURNED -> OWNER_CONSUMED transition as internal consume,
	// under the original lock. No callback, native append or E05 ACK is issued.
	cell.state = ProductionControlState::OWNER_CONSUMED;
	*out = projected;
	return result(OK);
}

GDExtensionDeviceSessionResultV1 Registry::production_observe_v2(GDExtensionProductionRequestRefV1 ref, const GDExtensionProductionServiceBudgetV1 *budget, GDExtensionProductionReportV2 *out, uint32_t expected_contract) {
	const Error contract = production_contract_check(ref, expected_contract);
	if (contract != OK) {
		return { int32_t(contract), 0, 0, 0 };
	}
	if (!aligned(budget) || !production_dto_valid(*budget) || budget->reserved || !aligned(out)) {
		return result(ERR_INVALID_PARAMETER, 2);
	}
	GDExtensionProductionReportV2 fast_report{};
	bool fast_report_ready = false;
	const Error service = production_observe_service(ref, *budget, &fast_report, &fast_report_ready);
	if (likely(fast_report_ready && service == OK)) {
		*out = fast_report;
		return result(OK);
	}
	Lock lock(*this);
	ProductionRequest *r = nullptr;
	RenderingDevice *rd = nullptr;
	Error e = production_request_locked(ref, false, r, rd);
	if (e != OK) {
		return result(e, 16);
	}
	production_report_locked(*r, *out);
	return result(service);
}
void Registry::production_report_locked(const ProductionRequest &r, GDExtensionProductionReportV2 &report) const {
	if (r.capture_inflight || r.continuation_inflight) {
		report = {};
		report.abi = production_dto_abi<GDExtensionProductionReportV2>();
		report.operation = r.operation;
		report.revision = r.revision;
		report.cause = result(ERR_BUSY, 16);
		return;
	}
	production_report_contents_locked(r, report);
}

Error Registry::production_report_contents_locked(const ProductionRequest &r, GDExtensionProductionReportV2 &report, Error *r_native_cause) const {
	report = {};
	report.abi = production_dto_abi<GDExtensionProductionReportV2>();
	report.operation = r.operation;
	report.revision = r.revision;
	// Private contents projection returns structural validity separately from
	// native diagnostics. Its caller retains the original Registry lock and,
	// when capture is nonzero, authenticates the one executing OBSERVE frame.
	if (r.resource_count > r.capacity.resources || (r.resource_count && !r.resources) || r.readback_count > r.capacity.readbacks || (r.readback_count && !r.readbacks) || (r.capacity.return_cells && !r.returns)) {
		report.cause = result(ERR_INVALID_DATA, 16);
		return ERR_INVALID_DATA;
	}
	// Recording/segment/ACK frontiers remain owned by the original record window.
	report.recorded_action_end = r.next_action;
	report.action_count = r.action_count;
	report.captured_segment = r.segment.segment;
	report.acknowledged_segment = r.acknowledged_segment;
	report.cancelled = r.cancelled;
	report.possible_obligations = uint32_t(r.effects_pending) + uint32_t(r.source_device_lost);
	if (r.graph_count > r.capacity.graph_memberships || r.native_count > r.capacity.native_memberships || uint64_t(r.graph_count) + r.native_count > UINT32_MAX) {
		report.cause = result(ERR_INVALID_DATA, 16);
		return ERR_INVALID_DATA;
	}
	report.fact_count = r.graph_count + r.native_count;
	{
		const uint32_t res_count = r.resource_count;
		const ProductionResourceSlot *const res_ptr = r.resources;
		for (uint32_t i = 0; i < res_count; ++i) {
#if defined(__GNUC__) || defined(__clang__)
			if (i + 4u < res_count) {
				__builtin_prefetch(&res_ptr[i + 4u], 0, 1);
				__builtin_prefetch(reinterpret_cast<const uint8_t *>(&res_ptr[i + 4u]) + 128, 0, 1);
			}
#endif
			const auto &slot = res_ptr[i];
			report.possible_obligations += slot.transfer_pending;
			report.physical_returns_pending += slot.metadata_data != nullptr;
			report.physical_returns_pending += !slot.output_predecessor_view.is_empty();
		}
	}
	Error cause = OK;
	{
		const uint32_t g_count = r.graph_count;
		const ProductionGraphCell *const g_ptr = r.graphs;
		for (uint32_t i = 0; i < g_count; ++i) {
#if defined(__GNUC__) || defined(__clang__)
			if (i + 4u < g_count) {
				__builtin_prefetch(&g_ptr[i + 4u], 0, 1);
			}
#endif
			if (unlikely(!g_ptr || g_ptr[i].request != &r)) {
				report.cause = result(ERR_INVALID_DATA, 16);
				return ERR_INVALID_DATA;
			}
			report.possible_obligations += g_ptr[i].pending;
		}
	}
	{
		const uint32_t n_count = r.native_count;
		const ProductionNativeCell *const n_ptr = r.natives;
		for (uint32_t i = 0; i < n_count; ++i) {
#if defined(__GNUC__) || defined(__clang__)
			if (i + 4u < n_count) {
				__builtin_prefetch(&n_ptr[i + 4u], 0, 1);
			}
#endif
			const ProductionNativeCell *owner = nullptr;
			const Error error = production_native_owner_locked(r, i, owner, true);
			if (unlikely(error != OK)) {
				report.cause = result(error, 16);
				return error;
			}
			if (n_ptr[i].owner_index != i) {
				continue;
			}
			const bool complete = owner->observation.state == NativeSourceObservation::State::Complete;
			report.known_obligations += owner->member.source.issue == RDD::IssueFact::KnownAccepted || complete;
			report.possible_obligations += owner->member.source.issue == RDD::IssueFact::IssuedUnknown && !complete;
			report.complete_obligations += complete;
			if (cause == OK) {
				cause = owner->member.source.error != OK ? owner->member.source.error : owner->observation.completion_error != OK ? owner->observation.completion_error
						: owner->member.retention_error != OK																	  ? owner->member.retention_error
																																  : owner->release_error;
			}
		}
	}
	for (uint32_t i = 0; i < r.capacity.return_cells; ++i) {
		report.physical_returns_pending += r.returns[i].pending;
	}
	{
		const uint32_t rb_count = r.readback_count;
		const ProductionReadbackCell *const rb_ptr = r.readbacks;
		for (uint32_t i = 0; i < rb_count; ++i) {
#if defined(__GNUC__) || defined(__clang__)
			if (i + 4u < rb_count) {
				__builtin_prefetch(&rb_ptr[i + 4u], 0, 1);
			}
			if (i + 2u < rb_count && rb_ptr[i + 2u].declaration.resource_slot < r.resource_count) {
				__builtin_prefetch(&r.resources[rb_ptr[i + 2u].declaration.resource_slot], 0, 1);
			}
#endif
			const auto &readback = rb_ptr[i];
			if (readback.source.issued) {
				report.possible_obligations += readback.source.returned != readback.source.issued;
				if (cause == OK && readback.source.error != OK) {
					cause = readback.source.error;
				}
				if (readback.declaration.resource_slot < r.resource_count) {
					const auto &resource = r.resources[readback.declaration.resource_slot];
					report.ready_readbacks += resource.imported && same_request_readback_complete(readback.source, r.serial, resource.backing_serial, readback.declaration.byte_offset, readback.declaration.byte_size);
				}
			}
		}
	}
	if (r.material_qualification_action_count > 0) {
		for (uint32_t i = 0; i < r.action_count; ++i) {
			production_material_qualification_report_locked(r.actions[i], report, cause);
		}
	}
	if (cause == OK && r.source_device_lost) {
		cause = ERR_UNAVAILABLE;
	}
	if (r_native_cause) {
		*r_native_cause = cause;
	}
	if (cause == OK && (report.possible_obligations || report.physical_returns_pending || report.known_obligations != report.complete_obligations)) {
		cause = ERR_BUSY;
	}
	report.cause = result(cause);
	return OK;
}
Error Registry::production_output_predecessor_return_after_reads_locked(ProductionRequest &request, RenderingDevice &rd, const GDExtensionProductionServiceBudgetV1 &budget, ProductionServiceUsage &usage) {
	if (!request.frozen || request.cancelled || request.release_started || request.source_device_lost ||
			request.capture_inflight || request.continuation_inflight || request.compute_list_open || request.draw_list_open ||
			request.next_action != request.action_count || request.acknowledged_segment != request.segment.segment ||
			!request.segment.segment || request.native_prepared_unread || request.native_batch_pending_ack ||
			!service_budget_active(budget) || usage.passes >= MIN(budget.passes, 64u) ||
			usage.receipts >= MIN(budget.receipts, 128u)) {
		return OK;
	}
	if (!Lock::owns(*this) || !rd.native_immutable_is_render_thread() || request.control.state != ProductionControlState::EXECUTING ||
			request.control.input.kind != ProductionControlKind::OBSERVE || request.control.input.request_serial != request.serial ||
			&budget != &request.control.input.budget || &usage != &request.control.output.service_usage ||
			!request.attachment || request.attachment->held_device != &rd) {
		return ERR_UNAUTHORIZED;
	}
	const auto &device = device_records[request.attachment->device];
	if (!device.live || device.epoch != request.attachment->epoch || device.object != &rd) {
		return ERR_UNAUTHORIZED;
	}
	if (request.resource_count > request.capacity.resources || (request.resource_count && !request.resources) ||
			request.action_count > request.capacity.suboperations || (request.action_count && !request.actions)) {
		return ERR_INVALID_DATA;
	}
	ProductionResourceSlot *predecessor = nullptr;
	uint32_t predecessor_count = 0;
	for (uint32_t i = 0; i < request.resource_count; ++i) {
		auto &resource = request.resources[i];
		if (!resource.output_predecessor_view.is_empty()) {
			if (!predecessor) {
				predecessor = &resource;
			}
			++predecessor_count;
		}
	}
	if (!predecessor) {
		return OK;
	}
	GDExtensionProductionReportV2 report;
	Error native_cause = OK;
	const Error projected = production_report_contents_locked(request, report, &native_cause);
	if (projected != OK) {
		return projected;
	}
	if (native_cause != OK || report.possible_obligations || report.known_obligations != report.complete_obligations ||
			report.ready_readbacks != request.readback_count) {
		return OK;
	}
	// The report still counts every return. An independently owned and open
	// storage allocation awaits its owner's explicit retire, so it cannot be a
	// pending physical reader of the predecessor. Sets, metadata and storage
	// already retiring must still settle before the original borrow leaves.
	uint32_t independent_storage_returns = 0;
	if (report.physical_returns_pending > predecessor_count) {
		for (uint32_t i = 0; i < MIN(request.resource_count, request.capacity.return_cells); ++i) {
			const auto &return_cell = request.returns[i];
			auto &slot = request.resources[i];
			if (!return_cell.pending || !slot.retire_serial || return_cell.serial != slot.retire_serial ||
					slot.request != &request || slot.request_serial != request.serial ||
					slot.declaration.resource_kind != GDEXTENSION_PRODUCTION_STORAGE_V1 ||
					slot.declaration.ownership != GDEXTENSION_PRODUCTION_CREATED_BY_OWNER_V1 ||
					!slot.imported || slot.creating || slot.retiring || slot.returned || slot.transfer_pending ||
					slot.primary.is_null() || slot.primary == predecessor->primary || slot.use_count != 1) {
				continue;
			}
			const auto *buffer = rd._production_output_storage_buffer(slot.primary);
			if (!buffer || buffer->qualification_return != &slot.owned_physical || buffer->backing_serial != slot.backing_serial) {
				continue;
			}
			const auto &use = slot.uses[0];
			auto &physical = slot.owned_physical;
			MutexLock physical_lock(physical.mutex);
			if (use.physical == &physical && use.request == &request && use.request_serial == request.serial &&
					use.same_physical() && use.linked() && !physical.use_closed.load() && !physical.enqueued &&
					!physical.reserved_event && !physical.free_event) {
				++independent_storage_returns;
			}
		}
	}
	if (report.physical_returns_pending != uint64_t(predecessor_count) + independent_storage_returns) {
		return OK;
	}
	const uint64_t acquire = predecessor->output_predecessor_action;
	if (acquire >= request.action_count) {
		return ERR_INVALID_DATA;
	}
	const auto &action = request.actions[acquire];
	if (action.request != &request || action.declaration.action_ordinal != acquire ||
			action.declaration.action_kind != GDEXTENSION_PRODUCTION_NATIVE_OUTPUT_V1 ||
			!action.output_plan_prepared || !action.output_guard_complete || !action.output_lease ||
			action.output_plan.seal_action_ordinal >= request.action_count) {
		return ERR_INVALID_DATA;
	}
	const auto &seal = request.actions[action.output_plan.seal_action_ordinal];
	if (seal.request != &request || seal.output_acquire_action_ordinal != acquire ||
			seal.original_append.state != CheckedRecordAppend::State::Appended || !seal.original_append.operation_bound ||
			seal.original_append.error != OK || !production_output_predecessor_matches_locked(request, *predecessor, rd)) {
		return ERR_UNAUTHORIZED;
	}
	if (request.revision == UINT64_MAX) {
		return ERR_PARAMETER_RANGE_ERROR;
	}
	// One actual original ViewCell return on this paid OBSERVE. The separately
	// owned predecessor Color proof and this request's new output stay live.
	usage.controls = 1;
	++usage.passes;
	++usage.receipts;
	Ref<RefCounted> released_camera;
	const Error returned = production_output_view_return_locked(predecessor->output_predecessor_view, released_camera);
	if (returned == OK) {
		++request.revision;
	}
	if (released_camera.is_valid()) {
		const uint64_t request_serial = request.serial;
		ProductionAttachment *const attachment = request.attachment;
		const uint64_t control_serial = request.control.serial;
		++request.capture_inflight;
		unlock_mutex_for_call();
		rd._thread_safe_.unlock();
		released_camera.unref();
		rd._thread_safe_.lock();
		relock_mutex_after_call();
		CRASH_COND(request.serial != request_serial || request.attachment != attachment ||
				!request.capture_inflight || request.control.serial != control_serial ||
				request.control.state != ProductionControlState::EXECUTING);
		--request.capture_inflight;
	}
	return returned;
}

Error Registry::production_output_action_custody_return_after_slot_retire_locked(ProductionRequest &request, RenderingDevice &rd, const GDExtensionProductionServiceBudgetV1 &budget, ProductionServiceUsage &usage) {
	if (!request.frozen || request.cancelled || request.release_started || request.source_device_lost ||
			request.effects_pending || request.capture_inflight || request.continuation_inflight ||
			request.compute_list_open || request.draw_list_open ||
			request.next_action != request.action_count || !request.segment.segment ||
			request.acknowledged_segment != request.segment.segment ||
			request.native_prepared_unread || request.native_batch_pending_ack ||
			request.output_owner_head != UINT32_MAX || request.output_owner_cursor != UINT32_MAX ||
			request.disposal_group_head != UINT32_MAX || !service_budget_active(budget)) {
		return OK;
	}
	if (!Lock::owns(*this) || !rd.native_immutable_is_render_thread() || request.control.state != ProductionControlState::EXECUTING ||
			request.control.input.kind != ProductionControlKind::OBSERVE || request.control.input.request_serial != request.serial ||
			&budget != &request.control.input.budget || &usage != &request.control.output.service_usage ||
			!request.attachment || request.attachment->held_device != &rd) {
		return ERR_UNAUTHORIZED;
	}
	if (!RSG::viewport || RSG::viewport->is_camera_invocation_active()) {
		return OK;
	}
	const auto &device = device_records[request.attachment->device];
	if (!device.live || device.epoch != request.attachment->epoch || device.object != &rd) {
		return ERR_UNAUTHORIZED;
	}
	if (request.action_count > request.capacity.suboperations || (request.action_count && !request.actions)) {
		return ERR_INVALID_DATA;
	}
	bool has_custody = false;
	for (uint32_t i = 0; i < request.action_count; ++i) {
		const auto &action = request.actions[i];
		if (action.output_state != ProductionActionCell::OutputState::RETURNED) {
			continue;
		}
		if ((action.preinput_host_prepared && !action.preinput_host_returned) ||
				(action.camera_ready_subscriber.registry && !action.camera_ready_subscriber.released) ||
				action.preinput_camera_source.is_valid() || action.scene_cull_capture.is_valid()) {
			has_custody = true;
			break;
		}
	}
	if (!has_custody) {
		return OK;
	}
	GDExtensionProductionReportV2 snap;
	Error native_cause = OK;
	const Error projected = production_report_contents_locked(request, snap, &native_cause);
	if (projected != OK) {
		return projected;
	}
	if (native_cause != OK || snap.possible_obligations || snap.known_obligations != snap.complete_obligations ||
			snap.physical_returns_pending || snap.ready_readbacks != request.readback_count) {
		return OK;
	}
	if (request.revision == UINT64_MAX) {
		return ERR_PARAMETER_RANGE_ERROR;
	}
	const uint64_t request_serial = request.serial;
	ProductionAttachment *const attachment = request.attachment;
	const uint64_t control_serial = request.control.serial;
	bool mutated = false;
	for (uint32_t i = 0; i < request.action_count; ++i) {
		auto &action = request.actions[i];
		if (action.output_state != ProductionActionCell::OutputState::RETURNED) {
			continue;
		}
		if (action.preinput_host_prepared && !action.preinput_host_returned) {
			action.output_scene = {};
			action.output_scene_prepared = false;
			action.preinput_host_transform = {};
			action.preinput_host_returned = true;
			mutated = true;
		}
		if (action.camera_ready_subscriber.registry && !action.camera_ready_subscriber.released) {
			auto *returning = &action.camera_ready_subscriber;
			if (!returning->is_camera_source_detaching() &&
					usage.passes < MIN(budget.passes, 64u) &&
					usage.receipts < MIN(budget.receipts, 128u) &&
					before_service_deadline(budget)) {
				const RID viewport = action.camera_ready_viewport;
				++request.capture_inflight;
				usage.controls = 1;
				++usage.passes;
				++usage.receipts;
				unlock_mutex_for_call();
				rd._thread_safe_.unlock();
				RSG::viewport->viewport_unsubscribe_camera_source(viewport, returning);
				if (!returning->subscribed) {
					returning->camera_source_closed();
				}
				rd._thread_safe_.lock();
				relock_mutex_after_call();
				CRASH_COND(request.serial != request_serial || request.attachment != attachment ||
						!request.capture_inflight || request.control.serial != control_serial ||
						request.control.state != ProductionControlState::EXECUTING);
				if (returning->closed) {
					returning->subscribed = false;
					returning->released = true;
					action.camera_ready_viewport = RID();
					mutated = true;
				}
				--request.capture_inflight;
			}
		}
		if ((action.preinput_camera_source.is_valid() || action.scene_cull_capture.is_valid()) &&
				usage.passes < MIN(budget.passes, 64u) &&
				usage.receipts < MIN(budget.receipts, 128u) &&
				before_service_deadline(budget)) {
			++request.capture_inflight;
			usage.controls = 1;
			++usage.passes;
			++usage.receipts;
			Ref<RendererViewport::Viewport::CameraCapture> returning = action.preinput_camera_source;
			Ref<RendererViewport::Viewport::CameraCapture> returning_cull = action.scene_cull_capture;
			action.preinput_camera_source.unref();
			action.scene_cull_capture.unref();
			action.scene_cull_attempted = false;
			action.scene_cull_attempted_camera = {};
			action.preinput_camera_returned = true;
			mutated = true;
			unlock_mutex_for_call();
			rd._thread_safe_.unlock();
			returning.unref();
			returning_cull.unref();
			rd._thread_safe_.lock();
			relock_mutex_after_call();
			CRASH_COND(request.serial != request_serial || request.attachment != attachment ||
					!request.capture_inflight || request.control.serial != control_serial ||
					request.control.state != ProductionControlState::EXECUTING);
			--request.capture_inflight;
		}
	}
	if (mutated) {
		++request.revision;
	}
	return OK;
}

Error Registry::production_native_owner_locked(const ProductionRequest &r, uint32_t index, const ProductionNativeCell *&out, bool p_graphs_verified) const {
	out = nullptr;
	if (unlikely(r.native_count > r.capacity.native_memberships || r.graph_count > r.capacity.graph_memberships || index >= r.native_count || !r.natives)) {
		return ERR_INVALID_DATA;
	}
	const auto &cell = r.natives[index];
	if (unlikely(cell.request != &r || cell.owner_index > index || cell.owner_index >= r.native_count)) {
		return ERR_INVALID_DATA;
	}
	const auto &owner = r.natives[cell.owner_index];
	if (unlikely(owner.request != &r || owner.owner_index != cell.owner_index || !same_native_source(cell.member.source, owner.member.source) ||
				(cell.owner_index != index && (cell.member.retained || cell.member.owner_released)))) {
		return ERR_INVALID_DATA;
	}
	const bool has_parent = (cell.fact.membership_parent != UINT32_MAX) && !(cell.fact.phase == 0 && cell.fact.membership_parent == 0 && r.graph_count == 0);
	if (has_parent && (unlikely(cell.fact.membership_parent >= r.graph_count || !r.graphs) || (!p_graphs_verified && unlikely(r.graphs[cell.fact.membership_parent].request != &r)))) {
		return ERR_INVALID_DATA;
	}
	out = &owner;
	return OK;
}

Error Registry::production_native_fact_locked(const ProductionRequest &r, uint32_t index, GDExtensionProductionFactV2 &out) const {
	const ProductionNativeCell *owner = nullptr;
	Error error = production_native_owner_locked(r, index, owner);
	if (error != OK) {
		return error;
	}
	const auto &member = r.natives[index].member;
	out = r.natives[index].fact;
	if (out.phase == 0 && out.membership_parent == 0 && r.graph_count == 0) {
		out.membership_parent = UINT32_MAX;
	}
	out.native_serial = member.source.serial;
	out.completion_serial = member.source.completion_serial;
	out.backend_queue = member.source.queue_index;
	out.issue = uint32_t(member.source.issue); // Immutable original issue classification.
	out.issue_error = member.source.error;
	out.issue_native_code = member.source.native_code;
	out.retention_error = owner->member.retention_error;
	out.completion_native_code = owner->observation.completion_native_code;
	// Completion failure and issue failure have separate meanings. In particular
	// a quiet poll never turns the original issue error into a completion error.
	out.completion = member.source.issue == RDD::IssueFact::NotIssued ? 0 : owner->observation.state == NativeSourceObservation::State::Complete ? 2
			: owner->observation.completion_error != OK																							 ? 3
			: owner->observation.state == NativeSourceObservation::State::Unknown || owner->member.retention_error != OK						 ? 4
																																				 : 1;
	return OK;
}

Error Registry::production_poll_native_locked(ProductionRequest &r, RDD &driver, const GDExtensionProductionServiceBudgetV1 &budget, bool live, ProductionServiceUsage &used) {
	used = {};
	// These are caller reductions on already retained Core maintenance, not B's
	// missing installed owner-turn grant. Zero query does not even retain a ref.
	if (!service_budget_active(budget) || !r.native_count) {
		return OK;
	}
	if (r.continuation_inflight) {
		return ERR_BUSY;
	}
	if (r.native_count > r.capacity.native_memberships || !r.natives) {
		return ERR_INVALID_DATA;
	}
	if (r.revision > UINT64_MAX - uint64_t(r.capacity.graph_memberships) * 2 - uint64_t(r.capacity.native_memberships) * 2 - r.capacity.readbacks - r.capacity.resources - 8) {
		return ERR_PARAMETER_RANGE_ERROR;
	}
	used.controls = 1;
	if (!live) {
		if (!r.source_device_lost) {
			r.source_device_lost = true;
			++r.revision;
		}
		return ERR_UNAVAILABLE;
	}
	if (r.source_device_lost) {
		return ERR_UNAVAILABLE;
	}
	const auto origin = NativeSourceOrigin::production();
	// Fixed Core ceiling; caller values only reduce this maintenance turn.
	// Distinct submission owners are bounded at 64 visits per turn; alias rows
	// never consume the owner visit cap or service passes.
	const bool use_owner_index = r.native_owner_count > 0 && !r.native_owners_overflowed;
	uint32_t owner_start = 0;
	if (use_owner_index) {
		const uint32_t cursor = r.observe_cursor % r.native_count;
		while (owner_start < r.native_owner_count && r.native_owner_indices[owner_start] < cursor) {
			++owner_start;
		}
		if (owner_start == r.native_owner_count) {
			owner_start = 0;
		}
	}
	const uint32_t scan_limit = use_owner_index ? MIN(r.native_owner_count, 64u) : r.native_count;
	uint32_t scanned = 0;
	uint32_t owner_visits = 0;
	const uint32_t receipts = MIN(budget.receipts, 128u);
	while (scanned < scan_limit && owner_visits < 64u && used.passes < MIN(budget.passes, 64u) && used.receipts < receipts && before_service_deadline(budget)) {
		if (r.revision > UINT64_MAX - uint64_t(r.capacity.graph_memberships) * 2 - uint64_t(r.capacity.native_memberships) * 2 - r.capacity.readbacks - r.capacity.resources - 8) {
			return ERR_PARAMETER_RANGE_ERROR;
		}
		const uint32_t index = use_owner_index ? r.native_owner_indices[(owner_start + scanned) % r.native_owner_count] : (r.observe_cursor % r.native_count);
		const ProductionNativeCell *owner = nullptr;
		Error error = production_native_owner_locked(r, index, owner);
		if (error != OK) {
			return error;
		}
		++scanned;
		r.observe_cursor = (index + 1) % r.native_count;
		auto &cell = r.natives[index];
		if (cell.owner_index != index) {
			continue;
		}
		++owner_visits;
		if (cell.member.owner_released || cell.member.source.issue == RDD::IssueFact::NotIssued || cell.observation.state == NativeSourceObservation::State::Complete) {
			continue;
		}
		// Terminal and alias rows do not consume a service pass.
		// Preserve this turn's service pass for actual observation or disposal.
		++used.passes;
		const auto old = cell.observation;
		const bool retained_before = cell.member.retained;
		const Error retention_before = cell.member.retention_error;
		const uint64_t request_serial = r.serial, control_serial = r.control.serial;
		auto *attachment = r.attachment;
		auto local_member = cell.member;
		auto local_observation = cell.observation;
		// EXECUTING prevents close/release/reuse of this fixed control and its
		// request. The existing entity edge and held RD lock retain the device.
		// Driver poll can synchronously notify this Registry of device loss:
		// never call it while holding the non-recursive Registry mutex.
		struct UnlockRegistry {
			Registry &registry;
			explicit UnlockRegistry(Registry &p_registry) : registry(p_registry) {
				registry.unlock_mutex_for_call();
			}
			~UnlockRegistry() { registry.relock_mutex_after_call(); }
		};
		auto validate_return = [&]() {
			CRASH_COND(r.serial != request_serial || r.attachment != attachment ||
					r.control.serial != control_serial ||
					r.control.state != ProductionControlState::EXECUTING ||
					cell.request != &r || cell.owner_index != index ||
					!same_native_source(cell.member.source, local_member.source));
		};
		if (!local_member.retained && before_service_deadline(budget)) {
			const bool driver_called = retainable_native_source(local_member.source);
			Error retained;
			{
				UnlockRegistry unlock(*this);
				retained = retain_native_source(driver, local_member);
			}
			validate_return();
			used.receipts += driver_called ? 1 : 0;
			if (retained != OK) {
				local_observation.retention_error = retained;
				local_observation.error =
						retained == ERR_BUSY || local_member.source.error == OK
						? retained
						: local_member.source.error;
				local_observation.native_code = local_member.source.error == OK
						? 0
						: local_member.source.native_code;
				local_observation.state = retained == ERR_BUSY
						? NativeSourceObservation::State::Pending
						: NativeSourceObservation::State::Unknown;
			}
		}
		if (device_records[attachment->device].live && local_member.retained &&
				used.receipts < receipts && before_service_deadline(budget)) {
			++used.receipts;
			{
				UnlockRegistry unlock(*this);
				// Already retained: exactly one original poll, no hidden retain.
				local_observation = poll_native_source(driver, local_member, origin);
			}
			validate_return();
		}
		const bool lost = !device_records[attachment->device].live;
		if (lost) {
			r.source_device_lost = true;
			local_observation.state = NativeSourceObservation::State::Unknown;
			if (local_observation.error == OK) {
				local_observation.error = ERR_UNAVAILABLE;
			}
		}
		// Account any actual retained reference even if its own callback marked
		// the device lost. No identity check or loss may silently drop that ref.
		cell.member = local_member;
		cell.observation = local_observation;
		if (lost || retained_before != cell.member.retained ||
				retention_before != cell.member.retention_error ||
				!same_native_observation(old, cell.observation)) {
			++r.revision;
		}
		if (lost) {
			return ERR_UNAVAILABLE;
		}
	}
	return OK;
}

void Registry::production_observe_completed_frames_rt(RenderingDevice &p_rd, ProductionObservation p_observation) {
	production_persistent_sets_reap_and_retire_rt(&p_rd, false, p_observation == ProductionObservation::FRAME);
	if (!p_rd.driver || p_rd.native_disposal_active || p_rd.frame_wait_draining || p_rd.render_thread_id != Thread::get_caller_id()) {
		return;
	}
	// Passively deliver production completions & readbacks on any OTHER already-completed
	// GPU frame slot without blocking, including readback-elided (GPU-only) production
	// frames whose download_buffer_get_data_requests is empty, so steady-state Metal
	// simulation steps retire in 1 frame instead of waiting frames.size()-1 swaps.
	bool any_candidate_frame = false;
	if (p_rd.frames.size() > 1 && p_rd.failed_wait_frame < 0 && p_rd.frame_wait_error == OK && p_rd.frame_issue_error == OK) {
		for (uint32_t f = 0; f < p_rd.frames.size(); ++f) {
			if (f == uint32_t(p_rd.frame)) {
				continue;
			}
			const auto &slot = p_rd.frames[f];
			if (!slot.disposal.active &&
					slot.download_texture_get_data_requests.is_empty() &&
					slot.fence_signaled && !slot.chain_reports.is_empty() &&
					slot.chain_reports[slot.chain_reports.size() - 1].submission_serial) {
				any_candidate_frame = true;
				break;
			}
		}
	}
	const bool has_active_prod = any_candidate_frame && [this]() {
		Lock lock(*this);
		const LocalVector<uint32_t> *active = production_active_attachment_slots(*this);
		return active && !active->is_empty();
	}();
	if (has_active_prod) {
		for (uint32_t f = 0; f < p_rd.frames.size(); ++f) {
			if (f == uint32_t(p_rd.frame)) {
				continue;
			}
			const auto &slot = p_rd.frames[f];
			if (slot.disposal.active ||
					!slot.download_texture_get_data_requests.is_empty() ||
					!slot.fence_signaled || slot.chain_reports.is_empty() ||
					!slot.chain_reports[slot.chain_reports.size() - 1].submission_serial) {
				continue;
			}
			// Fast non-blocking pre-check: if this slot's GPU fence has not yet signaled
			// (e.g. a pure-compute frame just submitted microseconds ago), skip the
			// Registry lock + 500-readback scan + _stall_for_frame(f, true) roundtrip.
			if (p_observation != ProductionObservation::COMPUTE_PUMP) {
				const uint64_t sub_serial = slot.chain_reports[slot.chain_reports.size() - 1].submission_serial;
				const auto poll = p_rd.driver->fence_poll(slot.fence, sub_serial);
				if (!poll.native_error && !poll.matches(sub_serial)) {
					// Even while CB 1 (graphics/present) is still queued on the swapchain,
					// Adreno split_compute_before_graphics submits compute + readbacks in CB 0
					// with its own VkFence; deliver those completed readbacks immediately.
					if (slot.chain_reports.size() > 1 && !slot.download_buffer_get_data_requests.is_empty()) {
						p_rd.poll_completed_split_compute_readbacks(f);
					}
					continue;
				}
			}
			bool eligible = true;
			if (!slot.download_buffer_get_data_requests.is_empty()) {
				Lock lock(*this);
				HashMap<const BufferReadbackSourceCapture *, uint64_t> expected_offsets;
				const uint32_t rb_reqs = slot.download_buffer_get_data_requests.size();
				const auto *rb_req_ptr = slot.download_buffer_get_data_requests.ptr();
				for (uint32_t ri = 0; ri < rb_reqs; ++ri) {
#if defined(__GNUC__) || defined(__clang__)
					if (ri + 4u < rb_reqs && rb_req_ptr[ri + 4u].capture) {
						__builtin_prefetch(rb_req_ptr[ri + 4u].capture, 0, 1);
					}
					if (ri + 2u < rb_reqs && rb_req_ptr[ri + 2u].capture && rb_req_ptr[ri + 2u].capture->state) {
						__builtin_prefetch(rb_req_ptr[ri + 2u].capture->state, 0, 1);
					}
#endif
					const auto &rb = rb_req_ptr[ri];
					if (!rb.capture) {
						if (rb.result.is_valid() && rb.result->qualification_owned) {
							continue;
						}
						eligible = false;
						break;
					}
					if (rb.capture->registry != this || !rb.capture->state) {
						eligible = false;
						break;
					}
					// Fast path for single-segment readbacks: if this one request covers
					// 100% of issued bytes starting at offset 0 (returned == 0), no other
					// frame or entry can hold another segment for this capture.
					if (likely(rb.final_segment && rb.result_offset == 0u &&
								rb.capture->state->returned == 0u &&
								uint64_t(rb.size) == rb.capture->state->issued)) {
						continue;
					}
					uint64_t *exp_ptr = expected_offsets.getptr(rb.capture);
					if (!exp_ptr) {
						if (rb.result_offset != rb.capture->state->returned) {
							eligible = false;
							break;
						}
						for (uint32_t other_f = 0; other_f < p_rd.frames.size() && eligible; ++other_f) {
							if (other_f == f) {
								continue;
							}
							for (const auto &other_rb : p_rd.frames[other_f].download_buffer_get_data_requests) {
								if (other_rb.capture == rb.capture) {
									eligible = false;
									break;
								}
							}
						}
						if (!eligible) {
							break;
						}
						expected_offsets.insert(rb.capture, uint64_t(rb.result_offset) + uint64_t(rb.size));
					} else {
						if (rb.result_offset != *exp_ptr) {
							eligible = false;
							break;
						}
						*exp_ptr += uint64_t(rb.size);
					}
				}
			}
			if (eligible) {
				Error stall_err = p_rd._stall_for_frame(int(f), true);
				if (stall_err == ERR_BUSY && slot.chain_reports.size() > 1 && !slot.download_buffer_get_data_requests.is_empty()) {
					p_rd.poll_completed_split_compute_readbacks(f);
				}
				bool slot_presented = slot.present_attempted;
				if (!slot_presented) {
					for (uint32_t ci = 0; ci < slot.chain_reports.size(); ++ci) {
						if (slot.chain_reports[ci].present_attempted) {
							slot_presented = true;
							break;
						}
					}
				}
				if (stall_err == ERR_BUSY && p_observation == ProductionObservation::COMPUTE_PUMP &&
						!slot_presented &&
						!slot.download_buffer_get_data_requests.is_empty() && p_rd.frames.size() >= 3 &&
						p_rd.has_presented_frame && slot.swap_chains_to_present.is_empty() &&
						slot.qualification_tickets.is_empty() && slot.download_texture_get_data_requests.is_empty()) {
					// Phase-lock pure-compute production readback completion before main_loop->process()
					// when CAMetalLayer returned an early spare drawable (~1-2ms wait on first frame;
					// steady-state frames then hit non-blocking OK with 0ms wait at full 60Hz).
					// Never block-wait on a presented 3D swapchain slot (which clears swap_chains_to_present
					// after _execute_frame(true) while recording present_attempted in chain_reports).
					p_rd._stall_for_frame(int(f), false);
				}
			} else if (slot.chain_reports.size() > 1 && !slot.download_buffer_get_data_requests.is_empty()) {
				p_rd.poll_completed_split_compute_readbacks(f);
			}
		}
	}
	const auto origin = NativeSourceOrigin::production();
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

	uint32_t req_stack[64];
	LocalVector<uint32_t> req_heap;
	for (uint32_t a_i = 0; a_i < att_count; ++a_i) {
		const uint32_t a_idx = att_slots[a_i];
		ProductionAttachment *attachment = production_attachments[a_idx];
		if (!attachment || attachment->held_device != &p_rd || !device_records[attachment->device].live) {
			continue;
		}
		if (attachment->children == 0) {
			if (attachment->has_reclaimable_arena_pages()) {
				if (attachment->closing || ++attachment->idle_reclaim_frames >= ProductionAttachment::ARENA_IDLE_RECLAIM_FRAMES) {
					attachment->reclaim_pod_pages();
				}
			} else {
				attachment->idle_reclaim_frames = 0;
			}
			continue;
		}
		attachment->idle_reclaim_frames = 0;
		if (attachment->closing) {
			continue;
		}
		if (++attachment->tail_reclaim.frames >= ProductionAttachment::ARENA_TAIL_RECLAIM_FRAMES) {
			attachment->reclaim_unused_tail_pod_pages();
		}
		const uint64_t attachment_serial = attachment->serial;
		const uint32_t req_count = attachment->active_request_slots.size();
		uint32_t *req_slots = req_stack;
		if (req_count > 64u) {
			req_heap.resize(req_count);
			req_slots = req_heap.ptr();
		}
		if (req_count > 0) {
			std::memcpy(req_slots, attachment->active_request_slots.ptr(), sizeof(uint32_t) * req_count);
		}
		bool device_lost = false;
		for (uint32_t r_i = 0; r_i < req_count && !device_lost; ++r_i) {
			if (production_attachments[a_idx] != attachment || attachment->serial != attachment_serial || attachment->closing) {
				break;
			}
			const uint32_t r_idx = req_slots[r_i];
			auto &r = attachment->requests[r_idx];
			if (!r.serial || r.source_device_lost || r.capture_inflight || r.continuation_inflight ||
					r.effects_pending ||
					r.control.state == ProductionControlState::EXECUTING ||
					!r.native_count || !r.natives || r.native_count > r.capacity.native_memberships ||
					r.revision > UINT64_MAX - uint64_t(r.capacity.graph_memberships) * 2 - uint64_t(r.capacity.native_memberships) * 2 - r.capacity.readbacks - r.capacity.resources - 8) {
				continue;
			}
			const bool use_owner_index = r.native_owner_count > 0 && !r.native_owners_overflowed;
			const uint32_t scan_limit = use_owner_index ? r.native_owner_count : r.native_count;
			uint32_t owner_visits = 0;
			for (uint32_t k = 0; k < scan_limit && owner_visits < 64u; ++k) {
				const uint32_t i = use_owner_index ? r.native_owner_indices[k] : k;
				if (i >= r.native_count) {
					continue;
				}
				auto &cell = r.natives[i];
				if (cell.owner_index != i) {
					continue;
				}
				++owner_visits;
				if (cell.member.owner_released || !cell.member.retained ||
						cell.member.source.issue == RDD::IssueFact::NotIssued ||
						cell.observation.state == NativeSourceObservation::State::Complete) {
					continue;
				}
				const auto old = cell.observation;
				const uint64_t request_serial = r.serial;
				auto local_member = cell.member;
				++r.capture_inflight;
				unlock_mutex_for_call();
				NativeSourceObservation local_observation = poll_native_source(*p_rd.driver, local_member, origin);
				relock_mutex_after_call();
				CRASH_COND(!r.capture_inflight || r.serial != request_serial || r.attachment != attachment ||
						cell.request != &r || cell.owner_index != i);
				--r.capture_inflight;
				const bool lost = !device_records[attachment->device].live;
				if (lost) {
					r.source_device_lost = true;
					local_observation.state = NativeSourceObservation::State::Unknown;
					if (local_observation.error == OK) {
						local_observation.error = ERR_UNAVAILABLE;
					}
					device_lost = true;
				}
				cell.member = local_member;
				cell.observation = local_observation;
				if (lost || !same_native_observation(old, cell.observation)) {
					++r.revision;
				}
				if (lost) {
					break;
				}
			}
		}
	}
}

GDExtensionDeviceSessionResultV1 Registry::production_facts(GDExtensionProductionRequestRefV1 ref, uint64_t revision, uint32_t first, GDExtensionProductionFactV1 *out, uint32_t capacity, uint32_t *written) {
	if (!aligned(written) || (capacity && (!aligned(out) || uint64_t(capacity) * sizeof(*out) > SIZE_MAX || !separate(out, size_t(capacity) * sizeof(*out), written, sizeof(*written))))) {
		return result(ERR_INVALID_PARAMETER, 2);
	}
	const Error contract = production_contract_check(ref, 1);
	if (contract != OK) {
		return result(contract, 16);
	}
	Lock lock(*this);
	ProductionRequest *r = nullptr;
	RenderingDevice *rd = nullptr;
	Error error = production_request_locked(ref, false, r, rd);
	if (error != OK) {
		return result(error, 16);
	}
	if (r->capture_inflight || r->continuation_inflight) {
		return result(ERR_BUSY, 16);
	}
	if (revision != r->revision) {
		return result(ERR_DOES_NOT_EXIST, 16);
	}
	if (r->graph_count > r->capacity.graph_memberships || r->native_count > r->capacity.native_memberships || uint64_t(r->graph_count) + r->native_count > UINT32_MAX) {
		return result(ERR_INVALID_DATA, 16);
	}
	const uint32_t total = r->graph_count + r->native_count;
	if (first > total) {
		return result(ERR_INVALID_PARAMETER, 2);
	}
	const uint32_t count = MIN(capacity, total - first);
	// Prevalidate the entire requested page, so errors do not partially publish.
	for (uint32_t i = first; i < first + count; ++i) {
		if (i < r->graph_count) {
			if (!r->graphs || r->graphs[i].request != r) {
				return result(ERR_INVALID_DATA, 16);
			}
		} else {
			const ProductionNativeCell *owner = nullptr;
			error = production_native_owner_locked(*r, i - r->graph_count, owner);
			if (error != OK) {
				return result(error, 16);
			}
		}
	}
	for (uint32_t i = 0; i < count; ++i) {
		const uint32_t index = first + i;
		if (index < r->graph_count) {
			out[i] = production_legacy_projection(r->graphs[index].fact, r->operation.canonical_begin);
		} else {
			GDExtensionProductionFactV2 value = {};
			production_native_fact_locked(*r, index - r->graph_count, value);
			out[i] = production_legacy_projection(value, r->operation.canonical_begin);
		}
	}
	*written = count;
	return result(OK);
}
GDExtensionDeviceSessionResultV1 Registry::production_facts_v2(GDExtensionProductionRequestRefV1 ref, uint64_t revision, uint32_t first, GDExtensionProductionFactV2 *out, uint32_t capacity, uint32_t *written, uint32_t expected_contract) {
	const Error contract = production_contract_check(ref, expected_contract);
	if (contract != OK) {
		return { int32_t(contract), 0, 0, 0 };
	}
	if (!aligned(written) || (capacity && (!aligned(out) || uint64_t(capacity) * sizeof(*out) > SIZE_MAX || !separate(out, size_t(capacity) * sizeof(*out), written, sizeof(*written))))) {
		return result(ERR_INVALID_PARAMETER, 2);
	}
	Lock lock(*this);
	ProductionRequest *r = nullptr;
	RenderingDevice *rd = nullptr;
	Error error = production_request_locked(ref, false, r, rd);
	if (error != OK) {
		return result(error, 16);
	}
	if (r->capture_inflight || r->continuation_inflight) {
		return result(ERR_BUSY, 16);
	}
	if (revision != r->revision) {
		return result(ERR_DOES_NOT_EXIST, 16);
	}
	if (r->graph_count > r->capacity.graph_memberships || r->native_count > r->capacity.native_memberships || uint64_t(r->graph_count) + r->native_count > UINT32_MAX) {
		return result(ERR_INVALID_DATA, 16);
	}
	const uint32_t g_count = r->graph_count;
	const uint32_t n_count = r->native_count;
	const uint32_t total = g_count + n_count;
	if (first > total) {
		return result(ERR_INVALID_PARAMETER, 2);
	}
	const uint32_t count = MIN(capacity, total - first);
	const uint32_t end = first + count;
	const uint32_t graph_begin = MIN(first, g_count);
	const uint32_t graph_end = MIN(end, g_count);
	const uint32_t native_begin = first > g_count ? (first - g_count) : 0u;
	const uint32_t native_end = end > g_count ? (end - g_count) : 0u;
	const ProductionGraphCell *const g_ptr = r->graphs;
	const ProductionNativeCell *const n_ptr = r->natives;
	// Prevalidate the entire requested page, so errors do not partially publish.
	if (graph_begin < graph_end) {
		if (unlikely(!g_ptr)) {
			return result(ERR_INVALID_DATA, 16);
		}
		for (uint32_t g = graph_begin; g < graph_end; ++g) {
#if defined(__GNUC__) || defined(__clang__)
			if (g + 4u < graph_end) {
				__builtin_prefetch(&g_ptr[g + 4u], 0, 1);
			}
#endif
			if (unlikely(g_ptr[g].request != r)) {
				return result(ERR_INVALID_DATA, 16);
			}
		}
	}
	const bool all_graphs_verified = (graph_begin == 0u && graph_end == g_count);
	if (native_begin < native_end) {
		if (unlikely(!n_ptr)) {
			return result(ERR_INVALID_DATA, 16);
		}
		for (uint32_t n = native_begin; n < native_end; ++n) {
#if defined(__GNUC__) || defined(__clang__)
			if (n + 4u < native_end) {
				__builtin_prefetch(&n_ptr[n + 4u], 0, 1);
			}
#endif
			const ProductionNativeCell *owner = nullptr;
			error = production_native_owner_locked(*r, n, owner, all_graphs_verified);
			if (unlikely(error != OK)) {
				return result(error, 16);
			}
		}
	}
	// Pass 2: all rows in [first, end) are validated under the held Registry lock,
	// so emit facts directly without re-running production_native_owner_locked().
	uint32_t out_i = 0;
	for (uint32_t g = graph_begin; g < graph_end; ++g, ++out_i) {
#if defined(__GNUC__) || defined(__clang__)
		if (g + 4u < graph_end) {
			__builtin_prefetch(&g_ptr[g + 4u], 0, 1);
			__builtin_prefetch(&out[out_i + 4u], 1, 1);
		}
#endif
		out[out_i] = g_ptr[g].fact;
	}
	uint32_t cached_owner_idx = UINT32_MAX;
	Error cached_retention_error = OK;
	int64_t cached_comp_native_code = 0;
	uint32_t cached_issued_completion = 1u;
	for (uint32_t n = native_begin; n < native_end; ++n, ++out_i) {
#if defined(__GNUC__) || defined(__clang__)
		if (n + 4u < native_end) {
			__builtin_prefetch(&n_ptr[n + 4u], 0, 1);
			__builtin_prefetch(&out[out_i + 4u], 1, 1);
		}
#endif
		const auto &cell = n_ptr[n];
		const uint32_t oi = cell.owner_index;
		if (unlikely(oi != cached_owner_idx)) {
			cached_owner_idx = oi;
			const auto &owner = n_ptr[oi];
			cached_retention_error = owner.member.retention_error;
			cached_comp_native_code = owner.observation.completion_native_code;
			cached_issued_completion = owner.observation.state == NativeSourceObservation::State::Complete					   ? 2u
					: owner.observation.completion_error != OK																   ? 3u
					: owner.observation.state == NativeSourceObservation::State::Unknown || owner.member.retention_error != OK ? 4u
																															   : 1u;
		}
		const auto &src = cell.member.source;
		auto &dst = out[out_i];
		dst = cell.fact;
		if (unlikely(dst.phase == 0 && dst.membership_parent == 0 && g_count == 0)) {
			dst.membership_parent = UINT32_MAX;
		}
		dst.native_serial = src.serial;
		dst.completion_serial = src.completion_serial;
		dst.backend_queue = src.queue_index;
		dst.issue = uint32_t(src.issue);
		dst.issue_error = src.error;
		dst.issue_native_code = src.native_code;
		dst.retention_error = cached_retention_error;
		dst.completion_native_code = cached_comp_native_code;
		dst.completion = src.issue == RDD::IssueFact::NotIssued ? 0u : cached_issued_completion;
	}
	*written = count;
	return result(OK);
}

GDExtensionDeviceSessionResultV1 Registry::production_copy(GDExtensionProductionRequestRefV1 ref, uint64_t revision, uint32_t slot, void *destination, uint64_t capacity, uint64_t *written) {
	if (!aligned(written) || capacity > SIZE_MAX || (capacity && (!destination || !separate(destination, size_t(capacity), written, sizeof(*written))))) {
		return result(ERR_INVALID_PARAMETER, 2);
	}
	Lock lock(*this);
	ProductionRequest *request = nullptr;
	RenderingDevice *rd = nullptr;
	Error error = production_request_locked(ref, false, request, rd);
	if (error != OK) {
		return result(error, 16);
	}
	if (request->capture_inflight || request->continuation_inflight) {
		return result(ERR_BUSY, 16);
	}
	if (revision != request->revision) {
		return result(ERR_DOES_NOT_EXIST, 16);
	}
	if (slot >= request->readback_count) {
		return result(ERR_INVALID_PARAMETER, 2);
	}
	const auto &cell = request->readbacks[slot];
	const auto &declaration = cell.declaration;
	if (cell.request != request || declaration.resource_slot >= request->resource_count) {
		return result(ERR_INVALID_DATA, 16);
	}
	const auto &resource = request->resources[declaration.resource_slot];
	if (!resource.imported || !same_request_readback_complete(cell.source, request->serial, resource.backing_serial, declaration.byte_offset, declaration.byte_size)) {
		return result(cell.source.error != OK ? cell.source.error : ERR_BUSY, 16);
	}
	bool covered = false;
	if (declaration.copy_action_ordinal < request->action_count) {
		for (uint32_t g = request->actions[declaration.copy_action_ordinal].first_graph; g != UINT32_MAX; g = request->graphs[g].action_next_graph) {
			if (g >= request->graph_count) {
				return result(ERR_BUSY, 16);
			}
			const auto &graph = request->graphs[g];
			if (graph.fact.action_ordinal != declaration.copy_action_ordinal) {
				continue;
			}
			if (graph.pending || graph.fact.issue_error != OK) {
				return result(ERR_BUSY, 16);
			}
			bool issued = false;
			for (uint32_t n = graph.first_native; n != UINT32_MAX; n = request->natives[n].graph_next_native) {
				if (n >= request->native_count) {
					return result(ERR_BUSY, 16);
				}
				if (request->natives[n].fact.membership_parent != g) {
					continue;
				}
				const ProductionNativeCell *owner = nullptr;
				if (production_native_owner_locked(*request, n, owner) != OK || owner->observation.state != NativeSourceObservation::State::Complete) {
					return result(ERR_BUSY, 16);
				}
				issued = true;
			}
			if (!issued) {
				return result(ERR_BUSY, 16);
			}
			covered = true;
		}
	}
	if (!covered) {
		return result(ERR_BUSY, 16);
	}
	if (capacity < declaration.byte_size) {
		return result(ERR_PARAMETER_RANGE_ERROR, 19);
	}
	// Byte coverage and source association must both be exact. No native call,
	// progress, or implicit readback is permitted in this observation method.
	if (!range(cell.bytes_offset, declaration.byte_size, request->attachment->quote.capacity.readback_bytes) || cell.bytes_offset < request->readback_offset || !range(cell.bytes_offset - request->readback_offset, declaration.byte_size, request->capacity.readback_bytes) || !destination) {
		return result(ERR_INVALID_DATA, 16);
	}
	// Use the actual mapped arena extent (readback_bytes is the final sub-allocation);
	// when natives_lazy is enabled, quote.allocation_bytes exceeds the mapped region and
	// would falsely flag unrelated heap buffers placed right after the arena as overlapping.
	const size_t arena_bytes = size_t((request->attachment->readback_bytes + request->attachment->quote.capacity.readback_bytes) - static_cast<const uint8_t *>(request->attachment->arena));
	if (!separate(destination, size_t(declaration.byte_size), request->attachment->arena, arena_bytes) || !separate(written, sizeof(*written), request->attachment->arena, arena_bytes)) {
		return result(ERR_INVALID_PARAMETER, 2);
	}
	std::memcpy(destination, request->attachment->readback_bytes + cell.bytes_offset, size_t(declaration.byte_size));
	*written = declaration.byte_size;
	return result(OK);
}

GDExtensionDeviceSessionResultV1 Registry::production_copy_readbacks_batch_v1(
		GDExtensionProductionRequestRefV1 p_request,
		uint64_t p_revision,
		const AngeProductionCopyReadbacksBatchInputV1 *p_input,
		AngeProductionCopyReadbacksBatchResultV1 *r_result) {
	if (!aligned(r_result)) {
		return result(ERR_INVALID_PARAMETER, 2);
	}
	const bool result_abi_zero = r_result->abi.abi_version == 0u &&
			r_result->abi.struct_size == 0u &&
			r_result->abi.reserved == 0ull;
	const bool result_abi_valid = r_result->abi.abi_version == 1u &&
			r_result->abi.struct_size == sizeof(AngeProductionCopyReadbacksBatchResultV1) &&
			r_result->abi.reserved == 0ull;
	if (!result_abi_zero && !result_abi_valid) {
		return result(ERR_INVALID_PARAMETER, 2);
	}
	*r_result = {};
	r_result->abi = { 1u, sizeof(AngeProductionCopyReadbacksBatchResultV1), 0ull };
	r_result->copied_count = 0u;
	r_result->failed_index = UINT32_MAX;

	if (!aligned(p_input) ||
			p_input->abi.abi_version != 1u ||
			p_input->abi.struct_size != sizeof(AngeProductionCopyReadbacksBatchInputV1) ||
			p_input->abi.reserved != 0ull ||
			p_input->reserved != 0u ||
			!separate(p_input, sizeof(*p_input), r_result, sizeof(*r_result))) {
		r_result->status = result(ERR_INVALID_PARAMETER, 2);
		return r_result->status;
	}
	const uint32_t count = p_input->count;
	AngeProductionCopyReadbackItemV1 *items = p_input->items;
	if (count > 0u) {
		if (!aligned(items) ||
				uint64_t(count) > SIZE_MAX / sizeof(AngeProductionCopyReadbackItemV1) ||
				!separate(items, size_t(count) * sizeof(AngeProductionCopyReadbackItemV1), r_result, sizeof(*r_result))) {
			r_result->status = result(ERR_INVALID_PARAMETER, 2);
			return r_result->status;
		}
	}

	Lock lock(*this);
	ProductionRequest *request = nullptr;
	RenderingDevice *rd = nullptr;
	const Error error = production_request_locked(p_request, false, request, rd);
	if (error != OK) {
		r_result->status = result(error, 16);
		return r_result->status;
	}
	if (request->capture_inflight || request->continuation_inflight) {
		r_result->status = result(ERR_BUSY, 16);
		return r_result->status;
	}
	if (p_revision != request->revision) {
		r_result->status = result(ERR_DOES_NOT_EXIST, 16);
		return r_result->status;
	}

	const size_t items_bytes = size_t(count) * sizeof(AngeProductionCopyReadbackItemV1);
	const void *arena = request->attachment->arena;
	// Use the actual mapped arena extent rather than quote.allocation_bytes (which includes
	// unmapped lazy ProductionNativeCell bytes and causes false overlap rejections on iOS).
	const size_t arena_bytes = size_t((request->attachment->readback_bytes + request->attachment->quote.capacity.readback_bytes) - static_cast<const uint8_t *>(arena));
	if (!separate(r_result, sizeof(*r_result), arena, arena_bytes) ||
			(count > 0u && !separate(items, items_bytes, arena, arena_bytes))) {
		r_result->status = result(ERR_INVALID_PARAMETER, 2);
		return r_result->status;
	}

	const uint64_t attachment_rb_bytes = request->attachment->quote.capacity.readback_bytes;
	const uint64_t request_rb_offset = request->readback_offset;
	const uint64_t request_rb_bytes = request->capacity.readback_bytes;
	const uint8_t *rb_src_base = request->attachment->readback_bytes;
	const uint32_t rb_total = request->readback_count;
	const uint32_t res_total = request->resource_count;
	const uint32_t act_total = request->action_count;
	const uint32_t grp_total = request->graph_count;
	const uint32_t nat_total = request->native_count;
	const ProductionReadbackCell *const rb_cells = request->readbacks;
	const ProductionResourceSlot *const res_cells = request->resources;
	const ProductionActionCell *const act_cells = request->actions;
	const ProductionGraphCell *const grp_cells = request->graphs;
	const ProductionNativeCell *const nat_cells = request->natives;
	const uint64_t req_serial = request->serial;
	const bool nat_bounds_ok = nat_total <= request->capacity.native_memberships && grp_total <= request->capacity.graph_memberships && nat_cells != nullptr && grp_cells != nullptr;
	uint32_t cached_complete_owner_idx = UINT32_MAX;
	const ProductionNativeCell *cached_complete_owner = nullptr;

	for (uint32_t i = 0u; i < count; ++i) {
#if defined(__GNUC__) || defined(__clang__)
		if (i + 4u < count) {
			const uint32_t pf_slot = items[i + 4u].readback_slot;
			if (pf_slot < rb_total) {
				__builtin_prefetch(&rb_cells[pf_slot], 0, 1);
			}
		}
		if (i + 2u < count) {
			const uint32_t pf_slot = items[i + 2u].readback_slot;
			if (pf_slot < rb_total) {
				const auto &pf_cell = rb_cells[pf_slot];
				if (pf_cell.declaration.resource_slot < res_total) {
					__builtin_prefetch(&res_cells[pf_cell.declaration.resource_slot], 0, 1);
				}
				if (pf_cell.declaration.copy_action_ordinal < act_total) {
					__builtin_prefetch(&act_cells[pf_cell.declaration.copy_action_ordinal], 0, 1);
				}
				if (pf_cell.bytes_offset < attachment_rb_bytes) {
					__builtin_prefetch(rb_src_base + pf_cell.bytes_offset, 0, 1);
				}
			}
			if (items[i + 2u].dst) {
				__builtin_prefetch(items[i + 2u].dst, 1, 1);
			}
		}
#endif
		auto fail_item = [&](GDExtensionDeviceSessionResultV1 p_err) {
			r_result->copied_count = i;
			r_result->failed_index = i;
			r_result->status = p_err;
			return p_err;
		};
		AngeProductionCopyReadbackItemV1 &item = items[i];
		if (unlikely(item.reserved != 0u ||
					item.capacity > SIZE_MAX ||
					(item.capacity > 0u && (!item.dst || !separate(item.dst, size_t(item.capacity), items, items_bytes) || !separate(item.dst, size_t(item.capacity), r_result, sizeof(*r_result)))))) {
			return fail_item(result(ERR_INVALID_PARAMETER, 2));
		}
		if (unlikely(item.readback_slot >= rb_total)) {
			return fail_item(result(ERR_INVALID_PARAMETER, 2));
		}
		const auto &cell = rb_cells[item.readback_slot];
		const auto &declaration = cell.declaration;
		if (unlikely(cell.request != request || declaration.resource_slot >= res_total)) {
			return fail_item(result(ERR_INVALID_DATA, 16));
		}
		const auto &resource = res_cells[declaration.resource_slot];
		if (unlikely(!resource.imported || !same_request_readback_complete(cell.source, req_serial, resource.backing_serial, declaration.byte_offset, declaration.byte_size))) {
			return fail_item(result(cell.source.error != OK ? cell.source.error : ERR_BUSY, 16));
		}
		bool covered = false;
		if (likely(declaration.copy_action_ordinal < act_total)) {
			for (uint32_t g = act_cells[declaration.copy_action_ordinal].first_graph; g != UINT32_MAX; g = grp_cells[g].action_next_graph) {
				if (unlikely(g >= grp_total || !grp_cells)) {
					return fail_item(result(ERR_BUSY, 16));
				}
				const auto &graph = grp_cells[g];
				if (unlikely(graph.fact.action_ordinal != declaration.copy_action_ordinal)) {
					continue;
				}
				if (unlikely(graph.request != request || graph.pending || graph.fact.issue_error != OK)) {
					return fail_item(result(ERR_BUSY, 16));
				}
				bool issued = false;
				for (uint32_t n = graph.first_native; n != UINT32_MAX; n = nat_cells[n].graph_next_native) {
					if (unlikely(n >= nat_total || !nat_bounds_ok)) {
						return fail_item(result(ERR_BUSY, 16));
					}
					const auto &ncell = nat_cells[n];
					if (unlikely(ncell.fact.membership_parent != g)) {
						continue;
					}
					const uint32_t oi = ncell.owner_index;
					if (likely(oi == cached_complete_owner_idx && cached_complete_owner != nullptr)) {
						if (unlikely(ncell.request != request || oi > n ||
									!same_native_source(ncell.member.source, cached_complete_owner->member.source) ||
									(oi != n && (ncell.member.retained || ncell.member.owner_released)))) {
							return fail_item(result(ERR_BUSY, 16));
						}
					} else {
						const ProductionNativeCell *owner = nullptr;
						if (unlikely(production_native_owner_locked(*request, n, owner, true) != OK || owner->observation.state != NativeSourceObservation::State::Complete)) {
							return fail_item(result(ERR_BUSY, 16));
						}
						cached_complete_owner_idx = oi;
						cached_complete_owner = owner;
					}
					issued = true;
				}
				if (unlikely(!issued)) {
					return fail_item(result(ERR_BUSY, 16));
				}
				covered = true;
			}
		}
		if (unlikely(!covered)) {
			return fail_item(result(ERR_BUSY, 16));
		}
		if (unlikely(item.capacity < declaration.byte_size)) {
			return fail_item(result(ERR_PARAMETER_RANGE_ERROR, 19));
		}
		if (unlikely(!range(cell.bytes_offset, declaration.byte_size, attachment_rb_bytes) ||
					cell.bytes_offset < request_rb_offset ||
					!range(cell.bytes_offset - request_rb_offset, declaration.byte_size, request_rb_bytes) ||
					!item.dst)) {
			return fail_item(result(ERR_INVALID_DATA, 16));
		}
		if (unlikely(!separate(item.dst, size_t(declaration.byte_size), arena, arena_bytes))) {
			return fail_item(result(ERR_INVALID_PARAMETER, 2));
		}
		std::memcpy(item.dst, rb_src_base + cell.bytes_offset, size_t(declaration.byte_size));
		item.written = declaration.byte_size;
	}

	r_result->copied_count = count;
	r_result->failed_index = UINT32_MAX;
	r_result->status = result(OK);
	return r_result->status;
}

GDExtensionDeviceSessionResultV1 Registry::production_cancel(GDExtensionProductionRequestRefV1 ref) {
	Lock lock(*this);
	ProductionRequest *r = nullptr;
	RenderingDevice *rd = nullptr;
	Error e = production_request_locked(ref, false, r, rd);
	if (e != OK) {
		return result(e, 16);
	}
	if (!production_native_record_reject_wait_locked(*r)) {
		auto &cell = r->control;
		if (!r->native_prepared_executor && r->attachment && r->attachment->scene_registration &&
				cell.serial && cell.state == ProductionControlState::QUEUED && cell.scene_waiting &&
				cell.input.kind == ProductionControlKind::RECORD && !cell.input.output_cancel &&
				cell.input.request_serial == r->serial && cell.input.record_generation == r->operation.record_generation &&
				cell.record_history.admitted && !r->capture_inflight && !r->continuation_inflight) {
			cell.scene_waiting = false;
			production_control_execute_locked(*r, nullptr);
		}
	}
	if (r->control.state != ProductionControlState::OWNER_CONSUMED) {
		return result(ERR_BUSY, 16);
	}
	return production_cancel_locked(*r);
}
GDExtensionDeviceSessionResultV1 Registry::production_cancel_locked(ProductionRequest &request) {
	auto *r = &request;
	if (!r->cancelled) {
		if (r->revision == UINT64_MAX) {
			return result(ERR_PARAMETER_RANGE_ERROR, 19);
		}
		r->cancelled = true;
		++r->revision;
	}
	production_set_create_cancel_batched_locked(*r, ERR_UNAVAILABLE);
	return result(r->effects_pending ? ERR_BUSY : OK);
}
GDExtensionDeviceSessionResultV1 Registry::production_release_v2(GDExtensionProductionRequestRefV1 ref, const GDExtensionProductionServiceBudgetV1 *input, GDExtensionProductionServiceBudgetV1 *remaining, GDExtensionProductionReportV2 *report, uint32_t expected_contract) {
	const Error contract = production_contract_check(ref, expected_contract);
	if (contract != OK) {
		return { int32_t(contract), 0, 0, 0 };
	}
	if (!aligned(input) || !production_dto_valid(*input) || input->reserved || !aligned(remaining) || !aligned(report) || !separate(input, sizeof(*input), remaining, sizeof(*remaining)) || !separate(input, sizeof(*input), report, sizeof(*report)) || !separate(remaining, sizeof(*remaining), report, sizeof(*report))) {
		return result(ERR_INVALID_PARAMETER, 19);
	}
	const auto offered = *input;
	*remaining = offered;
	*report = {};
	GDExtensionProductionServiceBudgetV1 held = {};
	uint64_t serial = 0;
	bool accept = false, publish = false, consume = false;
	{
		Lock lock(*this);
		ProductionRequest *request = nullptr;
		RenderingDevice *rd = nullptr;
		const Error error = production_request_locked(ref, false, request, rd);
		if (error != OK) {
			return result(error, 16);
		}

		// Temporary first-per-site observation of this ORIGINAL cancelled request.
		auto trace_release_busy = [&](uint32_t site, const char *field, uint32_t index = UINT32_MAX, const ProductionUseCell *pin = nullptr) {
			if (!request->cancelled || !Lock::owns(*this)) {
				return;
			}
			const NativeDrainDiagnostic::EnvironmentValue enabled_val("ANGE_TRACE_OUTPUT_RELEASE_BUSY");
			const char *enabled = enabled_val.get();
			if (!enabled || enabled[0] != '1') {
				return;
			}
			const NativeDrainDiagnostic::EnvironmentValue target_val("ANGE_TRACE_OUTPUT_RELEASE_NONCE");
			if (const char *target = target_val.get()) {
				if (target[0] < '0' || target[0] > '9') {
					return;
				}
				const int saved_errno = errno;
				errno = 0;
				char *end = nullptr;
				const auto wanted = std::strtoull(target, &end, 10);
				const bool exact = errno == 0 && *end == '\0';
				errno = saved_errno;
				if (!exact || wanted != request->operation.owner_request_nonce) {
					return;
				}
			}
			static std::atomic<uint64_t> emitted{ 0 };
			const uint64_t bit = uint64_t(1) << site;
			if (emitted.fetch_or(bit, std::memory_order_relaxed) & bit) {
				return;
			}
			const auto *b = input;
			const ProductionServiceUsage *u = nullptr;
			std::fprintf(stderr, "[OUTPUT-RELEASE-BUSY] phase=public site=%s serial=%llu control=%llu kind=%u state=%u index=%u revision=%llu unread=%u capture=%u continuation=%u effects=%u lost=%u maintenance=%llu release_started=%u release_cursor=%u actions=%u:%u graphs=%u natives=%u source_consumer=%p source_pin=%llu source_owner=%u source_slot=%u source_lease=%llu budget=%u:%u:%u:%u usage_controls_receipts_passes=%u:%u:%u reclaim=%u preserve=%u\n",
					field, (unsigned long long)request->serial, (unsigned long long)request->control.serial, unsigned(request->control.input.kind), unsigned(request->control.state), index,
					(unsigned long long)request->revision, request->native_prepared_unread, request->capture_inflight, request->continuation_inflight, unsigned(request->effects_pending), unsigned(request->source_device_lost),
					(unsigned long long)request->maintenance_serial, unsigned(request->release_started), request->release_cursor, request->next_action, request->action_count, request->graph_count, request->native_count,
					static_cast<const void *>(pin ? pin->output_consumer : nullptr), (unsigned long long)(pin ? pin->output_pin_serial : 0), unsigned(pin ? pin->output_owner_kind : ProductionOutputOwnerKind::NONE),
					pin ? pin->output_slot : UINT32_MAX, (unsigned long long)(pin ? pin->output_lease : 0), unsigned(b != nullptr), b ? b->controls : 0, b ? b->receipts : 0, b ? b->passes : 0,
					u ? u->controls : 0, u ? u->receipts : 0, u ? u->passes : 0, unsigned(false), unsigned(false));
		};
		production_native_record_reject_wait_locked(*request);
		production_report_locked(*request, *report);
		// Release is cleanup of an exhausted or explicitly cancelled plan. No
		// release preflight may unpin a still-declared, unrecorded suffix.
		if (!request->cancelled && request->next_action != request->action_count) {
			if (report->cause.native_error == OK) {
				report->cause = result(ERR_BUSY, 16);
			}
			trace_release_busy(1, "unrecorded_suffix");
			return result(ERR_BUSY, 16);
		}
		if (request->output_consumer_count > 0) {
			for (uint32_t i = 0, end = request->uses_touched_end(); i < end; ++i) {
				if (request->uses[i].output_consumer) {
					if (report->cause.native_error == OK) {
						report->cause = result(ERR_BUSY, 16);
					}
					trace_release_busy(2, "output_consumer", i, &request->uses[i]);
					return result(ERR_BUSY, 16); // Do not publish cleanup while native last-use owns the arena.
				}
			}
		}
		auto &cell = request->control;
		if (cell.state != ProductionControlState::OWNER_CONSUMED) {
			if (cell.input.kind != ProductionControlKind::RELEASE) {
				trace_release_busy(3, "other_immutable_control");
				return result(ERR_BUSY, 16); // Never overtake another immutable turn.
			}
			held = cell.input.budget;
			serial = cell.serial;
			if (cell.state == ProductionControlState::PENDING && !service_budget_active(held)) {
				// This exact cell never published. Expiry returns only a proven
				// no-effect metadata result; it does not renew the old authorization.
				cell.output = {};
				cell.output.request_serial = request->serial;
				cell.output.control_serial = cell.serial;
				cell.output.result = result(ERR_BUSY, 16);
				cell.output.report = *report;
				cell.state = ProductionControlState::RETURNED;
			}
			consume = cell.state == ProductionControlState::RETURNED;
			publish = cell.state == ProductionControlState::PENDING && service_budget_active(offered);
		} else {
			if (!service_budget_active(offered)) {
				trace_release_busy(4, "fresh_budget_inactive");
				return result(ERR_BUSY, 16); // Fresh zero/expired input is only metadata.
			}
			// Steady-state main-thread fast path: check eligibility FIRST to avoid an
			// entire redundant dry-run production_release_locked(false) scan over all
			// resources/graphs/natives/actions before the real reclaim pass.
			uint32_t fast_sd_slot_count = 0;
			bool fast_has_pins = false;
			if (production_release_main_fast_path_eligible_locked(*request, offered, *report, rd, &fast_sd_slot_count, &fast_has_pins)) {
				GDExtensionProductionServiceBudgetV1 fast_budget = offered;
				fast_budget.passes = MIN(offered.passes, 64u);
				fast_budget.receipts = MIN(offered.receipts, 128u);
				ProductionServiceUsage fast_usage = {};
				const bool preverified = (fast_sd_slot_count == 0u) &&
						(request->native_count == 0u || (request->native_owner_count > 0u && !request->native_owners_overflowed));
				const auto fast_released = production_release_locked(*request, rd, true, &fast_budget, &fast_usage, false, preverified, fast_has_pins);
				if (fast_released.native_error == OK) {
					*remaining = offered;
					remaining->controls = offered.controls >= fast_usage.controls ? offered.controls - fast_usage.controls : 0;
					remaining->passes = offered.passes >= fast_usage.passes ? offered.passes - fast_usage.passes : 0;
					remaining->receipts = offered.receipts >= fast_usage.receipts ? offered.receipts - fast_usage.receipts : 0;
					report->service_control_serial = 0;
					report->service_pending = 0;
					report->cause = result(OK);
					return result(OK);
				}
				if (fast_released.native_error != ERR_BUSY) {
					report->service_control_serial = 0;
					report->service_pending = 0;
					report->cause = fast_released;
					return fast_released;
				}
				if (fast_usage.controls || fast_usage.passes || fast_usage.receipts) {
					*remaining = offered;
					remaining->controls = offered.controls >= fast_usage.controls ? offered.controls - fast_usage.controls : 0;
					remaining->passes = offered.passes >= fast_usage.passes ? offered.passes - fast_usage.passes : 0;
					remaining->receipts = offered.receipts >= fast_usage.receipts ? offered.receipts - fast_usage.receipts : 0;
					report->service_control_serial = 0;
					report->service_pending = 0;
					return fast_released;
				}
			}
			const auto ready = production_release_locked(*request, rd, false);
			if (ready.native_error != OK) {
				// A completed record can still own the original frame cursor.
				// The accepted RELEASE cell services only that exact owned tail;
				// the original reclaim preflight remains unchanged and strict.
				bool own_tail = false;
				if (rd && rd->_thread_safe_.try_lock()) {
					own_tail = request->maintenance_serial && rd->native_disposal_active && request->maintenance_serial == rd->native_disposal_continuation.serial && rd->native_disposal_continuation.production_owner == request;
					rd->_thread_safe_.unlock();
				}
				bool mq_tail = false;
				if (!request->effects_pending && !request->source_device_lost) {
					for (uint32_t i = 0; i < request->action_count; ++i) {
						if (request->actions[i].material_qualification) {
							mq_tail = true;
							break;
						}
					}
				}
				// A returned CPU map failure is a result error, not an outstanding
				// native obligation. Admit only the original maintenance tail after
				// all issued work is positively complete; preserve the error report.
				const bool returned_map_failure = [&]() {
					if (report->cause.native_error != ERR_CANT_ACQUIRE_RESOURCE || request->effects_pending || request->source_device_lost || report->possible_obligations || report->physical_returns_pending || report->known_obligations != report->complete_obligations) {
						return false;
					}
					for (uint32_t i = 0; i < request->graph_count; ++i) {
						const auto &graph = request->graphs[i];
						if (graph.request != request || graph.pending || graph.fact.issue_error != OK) {
							return false;
						}
					}
					for (uint32_t i = 0; i < request->native_count; ++i) {
						const ProductionNativeCell *owner = nullptr;
						if (production_native_owner_locked(*request, i, owner) != OK || owner->member.source.issue != RDD::IssueFact::KnownAccepted || owner->member.source.error != OK || owner->observation.state != NativeSourceObservation::State::Complete || owner->observation.error != OK || owner->observation.completion_error != OK || owner->observation.retention_error != OK || owner->member.retention_error != OK || owner->release_error != OK || !owner->member.retained) {
							return false;
						}
					}
					bool found_map_failure = false;
					for (uint32_t i = 0; i < request->readback_count; ++i) {
						const auto &readback = request->readbacks[i];
						if (readback.request != request || readback.source.returned != readback.source.issued || readback.source.completed > readback.source.issued) {
							return false;
						}
						if (readback.source.error == OK) {
							continue;
						}
						if (readback.source.error != ERR_CANT_ACQUIRE_RESOURCE || !readback.source.issued || readback.source.delivered) {
							return false;
						}
						found_map_failure = true;
					}
					return found_map_failure;
				}();
				if (ready.native_error != ERR_BUSY || (!own_tail && !mq_tail) || request->capture_inflight || request->continuation_inflight || (request->compute_list_open || request->draw_list_open) || (report->cause.native_error != OK && !returned_map_failure && !mq_tail) || (!request->cancelled && request->next_action != request->action_count)) {
					if (ready.native_error == ERR_BUSY) {
						trace_release_busy(5, "ready_refused");
					}
					return ready;
				}
			}
			accept = publish = true;
		}
		if (!consume && !accept) {
			*remaining = held;
			remaining->controls = remaining->receipts = remaining->passes = 0;
			report->service_control_serial = serial;
			report->service_pending = 1; // Entire immutable slice is still escrowed.
		}
	}
	if (consume) {
		ProductionControlOutput returned = {};
		const Error error = production_control_consume(ref, serial, &returned);
		if (error != OK) {
			*remaining = held;
			remaining->controls = remaining->receipts = remaining->passes = 0;
			report->service_control_serial = serial;
			report->service_pending = 1;
			return result(error, 16);
		}
		*report = returned.report;
		report->service_control_serial = serial;
		report->service_pending = 0;
		*remaining = held; // Only the old ABI/deadline/authorization is returned.
		const auto &rt = returned.service_usage;
		const auto &owner = returned.owner_usage;
		const uint64_t passes = uint64_t(rt.passes) + owner.passes;
		const uint64_t receipts = uint64_t(rt.receipts) + owner.receipts;
		// The dispatched physical slice (RT or explicit local owner phase) and
		// its owner consumption share one control, never a second debit.
		if (returned.request_serial != ref.handle_serial || returned.control_serial != serial || rt.controls > 1 || owner.controls > 1 || (owner.controls && rt.controls != 1) || rt.controls > held.controls || passes > MIN(held.passes, 64u) || receipts > MIN(held.receipts, 128u)) {
			remaining->controls = remaining->receipts = remaining->passes = 0;
			report->cause = result(ERR_INVALID_DATA, 19);
			return report->cause;
		}
		remaining->controls -= rt.controls;
		remaining->passes -= uint32_t(passes);
		remaining->receipts -= uint32_t(receipts);
		const auto completed = returned.result.native_error == OK ? returned.owner_return : returned.result;
		if (completed.native_error != OK) {
			report->cause = completed;
		}
		return completed; // Never accept offered as a new turn in this same call.
	}
	if (accept) {
		const Error error = production_control_accept(ref, ProductionControlKind::RELEASE, &serial, &offered);
		if (error != OK) {
			return result(error, 16);
		}
		held = offered;
	}
	*remaining = held;
	remaining->controls = remaining->receipts = remaining->passes = 0;
	report->service_control_serial = serial;
	report->service_pending = 1;
	if (publish) {
		const Error scheduled = production_control_schedule(ref, serial);
		if (scheduled != OK && scheduled != ERR_BUSY && scheduled != ERR_UNAVAILABLE) {
			return result(scheduled, 16);
		}
	}
	return result(ERR_BUSY, 16); // Actual FIFO return is consumed on a later call.
}

ProductionOutputPin::ProductionOutputPin(ProductionOutputPin &&other) noexcept {
	if (other.registry) {
		other.registry->production_output_pin_move(*this, other);
	}
}
ProductionOutputPin &ProductionOutputPin::operator=(ProductionOutputPin &&other) noexcept {
	if (this != &other) {
		CRASH_COND(registry); // An existing last-use obligation cannot be overwritten.
		if (other.registry) {
			other.registry->production_output_pin_move(*this, other);
		}
	}
	return *this;
}
ProductionOutputPin::~ProductionOutputPin() {
	CRASH_COND(registry);
}
void Registry::production_output_pin_move(ProductionOutputPin &to, ProductionOutputPin &from) {
	Lock lock(*this);
	CRASH_COND(to.registry || from.registry != this || !from.request || from.request->serial != from.request_serial || from.cell_index >= from.request->capacity.resource_uses);
	auto &cell = from.request->uses[from.cell_index];
	CRASH_COND(cell.request != from.request || cell.output_role != ProductionUseCell::OutputRole::NATIVE_CONSUMER || cell.output_consumer != &from || cell.output_pin_serial != from.serial);
	to.registry = this;
	to.request = from.request;
	to.request_serial = from.request_serial;
	to.serial = from.serial;
	to.cell_index = from.cell_index;
	cell.output_consumer = &to;
	from.registry = nullptr;
	from.request = nullptr;
	from.request_serial = from.serial = 0;
	from.cell_index = UINT32_MAX;
}
bool Registry::production_output_pin_matches(const ProductionOutputPin &pin, GDExtensionProductionRequestRefV1 ref, RenderingDevice &device) {
	// Native scene commits validate the same root while holding this original
	// Registry lock. Borrow that read scope rather than recursively locking it.
	Lock lock(*this, Lock::BLOCK_OR_BORROW);
	return production_output_pin_matches_locked(pin, ref, device);
}
bool Registry::production_output_pin_matches_operation(const ProductionOutputPin &pin, GDExtensionProductionRequestRefV1 ref, RenderingDevice &device, const OriginalOperationIdentity &operation) {
	Lock lock(*this);
	if (!production_output_pin_matches_locked(pin, ref, device)) {
		return false;
	}
	const auto &request = *pin.request;
	const auto &attachment = *request.attachment;
	const OriginalOperationIdentity original{ request.operation.owner_request_nonce, attachment.library_generation,
		device_records[attachment.device].session, request.operation.record_generation, request.operation.canonical_begin, request.operation.canonical_end };
	// All fields come from this actual retained request/attachment/device. The
	// supplied projection cannot issue or replace that original identity.
	return same_original_operation_identity(original, operation);
}
// Read-only retained identity check under Registry and RD locks. It does not
// authorize a physical operation on the owner's thread.
bool Registry::production_output_pin_identity_matches_locked(const ProductionOutputPin &pin, GDExtensionProductionRequestRefV1 ref, RenderingDevice &device) {
	if (pin.registry != this || ref.registry_instance != instance || !pin.request || !pin.serial || pin.request_serial != ref.handle_serial || pin.request->serial != pin.request_serial || pin.cell_index >= pin.request->capacity.resource_uses) {
		return false;
	}
	const auto &request = *pin.request;
	const auto &attachment = *request.attachment;
	const auto &native = device_records[attachment.device];
	const auto &cell = request.uses[pin.cell_index];
	return native.object == &device && native.epoch == attachment.epoch && attachment.held_device == &device && cell.request == &request && cell.output_role == ProductionUseCell::OutputRole::NATIVE_CONSUMER && cell.output_consumer == &pin && cell.output_pin_serial == pin.serial && pin.cell_index >= request.use_count + request.binding_used;
}
bool Registry::production_output_pin_matches_locked(const ProductionOutputPin &pin, GDExtensionProductionRequestRefV1 ref, RenderingDevice &device) {
	return production_output_pin_identity_matches_locked(pin, ref, device) && device_records[pin.request->attachment->device].execution_thread == Thread::get_caller_id();
}
Error Registry::production_output_pin_new_work_matches_locked(const ProductionOutputPin &source, RenderingDevice &device, StringName *detail) {
	if (detail) {
		*detail = StringName();
	}
	auto fail = [&](Error error, const char *cause) {
		if (detail) {
			*detail = StringName(cause);
		}
		return error;
	};
	if (source.registry != this || !source.request || !production_output_pin_matches_locked(source, { instance, source.request_serial }, device)) {
		return fail(ERR_UNAUTHORIZED, "WrongOwner");
	}
	auto &request = *source.request;
	auto &attachment = *request.attachment;
	const auto &native = device_records[attachment.device];
	const auto &record = records[attachment.library];
	if (!record.occupied || record.snapshot.library_generation != attachment.library_generation || record.producer_registration_serial != attachment.producer_serial || !attachment.holder || attachment.holder->pending || attachment.holder->generation != attachment.library_generation || attachment.holder->handle_serial != record.producer_code_holder || !record.producer_attachment_identity) {
		return fail(ERR_INVALID_DATA, "WrongOwner");
	}
	if (!native.live || !device.is_main_instance || RenderingDevice::get_singleton() != &device) {
		return fail(ERR_UNAVAILABLE, "WrongDevice");
	}
	if (phase != Phase::RUNNING || device.native_finalization_returned || !request.frozen || request.cancelled || request.release_started || request.source_device_lost || attachment.closing || !attachment.opened || !record.attached || record.quiescing || record.close_started || record.close_error != OK || record.guard_enrollment != GuardEnrollment::QUALIFIED || device.production_finalization_started.load(std::memory_order_acquire)) {
		return fail(ERR_BUSY, "Revoked");
	}
	return OK;
}
Error Registry::production_output_pin_borrow(const ProductionOutputPin &source, RenderingDevice &device, ProductionOutputPin &pin) {
	Lock lock(*this);
	return production_output_pin_borrow_locked(source, device, pin);
}
Error Registry::production_output_pin_borrow_locked(const ProductionOutputPin &source, RenderingDevice &device, ProductionOutputPin &pin) {
	if (&source == &pin || !pin.is_empty()) {
		return ERR_ALREADY_IN_USE;
	}
	const Error admitted = production_output_pin_new_work_matches_locked(source, device);
	if (admitted != OK) {
		return admitted;
	}
	auto &request = *source.request;
	if (!request.next_output_pin_serial) {
		return ERR_PARAMETER_RANGE_ERROR;
	}
	if (request.use_count > request.capacity.resource_uses || request.binding_used > request.capacity.resource_uses - request.use_count) {
		return ERR_INVALID_DATA;
	}
	const uint32_t i = request.find_unused_output_pin_cell(true);
	if (i != UINT32_MAX) {
		auto &cell = request.uses[i];
		// Retain the same accepted arena and its existing code/device lifetime.
		// No native/source record or accepted capacity is created by this edge.
		const uint64_t serial = request.next_output_pin_serial;
		request.next_output_pin_serial = serial == UINT64_MAX ? 0 : serial + 1;
		pin.registry = this;
		pin.request = &request;
		pin.request_serial = request.serial;
		pin.serial = serial;
		pin.cell_index = i;
		cell.output_role = ProductionUseCell::OutputRole::NATIVE_CONSUMER;
		request.set_use_output_consumer(cell, &pin);
		cell.output_pin_serial = serial;
		request.note_use_touched(i);
		return OK;
	}
	return ERR_OUT_OF_MEMORY; // Only original UNUSED quoted cells can retain metadata.
}
Error Registry::production_output_owner_bind(ProductionOutputPin &pin, RenderingDevice &rd, RID particles, uint64_t generation, uint32_t slot, uint64_t lease, ProductionOutputOwnerKind kind) {
	Lock lock(*this);
	if (!production_output_pin_matches_locked(pin, { instance, pin.request_serial }, rd)) {
		return ERR_UNAUTHORIZED;
	}
	const Error context = production_output_owner_context_locked(pin, rd);
	if (context != OK) {
		return context;
	}
	auto &request = *pin.request;
	auto &row = request.uses[pin.cell_index];
	if (request.capture_inflight || request.cancelled || request.release_started || request.control.state != ProductionControlState::EXECUTING || request.control.input.kind != ProductionControlKind::RECORD || request.next_action || request.graph_count || request.native_count) {
		return ERR_BUSY;
	}
	if (!rd._production_output_owner_matches(kind, particles, generation, slot, lease, pin, { instance, request.serial })) {
		return ERR_UNAUTHORIZED;
	}
	if (row.output_generation) {
		return row.output_owner_kind == kind && row.output_particles == particles && row.output_generation == generation && row.output_slot == slot && row.output_lease == lease ? OK : ERR_ALREADY_IN_USE;
	}
	row.output_owner_kind = kind;
	row.output_particles = particles;
	row.output_generation = generation;
	row.output_slot = slot;
	row.output_lease = lease;
	row.output_prev = UINT32_MAX;
	row.output_next = request.output_owner_head;
	if (row.output_next != UINT32_MAX) {
		request.uses[row.output_next].output_prev = pin.cell_index;
	}
	request.output_owner_head = pin.cell_index;
	if (request.output_owner_cursor == UINT32_MAX) {
		request.output_owner_cursor = pin.cell_index;
	}
	if (kind == ProductionOutputOwnerKind::GENERATION) {
		for (uint32_t i = 0; i < request.resource_count; ++i) {
			auto &resource = request.resources[i];
			if (resource.request == &request && resource.request_serial == request.serial &&
					resource.declaration.resource_kind == GDEXTENSION_PRODUCTION_OUTPUT_METADATA_V1 &&
					resource.declaration.ownership == GDEXTENSION_PRODUCTION_CREATED_BY_OWNER_V1 &&
					resource.metadata_created && !resource.metadata_returned && resource.metadata_data && resource.metadata_consumer &&
					resource.metadata_root_serial == pin.serial) {
				resource.metadata_generation_bound = true;
			}
		}
	}
	return OK;
}

// Authenticate existing exact owner custody only. A different request, even
// from the same attachment, needs an original successor association that this
// leaf cannot manufacture. Cleanup keeps the original non-new-work gate.
Error Registry::production_output_cleanup_context(ProductionPhysicalContextRef context, GDExtensionProductionRequestRefV1 ref, const ProductionOutputPin &pin, RenderingDevice &rd, RID particles, uint64_t generation, uint32_t slot, uint64_t lease) {
	Lock lock(*this);
	ProductionRequest *request = nullptr;
	RenderingDevice *device = nullptr;
	const Error error = production_physical_request_locked(context, ref, request, device, false);
	if (error != OK) {
		return error;
	}
	if (device != &rd || !production_output_pin_matches_locked(pin, ref, rd) || pin.request != request) {
		return ERR_UNAUTHORIZED;
	}
	const auto &row = request->uses[pin.cell_index];
	if (row.output_owner_kind != ProductionOutputOwnerKind::SLOT || !generation || !lease || row.output_particles != particles || row.output_generation != generation || row.output_slot != slot || row.output_lease != lease ||
			!rd._production_output_owner_matches(ProductionOutputOwnerKind::SLOT, particles, generation, slot, lease, pin, ref)) {
		return ERR_UNAUTHORIZED;
	}
	return OK;
}

// Withdraw is cleanup of the independently installed original generation
// root. A slot pin or matching scalar tuple cannot authenticate that root.
Error Registry::production_output_generation_cleanup_context(ProductionPhysicalContextRef context, GDExtensionProductionRequestRefV1 ref, const ProductionOutputPin &pin, RenderingDevice &rd, RID particles, uint64_t generation) {
	Lock lock(*this);
	ProductionRequest *request = nullptr;
	RenderingDevice *device = nullptr;
	const Error error = production_physical_request_locked(context, ref, request, device, false);
	if (error != OK) {
		return error;
	}
	if (device != &rd || !production_output_pin_matches_locked(pin, ref, rd) || pin.request != request) {
		return ERR_UNAUTHORIZED;
	}
	const auto &row = request->uses[pin.cell_index];
	if (row.output_owner_kind != ProductionOutputOwnerKind::GENERATION || !generation || !particles.is_valid() ||
			row.output_particles != particles || row.output_generation != generation || row.output_slot != UINT32_MAX || row.output_lease ||
			!rd._production_output_owner_matches(ProductionOutputOwnerKind::GENERATION, particles, generation, UINT32_MAX, 0, pin, ref)) {
		return ERR_UNAUTHORIZED;
	}
	return OK;
}

// Enter and return holding Registry and RD locks, within original OBSERVE.
// Sweeps across live output owners up to the offered pass/receipt/deadline
// budget (preserving single-owner dispatch when budget.passes <= 1).
Error Registry::production_output_owners_service_locked(ProductionRequest &request, RenderingDevice &rd) {
	auto &control = request.control;
	if (control.state != ProductionControlState::EXECUTING || control.input.kind != ProductionControlKind::OBSERVE || control.input.request_serial != request.serial) {
		return ERR_UNAUTHORIZED;
	}
	if (request.output_owner_cursor == UINT32_MAX) {
		return OK;
	}
	const auto &budget = control.input.budget;
	auto &usage = control.output.service_usage;
	auto budget_exhausted = [&]() {
		return !budget.controls || usage.passes >= MIN(budget.passes, 64u) || usage.receipts >= MIN(budget.receipts, 128u) ||
				!budget.deadline_micros || OS::get_singleton()->get_ticks_usec() >= budget.deadline_micros ||
				request.capture_inflight || request.continuation_inflight || request.source_device_lost ||
				request.revision > UINT64_MAX - uint64_t(request.capacity.graph_memberships) * 2 - uint64_t(request.capacity.native_memberships) * 2 - request.capacity.readbacks - request.capacity.resources - 8;
	};
	if (budget_exhausted()) {
		return ERR_BUSY;
	}
	const uint64_t serial = request.serial, control_serial = control.serial;
	auto *const attachment = request.attachment;
	const uint64_t epoch = attachment->epoch;
	const bool multi_owner = budget.passes > 1;
	uint32_t no_progress_streak = 0;
	Error aggregate_result = OK;
	for (;;) {
		if (request.output_owner_cursor == UINT32_MAX) {
			return OK;
		}
		if (budget_exhausted()) {
			return ERR_BUSY;
		}
		uint32_t live_owners = 0;
		for (uint32_t c = request.output_owner_head; c != UINT32_MAX; c = request.uses[c].output_next) {
			if (c >= request.capacity.resource_uses || ++live_owners > request.capacity.resource_uses) {
				return ERR_INVALID_DATA;
			}
		}
		if (multi_owner && no_progress_streak >= live_owners) {
			return aggregate_result;
		}
		const uint32_t index = request.output_owner_cursor;
		if (index >= request.capacity.resource_uses) {
			return ERR_INVALID_DATA;
		}
		const auto &row = request.uses[index];
		if (row.request != &request || row.output_role != ProductionUseCell::OutputRole::NATIVE_CONSUMER || !row.output_generation || !row.output_consumer || !production_output_pin_matches_locked(*row.output_consumer, { instance, request.serial }, rd)) {
			return ERR_INVALID_DATA;
		}
		const ProductionOutputOwnerKind kind = row.output_owner_kind;
		const RID particles = row.output_particles;
		const uint64_t generation = row.output_generation, lease = row.output_lease, pin_serial = row.output_pin_serial;
		const uint32_t slot = row.output_slot;
		ProductionOutputPin *const pin = row.output_consumer; // Synchronous original custody, never persisted.
		if (!rd._production_output_owner_matches(kind, particles, generation, slot, lease, *pin, { instance, request.serial })) {
			return ERR_INVALID_DATA;
		}
		// Advance before owner may unlink this row. unpin repairs this cursor.
		request.output_owner_cursor = row.output_next != UINT32_MAX ? row.output_next : request.output_owner_head;
		const uint32_t passes_before = usage.passes;
		const uint32_t receipts_before = usage.receipts;
		const uint64_t revision_before = request.revision;
		usage.controls = 1; // Same original OBSERVE control, not a second pass.
		// O(1) locator dispatch per owner visit. Actual component phases alone
		// debit passes/receipts, so a positive pass slice can make progress.
		production_native_effect_enter_locked(request);
		++request.capture_inflight;
		rd._thread_safe_.unlock();
		unlock_mutex_for_call();
		const Error result = rd._production_output_owner_service(kind, particles, generation, slot, lease, *pin, budget, usage);
		// Blocking acquisition is RD -> Registry, as in native source capture and
		// owned factory return. Registry-held entry points use RD.try_lock() and
		// return ERR_BUSY on contention; they must never wait for RD. The capture
		// pin retains this original request while both locks are released.
		rd._thread_safe_.lock();
		relock_mutex_after_call();
		CRASH_COND(!request.capture_inflight);
		--request.capture_inflight;
		if (request.serial != serial || request.control.serial != control_serial || request.control.state != ProductionControlState::EXECUTING || request.attachment != attachment || attachment->held_device != &rd || attachment->epoch != epoch || device_records[attachment->device].epoch != epoch || device_records[attachment->device].object != &rd) {
			return ERR_INVALID_DATA;
		}
		// Re-resolve the original finite row. The callback may have unpinned it;
		// neither the old pin pointer nor an owner pointer is touched after return.
		const auto &returned = request.uses[index];
		const bool unlinked = returned.request == &request && returned.output_role == ProductionUseCell::OutputRole::UNUSED && returned.output_owner_kind == ProductionOutputOwnerKind::NONE && !returned.output_consumer && !returned.output_pin_serial && !returned.output_generation && returned.output_prev == UINT32_MAX && returned.output_next == UINT32_MAX;
		if (!unlinked && (returned.request != &request || returned.output_role != ProductionUseCell::OutputRole::NATIVE_CONSUMER || returned.output_pin_serial != pin_serial || returned.output_owner_kind != kind || returned.output_particles != particles || returned.output_generation != generation || returned.output_slot != slot || returned.output_lease != lease)) {
			return ERR_INVALID_DATA;
		}
		if (result != OK && result != ERR_BUSY) {
			return result;
		}
		if (!multi_owner) {
			return result;
		}
		if (result == ERR_BUSY) {
			aggregate_result = ERR_BUSY;
		}
		const bool made_progress = unlinked || usage.passes != passes_before || usage.receipts != receipts_before || request.revision != revision_before;
		no_progress_streak = made_progress ? 0 : no_progress_streak + 1;
	}
}

Error Registry::production_output_generation_return(ProductionOutputPin &pin, RenderingDevice &rd, RID particles,
		uint64_t generation, const GDExtensionProductionServiceBudgetV1 &budget, ProductionServiceUsage &usage) {
	Lock lock(*this);
	if (!production_output_pin_matches_locked(pin, { instance, pin.request_serial }, rd)) {
		return ERR_UNAUTHORIZED;
	}
	auto &request = *pin.request;
	auto &control = request.control;
	const auto &row = request.uses[pin.cell_index];
	if (row.output_owner_kind != ProductionOutputOwnerKind::GENERATION || row.output_particles != particles || row.output_generation != generation || row.output_slot != UINT32_MAX || row.output_lease ||
			!rd._production_output_owner_matches(ProductionOutputOwnerKind::GENERATION, particles, generation, UINT32_MAX, 0, pin, { instance, request.serial }) ||
			control.state != ProductionControlState::EXECUTING || control.input.kind != ProductionControlKind::OBSERVE || control.input.request_serial != request.serial ||
			&budget != &control.input.budget || &usage != &control.output.service_usage || request.capture_inflight != 1 || request.continuation_inflight) {
		return ERR_UNAUTHORIZED;
	}
	if (control.output.output_generation.native_released || !budget.controls || usage.passes >= MIN(budget.passes, 64u) ||
			usage.receipts >= MIN(budget.receipts, 128u) || !budget.deadline_micros || OS::get_singleton()->get_ticks_usec() >= budget.deadline_micros) {
		return ERR_BUSY;
	}
	ProductionOutputGenerationResult terminal = {};
	const Error ready = rd._production_output_generation_ready(particles, generation, pin, { instance, request.serial }, terminal.unused_slots, terminal.returned_slots);
	if (ready != OK) {
		return ready;
	}
	const Error projected = production_report_contents_locked(request, terminal.root_source);
	if (projected != OK) {
		return projected;
	}
	// Each installed generation's placement owner remains alive until its RID
	// is actually freed. Sibling generations must be able to return their roots
	// independently, including after a sibling root was unpinned but before its
	// particles_free. A metadata bind to an uninstalled pin is not this proof.
	// The complete request report and reclaim gate still count every allocation.
	uint32_t owner_metadata_pending = 0;
	for (uint32_t i = 0; i < request.resource_count; ++i) {
		const auto &resource = request.resources[i];
		owner_metadata_pending += resource.request == &request && resource.request_serial == request.serial &&
				resource.declaration.resource_kind == GDEXTENSION_PRODUCTION_OUTPUT_METADATA_V1 &&
				resource.declaration.ownership == GDEXTENSION_PRODUCTION_CREATED_BY_OWNER_V1 &&
				resource.metadata_created && !resource.metadata_returned && resource.metadata_data && resource.metadata_consumer &&
				((resource.metadata_root_serial && resource.metadata_generation_bound) ||
						(resource.metadata_kind == 2 && !resource.metadata_root_serial && !resource.metadata_generation_bound));
	}
	if (request.source_device_lost || (request.compute_list_open || request.draw_list_open) || (!request.cancelled && request.next_action != request.action_count) ||
			terminal.root_source.possible_obligations || terminal.root_source.physical_returns_pending != owner_metadata_pending ||
			terminal.root_source.known_obligations != terminal.root_source.complete_obligations) {
		return ERR_BUSY;
	}
	if (OS::get_singleton()->get_ticks_usec() >= budget.deadline_micros) {
		return ERR_BUSY;
	}
	terminal.registry_instance = instance;
	terminal.request_serial = request.serial;
	terminal.control_serial = control.serial;
	terminal.root_serial = pin.serial;
	terminal.particles = particles.get_id();
	terminal.generation = generation;
	terminal.native_released = true;
	// Save while the original root is still retained. No concurrent reader can
	// consume EXECUTING; a failed unpin rolls back this tentative result.
	control.output.output_generation = terminal;
	const Error error = production_output_unpin_locked(pin);
	if (error != OK) {
		control.output.output_generation = {};
		return error;
	}
	++usage.passes;
	usage.controls = 1;
	// The original control/request keeps arena and code alive through consume.
	return OK;
}

Error Registry::production_output_unpin(ProductionOutputPin &pin) {
	Lock lock(*this);
	return production_output_unpin_locked(pin);
}

Error Registry::production_output_unpin_locked(ProductionOutputPin &pin) {
	if (!pin.registry) {
		return ERR_DOES_NOT_EXIST;
	}
	if (pin.registry != this || !pin.request || pin.request->serial != pin.request_serial || !pin.serial || pin.cell_index >= pin.request->capacity.resource_uses) {
		return ERR_INVALID_DATA;
	}
	auto &request = *pin.request;
	if (request.continuation_inflight) {
		return ERR_BUSY;
	}
	auto &attachment = *request.attachment;
	const auto &native = device_records[attachment.device];
	if (native.execution_thread != Thread::get_caller_id()) {
		return ERR_UNAUTHORIZED;
	}
	auto &cell = request.uses[pin.cell_index];
	if (cell.request != &request || cell.output_role != ProductionUseCell::OutputRole::NATIVE_CONSUMER || cell.output_consumer != &pin || cell.output_pin_serial != pin.serial || pin.cell_index < request.use_count + request.binding_used) {
		return ERR_INVALID_DATA;
	}
	if (cell.output_owner_kind == ProductionOutputOwnerKind::GENERATION) {
		const auto &control = request.control;
		const auto &terminal = control.output.output_generation;
		if (control.state != ProductionControlState::EXECUTING || control.input.kind != ProductionControlKind::OBSERVE ||
				!terminal.native_released || terminal.registry_instance != instance || terminal.request_serial != request.serial ||
				terminal.control_serial != control.serial || terminal.root_serial != pin.serial ||
				terminal.particles != cell.output_particles.get_id() || terminal.generation != cell.output_generation) {
			return ERR_BUSY;
		}
	}
	uint64_t owned_groups[64];
	uint32_t owned_group_count = 0;
	bool owned_groups_overflow = false;
	for (uint32_t g = request.disposal_group_head; g != UINT32_MAX; g = request.uses[g].disposal_group_next) {
		const auto &group = request.uses[g];
		if (group.output_role == ProductionUseCell::OutputRole::DISPOSAL_GROUP && group.disposal_group_pin_serial == pin.serial) {
			if (!group.disposal_group_dropped) {
				return ERR_BUSY;
			}
			if (owned_group_count < 64) {
				owned_groups[owned_group_count++] = group.disposal_group_serial;
			} else {
				owned_groups_overflow = true;
			}
		}
	}
	if (owned_group_count > 0) {
		auto owns_group = [&](uint64_t serial) {
			if (!serial) {
				return false;
			}
			for (uint32_t k = 0; k < owned_group_count; ++k) {
				if (owned_groups[k] == serial) {
					return true;
				}
			}
			if (!owned_groups_overflow) {
				return false;
			}
			for (uint32_t g = request.disposal_group_head; g != UINT32_MAX; g = request.uses[g].disposal_group_next) {
				const auto &group = request.uses[g];
				if (group.output_role == ProductionUseCell::OutputRole::DISPOSAL_GROUP && group.disposal_group_serial == serial && group.disposal_group_pin_serial == pin.serial) {
					return true;
				}
			}
			return false;
		};
		const uint32_t end = MIN(request.disposal_use_high_water, request.capacity.resource_uses);
		for (uint32_t i = request.use_count + request.binding_used; i < end; ++i) {
			const auto &member = request.uses[i];
			if (member.output_role != ProductionUseCell::OutputRole::DISPOSAL_RESERVED && member.output_role != ProductionUseCell::OutputRole::DISPOSAL_MEMBER) {
				continue;
			}
			if (!owns_group(member.disposal_group_serial)) {
				continue;
			}
			if (member.output_role == ProductionUseCell::OutputRole::DISPOSAL_RESERVED) {
				return ERR_BUSY;
			}
			const uint8_t state = member.disposal.state.load(std::memory_order_acquire);
			if (state != 3 && state != 4 && state != 6 && state != 7) {
				return ERR_BUSY;
			}
		}
	}
	if (cell.output_owner_kind == ProductionOutputOwnerKind::SLOT) {
		for (uint32_t i = 0; i < request.action_count; ++i) {
			auto &action = request.actions[i];
			if (action.output_root == pin.serial && action.output_particles == cell.output_particles && action.output_generation == cell.output_generation && action.output_slot == cell.output_slot && action.output_lease == cell.output_lease) {
				action.output_state = ProductionActionCell::OutputState::RETURNED;
			}
		}
	}
	// Return only this custody edge. No request/native completion, driver call,
	// unpin of backing resources, new admission or metadata refund is implied.
	if (cell.output_generation) {
		if (cell.output_prev != UINT32_MAX) {
			request.uses[cell.output_prev].output_next = cell.output_next;
		} else {
			request.output_owner_head = cell.output_next;
		}
		if (cell.output_next != UINT32_MAX) {
			request.uses[cell.output_next].output_prev = cell.output_prev;
		}
		if (request.output_owner_cursor == pin.cell_index) {
			request.output_owner_cursor = cell.output_next != UINT32_MAX ? cell.output_next : request.output_owner_head;
		}
		cell.output_owner_kind = ProductionOutputOwnerKind::NONE;
		cell.output_particles = RID();
		cell.output_generation = cell.output_lease = 0;
		cell.output_slot = cell.output_prev = cell.output_next = UINT32_MAX;
	}
	cell.output_demand_live.store(false, std::memory_order_release);
	cell.output_demand_ready = false;
	cell.output_demand = {};
	cell.output_role = ProductionUseCell::OutputRole::UNUSED;
	request.set_use_output_consumer(cell, nullptr);
	cell.output_pin_serial = 0;
	request.note_output_pin_freed(pin.cell_index);
	pin.registry = nullptr;
	pin.request = nullptr;
	pin.request_serial = pin.serial = 0;
	pin.cell_index = UINT32_MAX;
	return OK;
}
GDExtensionDeviceSessionResultV1 Registry::production_release(GDExtensionProductionRequestRefV1 ref) {
	Lock lock(*this);
	ProductionRequest *r = nullptr;
	RenderingDevice *rd = nullptr;
	Error e = production_request_locked(ref, false, r, rd);
	if (e != OK) {
		return result(e, 16);
	}
	if (!production_native_record_reject_wait_locked(*r)) {
		auto &cell = r->control;
		if (!r->native_prepared_executor && r->attachment && r->attachment->scene_registration &&
				cell.serial && cell.state == ProductionControlState::QUEUED && cell.scene_waiting &&
				cell.input.kind == ProductionControlKind::RECORD && !cell.input.output_cancel &&
				cell.input.request_serial == r->serial && cell.input.record_generation == r->operation.record_generation &&
				cell.record_history.admitted && !r->capture_inflight && !r->continuation_inflight) {
			cell.scene_waiting = false;
			production_control_execute_locked(*r, nullptr);
		}
	}
	if (r->control.state != ProductionControlState::OWNER_CONSUMED) {
		return result(ERR_BUSY, 16);
	}
	return production_release_locked(*r, rd, true);
}
bool Registry::production_release_main_fast_path_eligible_locked(const ProductionRequest &r, const GDExtensionProductionServiceBudgetV1 &offered, const GDExtensionProductionReportV2 &report, RenderingDevice *rd, uint32_t *r_sd_slot_count, bool *r_has_pins) const {
	if (r_sd_slot_count) {
		*r_sd_slot_count = 0;
	}
	if (r_has_pins) {
		*r_has_pins = false;
	}
	if (!r.serial || !r.attachment || r.control.state != ProductionControlState::OWNER_CONSUMED ||
			r.capture_inflight || r.continuation_inflight || r.effects_pending || r.source_device_lost ||
			r.maintenance_serial || r.compute_list_open || r.draw_list_open ||
			r.native_prepared_unread || r.native_batch_pending_ack ||
			r.release_ready.control_serial != 0 ||
			r.disposal_group_head != UINT32_MAX || r.output_owner_cursor != UINT32_MAX || r.output_owner_head != UINT32_MAX ||
			r.action_count == 0 || r.next_action != r.action_count ||
			r.segment.segment == 0 || r.acknowledged_segment != r.segment.segment ||
			report.possible_obligations != 0 || report.known_obligations != report.complete_obligations ||
			report.physical_returns_pending != 0 ||
			!offered.controls) {
		return false;
	}
	const bool on_render_thread = rd && rd->native_immutable_is_render_thread();
	uint32_t sd_slot_count = 0;
	bool has_pins = false;
	const uint32_t res_count = r.resource_count;
	const ProductionResourceSlot *const res_ptr = r.resources;
	for (uint32_t i = 0; i < res_count; ++i) {
#if defined(__GNUC__) || defined(__clang__)
		if (i + 4u < res_count) {
			__builtin_prefetch(&res_ptr[i + 4u], 0, 1);
			__builtin_prefetch(reinterpret_cast<const uint8_t *>(&res_ptr[i + 4u]) + 128, 0, 1);
		}
#endif
		const auto &slot = res_ptr[i];
		if (unlikely(slot.transfer_pending || slot.metadata_data || slot.metadata_consumer ||
					!slot.output_predecessor_view.is_empty() ||
					(slot.scene_depth_lease_count != 0 && !on_render_thread) ||
					slot.retiring || slot.material_pipeline_shader_hold.is_active() || slot.material_pipeline_reservation.is_valid())) {
			return false;
		}
		if (unlikely(slot.scene_depth_lease_count != 0)) {
			++sd_slot_count;
		}
		if (unlikely(slot.declaration.ownership == GDEXTENSION_PRODUCTION_CREATED_BY_OWNER_V1 &&
					!slot.cached_persistent_set && !slot.returned && slot.primary.is_valid())) {
			return false;
		}
		has_pins |= slot.use_count != 0;
	}
	const uint32_t required_native_steps = (r.native_owner_count > 0 && !r.native_owners_overflowed) ? r.native_owner_count : r.native_count;
	const uint32_t total_required_steps = required_native_steps + sd_slot_count;
	if (MIN(offered.passes, 64u) < total_required_steps || MIN(offered.receipts, 128u) < total_required_steps) {
		return false;
	}
	const uint32_t act_count = r.action_count;
	const ProductionActionCell *const act_ptr = r.actions;
	const bool check_all_camera_sub = r.has_native_output_action;
	for (uint32_t i = 0; i < act_count; ++i) {
#if defined(__GNUC__) || defined(__clang__)
		if (i + 4u < act_count) {
			__builtin_prefetch(&act_ptr[i + 4u], 0, 1);
			__builtin_prefetch(reinterpret_cast<const uint8_t *>(&act_ptr[i + 4u]) + 128, 0, 1);
		}
#endif
		const auto &action = act_ptr[i];
		if (unlikely(action.material_qualification || action.scene_attempt.content.is_valid() ||
					action.preinput_camera_source.is_valid() || action.scene_cull_capture.is_valid() ||
					((check_all_camera_sub || action.output_state != ProductionActionCell::OutputState::UNBOUND) &&
							action.camera_ready_subscriber.registry && !action.camera_ready_subscriber.released) ||
					(action.preinput_host_prepared && !action.preinput_host_returned))) {
			return false;
		}
	}
	if (r_sd_slot_count) {
		*r_sd_slot_count = sd_slot_count;
	}
	if (r_has_pins) {
		*r_has_pins = has_pins;
	}
	return true;
}

bool Registry::production_release_owner_tail_locked(const ProductionRequest &r, RenderingDevice *rd, bool require_proof) const {
	if (!r.serial || !r.attachment || !rd || !rd->driver || r.attachment->held_device != rd || r.capture_inflight || r.continuation_inflight || r.effects_pending || r.source_device_lost || r.maintenance_serial || r.compute_list_open || r.draw_list_open || (!r.cancelled && r.next_action != r.action_count)) {
		return false;
	}
	const auto &device = device_records[r.attachment->device];
	if (!device.live || device.object != rd || device.epoch != r.attachment->epoch || !rd->is_main_instance) {
		return false;
	}
	const auto &proof = r.release_ready;
	if (require_proof && (!proof.control_serial || proof.request_serial != r.serial || proof.revision != r.revision || proof.record_generation != r.operation.record_generation || proof.device_epoch != r.attachment->epoch || proof.next_pin_serial != r.next_output_pin_serial || proof.native_count != r.native_count || proof.graph_count != r.graph_count)) {
		return false;
	}
	if (r.resource_count > r.capacity.resources || r.action_count > r.capacity.suboperations || r.graph_count > r.capacity.graph_memberships || r.native_count > r.capacity.native_memberships || r.readback_count > r.capacity.readbacks) {
		return false;
	}
	if (r.output_consumer_count > 0) {
		for (uint32_t i = 0, end = r.uses_touched_end(); i < end; ++i) {
			if (r.uses[i].output_consumer) {
				return false;
			}
		}
	}
	for (uint32_t i = 0; i < r.resource_count; ++i) {
		if (r.resources[i].transfer_pending || r.resources[i].metadata_data || r.resources[i].metadata_consumer || !r.resources[i].output_predecessor_view.is_empty() || r.resources[i].scene_depth_lease_count != 0) {
			return false;
		}
	}
	for (uint32_t i = 0; i < r.graph_count; ++i) {
		if (!r.graphs || r.graphs[i].request != &r || r.graphs[i].pending) {
			return false;
		}
	}
	for (uint32_t i = 0, end = MIN(r.resource_count, r.capacity.return_cells); i < end; ++i) {
		if (r.returns[i].pending) {
			return false;
		}
	}
	for (uint32_t i = 0; i < r.readback_count; ++i) {
		if (r.readbacks[i].source.issued && r.readbacks[i].source.returned != r.readbacks[i].source.issued) {
			return false;
		}
	}
	for (uint32_t i = 0; i < r.action_count; ++i) {
		const auto &action = r.actions[i];
		if (action.material_qualification || action.scene_attempt.content.is_valid() || action.preinput_camera_source.is_valid() || (action.camera_ready_subscriber.registry && !action.camera_ready_subscriber.released) || (action.preinput_host_prepared && !action.preinput_host_returned)) {
			return false;
		}
	}
	bool pending = false;
	for (uint32_t i = 0; i < r.native_count; ++i) {
		const ProductionNativeCell *owner = nullptr;
		if (production_native_owner_locked(r, i, owner) != OK) {
			return false;
		}
		if (r.natives[i].owner_index != i || owner->member.source.issue == RDD::IssueFact::NotIssued) {
			continue;
		}
		if (owner->observation.state != NativeSourceObservation::State::Complete || !owner->member.retained) {
			return false;
		}
		pending |= !owner->member.owner_released;
	}
	return pending;
}

void Registry::production_release_owner_execute_locked(ProductionRequest &request, RenderingDevice *rd) {
	auto &cell = request.control;
	CRASH_COND(cell.state != ProductionControlState::PENDING || cell.input.kind != ProductionControlKind::RELEASE || !cell.input.release_owner_only);
	cell.state = ProductionControlState::EXECUTING;
	cell.output = {};
	cell.output.request_serial = request.serial;
	cell.output.control_serial = cell.serial;
	cell.output.service_usage.controls = cell.input.budget.controls ? 1 : 0;
	if (!production_release_owner_tail_locked(request, rd, true) || !service_budget_active(cell.input.budget)) {
		request.release_ready = {};
		cell.output.result = result(ERR_BUSY, 16);
	} else {
		// Actual original owner cursor work under this NEW cell's immutable slice.
		// The arena stays alive until a later consume collects this exact result.
		ProductionServiceUsage used{};
		cell.output.result = production_release_locked(request, rd, true, &cell.input.budget, &used, true);
		CRASH_COND(used.controls > 1 || used.passes > MIN(cell.input.budget.passes, 64u) || used.receipts > MIN(cell.input.budget.receipts, 128u));
		cell.output.service_usage.passes = used.passes;
		cell.output.service_usage.receipts = used.receipts;
	}
	production_report_locked(request, cell.output.report);
	cell.state = ProductionControlState::RETURNED;
	request.attachment->metadata_pending = request.attachment->metadata_receiver != nullptr;
	if (NativeDrainDiagnostic::enabled()) {
		NativeDrainDiagnostic::Span trace("release.owner.dispatch", request.serial, cell.serial, cell.output.service_usage.controls, cell.output.service_usage.passes, cell.output.service_usage.receipts, request.release_cursor);
		trace.result(cell.output.result.native_error, "fresh_owner_stage_not_rt_dispatch");
	}
}

GDExtensionDeviceSessionResultV1 Registry::production_release_locked(ProductionRequest &request, RenderingDevice *rd, bool reclaim, const GDExtensionProductionServiceBudgetV1 *budget, ProductionServiceUsage *usage, bool preserve_arena, bool p_fast_path_preverified, bool p_fast_path_has_pins) {
	auto *r = &request;

	// Temporary first-per-site observation of this ORIGINAL cancelled request.
	auto trace_release_busy = [&](uint32_t site, const char *field, uint32_t index = UINT32_MAX, const ProductionUseCell *pin = nullptr) {
		if (!r->cancelled || !Lock::owns(*this)) {
			return;
		}
		const NativeDrainDiagnostic::EnvironmentValue enabled_val("ANGE_TRACE_OUTPUT_RELEASE_BUSY");
		const char *enabled = enabled_val.get();
		if (!enabled || enabled[0] != '1') {
			return;
		}
		const NativeDrainDiagnostic::EnvironmentValue target_val("ANGE_TRACE_OUTPUT_RELEASE_NONCE");
		if (const char *target = target_val.get()) {
			if (target[0] < '0' || target[0] > '9') {
				return;
			}
			const int saved_errno = errno;
			errno = 0;
			char *end = nullptr;
			const auto wanted = std::strtoull(target, &end, 10);
			const bool exact = errno == 0 && *end == '\0';
			errno = saved_errno;
			if (!exact || wanted != r->operation.owner_request_nonce) {
				return;
			}
		}
		static std::atomic<uint64_t> emitted{ 0 };
		const uint64_t bit = uint64_t(1) << site;
		if (emitted.fetch_or(bit, std::memory_order_relaxed) & bit) {
			return;
		}
		const auto *b = budget;
		const ProductionServiceUsage *u = usage;
		std::fprintf(stderr, "[OUTPUT-RELEASE-BUSY] phase=locked site=%s serial=%llu control=%llu kind=%u state=%u index=%u revision=%llu unread=%u capture=%u continuation=%u effects=%u lost=%u maintenance=%llu release_started=%u release_cursor=%u actions=%u:%u graphs=%u natives=%u source_consumer=%p source_pin=%llu source_owner=%u source_slot=%u source_lease=%llu budget=%u:%u:%u:%u usage_controls_receipts_passes=%u:%u:%u reclaim=%u preserve=%u\n",
				field, (unsigned long long)r->serial, (unsigned long long)r->control.serial, unsigned(r->control.input.kind), unsigned(r->control.state), index,
				(unsigned long long)r->revision, r->native_prepared_unread, r->capture_inflight, r->continuation_inflight, unsigned(r->effects_pending), unsigned(r->source_device_lost),
				(unsigned long long)r->maintenance_serial, unsigned(r->release_started), r->release_cursor, r->next_action, r->action_count, r->graph_count, r->native_count,
				static_cast<const void *>(pin ? pin->output_consumer : nullptr), (unsigned long long)(pin ? pin->output_pin_serial : 0), unsigned(pin ? pin->output_owner_kind : ProductionOutputOwnerKind::NONE),
				pin ? pin->output_slot : UINT32_MAX, (unsigned long long)(pin ? pin->output_lease : 0), unsigned(b != nullptr), b ? b->controls : 0, b ? b->receipts : 0, b ? b->passes : 0,
				u ? u->controls : 0, u ? u->receipts : 0, u ? u->passes : 0, unsigned(reclaim), unsigned(preserve_arena));
	};
	if (usage) {
		*usage = {};
	}
	if (request.native_prepared_unread) {
		trace_release_busy(1, "native_prepared_unread");
		return result(ERR_BUSY, 16);
	} // Exact native replies remain with their original owner.
	// Original RT owner must return this hold after pipeline physical return.
	// Owner/library release cannot reclaim an arena still named by a pipeline.
	// Fused single pass over r->resources collects rare-path triggers + has_pins.
	uint32_t first_transfer_i = UINT32_MAX;
	uint32_t first_meta_i = UINT32_MAX;
	uint32_t first_sd_i = UINT32_MAX;
	uint32_t first_pred_i = UINT32_MAX;
	bool has_pins = p_fast_path_preverified ? p_fast_path_has_pins : false;
	bool native_refs_pending = false, native_issued = false;
	uint32_t first_action_tail_i = UINT32_MAX;
	if (likely(p_fast_path_preverified)) {
		// Caller (production_release_v2) JUST ran production_report_locked() and
		// production_release_main_fast_path_eligible_locked() under the same held Registry
		// lock with zero unlocks and confirmed 0 transfers/metadata/predecessors/scene-depth/
		// pending graphs/pending returns/unreturned readbacks/action custody.
		for (uint32_t k = 0; k < r->native_owner_count; ++k) {
			const uint32_t idx = r->native_owner_indices[k];
			if (unlikely(idx >= r->native_count)) {
				return result(ERR_INVALID_DATA, 16);
			}
			const auto &owner = r->natives[idx];
			if (owner.owner_index != idx) {
				continue;
			}
			if (owner.member.source.issue == RDD::IssueFact::NotIssued) {
				if (unlikely(owner.member.retained || owner.member.owner_released)) {
					return result(ERR_INVALID_DATA, 16);
				}
				continue;
			}
			native_issued = true;
			if (unlikely(owner.observation.state != NativeSourceObservation::State::Complete || !owner.member.retained)) {
				trace_release_busy(13, "native_observation_incomplete", idx);
				return result(ERR_BUSY, 16);
			}
			native_refs_pending |= !owner.member.owner_released;
		}
		if (native_issued && (!rd || !r->attachment || !device_records[r->attachment->device].live)) {
			return result(ERR_UNAVAILABLE, 16);
		}
	} else {
		for (uint32_t i = 0; i < r->resource_count; ++i) {
#if defined(__GNUC__) || defined(__clang__)
			if (i + 4u < r->resource_count) {
				__builtin_prefetch(&r->resources[i + 4u], 0, 1);
				__builtin_prefetch(reinterpret_cast<const uint8_t *>(&r->resources[i + 4u]) + 128, 0, 1);
			}
#endif
			const auto &resource = r->resources[i];
			if (unlikely(resource.material_pipeline_shader_hold.is_active() || resource.material_pipeline_reservation.is_valid())) {
				trace_release_busy(2, "material_pipeline_hold", i);
				return result(ERR_BUSY, 16);
			}
			if (unlikely(resource.transfer_pending) && first_transfer_i == UINT32_MAX) {
				first_transfer_i = i;
			}
			if (unlikely(resource.metadata_data || resource.metadata_consumer) && first_meta_i == UINT32_MAX) {
				first_meta_i = i;
			}
			if (unlikely(resource.scene_depth_lease_count != 0) && first_sd_i == UINT32_MAX) {
				first_sd_i = i;
			}
			if (unlikely(!resource.output_predecessor_view.is_empty()) && first_pred_i == UINT32_MAX) {
				first_pred_i = i;
			}
			has_pins |= resource.use_count != 0;
		}
		if (r->uses && r->output_consumer_count > 0) {
			for (uint32_t i = 0, end = r->uses_touched_end(); i < end; ++i) {
				if (r->uses[i].output_consumer) {
					trace_release_busy(3, "output_consumer", i, &r->uses[i]);
					return result(ERR_BUSY, 16); // Actual consumer last-use still owns this arena.
				}
			}
		}
		if (r->maintenance_serial) {
			if (!rd || !rd->_thread_safe_.try_lock()) {
				trace_release_busy(4, "maintenance_rd_lock");
				return result(ERR_BUSY, 16);
			}
			const bool active = rd->native_disposal_active && r->maintenance_serial == rd->native_disposal_continuation.serial;
			rd->_thread_safe_.unlock();
			if (active) {
				trace_release_busy(5, "maintenance_active");
				return result(ERR_BUSY, 16); // Finish the original accepted cursor before reclaim.
			}
			r->maintenance_serial = 0;
		}
		if (r->capture_inflight || r->continuation_inflight || r->effects_pending || r->source_device_lost) {
			trace_release_busy(6, "inflight_effects_or_device");
			return result(ERR_BUSY, 16);
		}
		if (r->graph_count > r->capacity.graph_memberships || r->native_count > r->capacity.native_memberships) {
			return result(ERR_INVALID_DATA, 16);
		}
		for (uint32_t i = 0; i < r->graph_count; ++i) {
#if defined(__GNUC__) || defined(__clang__)
			if (i + 4u < r->graph_count) {
				__builtin_prefetch(&r->graphs[i + 4u], 0, 1);
			}
#endif
			if (unlikely(!r->graphs || r->graphs[i].request != r)) {
				return result(ERR_INVALID_DATA, 16);
			}
			if (unlikely(r->graphs[i].pending)) {
				trace_release_busy(7, "graph_pending", i);
				return result(ERR_BUSY, 16);
			}
		}
		if (unlikely(first_transfer_i != UINT32_MAX || first_meta_i != UINT32_MAX)) {
			const uint32_t res_start = MIN(first_transfer_i, first_meta_i);
			for (uint32_t i = res_start; i < r->resource_count; ++i) {
				auto &resource = r->resources[i];
				if (resource.transfer_pending) {
					trace_release_busy(8, "transfer_pending", i);
					return result(ERR_BUSY, 16);
				}
				if (!resource.metadata_data && !resource.metadata_consumer) {
					continue;
				}
				if (resource.metadata_kind == 2) {
					return result(output_metadata_selection_release_locked(*r, resource, rd, reclaim, budget, usage), 16);
				}
				if (reclaim || !resource.metadata_generation_bound || !resource.metadata_root_serial || !resource.metadata_consumed_control_serial ||
						!resource.metadata_consumed_particles || !resource.metadata_consumed_generation || !resource.metadata_data || !resource.metadata_consumer || resource.metadata_returned) {
					trace_release_busy(9, "metadata_owner_bound", i);
					return result(ERR_BUSY, 16);
				}
				// Host readiness may admit only this exact consumed tail. Reclaim and
				// zero-budget inspection never destroy an owner or return its allocation.
				if (!budget && !usage) {
					return result(OK);
				}
				if (!rd || !rd->native_immutable_is_render_thread() || !r->attachment || device_records[r->attachment->device].execution_thread != Thread::get_caller_id() ||
						!budget || !usage || !service_budget_active(*budget) || !budget->passes || !budget->receipts) {
					trace_release_busy(10, "metadata_budget_or_thread", i);
					return result(ERR_BUSY, 16);
				}
				if (r->control.state != ProductionControlState::EXECUTING || r->control.input.kind != ProductionControlKind::RELEASE || r->control.input.request_serial != r->serial || r->control.serial <= resource.metadata_consumed_control_serial) {
					return result(ERR_UNAUTHORIZED, 16);
				}
				if (r->revision == UINT64_MAX) {
					return result(ERR_PARAMETER_RANGE_ERROR, 16);
				}
				auto *storage = RendererRD::ParticlesStorage::get_singleton();
				const RID particles_rid = RID::from_uint64(resource.metadata_consumed_particles);
				auto *particles = storage ? storage->particles_owner.get_or_null(particles_rid) : nullptr;
				auto *owner = particles ? particles->external : nullptr;
				if (!owner || static_cast<void *>(owner) != resource.metadata_data || &owner->metadata_lease != resource.metadata_consumer ||
						owner->metadata_lease.registry != this || owner->metadata_lease.request != r || owner->metadata_lease.request_serial != r->serial ||
						owner->metadata_lease.resource_slot != i || owner->metadata_lease.data != resource.metadata_data ||
						owner->device != rd || owner->generation_registry != this || owner->generation_request.registry_instance != instance ||
						owner->generation_request.handle_serial != r->serial || owner->generation_root_serial != resource.metadata_root_serial ||
						owner->generation != resource.metadata_consumed_generation || !owner->generation_pin.is_empty() ||
						owner->state != RendererRD::ExternalOutputOwner::GenerationState::RELEASED || owner->generation_selection_unpublished ||
						owner->surface_cells || owner->view_cells || owner->read_cells || owner->generation_meshes || owner->generation_materials ||
						owner->preparation_rows || owner->preparation_capacity || owner->has_generation_selection_custody() ||
						owner->surface_capacity || owner->view_capacity || owner->read_capacity || owner->has_live_slots()) {
					return result(ERR_INVALID_DATA, 16);
				}
				// Pin the original arena across real dependency notifications and metadata
				// return. Never call particles_free or its destructor under Registry.
				++r->capture_inflight;
				++usage->passes;
				++usage->receipts;
				unlock_mutex_for_call();
				storage->particles_free(particles_rid);
				relock_mutex_after_call();
				--r->capture_inflight;
				if (storage->owns_particles(particles_rid) || !resource.metadata_returned || resource.metadata_data || resource.metadata_consumer) {
					trace_release_busy(11, "metadata_destruction_pending", i);
					return result(ERR_BUSY, 16);
				}
				trace_release_busy(12, "metadata_owner_returned_one", i);
				return result(ERR_BUSY, 16); // One real owner destruction per paid turn.
			}
		}
		for (uint32_t i = 0; i < r->native_count; ++i) {
#if defined(__GNUC__) || defined(__clang__)
			if (i + 4u < r->native_count) {
				__builtin_prefetch(&r->natives[i + 4u], 0, 1);
			}
#endif
			const ProductionNativeCell *owner = nullptr;
			const Error error = production_native_owner_locked(*r, i, owner, true);
			if (unlikely(error != OK)) {
				return result(error, 16);
			}
			if (r->natives[i].owner_index != i) {
				continue;
			}
			if (owner->member.source.issue == RDD::IssueFact::NotIssued) {
				if (owner->member.retained || owner->member.owner_released) {
					return result(ERR_INVALID_DATA, 16);
				}
				continue;
			}
			native_issued = true;
			if (owner->observation.state != NativeSourceObservation::State::Complete || !owner->member.retained) {
				trace_release_busy(13, "native_observation_incomplete", i);
				return result(ERR_BUSY, 16);
			}
			native_refs_pending |= !owner->member.owner_released;
		}
		if (native_issued && (!rd || !r->attachment || !device_records[r->attachment->device].live)) {
			return result(ERR_UNAVAILABLE, 16);
		}
		for (uint32_t i = 0, end = MIN(r->resource_count, r->capacity.return_cells); i < end; ++i) {
			if (r->returns[i].pending) {
				trace_release_busy(14, "return_cell_pending", i);
				return result(ERR_BUSY, 16);
			}
		}
		for (uint32_t i = 0; i < r->readback_count; ++i) {
			if (r->readbacks[i].source.issued && r->readbacks[i].source.returned != r->readbacks[i].source.issued) {
				trace_release_busy(15, "readback_unreturned", i);
				return result(ERR_BUSY, 16);
			}
		}
		const bool check_all_camera_sub = r->has_native_output_action;
		for (uint32_t i = 0; i < r->action_count; ++i) {
#if defined(__GNUC__) || defined(__clang__)
			if (i + 4u < r->action_count) {
				__builtin_prefetch(&r->actions[i + 4u], 0, 1);
				__builtin_prefetch(reinterpret_cast<const uint8_t *>(&r->actions[i + 4u]) + 128, 0, 1);
			}
#endif
			auto &action = r->actions[i];
			if (unlikely(first_action_tail_i == UINT32_MAX &&
						((r->material_qualification_action_count > 0 && action.material_qualification) ||
								(action.preinput_host_prepared && !action.preinput_host_returned) ||
								((check_all_camera_sub || action.output_state != ProductionActionCell::OutputState::UNBOUND) &&
										action.camera_ready_subscriber.registry && !action.camera_ready_subscriber.released) ||
								!action.preinput_camera_source.is_null() || !action.scene_cull_capture.is_null()))) {
				first_action_tail_i = i;
			}
			auto &content = action.scene_attempt.content;
			if (likely(!content.is_valid())) {
				continue;
			}
			if (reclaim) {
				return result(ERR_BUSY, 16);
			}
			if (!budget && !usage) {
				return result(OK);
			} // Readiness only, no owner call.
			if (!budget || !usage || !service_budget_active(*budget) || usage->passes >= MIN(budget->passes, 64u) || usage->receipts >= MIN(budget->receipts, 128u)) {
				return result(ERR_BUSY, 16);
			}
			++r->capture_inflight;
			++usage->passes;
			++usage->receipts;
			Ref<SceneReadContent> returning = content;
			unlock_mutex_for_call();
			const Error returned = returning->return_after_reads();
			relock_mutex_after_call();
			if (returned == OK) {
				content.unref();
			} // returning still pins destructor.
			unlock_mutex_for_call();
			returning.unref(); // Native owner destruction never runs under Registry.
			relock_mutex_after_call();
			--r->capture_inflight;
			return result(returned == OK ? ERR_BUSY : returned, 16); // One charged owner return per turn.
		}
	}
	if (unlikely(first_sd_i != UINT32_MAX)) {
		for (uint32_t i = first_sd_i; i < r->resource_count; ++i) {
			auto &slot = r->resources[i];
			if (slot.scene_depth_lease_count == 0) {
				continue;
			}
			if (reclaim) {
				if (rd && rd->native_immutable_is_render_thread() &&
						((!budget && !usage) ||
								(budget && usage && service_budget_active(*budget) &&
										usage->passes < MIN(budget->passes, 64u) &&
										usage->receipts < MIN(budget->receipts, 128u)))) {
					if (budget && usage) {
						++usage->passes;
						++usage->receipts;
					}
					const uint32_t count = MIN(slot.scene_depth_lease_count, MAX_SCENE_DEPTH_SET1_PAIRS);
					Ref<SceneReadContent> returning[MAX_SCENE_DEPTH_SET1_PAIRS];
					for (uint32_t d = 0; d < count; ++d) {
						returning[d] = slot.scene_depth_leases[d];
						slot.scene_depth_leases[d].unref();
						slot.scene_depth_normal_textures[d] = RID();
					}
					slot.scene_depth_lease_count = 0;
					++r->capture_inflight;
					unlock_mutex_for_call();
					for (uint32_t d = 0; d < count; ++d) {
						if (returning[d].is_valid()) {
							(void)returning[d]->return_after_reads();
							returning[d].unref();
						}
					}
					relock_mutex_after_call();
					--r->capture_inflight;
					continue;
				}
				return result(ERR_BUSY, 16);
			}
			if (!budget && !usage) {
				return result(OK);
			}
			if (!rd || !rd->native_immutable_is_render_thread() || !budget || !usage || !service_budget_active(*budget) ||
					usage->passes >= MIN(budget->passes, 64u) || usage->receipts >= MIN(budget->receipts, 128u)) {
				return result(ERR_BUSY, 16);
			}
			const uint32_t count = MIN(slot.scene_depth_lease_count, MAX_SCENE_DEPTH_SET1_PAIRS);
			Ref<SceneReadContent> returning[MAX_SCENE_DEPTH_SET1_PAIRS];
			for (uint32_t d = 0; d < count; ++d) {
				returning[d] = slot.scene_depth_leases[d];
				slot.scene_depth_leases[d].unref();
				slot.scene_depth_normal_textures[d] = RID();
			}
			slot.scene_depth_lease_count = 0;
			++r->capture_inflight;
			++usage->passes;
			++usage->receipts;
			unlock_mutex_for_call();
			Error lease_err = OK;
			for (uint32_t d = 0; d < count; ++d) {
				if (returning[d].is_valid()) {
					const Error ret = returning[d]->return_after_reads();
					if (lease_err == OK && ret != OK) {
						lease_err = ret;
					}
					returning[d].unref();
				}
			}
			relock_mutex_after_call();
			--r->capture_inflight;
			if (r->revision < UINT64_MAX) {
				++r->revision;
			}
			if (lease_err != OK) {
				return result(lease_err, 16);
			}
		}
	}
	// The predecessor pin outlives all actual consumer graphs/native observations.
	// Return it only in the original charged RT RELEASE, never metadata reclaim.
	if (unlikely(first_pred_i != UINT32_MAX)) {
		for (uint32_t i = first_pred_i; i < r->resource_count; ++i) {
			auto &view = r->resources[i].output_predecessor_view;
			if (view.is_empty()) {
				continue;
			}
			if (reclaim) {
				return result(ERR_BUSY, 16);
			}
			if (!budget && !usage) {
				return result(OK);
			} // Pure readiness, no source return.
			if (!rd || !rd->native_immutable_is_render_thread() || !budget || !usage || !service_budget_active(*budget) ||
					usage->passes >= MIN(budget->passes, 64u) || usage->receipts >= MIN(budget->receipts, 128u) ||
					!rd->_thread_safe_.try_lock()) {
				return result(ERR_BUSY, 16);
			}
			++usage->passes;
			++usage->receipts;
			Ref<RefCounted> released_camera;
			const Error returned = production_output_view_return_locked(view, released_camera);
			rd->_thread_safe_.unlock();
			if (released_camera.is_valid()) {
				++r->capture_inflight;
				unlock_mutex_for_call();
				released_camera.unref();
				relock_mutex_after_call();
				--r->capture_inflight;
			}
			return result(returned == OK ? ERR_BUSY : returned, 16); // Exactly one original source return.
		}
	}
	// Camera source is the original existing sample, retained in the paid action.
	// Its final buffer/source destruction belongs to the original RT service.
	if (unlikely(first_action_tail_i != UINT32_MAX)) {
		for (uint32_t i = first_action_tail_i; i < r->action_count; ++i) {
			auto &action = r->actions[i];
			if (r->material_qualification_action_count > 0 && action.material_qualification) {
				if (reclaim) {
					return result(ERR_BUSY, 16);
				}
				if (!budget && !usage) {
					return result(OK);
				}
				if (production_material_qualification_has_rt_custody(*action.material_qualification)) {
					return result(ERR_BUSY, 16);
				}
				production_material_qualification_destroy_empty(action.material_qualification);
				CRASH_COND(!r->material_qualification_action_count);
				--r->material_qualification_action_count;
			}
			if (action.preinput_host_prepared && !action.preinput_host_returned && !reclaim && budget && usage && service_budget_active(*budget) && rd && rd->native_immutable_is_render_thread()) {
				// Copied Host values have no external owner/destructor or extra return
				// credit. They expire with this original request's RT release path.
				action.output_scene = {};
				action.output_scene_prepared = false;
				action.preinput_host_transform = {};
				action.preinput_host_returned = true;
			}
			if (action.camera_ready_subscriber.registry && !action.camera_ready_subscriber.released) {
				if (reclaim) {
					return result(ERR_BUSY, 16);
				}
				if (!budget && !usage) {
					return result(OK); // Readiness only, no renderer mutation.
				}
				if (!rd || !rd->native_immutable_is_render_thread() || !RSG::viewport || !budget || !usage || !service_budget_active(*budget) || usage->passes >= MIN(budget->passes, 64u) || usage->receipts >= MIN(budget->receipts, 128u)) {
					return result(ERR_BUSY, 16);
				}
				auto *returning = &action.camera_ready_subscriber;
				if (returning->is_camera_source_detaching()) {
					return result(ERR_BUSY, 16); // Original renderer close chain still owns this facet.
				}
				const RID viewport = action.camera_ready_viewport;
				++r->capture_inflight;
				++usage->passes;
				++usage->receipts;
				unlock_mutex_for_call();
				// The viewport may already have closed or freed the subscription.
				// This RT turn also stops a still queued delivery without a next draw.
				RSG::viewport->viewport_unsubscribe_camera_source(viewport, returning);
				if (!returning->subscribed) {
					returning->camera_source_closed(); // Never installed: no renderer links exist.
				}
				relock_mutex_after_call();
				if (!returning->closed) {
					// A viewport-wide detach may still own this facet in its close chain.
					// A false unsubscribe cannot authorize reclaim ahead of its callback.
					--r->capture_inflight;
					return result(ERR_BUSY, 16);
				}
				// Renderer has removed every intrusive/pending link before closed.
				// The original arena pin prevents reentrant reclaim until this point.
				returning->subscribed = false;
				returning->released = true;
				action.camera_ready_viewport = RID();
				--r->capture_inflight;
				if (usage->passes >= MIN(budget->passes, 64u) || usage->receipts >= MIN(budget->receipts, 128u) || !before_service_deadline(*budget)) {
					return result(ERR_BUSY, 16);
				}
			}
			if (action.preinput_camera_source.is_null() && action.scene_cull_capture.is_null()) {
				continue;
			}
			if (reclaim) {
				return result(ERR_BUSY, 16);
			}
			if (!budget && !usage) {
				return result(OK); // Readiness only, never release source custody.
			}
			if (!rd || !rd->native_immutable_is_render_thread() || !budget || !usage || !service_budget_active(*budget) || usage->passes >= MIN(budget->passes, 64u) || usage->receipts >= MIN(budget->receipts, 128u)) {
				return result(ERR_BUSY, 16);
			}
			++r->capture_inflight;
			++usage->passes;
			++usage->receipts;
			Ref<RendererViewport::Viewport::CameraCapture> returning = action.preinput_camera_source;
			Ref<RendererViewport::Viewport::CameraCapture> returning_cull = action.scene_cull_capture;
			action.preinput_camera_source.unref(); // returning pins final destruction.
			action.scene_cull_capture.unref();
			action.scene_cull_attempted = false;
			action.scene_cull_attempted_camera = {};
			action.preinput_camera_returned = true;
			unlock_mutex_for_call();
			returning.unref();
			returning_cull.unref();
			relock_mutex_after_call();
			--r->capture_inflight;
			if (usage->passes >= MIN(budget->passes, 64u) || usage->receipts >= MIN(budget->receipts, 128u) || !before_service_deadline(*budget)) {
				return result(ERR_BUSY, 16);
			}
		}
	}
	// Native observer references may only be dropped in the original owner's
	// final-release phase. RT readiness neither releases them nor signs R01 ACK.
	if (!reclaim && native_issued) {
		return result(OK);
	}
	if ((has_pins || native_refs_pending) && (!rd || !rd->_thread_safe_.try_lock())) {
		return result(ERR_BUSY, 16);
	}
	const bool locked = has_pins || native_refs_pending;
	Error e = OK;
	if (native_refs_pending) {
		if (!rd->driver || !budget || !service_budget_active(*budget) || r->revision > UINT64_MAX - 2) {
			rd->_thread_safe_.unlock();
			return result(r->revision > UINT64_MAX - 2 ? ERR_PARAMETER_RANGE_ERROR : ERR_BUSY, 16);
		}
		ProductionServiceUsage used = { 1, 0, 0 };
		r->release_started = true;
		const uint32_t receipts = MIN(budget->receipts, 128u);
		const bool use_owner_index = r->native_owner_count > 0 && !r->native_owners_overflowed;
		auto release_owner_cell = [&](uint32_t index) -> bool {
			auto &cell = r->natives[index];
			if (!before_service_deadline(*budget)) {
				return false;
			}
			++used.receipts; // Exactly one original driver reference-return attempt.
			auto returned_member = cell.member;
			const uint64_t request_serial = r->serial;
			++r->capture_inflight;
			unlock_mutex_for_call();
			const Error returned = release_native_source(*rd->driver, returned_member);
			relock_mutex_after_call();
			CRASH_COND(r->serial != request_serial || !r->capture_inflight || cell.request != r);
			cell.member = returned_member;
			--r->capture_inflight;
			if (cell.release_error != returned || returned == OK) {
				if (r->release_ready.revision == r->revision) {
					++r->release_ready.revision;
				}
				++r->revision;
			}
			cell.release_error = returned;
			if (e == OK && returned != OK) {
				e = returned;
			}
			return true;
		};
		if (use_owner_index) {
			uint32_t owner_start = 0;
			const uint32_t cursor = r->release_cursor % r->native_count;
			while (owner_start < r->native_owner_count && r->native_owner_indices[owner_start] < cursor) {
				++owner_start;
			}
			if (owner_start == r->native_owner_count) {
				owner_start = 0;
			}
			const uint32_t visits = MIN(MIN(budget->passes, r->native_owner_count), 64u);
			uint32_t owner_steps = 0;
			while (owner_steps < r->native_owner_count && used.passes < visits && used.receipts < receipts && before_service_deadline(*budget)) {
				if (r->revision > UINT64_MAX - 2) {
					e = ERR_PARAMETER_RANGE_ERROR;
					break;
				}
				const uint32_t index = r->native_owner_indices[(owner_start + owner_steps) % r->native_owner_count];
				++owner_steps;
				if (index >= r->native_count) {
					continue;
				}
				r->release_cursor = (index + 1) % r->native_count;
				auto &cell = r->natives[index];
				if (cell.owner_index != index || !cell.member.retained || cell.member.owner_released) {
					continue;
				}
				++used.passes;
				if (!release_owner_cell(index)) {
					break;
				}
			}
		} else if (r->native_owners_overflowed) {
			const uint32_t visits = MIN(budget->passes, 64u);
			uint32_t scanned = 0;
			while (scanned < r->native_count && used.passes < visits && used.receipts < receipts && before_service_deadline(*budget)) {
				if (r->revision > UINT64_MAX - 2) {
					e = ERR_PARAMETER_RANGE_ERROR;
					break;
				}
				const uint32_t index = r->release_cursor % r->native_count;
				r->release_cursor = (index + 1) % r->native_count;
				++scanned;
				auto &cell = r->natives[index];
				if (cell.owner_index != index || !cell.member.retained || cell.member.owner_released) {
					continue;
				}
				++used.passes;
				if (!release_owner_cell(index)) {
					break;
				}
			}
		} else {
			const uint32_t visits = MIN(MIN(budget->passes, r->native_count), 64u);
			while (used.passes < visits && used.receipts < receipts && before_service_deadline(*budget)) {
				if (r->revision > UINT64_MAX - 2) {
					e = ERR_PARAMETER_RANGE_ERROR;
					break;
				}
				const uint32_t index = r->release_cursor % r->native_count;
				r->release_cursor = (index + 1) % r->native_count;
				++used.passes;
				auto &cell = r->natives[index];
				if (cell.owner_index != index || !cell.member.retained || cell.member.owner_released) {
					continue;
				}
				if (!release_owner_cell(index)) {
					break;
				}
			}
		}
		if (usage) {
			*usage = used;
		}
		if (use_owner_index) {
			for (uint32_t k = 0; k < r->native_owner_count; ++k) {
				const uint32_t i = r->native_owner_indices[k];
				if (i < r->native_count) {
					const auto &cell = r->natives[i];
					if (cell.owner_index == i && cell.member.retained && !cell.member.owner_released && e == OK) {
						e = ERR_BUSY;
					}
				}
			}
		} else {
			for (uint32_t i = 0; i < r->native_count; ++i) {
				const auto &cell = r->natives[i];
				if (cell.owner_index == i && cell.member.retained && !cell.member.owner_released && e == OK) {
					e = ERR_BUSY;
				}
			}
		}
		if (e != OK) {
			rd->_thread_safe_.unlock();
			return result(e, 16);
		}
	}
	if (preserve_arena) {
		if (locked) {
			rd->_thread_safe_.unlock();
		}
		return result(OK); // Owner-step facts returned; arena is not yet reclaimed.
	}
	e = production_unpin_resources_locked(*r);
	if (locked) {
		rd->_thread_safe_.unlock();
	}
	if (e != OK) {
		return result(e, 16);
	}
	// RT metadata cleanup returns before its owner may reset the arena slot.
	if (!reclaim) {
		return result(OK);
	}
	static_assert(std::is_trivially_copyable_v<ProductionNativeCell>);
	static_assert(std::is_trivially_destructible_v<ProductionNativeCell>);
	if (r->material_qualifications && r->material_qualification_constructed_count > 0) {
		for (uint32_t i = 0; i < r->action_count; ++i) {
			if (r->actions[i].material_qualification_constructed) {
				r->material_qualifications[i].~MaterialQualificationState();
				r->actions[i].material_qualification_constructed = false;
				CRASH_COND(!r->material_qualification_constructed_count);
				--r->material_qualification_constructed_count;
				CRASH_COND(!r->attachment->material_qualifications_live);
				--r->attachment->material_qualifications_live;
			}
		}
	}
	auto reset_prefix = [](auto *cells, uint32_t used_count, uint32_t capacity_count) {
		using T = std::remove_pointer_t<decltype(cells)>;
		const uint32_t end = MIN(used_count, capacity_count);
		for (uint32_t i = 0; i < end; ++i) {
#if defined(__GNUC__) || defined(__clang__)
			if (i + 4u < end) {
				__builtin_prefetch(&cells[i + 4u], 1, 1);
			}
#endif
			cells[i].~T();
			new (&cells[i]) T();
		}
		for (uint32_t i = end; i < capacity_count; ++i) {
			cells[i].request = nullptr;
		}
	};
	auto reset = [](auto *cells, uint32_t count) {
		using T = std::remove_pointer_t<decltype(cells)>;
		for (uint32_t i = 0; i < count; ++i) {
			cells[i].~T();
			new (&cells[i]) T();
		}
	};
	// Use sticky cold-feature flags so steady-state compute/upload/copy/readback
	// requests skip reading ~10 MB of untouched cold tails on actions, resources, and uses.
	const bool clean_cold_actions = !r->has_native_output_action && !r->ever_had_scene_action &&
			!r->ever_had_material_qualification && !r->native_batch_enabled && !r->native_prepared_executor;
	const bool clean_cold_resources = !r->has_output_alias_or_metadata && !r->ever_had_output_predecessor &&
			!r->ever_had_transfer && !r->has_created_non_set_resource && !r->has_native_output_action;
	const bool clean_cold_uses = !r->has_native_output_action && !r->has_output_alias_or_metadata &&
			r->disposal_use_high_water == 0 && r->output_owner_head == UINT32_MAX &&
			r->disposal_group_head == UINT32_MAX && r->output_consumer_count == 0;
	{
		const uint32_t act_end = MIN(r->action_count, r->capacity.suboperations);
		ProductionActionCell *const act_cells = r->actions;
		for (uint32_t i = 0; i < act_end; ++i) {
#if defined(__GNUC__) || defined(__clang__)
			if (i + 4u < act_end) {
				__builtin_prefetch(&act_cells[i + 4u], 1, 1);
				__builtin_prefetch(reinterpret_cast<const uint8_t *>(&act_cells[i + 4u]) + 128, 1, 1);
			}
#endif
			act_cells[i].reset_fast(clean_cold_actions);
		}
		for (uint32_t i = act_end; i < r->capacity.suboperations; ++i) {
			act_cells[i].request = nullptr;
		}
	}
	{
		const uint32_t res_end = MIN(r->resource_count, r->capacity.resources);
		ProductionResourceSlot *const res_cells = r->resources;
		for (uint32_t i = 0; i < res_end; ++i) {
#if defined(__GNUC__) || defined(__clang__)
			if (i + 4u < res_end) {
				__builtin_prefetch(&res_cells[i + 4u], 1, 1);
				__builtin_prefetch(reinterpret_cast<const uint8_t *>(&res_cells[i + 4u]) + 128, 1, 1);
				__builtin_prefetch(reinterpret_cast<const uint8_t *>(&res_cells[i + 4u]) + 256, 1, 1);
			}
#endif
			res_cells[i].reset_fast(clean_cold_resources);
		}
		for (uint32_t i = res_end; i < r->capacity.resources; ++i) {
			res_cells[i].request = nullptr;
		}
	}
	{
		const uint32_t uses_end = MIN(r->uses_touched_end(), r->capacity.resource_uses);
		const uint32_t decl_end = MIN(r->use_count, uses_end);
		ProductionUseCell *const use_cells = r->uses;
		for (uint32_t i = 0; i < decl_end; ++i) {
#if defined(__GNUC__) || defined(__clang__)
			if (i + 8u < decl_end) {
				__builtin_prefetch(&use_cells[i + 8u], 1, 1);
			}
#endif
			use_cells[i].reset_fast(clean_cold_uses, true, false);
		}
		for (uint32_t i = decl_end; i < uses_end; ++i) {
#if defined(__GNUC__) || defined(__clang__)
			if (i + 8u < uses_end) {
				__builtin_prefetch(&use_cells[i + 8u], 1, 1);
			}
#endif
			use_cells[i].reset_fast(clean_cold_uses, false, true);
		}
		for (uint32_t i = uses_end; i < r->capacity.resource_uses; ++i) {
			use_cells[i].request = nullptr;
		}
	}
	reset_prefix(r->readbacks, r->readback_count, r->capacity.readbacks);
	if (r->lazy_top_cells) {
		static_assert(std::is_trivially_destructible_v<ProductionGraphCell>);
		static_assert(std::is_trivially_destructible_v<ProductionCaptureCell>);
		const uint32_t touched_graphs = MIN(MAX(r->graph_count, r->graphs_touched_hwm), r->capacity.graph_memberships);
		if (touched_graphs) {
			const uint32_t g_base = (r->attachment && r->attachment->graphs) ? uint32_t(r->graphs - r->attachment->graphs) : UINT32_MAX;
			const uint32_t low_end = (g_base < (r->attachment ? r->attachment->graphs_hwm : 0u))
					? MIN(touched_graphs, r->attachment->graphs_hwm - g_base)
					: 0u;
			for (uint32_t i = 0; i < low_end; ++i) {
#if defined(__GNUC__) || defined(__clang__)
				if (i + 4u < low_end) {
					__builtin_prefetch(&r->graphs[i + 4u], 1, 1);
				}
#endif
				r->graphs[i].reset_fast();
			}
			if (low_end < touched_graphs) {
				for (uint32_t i = low_end; i < touched_graphs; ++i) {
					r->graphs[i] = ProductionGraphCell{};
				}
			}
		}
	} else {
		reset_prefix(r->graphs, r->graph_count, r->capacity.graph_memberships);
	}
	if (r->natives_owned) {
		free_production_arena(r->natives, r->natives_owned_mmap_bytes);
		r->natives = nullptr;
		r->natives_owned = false;
		r->natives_owned_mmap_bytes = 0;
	} else if (r->native_count) {
		for (uint32_t i = 0; i < r->native_count; ++i) {
			r->natives[i] = ProductionNativeCell{};
		}
	}
	{
		const uint32_t ret_end = MIN(r->resource_count, r->capacity.return_cells);
		ProductionReturnCell *const ret_cells = r->returns;
		for (uint32_t i = 0; i < ret_end; ++i) {
			ret_cells[i].reset_fast();
		}
		for (uint32_t i = ret_end; i < r->capacity.return_cells; ++i) {
			ret_cells[i].request = nullptr;
		}
	}
	if (!r->lazy_top_cells) {
		reset(r->commands, r->command_count);
		reset(r->frames, r->frame_count);
	}
	auto *attachment = r->attachment;
	auto rewind_free_cursor = [](const auto *base, const auto *slice, uint32_t count, uint32_t &cursor) {
		if (count && slice && base) {
			const uint32_t start = uint32_t(slice - base);
			if (start < cursor) {
				cursor = start;
			}
		}
	};
	rewind_free_cursor(attachment->actions, r->actions, r->capacity.suboperations, attachment->actions_free_cursor);
	rewind_free_cursor(attachment->resources, r->resources, r->capacity.resources, attachment->resources_free_cursor);
	rewind_free_cursor(attachment->uses, r->uses, r->capacity.resource_uses, attachment->uses_free_cursor);
	rewind_free_cursor(attachment->readbacks, r->readbacks, r->capacity.readbacks, attachment->readbacks_free_cursor);
	rewind_free_cursor(attachment->graphs, r->graphs, r->capacity.graph_memberships, attachment->graphs_free_cursor);
	rewind_free_cursor(attachment->returns, r->returns, r->capacity.return_cells, attachment->returns_free_cursor);
	rewind_free_cursor(attachment->commands, r->commands, r->command_count, attachment->commands_free_cursor);
	rewind_free_cursor(attachment->frames, r->frames, r->frame_count, attachment->frames_free_cursor);
	if (ProductionSerialIndex *idx = production_serial_index_find(*this)) {
		idx->request_loc_by_serial.erase(r->serial);
	}
	if (attachment->requests) {
		attachment->untrack_active_request(uint32_t(r - attachment->requests));
	}
	CRASH_COND(!attachment->children);
	--attachment->children;
	r->~ProductionRequest();
	new (r) ProductionRequest();
	if (attachment->children == 0) {
		CRASH_COND(!attachment->active_request_slots.is_empty());
		attachment->next_request_slot_hint = 0;
		attachment->actions_free_cursor = 0;
		attachment->resources_free_cursor = 0;
		attachment->uses_free_cursor = 0;
		attachment->readbacks_free_cursor = 0;
		attachment->graphs_free_cursor = 0;
		attachment->returns_free_cursor = 0;
		attachment->commands_free_cursor = 0;
		attachment->frames_free_cursor = 0;
		attachment->idle_reclaim_frames = 0;
		if (attachment->closing) {
			attachment->reclaim_pod_pages();
		}
	}
	return result(OK);
}
void ProductionAttachment::reclaim_pod_pages() {
	if (children != 0) {
		return;
	}
	uint64_t advised = 0;
	auto reclaim_dual_cells = [&advised](auto *cells, uint32_t &hwm, uint32_t &top_lwm, uint64_t cap) {
		using T = std::remove_pointer_t<decltype(cells)>;
		const uint32_t total = uint32_t(cap);
		const uint32_t low_end = MIN(hwm, total);
		const uint32_t high_begin = top_lwm < total ? top_lwm : total;
		if (!cells || (low_end == 0 && high_begin >= total)) {
			hwm = 0;
			top_lwm = UINT32_MAX;
			return;
		}
		if (low_end >= high_begin) {
			if constexpr (!std::is_trivially_destructible_v<T>) {
				for (uint32_t i = 0; i < total; ++i) {
					cells[i].~T();
				}
			}
			advised += reclaim_arena_pod_pages(cells, size_t(total) * sizeof(T));
		} else {
			if (low_end > 0) {
				if constexpr (!std::is_trivially_destructible_v<T>) {
					for (uint32_t i = 0; i < low_end; ++i) {
						cells[i].~T();
					}
				}
				advised += reclaim_arena_pod_pages(cells, size_t(low_end) * sizeof(T));
			}
			if (high_begin < total) {
				if constexpr (!std::is_trivially_destructible_v<T>) {
					for (uint32_t i = high_begin; i < total; ++i) {
						cells[i].~T();
					}
				}
				advised += reclaim_arena_pod_pages(cells + high_begin, size_t(total - high_begin) * sizeof(T));
			}
		}
		hwm = 0;
		top_lwm = UINT32_MAX;
	};
	reclaim_dual_cells(actions, actions_hwm, actions_top_lwm, quote.capacity.suboperations);
	reclaim_dual_cells(resources, resources_hwm, resources_top_lwm, quote.capacity.resources);
	reclaim_dual_cells(uses, uses_hwm, uses_top_lwm, quote.capacity.resource_uses);
	reclaim_dual_cells(readbacks, readbacks_hwm, readbacks_top_lwm, quote.capacity.readbacks);
	reclaim_dual_cells(graphs, graphs_hwm, graphs_top_lwm, quote.capacity.graph_memberships);
	reclaim_dual_cells(returns, returns_hwm, returns_top_lwm, quote.capacity.return_cells);
	reclaim_dual_cells(commands, commands_hwm, commands_top_lwm, quote.graph_slots);
	reclaim_dual_cells(frames, frames_hwm, frames_top_lwm, quote.graph_frames);
	actions_free_cursor = 0;
	resources_free_cursor = 0;
	uses_free_cursor = 0;
	readbacks_free_cursor = 0;
	graphs_free_cursor = 0;
	returns_free_cursor = 0;
	commands_free_cursor = 0;
	frames_free_cursor = 0;
	if (payload && quote.capacity.retained_payload_bytes > scene_prefix_bytes) {
		const uint64_t total = quote.capacity.retained_payload_bytes;
		const uint64_t low_end = MIN(payload_reclaim_hwm, total);
		const uint64_t high_begin = payload_reclaim_top_lwm < total ? MAX(scene_prefix_bytes, payload_reclaim_top_lwm) : total;
		if (low_end >= high_begin) {
			advised += reclaim_arena_pod_pages(payload + scene_prefix_bytes, size_t(total - scene_prefix_bytes));
		} else {
			if (low_end > scene_prefix_bytes) {
				advised += reclaim_arena_pod_pages(payload + scene_prefix_bytes, size_t(low_end - scene_prefix_bytes));
			}
			if (high_begin < total) {
				advised += reclaim_arena_pod_pages(payload + high_begin, size_t(total - high_begin));
			}
		}
	}
	if (readback_bytes) {
		const uint64_t total = quote.capacity.readback_bytes;
		const uint64_t low_end = MIN(readback_reclaim_hwm, total);
		const uint64_t high_begin = readback_reclaim_top_lwm < total ? readback_reclaim_top_lwm : total;
		if (low_end >= high_begin && total > 0) {
			advised += reclaim_arena_pod_pages(readback_bytes, size_t(total));
		} else {
			if (low_end > 0) {
				advised += reclaim_arena_pod_pages(readback_bytes, size_t(low_end));
			}
			if (high_begin < total) {
				advised += reclaim_arena_pod_pages(readback_bytes + high_begin, size_t(total - high_begin));
			}
		}
	}
	if (natives) {
		const uint64_t total = uint64_t(quote.capacity.native_memberships);
		const uint64_t low_end = MIN(natives_reclaim_hwm, total);
		const uint64_t high_begin = natives_reclaim_top_lwm < total ? natives_reclaim_top_lwm : total;
		if (low_end >= high_begin && total > 0) {
			advised += reclaim_arena_pod_pages(natives, size_t(total) * sizeof(ProductionNativeCell));
		} else {
			if (low_end > 0) {
				advised += reclaim_arena_pod_pages(natives, size_t(low_end) * sizeof(ProductionNativeCell));
			}
			if (high_begin < total) {
				advised += reclaim_arena_pod_pages(natives + high_begin, size_t(total - high_begin) * sizeof(ProductionNativeCell));
			}
		}
	}
	if (material_qualifications && material_qualifications_live == 0) {
		const uint32_t total = quote.capacity.suboperations;
		const uint32_t low_end = MIN(mq_reclaim_hwm, total);
		const uint32_t high_begin = mq_reclaim_top_lwm < total ? mq_reclaim_top_lwm : total;
		if (low_end >= high_begin && total > 0) {
			advised += reclaim_arena_pod_pages(material_qualifications, size_t(total) * sizeof(MaterialQualificationState));
		} else {
			if (low_end > 0) {
				advised += reclaim_arena_pod_pages(material_qualifications, size_t(low_end) * sizeof(MaterialQualificationState));
			}
			if (high_begin < total) {
				advised += reclaim_arena_pod_pages(material_qualifications + high_begin, size_t(total - high_begin) * sizeof(MaterialQualificationState));
			}
		}
		mq_reclaim_hwm = 0;
		mq_reclaim_top_lwm = UINT32_MAX;
	}
	if (graphs && graphs_reclaim_top_lwm < uint64_t(quote.capacity.graph_memberships)) {
		const uint64_t total = uint64_t(quote.capacity.graph_memberships);
		advised += reclaim_arena_pod_pages(graphs + graphs_reclaim_top_lwm, size_t(total - graphs_reclaim_top_lwm) * sizeof(ProductionGraphCell));
	}
	arena_reclaimed_bytes_total += advised;
	payload_reclaim_hwm = 0;
	payload_reclaim_top_lwm = UINT64_MAX;
	readback_reclaim_hwm = 0;
	natives_reclaim_hwm = 0;
	readback_reclaim_top_lwm = UINT64_MAX;
	natives_reclaim_top_lwm = UINT64_MAX;
	graphs_reclaim_top_lwm = UINT64_MAX;
	idle_reclaim_frames = 0;
	tail_reclaim.reset();
}
void ProductionAttachment::reclaim_unused_tail_pod_pages() {
	if (!requests) {
		tail_reclaim.reset();
		return;
	}
	const uint32_t act_total = quote.capacity.suboperations;
	const uint32_t act_low_end = MIN(actions_hwm, act_total);
	const uint32_t act_high_begin = actions_top_lwm < act_total ? actions_top_lwm : act_total;
	uint32_t actions_low_used = tail_reclaim.actions_peak;
	uint32_t actions_high_used = tail_reclaim.actions_top_valley;

	const uint32_t res_total = quote.capacity.resources;
	const uint32_t res_low_end = MIN(resources_hwm, res_total);
	const uint32_t res_high_begin = resources_top_lwm < res_total ? resources_top_lwm : res_total;
	uint32_t resources_low_used = tail_reclaim.resources_peak;
	uint32_t resources_high_used = tail_reclaim.resources_top_valley;

	const uint32_t use_total = quote.capacity.resource_uses;
	const uint32_t use_low_end = MIN(uses_hwm, use_total);
	const uint32_t use_high_begin = uses_top_lwm < use_total ? uses_top_lwm : use_total;
	uint32_t uses_low_used = tail_reclaim.uses_peak;
	uint32_t uses_high_used = tail_reclaim.uses_top_valley;

	const uint32_t rb_cell_total = quote.capacity.readbacks;
	const uint32_t rb_cell_low_end = MIN(readbacks_hwm, rb_cell_total);
	const uint32_t rb_cell_high_begin = readbacks_top_lwm < rb_cell_total ? readbacks_top_lwm : rb_cell_total;
	uint32_t readbacks_low_used = tail_reclaim.readbacks_peak;
	uint32_t readbacks_high_used = tail_reclaim.readbacks_top_valley;

	const uint32_t grp_total = quote.capacity.graph_memberships;
	const uint32_t grp_low_end = MIN(graphs_hwm, grp_total);
	const uint32_t grp_high_begin = graphs_top_lwm < grp_total ? graphs_top_lwm : grp_total;
	uint32_t graphs_low_used = tail_reclaim.graphs_peak;
	uint32_t graphs_high_used = tail_reclaim.graphs_top_valley;

	const uint32_t ret_total = quote.capacity.return_cells;
	const uint32_t ret_low_end = MIN(returns_hwm, ret_total);
	const uint32_t ret_high_begin = returns_top_lwm < ret_total ? returns_top_lwm : ret_total;
	uint32_t returns_low_used = tail_reclaim.returns_peak;
	uint32_t returns_high_used = tail_reclaim.returns_top_valley;

	const uint32_t cmd_total = uint32_t(quote.graph_slots);
	const uint32_t cmd_low_end = MIN(commands_hwm, cmd_total);
	const uint32_t cmd_high_begin = commands_top_lwm < cmd_total ? commands_top_lwm : cmd_total;
	uint32_t commands_low_used = tail_reclaim.commands_peak;
	uint32_t commands_high_used = tail_reclaim.commands_top_valley;

	const uint32_t frm_total = uint32_t(quote.graph_frames);
	const uint32_t frm_low_end = MIN(frames_hwm, frm_total);
	const uint32_t frm_high_begin = frames_top_lwm < frm_total ? frames_top_lwm : frm_total;
	uint32_t frames_low_used = tail_reclaim.frames_peak;
	uint32_t frames_high_used = tail_reclaim.frames_top_valley;

	const uint32_t mq_low_end = MIN(mq_reclaim_hwm, act_total);
	const uint32_t mq_high_begin = mq_reclaim_top_lwm < act_total ? mq_reclaim_top_lwm : act_total;
	uint32_t mq_low_used = tail_reclaim.mq_peak;
	uint32_t mq_high_used = tail_reclaim.mq_top_valley;

	const uint64_t pay_total = quote.capacity.retained_payload_bytes;
	const uint64_t pay_low_end = MIN(payload_reclaim_hwm, pay_total);
	const uint64_t pay_high_begin = payload_reclaim_top_lwm < pay_total ? MAX(scene_prefix_bytes, payload_reclaim_top_lwm) : pay_total;
	uint64_t pay_low_used = MAX(scene_prefix_bytes, tail_reclaim.payload_peak);
	uint64_t pay_high_used = tail_reclaim.payload_top_valley;

	const uint64_t rb_total = quote.capacity.readback_bytes;
	const uint64_t rb_low_end = MIN(readback_reclaim_hwm, rb_total);
	const uint64_t rb_high_begin = readback_reclaim_top_lwm < rb_total ? readback_reclaim_top_lwm : rb_total;
	uint64_t rb_low_used = tail_reclaim.readback_low_peak;
	uint64_t rb_high_used = tail_reclaim.readback_top_valley;
	const uint64_t nat_total = uint64_t(quote.capacity.native_memberships);
	const uint64_t nat_low_end = MIN(natives_reclaim_hwm, nat_total);
	const uint64_t nat_high_begin = natives_reclaim_top_lwm < nat_total ? natives_reclaim_top_lwm : nat_total;
	uint64_t nat_low_used = tail_reclaim.natives_low_peak;
	uint64_t nat_high_used = tail_reclaim.natives_top_valley;

	auto fold_dual_u32 = [](uint32_t s, uint32_t e, uint32_t low_end, uint32_t high_begin, uint32_t &low_used, uint32_t &high_used) {
		if (s < low_end) {
			low_used = MAX(low_used, MIN(e, low_end));
		}
		if (e > high_begin) {
			high_used = MIN(high_used, MAX(s, high_begin));
		}
	};

	// Fold every currently live request's exact slice bounds so no live cell or byte can ever be touched.
	for (uint32_t i : active_request_slots) {
		const auto &q = requests[i];
		if (!q.serial) {
			continue;
		}
		if (actions && q.actions && q.capacity.suboperations) {
			const uint32_t s = uint32_t(q.actions - actions);
			const uint32_t e = s + q.capacity.suboperations;
			fold_dual_u32(s, e, act_low_end, act_high_begin, actions_low_used, actions_high_used);
			if (q.material_qualification_constructed_count > 0) {
				fold_dual_u32(s, e, mq_low_end, mq_high_begin, mq_low_used, mq_high_used);
			}
		}
		if (resources && q.resources && q.capacity.resources) {
			const uint32_t s = uint32_t(q.resources - resources);
			fold_dual_u32(s, s + q.capacity.resources, res_low_end, res_high_begin, resources_low_used, resources_high_used);
		}
		if (uses && q.uses && q.capacity.resource_uses) {
			const uint32_t s = uint32_t(q.uses - uses);
			fold_dual_u32(s, s + q.capacity.resource_uses, use_low_end, use_high_begin, uses_low_used, uses_high_used);
		}
		if (readbacks && q.readbacks && q.capacity.readbacks) {
			const uint32_t s = uint32_t(q.readbacks - readbacks);
			fold_dual_u32(s, s + q.capacity.readbacks, rb_cell_low_end, rb_cell_high_begin, readbacks_low_used, readbacks_high_used);
		}
		if (graphs && q.graphs && q.capacity.graph_memberships) {
			const uint32_t s = uint32_t(q.graphs - graphs);
			fold_dual_u32(s, s + q.capacity.graph_memberships, grp_low_end, grp_high_begin, graphs_low_used, graphs_high_used);
		}
		if (returns && q.returns && q.capacity.return_cells) {
			const uint32_t s = uint32_t(q.returns - returns);
			fold_dual_u32(s, s + q.capacity.return_cells, ret_low_end, ret_high_begin, returns_low_used, returns_high_used);
		}
		if (commands && q.commands && q.command_count) {
			const uint32_t s = uint32_t(q.commands - commands);
			fold_dual_u32(s, s + q.command_count, cmd_low_end, cmd_high_begin, commands_low_used, commands_high_used);
		}
		if (frames && q.frames && q.frame_count) {
			const uint32_t s = uint32_t(q.frames - frames);
			fold_dual_u32(s, s + q.frame_count, frm_low_end, frm_high_begin, frames_low_used, frames_high_used);
		}
		if (q.capacity.retained_payload_bytes) {
			const uint64_t s = q.payload_offset;
			const uint64_t e = s + q.capacity.retained_payload_bytes;
			if (s < pay_low_end) {
				pay_low_used = MAX(pay_low_used, MIN(e, pay_low_end));
			}
			if (e > pay_high_begin) {
				pay_high_used = MIN(pay_high_used, MAX(s, pay_high_begin));
			}
		}
		if (q.capacity.readback_bytes) {
			const uint64_t s = q.readback_offset;
			const uint64_t e = s + q.capacity.readback_bytes;
			if (s < rb_low_end) {
				rb_low_used = MAX(rb_low_used, MIN(e, rb_low_end));
			}
			if (e > rb_high_begin) {
				rb_high_used = MIN(rb_high_used, MAX(s, rb_high_begin));
			}
		}
		if (q.capacity.native_memberships) {
			const uint64_t s = uint64_t(q.natives_offset);
			const uint64_t e = s + q.capacity.native_memberships;
			if (s < nat_low_end) {
				nat_low_used = MAX(nat_low_used, MIN(e, nat_low_end));
			}
			if (e > nat_high_begin) {
				nat_high_used = MIN(nat_high_used, MAX(s, nat_high_begin));
			}
		}
	}

	uint64_t advised = 0;
	auto compute_tail_reclaim_target = [](uint64_t p_active_span, uint64_t p_hwm_span, size_t p_elem_size, uint64_t &r_keep_span, size_t &r_min_aligned_bytes) -> bool {
		if (p_active_span >= p_hwm_span) {
			return false;
		}
		// Classic 50% hysteresis: reclaim all the way down to active_span (any page-aligned tail).
		if (p_active_span <= p_hwm_span / 2u) {
			r_keep_span = p_active_span;
			r_min_aligned_bytes = 1u;
			return true;
		}
		// Relaxed large-tail reclaim: when active > 50% of HWM, preserve a bounded safety cushion
		// above active_span and return unused pages once the remaining page-aligned tail exceeds the threshold.
		const uint64_t active_bytes = p_active_span <= UINT64_MAX / p_elem_size ? p_active_span * p_elem_size : UINT64_MAX;
		const uint64_t cushion_bytes = MIN(uint64_t(ARENA_TAIL_RECLAIM_CUSHION_BYTES), active_bytes / 4u);
		const uint64_t cushion_elems = (cushion_bytes + p_elem_size - 1u) / p_elem_size;
		if (cushion_elems >= p_hwm_span - p_active_span) {
			return false;
		}
		r_keep_span = p_active_span + cushion_elems;
		r_min_aligned_bytes = ARENA_TAIL_LARGE_RECLAIM_MIN_BYTES;
		return true;
	};
	auto reclaim_dual_cell_tail = [&advised, &compute_tail_reclaim_target](auto *cells, uint32_t &hwm, uint32_t &top_lwm, uint32_t &free_cursor, uint64_t cap,
										  uint32_t low_used, uint32_t high_used, uint32_t win_low_peak, uint32_t win_top_valley) {
		using T = std::remove_pointer_t<decltype(cells)>;
		if (!cells || cap == 0) {
			return;
		}
		const uint32_t total = uint32_t(cap);
		const uint32_t cur_low_end = MIN(hwm, total);
		const uint32_t cur_high_begin = top_lwm < total ? top_lwm : total;
		if (cur_low_end > 0 && win_top_valley >= cur_low_end) {
			const uint32_t active_end = MIN(low_used, cur_low_end);
			uint64_t target_keep = 0;
			size_t min_aligned_bytes = 0;
			if (compute_tail_reclaim_target(active_end, cur_low_end, sizeof(T), target_keep, min_aligned_bytes)) {
				const uint32_t new_end = uint32_t(target_keep);
				uintptr_t aligned_start = 0;
				size_t aligned_len = 0;
				if (compute_aligned_pod_page_range(cells + new_end, size_t(cur_low_end - new_end) * sizeof(T), aligned_start, aligned_len) && aligned_len >= min_aligned_bytes) {
					if constexpr (!std::is_trivially_destructible_v<T>) {
						for (uint32_t i = new_end; i < cur_low_end; ++i) {
							cells[i].~T();
						}
					}
					advised += reclaim_arena_pod_pages(cells + new_end, size_t(cur_low_end - new_end) * sizeof(T));
					hwm = new_end;
					if (free_cursor > hwm) {
						free_cursor = hwm;
					}
				}
			}
		}
		if (cur_high_begin < total && win_low_peak <= cur_high_begin) {
			const uint32_t active_begin = MIN(high_used, total);
			const uint32_t hwm_span = total - cur_high_begin;
			const uint32_t active_span = total - active_begin;
			uint64_t target_span = 0;
			size_t min_aligned_bytes = 0;
			if (compute_tail_reclaim_target(active_span, hwm_span, sizeof(T), target_span, min_aligned_bytes)) {
				const uint32_t keep_begin = total - uint32_t(target_span);
				uintptr_t aligned_start = 0;
				size_t aligned_len = 0;
				if (compute_aligned_pod_page_range(cells + cur_high_begin, size_t(keep_begin - cur_high_begin) * sizeof(T), aligned_start, aligned_len) && aligned_len >= min_aligned_bytes) {
					if constexpr (!std::is_trivially_destructible_v<T>) {
						for (uint32_t i = cur_high_begin; i < keep_begin; ++i) {
							cells[i].~T();
						}
					}
					advised += reclaim_arena_pod_pages(cells + cur_high_begin, size_t(keep_begin - cur_high_begin) * sizeof(T));
					top_lwm = (keep_begin >= total) ? UINT32_MAX : keep_begin;
				}
			}
		}
	};

	reclaim_dual_cell_tail(actions, actions_hwm, actions_top_lwm, actions_free_cursor, quote.capacity.suboperations, actions_low_used, actions_high_used, tail_reclaim.actions_peak, tail_reclaim.actions_top_valley);
	reclaim_dual_cell_tail(resources, resources_hwm, resources_top_lwm, resources_free_cursor, quote.capacity.resources, resources_low_used, resources_high_used, tail_reclaim.resources_peak, tail_reclaim.resources_top_valley);
	reclaim_dual_cell_tail(uses, uses_hwm, uses_top_lwm, uses_free_cursor, quote.capacity.resource_uses, uses_low_used, uses_high_used, tail_reclaim.uses_peak, tail_reclaim.uses_top_valley);
	reclaim_dual_cell_tail(readbacks, readbacks_hwm, readbacks_top_lwm, readbacks_free_cursor, quote.capacity.readbacks, readbacks_low_used, readbacks_high_used, tail_reclaim.readbacks_peak, tail_reclaim.readbacks_top_valley);
	reclaim_dual_cell_tail(graphs, graphs_hwm, graphs_top_lwm, graphs_free_cursor, quote.capacity.graph_memberships, graphs_low_used, graphs_high_used, tail_reclaim.graphs_peak, tail_reclaim.graphs_top_valley);
	reclaim_dual_cell_tail(returns, returns_hwm, returns_top_lwm, returns_free_cursor, quote.capacity.return_cells, returns_low_used, returns_high_used, tail_reclaim.returns_peak, tail_reclaim.returns_top_valley);
	reclaim_dual_cell_tail(commands, commands_hwm, commands_top_lwm, commands_free_cursor, quote.graph_slots, commands_low_used, commands_high_used, tail_reclaim.commands_peak, tail_reclaim.commands_top_valley);
	reclaim_dual_cell_tail(frames, frames_hwm, frames_top_lwm, frames_free_cursor, quote.graph_frames, frames_low_used, frames_high_used, tail_reclaim.frames_peak, tail_reclaim.frames_top_valley);

	if (payload && pay_total > scene_prefix_bytes) {
		if (pay_low_end > scene_prefix_bytes && tail_reclaim.payload_top_valley >= pay_low_end) {
			const uint64_t active_end = MAX(scene_prefix_bytes, MIN(pay_low_used, pay_low_end));
			const uint64_t active_span = active_end - scene_prefix_bytes;
			const uint64_t hwm_span = pay_low_end - scene_prefix_bytes;
			uint64_t target_span = 0;
			size_t min_aligned_bytes = 0;
			if (compute_tail_reclaim_target(active_span, hwm_span, 1u, target_span, min_aligned_bytes)) {
				const uint64_t keep_end = scene_prefix_bytes + target_span;
				uintptr_t aligned_start = 0;
				size_t aligned_len = 0;
				if (compute_aligned_pod_page_range(payload + keep_end, size_t(pay_low_end - keep_end), aligned_start, aligned_len) && aligned_len >= min_aligned_bytes) {
					const size_t reclaimed = reclaim_arena_pod_pages(payload + keep_end, size_t(pay_low_end - keep_end));
					if (reclaimed > 0) {
						advised += reclaimed;
						const uint64_t new_hwm = uint64_t(aligned_start - reinterpret_cast<uintptr_t>(payload));
						payload_reclaim_hwm = MIN(pay_low_end, new_hwm);
					}
				}
			}
		}
		if (pay_high_begin < pay_total && tail_reclaim.payload_peak <= pay_high_begin) {
			const uint64_t active_begin = MIN(MAX(scene_prefix_bytes, pay_high_used), pay_total);
			const uint64_t hwm_span = pay_total - pay_high_begin;
			const uint64_t active_span = pay_total - active_begin;
			uint64_t target_span = 0;
			size_t min_aligned_bytes = 0;
			if (compute_tail_reclaim_target(active_span, hwm_span, 1u, target_span, min_aligned_bytes)) {
				const uint64_t keep_begin = pay_total - target_span;
				uintptr_t aligned_start = 0;
				size_t aligned_len = 0;
				if (compute_aligned_pod_page_range(payload + pay_high_begin, size_t(keep_begin - pay_high_begin), aligned_start, aligned_len) && aligned_len >= min_aligned_bytes) {
					const size_t reclaimed = reclaim_arena_pod_pages(payload + pay_high_begin, size_t(keep_begin - pay_high_begin));
					if (reclaimed > 0) {
						advised += reclaimed;
						const uint64_t new_lwm = uint64_t((aligned_start + aligned_len) - reinterpret_cast<uintptr_t>(payload));
						payload_reclaim_top_lwm = (keep_begin >= pay_total && new_lwm >= pay_total) ? UINT64_MAX : MAX(pay_high_begin, MIN(new_lwm, keep_begin));
					}
				}
			}
		}
	}

	if (readback_bytes && rb_total > 0) {
		if (rb_low_end > 0 && tail_reclaim.readback_top_valley >= rb_low_end) {
			uint64_t keep_end = 0;
			size_t min_aligned_bytes = 0;
			if (compute_tail_reclaim_target(rb_low_used, rb_low_end, 1u, keep_end, min_aligned_bytes)) {
				uintptr_t aligned_start = 0;
				size_t aligned_len = 0;
				if (compute_aligned_pod_page_range(readback_bytes + keep_end, size_t(rb_low_end - keep_end), aligned_start, aligned_len) && aligned_len >= min_aligned_bytes) {
					const size_t reclaimed = reclaim_arena_pod_pages(readback_bytes + keep_end, size_t(rb_low_end - keep_end));
					if (reclaimed > 0) {
						advised += reclaimed;
						const uint64_t new_hwm = uint64_t(aligned_start - reinterpret_cast<uintptr_t>(readback_bytes));
						readback_reclaim_hwm = MIN(rb_low_end, new_hwm);
					}
				}
			}
		}
		if (rb_high_begin < rb_total && tail_reclaim.readback_low_peak <= rb_high_begin) {
			const uint64_t active_begin = MIN(rb_high_used, rb_total);
			const uint64_t hwm_span = rb_total - rb_high_begin;
			const uint64_t active_span = rb_total - active_begin;
			uint64_t target_span = 0;
			size_t min_aligned_bytes = 0;
			if (compute_tail_reclaim_target(active_span, hwm_span, 1u, target_span, min_aligned_bytes)) {
				const uint64_t keep_begin = rb_total - target_span;
				uintptr_t aligned_start = 0;
				size_t aligned_len = 0;
				if (compute_aligned_pod_page_range(readback_bytes + rb_high_begin, size_t(keep_begin - rb_high_begin), aligned_start, aligned_len) && aligned_len >= min_aligned_bytes) {
					const size_t reclaimed = reclaim_arena_pod_pages(readback_bytes + rb_high_begin, size_t(keep_begin - rb_high_begin));
					if (reclaimed > 0) {
						advised += reclaimed;
						const uint64_t new_lwm = uint64_t((aligned_start + aligned_len) - reinterpret_cast<uintptr_t>(readback_bytes));
						readback_reclaim_top_lwm = (keep_begin >= rb_total && new_lwm >= rb_total) ? UINT64_MAX : MAX(rb_high_begin, MIN(new_lwm, keep_begin));
					}
				}
			}
		}
	}

	if (natives && nat_total > 0) {
		constexpr size_t elem_size = sizeof(ProductionNativeCell);
		if (nat_low_end > 0 && tail_reclaim.natives_top_valley >= nat_low_end) {
			uint64_t keep_end = 0;
			size_t min_aligned_bytes = 0;
			if (compute_tail_reclaim_target(nat_low_used, nat_low_end, elem_size, keep_end, min_aligned_bytes)) {
				uintptr_t aligned_start = 0;
				size_t aligned_len = 0;
				if (compute_aligned_pod_page_range(natives + keep_end, size_t(nat_low_end - keep_end) * elem_size, aligned_start, aligned_len) && aligned_len >= min_aligned_bytes) {
					const size_t reclaimed = reclaim_arena_pod_pages(natives + keep_end, size_t(nat_low_end - keep_end) * elem_size);
					if (reclaimed > 0) {
						advised += reclaimed;
						const uint64_t byte_off = uint64_t(aligned_start - reinterpret_cast<uintptr_t>(natives));
						const uint64_t new_hwm = (byte_off + elem_size - 1u) / elem_size;
						natives_reclaim_hwm = MIN(nat_low_end, new_hwm);
					}
				}
			}
		}
		if (nat_high_begin < nat_total && tail_reclaim.natives_low_peak <= nat_high_begin) {
			const uint64_t active_begin = MIN(nat_high_used, nat_total);
			const uint64_t hwm_span = nat_total - nat_high_begin;
			const uint64_t active_span = nat_total - active_begin;
			uint64_t target_span = 0;
			size_t min_aligned_bytes = 0;
			if (compute_tail_reclaim_target(active_span, hwm_span, elem_size, target_span, min_aligned_bytes)) {
				const uint64_t keep_begin = nat_total - target_span;
				uintptr_t aligned_start = 0;
				size_t aligned_len = 0;
				if (compute_aligned_pod_page_range(natives + nat_high_begin, size_t(keep_begin - nat_high_begin) * elem_size, aligned_start, aligned_len) && aligned_len >= min_aligned_bytes) {
					const size_t reclaimed = reclaim_arena_pod_pages(natives + nat_high_begin, size_t(keep_begin - nat_high_begin) * elem_size);
					if (reclaimed > 0) {
						advised += reclaimed;
						const uint64_t byte_end = uint64_t((aligned_start + aligned_len) - reinterpret_cast<uintptr_t>(natives));
						const uint64_t new_lwm = byte_end / elem_size;
						natives_reclaim_top_lwm = (keep_begin >= nat_total && new_lwm >= nat_total) ? UINT64_MAX : MAX(nat_high_begin, MIN(new_lwm, keep_begin));
					}
				}
			}
		}
	}

	if (material_qualifications && act_total > 0) {
		constexpr size_t elem_size = sizeof(MaterialQualificationState);
		if (mq_low_end > 0 && tail_reclaim.mq_top_valley >= mq_low_end) {
			const uint32_t active_end = MIN(mq_low_used, mq_low_end);
			uint64_t target_keep = 0;
			size_t min_aligned_bytes = 0;
			if (compute_tail_reclaim_target(active_end, mq_low_end, elem_size, target_keep, min_aligned_bytes)) {
				const uint32_t new_end = uint32_t(target_keep);
				uintptr_t aligned_start = 0;
				size_t aligned_len = 0;
				if (compute_aligned_pod_page_range(material_qualifications + new_end, size_t(mq_low_end - new_end) * elem_size, aligned_start, aligned_len) && aligned_len >= min_aligned_bytes) {
					const size_t reclaimed = reclaim_arena_pod_pages(material_qualifications + new_end, size_t(mq_low_end - new_end) * elem_size);
					if (reclaimed > 0) {
						advised += reclaimed;
						const uint64_t byte_off = uint64_t(aligned_start - reinterpret_cast<uintptr_t>(material_qualifications));
						const uint32_t tracked_end = uint32_t(MIN(uint64_t(mq_low_end), (byte_off + elem_size - 1u) / elem_size));
						mq_reclaim_hwm = new_end == 0 && byte_off == 0 ? 0u : tracked_end;
					}
				}
			}
		}
		if (mq_high_begin < act_total && tail_reclaim.mq_peak <= mq_high_begin) {
			const uint32_t active_begin = MIN(mq_high_used, act_total);
			const uint32_t hwm_span = act_total - mq_high_begin;
			const uint32_t active_span = act_total - active_begin;
			uint64_t target_span = 0;
			size_t min_aligned_bytes = 0;
			if (compute_tail_reclaim_target(active_span, hwm_span, elem_size, target_span, min_aligned_bytes)) {
				const uint32_t keep_begin = act_total - uint32_t(target_span);
				uintptr_t aligned_start = 0;
				size_t aligned_len = 0;
				if (compute_aligned_pod_page_range(material_qualifications + mq_high_begin, size_t(keep_begin - mq_high_begin) * elem_size, aligned_start, aligned_len) && aligned_len >= min_aligned_bytes) {
					const size_t reclaimed = reclaim_arena_pod_pages(material_qualifications + mq_high_begin, size_t(keep_begin - mq_high_begin) * elem_size);
					if (reclaimed > 0) {
						advised += reclaimed;
						const uint64_t byte_end = uint64_t((aligned_start + aligned_len) - reinterpret_cast<uintptr_t>(material_qualifications));
						const uint32_t new_lwm = uint32_t(byte_end / elem_size);
						mq_reclaim_top_lwm = (keep_begin >= act_total && new_lwm >= act_total) ? UINT32_MAX : MAX(mq_high_begin, MIN(new_lwm, keep_begin));
					}
				}
			}
		}
	}

	arena_reclaimed_bytes_total += advised;
	tail_reclaim.reset();
}
GDExtensionDeviceSessionResultV1 Registry::production_installation_observe(GDExtensionProductionAttachmentRefV1 ref, const GDExtensionProductionServiceBudgetV1 *budget, GDExtensionProductionInstallationReportV1 *out) {
	if (!aligned(budget) || !production_dto_valid(*budget) || budget->reserved || !aligned(out)) {
		return result(ERR_INVALID_PARAMETER, 2);
	}
	Lock lock(*this);
	ProductionAttachment *a = nullptr;
	RenderingDevice *rd = nullptr;
	Error e = production_attachment_locked(ref, false, a, rd);
	if (e != OK) {
		return result(e, 16);
	}
	*out = { production_dto_abi<GDExtensionProductionInstallationReportV1>(), uint32_t(a->closing ? GDEXTENSION_PRODUCTION_INSTALL_RETURN_PENDING_V1 : GDEXTENSION_PRODUCTION_INSTALL_ACCEPTED_V1), 0, a->quote.allocation_bytes, 0, result(a->children ? ERR_BUSY : OK) };
	return result(OK);
}
Error Registry::production_entity_return_locked(ProductionAttachment &attachment) {
	auto *rd = attachment.held_device;
	if (attachment.children) {
		return ERR_BUSY;
	}
	if (!rd || device_records[attachment.device].object != rd || device_records[attachment.device].epoch != attachment.epoch ||
			rd->production_entity_registry.load(std::memory_order_acquire) != this || !attachment.holder ||
			attachment.holder->generation != attachment.library_generation || attachment.holder->terminal_action != attachment.terminal_action ||
			!attachment.holder->production_children) {
		return ERR_INVALID_DATA;
	}
	if ((attachment.entity_previous && attachment.entity_previous->entity_next != &attachment) ||
			(!attachment.entity_previous && rd->production_entity_holds != &attachment) ||
			(attachment.entity_next && attachment.entity_next->entity_previous != &attachment)) {
		return ERR_INVALID_DATA;
	}
	if (attachment.entity_previous) {
		attachment.entity_previous->entity_next = attachment.entity_next;
	} else {
		rd->production_entity_holds = attachment.entity_next;
	}
	if (attachment.entity_next) {
		attachment.entity_next->entity_previous = attachment.entity_previous;
	}
	if (!rd->production_entity_holds) {
		rd->production_entity_registry.store(nullptr, std::memory_order_release);
	}
	attachment.held_device = nullptr;
	attachment.entity_previous = nullptr;
	attachment.entity_next = nullptr;
	return OK;
}
GDExtensionDeviceSessionResultV1 Registry::production_close(GDExtensionProductionAttachmentRefV1 ref) {
	ProductionWaveCloseDeferred deferred_wave_close;
	struct WaveCloseFlushGuard {
		Registry *registry = nullptr;
		ProductionWaveCloseDeferred *deferred = nullptr;
		~WaveCloseFlushGuard() {
			if (registry && deferred && !deferred->is_empty()) {
				registry->production_waves_flush_deferred_unlocked(*deferred);
			}
		}
	} wave_close_flush_guard{ this, &deferred_wave_close };

	Lock lock(*this);
	ProductionAttachment *a = nullptr;
	RenderingDevice *rd = nullptr;
	Error e = production_attachment_locked(ref, false, a, rd);
	if (e != OK) {
		return result(e, 16);
	}
	if (a->metadata_active || a->camera_ready_active || a->camera_ready_close_active) {
		return result(ERR_BUSY, 16);
	}
	if (a->camera_ready_relay.serial && !a->camera_ready_relay_closed) {
		if (find_normal_relay_locked(a->camera_ready_relay)) {
			return result(ERR_BUSY, 16);
		}
		// Original forget is possible only after actual holder closure.
		a->camera_ready_closed = a->camera_ready_relay_closed = true;
	}
	for (uint32_t i : a->active_request_slots) {
		if (a->requests[i].control.state != ProductionControlState::OWNER_CONSUMED) {
			return result(ERR_BUSY, 16);
		}
	}
	for (uint32_t i : a->active_request_slots) {
		const auto &request = a->requests[i];
		if (request.serial && !request.cancelled && request.revision == UINT64_MAX) {
			return result(ERR_PARAMETER_RANGE_ERROR, 19);
		}
	}
	a->closing = true;
	production_waves_close_attachment_locked(*a, deferred_wave_close);
	scene_owner_close_locked(*a); // Only an accepted close revokes Scene admission.
	for (uint32_t i : a->active_request_slots) {
		auto &request = a->requests[i];
		if (request.serial) {
			if (!request.cancelled) {
				request.cancelled = true;
				++request.revision;
			}
			production_set_create_cancel_batched_locked(request, ERR_UNAVAILABLE);
		}
	}
	if (rd && rd->render_thread_id == Thread::get_caller_id() && rd->_thread_safe_.try_lock()) {
		RdUnlock unlock{ rd->_thread_safe_ };
		for (uint32_t i : a->active_request_slots) {
			if (a->requests[i].serial && (a->requests[i].compute_list_open || a->requests[i].draw_list_open)) {
				production_close_lists_locked(a->requests[i], *rd);
			}
		}
	}
	if (a->children) {
		return result(ERR_BUSY, 16);
	}
	if (a->has_reclaimable_arena_pages()) {
		a->reclaim_pod_pages();
	}
	if (!a->persistent_sets.is_empty()) {
		a->persistent_set_lookup.clear();
		uint32_t i = 0;
		while (i < a->persistent_sets.size()) {
			PersistentSetEntry *entry = a->persistent_sets[i];
			if (!entry) {
				a->persistent_sets.remove_at_unordered(i);
				if (i < a->persistent_sets.size() && a->persistent_sets[i]) {
					a->persistent_sets[i]->list_index = i;
				}
				continue;
			}
			a->persistent_set_mark_evicted(entry);
			uint64_t free_event = 0;
			{
				MutexLock phys_lock(entry->physical.mutex);
				free_event = entry->physical.free_event;
			}
			if (entry->physical.production_uses == nullptr && free_event != 0) {
				production_persistent_set_unindex_deps_locked(*a, *entry);
				a->persistent_set_remove_owned(entry);
				memdelete(entry);
				continue;
			}
			++i;
		}
		if (!a->persistent_sets.is_empty()) {
			if (rd && rd->render_thread_id == Thread::get_caller_id()) {
				RenderingDevice *target_rd = rd;
				unlock_mutex_for_call();
				if (target_rd->_thread_safe_.try_lock()) {
					MutexScopeUnlock<Mutex> rd_unlock(target_rd->_thread_safe_);
					production_persistent_sets_reap_and_retire_rt(target_rd, true);
				}
				relock_mutex_after_call();
				e = production_attachment_locked(ref, false, a, rd);
				if (e != OK) {
					return result(e, 16);
				}
			} else if (!a->persistent_set_close_drain_queued) {
				auto *server = Object::cast_to<RenderingServerDefault>(RenderingServer::get_singleton());
				if (server && this == &get_singleton() && server->_try_production_persistent_sets_drain(instance, a->serial)) {
					a->persistent_set_close_drain_queued = true;
				}
			}
			if (!a->persistent_sets.is_empty()) {
				return result(ERR_BUSY, 16);
			}
		}
	}
	e = production_entity_return_locked(*a);
	if (e != OK) {
		return result(e, 16);
	}
	const uint32_t library = a->library, device = a->device;
	auto &record = records[library];
	auto &d = device_records[device];
	CRASH_COND(!record.private_refs || !d.refs || !a->holder->production_children || record.cleanup_reservations < a->quote.cleanup_slots || record.cleanup_by_phase[uint8_t(CleanupPhase::BINDING)] < a->quote.cleanup_slots);
	--record.private_refs;
	a->metadata_reference.registry = nullptr; // Same original counted edge was returned above.
	--d.refs;
	--a->holder->production_children;
	record.cleanup_reservations -= uint32_t(a->quote.cleanup_slots);
	record.cleanup_by_phase[uint8_t(CleanupPhase::BINDING)] -= uint32_t(a->quote.cleanup_slots);
	if (ProductionSerialIndex *idx = production_serial_index_find(*this)) {
		idx->attachment_slot_by_serial.erase(a->serial);
		idx->untrack_attachment_slot(a->registry_slot);
		production_serial_index_prune_if_empty(*this);
	}
	for (auto *&entry : production_attachments) {
		if (entry == a) {
			entry = nullptr;
			break;
		}
	}
	auto destroy = [](auto *cells, uint32_t count) {
		using T = std::remove_pointer_t<decltype(cells)>;
		for (uint32_t i = 0; i < count; ++i) {
			cells[i].~T();
		}
	};
	auto destroy_dual = [](auto *cells, uint32_t hwm, uint32_t top_lwm, uint64_t cap) {
		using T = std::remove_pointer_t<decltype(cells)>;
		if constexpr (!std::is_trivially_destructible_v<T>) {
			if (!cells) {
				return;
			}
			const uint32_t total = uint32_t(cap);
			const uint32_t low_end = MIN(hwm, total);
			const uint32_t high_begin = top_lwm < total ? top_lwm : total;
			const uint32_t high_start = MAX(low_end, high_begin);
			for (uint32_t i = 0; i < low_end; ++i) {
				cells[i].~T();
			}
			for (uint32_t i = high_start; i < total; ++i) {
				cells[i].~T();
			}
		} else {
			(void)cells;
			(void)hwm;
			(void)top_lwm;
			(void)cap;
		}
	};
	CRASH_COND(a->material_qualifications_live != 0);
	CRASH_COND(!a->active_request_slots.is_empty());
	CRASH_COND(!a->persistent_sets.is_empty());
	CRASH_COND(!a->persistent_sets_pending_reap.is_empty());
	CRASH_COND(a->persistent_set_lru_head != nullptr || a->persistent_set_lru_tail != nullptr);
	CRASH_COND(!a->persistent_set_lookup.is_empty());
	CRASH_COND(!a->persistent_set_physicals.is_empty());
	CRASH_COND(!a->persistent_sets_by_dep.is_empty());
	CRASH_COND(!a->persistent_sets_by_external_rid.is_empty());
	CRASH_COND(!a->persistent_sets_by_serial.is_empty());
	CRASH_COND(a->resident_waves != nullptr);
	destroy(a->requests, a->quote.capacity.requests);
	destroy_dual(a->actions, a->actions_hwm, a->actions_top_lwm, a->quote.capacity.suboperations);
	destroy_dual(a->resources, a->resources_hwm, a->resources_top_lwm, a->quote.capacity.resources);
	destroy_dual(a->uses, a->uses_hwm, a->uses_top_lwm, a->quote.capacity.resource_uses);
	destroy_dual(a->readbacks, a->readbacks_hwm, a->readbacks_top_lwm, a->quote.capacity.readbacks);
	destroy_dual(a->graphs, a->graphs_hwm, a->graphs_top_lwm, a->quote.capacity.graph_memberships);
	destroy_dual(a->returns, a->returns_hwm, a->returns_top_lwm, a->quote.capacity.return_cells);
	destroy_dual(a->commands, a->commands_hwm, a->commands_top_lwm, a->quote.graph_slots);
	destroy_dual(a->frames, a->frames_hwm, a->frames_top_lwm, a->quote.graph_frames);
	void *arena = a->arena;
	const size_t arena_mmap_bytes = a->arena_mmap_bytes;
	a->~ProductionAttachment();
	free_production_arena(arena, arena_mmap_bytes);
	reclaim_device_locked(device);
	reclaim(library);
	try_finalize();
	return result(OK);
}

static_assert(std::is_trivially_copyable_v<ProductionControlInput>);
static_assert(std::is_trivially_copyable_v<ProductionOutputGenerationResult>);
static_assert(std::is_trivially_copyable_v<ProductionControlOutput>);
static_assert(std::is_trivially_copyable_v<ProductionControlCell>);

Error Registry::production_control_accept(GDExtensionProductionRequestRefV1 ref, ProductionControlKind kind, uint64_t *out, const GDExtensionProductionServiceBudgetV1 *budget) {
	GDExtensionProductionServiceBudgetV1 limit = { production_dto_abi<GDExtensionProductionServiceBudgetV1>(), 0, 0, 0, 0, 0 };
	if (budget) {
		if (!aligned(budget) || !production_dto_valid(*budget) || budget->reserved) {
			return ERR_INVALID_PARAMETER;
		}
		limit = *budget;
	}
	if (!aligned(out) || (uint32_t(kind) > uint32_t(ProductionControlKind::RELEASE) && kind != ProductionControlKind::RECORD)) {
		return ERR_INVALID_PARAMETER;
	}
	Lock lock(*this);
	ProductionRequest *r = nullptr;
	RenderingDevice *rd = nullptr;
	Error error = production_request_locked(ref, false, r, rd);
	if (error != OK) {
		return error;
	}
	if (r->continuation_inflight) {
		return ERR_BUSY;
	}
	auto &cell = r->control;
	if (cell.state != ProductionControlState::OWNER_CONSUMED) {
		// A retry retrieves the same retained operation, never overwrites it.
		if (cell.input.kind != kind || !same_service_budget(cell.input.budget, limit)) {
			return ERR_BUSY;
		}
		*out = cell.serial;
		return OK;
	}
	if (!r->next_control_serial) {
		return ERR_PARAMETER_RANGE_ERROR;
	}
	const bool owner_only = kind == ProductionControlKind::RELEASE && service_budget_active(limit) && production_release_owner_tail_locked(*r, rd, true);
	if (!owner_only) {
		r->release_ready = {};
	}
	cell = {};
	cell.serial = r->next_control_serial;
	r->next_control_serial = cell.serial == UINT64_MAX ? 0 : cell.serial + 1;
	cell.input = { r->serial, r->operation.record_generation, kind, limit, UINT32_MAX, owner_only };
	cell.state = ProductionControlState::PENDING;
	// The existing request child retains this entire arena and original holder.
	// Close and direct Release refuse this cell until its owner consumes return.
	*out = cell.serial;
	return OK;
}

Error Registry::production_control_schedule(GDExtensionProductionRequestRefV1 ref, uint64_t serial) {
	NativeDrainDiagnostic::Span drain_trace("control.schedule", serial);
	Lock lock(*this);
	ProductionRequest *r = nullptr;
	RenderingDevice *rd = nullptr;
	Error error = production_request_locked(ref, false, r, rd);
	if (error != OK) {
		return drain_trace.result(error, "request_lookup_failed");
	}
	auto &cell = r->control;
	drain_trace.state(r->serial, serial, uint64_t(cell.state), uint64_t(cell.input.kind), r->maintenance_serial, 0);
	if (!serial || cell.serial != serial || cell.state == ProductionControlState::OWNER_CONSUMED) {
		return drain_trace.result(ERR_DOES_NOT_EXIST, "serial_or_state_mismatch");
	}
	if (cell.state != ProductionControlState::PENDING) {
		return drain_trace.result(OK, "existing_control");
	}
	if (cell.input.release_owner_only) {
		if (this != &get_singleton() || cell.input.kind != ProductionControlKind::RELEASE || cell.input.request_serial != r->serial || cell.input.record_generation != r->operation.record_generation) {
			return drain_trace.result(ERR_INVALID_DATA, "owner_phase_identity_rejected");
		}
		cell.record_history.schedule_attempted = true;
		cell.record_history.queue_possible = false;
		cell.record_history.admitted = true;
		cell.record_history.schedule_result_valid = true;
		cell.record_history.last_schedule_result = result(OK);
		production_release_owner_execute_locked(*r, rd);
		return drain_trace.result(OK, "original_owner_stage_returned");
	}
	auto *server = Object::cast_to<RenderingServerDefault>(RenderingServer::get_singleton());
	if (!server || this != &get_singleton()) {
		cell.record_history.schedule_result_valid = true;
		cell.record_history.last_schedule_result = result(ERR_UNAVAILABLE);
		return drain_trace.result(ERR_UNAVAILABLE, "server_unavailable");
	}
	// Publication holds the original Registry lock; CQMT does not execute inline
	// and releases its lock before dispatch. The scalar command owns no DSO code.
	cell.record_history.schedule_attempted = true;
	cell.record_history.queue_possible = true;
	cell.state = ProductionControlState::QUEUED;
	if (!server->_try_production_control_dispatch(instance, r->attachment->serial, r->serial, serial)) {
		cell.state = ProductionControlState::PENDING;
		cell.record_history.queue_possible = false; // FIFO false means no publication.
		cell.record_history.schedule_result_valid = true;
		cell.record_history.last_schedule_result = result(ERR_BUSY);
		drain_trace.state(r->serial, serial, uint64_t(cell.state), uint64_t(cell.input.kind), r->maintenance_serial, 0);
		return drain_trace.result(ERR_BUSY, "queue_refused");
	}
	cell.record_history.admitted = true;
	cell.record_history.schedule_result_valid = true;
	cell.record_history.last_schedule_result = result(OK);
	drain_trace.state(r->serial, serial, uint64_t(cell.state), uint64_t(cell.input.kind), r->maintenance_serial, 1);
	return drain_trace.result(OK, "queue_accepted");
}

bool Registry::production_native_record_reject_wait_locked(ProductionRequest &request) {
	auto &cell = request.control;
	if (!request.serial || !request.attachment || request.contract_version != 2 || !request.native_prepared_executor || (!request.frozen && !request.native_static_sealed) ||
			!cell.serial || cell.state != ProductionControlState::QUEUED || !cell.scene_waiting || cell.input.kind != ProductionControlKind::RECORD ||
			cell.input.request_serial != request.serial || cell.input.record_generation != request.operation.record_generation ||
			!cell.record_history.admitted || request.capture_inflight || request.continuation_inflight) {
		return false;
	}
	// CQMT transferred this exact original admitted mailbox to window waiting.
	// No current native window is supplied: original receive refuses before its
	// CallbackScope/body, retaining all prior effects/segment/ACK obligations.
	cell.scene_waiting = false;
	production_control_execute_locked(request, nullptr);
	return true; // RETURNED still requires exact owner consume, never replacement.
}

void Registry::production_control_execute_locked(ProductionRequest &request, RenderingDevice *rd, const ProductionCameraInvocationBorrow *p_native_invocation) {
	NativeDrainDiagnostic::Span drain_trace("control.execute", request.serial, request.control.serial, uint64_t(request.control.input.kind), request.maintenance_serial, uintptr_t(rd), 0);
	auto &cell = request.control;
	CRASH_COND(cell.state != ProductionControlState::QUEUED);
	cell.state = ProductionControlState::EXECUTING;
	cell.output = {};
	cell.output.request_serial = request.serial;
	cell.output.control_serial = cell.serial;
	switch (cell.input.kind) {
		case ProductionControlKind::RECORD:
			if (cell.input.output_cancel) {
				if (!service_budget_active(cell.input.budget)) {
					cell.output.result = result(ERR_BUSY);
					break;
				}
				cell.output.service_usage = { 1, 1, 1 };
			}
			if (request.native_stage_control == cell.serial) {
				cell.output.service_usage = { 1, 1, 1 };
			}
			if (request.native_prepared_executor && !cell.input.output_cancel) {
				cell.output.segment = request.segment;
			} // Recording refusal preserves prior known prefix/ACK custody.
			if (request.native_batch_enabled && !cell.input.output_cancel && rd && p_native_invocation) {
				request.native_batch_control = cell.serial;
				request.native_batch_head = request.native_batch_tail = request.native_batch_read_cursor = 0;
				request.native_batch_read_started = false;
				request.native_batch_pending_ack = 0;
				for (;;) {
					const uint32_t before_action = request.next_action, before_graph = request.graph_count;
					request.native_batch_continue = false;
					const Error received = production_record_receive_locked(request, *rd, p_native_invocation);
					cell.output.result = result(received);
					if (received != OK || !request.native_batch_continue || request.next_action >= request.action_count || request.effects_pending || request.source_device_lost || request.cancelled ||
							(request.next_action == before_action && request.graph_count == before_graph)) {
						break;
					}
					if (production_native_stage_charge_locked(request, false) != OK) {
						break;
					}
					// Additional actual frame: original control remains EXECUTING;
					// no fabricated owner consume/application/ACK occurs here.
					++cell.output.service_usage.passes;
					++cell.output.service_usage.receipts;
				}
			} else {
				cell.output.result = result(rd ? production_record_receive_locked(request, *rd, p_native_invocation) : ERR_UNAVAILABLE);
			}
			break;
		case ProductionControlKind::OBSERVE: {
			if (cell.input.predecessor_bind) {
				if (!rd || !rd->_thread_safe_.try_lock()) {
					cell.output.result = result(ERR_BUSY);
				} else {
					cell.output.result = result(production_output_predecessor_service_locked(request, *rd));
					rd->_thread_safe_.unlock();
				}
				break;
			}
			if (cell.input.consumed_operation) {
				if (!rd || !service_budget_active(cell.input.budget)) {
					cell.output.result = result(ERR_BUSY);
				} else if (!rd->_thread_safe_.try_lock()) {
					cell.output.result = result(ERR_BUSY);
				} else {
					Ref<RefCounted> released_camera;
					{
						RdUnlock unlock{ rd->_thread_safe_ };
						cell.output.result = result(output_consumed_service_locked(request, *rd, released_camera));
					}
					if (released_camera.is_valid()) {
						++request.capture_inflight;
						unlock_mutex_for_call();
						released_camera.unref();
						relock_mutex_after_call();
						--request.capture_inflight;
					}
				}
				break;
			}
			Error error = OK;
			if (rd && service_budget_active(cell.input.budget)) {
				if (!rd->_thread_safe_.try_lock()) {
					cell.output.result = result(ERR_BUSY);
					break;
				}
				RdUnlock unlock{ rd->_thread_safe_ };
				const Error camera_subscription = camera_ready_subscribe_request_locked(request, *rd, cell.input.budget, cell.output.service_usage);
				if (camera_subscription != OK) {
					cell.output.result = result(camera_subscription);
					break;
				}
			}
			if (request.native_count && service_budget_active(cell.input.budget)) {
				if (!rd || !rd->driver) {
					error = ERR_UNAVAILABLE;
				} else if (!rd->_thread_safe_.try_lock()) {
					error = ERR_BUSY;
				} else {
					RdUnlock unlock{ rd->_thread_safe_ };
					error = production_poll_native_locked(request, *rd->driver, cell.input.budget, device_records[request.attachment->device].live, cell.output.service_usage);
				}
			}
			if (rd && service_budget_active(cell.input.budget) && rd->_thread_safe_.try_lock()) {
				RdUnlock unlock{ rd->_thread_safe_ };
#ifdef TESTS_ENABLED
				// The private component fixture has directory/metadata work after
				// native sources settle. Invoke only its original OBSERVE service;
				// do not turn its presence into an empty native disposal cursor.
				if (test_production_before_maintenance && cell.input.budget.controls && cell.output.service_usage.passes < MIN(cell.input.budget.passes, 64u) && cell.output.service_usage.receipts < MIN(cell.input.budget.receipts, 128u) && cell.input.budget.deadline_micros && OS::get_singleton()->get_ticks_usec() < cell.input.budget.deadline_micros && !request.capture_inflight && !request.continuation_inflight && !request.source_device_lost && request.revision <= UINT64_MAX - uint64_t(request.capacity.graph_memberships) * 2 - uint64_t(request.capacity.native_memberships) * 2 - request.capacity.readbacks - request.capacity.resources - 8) {
					const uint64_t request_serial = request.serial, control_serial = request.control.serial;
					auto *const attachment = request.attachment;
					const uint64_t epoch = attachment->epoch;
					++request.capture_inflight;
					rd->_thread_safe_.unlock();
					unlock_mutex_for_call();
					const Error component = test_production_before_maintenance(request, *rd);
					// Match the production callback's blocking RD -> Registry order.
					rd->_thread_safe_.lock();
					relock_mutex_after_call();
					CRASH_COND(!request.capture_inflight);
					--request.capture_inflight;
					if (request.serial != request_serial || request.control.serial != control_serial || request.control.state != ProductionControlState::EXECUTING || request.attachment != attachment || attachment->held_device != rd || attachment->epoch != epoch || device_records[attachment->device].epoch != epoch || device_records[attachment->device].object != rd) {
						cell.output.result = result(ERR_INVALID_DATA);
						break;
					}
					if (component != OK && component != ERR_BUSY) {
						cell.output.result = result(component);
						break;
					}
					if (cell.output.service_usage.passes >= MIN(cell.input.budget.passes, 64u) || cell.output.service_usage.receipts >= MIN(cell.input.budget.receipts, 128u)) {
						error = ERR_BUSY;
					}
				}
#endif
				const Error mq_observe = production_material_qualification_observe_locked(request, *rd, cell.input.budget, cell.output.service_usage);
				if (mq_observe != OK && mq_observe != ERR_BUSY) {
					cell.output.result = result(mq_observe);
					break;
				}
				if (error == OK) {
					error = mq_observe;
				}
				const Error output_service = production_output_owners_service_locked(request, *rd);
				if (output_service != OK && output_service != ERR_BUSY) {
					cell.output.result = result(output_service);
					break;
				}
				if (error == OK) {
					error = output_service;
				}
				bool progress = request.maintenance_serial && rd->native_disposal_active && request.maintenance_serial == rd->native_disposal_continuation.serial;
				progress |= production_material_qualification_needs_in_place_maintenance_locked(request);
				for (uint32_t i = 0; i < request.resource_count && !progress; ++i) {
					const auto &slot = request.resources[i];
					if (slot.retiring && !slot.returned) {
						MutexLock physical(slot.owned_physical.mutex);
						progress |= slot.owned_physical.enqueued && !slot.owned_physical.free_event;
					}
				}
				for (uint32_t i = 0; i < request.graph_count; ++i) {
					progress |= request.graphs[i].pending;
				}
				for (uint32_t i = 0; i < request.readback_count; ++i) {
					progress |= request.readbacks[i].source.issued && request.readbacks[i].source.returned != request.readbacks[i].source.issued;
				}
				if (!progress && request.disposal_group_head != UINT32_MAX) {
					uint64_t released_groups[64];
					uint32_t released_count = 0;
					bool released_overflow = false;
					for (uint32_t g = request.disposal_group_head; g != UINT32_MAX; g = request.uses[g].disposal_group_next) {
						const auto &group = request.uses[g];
						if (group.output_role != ProductionUseCell::OutputRole::DISPOSAL_GROUP || !group.disposal_group_release) {
							continue;
						}
						if (!group.disposal_group_dropped) {
							progress = true;
							break;
						}
						if (released_count < 64) {
							released_groups[released_count++] = group.disposal_group_serial;
						} else {
							released_overflow = true;
						}
					}
					if (!progress && released_count > 0) {
						auto is_released_group = [&](uint64_t serial) {
							if (!serial) {
								return false;
							}
							for (uint32_t k = 0; k < released_count; ++k) {
								if (released_groups[k] == serial) {
									return true;
								}
							}
							if (!released_overflow) {
								return false;
							}
							for (uint32_t g = request.disposal_group_head; g != UINT32_MAX; g = request.uses[g].disposal_group_next) {
								const auto &group = request.uses[g];
								if (group.output_role == ProductionUseCell::OutputRole::DISPOSAL_GROUP && group.disposal_group_release && group.disposal_group_serial == serial) {
									return true;
								}
							}
							return false;
						};
						const uint32_t end = MIN(request.disposal_use_high_water, request.capacity.resource_uses);
						for (uint32_t i = request.use_count + request.binding_used; i < end; ++i) {
							const auto &member = request.uses[i];
							if (member.output_role == ProductionUseCell::OutputRole::DISPOSAL_MEMBER && is_released_group(member.disposal_group_serial)) {
								const uint8_t state = member.disposal.state.load(std::memory_order_acquire);
								if (state == 1 || state == 2) {
									progress = true;
									break;
								}
							}
						}
					}
				}
				Error maintenance = OK;
				if (progress) {
					maintenance = production_maintenance_locked(request, *rd, cell.input.budget, cell.output.service_usage);
					if (error == OK) {
						error = maintenance;
					}
				}
				const Error cleanup = production_sets_step_locked(request, *rd, cell.input.budget, cell.output.service_usage);
				if (error == OK) {
					error = cleanup;
				}
				if (error == OK) {
					error = production_output_predecessor_return_after_reads_locked(request, *rd, cell.input.budget, cell.output.service_usage);
				}
				if (error == OK) {
					error = production_output_action_custody_return_after_slot_retire_locked(request, *rd, cell.input.budget, cell.output.service_usage);
				}
			}
			cell.output.result = result(error);
		} break;
		case ProductionControlKind::RASTER_CREATE:
			cell.output.result = result(rd ? production_raster_prepare_execute_locked(request, *rd) : production_raster_prepare_finish_locked(request, ERR_UNAVAILABLE));
			break;
		case ProductionControlKind::STORAGE_CREATE:
			if (rd) {
				cell.output.result = result(production_create_execute_locked(request, *rd, cell.input.kind, cell.input.resource_slot));
			} else {
				production_set_create_cancel_batched_locked(request, ERR_UNAVAILABLE);
				cell.output.result = result(ERR_UNAVAILABLE);
			}
			break;
		case ProductionControlKind::SET_CREATE:
			if (rd) {
				cell.output.result = result(production_set_create_execute_batch_locked(request, *rd, cell.input.resource_slot));
			} else {
				production_set_create_cancel_batched_locked(request, ERR_UNAVAILABLE);
				cell.output.result = result(ERR_UNAVAILABLE);
			}
			break;
		case ProductionControlKind::CANCEL:
			cell.output.result = production_cancel_locked(request);
			if ((request.compute_list_open || request.draw_list_open) && rd && rd->_thread_safe_.try_lock()) {
				RdUnlock unlock{ rd->_thread_safe_ };
				const Error closed = production_close_lists_locked(request, *rd);
				if (closed != OK) {
					cell.output.result = result(closed);
				}
			}
			break;
		case ProductionControlKind::RELEASE: {
			cell.output.service_usage.controls = cell.input.budget.controls ? 1 : 0; // One authorized dispatch; zero-budget internal metadata keeps its original path.
			Error maintenance = OK;
			if (rd && request.maintenance_serial) {
				if (!service_budget_active(cell.input.budget) || !rd->_thread_safe_.try_lock()) {
					maintenance = ERR_BUSY;
				} else {
					RdUnlock unlock{ rd->_thread_safe_ };
					if (rd->native_disposal_active && request.maintenance_serial == rd->native_disposal_continuation.serial && rd->native_disposal_continuation.production_owner == &request) {
						maintenance = production_maintenance_locked(request, *rd, cell.input.budget, cell.output.service_usage);
					} else if (!rd->native_disposal_active || request.maintenance_serial != rd->native_disposal_continuation.serial) {
						request.maintenance_serial = 0;
					}
				}
			}
			if (maintenance != OK) {
				cell.output.result = result(maintenance, 16);
				break;
			}
			if (rd) {
				const Error mq_release = production_material_qualification_release_locked(request, *rd, cell.input.budget, cell.output.service_usage);
				if (mq_release != OK) {
					cell.output.result = result(mq_release, 16);
					break;
				}
			}
			// The original immutable authorization already paid for this dispatch
			// and any maintenance above. The release leaf resets its usage output,
			// so offer only the residual slice and merge a separate usage result.
			auto release_budget = cell.input.budget;
			auto &used = cell.output.service_usage;
			if (used.controls > 1 || used.controls > release_budget.controls || used.passes > MIN(release_budget.passes, 64u) || used.receipts > MIN(release_budget.receipts, 128u)) {
				cell.output.result = result(ERR_INVALID_DATA, 19);
				break;
			}
			release_budget.passes = MIN(release_budget.passes, 64u) - used.passes;
			release_budget.receipts = MIN(release_budget.receipts, 128u) - used.receipts;
			ProductionServiceUsage release_usage = {};
			cell.output.result = production_release_locked(request, rd, false, &release_budget, &release_usage);
			if (release_usage.controls || release_usage.passes > release_budget.passes || release_usage.receipts > release_budget.receipts) {
				cell.output.result = result(ERR_INVALID_DATA, 19);
				break;
			}
			used.passes += release_usage.passes;
			used.receipts += release_usage.receipts;
		} break;
	}
	if (cell.input.kind == ProductionControlKind::RELEASE && cell.output.result.native_error == OK && production_release_owner_tail_locked(request, rd, false)) {
		request.release_ready = { request.serial, cell.serial, request.revision, request.operation.record_generation, request.attachment->epoch, request.next_output_pin_serial, request.native_count, request.graph_count };
	}
	production_report_locked(request, cell.output.report);
	drain_trace.result(cell.output.result.native_error, "control.returned");
	cell.state = ProductionControlState::RETURNED;
	request.attachment->metadata_pending = request.attachment->metadata_receiver != nullptr;
	// No recursive schedule, driver wait, native completion, or source ACK here.
}

void Registry::production_control_dispatch(uint64_t registry, uint64_t attachment, uint64_t request, uint64_t serial) {
	NativeDrainDiagnostic::Span drain_trace("control.dispatch", registry, attachment, request, serial);
	auto *server = Object::cast_to<RenderingServerDefault>(RenderingServer::get_singleton());
	if (!server || Thread::get_caller_id() != server->server_thread) {
		drain_trace.result(ERR_UNAUTHORIZED, "wrong_thread_or_no_server");
		return;
	}
	Lock lock(*this);
	if (registry != instance || !serial) {
		drain_trace.result(ERR_INVALID_PARAMETER, "foreign_registry_or_zero_serial");
		return;
	}
	uint32_t att_slot = UINT32_MAX;
	ProductionAttachment *a = nullptr;
	if (production_serial_index_lookup_attachment_slot(*this, attachment, att_slot) && att_slot < RECORD_CAPACITY) {
		ProductionAttachment *cand = production_attachments[att_slot];
		if (cand && cand->serial == attachment) {
			a = cand;
		}
	}
	if (!a) {
		drain_trace.result(ERR_DOES_NOT_EXIST, "no_matching_attachment");
		return;
	}
	uint32_t req_att_slot = UINT32_MAX;
	uint32_t req_idx = UINT32_MAX;
	ProductionRequest *matched_req = nullptr;
	if (request && production_serial_index_lookup_request(*this, request, req_att_slot, req_idx) &&
			req_att_slot == att_slot && a->requests && req_idx < a->quote.capacity.requests) {
		ProductionRequest &cand_req = a->requests[req_idx];
		if (cand_req.serial == request && cand_req.control.serial == serial && cand_req.control.state == ProductionControlState::QUEUED) {
			matched_req = &cand_req;
		}
	}
	if (!matched_req) {
		drain_trace.result(ERR_DOES_NOT_EXIST, "no_matching_request");
		return;
	}
	auto &r = *matched_req;
	auto &cell = r.control;
	auto &owner = records[a->library];
	auto &device = device_records[a->device];
	// This validates the original enrolled object and retained queue admission.
	// It does not create a qualification TLS permission or a numeric grant.
	if (cell.input.release_owner_only || r.attachment != a || cell.input.request_serial != r.serial ||
			cell.input.record_generation != r.operation.record_generation ||
			!owner.occupied || owner.snapshot.library_generation != a->library_generation ||
			owner.producer_registration_serial != a->producer_serial ||
			!owner.producer_attachment_identity || !a->holder ||
			a->holder->handle_serial != owner.producer_code_holder ||
			a->holder->generation != a->library_generation ||
			a->holder->terminal_action != a->terminal_action || !a->holder->production_children ||
			device.epoch != a->epoch || device.execution_thread != Thread::get_caller_id() ||
			!a->held_device || device.object != a->held_device ||
			a->held_device->production_entity_registry.load(std::memory_order_acquire) != this) {
		cell.output = {};
		cell.output.request_serial = r.serial;
		cell.output.control_serial = cell.serial;
		if (cell.input.kind == ProductionControlKind::RASTER_CREATE) {
			production_raster_prepare_finish_locked(r, ERR_INVALID_DATA);
		} else if (cell.input.kind == ProductionControlKind::SET_CREATE || cell.input.kind == ProductionControlKind::STORAGE_CREATE) {
			production_set_create_cancel_batched_locked(r, ERR_INVALID_DATA);
		}
		cell.output.result = result(ERR_INVALID_DATA, 16);
		cell.state = ProductionControlState::RETURNED;
		drain_trace.result(ERR_INVALID_DATA, "original_identity_rejected");
		return;
	}
	// A loss/sealed preflight does not erase already accepted cleanup. Pending
	// native effects are still checked by the real release helper and retained.
	drain_trace.result(OK, "entered_execute");
	if (r.native_prepared_executor && cell.input.kind == ProductionControlKind::RECORD && !cell.input.output_cancel) {
		bool closed_anchor = false;
		for (uint32_t j = 0; j < r.action_count; ++j) {
			const auto &action = r.actions[j];
			closed_anchor |= action.output_source_prepared && action.camera_ready_subscriber.is_closed();
		}
		if (a->closing || owner.natural_close_draining || a->camera_ready_closed || a->scene_closed || !device.live || r.cancelled || r.release_started || r.source_device_lost || closed_anchor) {
			cell.scene_waiting = false;
			production_control_execute_locked(r, nullptr); // Original CQMT admission rejection, no native frame/body.
			return;
		}
		if (r.native_staged_anchor < r.action_count) {
			auto &anchor = r.actions[r.native_staged_anchor];
			auto *observer = &anchor.camera_ready_subscriber;
			if (anchor.host_view_prepared && observer->registry == this && !observer->subscribed && !observer->closed && !observer->released) {
				if (!RSG::viewport || r.capture_inflight || r.continuation_inflight) {
					cell.scene_waiting = false;
					production_control_execute_locked(r, nullptr);
					return;
				}
				const RID viewport = anchor.camera_ready_viewport;
				const RID camera = anchor.host_view_camera;
				++r.capture_inflight;
				unlock_mutex_for_call();
				RendererViewport::Viewport::ViewPresentationKey native_key;
				const Error received = RSG::viewport->viewport_receive_host_view(viewport, camera, native_key);
				const bool subscribed = received == OK && RSG::viewport->viewport_subscribe_camera_source(viewport, observer);
				relock_mutex_after_call();
				CRASH_COND(r.serial != request || !r.capture_inflight || &anchor.camera_ready_subscriber != observer);
				--r.capture_inflight;
				if (subscribed) {
					anchor.host_view_key = native_key;
					anchor.host_view_received = true;
					observer->subscribed = true;
				}
				if (cell.serial != serial || cell.state != ProductionControlState::QUEUED) {
					return;
				}
				const auto &owner_after = records[a->library];
				const auto &device_after = device_records[a->device];
				if (!subscribed || a->closing || owner_after.natural_close_draining || a->camera_ready_closed || a->scene_closed || !device_after.live || r.cancelled || r.release_started || r.source_device_lost || observer->is_closed()) {
					cell.scene_waiting = false;
					production_control_execute_locked(r, nullptr);
					return;
				}
			}
		}
		cell.scene_waiting = true;
		return; // Genuine camera invocation owns native execution; never CQMT.
	}
	if (a->scene_registration && cell.input.kind == ProductionControlKind::RECORD && !cell.input.output_cancel && !a->scene_occurrence && !a->scene_closed) {
		if (owner.natural_close_draining) {
			cell.scene_waiting = false;
			production_control_execute_locked(r, nullptr);
			return;
		}
		cell.scene_waiting = true;
		return; // Original queued mailbox waits for actual SceneBeforeParticles.
	}
	cell.scene_waiting = false;
	production_control_execute_locked(r, a->held_device);
}

Error Registry::production_control_consume(GDExtensionProductionRequestRefV1 ref, uint64_t serial, ProductionControlOutput *out) {
	if (!aligned(out)) {
		return ERR_INVALID_PARAMETER;
	}
	Lock lock(*this);
	ProductionRequest *r = nullptr;
	RenderingDevice *rd = nullptr;
	Error error = production_request_locked(ref, false, r, rd);
	if (error != OK) {
		return error;
	}
	auto &cell = r->control;
	if (!serial || cell.serial != serial || cell.state == ProductionControlState::OWNER_CONSUMED) {
		return ERR_DOES_NOT_EXIST;
	}
	if (cell.state != ProductionControlState::RETURNED) {
		return ERR_BUSY;
	}
	auto retained = cell.output;
	if (cell.input.kind == ProductionControlKind::RELEASE && NativeDrainDiagnostic::enabled()) {
		NativeDrainDiagnostic::Span trace(cell.input.release_owner_only ? "release.consume.owner.stage" : "release.consume.rt", r->serial, serial, retained.service_usage.controls, retained.service_usage.passes, retained.service_usage.receipts, r->native_count);
		trace.result(retained.result.native_error, "immutable_dispatched_result");
	}
	if (cell.input.kind == ProductionControlKind::RELEASE && retained.result.native_error == OK) {
		// The RT has returned. Reclaim is now owned by the original owner; it must
		// succeed before the result is consumed or the request slot becomes reusable.
		auto owner_budget = cell.input.budget;
		const auto &rt = retained.service_usage;
		if (rt.controls > 1 || rt.controls > owner_budget.controls || rt.receipts > MIN(owner_budget.receipts, 128u) || rt.passes > MIN(owner_budget.passes, 64u)) {
			retained.owner_return = result(ERR_INVALID_DATA, 19);
			cell.state = ProductionControlState::OWNER_CONSUMED;
			*out = retained;
			return OK;
		}
		// One original authorization spans RT and its owner continuation. No
		// refill or fresh deadline is permitted after the asynchronous return.
		owner_budget.receipts = MIN(owner_budget.receipts, 128u) - rt.receipts;
		owner_budget.passes = MIN(owner_budget.passes, 64u) - rt.passes;
		if (NativeDrainDiagnostic::enabled()) {
			NativeDrainDiagnostic::Span trace("release.consume.owner.before", r->serial, serial, owner_budget.deadline_micros, OS::get_singleton()->get_ticks_usec(), r->release_cursor, r->native_count);
			trace.result(before_service_deadline(owner_budget) ? OK : ERR_BUSY, "original_deadline_predicate");
		}
		if (!before_service_deadline(owner_budget)) {
			owner_budget.controls = owner_budget.receipts = owner_budget.passes = 0;
		}
		const auto released = production_release_locked(*r, rd, true, &owner_budget, &retained.owner_usage);
		retained.owner_return = released;
		if (NativeDrainDiagnostic::enabled()) {
			NativeDrainDiagnostic::Span trace("release.consume.owner.after", ref.handle_serial, serial, retained.owner_usage.controls, retained.owner_usage.passes, retained.owner_usage.receipts, r->serial == ref.handle_serial ? r->release_cursor : 0);
			trace.result(retained.owner_return.native_error, "actual_owner_return");
		}
		if (released.native_error != OK) {
			// This owner's turn has consumed its bounded credit. Keep all unreturned
			// cells/edges and accept a fresh exact control turn for a later retry.
			cell.state = ProductionControlState::OWNER_CONSUMED;
		}
	} else {
		cell.state = ProductionControlState::OWNER_CONSUMED;
	}
	if (cell.input.kind == ProductionControlKind::RECORD && r->native_prepared_executor) {
		for (uint32_t i = 0; i < r->action_count; ++i) {
			auto &action = r->actions[i];
			if (action.native_prepared_result_valid && action.native_prepared_result.ref.control_serial == serial) {
				action.native_prepared_record_consumed = true;
			}
		}
	}
	*out = retained;
	return OK;
}
} // namespace GDExtensionDeviceExit
