/**************************************************************************/
/*  gdextension_production_wave.cpp                                       */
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

#include "core/extension/gdextension_production_wave.h"

#include "core/extension/gdextension_qualification_internal.h"
#include "core/extension/gdextension_scene_late_depth.h"
#include "core/os/thread.h"
#include "servers/rendering/rendering_device.h"

#include <algorithm>
#include <cstring>

namespace GDExtensionDeviceExit {
namespace {

constexpr uint64_t WAVE_PERSISTENT_SET_IMMORTAL_SERIAL = 0xFFFFFFFFFFFFFFFDull;
constexpr uint64_t WAVE_PERSISTENT_SET_EXTERNAL_SERIAL = 0xFFFFFFFFFFFFFFFEull;
constexpr uint32_t MAX_WAVE_RESOURCE_SLOT = 131072u;

template <class T>
bool wave_aligned(const T *p_value) {
	return p_value && (uintptr_t(p_value) % alignof(T) == 0);
}

bool wave_abi_valid(const GDExtensionDeviceExitAbi &p_abi, uint32_t p_expected_size) {
	return p_abi.abi_version == ANGE_PRODUCTION_WAVE_ABI_VERSION_V1 &&
			p_abi.struct_size == p_expected_size &&
			p_abi.reserved == 0;
}

bool legacy_abi_valid(const GDExtensionDeviceExitAbi &p_abi) {
	return p_abi.abi_version == 1u && p_abi.struct_size == sizeof(GDExtensionDeviceExitAbi) && p_abi.reserved == 0;
}

GDExtensionDeviceSessionResultV1 wave_result(Error p_error, uint32_t p_domain = 16u) {
	return { int32_t(p_error), p_error == OK ? 0u : p_domain, 0, 0 };
}

uint32_t align_up_256(uint32_t p_bytes) {
	return (p_bytes + 255u) & ~255u;
}

bool usage_is_write(RDG::ResourceUsage p_usage) {
	switch (p_usage) {
		case RDG::RESOURCE_USAGE_COPY_TO:
		case RDG::RESOURCE_USAGE_RESOLVE_TO:
		case RDG::RESOURCE_USAGE_TEXTURE_BUFFER_READ_WRITE:
		case RDG::RESOURCE_USAGE_STORAGE_BUFFER_READ_WRITE:
		case RDG::RESOURCE_USAGE_STORAGE_IMAGE_READ_WRITE:
		case RDG::RESOURCE_USAGE_ATTACHMENT_COLOR_READ_WRITE:
		case RDG::RESOURCE_USAGE_ATTACHMENT_DEPTH_STENCIL_READ_WRITE:
		case RDG::RESOURCE_USAGE_GENERAL:
		case RDG::RESOURCE_USAGE_ACCELERATION_STRUCTURE_READ_WRITE:
			return true;
		default:
			return false;
	}
}

void push_unique_tracker(LocalVector<RDG::ResourceTracker *> &r_trackers, RDG::ResourceTracker *p_tracker) {
	if (unlikely(!p_tracker)) {
		return;
	}
	for (uint32_t i = 0; i < r_trackers.size(); ++i) {
		if (r_trackers[i] == p_tracker) {
			return;
		}
	}
	r_trackers.push_back(p_tracker);
}

struct WaveCompletionTicket {
	std::shared_ptr<WaveStatusSharedState> state;
	uint64_t internal_seq = 0;
	uint64_t caller_exec_seq = 0;
	uint32_t ring_slot = 0;
	uint32_t parity_bank = 0;
	bool has_status_ring = false;
};

void wave_completion_callback(void *p_userdata, uint64_t p_exec_seq, bool p_succeeded, bool p_gpu_header_written) {
	(void)p_exec_seq;
	WaveCompletionTicket *ticket = static_cast<WaveCompletionTicket *>(p_userdata);
	if (unlikely(!ticket)) {
		return;
	}
	if (ticket->state) {
		WaveStatusSharedState &st = *ticket->state;
		MutexLock lock(st.mutex);
		if (st.alive) {
			const uint64_t prev_internal = st.completed_internal_seq.load(std::memory_order_relaxed);
			if (p_succeeded && ticket->has_status_ring && st.mapped_status_base != nullptr && ticket->ring_slot < st.ring_depth) {
				uint8_t *slot_ptr = st.mapped_status_base + size_t(ticket->ring_slot) * size_t(st.status_slot_stride);
				AngeWaveStatusHeaderV1 *hdr = reinterpret_cast<AngeWaveStatusHeaderV1 *>(slot_ptr);
				if (!p_gpu_header_written) {
					uint32_t fault_or = 0u;
					const LocalVector<WaveStatusSharedState::OrFaultRange> &ranges = st.or_fault_ranges[ticket->parity_bank & 1u];
					for (uint32_t i = 0; i < ranges.size(); ++i) {
						const auto &r = ranges[i];
						if (r.dst_byte_offset > st.status_slot_logical_bytes || r.byte_size > st.status_slot_logical_bytes - r.dst_byte_offset) {
							continue;
						}
						const uint8_t *src = slot_ptr + r.dst_byte_offset;
						if (((r.dst_byte_offset | r.byte_size) & 3u) == 0u) {
							const uint32_t *wptr = reinterpret_cast<const uint32_t *>(src);
							const uint32_t wcnt = r.byte_size >> 2;
							for (uint32_t w = 0; w < wcnt; ++w) {
								fault_or |= wptr[w];
							}
						} else {
							for (uint32_t b = 0; b < r.byte_size; ++b) {
								if (src[b] != 0u) {
									fault_or |= 1u;
								}
							}
						}
					}
					hdr->magic = ANGE_WAVE_STATUS_HEADER_MAGIC_V1;
					hdr->reserved0 = 0u;
					hdr->wave_exec_seq = ticket->caller_exec_seq;
					hdr->fault_or_accumulator = fault_or;
					hdr->fault_count = st.bank_fault_count[ticket->parity_bank & 1u];
					hdr->gate_count = st.bank_gate_count[ticket->parity_bank & 1u];
					hdr->count_count = st.bank_count_count[ticket->parity_bank & 1u];
				}
				if (ticket->internal_seq > prev_internal) {
					st.completed_ring_slot.store(ticket->ring_slot, std::memory_order_relaxed);
					st.completed_fault_or.store(hdr->fault_or_accumulator, std::memory_order_relaxed);
					st.completed_has_status.store(1u, std::memory_order_relaxed);
					st.completed_caller_exec_seq.store(ticket->caller_exec_seq, std::memory_order_relaxed);
					st.completed_internal_seq.store(ticket->internal_seq, std::memory_order_release);
				}
			} else if (ticket->internal_seq > prev_internal) {
				st.completed_internal_seq.store(ticket->internal_seq, std::memory_order_release);
			}
		}
	}
	memdelete(ticket);
}

void detach_wave_shared_state(CompiledProductionWave &p_wave) {
	if (p_wave.shared_state) {
		MutexLock lock(p_wave.shared_state->mutex);
		p_wave.shared_state->alive = false;
		p_wave.shared_state->mapped_status_base = nullptr;
	}
}

} // namespace

void Registry::production_waves_close_attachment_locked(ProductionAttachment &p_attachment, RenderingDevice *p_rd) {
	ResidentWavePool *pool = p_attachment.resident_waves;
	if (!pool) {
		return;
	}
	LocalVector<RDD::BufferID> buffers_to_dispose;
	LocalVector<Ref<RendererRD::ParticlesCollisionSceneRD::DepthReadLease>> leases_to_release;
	buffers_to_dispose.reserve(pool->waves.size() * 2u);
	for (KeyValue<uint64_t, CompiledProductionWave *> &kv : pool->waves) {
		CompiledProductionWave *wave = kv.value;
		if (!wave) {
			continue;
		}
		detach_wave_shared_state(*wave);
		for (uint32_t pi = 0; pi < wave->pinned_set_serials.size(); ++pi) {
			PersistentSetEntry **found = p_attachment.persistent_sets_by_serial.getptr(wave->pinned_set_serials[pi]);
			if (found && *found && (*found)->pin_count > 0u) {
				--(*found)->pin_count;
			}
		}
		wave->pinned_set_serials.clear();
		for (uint32_t li = 0; li < wave->scene_depth_leases.size(); ++li) {
			if (wave->scene_depth_leases[li].is_valid()) {
				leases_to_release.push_back(wave->scene_depth_leases[li]);
			}
		}
		wave->scene_depth_leases.clear();
		if (wave->param_ring_buf.id) {
			buffers_to_dispose.push_back(wave->param_ring_buf);
			wave->param_ring_buf = RDD::BufferID();
			wave->param_ring_mapped = nullptr;
		}
		if (wave->status_ring_buf.id) {
			buffers_to_dispose.push_back(wave->status_ring_buf);
			wave->status_ring_buf = RDD::BufferID();
			wave->status_ring_mapped = nullptr;
		}
		memdelete(wave);
	}
	for (KeyValue<uint64_t, Ref<RendererRD::ParticlesCollisionSceneRD::DepthReadLease>> &lkv : pool->shared_depth_leases) {
		if (lkv.value.is_valid()) {
			leases_to_release.push_back(lkv.value);
		}
	}
	pool->shared_depth_leases.clear();
	pool->waves.clear();
	memdelete(pool);
	p_attachment.resident_waves = nullptr;

	if (p_rd && !leases_to_release.is_empty()) {
		if (auto *cs = RendererRD::ParticlesCollisionSceneRD::get_for_device(p_rd)) {
			unlock_mutex_for_call();
			for (uint32_t li = 0; li < leases_to_release.size(); ++li) {
				(void)cs->release_depth_snapshot_read_lease(leases_to_release[li]);
			}
			relock_mutex_after_call();
		}
		leases_to_release.clear();
	}

	if (buffers_to_dispose.is_empty() || !p_rd || !p_rd->driver) {
		return;
	}
	auto enqueue_on_rd = [&]() {
		if (!p_rd->frames.is_empty()) {
			for (uint32_t i = 0; i < buffers_to_dispose.size(); ++i) {
				RenderingDevice::Buffer dispose_buf;
				dispose_buf.driver_id = buffers_to_dispose[i];
				dispose_buf.size = 0;
				p_rd->frames[p_rd->frame].buffers_to_dispose_of.push_back(dispose_buf);
			}
			p_rd->frames_pending_resources_for_processing = uint32_t(p_rd->frames.size());
		}
	};
	if (p_rd->_thread_safe_.try_lock()) {
		enqueue_on_rd();
		p_rd->_thread_safe_.unlock();
	} else {
		// Deadlock-free fallback: RD lock precedes Registry lock in canonical lock order.
		unlock_mutex_for_call();
		p_rd->_thread_safe_.lock();
		enqueue_on_rd();
		p_rd->_thread_safe_.unlock();
		relock_mutex_after_call();
	}
}

GDExtensionDeviceSessionResultV1 Registry::production_wave_compile_v1(
		const AngeProductionWaveCompileInputV1 *p_input,
		AngeProductionWaveCompileResultV1 *r_result) {
	if (!wave_aligned(r_result)) {
		return wave_result(ERR_INVALID_PARAMETER, 2u);
	}
	std::memset(r_result, 0, sizeof(*r_result));
	r_result->abi = { ANGE_PRODUCTION_WAVE_ABI_VERSION_V1, uint32_t(sizeof(AngeProductionWaveCompileResultV1)), 0 };
	auto fail = [&](uint32_t p_stage, GDExtensionDeviceSessionResultV1 p_status) -> GDExtensionDeviceSessionResultV1 {
		r_result->status = p_status;
		r_result->failed_stage = p_stage;
		return p_status;
	};
	if (!wave_aligned(p_input) || !wave_abi_valid(p_input->abi, uint32_t(sizeof(AngeProductionWaveCompileInputV1))) ||
			p_input->pad0 || p_input->pad1 || p_input->pad2 || p_input->pad3 ||
			p_input->pad4 || p_input->pad5 || p_input->pad6 || p_input->pad7) {
		return fail(0u, wave_result(ERR_INVALID_PARAMETER, 2u));
	}
	if ((p_input->unit_count && !wave_aligned(p_input->units)) ||
			(p_input->storage_count && !wave_aligned(p_input->storages)) ||
			(p_input->set_count && !wave_aligned(p_input->sets)) ||
			(p_input->set_binding_count && !wave_aligned(p_input->set_bindings)) ||
			(p_input->scatter_copy_count && !wave_aligned(p_input->scatter_copies)) ||
			(p_input->dispatch_count && !wave_aligned(p_input->dispatches)) ||
			(p_input->default_push_blob_bytes && !p_input->default_push_blob) ||
			(p_input->status_gather_count && !wave_aligned(p_input->status_gathers))) {
		return fail(0u, wave_result(ERR_INVALID_PARAMETER, 2u));
	}

	Lock lock(*this);
	ProductionAttachment *attachment = nullptr;
	RenderingDevice *rd = nullptr;
	Error err = production_attachment_locked(p_input->attachment, true, attachment, rd);
	if (err != OK || !attachment || !rd) {
		return fail(0u, wave_result(err == OK ? ERR_INVALID_DATA : err, 16u));
	}
	if (rd->render_thread_id != Thread::get_caller_id()) {
		return fail(0u, wave_result(ERR_UNAVAILABLE, 16u));
	}
	bool rd_locked = rd->_thread_safe_.try_lock();
	if (!rd_locked) {
		RenderingDevice *target_rd = rd;
		unlock_mutex_for_call();
		target_rd->_thread_safe_.lock();
		relock_mutex_after_call();
		rd_locked = true;
		err = production_attachment_locked(p_input->attachment, true, attachment, rd);
		if (err != OK || !attachment || rd != target_rd) {
			target_rd->_thread_safe_.unlock();
			return fail(0u, wave_result(err == OK ? ERR_INVALID_DATA : err, 16u));
		}
	}
	struct RdLockGuard {
		RenderingDevice *rd;
		~RdLockGuard() {
			if (rd) {
				rd->_thread_safe_.unlock();
			}
		}
	} rd_guard{ rd };

	// [B-022.4]: Wave compilation only resolves retained RIDs and allocates host-visible
	// ring buffers without recording into the active frame command buffer, so transient
	// frame-advance states (e.g. qualification_frame_advance_pending after an async
	// pump_production_compute_frame_rt) must not fail compilation with ERR_UNAVAILABLE.
	if (production_attachment_is_closing_locked(*attachment, rd) || !rd->driver || rd->frames.is_empty() ||
			rd->production_finalization_started.load(std::memory_order_acquire) ||
			rd->_recording_fatal_error() != OK ||
			rd->frame_wait_native_code_valid.load(std::memory_order_acquire) ||
			rd->frame_wait_draining.load(std::memory_order_acquire) ||
			rd->native_disposal_active.load(std::memory_order_acquire)) {
		return fail(0u, wave_result(ERR_UNAVAILABLE, 16u));
	}
	if (production_serials.exhausted) {
		return fail(0u, wave_result(ERR_OUT_OF_MEMORY, 16u));
	}

	uint64_t compiled_phys_epoch = retained_physical_epoch.load(std::memory_order_acquire);
	const uint64_t compiled_dev_epoch = device_records[attachment->device].epoch;

	// Determine slot table size.
	uint32_t max_slot = 0u;
	bool any_slot = false;
	for (uint32_t i = 0; i < p_input->unit_count; ++i) {
		max_slot = MAX(max_slot, p_input->units[i].resource_slot);
		any_slot = true;
	}
	for (uint32_t i = 0; i < p_input->storage_count; ++i) {
		max_slot = MAX(max_slot, p_input->storages[i].resource_slot);
		any_slot = true;
	}
	for (uint32_t i = 0; i < p_input->set_count; ++i) {
		max_slot = MAX(max_slot, p_input->sets[i].resource_slot);
		any_slot = true;
	}
	if (any_slot && max_slot >= MAX_WAVE_RESOURCE_SLOT) {
		return fail(0u, wave_result(ERR_PARAMETER_RANGE_ERROR, 2u));
	}

	enum class SlotKind : uint8_t {
		NONE = 0,
		UNIT = 1,
		STORAGE = 2,
		SET = 3,
	};
	struct ResolvedSlot {
		SlotKind kind = SlotKind::NONE;
		uint64_t primary_rid = 0;
		uint64_t secondary_rid = 0;
		uint64_t backing_serial = 0;
		uint64_t byte_size = 0;
		uint32_t unit_slot = UINT32_MAX;
		uint32_t shader_set = 0;
		QualificationPhysicalReturn *phys = nullptr;
		RenderingDevice::ComputePipeline *pipeline = nullptr;
		RenderingDevice::Shader *shader = nullptr;
		RenderingDevice::Buffer *buffer = nullptr;
		RenderingDevice::UniformSet *uniform_set = nullptr;
		PersistentSetEntry *set_entry = nullptr;
	};
	LocalVector<ResolvedSlot> resolved_slots;
	if (any_slot) {
		resolved_slots.resize(max_slot + 1u);
	}

	CompiledProductionWave *wave = memnew(CompiledProductionWave);
	wave->attachment_serial = attachment->serial;
	wave->compiled_retained_physical_epoch = compiled_phys_epoch;
	wave->compiled_device_epoch = compiled_dev_epoch;
	wave->compiled_library_generation = attachment->library_generation;
	wave->compiled_static_storage_rebind_epoch = p_input->static_storage_rebind_epoch;
	wave->dual_parity = (p_input->flags & ANGE_WAVE_COMPILE_DUAL_PARITY_V1) != 0u;
	wave->status_ring_enabled = (p_input->flags & ANGE_WAVE_COMPILE_STATUS_RING_V1) != 0u;
	const uint32_t req_depth = p_input->status_ring_depth ? p_input->status_ring_depth : 3u;
	wave->ring_depth = CLAMP(req_depth, 3u, CompiledProductionWave::MAX_RING_DEPTH);
	wave->param_slab_bytes = p_input->param_slab_bytes;
	wave->param_slot_stride = p_input->param_slab_bytes ? align_up_256(p_input->param_slab_bytes) : 0u;
	if (wave->status_ring_enabled) {
		wave->status_slot_logical_bytes = MAX(p_input->status_ring_slot_bytes, uint32_t(sizeof(AngeWaveStatusHeaderV1)));
		wave->status_slot_stride = align_up_256(wave->status_slot_logical_bytes);
	}
	wave->shared_state = std::make_shared<WaveStatusSharedState>();
	wave->shared_state->ring_depth = wave->ring_depth;
	wave->shared_state->status_slot_stride = wave->status_slot_stride;
	wave->shared_state->status_slot_logical_bytes = wave->status_slot_logical_bytes;

	auto defer_dispose_driver_buffer = [&](RDD::BufferID &r_buf, uint8_t *&r_mapped) {
		if (!r_buf.id) {
			r_mapped = nullptr;
			return;
		}
		if (rd && rd->driver && !rd->frames.is_empty()) {
			RenderingDevice::Buffer dispose_buf;
			dispose_buf.driver_id = r_buf;
			dispose_buf.size = 0;
			rd->frames[rd->frame].buffers_to_dispose_of.push_back(dispose_buf);
			rd->frames_pending_resources_for_processing = uint32_t(rd->frames.size());
		}
		r_buf = RDD::BufferID();
		r_mapped = nullptr;
	};
	auto unpin_wave_sets = [&]() {
		for (uint32_t pi = 0; pi < wave->pinned_set_serials.size(); ++pi) {
			PersistentSetEntry **found = attachment->persistent_sets_by_serial.getptr(wave->pinned_set_serials[pi]);
			if (found && *found && (*found)->pin_count > 0u) {
				--(*found)->pin_count;
			}
		}
		wave->pinned_set_serials.clear();
	};
	auto fill_persistent_set_meta = [](PersistentSetEntry *p_entry, const RenderingDevice::UniformSet *p_us) {
		p_entry->cached_uniform_set = const_cast<RenderingDevice::UniformSet *>(p_us);
		if (p_us && p_us->driver_id && p_us->shared_textures_to_update.is_empty() && p_us->pending_clear_textures.is_empty()) {
			p_entry->cached_shader_rid = p_us->shader_id.get_id();
			p_entry->cached_set_format = p_us->format;
			p_entry->cached_set_fast_valid = true;
		} else {
			p_entry->cached_shader_rid = 0;
			p_entry->cached_set_format = 0;
			p_entry->cached_set_fast_valid = false;
		}
	};

	auto cleanup_wave_on_error = [&](bool p_attachment_valid = true) {
		detach_wave_shared_state(*wave);
		if (p_attachment_valid) {
			unpin_wave_sets();
		} else {
			wave->pinned_set_serials.clear();
		}
		defer_dispose_driver_buffer(wave->param_ring_buf, wave->param_ring_mapped);
		defer_dispose_driver_buffer(wave->status_ring_buf, wave->status_ring_mapped);
		if (!wave->scene_depth_leases.is_empty() && rd) {
			LocalVector<Ref<RendererRD::ParticlesCollisionSceneRD::DepthReadLease>> rel = std::move(wave->scene_depth_leases);
			auto *cs = RendererRD::ParticlesCollisionSceneRD::get_for_device(rd);
			unlock_mutex_for_call();
			rd->_thread_safe_.unlock();
			for (uint32_t li = 0; li < rel.size(); ++li) {
				if (rel[li].is_valid()) {
					if (cs) {
						(void)cs->release_depth_snapshot_read_lease(rel[li]);
					} else {
						rel[li].unref();
					}
				}
			}
			rel.clear();
			rd->_thread_safe_.lock();
			relock_mutex_after_call();
		}
		memdelete(wave);
		wave = nullptr;
	};

	// Slow-path per-wave revalidation when global retained_physical_epoch bumped during a temporary unlock
	// (e.g. unrelated resource lifecycle or retired depth snapshot eviction inside acquire_depth_snapshot_read_lease).
	// Caller must hold both rd->_thread_safe_ and Registry::mutex and have already verified attachment & rd are live.
	auto revalidate_wave_compile_resources_locked = [&]() -> bool {
		const uint64_t cur_epoch = retained_physical_epoch.load(std::memory_order_acquire);
		if (cur_epoch == compiled_phys_epoch) {
			return true;
		}
		if (device_records[attachment->device].epoch != compiled_dev_epoch ||
				attachment->library_generation != wave->compiled_library_generation) {
			return false;
		}
		for (uint32_t pi = 0; pi < wave->pinned_set_serials.size(); ++pi) {
			PersistentSetEntry **found = attachment->persistent_sets_by_serial.getptr(wave->pinned_set_serials[pi]);
			if (!found || !*found || (*found)->evicted ||
					(*found)->physical.use_closed.load(std::memory_order_acquire) ||
					(*found)->physical.enqueued || (*found)->physical.free_event) {
				return false;
			}
			const RenderingDevice::UniformSet *us = rd->uniform_set_owner.get_or_null((*found)->rid);
			if (!us || !us->driver_id || us->qualification_return != &(*found)->physical ||
					!us->shared_textures_to_update.is_empty() || !us->pending_clear_textures.is_empty()) {
				return false;
			}
		}
		for (uint32_t s = 0; s < resolved_slots.size(); ++s) {
			const ResolvedSlot &rs = resolved_slots[s];
			switch (rs.kind) {
				case SlotKind::NONE:
					break;
				case SlotKind::UNIT: {
					RenderingDevice::ComputePipeline *pipe = rd->compute_pipeline_owner.get_or_null(RID::from_uint64(rs.primary_rid));
					RenderingDevice::Shader *sh = rd->shader_owner.get_or_null(RID::from_uint64(rs.secondary_rid));
					if (pipe != rs.pipeline || sh != rs.shader ||
							!pipe || !pipe->driver_id || !sh || !sh->driver_id ||
							pipe->shader.get_id() != rs.secondary_rid || pipe->shader_driver_id != sh->driver_id ||
							!rs.phys || sh->qualification_return != rs.phys || !pipe->qualification_return ||
							rs.phys->serial != rs.backing_serial ||
							rs.phys->use_closed.load(std::memory_order_acquire) ||
							pipe->qualification_return->use_closed.load(std::memory_order_acquire) ||
							rs.phys->enqueued || pipe->qualification_return->enqueued ||
							rs.phys->free_event || pipe->qualification_return->free_event) {
						return false;
					}
				} break;
				case SlotKind::STORAGE: {
					RenderingDevice::Buffer *buf = rd->storage_buffer_owner.get_or_null(RID::from_uint64(rs.primary_rid));
					if (buf != rs.buffer || !buf || !buf->driver_id || !buf->draw_tracker ||
							buf->native_immutable_retire_requested || buf->transfer_worker_index >= 0 ||
							buf->size != rs.byte_size) {
						return false;
					}
					if (rs.phys) {
						if (buf->qualification_return != rs.phys ||
								buf->backing_serial != rs.backing_serial ||
								rs.phys->use_closed.load(std::memory_order_acquire) ||
								rs.phys->enqueued || rs.phys->free_event) {
							return false;
						}
					} else {
						const uint64_t expected_serial = buf->backing_serial ? buf->backing_serial : WAVE_PERSISTENT_SET_EXTERNAL_SERIAL;
						if (expected_serial != rs.backing_serial) {
							return false;
						}
					}
				} break;
				case SlotKind::SET: {
					PersistentSetEntry **found = attachment->persistent_sets_by_serial.getptr(rs.backing_serial);
					if (!found || *found != rs.set_entry || !rs.set_entry || rs.set_entry->evicted ||
							rs.set_entry->rid.get_id() != rs.primary_rid ||
							rs.set_entry->physical.use_closed.load(std::memory_order_acquire) ||
							rs.set_entry->physical.enqueued || rs.set_entry->physical.free_event) {
						return false;
					}
					RenderingDevice::UniformSet *us = rd->uniform_set_owner.get_or_null(rs.set_entry->rid);
					if (us != rs.uniform_set || !us || !us->driver_id ||
							us->qualification_return != &rs.set_entry->physical ||
							!us->shared_textures_to_update.is_empty() || !us->pending_clear_textures.is_empty()) {
						return false;
					}
				} break;
			}
		}
		for (uint32_t qi = 0; qi < wave->qual_pipeline_rids.size(); ++qi) {
			const RenderingDevice::ComputePipeline *pipe = rd->compute_pipeline_owner.get_or_null(wave->qual_pipeline_rids[qi]);
			if (!pipe || !pipe->driver_id || !pipe->qualification_return ||
					pipe->qualification_return->use_closed.load(std::memory_order_acquire) ||
					pipe->qualification_return->enqueued || pipe->qualification_return->free_event) {
				return false;
			}
			const RenderingDevice::Shader *sh = rd->shader_owner.get_or_null(pipe->shader);
			if (!sh || !sh->driver_id || pipe->shader_driver_id != sh->driver_id ||
					!sh->qualification_return ||
					sh->qualification_return->use_closed.load(std::memory_order_acquire) ||
					sh->qualification_return->enqueued || sh->qualification_return->free_event) {
				return false;
			}
		}
		for (uint32_t si = 0; si < wave->qual_storage_rids.size(); ++si) {
			const RenderingDevice::Buffer *qbuf = rd->storage_buffer_owner.get_or_null(wave->qual_storage_rids[si]);
			if (!qbuf || !qbuf->driver_id || !qbuf->draw_tracker ||
					qbuf->native_immutable_retire_requested || qbuf->transfer_worker_index >= 0 ||
					!qbuf->qualification_return ||
					qbuf->qualification_return->use_closed.load(std::memory_order_acquire) ||
					qbuf->qualification_return->enqueued || qbuf->qualification_return->free_event) {
				return false;
			}
		}
		for (uint32_t ei = 0; ei < wave->external_storage_rids.size(); ++ei) {
			const RenderingDevice::Buffer *ebuf = rd->storage_buffer_owner.get_or_null(wave->external_storage_rids[ei]);
			if (!ebuf || !ebuf->driver_id || !ebuf->draw_tracker ||
					ebuf->native_immutable_retire_requested || ebuf->transfer_worker_index >= 0) {
				return false;
			}
		}
		compiled_phys_epoch = cur_epoch;
		wave->compiled_retained_physical_epoch = cur_epoch;
		return true;
	};

	// Stage 1: Resolve units.
	for (uint32_t i = 0; i < p_input->unit_count; ++i) {
		const AngeProductionUnitImportItemV1 &item = p_input->units[i];
		const GDExtensionNativeUnitBackingV1 &b = item.backing;
		if (item.reserved || !legacy_abi_valid(b.abi) || b.unit.registry_instance != instance ||
				!b.unit.handle_serial || b.known_mask != 3u || b.possible_mask || b.native_error != OK || b.state != 1u) {
			cleanup_wave_on_error();
			return fail(1u, wave_result(ERR_INVALID_DATA, 16u));
		}
		bool resolved = false;
		Error unit_err = ERR_DOES_NOT_EXIST;
		auto try_bridge = [&](QualificationBridge *bridge, uint32_t bridge_slot) -> bool {
			if (!bridge || bridge->library != attachment->library || bridge->device != attachment->device || bridge->epoch != attachment->epoch) {
				return false;
			}
			QualificationBridge::NativeUnit *child = bridge->find_unit_by_serial_locked(b.unit.handle_serial);
			if (!child) {
				return false;
			}
			attachment->cached_bridge_slot = bridge_slot;
			const auto &stored = child->backing;
			RenderingDevice::Shader *shader = rd->shader_owner.get_or_null(RID::from_uint64(stored.shader_rid));
			RenderingDevice::ComputePipeline *pipeline = rd->compute_pipeline_owner.get_or_null(RID::from_uint64(stored.pipeline_rid));
			if (child->creating || child->retiring || child->acknowledged || child->maintenance_error != OK ||
					!legacy_abi_valid(stored.abi) || stored.unit.registry_instance != instance ||
					stored.unit.handle_serial != child->serial || stored.shader_rid != b.shader_rid ||
					stored.pipeline_rid != b.pipeline_rid || stored.shader_serial != b.shader_serial ||
					stored.pipeline_serial != b.pipeline_serial || stored.effective_flags != b.effective_flags ||
					stored.phase != b.phase || stored.event_seq != b.event_seq ||
					child->origin.library_generation != attachment->library_generation ||
					!shader || !shader->driver_id || !pipeline || !pipeline->driver_id ||
					pipeline->shader.get_id() != stored.shader_rid || pipeline->shader_driver_id != shader->driver_id ||
					shader->qualification_return != &child->shader || pipeline->qualification_return != &child->pipeline ||
					child->shader.use_closed.load(std::memory_order_acquire) ||
					child->pipeline.use_closed.load(std::memory_order_acquire) ||
					child->shader.enqueued || child->pipeline.enqueued ||
					child->shader.free_event || child->pipeline.free_event) {
				unit_err = ERR_INVALID_DATA;
				return true;
			}
			ResolvedSlot &rs = resolved_slots[item.resource_slot];
			rs.kind = SlotKind::UNIT;
			rs.primary_rid = stored.pipeline_rid;
			rs.secondary_rid = stored.shader_rid;
			rs.backing_serial = child->shader.serial;
			rs.phys = &child->shader;
			rs.pipeline = pipeline;
			rs.shader = shader;
			wave->qual_pipeline_rids.push_back(RID::from_uint64(stored.pipeline_rid));
			resolved = true;
			unit_err = OK;
			return true;
		};
		const uint32_t cached_slot = attachment->cached_bridge_slot;
		if (!(cached_slot < RECORD_CAPACITY && try_bridge(qualification_bridges[cached_slot], cached_slot))) {
			for (uint32_t bi = 0; bi < RECORD_CAPACITY; ++bi) {
				if (bi != cached_slot && try_bridge(qualification_bridges[bi], bi)) {
					break;
				}
			}
		}
		if (!resolved || unit_err != OK) {
			cleanup_wave_on_error();
			return fail(1u, wave_result(unit_err, 16u));
		}
	}

	// Stage 2: Resolve storages.
	for (uint32_t i = 0; i < p_input->storage_count; ++i) {
		const AngeProductionStorageImportItemV1 &item = p_input->storages[i];
		const GDExtensionStorageBackingV1 &b = item.backing;
		if (item.reserved || !legacy_abi_valid(b.abi) || b.state != 1u || b.native_error != OK) {
			cleanup_wave_on_error();
			return fail(2u, wave_result(ERR_INVALID_DATA, 16u));
		}
		if (b.backing.handle_serial != 0ull) {
			if (b.backing.registry_instance != instance) {
				cleanup_wave_on_error();
				return fail(2u, wave_result(ERR_INVALID_DATA, 16u));
			}
			bool resolved = false;
			Error st_err = ERR_DOES_NOT_EXIST;
			auto try_bridge = [&](QualificationBridge *bridge, uint32_t bridge_slot) -> bool {
				if (!bridge || bridge->library != attachment->library || bridge->device != attachment->device || bridge->epoch != attachment->epoch) {
					return false;
				}
				auto *child = bridge->find_storage_by_serial_locked(b.backing.handle_serial);
				if (!child) {
					return false;
				}
				attachment->cached_bridge_slot = bridge_slot;
				const auto &stored = child->backing;
				RenderingDevice::Buffer *buffer = rd->storage_buffer_owner.get_or_null(RID::from_uint64(stored.rid));
				if (child->creating || child->retiring || child->acknowledged || child->maintenance_error != OK ||
						!legacy_abi_valid(stored.abi) || stored.state != 1u || stored.native_error != OK ||
						stored.backing.registry_instance != instance || stored.backing.handle_serial != child->serial ||
						stored.rid != b.rid || stored.backing_serial != b.backing_serial ||
						stored.byte_size != b.byte_size || stored.usage_bits != b.usage_bits ||
						!buffer || !buffer->driver_id || !buffer->draw_tracker ||
						buffer->qualification_return != &child->physical ||
						buffer->backing_serial != stored.backing_serial || buffer->size != stored.byte_size ||
						buffer->native_immutable_retire_requested || buffer->transfer_worker_index >= 0 ||
						child->physical.use_closed.load(std::memory_order_acquire) ||
						child->physical.enqueued || child->physical.free_event) {
					st_err = ERR_INVALID_DATA;
					return true;
				}
				ResolvedSlot &rs = resolved_slots[item.resource_slot];
				rs.kind = SlotKind::STORAGE;
				rs.primary_rid = stored.rid;
				rs.backing_serial = stored.backing_serial;
				rs.byte_size = stored.byte_size;
				rs.phys = &child->physical;
				rs.buffer = buffer;
				wave->qual_storage_rids.push_back(RID::from_uint64(stored.rid));
				resolved = true;
				st_err = OK;
				return true;
			};
			const uint32_t cached_slot = attachment->cached_bridge_slot;
			if (!(cached_slot < RECORD_CAPACITY && try_bridge(qualification_bridges[cached_slot], cached_slot))) {
				for (uint32_t bi = 0; bi < RECORD_CAPACITY; ++bi) {
					if (bi != cached_slot && try_bridge(qualification_bridges[bi], bi)) {
						break;
					}
				}
			}
			if (!resolved || st_err != OK) {
				cleanup_wave_on_error();
				return fail(2u, wave_result(st_err, 16u));
			}
		} else if (b.rid != 0ull) {
			const RID rid = RID::from_uint64(b.rid);
			RenderingDevice::Buffer *buffer = rd->storage_buffer_owner.get_or_null(rid);
			if (!buffer || !buffer->driver_id || buffer->native_immutable_retire_requested ||
					buffer->transfer_worker_index >= 0 || buffer->size < b.byte_size) {
				cleanup_wave_on_error();
				return fail(2u, wave_result(ERR_INVALID_DATA, 16u));
			}
			if (!buffer->draw_tracker) {
				if (!rd->_buffer_make_mutable(buffer, rid) || !buffer->draw_tracker) {
					cleanup_wave_on_error();
					return fail(2u, wave_result(ERR_UNAVAILABLE, 16u));
				}
			}
			ResolvedSlot &rs = resolved_slots[item.resource_slot];
			rs.kind = SlotKind::STORAGE;
			rs.primary_rid = b.rid;
			rs.backing_serial = buffer->backing_serial ? buffer->backing_serial : WAVE_PERSISTENT_SET_EXTERNAL_SERIAL;
			rs.byte_size = buffer->size;
			rs.phys = nullptr;
			rs.buffer = buffer;
			wave->external_storage_rids.push_back(rid);
		} else {
			cleanup_wave_on_error();
			return fail(2u, wave_result(ERR_INVALID_DATA, 16u));
		}
	}

	// Stage 3: Resolve or create & pin UniformSets.
	for (uint32_t i = 0; i < p_input->set_count; ++i) {
		const AngeProductionSetCreateItemV1 &item = p_input->sets[i];
		if (item.reserved || !item.binding_count || item.first_binding > p_input->set_binding_count ||
				item.binding_count > p_input->set_binding_count - item.first_binding ||
				item.unit_slot >= resolved_slots.size() || resolved_slots[item.unit_slot].kind != SlotKind::UNIT) {
			cleanup_wave_on_error();
			return fail(3u, wave_result(ERR_INVALID_DATA, 16u));
		}
		const ResolvedSlot &unit_rs = resolved_slots[item.unit_slot];
		const RenderingDevice::Shader *shader = unit_rs.shader;
		if (!shader || item.shader_set >= uint32_t(shader->uniform_sets.size())) {
			cleanup_wave_on_error();
			return fail(3u, wave_result(ERR_INVALID_DATA, 16u));
		}
		const GDExtensionProductionSetBindingV1 *bindings = p_input->set_bindings + item.first_binding;
		const uint32_t b_cnt = item.binding_count;

		// Detect special Set-1 sentinels (SceneDepth / CurveLUT / RecordRing).
		bool has_special = false;
		bool has_scene_depth = false;
		for (uint32_t b = 0; b < b_cnt; ++b) {
			const uint32_t rslot = bindings[b].resource_slot;
			if (is_scene_depth_snapshot_resource_slot(rslot)) {
				has_special = true;
				has_scene_depth = true;
			} else if (rslot == CURVE_LUT_READONLY_RESOURCE_SLOT ||
					rslot == RECORD_RING_STATS_RESOURCE_SLOT ||
					rslot == RECORD_RING_PAYLOAD_RESOURCE_SLOT) {
				has_special = true;
			}
		}

		PersistentSetKey key;
		key.shader_rid = unit_rs.secondary_rid;
		key.shader_serial = unit_rs.backing_serial;
		key.shader_set = item.shader_set;

		LocalVector<RenderingDevice::Uniform> create_uniforms;
		LocalVector<QualificationPhysicalReturn *> create_deps;
		LocalVector<uint64_t> create_external_rids;
		create_deps.push_back(unit_rs.phys);
		bool can_create_on_miss = !has_scene_depth;

		if (!has_special) {
			if (uint32_t(shader->uniform_sets[item.shader_set].size()) != b_cnt) {
				cleanup_wave_on_error();
				return fail(3u, wave_result(ERR_INVALID_DATA, 16u));
			}
			PersistentSetBindingKey *kb = key.prepare_bindings(b_cnt);
			create_uniforms.resize(b_cnt);
			for (uint32_t b = 0; b < b_cnt; ++b) {
				const auto &bd = bindings[b];
				if (!production_dto_valid(bd) || bd.set != item.shader_set || bd.array_element || bd.offset ||
						bd.resource_slot >= resolved_slots.size() ||
						resolved_slots[bd.resource_slot].kind != SlotKind::STORAGE ||
						(b > 0u && bindings[b - 1u].binding >= bd.binding)) {
					cleanup_wave_on_error();
					return fail(3u, wave_result(ERR_INVALID_DATA, 16u));
				}
				const ResolvedSlot &st_rs = resolved_slots[bd.resource_slot];
				kb[b] = { bd.binding, st_rs.primary_rid, st_rs.backing_serial };
				create_uniforms[b] = RenderingDevice::Uniform(RenderingDevice::UNIFORM_TYPE_STORAGE_BUFFER, int(bd.binding), RID::from_uint64(st_rs.primary_rid));
				if (st_rs.phys) {
					if (!create_deps.has(st_rs.phys)) {
						create_deps.push_back(st_rs.phys);
					}
				} else {
					create_external_rids.push_back(st_rs.primary_rid);
				}
			}
		} else {
			// Special Set-1: expand sentinel bindings into the exact PersistentSetKey format used by production_owned.cpp.
			if (item.shader_set != 1u) {
				cleanup_wave_on_error();
				return fail(3u, wave_result(ERR_INVALID_DATA, 16u));
			}
			const uint64_t lut_zero_rid = attachment->cached_curve_lut_zero_rid;
			const uint64_t ring_stats_rid = attachment->cached_ring_stats_rid;
			const uint64_t ring_payload_rid = attachment->cached_ring_payload_rid;
			LocalVector<PersistentSetBindingKey> expanded_keys;
			expanded_keys.reserve(b_cnt + 4u);
			uint32_t b_cursor = 0u;
			for (uint32_t b = 0; b < b_cnt; ++b) {
				const auto &bd = bindings[b];
				if (!production_dto_valid(bd) || bd.set != 1u) {
					cleanup_wave_on_error();
					return fail(3u, wave_result(ERR_INVALID_DATA, 16u));
				}
				if (is_scene_depth_snapshot_resource_slot(bd.resource_slot)) {
					const uint32_t stride = scene_depth_snapshot_slot_binding_stride(bd.resource_slot);
					for (uint32_t s = 0; s < stride; ++s) {
						expanded_keys.push_back({ b_cursor++, 0ull, WAVE_PERSISTENT_SET_EXTERNAL_SERIAL });
					}
				} else if (bd.resource_slot == CURVE_LUT_READONLY_RESOURCE_SLOT) {
					if (!lut_zero_rid) {
						cleanup_wave_on_error();
						return fail(31u, wave_result(ERR_UNAVAILABLE, 16u));
					}
					expanded_keys.push_back({ bd.binding, lut_zero_rid, WAVE_PERSISTENT_SET_IMMORTAL_SERIAL });
					create_uniforms.push_back(RenderingDevice::Uniform(RenderingDevice::UNIFORM_TYPE_STORAGE_BUFFER, int(bd.binding), RID::from_uint64(lut_zero_rid)));
					b_cursor = MAX(b_cursor, bd.binding + 1u);
				} else if (bd.resource_slot == RECORD_RING_STATS_RESOURCE_SLOT) {
					if (!ring_stats_rid) {
						cleanup_wave_on_error();
						return fail(32u, wave_result(ERR_UNAVAILABLE, 16u));
					}
					expanded_keys.push_back({ bd.binding, ring_stats_rid, WAVE_PERSISTENT_SET_IMMORTAL_SERIAL });
					create_uniforms.push_back(RenderingDevice::Uniform(RenderingDevice::UNIFORM_TYPE_STORAGE_BUFFER, int(bd.binding), RID::from_uint64(ring_stats_rid)));
					b_cursor = MAX(b_cursor, bd.binding + 1u);
				} else if (bd.resource_slot == RECORD_RING_PAYLOAD_RESOURCE_SLOT) {
					if (!ring_payload_rid) {
						cleanup_wave_on_error();
						return fail(33u, wave_result(ERR_UNAVAILABLE, 16u));
					}
					expanded_keys.push_back({ bd.binding, ring_payload_rid, WAVE_PERSISTENT_SET_IMMORTAL_SERIAL });
					create_uniforms.push_back(RenderingDevice::Uniform(RenderingDevice::UNIFORM_TYPE_STORAGE_BUFFER, int(bd.binding), RID::from_uint64(ring_payload_rid)));
					b_cursor = MAX(b_cursor, bd.binding + 1u);
				} else if (bd.resource_slot < resolved_slots.size() && resolved_slots[bd.resource_slot].kind == SlotKind::STORAGE) {
					const ResolvedSlot &st_rs = resolved_slots[bd.resource_slot];
					expanded_keys.push_back({ bd.binding, st_rs.primary_rid, st_rs.backing_serial });
					create_uniforms.push_back(RenderingDevice::Uniform(RenderingDevice::UNIFORM_TYPE_STORAGE_BUFFER, int(bd.binding), RID::from_uint64(st_rs.primary_rid)));
					if (st_rs.phys && !create_deps.has(st_rs.phys)) {
						create_deps.push_back(st_rs.phys);
					} else if (!st_rs.phys) {
						create_external_rids.push_back(st_rs.primary_rid);
					}
					b_cursor = MAX(b_cursor, bd.binding + 1u);
				} else {
					cleanup_wave_on_error();
					return fail(3u, wave_result(ERR_INVALID_DATA, 16u));
				}
			}
			PersistentSetBindingKey *kb = key.prepare_bindings(expanded_keys.size());
			for (uint32_t k = 0; k < expanded_keys.size(); ++k) {
				kb[k] = expanded_keys[k];
			}
			CompiledProductionWave::DynamicSetTemplate tmpl;
			tmpl.base_key = key;
			tmpl.shader_set = item.shader_set;
			tmpl.has_scene_depth = has_scene_depth;
			wave->dynamic_set_templates.insert(item.resource_slot, tmpl);
		}

		PersistentSetEntry *entry = nullptr;
		if (!has_scene_depth) {
			if (PersistentSetEntry **found = attachment->persistent_set_lookup.getptr(key)) {
				if (*found && !(*found)->evicted && !(*found)->physical.use_closed.load(std::memory_order_acquire)) {
					entry = *found;
				}
			}
		}
		// SceneDepth sets always route through shared_depth_leases below -> O(1) persistent_set_lookup
		// so their DepthSnapshotGeneration stays actively leased until attachment close.

		if (!entry) {
			if (!can_create_on_miss && has_scene_depth) {
				// Acquire live DepthReadLease(s) and build the SceneDepth Set-1 directly (matching gdextension_production_owned.cpp).
				struct WaveSdSpec {
					uint64_t viewport_rid = 0ull;
					float slab_m = 0.50f;
					float jump_m = 0.50f;
					uint32_t base_binding = 0u;
					bool want_normal = false;
				};
				WaveSdSpec sd_specs[MAX_SCENE_DEPTH_SET1_PAIRS];
				uint32_t sd_count = 0u;
				uint32_t sd_exp = 0u;
				bool sd_ok = true;
				for (uint32_t b = 0; b < b_cnt; ++b) {
					const auto &bd = bindings[b];
					if (!is_scene_depth_snapshot_resource_slot(bd.resource_slot)) {
						break;
					}
					if (sd_count >= MAX_SCENE_DEPTH_SET1_PAIRS ||
							!decode_scene_depth_pair_params(bd.bytes, sd_specs[sd_count].slab_m, sd_specs[sd_count].jump_m)) {
						sd_ok = false;
						break;
					}
					sd_specs[sd_count].viewport_rid = bd.offset;
					sd_specs[sd_count].base_binding = sd_exp;
					sd_specs[sd_count].want_normal = (bd.resource_slot == SCENE_DEPTH_SNAPSHOT_TRIPLE_RESOURCE_SLOT);
					sd_exp += sd_specs[sd_count].want_normal ? 3u : 2u;
					++sd_count;
				}
				Ref<RendererRD::ParticlesCollisionSceneRD::DepthReadLease> acq_leases[MAX_SCENE_DEPTH_SET1_PAIRS];
				bool newly_acquired[MAX_SCENE_DEPTH_SET1_PAIRS] = {};
				RID acq_meta[MAX_SCENE_DEPTH_SET1_PAIRS];
				RID acq_depth[MAX_SCENE_DEPTH_SET1_PAIRS];
				RID acq_normal[MAX_SCENE_DEPTH_SET1_PAIRS];
				Error acq_err = (sd_ok && sd_count > 0u) ? OK : ERR_INVALID_DATA;
				RendererRD::ParticlesCollisionSceneRD *cs = nullptr;
				const uint64_t saved_att_serial = attachment->serial;
				if (acq_err == OK) {
					// Reuse deduplicated shared DepthReadLeases from attachment->resident_waves when already acquired.
					bool all_cached_leases = true;
					for (uint32_t d = 0; d < sd_count; ++d) {
						const uint64_t lease_key = (sd_specs[d].viewport_rid << 1) | (sd_specs[d].want_normal ? 1ull : 0ull);
						if (attachment->resident_waves) {
							if (Ref<RendererRD::ParticlesCollisionSceneRD::DepthReadLease> *cached = attachment->resident_waves->shared_depth_leases.getptr(lease_key)) {
								if (cached->is_valid()) {
									acq_leases[d] = *cached;
									if (sd_specs[d].want_normal) {
										const Ref<RendererRD::ParticlesCollisionSceneRD::DepthSnapshotGeneration> gen = acq_leases[d]->get_generation();
										if (gen.is_null() || gen->normal_texture.is_null()) {
											all_cached_leases = false;
										}
									}
									continue;
								}
							}
						}
						all_cached_leases = false;
					}
					const bool need_unlock = !all_cached_leases;
					if (need_unlock) {
						unlock_mutex_for_call();
						rd->_thread_safe_.unlock();
					}
					cs = RendererRD::ParticlesCollisionSceneRD::get_for_device(rd);
					if (!cs || !cs->is_initialized()) {
						acq_err = ERR_UNAVAILABLE;
					} else {
						for (uint32_t d = 0; d < sd_count; ++d) {
							if (acq_leases[d].is_null()) {
								GDExtensionSceneOpaque32V1 tok = {};
								acq_err = cs->acquire_depth_snapshot_read_lease(
										RID::from_uint64(sd_specs[d].viewport_rid),
										sd_specs[d].slab_m,
										sd_specs[d].jump_m,
										acq_leases[d],
										tok,
										nullptr,
										sd_specs[d].want_normal);
								if (acq_err != OK || acq_leases[d].is_null()) {
									if (acq_err == OK) {
										acq_err = ERR_CANT_CREATE;
									}
									break;
								}
								newly_acquired[d] = true;
							}
							const Ref<RendererRD::ParticlesCollisionSceneRD::DepthSnapshotGeneration> gen = acq_leases[d]->get_generation();
							if (gen.is_null() || gen->meta_buffer.is_null() || gen->depth_texture.is_null() || !rd->texture_is_valid(gen->depth_texture)) {
								acq_err = ERR_CANT_CREATE;
								break;
							}
							acq_meta[d] = gen->meta_buffer;
							acq_depth[d] = gen->depth_texture;
							if (sd_specs[d].want_normal) {
								acq_normal[d] = cs->get_depth_snapshot_normal_texture(gen);
								if (acq_normal[d].is_null()) {
									acq_err = ERR_CANT_CREATE;
									break;
								}
							}
						}
						if (acq_err != OK) {
							for (uint32_t d = 0; d < sd_count; ++d) {
								if (newly_acquired[d] && acq_leases[d].is_valid()) {
									(void)cs->release_depth_snapshot_read_lease(acq_leases[d]);
									acq_leases[d].unref();
									newly_acquired[d] = false;
								}
							}
						}
					}
					if (need_unlock) {
						rd->_thread_safe_.lock();
						relock_mutex_after_call();
					}
				}
				ProductionAttachment *rechecked_sd = nullptr;
				RenderingDevice *rechecked_sd_rd = nullptr;
				bool sd_att_ok = (production_attachment_locked(p_input->attachment, true, rechecked_sd, rechecked_sd_rd) == OK &&
						rechecked_sd == attachment && rechecked_sd_rd == rd && attachment->serial == saved_att_serial);
				const bool sd_recheck_ok = (sd_att_ok &&
						!production_attachment_is_closing_locked(*attachment, rd) &&
						revalidate_wave_compile_resources_locked());
				if (acq_err != OK || !sd_recheck_ok) {
					bool need_lease_unlock = false;
					for (uint32_t d = 0; d < sd_count; ++d) {
						if ((newly_acquired[d] || !sd_att_ok) && acq_leases[d].is_valid()) {
							need_lease_unlock = true;
							break;
						}
					}
					if (need_lease_unlock) {
						unlock_mutex_for_call();
						rd->_thread_safe_.unlock();
						for (uint32_t d = 0; d < sd_count; ++d) {
							if (newly_acquired[d] && acq_leases[d].is_valid()) {
								if (cs) {
									(void)cs->release_depth_snapshot_read_lease(acq_leases[d]);
								} else {
									acq_leases[d].unref();
								}
								newly_acquired[d] = false;
							} else if (acq_leases[d].is_valid()) {
								acq_leases[d].unref();
							}
						}
						rd->_thread_safe_.lock();
						relock_mutex_after_call();
						rechecked_sd = nullptr;
						rechecked_sd_rd = nullptr;
						sd_att_ok = (production_attachment_locked(p_input->attachment, true, rechecked_sd, rechecked_sd_rd) == OK &&
								rechecked_sd == attachment && rechecked_sd_rd == rd && attachment->serial == saved_att_serial);
					}
					cleanup_wave_on_error(sd_att_ok);
					return fail(acq_err != OK ? 37u : 38u, wave_result(acq_err != OK ? acq_err : ERR_BUSY, 16u));
				}
				if (!attachment->resident_waves) {
					attachment->resident_waves = memnew(ResidentWavePool);
				}
				LocalVector<RenderingDevice::Uniform> sd_full_uniforms;
				sd_full_uniforms.reserve(sd_exp + create_uniforms.size());
				PersistentSetBindingKey *kb_mut = const_cast<PersistentSetBindingKey *>(key.data());
				for (uint32_t d = 0; d < sd_count; ++d) {
					const uint32_t base = sd_specs[d].base_binding;
					kb_mut[base + 0u] = { base + 0u, acq_meta[d].get_id(), WAVE_PERSISTENT_SET_EXTERNAL_SERIAL };
					kb_mut[base + 1u] = { base + 1u, acq_depth[d].get_id(), WAVE_PERSISTENT_SET_EXTERNAL_SERIAL };
					create_external_rids.push_back(acq_meta[d].get_id());
					create_external_rids.push_back(acq_depth[d].get_id());
					sd_full_uniforms.push_back(RenderingDevice::Uniform(RenderingDevice::UNIFORM_TYPE_STORAGE_BUFFER, int(base + 0u), acq_meta[d]));
					sd_full_uniforms.push_back(RenderingDevice::Uniform(RenderingDevice::UNIFORM_TYPE_TEXTURE, int(base + 1u), acq_depth[d]));
					if (sd_specs[d].want_normal) {
						kb_mut[base + 2u] = { base + 2u, acq_normal[d].get_id(), WAVE_PERSISTENT_SET_EXTERNAL_SERIAL };
						create_external_rids.push_back(acq_normal[d].get_id());
						sd_full_uniforms.push_back(RenderingDevice::Uniform(RenderingDevice::UNIFORM_TYPE_TEXTURE, int(base + 2u), acq_normal[d]));
					}
					const uint64_t lease_key = (sd_specs[d].viewport_rid << 1) | (sd_specs[d].want_normal ? 1ull : 0ull);
					if (!attachment->resident_waves->shared_depth_leases.has(lease_key)) {
						attachment->resident_waves->shared_depth_leases.insert(lease_key, acq_leases[d]);
						newly_acquired[d] = false;
					} else if (newly_acquired[d] && acq_leases[d].is_valid()) {
						// Retain on the wave so its generation remains leased and ~DepthReadLease() never runs under lock.
						wave->scene_depth_leases.push_back(acq_leases[d]);
						newly_acquired[d] = false;
					}
				}
				for (uint32_t ui = 0; ui < create_uniforms.size(); ++ui) {
					sd_full_uniforms.push_back(create_uniforms[ui]);
				}
				create_uniforms = std::move(sd_full_uniforms);
				key.cached_hash64 = 0ull;
				if (PersistentSetEntry **found_sd = attachment->persistent_set_lookup.getptr(key)) {
					if (*found_sd && !(*found_sd)->evicted && !(*found_sd)->physical.use_closed.load(std::memory_order_acquire)) {
						entry = *found_sd;
					}
				}
				can_create_on_miss = true;
			}
		}

		if (!entry) {
			if (!can_create_on_miss || create_uniforms.is_empty() ||
					uint32_t(shader->uniform_sets[item.shader_set].size()) != create_uniforms.size()) {
				const uint32_t sub = !can_create_on_miss ? 34u : (create_uniforms.is_empty() ? 35u : 36u);
				cleanup_wave_on_error();
				return fail(sub, wave_result(ERR_UNAVAILABLE, 16u));
			}
			if (production_serials.exhausted || production_serials.next > UINT64_MAX - 2u) {
				cleanup_wave_on_error();
				return fail(3u, wave_result(ERR_OUT_OF_MEMORY, 16u));
			}
			entry = memnew(PersistentSetEntry);
			production_serials.take(entry->serial);
			production_serials.take(entry->physical.serial);
			entry->physical.bridge = attachment->serial;
			entry->physical.child = entry->serial;
			entry->key = key;
			entry->dependencies = create_deps;
			entry->external_rids = create_external_rids;
			if (!rd->_qualification_reserve_free_event(&entry->physical)) {
				memdelete(entry);
				cleanup_wave_on_error();
				return fail(3u, wave_result(ERR_BUSY, 16u));
			}
			const uint64_t saved_att_serial = attachment->serial;
			unlock_mutex_for_call();
			if (unlikely(rd->_recording_error() == ERR_BUSY &&
						rd->_recording_fatal_error() == OK &&
						!rd->frame_wait_native_code_valid.load(std::memory_order_acquire) &&
						!rd->frame_wait_draining.load(std::memory_order_acquire) &&
						!rd->draw_list.active && !rd->compute_list.active && !rd->raytracing_list.active &&
						!rd->production_recording_request)) {
				(void)rd->_ensure_recording_ready();
			}
			const RID rid = rd->_uniform_set_create_qualification(
					VectorView(create_uniforms.ptr(), create_uniforms.size()),
					RID::from_uint64(unit_rs.secondary_rid),
					item.shader_set,
					false,
					&entry->physical,
					&create_deps,
					nullptr,
					nullptr);
			relock_mutex_after_call();
			// Re-verify attachment and physical epoch after temporary Registry unlock.
			ProductionAttachment *rechecked = nullptr;
			RenderingDevice *rechecked_rd = nullptr;
			const bool recheck_ok = (production_attachment_locked(p_input->attachment, true, rechecked, rechecked_rd) == OK &&
					rechecked == attachment && rechecked_rd == rd && attachment->serial == saved_att_serial);
			if (rid.is_null()) {
				rd->_qualification_release_free_event(&entry->physical);
				memdelete(entry);
				cleanup_wave_on_error(recheck_ok);
				return fail(3u, wave_result(ERR_CANT_CREATE, 16u));
			}
			if (!recheck_ok || production_attachment_is_closing_locked(*attachment, rd) ||
					!revalidate_wave_compile_resources_locked()) {
				entry->rid = rid;
				entry->physical.rid = rid.get_id();
				if (recheck_ok) {
					// Hand off to normal persistent-set reaper so entry->physical stays alive until GPU disposal completes.
					attachment->persistent_set_push_live(entry);
					production_persistent_set_index_deps_locked(*attachment, *entry);
					attachment->persistent_set_mark_evicted(entry);
					cleanup_wave_on_error(true);
				} else {
					// Attachment was already closed; clear wave without touching attachment.
					cleanup_wave_on_error(false);
				}
				return fail(3u, wave_result(ERR_BUSY, 16u));
			}
			entry->rid = rid;
			entry->physical.rid = rid.get_id();
			fill_persistent_set_meta(entry, rd->uniform_set_owner.get_or_null(rid));
			entry->last_used_tick = ++attachment->persistent_set_tick;
			attachment->persistent_set_push_live(entry);
			production_persistent_set_index_deps_locked(*attachment, *entry);
			if (!attachment->persistent_set_lookup.has(entry->key)) {
				attachment->persistent_set_lookup.insert(entry->key, entry);
				attachment->persistent_set_lru_touch(entry);
				production_persistent_sets_evict_lru_locked(*attachment);
			} else {
				attachment->persistent_set_mark_evicted(entry);
				cleanup_wave_on_error();
				return fail(3u, wave_result(ERR_BUSY, 16u));
			}
		}

		RenderingDevice::UniformSet *us = rd->uniform_set_owner.get_or_null(entry->rid);
		if (!us || !us->driver_id || !us->shared_textures_to_update.is_empty() || !us->pending_clear_textures.is_empty()) {
			cleanup_wave_on_error();
			return fail(3u, wave_result(ERR_INVALID_DATA, 16u));
		}
		fill_persistent_set_meta(entry, us);
		++entry->pin_count;
		wave->pinned_set_serials.push_back(entry->serial);
		attachment->persistent_set_lru_touch(entry);

		ResolvedSlot &rs = resolved_slots[item.resource_slot];
		rs.kind = SlotKind::SET;
		rs.primary_rid = entry->rid.get_id();
		rs.backing_serial = entry->serial;
		rs.unit_slot = item.unit_slot;
		rs.shader_set = item.shader_set;
		rs.uniform_set = us;
		rs.set_entry = entry;
	}

	const uint32_t bank_count = wave->dual_parity ? 2u : 1u;

	// Stage 4: Pre-build FrameParamRing scatter copies per parity bank.
	for (uint32_t i = 0; i < p_input->scatter_copy_count; ++i) {
		const AngeProductionWaveScatterCopyItemV1 &sc = p_input->scatter_copies[i];
		if (sc.byte_size == 0u) {
			continue;
		}
		if (sc.dst_resource_slot >= resolved_slots.size() ||
				resolved_slots[sc.dst_resource_slot].kind != SlotKind::STORAGE ||
				sc.src_slab_offset > wave->param_slab_bytes ||
				sc.byte_size > wave->param_slab_bytes - sc.src_slab_offset) {
			cleanup_wave_on_error();
			return fail(4u, wave_result(ERR_INVALID_DATA, 16u));
		}
		const ResolvedSlot &dst_rs = resolved_slots[sc.dst_resource_slot];
		if (sc.dst_byte_offset > dst_rs.byte_size || uint64_t(sc.byte_size) > dst_rs.byte_size - sc.dst_byte_offset) {
			cleanup_wave_on_error();
			return fail(4u, wave_result(ERR_INVALID_DATA, 16u));
		}
		const uint32_t mask = sc.parity_mask ? sc.parity_mask : 3u;
		for (uint32_t b = 0; b < bank_count; ++b) {
			if ((mask & (1u << b)) == 0u) {
				continue;
			}
			CompiledProductionWave::BankPlan &bank = wave->banks[b];
			bank.scatter_copies.push_back({ sc.src_slab_offset, sc.byte_size, sc.dst_byte_offset, dst_rs.buffer->driver_id });
			push_unique_tracker(bank.upload_dst_trackers, dst_rs.buffer->draw_tracker);
		}
	}

	// Stage 5: Pre-bake RDG compute instruction stream per parity bank.
	for (uint32_t b = 0; b < bank_count; ++b) {
		CompiledProductionWave::BankPlan &bank = wave->banks[b];
		bank.dispatch_push_locs.resize(p_input->dispatch_count);

		struct PendingDisp {
			uint32_t orig_index = 0;
			uint32_t level = 0;
			uint64_t pipeline_rid = 0;
		};
		LocalVector<PendingDisp> bank_disps;
		bank_disps.reserve(p_input->dispatch_count);
		bool need_auto_levels = false;

		for (uint32_t d_idx = 0; d_idx < p_input->dispatch_count; ++d_idx) {
			const AngeProductionWaveDispatchItemV1 &d = p_input->dispatches[d_idx];
			if (d.reserved) {
				cleanup_wave_on_error();
				return fail(5u, wave_result(ERR_INVALID_PARAMETER, 2u));
			}
			const uint32_t mask = d.parity_mask ? d.parity_mask : 3u;
			if ((mask & (1u << b)) == 0u) {
				continue;
			}
			if (d.unit_slot >= resolved_slots.size() || resolved_slots[d.unit_slot].kind != SlotKind::UNIT) {
				cleanup_wave_on_error();
				return fail(5u, wave_result(ERR_INVALID_DATA, 16u));
			}
			const ResolvedSlot &unit_rs = resolved_slots[d.unit_slot];
			if (d.set_count > 0u) {
				if (d.first_set_slot > resolved_slots.size() || d.set_count > resolved_slots.size() - d.first_set_slot) {
					cleanup_wave_on_error();
					return fail(5u, wave_result(ERR_INVALID_DATA, 16u));
				}
				for (uint32_t si = 0; si < d.set_count; ++si) {
					const ResolvedSlot &set_rs = resolved_slots[d.first_set_slot + si];
					if (set_rs.kind != SlotKind::SET || !set_rs.uniform_set || set_rs.unit_slot != d.unit_slot) {
						cleanup_wave_on_error();
						return fail(5u, wave_result(ERR_INVALID_DATA, 16u));
					}
				}
			}
			const bool is_indirect = (d.flags & ANGE_WAVE_DISPATCH_INDIRECT_V1) != 0u;
			if (is_indirect) {
				if (d.groups_x >= resolved_slots.size() || resolved_slots[d.groups_x].kind != SlotKind::STORAGE) {
					cleanup_wave_on_error();
					return fail(5u, wave_result(ERR_INVALID_DATA, 16u));
				}
				const ResolvedSlot &ind_rs = resolved_slots[d.groups_x];
				if (uint64_t(d.groups_y) + 12ull > ind_rs.byte_size) {
					cleanup_wave_on_error();
					return fail(5u, wave_result(ERR_INVALID_DATA, 16u));
				}
			} else if (d.groups_x == 0u || d.groups_y == 0u || d.groups_z == 0u) {
				continue;
			}
			if (d.push_bytes > 0u) {
				if ((d.push_bytes & 3u) != 0u || d.push_bytes > unit_rs.pipeline->push_constant_size) {
					cleanup_wave_on_error();
					return fail(5u, wave_result(ERR_INVALID_DATA, 16u));
				}
				if (d.push_blob_offset != UINT32_MAX &&
						(d.push_blob_offset > p_input->default_push_blob_bytes ||
								d.push_bytes > p_input->default_push_blob_bytes - d.push_blob_offset)) {
					cleanup_wave_on_error();
					return fail(5u, wave_result(ERR_INVALID_DATA, 16u));
				}
			}
			if (d.wave_level == UINT32_MAX) {
				need_auto_levels = true;
			}
			bank_disps.push_back({ d_idx, d.wave_level, unit_rs.primary_rid });
		}

		if (need_auto_levels && !bank_disps.is_empty()) {
			HashMap<RDG::ResourceTracker *, uint32_t> last_write_level;
			HashMap<RDG::ResourceTracker *, uint32_t> last_read_level;
			for (uint32_t k = 0; k < bank_disps.size(); ++k) {
				const AngeProductionWaveDispatchItemV1 &d = p_input->dispatches[bank_disps[k].orig_index];
				uint32_t lvl = 0u;
				auto check_tracker = [&](RDG::ResourceTracker *p_trk, RDG::ResourceUsage p_usage) {
					if (!p_trk) {
						return;
					}
					if (uint32_t *w_lvl = last_write_level.getptr(p_trk)) {
						lvl = MAX(lvl, *w_lvl + 1u);
					}
					if (usage_is_write(p_usage)) {
						if (uint32_t *r_lvl = last_read_level.getptr(p_trk)) {
							lvl = MAX(lvl, *r_lvl + 1u);
						}
					}
				};
				for (uint32_t si = 0; si < d.set_count; ++si) {
					const RenderingDevice::UniformSet *us = resolved_slots[d.first_set_slot + si].uniform_set;
					for (int ti = 0; ti < us->draw_trackers.size(); ++ti) {
						check_tracker(us->draw_trackers[ti], us->draw_trackers_usage[ti]);
					}
				}
				if ((d.flags & ANGE_WAVE_DISPATCH_INDIRECT_V1) != 0u) {
					check_tracker(resolved_slots[d.groups_x].buffer->draw_tracker, RDG::RESOURCE_USAGE_INDIRECT_BUFFER_READ);
				}
				bank_disps[k].level = lvl;
				auto record_tracker = [&](RDG::ResourceTracker *p_trk, RDG::ResourceUsage p_usage) {
					if (!p_trk) {
						return;
					}
					if (usage_is_write(p_usage)) {
						uint32_t *w_lvl = last_write_level.getptr(p_trk);
						if (!w_lvl || lvl > *w_lvl) {
							last_write_level.insert(p_trk, lvl);
						}
					} else {
						uint32_t *r_lvl = last_read_level.getptr(p_trk);
						if (!r_lvl || lvl > *r_lvl) {
							last_read_level.insert(p_trk, lvl);
						}
					}
				};
				for (uint32_t si = 0; si < d.set_count; ++si) {
					const RenderingDevice::UniformSet *us = resolved_slots[d.first_set_slot + si].uniform_set;
					for (int ti = 0; ti < us->draw_trackers.size(); ++ti) {
						record_tracker(us->draw_trackers[ti], us->draw_trackers_usage[ti]);
					}
				}
				if ((d.flags & ANGE_WAVE_DISPATCH_INDIRECT_V1) != 0u) {
					record_tracker(resolved_slots[d.groups_x].buffer->draw_tracker, RDG::RESOURCE_USAGE_INDIRECT_BUFFER_READ);
				}
			}
		}

		// Stable sort by (wave_level, pipeline_rid) so independent sibling dispatches share 1 pipeline bind.
		std::stable_sort(bank_disps.ptr(), bank_disps.ptr() + bank_disps.size(), [](const PendingDisp &a, const PendingDisp &c) {
			if (a.level != c.level) {
				return a.level < c.level;
			}
			return a.pipeline_rid < c.pipeline_rid;
		});

		bank.compute_list.instructions.reserve(bank_disps.size() * 192u);
		uint32_t prev_level = UINT32_MAX;
		RDD::PipelineID last_pipeline;
		for (uint32_t k = 0; k < bank_disps.size(); ++k) {
			const PendingDisp &pd = bank_disps[k];
			const AngeProductionWaveDispatchItemV1 &d = p_input->dispatches[pd.orig_index];
			const ResolvedSlot &unit_rs = resolved_slots[d.unit_slot];
			const RenderingDevice::ComputePipeline *pipe = unit_rs.pipeline;

			if (prev_level != UINT32_MAX && pd.level != prev_level) {
				bank.compute_list.emit_memory_barrier();
				++bank.barrier_count;
			}
			prev_level = pd.level;

			if (pipe->driver_id != last_pipeline) {
				bank.compute_list.emit_bind_pipeline(pipe->driver_id);
				last_pipeline = pipe->driver_id;
			}

			// Emit uniform sets grouped into contiguous shader_set runs.
			uint32_t si = 0u;
			while (si < d.set_count) {
				const uint32_t run_first_slot = d.first_set_slot + si;
				const uint32_t run_first_shader_set = resolved_slots[run_first_slot].shader_set;
				uint32_t run_len = 1u;
				while (si + run_len < d.set_count &&
						resolved_slots[d.first_set_slot + si + run_len].shader_set == run_first_shader_set + run_len) {
					++run_len;
				}
				LocalVector<RDD::UniformSetID> run_ids;
				run_ids.resize(run_len);
				for (uint32_t r = 0; r < run_len; ++r) {
					const ResolvedSlot &set_rs = resolved_slots[run_first_slot + r];
					run_ids[r] = set_rs.uniform_set->driver_id;
					for (int ti = 0; ti < set_rs.uniform_set->draw_trackers.size(); ++ti) {
						bank.compute_list.add_usage(set_rs.uniform_set->draw_trackers[ti], set_rs.uniform_set->draw_trackers_usage[ti]);
					}
				}
				const uint32_t ids_base_off = bank.compute_list.emit_bind_uniform_sets_static(
						pipe->shader_driver_id,
						VectorView(run_ids.ptr(), run_ids.size()),
						run_first_shader_set,
						run_len);
				for (uint32_t r = 0; r < run_len; ++r) {
					const uint32_t compiled_set_slot = run_first_slot + r;
					const uint32_t id_byte_off = ids_base_off + r * uint32_t(sizeof(RDD::UniformSetID));
					bank.set_patch_offsets[compiled_set_slot].push_back(id_byte_off);
				}
				si += run_len;
			}

			if (d.push_bytes > 0u) {
				const uint8_t *push_src = (d.push_blob_offset != UINT32_MAX && p_input->default_push_blob)
						? (p_input->default_push_blob + d.push_blob_offset)
						: nullptr;
				const uint32_t push_off = bank.compute_list.emit_set_push_constant(pipe->shader_driver_id, push_src, d.push_bytes);
				bank.dispatch_push_locs[pd.orig_index] = { push_off, d.push_bytes };
			}

			if ((d.flags & ANGE_WAVE_DISPATCH_INDIRECT_V1) != 0u) {
				const ResolvedSlot &ind_rs = resolved_slots[d.groups_x];
				bank.compute_list.add_usage(ind_rs.buffer->draw_tracker, RDG::RESOURCE_USAGE_INDIRECT_BUFFER_READ);
				bank.compute_list.emit_dispatch_indirect(ind_rs.buffer->driver_id, d.groups_y);
			} else {
				bank.compute_list.emit_dispatch(d.groups_x, d.groups_y, d.groups_z);
			}
			++bank.dispatch_count;
		}
	}

	// Stage 6: Pre-build coalesced StatusRing gathers per parity bank.
	if (wave->status_ring_enabled) {
		for (uint32_t i = 0; i < p_input->status_gather_count; ++i) {
			const AngeProductionWaveStatusGatherItemV1 &g = p_input->status_gathers[i];
			if (g.src_resource_slot >= resolved_slots.size() ||
					resolved_slots[g.src_resource_slot].kind != SlotKind::STORAGE ||
					g.byte_size == 0u || g.byte_size > 256u ||
					g.dst_status_offset < uint32_t(sizeof(AngeWaveStatusHeaderV1)) ||
					g.dst_status_offset > wave->status_slot_logical_bytes ||
					g.byte_size > wave->status_slot_logical_bytes - g.dst_status_offset) {
				cleanup_wave_on_error();
				return fail(6u, wave_result(ERR_INVALID_DATA, 16u));
			}
			const ResolvedSlot &src_rs = resolved_slots[g.src_resource_slot];
			if (g.src_byte_offset > src_rs.byte_size || uint64_t(g.byte_size) > src_rs.byte_size - g.src_byte_offset) {
				cleanup_wave_on_error();
				return fail(6u, wave_result(ERR_INVALID_DATA, 16u));
			}
			const bool bank0 = (g.flags & ANGE_WAVE_STATUS_BANK0_V1) != 0u;
			const bool bank1 = (g.flags & ANGE_WAVE_STATUS_BANK1_V1) != 0u;
			const uint32_t bmask = (!bank0 && !bank1) ? 3u : ((bank0 ? 1u : 0u) | (bank1 ? 2u : 0u));
			const bool or_fault = (g.flags & ANGE_WAVE_STATUS_OR_FAULT_V1) != 0u;
			const uint32_t words = (g.byte_size + 3u) >> 2;
			for (uint32_t b = 0; b < bank_count; ++b) {
				if ((bmask & (1u << b)) == 0u) {
					continue;
				}
				CompiledProductionWave::BankPlan &bank = wave->banks[b];
				RDD::WaveStatusGatherDesc desc;
				desc.source = src_rs.buffer->driver_id;
				desc.src_byte_offset = g.src_byte_offset;
				desc.dst_byte_offset = g.dst_status_offset;
				desc.byte_size = g.byte_size;
				desc.or_fault = or_fault ? 1u : 0u;
				bank.status_gathers.push_back(desc);
				push_unique_tracker(bank.status_src_trackers, src_rs.buffer->draw_tracker);
				if (or_fault) {
					wave->shared_state->or_fault_ranges[b].push_back({ g.dst_status_offset, g.byte_size });
					// Note: v1 StatusGatherFlags only defines ANGE_WAVE_STATUS_OR_FAULT_V1 for both
					// fault and publication-gate words; bank_gate_count stays 0 so fault_count + gate_count
					// matches the exact combined OR-fault word count (keeping count_base_off and
					// fault_or_accumulator exact without a lockstep ABI flag change).
					wave->shared_state->bank_fault_count[b] += words;
				} else {
					wave->shared_state->bank_count_count[b] += words;
				}
			}
		}
	}

	// Stage 7: Allocate dedicated host-visible FrameParamRing and StatusRing buffers.
	if (wave->param_slot_stride > 0u) {
		const uint64_t total_param_bytes = uint64_t(wave->param_slot_stride) * uint64_t(wave->ring_depth);
		wave->param_ring_buf = rd->driver->buffer_create(
				total_param_bytes,
				RDD::BUFFER_USAGE_TRANSFER_FROM_BIT,
				RDD::MEMORY_ALLOCATION_TYPE_CPU,
				rd->frames_drawn);
		if (!wave->param_ring_buf.id) {
			cleanup_wave_on_error();
			return fail(7u, wave_result(ERR_CANT_CREATE, 16u));
		}
		wave->param_ring_mapped = rd->driver->buffer_map(wave->param_ring_buf);
		if (!wave->param_ring_mapped) {
			cleanup_wave_on_error();
			return fail(7u, wave_result(ERR_CANT_CREATE, 16u));
		}
		std::memset(wave->param_ring_mapped, 0, size_t(total_param_bytes));
	}

	if (wave->status_ring_enabled) {
		const uint64_t total_status_bytes = uint64_t(wave->status_slot_stride) * uint64_t(wave->ring_depth);
		wave->status_ring_buf = rd->driver->buffer_create(
				total_status_bytes,
				RDD::BUFFER_USAGE_TRANSFER_TO_BIT | RDD::BUFFER_USAGE_STORAGE_BIT,
				RDD::MEMORY_ALLOCATION_TYPE_CPU,
				rd->frames_drawn);
		if (!wave->status_ring_buf.id) {
			cleanup_wave_on_error();
			return fail(7u, wave_result(ERR_CANT_CREATE, 16u));
		}
		wave->status_ring_mapped = rd->driver->buffer_map(wave->status_ring_buf);
		if (!wave->status_ring_mapped) {
			cleanup_wave_on_error();
			return fail(7u, wave_result(ERR_CANT_CREATE, 16u));
		}
		std::memset(wave->status_ring_mapped, 0, size_t(total_status_bytes));
		wave->shared_state->mapped_status_base = wave->status_ring_mapped;
	}

	if (!attachment->resident_waves) {
		attachment->resident_waves = memnew(ResidentWavePool);
	}
	production_serials.take(wave->wave_serial);
	attachment->resident_waves->waves.insert(wave->wave_serial, wave);

	r_result->wave = { instance, wave->wave_serial };
	r_result->compiled_retained_physical_epoch = wave->compiled_retained_physical_epoch;
	r_result->compiled_device_epoch = wave->compiled_device_epoch;
	r_result->compiled_barrier_count = wave->banks[0].barrier_count;
	r_result->failed_stage = 0u;
	r_result->status = wave_result(OK);
	return r_result->status;
}

GDExtensionDeviceSessionResultV1 Registry::production_wave_execute_v1(
		const AngeProductionWaveExecuteInputV1 *p_input,
		AngeProductionWaveExecuteResultV1 *r_result) {
	if (!wave_aligned(r_result)) {
		return wave_result(ERR_INVALID_PARAMETER, 2u);
	}
	std::memset(r_result, 0, sizeof(*r_result));
	r_result->abi = { ANGE_PRODUCTION_WAVE_ABI_VERSION_V1, uint32_t(sizeof(AngeProductionWaveExecuteResultV1)), 0 };
	if (!wave_aligned(p_input) || !wave_abi_valid(p_input->abi, uint32_t(sizeof(AngeProductionWaveExecuteInputV1))) ||
			p_input->pad0 || p_input->pad1 || p_input->pad2 ||
			(p_input->push_patch_count && !wave_aligned(p_input->push_patches)) ||
			(p_input->set_override_count && !wave_aligned(p_input->set_overrides)) ||
			(p_input->param_slab_bytes && !p_input->param_slab)) {
		r_result->status = wave_result(ERR_INVALID_PARAMETER, 2u);
		return r_result->status;
	}
	if (p_input->wave.registry_instance != instance || p_input->wave.wave_serial == 0ull) {
		r_result->status = wave_result(ERR_DOES_NOT_EXIST, 16u);
		return r_result->status;
	}

	Lock lock(*this);
	ProductionAttachment *attachment = nullptr;
	CompiledProductionWave *wave = nullptr;
	for (uint32_t i = 0; i < RECORD_CAPACITY; ++i) {
		ProductionAttachment *cand = production_attachments[i];
		if (!cand || !cand->resident_waves) {
			continue;
		}
		if (CompiledProductionWave **found = cand->resident_waves->waves.getptr(p_input->wave.wave_serial)) {
			attachment = cand;
			wave = *found;
			break;
		}
	}
	if (!attachment || !wave) {
		r_result->status = wave_result(ERR_DOES_NOT_EXIST, 16u);
		return r_result->status;
	}

	RenderingDevice *rd = nullptr;
	if (production_attachment_locked({ instance, attachment->serial }, true, attachment, rd) != OK || !rd) {
		r_result->exec_state = ANGE_WAVE_EXEC_STALE_DEVICE_EPOCH_V1;
		r_result->status = wave_result(OK);
		return r_result->status;
	}
	if (rd->render_thread_id != Thread::get_caller_id()) {
		r_result->exec_state = ANGE_WAVE_EXEC_FALLBACK_REQUIRED_V1;
		r_result->status = wave_result(OK);
		return r_result->status;
	}

	// O(1) Epoch Guard BEFORE dereferencing any cached GPU/RDG pointers!
	const uint64_t cur_phys_epoch = retained_physical_epoch.load(std::memory_order_acquire);
	bool need_phys_revalidate = (cur_phys_epoch != wave->compiled_retained_physical_epoch);
	if (device_records[attachment->device].epoch != wave->compiled_device_epoch ||
			attachment->library_generation != wave->compiled_library_generation ||
			production_attachment_is_closing_locked(*attachment, rd)) {
		r_result->exec_state = ANGE_WAVE_EXEC_STALE_DEVICE_EPOCH_V1;
		r_result->status = wave_result(OK);
		return r_result->status;
	}
	if (p_input->static_storage_rebind_epoch != wave->compiled_static_storage_rebind_epoch) {
		r_result->exec_state = ANGE_WAVE_EXEC_STALE_REBIND_EPOCH_V1;
		r_result->status = wave_result(OK);
		return r_result->status;
	}

	bool rd_locked = rd->_thread_safe_.try_lock();
	if (!rd_locked) {
		RenderingDevice *target_rd = rd;
		const uint64_t target_att_serial = attachment->serial;
		const uint64_t target_wave_serial = wave->wave_serial;
		unlock_mutex_for_call();
		target_rd->_thread_safe_.lock();
		relock_mutex_after_call();
		rd_locked = true;
		attachment = nullptr;
		wave = nullptr;
		if (production_attachment_locked({ instance, target_att_serial }, true, attachment, rd) == OK &&
				rd == target_rd && attachment && attachment->resident_waves) {
			if (CompiledProductionWave **found = attachment->resident_waves->waves.getptr(target_wave_serial)) {
				wave = *found;
			}
		}
		if (!attachment || !wave) {
			target_rd->_thread_safe_.unlock();
			r_result->status = wave_result(ERR_DOES_NOT_EXIST, 16u);
			return r_result->status;
		}
		if (device_records[attachment->device].epoch != wave->compiled_device_epoch ||
				attachment->library_generation != wave->compiled_library_generation ||
				production_attachment_is_closing_locked(*attachment, rd)) {
			target_rd->_thread_safe_.unlock();
			r_result->exec_state = ANGE_WAVE_EXEC_STALE_DEVICE_EPOCH_V1;
			r_result->status = wave_result(OK);
			return r_result->status;
		}
		need_phys_revalidate = need_phys_revalidate ||
				(retained_physical_epoch.load(std::memory_order_acquire) != wave->compiled_retained_physical_epoch);
	}
	struct RdLockGuard {
		RenderingDevice *rd;
		~RdLockGuard() {
			if (rd) {
				rd->_thread_safe_.unlock();
			}
		}
	} rd_guard{ rd };

	// [B-022.4]: Resume a transiently pending frame advance (e.g. left by non-blocking
	// pump_production_compute_frame_rt) before checking _recording_error(), avoiding
	// spurious ANGE_WAVE_EXEC_FALLBACK_REQUIRED_V1 (exec_state=5). Unlock Registry
	// around _ensure_recording_ready() to preserve canonical RD -> Registry lock order,
	// then re-lookup and revalidate epochs before touching cached pointers.
	if (unlikely(rd->_recording_error() == ERR_BUSY &&
				rd->driver && !rd->frames.is_empty() &&
				!rd->production_finalization_started.load(std::memory_order_acquire) &&
				rd->_recording_fatal_error() == OK &&
				!rd->frame_wait_native_code_valid.load(std::memory_order_acquire) &&
				!rd->frame_wait_draining.load(std::memory_order_acquire) &&
				!rd->draw_list.active && !rd->compute_list.active && !rd->raytracing_list.active &&
				!rd->production_recording_request)) {
		RenderingDevice *target_rd = rd;
		const uint64_t target_att_serial = attachment->serial;
		const uint64_t target_wave_serial = wave->wave_serial;
		unlock_mutex_for_call();
		(void)target_rd->_ensure_recording_ready();
		relock_mutex_after_call();
		attachment = nullptr;
		wave = nullptr;
		if (production_attachment_locked({ instance, target_att_serial }, true, attachment, rd) == OK &&
				rd == target_rd && attachment && attachment->resident_waves) {
			if (CompiledProductionWave **found = attachment->resident_waves->waves.getptr(target_wave_serial)) {
				wave = *found;
			}
		}
		if (!attachment || !wave) {
			r_result->status = wave_result(ERR_DOES_NOT_EXIST, 16u);
			return r_result->status;
		}
		if (device_records[attachment->device].epoch != wave->compiled_device_epoch ||
				attachment->library_generation != wave->compiled_library_generation ||
				production_attachment_is_closing_locked(*attachment, rd)) {
			r_result->exec_state = ANGE_WAVE_EXEC_STALE_DEVICE_EPOCH_V1;
			r_result->status = wave_result(OK);
			return r_result->status;
		}
		need_phys_revalidate = need_phys_revalidate ||
				(retained_physical_epoch.load(std::memory_order_acquire) != wave->compiled_retained_physical_epoch);
	}

	if (unlikely(need_phys_revalidate)) {
		const uint64_t reval_epoch = retained_physical_epoch.load(std::memory_order_acquire);
		bool still_live = true;
		for (uint32_t pi = 0; pi < wave->pinned_set_serials.size(); ++pi) {
			PersistentSetEntry **found = attachment->persistent_sets_by_serial.getptr(wave->pinned_set_serials[pi]);
			if (!found || !*found || (*found)->evicted ||
					(*found)->physical.use_closed.load(std::memory_order_acquire) ||
					(*found)->physical.enqueued || (*found)->physical.free_event) {
				still_live = false;
				break;
			}
			const RenderingDevice::UniformSet *us = rd->uniform_set_owner.get_or_null((*found)->rid);
			if (!us || !us->driver_id || us->qualification_return != &(*found)->physical ||
					!us->shared_textures_to_update.is_empty() || !us->pending_clear_textures.is_empty()) {
				still_live = false;
				break;
			}
		}
		if (still_live) {
			for (uint32_t qi = 0; qi < wave->qual_pipeline_rids.size(); ++qi) {
				const RenderingDevice::ComputePipeline *pipe = rd->compute_pipeline_owner.get_or_null(wave->qual_pipeline_rids[qi]);
				if (!pipe || !pipe->driver_id || !pipe->qualification_return ||
						pipe->qualification_return->use_closed.load(std::memory_order_acquire) ||
						pipe->qualification_return->enqueued || pipe->qualification_return->free_event) {
					still_live = false;
					break;
				}
				const RenderingDevice::Shader *sh = rd->shader_owner.get_or_null(pipe->shader);
				if (!sh || !sh->driver_id || pipe->shader_driver_id != sh->driver_id ||
						!sh->qualification_return ||
						sh->qualification_return->use_closed.load(std::memory_order_acquire) ||
						sh->qualification_return->enqueued || sh->qualification_return->free_event) {
					still_live = false;
					break;
				}
			}
		}
		if (still_live) {
			for (uint32_t si = 0; si < wave->qual_storage_rids.size(); ++si) {
				const RenderingDevice::Buffer *qbuf = rd->storage_buffer_owner.get_or_null(wave->qual_storage_rids[si]);
				if (!qbuf || !qbuf->driver_id || !qbuf->draw_tracker ||
						qbuf->native_immutable_retire_requested || qbuf->transfer_worker_index >= 0 ||
						!qbuf->qualification_return ||
						qbuf->qualification_return->use_closed.load(std::memory_order_acquire) ||
						qbuf->qualification_return->enqueued || qbuf->qualification_return->free_event) {
					still_live = false;
					break;
				}
			}
		}
		if (!still_live) {
			r_result->exec_state = ANGE_WAVE_EXEC_STALE_PHYSICAL_EPOCH_V1;
			r_result->status = wave_result(OK);
			return r_result->status;
		}
		wave->compiled_retained_physical_epoch = reval_epoch;
	}

	if (!rd->driver || rd->frames.is_empty() ||
			rd->production_finalization_started.load(std::memory_order_acquire) ||
			rd->_recording_error() != OK ||
			rd->draw_list.active || rd->compute_list.active || rd->raytracing_list.active) {
		r_result->exec_state = ANGE_WAVE_EXEC_FALLBACK_REQUIRED_V1;
		r_result->status = wave_result(OK);
		return r_result->status;
	}

	// Verify any non-qualification external storage buffers are still live and non-retiring.
	for (uint32_t i = 0; i < wave->external_storage_rids.size(); ++i) {
		const RenderingDevice::Buffer *buf = rd->storage_buffer_owner.get_or_null(wave->external_storage_rids[i]);
		if (unlikely(!buf || !buf->driver_id || !buf->draw_tracker ||
					buf->native_immutable_retire_requested || buf->transfer_worker_index >= 0)) {
			r_result->exec_state = ANGE_WAVE_EXEC_STALE_PHYSICAL_EPOCH_V1;
			r_result->status = wave_result(OK);
			return r_result->status;
		}
	}

	const uint32_t parity_bank = wave->dual_parity ? (p_input->parity_bank & 1u) : 0u;
	const CompiledProductionWave::BankPlan &bank = wave->banks[parity_bank];

	if (p_input->param_slab_bytes > wave->param_slab_bytes) {
		r_result->status = wave_result(ERR_INVALID_PARAMETER, 2u);
		return r_result->status;
	}

	// Ring-slot availability check (lock-free atomic acquire).
	const uint64_t next_internal_seq = wave->internal_submit_seq + 1u;
	const uint32_t ring_slot = uint32_t((next_internal_seq - 1u) % wave->ring_depth);
	const uint64_t prev_slot_seq = wave->slot_submitted_internal_seq[ring_slot];
	if (prev_slot_seq != 0u && wave->shared_state->completed_internal_seq.load(std::memory_order_acquire) < prev_slot_seq) {
		r_result->exec_state = ANGE_WAVE_EXEC_RING_FULL_BUSY_V1;
		r_result->status = wave_result(OK);
		return r_result->status;
	}

	// Pre-validate & resolve ALL dynamic push patches and set overrides BEFORE recording any RDG command!
	thread_local LocalVector<RDG::PrecompiledComputeListPatch> tls_patches;
	thread_local LocalVector<RDD::UniformSetID> tls_override_ids;
	thread_local LocalVector<RDG::ResourceTracker *> tls_extra_trackers;
	thread_local LocalVector<RDG::ResourceUsage> tls_extra_usages;
	tls_patches.clear();
	tls_override_ids.clear();
	tls_extra_trackers.clear();
	tls_extra_usages.clear();

	if (p_input->push_patch_count > 0u) {
		tls_patches.reserve(p_input->push_patch_count + p_input->set_override_count * 2u);
		for (uint32_t i = 0; i < p_input->push_patch_count; ++i) {
			const AngeProductionWavePushPatchV1 &pp = p_input->push_patches[i];
			if (unlikely(pp.reserved || pp.byte_size == 0u || pp.byte_size > 16u ||
						pp.dispatch_index >= bank.dispatch_push_locs.size())) {
				r_result->exec_state = ANGE_WAVE_EXEC_FALLBACK_REQUIRED_V1;
				r_result->status = wave_result(OK);
				return r_result->status;
			}
			const CompiledProductionWave::PushPatchLoc &loc = bank.dispatch_push_locs[pp.dispatch_index];
			if (unlikely(loc.instruction_byte_offset == UINT32_MAX ||
						pp.push_byte_offset > loc.push_bytes ||
						pp.byte_size > loc.push_bytes - pp.push_byte_offset)) {
				r_result->exec_state = ANGE_WAVE_EXEC_FALLBACK_REQUIRED_V1;
				r_result->status = wave_result(OK);
				return r_result->status;
			}
			tls_patches.push_back({ loc.instruction_byte_offset + pp.push_byte_offset, pp.byte_size, pp.data });
		}
	}

	struct PendingWaveBufferClear {
		RenderingDevice::Buffer *buffer = nullptr;
		uint32_t byte_size = 0u;
	};
	thread_local LocalVector<PendingWaveBufferClear> tls_buffer_clears;
	tls_buffer_clears.clear();

	if (p_input->set_override_count > 0u) {
		const uint32_t override_patch_begin = tls_patches.size();
		tls_override_ids.reserve(p_input->set_override_count);
		for (uint32_t i = 0; i < p_input->set_override_count; ++i) {
			const AngeProductionWaveDynamicSetOverrideV1 &ov = p_input->set_overrides[i];
			if (ov.override_kind == ANGE_WAVE_OVERRIDE_NONE_V1) {
				continue;
			}
			if (ov.override_kind == ANGE_WAVE_OVERRIDE_BUFFER_CLEAR_RID_V1) {
				if (ov.primary_rid == 0ull || ov.compiled_set_slot == 0u) {
					continue;
				}
				RenderingDevice::Buffer *cbuf = rd->storage_buffer_owner.get_or_null(RID::from_uint64(ov.primary_rid));
				if (unlikely(!cbuf || !cbuf->driver_id || !cbuf->draw_tracker ||
							cbuf->native_immutable_retire_requested || cbuf->transfer_worker_index >= 0 ||
							uint64_t(ov.compiled_set_slot) > cbuf->size || (ov.compiled_set_slot & 3u) != 0u)) {
					r_result->exec_state = ANGE_WAVE_EXEC_FALLBACK_REQUIRED_V1;
					r_result->status = wave_result(OK);
					return r_result->status;
				}
				tls_buffer_clears.push_back({ cbuf, ov.compiled_set_slot });
				continue;
			}
			const LocalVector<uint32_t> *patch_offsets = bank.set_patch_offsets.getptr(ov.compiled_set_slot);
			if (!patch_offsets || patch_offsets->is_empty()) {
				continue;
			}
			const RenderingDevice::UniformSet *ov_us = nullptr;
			if (ov.override_kind == ANGE_WAVE_OVERRIDE_EXTERNAL_SET_RID_V1) {
				ov_us = rd->uniform_set_owner.get_or_null(RID::from_uint64(ov.primary_rid));
			} else if (ov.override_kind == ANGE_WAVE_OVERRIDE_SCENE_DEPTH_PAIR_V1 ||
					ov.override_kind == ANGE_WAVE_OVERRIDE_SCENE_DEPTH_TRIPLE_V1) {
				const CompiledProductionWave::DynamicSetTemplate *tmpl = wave->dynamic_set_templates.getptr(ov.compiled_set_slot);
				if (tmpl && tmpl->base_key.size() >= 2u) {
					thread_local PersistentSetKey tls_ov_key;
					tls_ov_key = tmpl->base_key;
					PersistentSetBindingKey *kb = tls_ov_key.data();
					kb[0].rid = ov.primary_rid;
					kb[0].backing_serial = WAVE_PERSISTENT_SET_EXTERNAL_SERIAL;
					kb[1].rid = ov.secondary_rid;
					kb[1].backing_serial = WAVE_PERSISTENT_SET_EXTERNAL_SERIAL;
					tls_ov_key.cached_hash64 = 0ull;
					if (PersistentSetEntry **found = attachment->persistent_set_lookup.getptr(tls_ov_key)) {
						PersistentSetEntry *entry = *found;
						if (entry && !entry->evicted && !entry->physical.use_closed.load(std::memory_order_relaxed)) {
							ov_us = rd->uniform_set_owner.get_or_null(entry->rid);
							attachment->persistent_set_lru_touch(entry);
						}
					}
				}
			}
			if (!ov_us || !ov_us->driver_id || !ov_us->shared_textures_to_update.is_empty() || !ov_us->pending_clear_textures.is_empty()) {
				r_result->exec_state = ANGE_WAVE_EXEC_FALLBACK_REQUIRED_V1;
				r_result->status = wave_result(OK);
				return r_result->status;
			}
			const uint32_t id_slot = tls_override_ids.size();
			tls_override_ids.push_back(ov_us->driver_id);
			for (uint32_t po = 0; po < patch_offsets->size(); ++po) {
				tls_patches.push_back({ (*patch_offsets)[po], uint32_t(sizeof(RDD::UniformSetID)), nullptr });
				// Store id_slot temporarily; fix up pointers after tls_override_ids stops growing!
				tls_patches[tls_patches.size() - 1u].data = reinterpret_cast<const void *>(uintptr_t(id_slot) + 1u);
			}
			for (int ti = 0; ti < ov_us->draw_trackers.size(); ++ti) {
				tls_extra_trackers.push_back(ov_us->draw_trackers[ti]);
				tls_extra_usages.push_back(ov_us->draw_trackers_usage[ti]);
			}
		}
		// Resolve deferred override ID pointers now that tls_override_ids will not reallocate.
		for (uint32_t p = override_patch_begin; p < tls_patches.size(); ++p) {
			const uintptr_t encoded = reinterpret_cast<uintptr_t>(tls_patches[p].data);
			if (encoded >= 1u && encoded <= tls_override_ids.size()) {
				tls_patches[p].data = &tls_override_ids[uint32_t(encoded - 1u)];
			}
		}
	}

	// Cmd 0: Authorized pre-wave RDG buffer zero-clears (for SimStoragePool zero_on_reuse parts).
	for (uint32_t i = 0; i < tls_buffer_clears.size(); ++i) {
		const PendingWaveBufferClear &bc = tls_buffer_clears[i];
		rd->draw_graph.add_buffer_clear(bc.buffer->driver_id, bc.buffer->draw_tracker, 0u, bc.byte_size);
	}

	// Cmd 1: Single FrameParamRing memcpy + single RDG scatter upload batch.
	uint32_t scatter_recorded = 0u;
	if (!bank.scatter_copies.is_empty() && wave->param_ring_buf.id && wave->param_ring_mapped && p_input->param_slab_bytes > 0u) {
		const uint64_t slot_base_off = uint64_t(ring_slot) * uint64_t(wave->param_slot_stride);
		std::memcpy(wave->param_ring_mapped + slot_base_off, p_input->param_slab, p_input->param_slab_bytes);
		thread_local LocalVector<RDG::RecordedBufferBatchCopy> tls_copies;
		tls_copies.resize_uninitialized(bank.scatter_copies.size());
		const CompiledProductionWave::ScatterCopyTemplate *sc_ptr = bank.scatter_copies.ptr();
		const uint32_t sc_cnt = bank.scatter_copies.size();
		uint32_t total_copy_bytes = 0u;
		for (uint32_t i = 0; i < sc_cnt; ++i) {
			RDG::RecordedBufferBatchCopy &dst = tls_copies[i];
			dst.source = wave->param_ring_buf;
			dst.destination = sc_ptr[i].dst_driver_id;
			dst.region.src_offset = slot_base_off + uint64_t(sc_ptr[i].src_slab_offset);
			dst.region.dst_offset = sc_ptr[i].dst_byte_offset;
			dst.region.size = sc_ptr[i].byte_size;
			total_copy_bytes += sc_ptr[i].byte_size;
		}
		rd->draw_graph.add_buffer_update_batch(
				VectorView(tls_copies.ptr(), tls_copies.size()),
				VectorView(bank.upload_dst_trackers.ptr(), bank.upload_dst_trackers.size()));
		rd->copy_bytes_count += total_copy_bytes;
		rd->gpu_copy_count += sc_cnt;
		scatter_recorded = sc_cnt;
	}

	// Cmd 2: Single precompiled compute list with in-place patches + merged trackers.
	if (bank.dispatch_count > 0u) {
		rd->draw_graph.add_precompiled_compute_list(
				bank.compute_list,
				VectorView(tls_patches.ptr(), tls_patches.size()),
				VectorView(tls_extra_trackers.ptr(), tls_extra_trackers.size()),
				VectorView(tls_extra_usages.ptr(), tls_extra_usages.size()));
	}

	// Cmd 3: Coalesced StatusRing gather + lightweight completion callback (also frees FrameParamRing slot).
	if (wave->status_ring_enabled || wave->param_ring_buf.id != 0) {
		WaveCompletionTicket *ticket = memnew(WaveCompletionTicket);
		ticket->state = wave->shared_state;
		ticket->internal_seq = next_internal_seq;
		ticket->caller_exec_seq = p_input->wave_exec_seq;
		ticket->ring_slot = ring_slot;
		ticket->parity_bank = parity_bank;
		ticket->has_status_ring = wave->status_ring_enabled;

		if (wave->status_ring_enabled) {
			const uint64_t status_slot_off = uint64_t(ring_slot) * uint64_t(wave->status_slot_stride);
			rd->draw_graph.add_wave_status_gather(
					wave->status_ring_buf,
					status_slot_off,
					p_input->wave_exec_seq,
					wave->shared_state->bank_fault_count[parity_bank],
					wave->shared_state->bank_gate_count[parity_bank],
					wave->shared_state->bank_count_count[parity_bank],
					VectorView(bank.status_gathers.ptr(), bank.status_gathers.size()),
					VectorView(bank.status_src_trackers.ptr(), bank.status_src_trackers.size()),
					&wave_completion_callback,
					ticket);
		} else {
			rd->draw_graph.add_wave_status_gather(
					RDD::BufferID(),
					0u,
					p_input->wave_exec_seq,
					0u,
					0u,
					0u,
					VectorView<RDD::WaveStatusGatherDesc>(),
					VectorView<RDG::ResourceTracker *>(),
					&wave_completion_callback,
					ticket);
		}
	}

	wave->internal_submit_seq = next_internal_seq;
	wave->slot_submitted_internal_seq[ring_slot] = next_internal_seq;

	r_result->submitted_exec_seq = p_input->wave_exec_seq;
	r_result->exec_state = ANGE_WAVE_EXEC_OK_V1;
	r_result->status_ring_slot = ring_slot;
	r_result->dispatches_recorded = bank.dispatch_count;
	r_result->scatter_copies_recorded = scatter_recorded;
	r_result->status = wave_result(OK);
	return r_result->status;
}

GDExtensionDeviceSessionResultV1 Registry::production_wave_poll_status_v1(
		const AngeProductionWaveHandleV1 &p_wave,
		AngeProductionWavePollStatusResultV1 *r_result) {
	if (!wave_aligned(r_result)) {
		return wave_result(ERR_INVALID_PARAMETER, 2u);
	}
	std::memset(r_result, 0, sizeof(*r_result));
	r_result->abi = { ANGE_PRODUCTION_WAVE_ABI_VERSION_V1, uint32_t(sizeof(AngeProductionWavePollStatusResultV1)), 0 };
	if (p_wave.registry_instance != instance || p_wave.wave_serial == 0ull) {
		r_result->status = wave_result(ERR_DOES_NOT_EXIST, 16u);
		return r_result->status;
	}

	Lock lock(*this);
	ProductionAttachment *owner_attachment = nullptr;
	CompiledProductionWave *wave = nullptr;
	for (uint32_t i = 0; i < RECORD_CAPACITY; ++i) {
		ProductionAttachment *cand = production_attachments[i];
		if (!cand || !cand->resident_waves) {
			continue;
		}
		if (CompiledProductionWave **found = cand->resident_waves->waves.getptr(p_wave.wave_serial)) {
			owner_attachment = cand;
			wave = *found;
			break;
		}
	}
	if (!wave) {
		r_result->status = wave_result(ERR_DOES_NOT_EXIST, 16u);
		return r_result->status;
	}
	if (!wave->status_ring_enabled || !wave->status_ring_mapped || !wave->shared_state) {
		r_result->ready = 0u;
		r_result->status = wave_result(OK);
		return r_result->status;
	}

	if (owner_attachment) {
		ProductionAttachment *live_att = nullptr;
		RenderingDevice *rd = nullptr;
		if (production_attachment_locked({ instance, owner_attachment->serial }, true, live_att, rd) == OK &&
				rd && rd->driver && !production_attachment_is_closing_locked(*owner_attachment, rd)) {
			rd->driver->poll_wave_completions();
		}
	}

	const WaveStatusSharedState &st = *wave->shared_state;
	const uint64_t completed_internal = st.completed_internal_seq.load(std::memory_order_acquire);
	if (completed_internal == 0ull || st.completed_has_status.load(std::memory_order_relaxed) == 0u) {
		r_result->ready = 0u;
		r_result->status = wave_result(OK);
		return r_result->status;
	}

	const uint32_t slot = st.completed_ring_slot.load(std::memory_order_relaxed);
	const uint64_t caller_seq = st.completed_caller_exec_seq.load(std::memory_order_relaxed);
	if (slot >= wave->ring_depth) {
		r_result->ready = 0u;
		r_result->status = wave_result(OK);
		return r_result->status;
	}

	const uint8_t *slot_ptr = wave->status_ring_mapped + size_t(slot) * size_t(wave->status_slot_stride);
	const AngeWaveStatusHeaderV1 *hdr = reinterpret_cast<const AngeWaveStatusHeaderV1 *>(slot_ptr);
	if (hdr->magic != ANGE_WAVE_STATUS_HEADER_MAGIC_V1 || hdr->wave_exec_seq != caller_seq) {
		r_result->ready = 0u;
		r_result->status = wave_result(OK);
		return r_result->status;
	}

	r_result->completed_exec_seq = caller_seq;
	r_result->mapped_status_ptr = slot_ptr;
	r_result->mapped_status_bytes = wave->status_slot_logical_bytes;
	r_result->fault_or_accumulator = hdr->fault_or_accumulator;
	r_result->ready = 1u;
	r_result->status = wave_result(OK);
	return r_result->status;
}

GDExtensionDeviceSessionResultV1 Registry::production_wave_destroy_v1(const AngeProductionWaveHandleV1 &p_wave) {
	if (p_wave.registry_instance != instance || p_wave.wave_serial == 0ull) {
		return wave_result(ERR_DOES_NOT_EXIST, 16u);
	}
	Lock lock(*this);
	ProductionAttachment *attachment = nullptr;
	CompiledProductionWave *wave = nullptr;
	for (uint32_t i = 0; i < RECORD_CAPACITY; ++i) {
		ProductionAttachment *cand = production_attachments[i];
		if (!cand || !cand->resident_waves) {
			continue;
		}
		if (CompiledProductionWave **found = cand->resident_waves->waves.getptr(p_wave.wave_serial)) {
			attachment = cand;
			wave = *found;
			break;
		}
	}
	if (!attachment || !wave) {
		return wave_result(ERR_DOES_NOT_EXIST, 16u);
	}

	attachment->resident_waves->waves.erase(p_wave.wave_serial);
	detach_wave_shared_state(*wave);
	for (uint32_t pi = 0; pi < wave->pinned_set_serials.size(); ++pi) {
		PersistentSetEntry **found = attachment->persistent_sets_by_serial.getptr(wave->pinned_set_serials[pi]);
		if (found && *found && (*found)->pin_count > 0u) {
			--(*found)->pin_count;
		}
	}
	wave->pinned_set_serials.clear();

	RenderingDevice *rd = attachment->held_device;
	LocalVector<Ref<RendererRD::ParticlesCollisionSceneRD::DepthReadLease>> rel_leases = std::move(wave->scene_depth_leases);
	RDD::BufferID param_buf = wave->param_ring_buf;
	RDD::BufferID status_buf = wave->status_ring_buf;
	wave->param_ring_buf = RDD::BufferID();
	wave->param_ring_mapped = nullptr;
	wave->status_ring_buf = RDD::BufferID();
	wave->status_ring_mapped = nullptr;
	memdelete(wave);

	if (attachment->resident_waves->waves.is_empty() && attachment->resident_waves->shared_depth_leases.is_empty()) {
		memdelete(attachment->resident_waves);
		attachment->resident_waves = nullptr;
	}

	if (rd && !rel_leases.is_empty()) {
		if (auto *cs = RendererRD::ParticlesCollisionSceneRD::get_for_device(rd)) {
			unlock_mutex_for_call();
			for (uint32_t li = 0; li < rel_leases.size(); ++li) {
				if (rel_leases[li].is_valid()) {
					(void)cs->release_depth_snapshot_read_lease(rel_leases[li]);
				}
			}
			relock_mutex_after_call();
		}
		rel_leases.clear();
	}

	if (rd && rd->driver && (param_buf.id || status_buf.id)) {
		auto enqueue_on_rd = [&]() {
			if (!rd->frames.is_empty()) {
				bool enqueued = false;
				if (param_buf.id) {
					RenderingDevice::Buffer dispose_buf;
					dispose_buf.driver_id = param_buf;
					dispose_buf.size = 0;
					rd->frames[rd->frame].buffers_to_dispose_of.push_back(dispose_buf);
					enqueued = true;
				}
				if (status_buf.id) {
					RenderingDevice::Buffer dispose_buf;
					dispose_buf.driver_id = status_buf;
					dispose_buf.size = 0;
					rd->frames[rd->frame].buffers_to_dispose_of.push_back(dispose_buf);
					enqueued = true;
				}
				if (enqueued) {
					rd->frames_pending_resources_for_processing = uint32_t(rd->frames.size());
				}
			}
		};
		if (rd->_thread_safe_.try_lock()) {
			enqueue_on_rd();
			rd->_thread_safe_.unlock();
		} else {
			unlock_mutex_for_call();
			rd->_thread_safe_.lock();
			enqueue_on_rd();
			rd->_thread_safe_.unlock();
			relock_mutex_after_call();
		}
	}
	return wave_result(OK);
}

} // namespace GDExtensionDeviceExit
