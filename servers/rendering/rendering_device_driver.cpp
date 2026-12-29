/**************************************************************************/
/*  rendering_device_driver.cpp                                           */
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

#include "rendering_device_driver.h"

#include "core/templates/local_vector.h"

#include <atomic>

namespace {
// Packed state: bits [31:0] = defer depth, bit [32] = purge pending.
// Keeping both in one atomic word eliminates lost-purge races between
// record_if_active() and defer_exit() decrementing depth to 0.
constexpr uint64_t kScudoDepthMask = 0xFFFFFFFFull;
constexpr uint64_t kScudoPendingBit = 1ull << 32;
std::atomic<uint64_t> g_scudo_purge_state{ 0ull };
std::atomic<RenderingDeviceDriver::ScudoPurgeFn> g_scudo_purge_cb{ nullptr };
} // namespace

void RenderingDeviceDriver::scudo_purge_register_callback(ScudoPurgeFn p_fn) {
	if (p_fn == nullptr) {
		return;
	}
	ScudoPurgeFn expected = nullptr;
	g_scudo_purge_cb.compare_exchange_strong(expected, p_fn, std::memory_order_acq_rel);
}

#ifdef TESTS_ENABLED
RenderingDeviceDriver::ScudoPurgeFn RenderingDeviceDriver::scudo_purge_swap_callback_for_test(ScudoPurgeFn p_fn) {
	return g_scudo_purge_cb.exchange(p_fn, std::memory_order_acq_rel);
}
#endif

void RenderingDeviceDriver::scudo_purge_defer_enter() {
	uint64_t cur = g_scudo_purge_state.load(std::memory_order_relaxed);
	while (true) {
		const uint64_t depth = cur & kScudoDepthMask;
		ERR_FAIL_COND_MSG(depth == kScudoDepthMask, "Scudo purge defer depth overflow.");
		const uint64_t next = (cur & kScudoPendingBit) | (depth + 1ull);
		if (g_scudo_purge_state.compare_exchange_weak(cur, next, std::memory_order_acq_rel, std::memory_order_relaxed)) {
			return;
		}
	}
}

void RenderingDeviceDriver::scudo_purge_defer_exit() {
	bool should_flush = false;
	uint64_t cur = g_scudo_purge_state.load(std::memory_order_relaxed);
	while (true) {
		const uint64_t depth = cur & kScudoDepthMask;
		ERR_FAIL_COND_MSG(depth == 0ull, "Scudo purge defer depth underflow.");
		const uint64_t next_depth = depth - 1ull;
		if (next_depth == 0ull) {
			should_flush = (cur & kScudoPendingBit) != 0ull;
			if (g_scudo_purge_state.compare_exchange_weak(cur, 0ull, std::memory_order_acq_rel, std::memory_order_relaxed)) {
				break;
			}
		} else {
			should_flush = false;
			const uint64_t next = (cur & kScudoPendingBit) | next_depth;
			if (g_scudo_purge_state.compare_exchange_weak(cur, next, std::memory_order_acq_rel, std::memory_order_relaxed)) {
				break;
			}
		}
	}
	if (should_flush) {
		if (ScudoPurgeFn cb = g_scudo_purge_cb.load(std::memory_order_acquire)) {
			cb();
		}
	}
}

bool RenderingDeviceDriver::scudo_purge_defer_record_if_active() {
	uint64_t cur = g_scudo_purge_state.load(std::memory_order_relaxed);
	while (true) {
		if ((cur & kScudoDepthMask) == 0ull) {
			return false;
		}
		const uint64_t next = cur | kScudoPendingBit;
		if (cur == next) {
			return true;
		}
		if (g_scudo_purge_state.compare_exchange_weak(cur, next, std::memory_order_acq_rel, std::memory_order_relaxed)) {
			return true;
		}
	}
}

void RenderingDeviceDriver::compute_pipelines_create_batch(VectorView<ShaderID> p_shaders, PipelineID *r_pipelines) {
	if (!r_pipelines) {
		return;
	}
	for (uint32_t i = 0; i < p_shaders.size(); ++i) {
		r_pipelines[i] = compute_pipeline_create(p_shaders[i], VectorView<PipelineSpecializationConstant>());
	}
}

thread_local RenderingDeviceDriver::QueueCallReport *RenderingDeviceDriver::active_queue_call_report = nullptr;
thread_local RenderingDeviceDriver::NativeSourceAdmission *RenderingDeviceDriver::active_native_source_admission = nullptr;

/**************/
/**** MISC ****/
/**************/

uint64_t RenderingDeviceDriver::api_trait_get(ApiTrait p_trait) {
	// Sensible canonical defaults.
	switch (p_trait) {
		case API_TRAIT_HONORS_PIPELINE_BARRIERS:
			return 1;
		case API_TRAIT_TEXTURES_REQUIRE_LAYOUT_TRANSITIONS:
			return true;
		case API_TRAIT_SHADER_CHANGE_INVALIDATION:
			return SHADER_CHANGE_INVALIDATION_ALL_BOUND_UNIFORM_SETS;
		case API_TRAIT_TEXTURE_TRANSFER_ALIGNMENT:
			return 1;
		case API_TRAIT_TEXTURE_DATA_ROW_PITCH_STEP:
			return 1;
		case API_TRAIT_SECONDARY_VIEWPORT_SCISSOR:
			return 1;
		case API_TRAIT_BUFFER_CLEARS_WITH_COPY_ENGINE:
		case API_TRAIT_TEXTURE_CLEARS_WITH_COPY_ENGINE:
			return true;
		case API_TRAIT_USE_GENERAL_IN_COPY_QUEUES:
			return false;
		case API_TRAIT_BUFFERS_REQUIRE_TRANSITIONS:
			return false;
		case API_TRAIT_TEXTURE_OUTPUTS_REQUIRE_CLEARS:
			return false;
		case API_TRAIT_COALESCE_COMPUTE_PASSES:
			return false;
		case API_TRAIT_LEVEL_FENCE_SYNCHRONIZATION:
			return false;
		default:
			ERR_FAIL_V(0);
	}
}

/******************/

void RenderingDeviceDriver::command_begin_compute_pass(CommandBufferID p_cmd_buffer) {
}

void RenderingDeviceDriver::command_end_compute_pass(CommandBufferID p_cmd_buffer) {
}

void RenderingDeviceDriver::command_compute_memory_barrier(CommandBufferID p_cmd_buffer) {
}

void RenderingDeviceDriver::command_copy_buffer_batch(CommandBufferID p_cmd_buffer, VectorView<BufferBatchCopy> p_copies) {
	const uint32_t count = p_copies.size();
	BufferCopyRegion stack_regions[32];
	thread_local LocalVector<BufferCopyRegion> tls_overflow_regions;
	uint32_t j = 0;
	while (j < count) {
		const BufferID src = p_copies[j].source;
		const BufferID dst = p_copies[j].destination;
		if (unlikely(!src.id || !dst.id)) {
			ERR_PRINT("RDD: Skipping batched buffer copy with null buffer ID.");
			++j;
			continue;
		}
		uint32_t region_count = 0;
		bool using_overflow = false;
		BufferCopyRegion merged = p_copies[j].region;
		++j;
		while (j < count && p_copies[j].source.id == src.id && p_copies[j].destination.id == dst.id) {
			const BufferCopyRegion &next = p_copies[j].region;
			if (next.src_offset == merged.src_offset + merged.size &&
					next.dst_offset == merged.dst_offset + merged.size) {
				merged.size += next.size;
			} else {
				if (!using_overflow) {
					if (region_count < 32u) {
						stack_regions[region_count++] = merged;
					} else {
						tls_overflow_regions.clear();
						tls_overflow_regions.reserve(64u);
						for (uint32_t r = 0; r < region_count; ++r) {
							tls_overflow_regions.push_back(stack_regions[r]);
						}
						tls_overflow_regions.push_back(merged);
						using_overflow = true;
					}
				} else {
					tls_overflow_regions.push_back(merged);
				}
				merged = next;
			}
			++j;
		}
		if (!using_overflow) {
			if (region_count == 0u) {
				command_copy_buffer(p_cmd_buffer, src, dst, merged);
			} else if (region_count < 32u) {
				stack_regions[region_count++] = merged;
				command_copy_buffer(p_cmd_buffer, src, dst, VectorView(stack_regions, region_count));
			} else {
				tls_overflow_regions.clear();
				tls_overflow_regions.reserve(33u);
				for (uint32_t r = 0; r < region_count; ++r) {
					tls_overflow_regions.push_back(stack_regions[r]);
				}
				tls_overflow_regions.push_back(merged);
				command_copy_buffer(p_cmd_buffer, src, dst, VectorView(tls_overflow_regions.ptr(), tls_overflow_regions.size()));
			}
		} else {
			tls_overflow_regions.push_back(merged);
			command_copy_buffer(p_cmd_buffer, src, dst, VectorView(tls_overflow_regions.ptr(), tls_overflow_regions.size()));
		}
	}
}

bool RenderingDeviceDriver::command_wave_status_gather(
		CommandBufferID p_cmd_buffer,
		BufferID p_dst_status_buffer,
		uint64_t p_dst_slot_byte_offset,
		uint64_t p_wave_exec_seq,
		uint32_t p_fault_count,
		uint32_t p_gate_count,
		uint32_t p_count_count,
		VectorView<WaveStatusGatherDesc> p_gathers,
		WaveCompletionCallback p_completion_callback,
		void *p_completion_userdata) {
	(void)p_wave_exec_seq;
	(void)p_fault_count;
	(void)p_gate_count;
	(void)p_count_count;
	(void)p_completion_callback;
	(void)p_completion_userdata;
	if (p_dst_status_buffer.id && p_gathers.size() > 0u) {
		thread_local LocalVector<BufferBatchCopy> tls_copies;
		tls_copies.clear();
		tls_copies.reserve(p_gathers.size());
		for (uint32_t i = 0; i < p_gathers.size(); ++i) {
			const WaveStatusGatherDesc &g = p_gathers[i];
			if (!g.source.id || g.byte_size == 0u) {
				continue;
			}
			BufferBatchCopy c;
			c.source = g.source;
			c.destination = p_dst_status_buffer;
			c.region = { g.src_byte_offset, p_dst_slot_byte_offset + uint64_t(g.dst_byte_offset), uint64_t(g.byte_size) };
			tls_copies.push_back(c);
		}
		if (!tls_copies.is_empty()) {
			command_copy_buffer_batch(p_cmd_buffer, VectorView(tls_copies.ptr(), tls_copies.size()));
		}
	}
	return false;
}

bool RenderingDeviceDriver::command_wave_status_gather_batch(
		CommandBufferID p_cmd_buffer,
		VectorView<WaveStatusGatherBatchItem> p_items,
		VectorView<WaveStatusGatherDesc> p_all_gathers) {
	for (uint32_t i = 0; i < p_items.size(); ++i) {
		const WaveStatusGatherBatchItem &item = p_items[i];
		const WaveStatusGatherDesc *desc_ptr = (item.desc_count > 0u && item.desc_offset <= p_all_gathers.size() && item.desc_count <= p_all_gathers.size() - item.desc_offset)
				? (p_all_gathers.ptr() + item.desc_offset)
				: nullptr;
		const uint32_t desc_cnt = desc_ptr != nullptr ? item.desc_count : 0u;
		const bool took = command_wave_status_gather(
				p_cmd_buffer,
				item.dst_status_buffer,
				item.dst_slot_byte_offset,
				item.wave_exec_seq,
				item.fault_count,
				item.gate_count,
				item.count_count,
				VectorView<WaveStatusGatherDesc>(desc_ptr, desc_cnt),
				item.completion_callback,
				item.completion_userdata);
		if (!took && item.completion_callback != nullptr) {
			item.completion_callback(item.completion_userdata, item.wave_exec_seq, false, false);
		}
	}
	return true;
}

RenderingDeviceDriver::FencePollResult RenderingDeviceDriver::fence_poll(FenceID p_fence, uint64_t p_expected_submission_serial) {
	return FencePollResult();
}

RenderingDeviceDriver::FencePollResult RenderingDeviceDriver::fence_wait_observed(FenceID p_fence, uint64_t p_expected_submission_serial) {
	FencePollResult result;
	result.native_error = true;
	result.native_code = ERR_UNAVAILABLE;
	return result;
}

Error RenderingDeviceDriver::fence_recycle(FenceID p_fence, uint64_t p_completed_serial) {
	return ERR_UNAVAILABLE;
}

RenderingDeviceDriver::QueueCallReport RenderingDeviceDriver::get_last_queue_call_report() const {
	MutexLock lock(queue_call_report_mutex);
	return last_queue_call_report;
}

Error RenderingDeviceDriver::command_queue_execute_and_present_observed(CommandQueueID p_cmd_queue, VectorView<SemaphoreID> p_wait_semaphores, VectorView<CommandBufferID> p_cmd_buffers, VectorView<SemaphoreID> p_cmd_semaphores, FenceID p_cmd_fence, VectorView<SwapChainID> p_swap_chains, QueueCallReport &r_report) {
	r_report = QueueCallReport();
	// The exact no-WSI Vulkan callsite has one original native fact. Pre-size
	// its caller-local report before the call and use the same bounded writer
	// as the private record path. Legacy reports retain their existing shape.
	if (p_cmd_buffers.size() && !p_swap_chains.size() && record_native_call_bound(1) == 1) {
		const Error allocation = r_report.calls.resize(1);
		if (allocation != OK) {
			r_report.error = allocation;
			return allocation;
		}
		NativeFactWriteRange range;
		range.data = r_report.calls.ptrw();
		range.capacity = 1;
		const Error error = command_queue_execute_recorded(p_cmd_queue, p_wait_semaphores, p_cmd_buffers, p_cmd_semaphores, p_cmd_fence, range);
		if (!range.issued) {
			r_report.calls.clear();
		}
		r_report.issued = range.issued;
		r_report.native_issue_count = range.issued ? range.written : 0;
		r_report.error = range.coverage_lost ? ERR_INVALID_DATA : error;
		r_report.native_code = range.native_code;
		r_report.submission_serial = range.submission_serial;
		// This is the legacy diagnostic publication, not production provenance.
		// The private recorded overload never copies to this mutable report.
		record_queue_call_report(r_report);
		return r_report.error;
	}
	r_report.calls.reserve(8);
	QueueCallReport *previous_report = active_queue_call_report;
	active_queue_call_report = &r_report;
	const Error err = command_queue_execute_and_present(p_cmd_queue, p_wait_semaphores, p_cmd_buffers, p_cmd_semaphores, p_cmd_fence, p_swap_chains);
	active_queue_call_report = previous_report;
	r_report.error = err;
	return err;
}

RenderingDeviceDriver::~RenderingDeviceDriver() {}

#include "core/extension/gdextension_library_exit_guard.h"
#include "servers/rendering/rendering_device.h" // IWYU pragma: keep
void RenderingDeviceDriver::notify_session_device_lost() const {
	GDExtensionDeviceExit::Registry::get_singleton().device_lost(session_owner);
}

void RenderingDeviceDriver::session_loss_identity(uint64_t &registry, uint64_t &epoch) const {
	GDExtensionDeviceExit::Registry::get_singleton().device_loss_identity(session_owner, registry, epoch);
}
void RenderingDeviceDriver::notify_session_device_lost(uint64_t registry, uint64_t epoch) {
	GDExtensionDeviceExit::Registry::get_singleton().device_lost(registry, epoch);
}

thread_local RenderingDeviceDriver::NativeFactWriteRange *RenderingDeviceDriver::active_native_fact_range = nullptr;
thread_local uint32_t RenderingDeviceDriver::native_call_blocking_depth = 0;
Error RenderingDeviceDriver::command_queue_execute_recorded(CommandQueueID queue, VectorView<SemaphoreID> waits, VectorView<CommandBufferID> commands, VectorView<SemaphoreID> signals, FenceID fence, NativeFactWriteRange &range) {
	if (!record_native_call_bound(1) || !range.data || range.written || range.capacity < record_native_call_bound(1) || active_native_fact_range) {
		return ERR_UNAVAILABLE;
	}
	active_native_fact_range = &range;
	const Error error = command_queue_execute_and_present(queue, waits, commands, signals, fence, {});
	active_native_fact_range = nullptr;
	range.error = error;
	if (commands.size() && !range.written && error == OK) {
		range.coverage_lost = true;
		return ERR_INVALID_DATA;
	}
	return error;
}
