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
#include "core/os/os.h"
#include "core/os/thread.h"
#include "servers/rendering/renderer_viewport.h"
#include "servers/rendering/rendering_device.h"
#include "servers/rendering/rendering_server_globals.h" // IWYU pragma: keep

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

void push_unique_tracker(LocalVector<RDG::ResourceTracker *> &r_trackers, HashSet<RDG::ResourceTracker *> &r_seen, RDG::ResourceTracker *p_tracker) {
	if (unlikely(!p_tracker)) {
		return;
	}
	const uint32_t prev_size = r_seen.size();
	r_seen.insert(p_tracker);
	if (r_seen.size() != prev_size) {
		r_trackers.push_back(p_tracker);
	}
}

using WaveCompletionTicket = WaveStatusSharedState::CompletionTicket;

WaveCompletionTicket *acquire_wave_completion_ticket(
		const std::shared_ptr<WaveStatusSharedState> &p_state,
		uint64_t p_internal_seq,
		uint64_t p_caller_exec_seq,
		uint32_t p_ring_slot,
		uint32_t p_parity_bank,
		bool p_has_status_ring) {
	WaveCompletionTicket *ticket = nullptr;
	bool pooled = false;
	if (p_state && p_ring_slot < WaveStatusSharedState::MAX_RING_DEPTH) {
		WaveCompletionTicket &slot = p_state->ticket_pool[p_ring_slot];
		bool expected = false;
		if (slot.in_use.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
			ticket = &slot;
			pooled = true;
		}
	}
	if (!ticket) {
		ticket = memnew(WaveCompletionTicket);
		ticket->in_use.store(true, std::memory_order_relaxed);
	}
	ticket->state = p_state;
	ticket->internal_seq = p_internal_seq;
	ticket->caller_exec_seq = p_caller_exec_seq;
	ticket->ring_slot = p_ring_slot;
	ticket->parity_bank = p_parity_bank;
	ticket->has_status_ring = p_has_status_ring;
	ticket->pooled = pooled;
	return ticket;
}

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
				const uint32_t eff_fault_or = hdr->fault_or_accumulator;
				if (hdr->magic == ANGE_WAVE_STATUS_HEADER_MAGIC_V1 &&
						hdr->wave_exec_seq == ticket->caller_exec_seq &&
						eff_fault_or != 0u &&
						!st.has_first_fault_snapshot &&
						st.status_slot_logical_bytes > 0u) {
					st.first_fault_snapshot.resize(st.status_slot_logical_bytes);
					memcpy(st.first_fault_snapshot.ptr(), slot_ptr, st.status_slot_logical_bytes);
					st.first_fault_caller_exec_seq = ticket->caller_exec_seq;
					st.first_fault_or = eff_fault_or;
					st.has_first_fault_snapshot = true;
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
	if (ticket->pooled) {
		// Release the self-keepalive ref after clearing in_use via a local stack handle
		// so WaveStatusSharedState cannot be freed before in_use drops to false.
		std::shared_ptr<WaveStatusSharedState> keepalive = std::move(ticket->state);
		ticket->in_use.store(false, std::memory_order_release);
		(void)keepalive;
	} else {
		memdelete(ticket);
	}
}

void detach_wave_shared_state(CompiledProductionWave &p_wave) {
	if (p_wave.shared_state) {
		MutexLock lock(p_wave.shared_state->mutex);
		p_wave.shared_state->alive = false;
		p_wave.shared_state->mapped_status_base = nullptr;
	}
}

template <typename UniformSetT>
void fill_persistent_set_meta(PersistentSetEntry *p_entry, UniformSetT *p_us) {
	p_entry->cached_uniform_set = p_us;
	if (p_us && p_us->driver_id && p_us->shared_textures_to_update.is_empty() && p_us->pending_clear_textures.is_empty()) {
		p_entry->cached_shader_rid = p_us->shader_id.get_id();
		p_entry->cached_set_format = p_us->format;
		p_entry->cached_set_fast_valid = true;
	} else {
		p_entry->cached_shader_rid = 0;
		p_entry->cached_set_format = 0;
		p_entry->cached_set_fast_valid = false;
	}
}

bool depth_lease_is_populated(
		const Ref<RendererRD::ParticlesCollisionSceneRD::DepthReadLease> &p_lease,
		RenderingDevice *p_rd,
		bool p_want_normal) {
	if (p_lease.is_null() || !p_rd) {
		return false;
	}
	const Ref<RendererRD::ParticlesCollisionSceneRD::DepthSnapshotGeneration> gen = p_lease->get_generation();
	if (gen.is_null() ||
			(gen->meta.flags & RendererRD::SceneDepthSnapshotMeta256::FLAG_PRESENT) == 0u ||
			gen->meta_buffer.is_null() || gen->depth_texture.is_null() ||
			!p_rd->texture_is_valid(gen->depth_texture)) {
		return false;
	}
	if (p_want_normal && (gen->normal_texture.is_null() || !p_rd->texture_is_valid(gen->normal_texture))) {
		return false;
	}
	return true;
}

uint64_t lookup_cached_normal_rid(
		const CompiledProductionWave::DynamicSetTemplate &p_tmpl,
		uint64_t p_depth_rid,
		RenderingDevice *p_rd) {
	if (!p_depth_rid || !p_rd) {
		return 0ull;
	}
	for (uint32_t i = 0; i < CompiledProductionWave::DynamicSetTemplate::NORMAL_CACHE_CAPACITY; ++i) {
		if (p_tmpl.normal_cache[i].depth_rid == p_depth_rid && p_tmpl.normal_cache[i].normal_rid != 0ull) {
			if (p_rd->texture_is_valid(RID::from_uint64(p_tmpl.normal_cache[i].normal_rid))) {
				return p_tmpl.normal_cache[i].normal_rid;
			}
			return 0ull;
		}
	}
	return 0ull;
}

void store_cached_normal_rid(
		CompiledProductionWave::DynamicSetTemplate &r_tmpl,
		uint64_t p_depth_rid,
		uint64_t p_normal_rid) {
	if (!p_depth_rid || !p_normal_rid) {
		return;
	}
	for (uint32_t i = 0; i < CompiledProductionWave::DynamicSetTemplate::NORMAL_CACHE_CAPACITY; ++i) {
		if (r_tmpl.normal_cache[i].depth_rid == p_depth_rid) {
			r_tmpl.normal_cache[i].normal_rid = p_normal_rid;
			return;
		}
	}
	const uint32_t slot = r_tmpl.normal_cache_cursor % CompiledProductionWave::DynamicSetTemplate::NORMAL_CACHE_CAPACITY;
	r_tmpl.normal_cache[slot].depth_rid = p_depth_rid;
	r_tmpl.normal_cache[slot].normal_rid = p_normal_rid;
	++r_tmpl.normal_cache_cursor;
}

// Releases retired DepthReadLeases AFTER both RD::_thread_safe_ and Registry::mutex are unlocked.
struct DeferredDepthLeaseReleaser {
	RenderingDevice *rd = nullptr;
	LocalVector<Ref<RendererRD::ParticlesCollisionSceneRD::DepthReadLease>> leases;

	~DeferredDepthLeaseReleaser() {
		if (!rd || leases.is_empty()) {
			return;
		}
		if (auto *cs = RendererRD::ParticlesCollisionSceneRD::get_for_device(rd)) {
			for (uint32_t i = 0; i < leases.size(); ++i) {
				if (leases[i].is_valid()) {
					(void)cs->release_depth_snapshot_read_lease(leases[i]);
				}
			}
		}
		leases.clear();
	}
};

static void add_wave_shared_depth_key(CompiledProductionWave *p_wave, uint64_t p_lease_key) {
	for (uint32_t ki = 0; ki < p_wave->shared_depth_lease_keys.size(); ++ki) {
		if (p_wave->shared_depth_lease_keys[ki] == p_lease_key) {
			return;
		}
	}
	p_wave->shared_depth_lease_keys.push_back(p_lease_key);
}

static bool wave_uses_shared_depth_key(const CompiledProductionWave *p_wave, uint64_t p_lease_key) {
	if (!p_wave) {
		return false;
	}
	for (uint32_t ki = 0; ki < p_wave->shared_depth_lease_keys.size(); ++ki) {
		if (p_wave->shared_depth_lease_keys[ki] == p_lease_key) {
			return true;
		}
	}
	return false;
}

static bool resident_pool_uses_shared_depth_key_locked(const ResidentWavePool *p_pool, uint64_t p_lease_key, const CompiledProductionWave *p_exclude_wave = nullptr) {
	if (!p_pool) {
		return false;
	}
	for (const KeyValue<uint64_t, CompiledProductionWave *> &wkv : p_pool->waves) {
		if (wkv.value != p_exclude_wave && wave_uses_shared_depth_key(wkv.value, p_lease_key)) {
			return true;
		}
	}
	for (uint32_t ci = 0; ci < p_pool->compiling_waves.size(); ++ci) {
		if (p_pool->compiling_waves[ci] != p_exclude_wave && wave_uses_shared_depth_key(p_pool->compiling_waves[ci], p_lease_key)) {
			return true;
		}
	}
	return false;
}

static void prune_unreferenced_shared_depth_leases_locked(
		ResidentWavePool *p_pool,
		LocalVector<Ref<RendererRD::ParticlesCollisionSceneRD::DepthReadLease>> &r_out) {
	if (!p_pool || p_pool->shared_depth_leases.is_empty()) {
		return;
	}
	LocalVector<uint64_t> dead_keys;
	for (const KeyValue<uint64_t, Ref<RendererRD::ParticlesCollisionSceneRD::DepthReadLease>> &lkv : p_pool->shared_depth_leases) {
		if (!resident_pool_uses_shared_depth_key_locked(p_pool, lkv.key)) {
			if (lkv.value.is_valid()) {
				r_out.push_back(lkv.value);
			}
			dead_keys.push_back(lkv.key);
		}
	}
	for (uint32_t di = 0; di < dead_keys.size(); ++di) {
		p_pool->shared_depth_leases.erase(dead_keys[di]);
	}
}

} // namespace

void Registry::production_waves_close_attachment_locked(ProductionAttachment &p_attachment, ProductionWaveCloseDeferred &r_deferred) {
	ResidentWavePool *pool = p_attachment.resident_waves;
	if (!pool) {
		return;
	}
	if (r_deferred.device_index == UINT32_MAX && p_attachment.device < RECORD_CAPACITY && device_records.is_allocated(p_attachment.device)) {
		r_deferred.device_index = p_attachment.device;
		r_deferred.device_epoch = device_records[p_attachment.device].epoch;
	}
	r_deferred.buffers_to_dispose.reserve(r_deferred.buffers_to_dispose.size() + pool->waves.size() * 2u);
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
				r_deferred.leases_to_release.push_back(wave->scene_depth_leases[li]);
			}
		}
		wave->scene_depth_leases.clear();
		if (wave->param_ring_buf.id) {
			r_deferred.buffers_to_dispose.push_back(wave->param_ring_buf);
			wave->param_ring_buf = RDD::BufferID();
			wave->param_ring_mapped = nullptr;
		}
		if (wave->status_ring_buf.id) {
			r_deferred.buffers_to_dispose.push_back(wave->status_ring_buf);
			wave->status_ring_buf = RDD::BufferID();
			wave->status_ring_mapped = nullptr;
		}
		memdelete(wave);
	}
	for (KeyValue<uint64_t, Ref<RendererRD::ParticlesCollisionSceneRD::DepthReadLease>> &lkv : pool->shared_depth_leases) {
		if (lkv.value.is_valid()) {
			r_deferred.leases_to_release.push_back(lkv.value);
		}
	}
	pool->shared_depth_leases.clear();
	pool->waves.clear();
	memdelete(pool);
	p_attachment.resident_waves = nullptr;
}

void Registry::production_waves_flush_deferred_unlocked(ProductionWaveCloseDeferred &r_deferred) {
	if (!r_deferred.leases_to_release.is_empty()) {
		for (uint32_t li = 0; li < r_deferred.leases_to_release.size(); ++li) {
			if (r_deferred.leases_to_release[li].is_valid()) {
				(void)r_deferred.leases_to_release[li]->return_after_reads();
				r_deferred.leases_to_release[li].unref();
			}
		}
		r_deferred.leases_to_release.clear();
	}

	if (r_deferred.buffers_to_dispose.is_empty() || r_deferred.device_index >= RECORD_CAPACITY || r_deferred.device_epoch == 0ull) {
		r_deferred.buffers_to_dispose.clear();
		return;
	}

	Lock lock(*this);
	if (!device_records.is_allocated(r_deferred.device_index)) {
		r_deferred.buffers_to_dispose.clear();
		return;
	}
	DeviceRecord &dev = device_records[r_deferred.device_index];
	RenderingDevice *rd = (dev.live && dev.epoch == r_deferred.device_epoch) ? Object::cast_to<RenderingDevice>(dev.object) : nullptr;
	if (!rd || !rd->driver) {
		r_deferred.buffers_to_dispose.clear();
		return;
	}
	if (rd->_thread_safe_.try_lock()) {
		if (rd->driver && !rd->frames.is_empty()) {
			for (uint32_t i = 0; i < r_deferred.buffers_to_dispose.size(); ++i) {
				RenderingDevice::Buffer dispose_buf;
				dispose_buf.driver_id = r_deferred.buffers_to_dispose[i];
				dispose_buf.size = 0;
				rd->frames[rd->frame].buffers_to_dispose_of.push_back(dispose_buf);
			}
			rd->frames_pending_resources_for_processing = uint32_t(rd->frames.size());
		}
		rd->_thread_safe_.unlock();
		r_deferred.buffers_to_dispose.clear();
		return;
	}
	// Contention: another thread currently holds rd->_thread_safe_. Queue driver BufferIDs
	// under Registry::mutex without inverting lock order or touching raw rd after unlock;
	// the render thread drains them on the next reap/observe/finalize pass.
	for (uint32_t i = 0; i < r_deferred.buffers_to_dispose.size(); ++i) {
		if (r_deferred.buffers_to_dispose[i].id) {
			dev.pending_wave_buffers_to_dispose.push_back(r_deferred.buffers_to_dispose[i].id);
		}
	}
	r_deferred.buffers_to_dispose.clear();
}

void Registry::production_waves_drain_pending_buffers_rt(RenderingDevice &p_rd) {
	LocalVector<RDD::BufferID> pending_buffers;
	{
		Lock lock(*this);
		for (uint32_t dev_slot = 0; dev_slot < RECORD_CAPACITY; ++dev_slot) {
			if (!device_records.is_allocated(dev_slot)) {
				continue;
			}
			DeviceRecord &dev = device_records[dev_slot];
			if (dev.object == &p_rd && !dev.pending_wave_buffers_to_dispose.is_empty()) {
				pending_buffers.reserve(pending_buffers.size() + dev.pending_wave_buffers_to_dispose.size());
				for (uint32_t bi = 0; bi < dev.pending_wave_buffers_to_dispose.size(); ++bi) {
					RDD::BufferID buf_id;
					buf_id.id = dev.pending_wave_buffers_to_dispose[bi];
					if (buf_id.id) {
						pending_buffers.push_back(buf_id);
					}
				}
				dev.pending_wave_buffers_to_dispose.clear();
			}
		}
	}
	if (pending_buffers.is_empty()) {
		return;
	}
	MutexLock rd_lock(p_rd._thread_safe_);
	if (p_rd.driver && !p_rd.frames.is_empty()) {
		for (uint32_t i = 0; i < pending_buffers.size(); ++i) {
			RenderingDevice::Buffer dispose_buf;
			dispose_buf.driver_id = pending_buffers[i];
			dispose_buf.size = 0;
			p_rd.frames[p_rd.frame].buffers_to_dispose_of.push_back(dispose_buf);
		}
		p_rd.frames_pending_resources_for_processing = uint32_t(p_rd.frames.size());
	}
}

bool Registry::production_wave_revalidate_physical_locked(ProductionAttachment &p_attachment, RenderingDevice &p_rd, CompiledProductionWave &p_wave) {
	const uint64_t reval_epoch = retained_physical_epoch.load(std::memory_order_acquire);
	for (uint32_t pi = 0; pi < p_wave.pinned_set_serials.size(); ++pi) {
		PersistentSetEntry **found = p_attachment.persistent_sets_by_serial.getptr(p_wave.pinned_set_serials[pi]);
		if (!found || !*found || (*found)->evicted ||
				(*found)->physical.use_closed.load(std::memory_order_acquire) ||
				(*found)->physical.enqueued || (*found)->physical.free_event) {
			return false;
		}
		const RenderingDevice::UniformSet *us = p_rd.uniform_set_owner.get_or_null((*found)->rid);
		if (!us || !us->driver_id || us->qualification_return != &(*found)->physical ||
				!us->shared_textures_to_update.is_empty() || !us->pending_clear_textures.is_empty()) {
			return false;
		}
	}
	for (uint32_t qi = 0; qi < p_wave.qual_pipeline_rids.size(); ++qi) {
		const RenderingDevice::ComputePipeline *pipe = p_rd.compute_pipeline_owner.get_or_null(p_wave.qual_pipeline_rids[qi]);
		if (!pipe || !pipe->driver_id || !pipe->qualification_return ||
				pipe->qualification_return->use_closed.load(std::memory_order_acquire) ||
				pipe->qualification_return->enqueued || pipe->qualification_return->free_event) {
			return false;
		}
		const RenderingDevice::Shader *sh = p_rd.shader_owner.get_or_null(pipe->shader);
		if (!sh || !sh->driver_id || pipe->shader_driver_id != sh->driver_id ||
				!sh->qualification_return ||
				sh->qualification_return->use_closed.load(std::memory_order_acquire) ||
				sh->qualification_return->enqueued || sh->qualification_return->free_event) {
			return false;
		}
	}
	for (uint32_t si = 0; si < p_wave.qual_storage_rids.size(); ++si) {
		const RenderingDevice::Buffer *qbuf = p_rd.storage_buffer_owner.get_or_null(p_wave.qual_storage_rids[si]);
		if (!qbuf || !qbuf->driver_id || !qbuf->draw_tracker ||
				qbuf->native_immutable_retire_requested || qbuf->transfer_worker_index >= 0 ||
				!qbuf->qualification_return ||
				qbuf->qualification_return->use_closed.load(std::memory_order_acquire) ||
				qbuf->qualification_return->enqueued || qbuf->qualification_return->free_event) {
			return false;
		}
	}
	p_wave.compiled_retained_physical_epoch = reval_epoch;
	return true;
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

	struct DeferredBarrierHistLog {
		bool emit = false;
		uint64_t wave_serial = 0ull;
		uint32_t bank = 0u;
		uint32_t dispatches = 0u;
		uint32_t barriers = 0u;
		uint32_t raw_edges = 0u;
		uint32_t war_edges = 0u;
		uint32_t waw_edges = 0u;
		const char *top_kind = "none";
		uint32_t top_count = 0u;
		uint64_t top_bytes = 0ull;
		~DeferredBarrierHistLog() {
			if (emit) {
				print_line(vformat("[WAVE_BARRIER_HIST] wave=%d bank=%d dispatches=%d barriers=%d raw=%d war=%d waw=%d top_tracker=%s top_count=%d top_bytes=%d",
						wave_serial, bank, dispatches, barriers, raw_edges, war_edges, waw_edges, top_kind, top_count, top_bytes));
			}
		}
	} deferred_barrier_hist;
	DeferredDepthLeaseReleaser deferred_depth_releases;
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

	bool wave_registered_compiling = false;
	auto register_wave_compiling_locked = [&]() {
		if (!wave_registered_compiling) {
			if (!attachment->resident_waves) {
				attachment->resident_waves = memnew(ResidentWavePool);
			}
			attachment->resident_waves->compiling_waves.push_back(wave);
			wave_registered_compiling = true;
		}
	};
	auto unregister_wave_compiling_locked = [&]() {
		if (wave_registered_compiling && attachment && attachment->resident_waves) {
			attachment->resident_waves->compiling_waves.erase_unordered(wave);
		}
		wave_registered_compiling = false;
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
		LocalVector<Ref<RendererRD::ParticlesCollisionSceneRD::DepthReadLease>> rel = std::move(wave->scene_depth_leases);
		if (p_attachment_valid && attachment->resident_waves) {
			unregister_wave_compiling_locked();
			if (!wave->shared_depth_lease_keys.is_empty()) {
				prune_unreferenced_shared_depth_leases_locked(attachment->resident_waves, rel);
			}
			if (attachment->resident_waves->waves.is_empty() &&
					attachment->resident_waves->compiling_waves.is_empty() &&
					attachment->resident_waves->shared_depth_leases.is_empty()) {
				memdelete(attachment->resident_waves);
				attachment->resident_waves = nullptr;
			}
		} else {
			wave_registered_compiling = false;
		}
		if (!rel.is_empty() && rd) {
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

	// Stage 3: Resolve or batch-create & pin UniformSets (single Registry unlock/relock/revalidate).
	struct PendingWaveSetCreate {
		PersistentSetEntry *entry = nullptr;
		uint64_t shader_rid = 0ull;
		uint32_t shader_set = 0u;
		LocalVector<RenderingDevice::Uniform> create_uniforms;
		LocalVector<RenderingDevice::ProductionOutputUniformSource> create_sources;
		LocalVector<QualificationPhysicalReturn *> create_deps;
		bool has_subrange_source = false;
		RID rid;
	};
	struct ResolvedWaveSetBind {
		uint32_t resource_slot = 0u;
		uint32_t unit_slot = 0u;
		uint32_t shader_set = 0u;
		PersistentSetEntry *entry = nullptr;
		bool has_special = false;
		bool pinned_in_3a = false;
		uint64_t compiled_sd_depth_rid = 0ull;
		uint64_t compiled_sd_normal_rid = 0ull;
	};
	LocalVector<PendingWaveSetCreate> pending_creates;
	LocalVector<ResolvedWaveSetBind> resolved_set_binds;
	pending_creates.reserve(p_input->set_count);
	resolved_set_binds.reserve(p_input->set_count);

	auto release_pending_creates_unlinked = [&](bool p_att_valid) {
		for (uint32_t pk = 0; pk < pending_creates.size(); ++pk) {
			PendingWaveSetCreate &pc = pending_creates[pk];
			if (!pc.entry) {
				continue;
			}
			if (pc.rid.is_null()) {
				rd->_qualification_release_free_event(&pc.entry->physical);
				memdelete(pc.entry);
				pc.entry = nullptr;
			} else if (p_att_valid) {
				pc.entry->rid = pc.rid;
				pc.entry->physical.rid = pc.rid.get_id();
				attachment->persistent_set_push_live(pc.entry);
				production_persistent_set_index_deps_locked(*attachment, *pc.entry);
				attachment->persistent_set_mark_evicted(pc.entry);
				pc.entry = nullptr;
			} else {
				pc.entry->physical.use_closed.store(true, std::memory_order_release);
				if (rd != nullptr && pc.entry->physical.event_capacity_reserved) {
					rd->_qualification_release_free_event(&pc.entry->physical);
				}
			}
		}
		if (!p_att_valid && rd != nullptr) {
			struct DetachedFree {
				RID rid;
				QualificationPhysicalReturn *phys = nullptr;
				bool should_free = false;
			};
			LocalVector<DetachedFree> to_free;
			for (uint32_t pk = 0; pk < pending_creates.size(); ++pk) {
				PendingWaveSetCreate &pc = pending_creates[pk];
				if (pc.entry && pc.rid.is_valid()) {
					to_free.push_back({ pc.rid, &pc.entry->physical, false });
				}
			}
			if (!to_free.is_empty()) {
				unlock_mutex_for_call();
				{
					MutexLock rd_lock(rd->_thread_safe_);
					for (uint32_t fi = 0; fi < to_free.size(); ++fi) {
						if (RenderingDevice::UniformSet *us_d = rd->uniform_set_owner.get_or_null(to_free[fi].rid)) {
							if (us_d->qualification_return == to_free[fi].phys) {
								us_d->qualification_return = nullptr;
								to_free[fi].should_free = true;
							}
						}
					}
				}
				for (uint32_t fi = 0; fi < to_free.size(); ++fi) {
					if (to_free[fi].should_free) {
						rd->free_rid(to_free[fi].rid);
					}
				}
				relock_mutex_after_call();
			}
			for (uint32_t pk = 0; pk < pending_creates.size(); ++pk) {
				if (pending_creates[pk].entry) {
					memdelete(pending_creates[pk].entry);
					pending_creates[pk].entry = nullptr;
				}
			}
		}
	};

	for (uint32_t i = 0; i < p_input->set_count; ++i) {
		const AngeProductionSetCreateItemV1 &item = p_input->sets[i];
		if (item.reserved || !item.binding_count || item.first_binding > p_input->set_binding_count ||
				item.binding_count > p_input->set_binding_count - item.first_binding ||
				item.unit_slot >= resolved_slots.size() || resolved_slots[item.unit_slot].kind != SlotKind::UNIT) {
			release_pending_creates_unlinked(true);
			cleanup_wave_on_error();
			return fail(3u, wave_result(ERR_INVALID_DATA, 16u));
		}
		const ResolvedSlot &unit_rs = resolved_slots[item.unit_slot];
		const RenderingDevice::Shader *shader = unit_rs.shader;
		if (!shader || item.shader_set >= uint32_t(shader->uniform_sets.size())) {
			release_pending_creates_unlinked(true);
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
		LocalVector<RenderingDevice::ProductionOutputUniformSource> create_sources;
		bool has_subrange_source = false;
		LocalVector<QualificationPhysicalReturn *> create_deps;
		LocalVector<uint64_t> create_external_rids;
		create_deps.push_back(unit_rs.phys);
		bool can_create_on_miss = !has_scene_depth;

		if (!has_special) {
			if (uint32_t(shader->uniform_sets[item.shader_set].size()) != b_cnt) {
				release_pending_creates_unlinked(true);
				cleanup_wave_on_error();
				return fail(3u, wave_result(ERR_INVALID_DATA, 16u));
			}
			PersistentSetBindingKey *kb = key.prepare_bindings(b_cnt);
			create_uniforms.resize(b_cnt);
			create_sources.resize(b_cnt);
			for (uint32_t b = 0; b < b_cnt; ++b) {
				const auto &bd = bindings[b];
				if (!production_dto_valid(bd) || bd.set != item.shader_set || bd.array_element ||
						bd.resource_slot >= resolved_slots.size() ||
						resolved_slots[bd.resource_slot].kind != SlotKind::STORAGE ||
						(b > 0u && bindings[b - 1u].binding >= bd.binding)) {
					release_pending_creates_unlinked(true);
					cleanup_wave_on_error();
					return fail(3u, wave_result(ERR_INVALID_DATA, 16u));
				}
				const ResolvedSlot &st_rs = resolved_slots[bd.resource_slot];
				uint64_t norm_off = 0ull;
				uint64_t norm_size = 0ull;
				if (!normalize_persistent_set_range(bd.offset, bd.bytes, st_rs.byte_size, norm_off, norm_size)) {
					release_pending_creates_unlinked(true);
					cleanup_wave_on_error();
					return fail(3u, wave_result(ERR_INVALID_DATA, 16u));
				}
				kb[b] = { bd.binding, st_rs.primary_rid, st_rs.backing_serial, norm_off, norm_size };
				create_uniforms[b] = RenderingDevice::Uniform(RenderingDevice::UNIFORM_TYPE_STORAGE_BUFFER, int(bd.binding), RID::from_uint64(st_rs.primary_rid));
				if (norm_size > 0ull) {
					RenderingDevice::ProductionOutputUniformSource src;
					src.buffer = RID::from_uint64(st_rs.primary_rid);
					src.byte_offset = norm_off;
					src.byte_size = norm_size;
					create_sources[b] = src;
					has_subrange_source = true;
				}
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
				release_pending_creates_unlinked(true);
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
					release_pending_creates_unlinked(true);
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
						release_pending_creates_unlinked(true);
						cleanup_wave_on_error();
						return fail(31u, wave_result(ERR_UNAVAILABLE, 16u));
					}
					expanded_keys.push_back({ bd.binding, lut_zero_rid, WAVE_PERSISTENT_SET_IMMORTAL_SERIAL });
					create_uniforms.push_back(RenderingDevice::Uniform(RenderingDevice::UNIFORM_TYPE_STORAGE_BUFFER, int(bd.binding), RID::from_uint64(lut_zero_rid)));
					create_sources.push_back(RenderingDevice::ProductionOutputUniformSource{});
					b_cursor = MAX(b_cursor, bd.binding + 1u);
				} else if (bd.resource_slot == RECORD_RING_STATS_RESOURCE_SLOT) {
					if (!ring_stats_rid) {
						release_pending_creates_unlinked(true);
						cleanup_wave_on_error();
						return fail(32u, wave_result(ERR_UNAVAILABLE, 16u));
					}
					expanded_keys.push_back({ bd.binding, ring_stats_rid, WAVE_PERSISTENT_SET_IMMORTAL_SERIAL });
					create_uniforms.push_back(RenderingDevice::Uniform(RenderingDevice::UNIFORM_TYPE_STORAGE_BUFFER, int(bd.binding), RID::from_uint64(ring_stats_rid)));
					create_sources.push_back(RenderingDevice::ProductionOutputUniformSource{});
					b_cursor = MAX(b_cursor, bd.binding + 1u);
				} else if (bd.resource_slot == RECORD_RING_PAYLOAD_RESOURCE_SLOT) {
					if (!ring_payload_rid) {
						release_pending_creates_unlinked(true);
						cleanup_wave_on_error();
						return fail(33u, wave_result(ERR_UNAVAILABLE, 16u));
					}
					expanded_keys.push_back({ bd.binding, ring_payload_rid, WAVE_PERSISTENT_SET_IMMORTAL_SERIAL });
					create_uniforms.push_back(RenderingDevice::Uniform(RenderingDevice::UNIFORM_TYPE_STORAGE_BUFFER, int(bd.binding), RID::from_uint64(ring_payload_rid)));
					create_sources.push_back(RenderingDevice::ProductionOutputUniformSource{});
					b_cursor = MAX(b_cursor, bd.binding + 1u);
				} else if (bd.resource_slot < resolved_slots.size() && resolved_slots[bd.resource_slot].kind == SlotKind::STORAGE) {
					const ResolvedSlot &st_rs = resolved_slots[bd.resource_slot];
					uint64_t norm_off = 0ull;
					uint64_t norm_size = 0ull;
					if (!normalize_persistent_set_range(bd.offset, bd.bytes, st_rs.byte_size, norm_off, norm_size)) {
						release_pending_creates_unlinked(true);
						cleanup_wave_on_error();
						return fail(3u, wave_result(ERR_INVALID_DATA, 16u));
					}
					expanded_keys.push_back({ bd.binding, st_rs.primary_rid, st_rs.backing_serial, norm_off, norm_size });
					create_uniforms.push_back(RenderingDevice::Uniform(RenderingDevice::UNIFORM_TYPE_STORAGE_BUFFER, int(bd.binding), RID::from_uint64(st_rs.primary_rid)));
					RenderingDevice::ProductionOutputUniformSource src;
					if (norm_size > 0ull) {
						src.buffer = RID::from_uint64(st_rs.primary_rid);
						src.byte_offset = norm_off;
						src.byte_size = norm_size;
						has_subrange_source = true;
					}
					create_sources.push_back(src);
					if (st_rs.phys && !create_deps.has(st_rs.phys)) {
						create_deps.push_back(st_rs.phys);
					} else if (!st_rs.phys) {
						create_external_rids.push_back(st_rs.primary_rid);
					}
					b_cursor = MAX(b_cursor, bd.binding + 1u);
				} else {
					release_pending_creates_unlinked(true);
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
			tmpl.shader_rid = unit_rs.secondary_rid;
			tmpl.has_scene_depth = has_scene_depth;
			tmpl.tail_uniforms = create_uniforms;
			tmpl.tail_sources.resize(create_sources.size());
			for (uint32_t si = 0; si < create_sources.size(); ++si) {
				tmpl.tail_sources[si] = { create_sources[si].buffer.get_id(), create_sources[si].byte_offset, create_sources[si].byte_size };
			}
			tmpl.tail_external_rids = create_external_rids;
			wave->dynamic_set_templates.insert(item.resource_slot, tmpl);
		}

		PersistentSetEntry *entry = nullptr;
		bool pinned_in_3a = false;
		if (!has_scene_depth) {
			if (PersistentSetEntry **found = attachment->persistent_set_lookup.getptr(key)) {
				if (*found && !(*found)->evicted && !(*found)->physical.use_closed.load(std::memory_order_acquire)) {
					entry = *found;
					++entry->pin_count;
					wave->pinned_set_serials.push_back(entry->serial);
					attachment->persistent_set_lru_touch(entry);
					pinned_in_3a = true;
				}
			}
		}
		// SceneDepth sets always route through shared_depth_leases below -> O(1) persistent_set_lookup
		// so their DepthSnapshotGeneration stays actively leased until overridden or wave destroy.
		uint64_t compiled_sd_depth_rid = 0ull;
		uint64_t compiled_sd_normal_rid = 0ull;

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
				if (sd_ok && sd_count == 1u) {
					if (CompiledProductionWave::DynamicSetTemplate *tmpl_ptr = wave->dynamic_set_templates.getptr(item.resource_slot)) {
						tmpl_ptr->viewport_rid = sd_specs[0].viewport_rid;
						tmpl_ptr->want_normal = sd_specs[0].want_normal;
						tmpl_ptr->scene_depth_binding_count = sd_exp;
					}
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
					// Reuse deduplicated shared DepthReadLeases from attachment->resident_waves ONLY
					// when the cached generation is populated (never pin/reuse a stale Frame-0 unpopulated sentinel).
					bool all_cached_leases = true;
					for (uint32_t d = 0; d < sd_count; ++d) {
						const uint64_t lease_key = (sd_specs[d].viewport_rid << 1) | (sd_specs[d].want_normal ? 1ull : 0ull);
						if (attachment->resident_waves) {
							if (Ref<RendererRD::ParticlesCollisionSceneRD::DepthReadLease> *cached = attachment->resident_waves->shared_depth_leases.getptr(lease_key)) {
								if (depth_lease_is_populated(*cached, rd, sd_specs[d].want_normal)) {
									acq_leases[d] = *cached;
									register_wave_compiling_locked();
									add_wave_shared_depth_key(wave, lease_key);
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
					release_pending_creates_unlinked(sd_att_ok);
					cleanup_wave_on_error(sd_att_ok);
					return fail(acq_err != OK ? 37u : 38u, wave_result(acq_err != OK ? acq_err : ERR_BUSY, 16u));
				}
				register_wave_compiling_locked();
				LocalVector<RenderingDevice::Uniform> sd_full_uniforms;
				LocalVector<RenderingDevice::ProductionOutputUniformSource> sd_full_sources;
				sd_full_uniforms.reserve(sd_exp + create_uniforms.size());
				if (has_subrange_source) {
					sd_full_sources.reserve(sd_exp + create_sources.size());
				}
				PersistentSetBindingKey *kb_mut = const_cast<PersistentSetBindingKey *>(key.data());
				for (uint32_t d = 0; d < sd_count; ++d) {
					const uint32_t base = sd_specs[d].base_binding;
					kb_mut[base + 0u] = { base + 0u, acq_meta[d].get_id(), WAVE_PERSISTENT_SET_EXTERNAL_SERIAL };
					kb_mut[base + 1u] = { base + 1u, acq_depth[d].get_id(), WAVE_PERSISTENT_SET_EXTERNAL_SERIAL };
					create_external_rids.push_back(acq_meta[d].get_id());
					create_external_rids.push_back(acq_depth[d].get_id());
					sd_full_uniforms.push_back(RenderingDevice::Uniform(RenderingDevice::UNIFORM_TYPE_STORAGE_BUFFER, int(base + 0u), acq_meta[d]));
					sd_full_uniforms.push_back(RenderingDevice::Uniform(RenderingDevice::UNIFORM_TYPE_TEXTURE, int(base + 1u), acq_depth[d]));
					if (has_subrange_source) {
						sd_full_sources.push_back(RenderingDevice::ProductionOutputUniformSource{});
						sd_full_sources.push_back(RenderingDevice::ProductionOutputUniformSource{});
					}
					if (sd_specs[d].want_normal) {
						kb_mut[base + 2u] = { base + 2u, acq_normal[d].get_id(), WAVE_PERSISTENT_SET_EXTERNAL_SERIAL };
						create_external_rids.push_back(acq_normal[d].get_id());
						sd_full_uniforms.push_back(RenderingDevice::Uniform(RenderingDevice::UNIFORM_TYPE_TEXTURE, int(base + 2u), acq_normal[d]));
						if (has_subrange_source) {
							sd_full_sources.push_back(RenderingDevice::ProductionOutputUniformSource{});
						}
					}
					if (d == 0u && sd_count == 1u) {
						compiled_sd_depth_rid = acq_depth[0].get_id();
						compiled_sd_normal_rid = sd_specs[0].want_normal ? acq_normal[0].get_id() : 0ull;
					}
					const uint64_t lease_key = (sd_specs[d].viewport_rid << 1) | (sd_specs[d].want_normal ? 1ull : 0ull);
					add_wave_shared_depth_key(wave, lease_key);
					Ref<RendererRD::ParticlesCollisionSceneRD::DepthReadLease> *existing_shared =
							attachment->resident_waves->shared_depth_leases.getptr(lease_key);
					if (!existing_shared) {
						attachment->resident_waves->shared_depth_leases.insert(lease_key, acq_leases[d]);
						newly_acquired[d] = false;
					} else if (newly_acquired[d] && acq_leases[d].is_valid()) {
						// Upgrade stale unpopulated Frame-0 sentinel in shared_depth_leases when a
						// populated generation is now available and no other live/compiling wave still pins it.
						const bool old_unpopulated = !depth_lease_is_populated(*existing_shared, rd, sd_specs[d].want_normal);
						const bool new_populated = depth_lease_is_populated(acq_leases[d], rd, sd_specs[d].want_normal);
						const bool other_wave_uses_default = (old_unpopulated && new_populated) &&
								resident_pool_uses_shared_depth_key_locked(attachment->resident_waves, lease_key, wave);
						if (old_unpopulated && new_populated && !other_wave_uses_default) {
							deferred_depth_releases.rd = rd;
							deferred_depth_releases.leases.push_back(*existing_shared);
							*existing_shared = acq_leases[d];
						} else {
							// Retain on the wave so its generation remains leased and ~DepthReadLease() never runs under lock.
							wave->scene_depth_leases.push_back(acq_leases[d]);
						}
						newly_acquired[d] = false;
					}
				}
				for (uint32_t ui = 0; ui < create_uniforms.size(); ++ui) {
					sd_full_uniforms.push_back(create_uniforms[ui]);
					if (has_subrange_source && ui < create_sources.size()) {
						sd_full_sources.push_back(create_sources[ui]);
					}
				}
				create_uniforms = std::move(sd_full_uniforms);
				if (has_subrange_source) {
					create_sources = std::move(sd_full_sources);
				}
				key.cached_hash64 = 0ull;
				if (PersistentSetEntry **found_sd = attachment->persistent_set_lookup.getptr(key)) {
					if (*found_sd && !(*found_sd)->evicted && !(*found_sd)->physical.use_closed.load(std::memory_order_acquire)) {
						entry = *found_sd;
						++entry->pin_count;
						wave->pinned_set_serials.push_back(entry->serial);
						attachment->persistent_set_lru_touch(entry);
						pinned_in_3a = true;
					}
				}
				can_create_on_miss = true;
			}
		}

		// Coalesce duplicate cache misses within the same wave.
		if (!entry) {
			for (uint32_t pk = 0; pk < pending_creates.size(); ++pk) {
				if (pending_creates[pk].entry && pending_creates[pk].entry->key == key) {
					entry = pending_creates[pk].entry;
					break;
				}
			}
		}

		if (!entry) {
			if (!can_create_on_miss || create_uniforms.is_empty() ||
					uint32_t(shader->uniform_sets[item.shader_set].size()) != create_uniforms.size()) {
				const uint32_t sub = !can_create_on_miss ? 34u : (create_uniforms.is_empty() ? 35u : 36u);
				release_pending_creates_unlinked(true);
				cleanup_wave_on_error();
				return fail(sub, wave_result(ERR_UNAVAILABLE, 16u));
			}
			if (production_serials.exhausted || production_serials.next > UINT64_MAX - 2u) {
				release_pending_creates_unlinked(true);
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
				release_pending_creates_unlinked(true);
				cleanup_wave_on_error();
				return fail(3u, wave_result(ERR_BUSY, 16u));
			}
			PendingWaveSetCreate pc;
			pc.entry = entry;
			pc.shader_rid = unit_rs.secondary_rid;
			pc.shader_set = item.shader_set;
			pc.create_uniforms = std::move(create_uniforms);
			pc.create_sources = std::move(create_sources);
			pc.create_deps = std::move(create_deps);
			pc.has_subrange_source = has_subrange_source;
			pending_creates.push_back(std::move(pc));
		}

		ResolvedWaveSetBind bind;
		bind.resource_slot = item.resource_slot;
		bind.unit_slot = item.unit_slot;
		bind.shader_set = item.shader_set;
		bind.entry = entry;
		bind.has_special = has_special;
		bind.pinned_in_3a = pinned_in_3a;
		bind.compiled_sd_depth_rid = compiled_sd_depth_rid;
		bind.compiled_sd_normal_rid = compiled_sd_normal_rid;
		resolved_set_binds.push_back(bind);
	}

	// Pass 3B: Create all cache-missed UniformSets in ONE Registry unlock/relock batch.
	if (!pending_creates.is_empty()) {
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
		bool any_null_rid = false;
		for (uint32_t pk = 0; pk < pending_creates.size(); ++pk) {
			PendingWaveSetCreate &pc = pending_creates[pk];
			const VectorView<RenderingDevice::ProductionOutputUniformSource> create_sources_view(pc.create_sources.ptr(), pc.create_sources.size());
			pc.rid = rd->_uniform_set_create_qualification(
					VectorView(pc.create_uniforms.ptr(), pc.create_uniforms.size()),
					RID::from_uint64(pc.shader_rid),
					pc.shader_set,
					false,
					&pc.entry->physical,
					&pc.create_deps,
					nullptr,
					nullptr,
					pc.has_subrange_source ? &create_sources_view : nullptr);
			if (pc.rid.is_null()) {
				any_null_rid = true;
				break;
			}
		}
		relock_mutex_after_call();

		// Pass 3C: Single attachment/epoch/resource revalidation pass.
		ProductionAttachment *rechecked = nullptr;
		RenderingDevice *rechecked_rd = nullptr;
		const bool recheck_ok = (production_attachment_locked(p_input->attachment, true, rechecked, rechecked_rd) == OK &&
				rechecked == attachment && rechecked_rd == rd && attachment->serial == saved_att_serial);
		if (any_null_rid || !recheck_ok || production_attachment_is_closing_locked(*attachment, rd) ||
				!revalidate_wave_compile_resources_locked()) {
			release_pending_creates_unlinked(recheck_ok);
			cleanup_wave_on_error(recheck_ok);
			return fail(3u, wave_result(any_null_rid ? ERR_CANT_CREATE : ERR_BUSY, 16u));
		}

		for (uint32_t pk = 0; pk < pending_creates.size(); ++pk) {
			PendingWaveSetCreate &pc = pending_creates[pk];
			PersistentSetEntry *entry = pc.entry;
			entry->rid = pc.rid;
			entry->physical.rid = pc.rid.get_id();
			fill_persistent_set_meta(entry, rd->uniform_set_owner.get_or_null(pc.rid));
			entry->last_used_tick = ++attachment->persistent_set_tick;
			attachment->persistent_set_push_live(entry);
			production_persistent_set_index_deps_locked(*attachment, *entry);
			if (!attachment->persistent_set_lookup.has(entry->key)) {
				attachment->persistent_set_lookup.insert(entry->key, entry);
				attachment->persistent_set_lru_touch(entry);
				pc.entry = nullptr;
			} else {
				attachment->persistent_set_mark_evicted(entry);
				pc.entry = nullptr;
				release_pending_creates_unlinked(true);
				cleanup_wave_on_error();
				return fail(3u, wave_result(ERR_BUSY, 16u));
			}
		}
	}

	// Pass 3D: Validate, pin, and bind all resolved UniformSets into resolved_slots.
	for (uint32_t i = 0; i < resolved_set_binds.size(); ++i) {
		const ResolvedWaveSetBind &bind = resolved_set_binds[i];
		PersistentSetEntry *entry = bind.entry;
		if (!entry || entry->evicted || entry->physical.use_closed.load(std::memory_order_acquire)) {
			cleanup_wave_on_error();
			return fail(3u, wave_result(ERR_BUSY, 16u));
		}
		RenderingDevice::UniformSet *us = rd->uniform_set_owner.get_or_null(entry->rid);
		if (!us || !us->driver_id || !us->shared_textures_to_update.is_empty() || !us->pending_clear_textures.is_empty()) {
			cleanup_wave_on_error();
			return fail(3u, wave_result(ERR_INVALID_DATA, 16u));
		}
		fill_persistent_set_meta(entry, us);
		if (!bind.pinned_in_3a) {
			++entry->pin_count;
			wave->pinned_set_serials.push_back(entry->serial);
			attachment->persistent_set_lru_touch(entry);
		}
		if (bind.has_special) {
			if (CompiledProductionWave::DynamicSetTemplate *tmpl_ptr = wave->dynamic_set_templates.getptr(bind.resource_slot)) {
				tmpl_ptr->default_set_serial = entry->serial;
				if (bind.compiled_sd_depth_rid != 0ull && bind.compiled_sd_normal_rid != 0ull) {
					store_cached_normal_rid(*tmpl_ptr, bind.compiled_sd_depth_rid, bind.compiled_sd_normal_rid);
				}
			}
		}

		ResolvedSlot &rs = resolved_slots[bind.resource_slot];
		rs.kind = SlotKind::SET;
		rs.primary_rid = entry->rid.get_id();
		rs.backing_serial = entry->serial;
		rs.unit_slot = bind.unit_slot;
		rs.shader_set = bind.shader_set;
		rs.uniform_set = us;
		rs.set_entry = entry;
	}
	if (!pending_creates.is_empty()) {
		production_persistent_sets_evict_lru_locked(*attachment);
	}

	const uint32_t bank_count = wave->dual_parity ? 2u : 1u;

	// Stage 4: Pre-build FrameParamRing scatter copies per parity bank.
	HashSet<RDG::ResourceTracker *> upload_dst_seen[2];
	if (p_input->scatter_copy_count > 0u) {
		const uint32_t est_upload_trackers = MIN(p_input->scatter_copy_count, uint32_t(resolved_slots.size()));
		for (uint32_t b = 0; b < bank_count; ++b) {
			wave->banks[b].scatter_copies.reserve(p_input->scatter_copy_count);
			if (est_upload_trackers > 0u) {
				wave->banks[b].upload_dst_trackers.reserve(est_upload_trackers);
				upload_dst_seen[b].reserve(est_upload_trackers + (est_upload_trackers >> 1));
			}
		}
	}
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
			const uint32_t req_end = sc.src_slab_offset + sc.byte_size;
			if (req_end > bank.min_required_param_slab_bytes) {
				bank.min_required_param_slab_bytes = req_end;
			}
			push_unique_tracker(bank.upload_dst_trackers, upload_dst_seen[b], dst_rs.buffer->draw_tracker);
		}
	}
	// Sort scatter copies by (dst_driver_id, dst_byte_offset) ascending at compile time so
	// Vulkan's BDA command_copy_buffer_batch sees grouped, strictly non-decreasing dst_offset
	// per destination buffer and never false-splits into multiple compute dispatch + barrier waves.
	// All scatter copies read exclusively from wave->param_ring_buf (never a dst storage buffer),
	// so reordering preserves exact semantics whenever dst intervals on the same dst_driver_id are
	// pairwise disjoint; fall back to keeping original order if any two copies overlap on the same dst.
	for (uint32_t b = 0; b < bank_count; ++b) {
		LocalVector<CompiledProductionWave::ScatterCopyTemplate> &copies = wave->banks[b].scatter_copies;
		if (copies.size() > 1u) {
			LocalVector<CompiledProductionWave::ScatterCopyTemplate> sorted(copies);
			std::sort(sorted.ptr(), sorted.ptr() + sorted.size(),
					[](const CompiledProductionWave::ScatterCopyTemplate &p_a, const CompiledProductionWave::ScatterCopyTemplate &p_b) {
						if (p_a.dst_driver_id.id != p_b.dst_driver_id.id) {
							return p_a.dst_driver_id.id < p_b.dst_driver_id.id;
						}
						if (p_a.dst_byte_offset != p_b.dst_byte_offset) {
							return p_a.dst_byte_offset < p_b.dst_byte_offset;
						}
						return p_a.src_slab_offset < p_b.src_slab_offset;
					});
			bool has_dst_overlap = false;
			for (uint32_t i = 1u; i < sorted.size(); ++i) {
				const CompiledProductionWave::ScatterCopyTemplate &prev = sorted[i - 1u];
				const CompiledProductionWave::ScatterCopyTemplate &curr = sorted[i];
				if (prev.dst_driver_id.id == curr.dst_driver_id.id &&
						curr.dst_byte_offset < prev.dst_byte_offset + uint64_t(prev.byte_size)) {
					has_dst_overlap = true;
					break;
				}
			}
			if (!has_dst_overlap) {
				copies = std::move(sorted);
			}
		}
	}

	// Stage 5: Pre-bake RDG compute instruction stream per parity bank.
	// Collect commutative write-only atomic sink trackers exempt from false WAW barriers:
	// 1) Do NOT exempt OR_FAULT StatusRing gather trackers by byte-size heuristic:
	//    both 4-byte PersistentInstanceFaultGate / OutputVersionGate buffers and multi-part
	//    packed pub_zero buffers (including 8-16B gate-only tail chunks) carry gates read via
	//    atomicOr(..., 0u) through READ_WRITE bindings — invisible to !usage_is_write scans —
	//    and non-overlapping sub-ranges already parallelize via draw_trackers_ranges in
	//    check_tracker_range.
	// 2) Attachment-global RecordRing stats/payload buffers (exempted per bank only when NO
	//    dispatch in that bank binds them as READ_ONLY or indirect).
	HashSet<RDG::ResourceTracker *> waw_exempt_trackers;
	auto resolve_storage_tracker = [&](uint64_t p_rid) -> RDG::ResourceTracker * {
		if (p_rid == 0ull) {
			return nullptr;
		}
		const RenderingDevice::Buffer *rbuf = rd->storage_buffer_owner.get_or_null(RID::from_uint64(p_rid));
		return rbuf ? rbuf->draw_tracker : nullptr;
	};
	RDG::ResourceTracker *const ring_stats_tracker = resolve_storage_tracker(attachment->cached_ring_stats_rid);
	RDG::ResourceTracker *const ring_payload_tracker = resolve_storage_tracker(attachment->cached_ring_payload_rid);

	const uint32_t est_trackers = MIN(p_input->storage_count, uint32_t(resolved_slots.size()));
	const uint32_t est_sets = MIN(p_input->set_count, uint32_t(resolved_slots.size()));
	for (uint32_t b = 0; b < bank_count; ++b) {
		uint32_t raw_edges = 0u;
		uint32_t war_edges = 0u;
		uint32_t waw_edges = 0u;
		struct TrackerHistInfo {
			uint32_t count = 0u;
			uint64_t bytes = 0ull;
			const char *kind = "storage";
		};
		HashMap<RDG::ResourceTracker *, TrackerHistInfo> tracker_hist;
		auto classify_tracker = [&](RDG::ResourceTracker *p_trk, bool p_indirect, uint64_t p_bytes) -> TrackerHistInfo {
			TrackerHistInfo info;
			info.bytes = p_bytes;
			if (p_trk == ring_stats_tracker) {
				info.kind = "ring_stats";
			} else if (p_trk == ring_payload_tracker) {
				info.kind = "ring_payload";
			} else if (waw_exempt_trackers.has(p_trk)) {
				info.kind = "waw_exempt";
			} else if (p_indirect) {
				info.kind = "indirect";
			} else {
				info.kind = "storage";
			}
			return info;
		};
		auto record_conflict = [&](RDG::ResourceTracker *p_trk, bool p_indirect, uint64_t p_bytes) {
			if (TrackerHistInfo *found = tracker_hist.getptr(p_trk)) {
				++found->count;
				if (p_indirect) {
					found->kind = "indirect";
				}
				if (p_bytes > found->bytes) {
					found->bytes = p_bytes;
				}
			} else {
				TrackerHistInfo info = classify_tracker(p_trk, p_indirect, p_bytes);
				info.count = 1u;
				tracker_hist.insert(p_trk, info);
			}
		};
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
			bool ring_stats_waw_exempt = (ring_stats_tracker != nullptr);
			bool ring_payload_waw_exempt = (ring_payload_tracker != nullptr);
			if (ring_stats_waw_exempt || ring_payload_waw_exempt) {
				for (uint32_t k = 0; k < bank_disps.size() && (ring_stats_waw_exempt || ring_payload_waw_exempt); ++k) {
					const AngeProductionWaveDispatchItemV1 &d = p_input->dispatches[bank_disps[k].orig_index];
					for (uint32_t si = 0; si < d.set_count; ++si) {
						const RenderingDevice::UniformSet *us = resolved_slots[d.first_set_slot + si].uniform_set;
						for (int ti = 0; ti < us->draw_trackers.size(); ++ti) {
							if (usage_is_write(us->draw_trackers_usage[ti])) {
								continue;
							}
							RDG::ResourceTracker *trk = us->draw_trackers[ti];
							if (ring_stats_waw_exempt && trk == ring_stats_tracker) {
								ring_stats_waw_exempt = false;
							}
							if (ring_payload_waw_exempt && trk == ring_payload_tracker) {
								ring_payload_waw_exempt = false;
							}
						}
					}
					if ((d.flags & ANGE_WAVE_DISPATCH_INDIRECT_V1) != 0u) {
						RDG::ResourceTracker *ind_trk = resolved_slots[d.groups_x].buffer->draw_tracker;
						if (ring_stats_waw_exempt && ind_trk == ring_stats_tracker) {
							ring_stats_waw_exempt = false;
						}
						if (ring_payload_waw_exempt && ind_trk == ring_payload_tracker) {
							ring_payload_waw_exempt = false;
						}
					}
				}
			}

			struct RangeLevel {
				uint64_t offset = 0;
				uint64_t size = 0; // 0 == whole buffer (conservatively conflicts with all ranges on tracker).
				uint32_t level = 0;
			};
			auto ranges_overlap = [](uint64_t p_off_a, uint64_t p_size_a, uint64_t p_off_b, uint64_t p_size_b) -> bool {
				return wave_ranges_overlap(p_off_a, p_size_a, p_off_b, p_size_b);
			};
			HashMap<RDG::ResourceTracker *, LocalVector<RangeLevel>> last_write_ranges;
			HashMap<RDG::ResourceTracker *, LocalVector<RangeLevel>> last_read_ranges;
			if (est_trackers > 0u) {
				const uint32_t level_map_cap = est_trackers + (est_trackers >> 1) + 4u;
				last_write_ranges.reserve(level_map_cap);
				last_read_ranges.reserve(level_map_cap);
			}
			for (uint32_t k = 0; k < bank_disps.size(); ++k) {
				const AngeProductionWaveDispatchItemV1 &d = p_input->dispatches[bank_disps[k].orig_index];
				uint32_t lvl = 0u;
				auto check_tracker_range = [&](RDG::ResourceTracker *p_trk, RDG::ResourceUsage p_usage, uint64_t p_off, uint64_t p_size) {
					if (!p_trk) {
						return;
					}
					const bool is_write = usage_is_write(p_usage);
					const bool is_waw_exempt = is_write &&
							(waw_exempt_trackers.has(p_trk) ||
									(ring_stats_waw_exempt && p_trk == ring_stats_tracker) ||
									(ring_payload_waw_exempt && p_trk == ring_payload_tracker));
					if (!is_waw_exempt) {
						if (const LocalVector<RangeLevel> *w_ranges = last_write_ranges.getptr(p_trk)) {
							for (uint32_t ri = 0; ri < w_ranges->size(); ++ri) {
								const RangeLevel &rl = (*w_ranges)[ri];
								if (ranges_overlap(p_off, p_size, rl.offset, rl.size)) {
									if (rl.level + 1u > lvl) {
										lvl = rl.level + 1u;
										if (is_write) {
											++waw_edges;
										} else {
											++raw_edges;
										}
										record_conflict(p_trk, p_usage == RDG::RESOURCE_USAGE_INDIRECT_BUFFER_READ, p_size);
									}
								}
							}
						}
					}
					if (is_write) {
						if (const LocalVector<RangeLevel> *r_ranges = last_read_ranges.getptr(p_trk)) {
							for (uint32_t ri = 0; ri < r_ranges->size(); ++ri) {
								const RangeLevel &rl = (*r_ranges)[ri];
								if (ranges_overlap(p_off, p_size, rl.offset, rl.size)) {
									if (rl.level + 1u > lvl) {
										lvl = rl.level + 1u;
										++war_edges;
										record_conflict(p_trk, false, p_size);
									}
								}
							}
						}
					}
				};
				for (uint32_t si = 0; si < d.set_count; ++si) {
					const RenderingDevice::UniformSet *us = resolved_slots[d.first_set_slot + si].uniform_set;
					const bool has_ranges = (us->draw_trackers_ranges.size() == us->draw_trackers.size());
					for (int ti = 0; ti < us->draw_trackers.size(); ++ti) {
						const uint64_t range_off = has_ranges ? us->draw_trackers_ranges[ti].offset : 0ull;
						const uint64_t range_size = has_ranges ? us->draw_trackers_ranges[ti].size : 0ull;
						check_tracker_range(us->draw_trackers[ti], us->draw_trackers_usage[ti], range_off, range_size);
					}
				}
				if ((d.flags & ANGE_WAVE_DISPATCH_INDIRECT_V1) != 0u) {
					check_tracker_range(resolved_slots[d.groups_x].buffer->draw_tracker, RDG::RESOURCE_USAGE_INDIRECT_BUFFER_READ, uint64_t(d.groups_y), 12ull);
				}
				bank_disps[k].level = lvl;
				auto record_tracker_range = [&](RDG::ResourceTracker *p_trk, RDG::ResourceUsage p_usage, uint64_t p_off, uint64_t p_size) {
					if (!p_trk) {
						return;
					}
					LocalVector<RangeLevel> &ranges = usage_is_write(p_usage) ? last_write_ranges[p_trk] : last_read_ranges[p_trk];
					if (p_size == 0ull || p_size == UINT64_MAX) {
						uint32_t max_lvl = lvl;
						for (uint32_t ri = 0; ri < ranges.size(); ++ri) {
							max_lvl = MAX(max_lvl, ranges[ri].level);
						}
						ranges.clear();
						ranges.push_back({ 0ull, 0ull, max_lvl });
						return;
					}
					for (uint32_t ri = 0; ri < ranges.size(); ++ri) {
						if (ranges[ri].offset == p_off && ranges[ri].size == p_size) {
							ranges[ri].level = MAX(ranges[ri].level, lvl);
							return;
						}
					}
					ranges.push_back({ p_off, p_size, lvl });
				};
				for (uint32_t si = 0; si < d.set_count; ++si) {
					const RenderingDevice::UniformSet *us = resolved_slots[d.first_set_slot + si].uniform_set;
					const bool has_ranges = (us->draw_trackers_ranges.size() == us->draw_trackers.size());
					for (int ti = 0; ti < us->draw_trackers.size(); ++ti) {
						const uint64_t range_off = has_ranges ? us->draw_trackers_ranges[ti].offset : 0ull;
						const uint64_t range_size = has_ranges ? us->draw_trackers_ranges[ti].size : 0ull;
						record_tracker_range(us->draw_trackers[ti], us->draw_trackers_usage[ti], range_off, range_size);
					}
				}
				if ((d.flags & ANGE_WAVE_DISPATCH_INDIRECT_V1) != 0u) {
					record_tracker_range(resolved_slots[d.groups_x].buffer->draw_tracker, RDG::RESOURCE_USAGE_INDIRECT_BUFFER_READ, uint64_t(d.groups_y), 12ull);
				}
			}
		}

		// Stable sort by (wave_level, pipeline_rid, push_bytes, push_blob) so independent
		// sibling dispatches share 1 pipeline bind and keep identical push constants contiguous.
		std::stable_sort(bank_disps.ptr(), bank_disps.ptr() + bank_disps.size(), [&](const PendingDisp &a, const PendingDisp &c) {
			if (a.level != c.level) {
				return a.level < c.level;
			}
			if (a.pipeline_rid != c.pipeline_rid) {
				return a.pipeline_rid < c.pipeline_rid;
			}
			const AngeProductionWaveDispatchItemV1 &da = p_input->dispatches[a.orig_index];
			const AngeProductionWaveDispatchItemV1 &dc = p_input->dispatches[c.orig_index];
			if (da.push_bytes != dc.push_bytes) {
				return da.push_bytes < dc.push_bytes;
			}
			const bool a_has_blob = (da.push_bytes > 0u && p_input->default_push_blob != nullptr &&
					da.push_blob_offset != UINT32_MAX);
			const bool c_has_blob = (dc.push_bytes > 0u && p_input->default_push_blob != nullptr &&
					dc.push_blob_offset != UINT32_MAX);
			if (a_has_blob != c_has_blob) {
				return a_has_blob < c_has_blob;
			}
			if (a_has_blob) {
				const int cmp = memcmp(
						p_input->default_push_blob + da.push_blob_offset,
						p_input->default_push_blob + dc.push_blob_offset,
						da.push_bytes);
				if (cmp != 0) {
					return cmp < 0;
				}
			}
			return false;
		});

		bank.compute_list.instructions.reserve(bank_disps.size() * 192u);
		HashMap<RDG::ResourceTracker *, uint32_t> compute_tracker_indices;
		if (est_trackers > 0u) {
			bank.compute_list.trackers.reserve(est_trackers + 4u);
			bank.compute_list.usages.reserve(est_trackers + 4u);
			compute_tracker_indices.reserve(est_trackers + (est_trackers >> 1) + 4u);
		}
		if (est_sets > 0u) {
			bank.set_patch_offsets.reserve(est_sets + (est_sets >> 1));
		}
		LocalVector<RDD::UniformSetID> run_ids;
		// RDG tracks and rebinds bound_pipeline on intra-list command buffer splits
		// (rendering_device_graph.cpp), so consecutive wave levels sharing a pipeline
		// can safely elide redundant TYPE_BIND_PIPELINE instructions across all drivers.
		const bool keep_pipeline_across_levels = (rd->driver != nullptr);
		uint32_t prev_level = UINT32_MAX;
		RDD::PipelineID last_pipeline;
		for (uint32_t k = 0; k < bank_disps.size(); ++k) {
			const PendingDisp &pd = bank_disps[k];
			const AngeProductionWaveDispatchItemV1 &d = p_input->dispatches[pd.orig_index];
			const ResolvedSlot &unit_rs = resolved_slots[d.unit_slot];
			const RenderingDevice::ComputePipeline *pipe = unit_rs.pipeline;

			if (prev_level != UINT32_MAX && pd.level != prev_level) {
				bool next_level_has_indirect = false;
				for (uint32_t m = k; m < bank_disps.size() && bank_disps[m].level == pd.level; ++m) {
					if ((p_input->dispatches[bank_disps[m].orig_index].flags & ANGE_WAVE_DISPATCH_INDIRECT_V1) != 0u) {
						next_level_has_indirect = true;
						break;
					}
				}
				if (next_level_has_indirect) {
					bank.compute_list.emit_memory_barrier();
				} else {
					bank.compute_list.emit_memory_barrier_compute_only();
				}
				++bank.barrier_count;
				// Reset pipeline tracking across wave-level boundaries on backends that may
				// split command buffers intra-list (max_barriers_per_command_buffer > 0 or
				// max_dispatches_per_command_buffer > 0) so every wave level starts
				// self-contained. Backends without intra-list command buffer splits preserve
				// the bound compute pipeline across in-place compute memory barriers, so
				// consecutive levels sharing a pipeline can skip the redundant
				// TYPE_BIND_PIPELINE instruction.
				if (!keep_pipeline_across_levels) {
					last_pipeline = RDD::PipelineID();
				}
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
				run_ids.resize(run_len);
				for (uint32_t r = 0; r < run_len; ++r) {
					const ResolvedSlot &set_rs = resolved_slots[run_first_slot + r];
					run_ids[r] = set_rs.uniform_set->driver_id;
					// Dynamic scene_depth sets supply their active UniformSet's RDG trackers at execute time
					// (either from the live override or the default entry) so retiring a stale compile-time
					// Frame-0 depth snapshot never leaves dangling ResourceTracker* pointers in bank.compute_list.
					const CompiledProductionWave::DynamicSetTemplate *dyn_tmpl = wave->dynamic_set_templates.getptr(run_first_slot + r);
					if (!dyn_tmpl || !dyn_tmpl->has_scene_depth) {
						for (int ti = 0; ti < set_rs.uniform_set->draw_trackers.size(); ++ti) {
							bank.compute_list.add_usage_indexed(set_rs.uniform_set->draw_trackers[ti], set_rs.uniform_set->draw_trackers_usage[ti], compute_tracker_indices);
						}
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
				bank.compute_list.add_usage_indexed(ind_rs.buffer->draw_tracker, RDG::RESOURCE_USAGE_INDIRECT_BUFFER_READ, compute_tracker_indices);
				bank.compute_list.emit_dispatch_indirect(ind_rs.buffer->driver_id, d.groups_y);
			} else {
				bank.compute_list.emit_dispatch(d.groups_x, d.groups_y, d.groups_z);
			}
			++bank.dispatch_count;
		}
		if (!deferred_barrier_hist.emit && bank.barrier_count >= 10u) {
			deferred_barrier_hist.emit = true;
			deferred_barrier_hist.bank = b;
			deferred_barrier_hist.dispatches = bank.dispatch_count;
			deferred_barrier_hist.barriers = bank.barrier_count;
			deferred_barrier_hist.raw_edges = raw_edges;
			deferred_barrier_hist.war_edges = war_edges;
			deferred_barrier_hist.waw_edges = waw_edges;
			for (const KeyValue<RDG::ResourceTracker *, TrackerHistInfo> &tkv : tracker_hist) {
				if (tkv.value.count > deferred_barrier_hist.top_count) {
					deferred_barrier_hist.top_count = tkv.value.count;
					deferred_barrier_hist.top_kind = tkv.value.kind;
					deferred_barrier_hist.top_bytes = tkv.value.bytes;
				}
			}
		}
	}

	// Stage 6: Pre-build coalesced StatusRing gathers per parity bank.
	if (wave->status_ring_enabled) {
		HashSet<RDG::ResourceTracker *> status_src_seen[2];
		if (p_input->status_gather_count > 0u) {
			const uint32_t est_status_trackers = MIN(p_input->status_gather_count, uint32_t(resolved_slots.size()));
			for (uint32_t b = 0; b < bank_count; ++b) {
				wave->banks[b].status_gathers.reserve(p_input->status_gather_count);
				if (est_status_trackers > 0u) {
					wave->banks[b].status_src_trackers.reserve(est_status_trackers);
					status_src_seen[b].reserve(est_status_trackers + (est_status_trackers >> 1));
				}
			}
		}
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
				push_unique_tracker(bank.status_src_trackers, status_src_seen[b], src_rs.buffer->draw_tracker);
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
		// Sort status gathers by dst_byte_offset ascending at compile time so
		// Vulkan's BDA command_copy_buffer_batch sees strictly non-decreasing
		// dst_offset on status_ring_buf and never false-splits into multiple
		// compute dispatch + barrier waves.
		for (uint32_t b = 0; b < bank_count; ++b) {
			LocalVector<RDD::WaveStatusGatherDesc> &gathers = wave->banks[b].status_gathers;
			if (gathers.size() > 1u) {
				std::sort(gathers.ptr(), gathers.ptr() + gathers.size(),
						[](const RDD::WaveStatusGatherDesc &p_a, const RDD::WaveStatusGatherDesc &p_b) {
							if (p_a.dst_byte_offset != p_b.dst_byte_offset) {
								return p_a.dst_byte_offset < p_b.dst_byte_offset;
							}
							return p_a.src_byte_offset < p_b.src_byte_offset;
						});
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
	unregister_wave_compiling_locked();
	production_serials.take(wave->wave_serial);
	deferred_barrier_hist.wave_serial = wave->wave_serial;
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
	if ((p_input->flags & ANGE_WAVE_EXEC_INTERNAL_RUN_AUX_V1) != 0u) {
		const auto callback = reinterpret_cast<AngeProductionWaveAuxCallbackV1>(const_cast<void *>(p_input->param_slab));
		void *userdata = const_cast<void *>(static_cast<const void *>(p_input->set_overrides));
		if (!callback) {
			r_result->status = wave_result(ERR_INVALID_PARAMETER, 2u);
			return r_result->status;
		}
		GDExtensionProductionAttachmentRefV1 att_ref{};
		att_ref.registry_instance = p_input->wave.registry_instance;
		att_ref.handle_serial = p_input->wave.wave_serial;
		Lock lock(*this);
		ProductionAttachment *attachment = nullptr;
		RenderingDevice *rd = nullptr;
		Error err = production_attachment_locked(att_ref, true, attachment, rd);
		if (err != OK || !attachment || !rd) {
			r_result->status = wave_result(err == OK ? ERR_INVALID_DATA : err, 16u);
			return r_result->status;
		}
		if (rd->render_thread_id != Thread::get_caller_id() ||
				production_attachment_is_closing_locked(*attachment, rd) || !rd->driver || rd->frames.is_empty() ||
				rd->production_finalization_started.load(std::memory_order_acquire) ||
				rd->_recording_fatal_error() != OK ||
				rd->frame_wait_native_code_valid.load(std::memory_order_acquire) ||
				rd->frame_wait_draining.load(std::memory_order_acquire) ||
				rd->production_recording_request != nullptr) {
			r_result->status = wave_result(ERR_UNAVAILABLE, 16u);
			return r_result->status;
		}
		RenderingDevice *target_rd = rd;
		unlock_mutex_for_call();
		struct AuxPreAppendScope {
			RenderingDevice &rd_ref;
			bool previous = false;
			explicit AuxPreAppendScope(RenderingDevice &p_rd) :
					rd_ref(p_rd), previous(p_rd.production_output_fast_refresh.aux_pre_append_active) {
				rd_ref.production_output_fast_refresh.aux_pre_append_active = true;
			}
			~AuxPreAppendScope() {
				rd_ref.production_output_fast_refresh.aux_pre_append_active = previous;
			}
		};
		{
			AuxPreAppendScope aux_scope(*target_rd);
			callback(userdata);
		}
		relock_mutex_after_call();
		r_result->status = wave_result(OK);
		return r_result->status;
	}
	if (p_input->wave.registry_instance != instance || p_input->wave.wave_serial == 0ull) {
		r_result->status = wave_result(ERR_DOES_NOT_EXIST, 16u);
		return r_result->status;
	}

	DeferredDepthLeaseReleaser deferred_depth_releases;
	Lock lock(*this);
	ProductionAttachment *attachment = nullptr;
	CompiledProductionWave *wave = nullptr;
	if (const LocalVector<uint32_t> *active_slots = production_active_attachment_slots(*this)) {
		for (uint32_t slot : *active_slots) {
			ProductionAttachment *cand = production_attachments[slot];
			if (!cand || !cand->resident_waves) {
				continue;
			}
			if (CompiledProductionWave **found = cand->resident_waves->waves.getptr(p_input->wave.wave_serial)) {
				attachment = cand;
				wave = *found;
				break;
			}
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
		if (!production_wave_revalidate_physical_locked(*attachment, *rd, *wave)) {
			r_result->exec_state = ANGE_WAVE_EXEC_STALE_PHYSICAL_EPOCH_V1;
			r_result->status = wave_result(OK);
			return r_result->status;
		}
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
	const CompiledProductionWave::BankPlan &exec_bank_check = wave->banks[parity_bank];
	if (p_input->param_slab_bytes > wave->param_slab_bytes ||
			(!exec_bank_check.scatter_copies.is_empty() && p_input->param_slab_bytes < exec_bank_check.min_required_param_slab_bytes)) {
		r_result->status = wave_result(ERR_INVALID_PARAMETER, 2u);
		return r_result->status;
	}

	// Ring-slot availability check (lock-free atomic acquire).
	// Waves with neither a StatusRing nor a FrameParamRing never touch ring-slot
	// memory and never register a completion callback, so they must not check or
	// stamp slot_submitted_internal_seq (otherwise execution #ring_depth+1 would
	// hit ANGE_WAVE_EXEC_RING_FULL_BUSY_V1 permanently).
	const bool uses_ring = wave->status_ring_enabled || (wave->param_ring_buf.id != 0);
	const uint64_t next_internal_seq = wave->internal_submit_seq + 1u;
	const uint32_t ring_slot = uses_ring ? uint32_t((next_internal_seq - 1u) % wave->ring_depth) : 0u;
	if (uses_ring) {
		const uint64_t prev_slot_seq = wave->slot_submitted_internal_seq[ring_slot];
		if (prev_slot_seq != 0u && wave->shared_state->completed_internal_seq.load(std::memory_order_acquire) < prev_slot_seq) {
			// On Vulkan, wave completion callbacks are dispatched lazily when fences are polled.
			// Waves using FrameParamRing without StatusRing (e.g. non-final chunks of a multi-chunk
			// wave) are not polled via production_wave_poll_status_v1(), so poll completed fences
			// once before declaring the ring slot busy.
			rd->driver->poll_wave_completions();
			if (wave->shared_state->completed_internal_seq.load(std::memory_order_acquire) < prev_slot_seq) {
				r_result->exec_state = ANGE_WAVE_EXEC_RING_FULL_BUSY_V1;
				r_result->status = wave_result(OK);
				return r_result->status;
			}
		}
	}

	// Phase 1 (slow-path pre-pass, zero unlocks on steady-state hit):
	// Resolve normal_texture RIDs (for TRIPLE / want_normal overrides) and create missing
	// PersistentSetEntry objects on demand when live scene_depth rotates to a new generation,
	// so live scene_depth waves stay resident without falling back or breaking ABI.
	if (p_input->set_override_count > 0u) {
		const uint64_t target_att_serial = attachment->serial;
		const uint64_t target_wave_serial = wave->wave_serial;
		RenderingDevice *target_rd = rd;
		auto reverify_after_unlock = [&]() -> bool {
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
				return false;
			}
			if (device_records[attachment->device].epoch != wave->compiled_device_epoch ||
					attachment->library_generation != wave->compiled_library_generation ||
					production_attachment_is_closing_locked(*attachment, rd)) {
				r_result->exec_state = ANGE_WAVE_EXEC_STALE_DEVICE_EPOCH_V1;
				r_result->status = wave_result(OK);
				return false;
			}
			if (!rd->driver || rd->frames.is_empty() ||
					rd->production_finalization_started.load(std::memory_order_acquire) ||
					rd->_recording_error() != OK ||
					rd->draw_list.active || rd->compute_list.active || rd->raytracing_list.active) {
				r_result->exec_state = ANGE_WAVE_EXEC_FALLBACK_REQUIRED_V1;
				r_result->status = wave_result(OK);
				return false;
			}
			if (unlikely(retained_physical_epoch.load(std::memory_order_acquire) != wave->compiled_retained_physical_epoch)) {
				if (!production_wave_revalidate_physical_locked(*attachment, *rd, *wave)) {
					r_result->exec_state = ANGE_WAVE_EXEC_STALE_PHYSICAL_EPOCH_V1;
					r_result->status = wave_result(OK);
					return false;
				}
			}
			for (uint32_t ei = 0; ei < wave->external_storage_rids.size(); ++ei) {
				const RenderingDevice::Buffer *ebuf = rd->storage_buffer_owner.get_or_null(wave->external_storage_rids[ei]);
				if (unlikely(!ebuf || !ebuf->driver_id || !ebuf->draw_tracker ||
							ebuf->native_immutable_retire_requested || ebuf->transfer_worker_index >= 0)) {
					r_result->exec_state = ANGE_WAVE_EXEC_STALE_PHYSICAL_EPOCH_V1;
					r_result->status = wave_result(OK);
					return false;
				}
			}
			return true;
		};

		for (uint32_t i = 0; i < p_input->set_override_count; ++i) {
			const AngeProductionWaveDynamicSetOverrideV1 &ov = p_input->set_overrides[i];
			if (ov.override_kind != ANGE_WAVE_OVERRIDE_SCENE_DEPTH_PAIR_V1 &&
					ov.override_kind != ANGE_WAVE_OVERRIDE_SCENE_DEPTH_TRIPLE_V1) {
				continue;
			}
			const LocalVector<uint32_t> *pre_patch_offsets = wave->banks[parity_bank].set_patch_offsets.getptr(ov.compiled_set_slot);
			if (!pre_patch_offsets || pre_patch_offsets->is_empty()) {
				continue;
			}
			CompiledProductionWave::DynamicSetTemplate *tmpl = wave->dynamic_set_templates.getptr(ov.compiled_set_slot);
			if (!tmpl || !tmpl->has_scene_depth || ov.primary_rid == 0ull || ov.secondary_rid == 0ull) {
				continue;
			}
			const bool want_triple = (ov.override_kind == ANGE_WAVE_OVERRIDE_SCENE_DEPTH_TRIPLE_V1) || tmpl->want_normal;
			const uint32_t req_bindings = want_triple ? 3u : 2u;
			if (tmpl->base_key.size() < req_bindings || tmpl->scene_depth_binding_count != req_bindings) {
				continue;
			}
			const RID meta_rid = RID::from_uint64(ov.primary_rid);
			const RID depth_rid = RID::from_uint64(ov.secondary_rid);
			const RenderingDevice::Buffer *meta_buf = rd->storage_buffer_owner.get_or_null(meta_rid);
			if (!meta_buf || !meta_buf->driver_id || !rd->texture_is_valid(depth_rid)) {
				continue;
			}

			uint64_t normal_rid_u64 = 0ull;
			if (want_triple) {
				normal_rid_u64 = lookup_cached_normal_rid(*tmpl, ov.secondary_rid, rd);
				if (normal_rid_u64 == 0ull) {
					const RID vp_rid = RID::from_uint64(tmpl->viewport_rid);
					unlock_mutex_for_call();
					target_rd->_thread_safe_.unlock();
					RID resolved_normal;
					if (auto *cs = RendererRD::ParticlesCollisionSceneRD::get_for_device(target_rd)) {
						if (cs->is_initialized()) {
							resolved_normal = cs->get_depth_snapshot_normal_texture(vp_rid);
						}
					}
					target_rd->_thread_safe_.lock();
					relock_mutex_after_call();
					if (!reverify_after_unlock()) {
						return r_result->status;
					}
					tmpl = wave->dynamic_set_templates.getptr(ov.compiled_set_slot);
					if (!tmpl || !resolved_normal.is_valid() || !rd->texture_is_valid(resolved_normal)) {
						continue;
					}
					normal_rid_u64 = resolved_normal.get_id();
					store_cached_normal_rid(*tmpl, ov.secondary_rid, normal_rid_u64);
				}
			}

			thread_local PersistentSetKey tls_pre_key;
			tls_pre_key = tmpl->base_key;
			PersistentSetBindingKey *pkb = tls_pre_key.data();
			pkb[0].rid = ov.primary_rid;
			pkb[0].backing_serial = WAVE_PERSISTENT_SET_EXTERNAL_SERIAL;
			pkb[1].rid = ov.secondary_rid;
			pkb[1].backing_serial = WAVE_PERSISTENT_SET_EXTERNAL_SERIAL;
			if (want_triple) {
				pkb[2].rid = normal_rid_u64;
				pkb[2].backing_serial = WAVE_PERSISTENT_SET_EXTERNAL_SERIAL;
			}
			tls_pre_key.cached_hash64 = 0ull;

			bool hit_live = false;
			if (PersistentSetEntry **found = attachment->persistent_set_lookup.getptr(tls_pre_key)) {
				PersistentSetEntry *fe = *found;
				if (fe && !fe->evicted && !fe->physical.use_closed.load(std::memory_order_relaxed)) {
					const RenderingDevice::UniformSet *fus = rd->uniform_set_owner.get_or_null(fe->rid);
					if (fus && fus->driver_id && fus->shared_textures_to_update.is_empty() && fus->pending_clear_textures.is_empty()) {
						hit_live = true;
					}
				}
			}
			if (hit_live) {
				continue;
			}

			// Create the live SceneDepth Set-1 on miss so resident wave execution never falls back on new frames.
			const RID shader_rid = RID::from_uint64(tmpl->shader_rid);
			const RenderingDevice::Shader *sh = rd->shader_owner.get_or_null(shader_rid);
			if (!sh || !sh->driver_id || !sh->qualification_return ||
					sh->qualification_return->use_closed.load(std::memory_order_acquire) ||
					tmpl->shader_set >= uint32_t(sh->uniform_sets.size()) ||
					req_bindings + tmpl->tail_uniforms.size() != uint32_t(sh->uniform_sets[tmpl->shader_set].size()) ||
					production_serials.exhausted || production_serials.next > UINT64_MAX - 2u) {
				continue;
			}
			LocalVector<RenderingDevice::Uniform> ov_uniforms;
			LocalVector<RenderingDevice::ProductionOutputUniformSource> ov_sources;
			bool ov_has_subrange = false;
			ov_uniforms.reserve(req_bindings + tmpl->tail_uniforms.size());
			ov_sources.reserve(req_bindings + tmpl->tail_sources.size());
			ov_uniforms.push_back(RenderingDevice::Uniform(RenderingDevice::UNIFORM_TYPE_STORAGE_BUFFER, 0, meta_rid));
			ov_sources.push_back(RenderingDevice::ProductionOutputUniformSource{});
			ov_uniforms.push_back(RenderingDevice::Uniform(RenderingDevice::UNIFORM_TYPE_TEXTURE, 1, depth_rid));
			ov_sources.push_back(RenderingDevice::ProductionOutputUniformSource{});
			if (want_triple) {
				ov_uniforms.push_back(RenderingDevice::Uniform(RenderingDevice::UNIFORM_TYPE_TEXTURE, 2, RID::from_uint64(normal_rid_u64)));
				ov_sources.push_back(RenderingDevice::ProductionOutputUniformSource{});
			}
			LocalVector<QualificationPhysicalReturn *> ov_deps;
			ov_deps.push_back(sh->qualification_return);
			for (uint32_t ti = 0; ti < tmpl->tail_uniforms.size(); ++ti) {
				const RenderingDevice::Uniform &tu = tmpl->tail_uniforms[ti];
				ov_uniforms.push_back(tu);
				RenderingDevice::ProductionOutputUniformSource ts;
				if (ti < tmpl->tail_sources.size() && tmpl->tail_sources[ti].byte_size > 0ull) {
					ts.buffer = RID::from_uint64(tmpl->tail_sources[ti].buffer_rid);
					ts.byte_offset = tmpl->tail_sources[ti].byte_offset;
					ts.byte_size = tmpl->tail_sources[ti].byte_size;
					ov_has_subrange = true;
				}
				ov_sources.push_back(ts);
				if (tu.uniform_type == RenderingDevice::UNIFORM_TYPE_STORAGE_BUFFER && tu.get_id_count() == 1u) {
					const RenderingDevice::Buffer *tb = rd->storage_buffer_owner.get_or_null(tu.get_id(0u));
					if (tb && tb->qualification_return && !ov_deps.has(tb->qualification_return)) {
						ov_deps.push_back(tb->qualification_return);
					}
				}
			}
			LocalVector<uint64_t> ov_ext_rids;
			ov_ext_rids.reserve(req_bindings + tmpl->tail_external_rids.size());
			ov_ext_rids.push_back(ov.primary_rid);
			ov_ext_rids.push_back(ov.secondary_rid);
			if (want_triple) {
				ov_ext_rids.push_back(normal_rid_u64);
			}
			for (uint32_t ei = 0; ei < tmpl->tail_external_rids.size(); ++ei) {
				ov_ext_rids.push_back(tmpl->tail_external_rids[ei]);
			}

			PersistentSetEntry *new_entry = memnew(PersistentSetEntry);
			production_serials.take(new_entry->serial);
			production_serials.take(new_entry->physical.serial);
			new_entry->physical.bridge = attachment->serial;
			new_entry->physical.child = new_entry->serial;
			new_entry->key = tls_pre_key;
			new_entry->dependencies = ov_deps;
			new_entry->external_rids = ov_ext_rids;
			if (!rd->_qualification_reserve_free_event(&new_entry->physical)) {
				memdelete(new_entry);
				continue;
			}
			const uint32_t create_shader_set = tmpl->shader_set;
			unlock_mutex_for_call();
			const VectorView<RenderingDevice::ProductionOutputUniformSource> ov_sources_view(ov_sources.ptr(), ov_sources.size());
			const RID created_rid = target_rd->_uniform_set_create_qualification(
					VectorView(ov_uniforms.ptr(), ov_uniforms.size()),
					shader_rid,
					create_shader_set,
					false,
					&new_entry->physical,
					&ov_deps,
					nullptr,
					nullptr,
					ov_has_subrange ? &ov_sources_view : nullptr);
			relock_mutex_after_call();

			ProductionAttachment *rechecked_att = nullptr;
			RenderingDevice *rechecked_rd = nullptr;
			const bool att_ok = (production_attachment_locked({ instance, target_att_serial }, true, rechecked_att, rechecked_rd) == OK &&
					rechecked_att != nullptr && rechecked_rd == target_rd && rechecked_att->serial == target_att_serial);
			if (created_rid.is_null()) {
				target_rd->_qualification_release_free_event(&new_entry->physical);
				memdelete(new_entry);
				if (!reverify_after_unlock()) {
					return r_result->status;
				}
				continue;
			}
			new_entry->rid = created_rid;
			new_entry->physical.rid = created_rid.get_id();
			if (!att_ok || production_attachment_is_closing_locked(*rechecked_att, target_rd)) {
				if (att_ok) {
					rechecked_att->persistent_set_push_live(new_entry);
					production_persistent_set_index_deps_locked(*rechecked_att, *new_entry);
					rechecked_att->persistent_set_mark_evicted(new_entry);
				} else {
					new_entry->physical.use_closed.store(true, std::memory_order_release);
					if (target_rd != nullptr) {
						unlock_mutex_for_call();
						bool should_free = false;
						{
							MutexLock rd_lock(target_rd->_thread_safe_);
							if (RenderingDevice::UniformSet *us = target_rd->uniform_set_owner.get_or_null(created_rid)) {
								if (us->qualification_return == &new_entry->physical) {
									us->qualification_return = nullptr;
								}
								should_free = true;
							}
							if (new_entry->physical.event_capacity_reserved) {
								target_rd->_qualification_release_free_event(&new_entry->physical);
							}
						}
						if (should_free) {
							target_rd->free_rid(created_rid);
						}
						relock_mutex_after_call();
					}
					memdelete(new_entry);
				}
				r_result->exec_state = ANGE_WAVE_EXEC_STALE_DEVICE_EPOCH_V1;
				r_result->status = wave_result(OK);
				return r_result->status;
			}
			fill_persistent_set_meta(new_entry, target_rd->uniform_set_owner.get_or_null(created_rid));
			new_entry->last_used_tick = ++rechecked_att->persistent_set_tick;
			rechecked_att->persistent_set_push_live(new_entry);
			production_persistent_set_index_deps_locked(*rechecked_att, *new_entry);
			if (!rechecked_att->persistent_set_lookup.has(new_entry->key)) {
				rechecked_att->persistent_set_lookup.insert(new_entry->key, new_entry);
				rechecked_att->persistent_set_lru_touch(new_entry);
				production_persistent_sets_evict_lru_locked(*rechecked_att);
			} else {
				rechecked_att->persistent_set_mark_evicted(new_entry);
			}
			if (!reverify_after_unlock()) {
				return r_result->status;
			}
		}
	}

	const CompiledProductionWave::BankPlan &bank = wave->banks[parity_bank];

	// Pre-validate & resolve ALL dynamic push patches and set overrides BEFORE recording any RDG command!
	thread_local LocalVector<RDG::PrecompiledComputeListPatch> tls_patches;
	thread_local LocalVector<RDD::UniformSetID> tls_override_ids;
	thread_local LocalVector<RDG::ResourceTracker *> tls_extra_trackers;
	thread_local LocalVector<RDG::ResourceUsage> tls_extra_usages;
	thread_local LocalVector<uint32_t> tls_overridden_slots;
	tls_patches.clear();
	tls_override_ids.clear();
	tls_extra_trackers.clear();
	tls_extra_usages.clear();
	tls_overridden_slots.clear();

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
		RID rid;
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
				const RID clear_rid = RID::from_uint64(ov.primary_rid);
				RenderingDevice::Buffer *cbuf = rd->storage_buffer_owner.get_or_null(clear_rid);
				const bool qual_closed = cbuf && cbuf->qualification_return &&
						(cbuf->qualification_return->use_closed.load(std::memory_order_acquire) ||
								cbuf->qualification_return->enqueued ||
								cbuf->qualification_return->free_event);
				const bool immut_blocked = rd->native_immutable_resource_is_retiring(clear_rid) ||
						(rd->native_immutable_resource_is_held(clear_rid) && !rd->_production_output_fast_refresh_buffer_permitted(clear_rid));
				if (unlikely(!cbuf || !cbuf->driver_id || qual_closed || immut_blocked ||
							cbuf->native_immutable_retire_requested || cbuf->transfer_worker_index >= 0 ||
							uint64_t(ov.compiled_set_slot) > cbuf->size || (ov.compiled_set_slot & 3u) != 0u)) {
					r_result->exec_state = ANGE_WAVE_EXEC_FALLBACK_REQUIRED_V1;
					r_result->status = wave_result(OK);
					return r_result->status;
				}
				tls_buffer_clears.push_back({ cbuf, clear_rid, ov.compiled_set_slot });
				continue;
			}
			const LocalVector<uint32_t> *patch_offsets = bank.set_patch_offsets.getptr(ov.compiled_set_slot);
			if (!patch_offsets || patch_offsets->is_empty()) {
				continue;
			}
			const RenderingDevice::UniformSet *ov_us = nullptr;
			PersistentSetEntry *ov_entry = nullptr;
			CompiledProductionWave::DynamicSetTemplate *sd_tmpl = nullptr;
			if (ov.override_kind == ANGE_WAVE_OVERRIDE_EXTERNAL_SET_RID_V1) {
				ov_us = rd->uniform_set_owner.get_or_null(RID::from_uint64(ov.primary_rid));
			} else if (ov.override_kind == ANGE_WAVE_OVERRIDE_SCENE_DEPTH_PAIR_V1 ||
					ov.override_kind == ANGE_WAVE_OVERRIDE_SCENE_DEPTH_TRIPLE_V1) {
				sd_tmpl = wave->dynamic_set_templates.getptr(ov.compiled_set_slot);
				if (sd_tmpl && sd_tmpl->has_scene_depth) {
					const bool want_triple = (ov.override_kind == ANGE_WAVE_OVERRIDE_SCENE_DEPTH_TRIPLE_V1) || sd_tmpl->want_normal;
					const uint32_t req_bindings = want_triple ? 3u : 2u;
					if (sd_tmpl->base_key.size() >= req_bindings && sd_tmpl->scene_depth_binding_count == req_bindings) {
						const uint64_t normal_rid_u64 = want_triple ? lookup_cached_normal_rid(*sd_tmpl, ov.secondary_rid, rd) : 0ull;
						if (!want_triple || normal_rid_u64 != 0ull) {
							thread_local PersistentSetKey tls_ov_key;
							tls_ov_key = sd_tmpl->base_key;
							PersistentSetBindingKey *kb = tls_ov_key.data();
							kb[0].rid = ov.primary_rid;
							kb[0].backing_serial = WAVE_PERSISTENT_SET_EXTERNAL_SERIAL;
							kb[1].rid = ov.secondary_rid;
							kb[1].backing_serial = WAVE_PERSISTENT_SET_EXTERNAL_SERIAL;
							if (want_triple) {
								kb[2].rid = normal_rid_u64;
								kb[2].backing_serial = WAVE_PERSISTENT_SET_EXTERNAL_SERIAL;
							}
							tls_ov_key.cached_hash64 = 0ull;
							if (PersistentSetEntry **found = attachment->persistent_set_lookup.getptr(tls_ov_key)) {
								PersistentSetEntry *entry = *found;
								if (entry && !entry->evicted && !entry->physical.use_closed.load(std::memory_order_relaxed)) {
									ov_entry = entry;
									ov_us = rd->uniform_set_owner.get_or_null(entry->rid);
									attachment->persistent_set_lru_touch(entry);
								}
							}
						}
					}
				}
			}
			if (!ov_us || !ov_us->driver_id || !ov_us->shared_textures_to_update.is_empty() || !ov_us->pending_clear_textures.is_empty()) {
				r_result->exec_state = ANGE_WAVE_EXEC_FALLBACK_REQUIRED_V1;
				r_result->status = wave_result(OK);
				return r_result->status;
			}
			tls_overridden_slots.push_back(ov.compiled_set_slot);

			// Once a SceneDepth slot is overridden with a live generation different from the
			// compile-time Frame-0 default, unpin that stale compile-time default and release
			// its stale DepthReadLease so Frame-0 depth is never permanently leaked or pinned.
			if (sd_tmpl && ov_entry && sd_tmpl->default_set_serial != 0ull && sd_tmpl->default_set_serial != ov_entry->serial) {
				if (PersistentSetEntry **def_found = attachment->persistent_sets_by_serial.getptr(sd_tmpl->default_set_serial)) {
					if (*def_found && (*def_found)->pin_count > 0u) {
						--(*def_found)->pin_count;
					}
				}
				(void)wave->pinned_set_serials.erase(sd_tmpl->default_set_serial);
				sd_tmpl->default_set_serial = 0ull;

				if (!wave->scene_depth_leases.is_empty()) {
					uint32_t keep = 0u;
					for (uint32_t li = 0; li < wave->scene_depth_leases.size(); ++li) {
						Ref<RendererRD::ParticlesCollisionSceneRD::DepthReadLease> &l = wave->scene_depth_leases[li];
						const Ref<RendererRD::ParticlesCollisionSceneRD::DepthSnapshotGeneration> g = l.is_valid() ? l->get_generation() : Ref<RendererRD::ParticlesCollisionSceneRD::DepthSnapshotGeneration>();
						const bool matches_live = g.is_valid() && g->meta_buffer.get_id() == ov.primary_rid && g->depth_texture.get_id() == ov.secondary_rid;
						if (!matches_live && l.is_valid()) {
							deferred_depth_releases.rd = rd;
							deferred_depth_releases.leases.push_back(l);
							l.unref();
						} else if (l.is_valid()) {
							if (keep != li) {
								wave->scene_depth_leases[keep] = l;
							}
							++keep;
						}
					}
					wave->scene_depth_leases.resize(keep);
				}

				if (attachment->resident_waves) {
					const uint64_t lease_key = (sd_tmpl->viewport_rid << 1) | (sd_tmpl->want_normal ? 1ull : 0ull);
					bool wave_still_uses_key = false;
					for (const KeyValue<uint32_t, CompiledProductionWave::DynamicSetTemplate> &tkv : wave->dynamic_set_templates) {
						if (tkv.value.has_scene_depth && tkv.value.default_set_serial != 0ull) {
							if (tkv.value.viewport_rid == 0ull ||
									((tkv.value.viewport_rid << 1) | (tkv.value.want_normal ? 1ull : 0ull)) == lease_key) {
								wave_still_uses_key = true;
								break;
							}
						}
					}
					if (!wave_still_uses_key) {
						wave->shared_depth_lease_keys.erase_unordered(lease_key);
					}
					if (Ref<RendererRD::ParticlesCollisionSceneRD::DepthReadLease> *shared_lease =
									attachment->resident_waves->shared_depth_leases.getptr(lease_key)) {
						const Ref<RendererRD::ParticlesCollisionSceneRD::DepthSnapshotGeneration> sg =
								shared_lease->is_valid() ? (*shared_lease)->get_generation() : Ref<RendererRD::ParticlesCollisionSceneRD::DepthSnapshotGeneration>();
						const bool shared_is_stale = sg.is_null() ||
								(sg->meta.flags & RendererRD::SceneDepthSnapshotMeta256::FLAG_PRESENT) == 0u ||
								sg->meta_buffer.get_id() != ov.primary_rid ||
								sg->depth_texture.get_id() != ov.secondary_rid;
						if (shared_is_stale && !resident_pool_uses_shared_depth_key_locked(attachment->resident_waves, lease_key)) {
							if (shared_lease->is_valid()) {
								deferred_depth_releases.rd = rd;
								deferred_depth_releases.leases.push_back(*shared_lease);
							}
							attachment->resident_waves->shared_depth_leases.erase(lease_key);
						}
					}
				}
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

	// For any dynamic scene_depth set used by this bank that was NOT overridden on this call,
	// verify its compile-time default entry is still live and supply its RDG trackers.
	if (!wave->dynamic_set_templates.is_empty()) {
		for (const KeyValue<uint32_t, CompiledProductionWave::DynamicSetTemplate> &kv : wave->dynamic_set_templates) {
			if (!kv.value.has_scene_depth) {
				continue;
			}
			const LocalVector<uint32_t> *slot_offsets = bank.set_patch_offsets.getptr(kv.key);
			if (!slot_offsets || slot_offsets->is_empty()) {
				continue;
			}
			if (tls_overridden_slots.has(kv.key)) {
				continue;
			}
			if (kv.value.default_set_serial == 0ull) {
				r_result->exec_state = ANGE_WAVE_EXEC_STALE_PHYSICAL_EPOCH_V1;
				r_result->status = wave_result(OK);
				return r_result->status;
			}
			PersistentSetEntry **def_found = attachment->persistent_sets_by_serial.getptr(kv.value.default_set_serial);
			if (!def_found || !*def_found || (*def_found)->evicted ||
					(*def_found)->physical.use_closed.load(std::memory_order_acquire)) {
				r_result->exec_state = ANGE_WAVE_EXEC_STALE_PHYSICAL_EPOCH_V1;
				r_result->status = wave_result(OK);
				return r_result->status;
			}
			const RenderingDevice::UniformSet *def_us = rd->uniform_set_owner.get_or_null((*def_found)->rid);
			if (!def_us || !def_us->driver_id || !def_us->shared_textures_to_update.is_empty() || !def_us->pending_clear_textures.is_empty()) {
				r_result->exec_state = ANGE_WAVE_EXEC_STALE_PHYSICAL_EPOCH_V1;
				r_result->status = wave_result(OK);
				return r_result->status;
			}
			for (int ti = 0; ti < def_us->draw_trackers.size(); ++ti) {
				tls_extra_trackers.push_back(def_us->draw_trackers[ti]);
				tls_extra_usages.push_back(def_us->draw_trackers_usage[ti]);
			}
		}
	}

#if defined(ANDROID_ENABLED) || defined(IOS_ENABLED)
	bool emit_t2_ts = false;
	uint32_t t2_ts_id = 0u;
	if (bank.dispatch_count > 0u && uint32_t(rd->frame) < rd->frames.size()) {
		const auto &gpu_frame = rd->frames[rd->frame];
		// Align 1-in-4 (15 Hz) mobile compute timestamp cadence with render_forward_mobile's
		// ange_vfx_frag_b/e gate ((RSG::rasterizer->get_frame_number() % 4u) == 0u).
		// Waves executed during _process() / frame_pre_draw record into the upcoming GPU frame
		// before begin_frame() increments rasterizer->get_frame_number() (F - 1 -> F), whereas
		// waves executed inside _draw() camera callbacks already observe F.
		const uint64_t target_frame = RSG::rasterizer
				? (RSG::rasterizer->get_frame_number() +
						  ((RSG::viewport && RSG::viewport->is_camera_invocation_active()) ? 0ull : 1ull))
				: gpu_frame.index;
		if ((target_frame & 3ull) == 0ull && gpu_frame.timestamp_pool &&
				gpu_frame.timestamp_count < rd->max_timestamp_query_elements) {
			const uint32_t remaining_ts = rd->max_timestamp_query_elements - gpu_frame.timestamp_count;
			if (remaining_ts >= 2u) {
				static uint32_t s_t2_ts_seq = 0u;
				t2_ts_id = 32u + ((s_t2_ts_seq++) & 31u);
				emit_t2_ts = true;
				if (remaining_ts >= 4u) {
					rd->_insert_recorded_timestamp("ange_vfx_xfer_b_" + itos(t2_ts_id));
				}
			}
		}
	}
#endif

	// Cmd 0: Authorized pre-wave RDG buffer zero-clears (for SimStoragePool zero_on_reuse parts),
	// deduplicated per buffer and submitted as a single batched RDG command to avoid N-node graph
	// overhead, false WAW splits on duplicates, and per-call vkCmdFillBuffer stalls on mobile GPUs.
	if (!tls_buffer_clears.is_empty()) {
		thread_local LocalVector<RDG::RecordedBufferBatchClear> tls_clear_descs;
		thread_local LocalVector<RDG::ResourceTracker *> tls_clear_trackers;
		thread_local HashMap<uint64_t, uint32_t> tls_clear_index_by_buf;
		tls_clear_descs.clear();
		tls_clear_trackers.clear();
		tls_clear_index_by_buf.clear();
		tls_clear_descs.reserve(tls_buffer_clears.size());
		tls_clear_trackers.reserve(tls_buffer_clears.size());
		bool any_became_mutable = false;
		for (uint32_t i = 0; i < tls_buffer_clears.size(); ++i) {
			const PendingWaveBufferClear &bc = tls_buffer_clears[i];
			if (rd->_buffer_make_mutable(bc.buffer, bc.rid)) {
				any_became_mutable = true;
			}
			const uint64_t buf_key = bc.buffer->driver_id.id;
			if (uint32_t *existing_idx = tls_clear_index_by_buf.getptr(buf_key)) {
				RDG::RecordedBufferBatchClear &existing = tls_clear_descs[*existing_idx];
				if (uint64_t(bc.byte_size) > existing.size) {
					existing.size = uint64_t(bc.byte_size);
				}
				continue;
			}
			const uint32_t idx = tls_clear_descs.size();
			tls_clear_index_by_buf.insert(buf_key, idx);
			tls_clear_descs.push_back({ bc.buffer->driver_id, 0u, uint64_t(bc.byte_size) });
			tls_clear_trackers.push_back(bc.buffer->draw_tracker);
		}
		if (any_became_mutable) {
			rd->draw_graph.add_synchronization();
		}
		if (!tls_clear_descs.is_empty()) {
			rd->draw_graph.add_buffer_clear_batch(
					VectorView(tls_clear_descs.ptr(), tls_clear_descs.size()),
					VectorView(tls_clear_trackers.ptr(), tls_clear_trackers.size()));
		}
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
#if defined(ANDROID_ENABLED) || defined(IOS_ENABLED)
	if (emit_t2_ts && uint32_t(rd->frame) < rd->frames.size() &&
			rd->frames[rd->frame].timestamp_count < rd->max_timestamp_query_elements) {
		rd->_insert_recorded_timestamp("ange_vfx_xfer_e_" + itos(t2_ts_id));
	}
#endif

	// Cmd 2: Single precompiled compute list with in-place patches + merged trackers.
	if (bank.dispatch_count > 0u) {
#if defined(ANDROID_ENABLED) || defined(IOS_ENABLED)
		if (emit_t2_ts && uint32_t(rd->frame) < rd->frames.size() &&
				rd->frames[rd->frame].timestamp_count < rd->max_timestamp_query_elements) {
			rd->_insert_recorded_timestamp("ange_vfx_sim_b_" + itos(t2_ts_id));
		}
#endif
		rd->draw_graph.add_precompiled_compute_list(
				bank.compute_list,
				VectorView(tls_patches.ptr(), tls_patches.size()),
				VectorView(tls_extra_trackers.ptr(), tls_extra_trackers.size()),
				VectorView(tls_extra_usages.ptr(), tls_extra_usages.size()));
#if defined(ANDROID_ENABLED) || defined(IOS_ENABLED)
		if (emit_t2_ts && uint32_t(rd->frame) < rd->frames.size() &&
				rd->frames[rd->frame].timestamp_count < rd->max_timestamp_query_elements) {
			rd->_insert_recorded_timestamp("ange_vfx_sim_e_" + itos(t2_ts_id));
		}
#endif
	}

	// Cmd 3: Coalesced StatusRing gather + lightweight completion callback (also frees FrameParamRing slot).
	if (uses_ring) {
		WaveCompletionTicket *ticket = acquire_wave_completion_ticket(
				wave->shared_state,
				next_internal_seq,
				p_input->wave_exec_seq,
				ring_slot,
				parity_bank,
				wave->status_ring_enabled);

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
	if (uses_ring) {
		wave->slot_submitted_internal_seq[ring_slot] = next_internal_seq;
	}

	r_result->submitted_exec_seq = p_input->wave_exec_seq;
	r_result->exec_state = ANGE_WAVE_EXEC_OK_V1;
	r_result->status_ring_slot = ring_slot;
	r_result->dispatches_recorded = bank.dispatch_count;
	r_result->scatter_copies_recorded = scatter_recorded;
	r_result->status = wave_result(OK);
	return r_result->status;
}

GDExtensionDeviceSessionResultV1 Registry::production_wave_execute_batch_v1(
		const AngeProductionWaveExecuteBatchInputV1 *p_input,
		AngeProductionWaveExecuteResultV1 *r_results) {
	if (!wave_aligned(p_input) || !wave_abi_valid(p_input->abi, uint32_t(sizeof(AngeProductionWaveExecuteBatchInputV1))) ||
			p_input->flags != 0u) {
		return wave_result(ERR_INVALID_PARAMETER, 2u);
	}
	if (p_input->count == 0u) {
		return wave_result(OK);
	}
	if (!wave_aligned(p_input->inputs) || !wave_aligned(r_results)) {
		return wave_result(ERR_INVALID_PARAMETER, 2u);
	}
	for (uint32_t i = 0; i < p_input->count; ++i) {
		std::memset(&r_results[i], 0, sizeof(r_results[i]));
		r_results[i].abi = { ANGE_PRODUCTION_WAVE_ABI_VERSION_V1, uint32_t(sizeof(AngeProductionWaveExecuteResultV1)), 0 };
	}

	DeferredDepthLeaseReleaser deferred_depth_releases;
	Lock lock(*this);

	RenderingDevice *locked_rd = nullptr;
	struct RdLockGuard {
		RenderingDevice *&rd_ref;
		~RdLockGuard() {
			if (rd_ref) {
				rd_ref->_thread_safe_.unlock();
				rd_ref = nullptr;
			}
		}
	} rd_guard{ locked_rd };

	struct PendingWaveBufferClear {
		RenderingDevice::Buffer *buffer = nullptr;
		RID rid;
		uint32_t byte_size = 0u;
	};
	struct PendingWaveExec {
		uint32_t input_index = 0u;
		CompiledProductionWave *wave = nullptr;
		uint32_t parity_bank = 0u;
		uint32_t ring_slot = 0u;
		bool uses_ring = false;
		uint64_t next_internal_seq = 0ull;
		uint32_t patches_begin = 0u;
		uint32_t patches_count = 0u;
		uint32_t extra_begin = 0u;
		uint32_t extra_count = 0u;
	};

	thread_local LocalVector<PendingWaveExec> tls_pending_waves;
	thread_local HashSet<CompiledProductionWave *> tls_pending_wave_set;
	thread_local HashSet<RDG::ResourceTracker *> tls_pending_touched_trackers;
	thread_local LocalVector<RDG::PrecompiledComputeListPatch> tls_batch_patches;
	thread_local LocalVector<uint32_t> tls_batch_patch_override_idx;
	thread_local LocalVector<RDD::UniformSetID> tls_batch_override_ids;
	thread_local LocalVector<RDG::ResourceTracker *> tls_batch_extra_trackers;
	thread_local LocalVector<RDG::ResourceUsage> tls_batch_extra_usages;
	thread_local LocalVector<PendingWaveBufferClear> tls_batch_clears;
	tls_pending_waves.clear();
	tls_pending_wave_set.clear();
	tls_pending_touched_trackers.clear();
	tls_batch_patches.clear();
	tls_batch_patch_override_idx.clear();
	tls_batch_override_ids.clear();
	tls_batch_extra_trackers.clear();
	tls_batch_extra_usages.clear();
	tls_batch_clears.clear();

	auto flush_pending_group = [&]() {
		if (tls_pending_waves.is_empty() || !locked_rd) {
			tls_pending_waves.clear();
			tls_pending_wave_set.clear();
			tls_pending_touched_trackers.clear();
			tls_batch_patches.clear();
			tls_batch_patch_override_idx.clear();
			tls_batch_override_ids.clear();
			tls_batch_extra_trackers.clear();
			tls_batch_extra_usages.clear();
			tls_batch_clears.clear();
			return;
		}
		RenderingDevice *rd = locked_rd;

		// Resolve override patch pointers now that tls_batch_override_ids will not grow.
		for (uint32_t p = 0; p < tls_batch_patches.size(); ++p) {
			const uint32_t ov_idx = tls_batch_patch_override_idx[p];
			if (ov_idx != UINT32_MAX) {
				tls_batch_patches[p].data = &tls_batch_override_ids[ov_idx];
			}
		}

#if defined(ANDROID_ENABLED) || defined(IOS_ENABLED)
		bool any_dispatches = false;
		for (uint32_t i = 0; i < tls_pending_waves.size(); ++i) {
			if (tls_pending_waves[i].wave->banks[tls_pending_waves[i].parity_bank].dispatch_count > 0u) {
				any_dispatches = true;
				break;
			}
		}
		bool emit_t2_ts = false;
		uint32_t t2_ts_id = 0u;
		if (any_dispatches && uint32_t(rd->frame) < rd->frames.size()) {
			const auto &gpu_frame = rd->frames[rd->frame];
			const uint64_t target_frame = RSG::rasterizer
					? (RSG::rasterizer->get_frame_number() +
							  ((RSG::viewport && RSG::viewport->is_camera_invocation_active()) ? 0ull : 1ull))
					: gpu_frame.index;
			if ((target_frame & 3ull) == 0ull && gpu_frame.timestamp_pool &&
					gpu_frame.timestamp_count < rd->max_timestamp_query_elements) {
				const uint32_t remaining_ts = rd->max_timestamp_query_elements - gpu_frame.timestamp_count;
				if (remaining_ts >= 2u) {
					static uint32_t s_t2_batch_ts_seq = 0u;
					t2_ts_id = 32u + ((s_t2_batch_ts_seq++) & 31u);
					emit_t2_ts = true;
					if (remaining_ts >= 4u) {
						rd->_insert_recorded_timestamp("ange_vfx_xfer_b_" + itos(t2_ts_id));
					}
				}
			}
		}
#endif

		// Cmd 0: Coalesced pre-wave RDG buffer zero-clears across all pending waves.
		if (!tls_batch_clears.is_empty()) {
			thread_local LocalVector<RDG::RecordedBufferBatchClear> tls_clear_descs;
			thread_local LocalVector<RDG::ResourceTracker *> tls_clear_trackers;
			thread_local HashMap<uint64_t, uint32_t> tls_clear_index_by_buf;
			tls_clear_descs.clear();
			tls_clear_trackers.clear();
			tls_clear_index_by_buf.clear();
			tls_clear_descs.reserve(tls_batch_clears.size());
			tls_clear_trackers.reserve(tls_batch_clears.size());
			bool any_became_mutable = false;
			for (uint32_t i = 0; i < tls_batch_clears.size(); ++i) {
				const PendingWaveBufferClear &bc = tls_batch_clears[i];
				if (rd->_buffer_make_mutable(bc.buffer, bc.rid)) {
					any_became_mutable = true;
				}
				const uint64_t buf_key = bc.buffer->driver_id.id;
				if (uint32_t *existing_idx = tls_clear_index_by_buf.getptr(buf_key)) {
					RDG::RecordedBufferBatchClear &existing = tls_clear_descs[*existing_idx];
					if (uint64_t(bc.byte_size) > existing.size) {
						existing.size = uint64_t(bc.byte_size);
					}
					continue;
				}
				const uint32_t cidx = tls_clear_descs.size();
				tls_clear_index_by_buf.insert(buf_key, cidx);
				tls_clear_descs.push_back({ bc.buffer->driver_id, 0u, uint64_t(bc.byte_size) });
				tls_clear_trackers.push_back(bc.buffer->draw_tracker);
			}
			if (any_became_mutable) {
				rd->draw_graph.add_synchronization();
			}
			if (!tls_clear_descs.is_empty()) {
				rd->draw_graph.add_buffer_clear_batch(
						VectorView(tls_clear_descs.ptr(), tls_clear_descs.size()),
						VectorView(tls_clear_trackers.ptr(), tls_clear_trackers.size()));
			}
		}

		// Cmd 1: Coalesced FrameParamRing memcpys + SINGLE RDG scatter upload batch across all pending waves.
		thread_local LocalVector<RDG::RecordedBufferBatchCopy> tls_copies;
		thread_local LocalVector<RDG::ResourceTracker *> tls_upload_trackers;
		thread_local HashSet<RDG::ResourceTracker *> tls_upload_tracker_set;
		thread_local LocalVector<uint32_t> tls_scatter_counts;
		tls_copies.clear();
		tls_upload_trackers.clear();
		tls_upload_tracker_set.clear();
		tls_scatter_counts.resize(tls_pending_waves.size());

		uint64_t total_copy_bytes = 0u;
		for (uint32_t wi = 0; wi < tls_pending_waves.size(); ++wi) {
			const PendingWaveExec &pw = tls_pending_waves[wi];
			const AngeProductionWaveExecuteInputV1 &in = p_input->inputs[pw.input_index];
			CompiledProductionWave *wave = pw.wave;
			const CompiledProductionWave::BankPlan &bank = wave->banks[pw.parity_bank];
			uint32_t wave_sc = 0u;
			if (!bank.scatter_copies.is_empty() && wave->param_ring_buf.id && wave->param_ring_mapped && in.param_slab_bytes > 0u) {
				const uint64_t slot_base_off = uint64_t(pw.ring_slot) * uint64_t(wave->param_slot_stride);
				std::memcpy(wave->param_ring_mapped + slot_base_off, in.param_slab, in.param_slab_bytes);
				const CompiledProductionWave::ScatterCopyTemplate *sc_ptr = bank.scatter_copies.ptr();
				const uint32_t sc_cnt = bank.scatter_copies.size();
				const uint32_t copy_base = tls_copies.size();
				tls_copies.resize_uninitialized(copy_base + sc_cnt);
				for (uint32_t i = 0; i < sc_cnt; ++i) {
					RDG::RecordedBufferBatchCopy &dst = tls_copies[copy_base + i];
					dst.source = wave->param_ring_buf;
					dst.destination = sc_ptr[i].dst_driver_id;
					dst.region.src_offset = slot_base_off + uint64_t(sc_ptr[i].src_slab_offset);
					dst.region.dst_offset = sc_ptr[i].dst_byte_offset;
					dst.region.size = sc_ptr[i].byte_size;
					total_copy_bytes += sc_ptr[i].byte_size;
				}
				for (uint32_t ti = 0; ti < bank.upload_dst_trackers.size(); ++ti) {
					RDG::ResourceTracker *tr = bank.upload_dst_trackers[ti];
					if (tr && !tls_upload_tracker_set.has(tr)) {
						tls_upload_tracker_set.insert(tr);
						tls_upload_trackers.push_back(tr);
					}
				}
				wave_sc = sc_cnt;
			}
			tls_scatter_counts[wi] = wave_sc;
		}
		if (!tls_copies.is_empty()) {
			rd->draw_graph.add_buffer_update_batch(
					VectorView(tls_copies.ptr(), tls_copies.size()),
					VectorView(tls_upload_trackers.ptr(), tls_upload_trackers.size()));
			rd->copy_bytes_count += total_copy_bytes;
			rd->gpu_copy_count += tls_copies.size();
		}
#if defined(ANDROID_ENABLED) || defined(IOS_ENABLED)
		if (emit_t2_ts && uint32_t(rd->frame) < rd->frames.size() &&
				rd->frames[rd->frame].timestamp_count < rd->max_timestamp_query_elements) {
			rd->_insert_recorded_timestamp("ange_vfx_xfer_e_" + itos(t2_ts_id));
		}
		if (emit_t2_ts && any_dispatches && uint32_t(rd->frame) < rd->frames.size() &&
				rd->frames[rd->frame].timestamp_count < rd->max_timestamp_query_elements) {
			rd->_insert_recorded_timestamp("ange_vfx_sim_b_" + itos(t2_ts_id));
		}
#endif

		// Cmd 2 & Cmd 3: Emit each wave's precompiled compute list and StatusRing gather in exact order.
		// When compute batch transfers are supported (and not disabled via kill-switch), defer
		// hazard-free StatusRing gathers across waves in this group and emit ONE batched gather.
		static const bool disable_batch_status_gather =
				(OS::get_singleton() != nullptr && OS::get_singleton()->get_environment("ANGE_VFX_DISABLE_METAL_BATCH_STATUS_GATHER") == "1");
		const bool allow_batch_status_gather = !disable_batch_status_gather &&
				tls_pending_waves.size() > 1u &&
				rd->driver != nullptr;

		thread_local LocalVector<RDD::WaveStatusGatherBatchItem> tls_deferred_gather_items;
		thread_local LocalVector<RDD::WaveStatusGatherDesc> tls_deferred_gather_descs;
		thread_local LocalVector<RDG::ResourceTracker *> tls_deferred_src_trackers;
		thread_local HashSet<RDG::ResourceTracker *> tls_deferred_src_tracker_set;
		thread_local HashSet<uint64_t> tls_deferred_dst_bufs;
		tls_deferred_gather_items.clear();
		tls_deferred_gather_descs.clear();
		tls_deferred_src_trackers.clear();
		tls_deferred_src_tracker_set.clear();
		tls_deferred_dst_bufs.clear();

		auto flush_deferred_gathers = [&]() {
			const uint32_t n = tls_deferred_gather_items.size();
			if (n == 0u) {
				return;
			}
			if (n == 1u) {
				const RDD::WaveStatusGatherBatchItem &it = tls_deferred_gather_items[0];
				const RDD::WaveStatusGatherDesc *desc_ptr = (it.desc_count > 0u) ? (tls_deferred_gather_descs.ptr() + it.desc_offset) : nullptr;
				rd->draw_graph.add_wave_status_gather(
						it.dst_status_buffer,
						it.dst_slot_byte_offset,
						it.wave_exec_seq,
						it.fault_count,
						it.gate_count,
						it.count_count,
						VectorView<RDD::WaveStatusGatherDesc>(desc_ptr, it.desc_count),
						VectorView<RDG::ResourceTracker *>(tls_deferred_src_trackers.ptr(), tls_deferred_src_trackers.size()),
						it.completion_callback,
						it.completion_userdata);
			} else {
				rd->draw_graph.add_wave_status_gather_batch(
						VectorView<RDD::WaveStatusGatherBatchItem>(tls_deferred_gather_items.ptr(), n),
						VectorView<RDD::WaveStatusGatherDesc>(tls_deferred_gather_descs.ptr(), tls_deferred_gather_descs.size()),
						VectorView<RDG::ResourceTracker *>(tls_deferred_src_trackers.ptr(), tls_deferred_src_trackers.size()));
			}
			tls_deferred_gather_items.clear();
			tls_deferred_gather_descs.clear();
			tls_deferred_src_trackers.clear();
			tls_deferred_src_tracker_set.clear();
			tls_deferred_dst_bufs.clear();
		};

		for (uint32_t wi = 0; wi < tls_pending_waves.size(); ++wi) {
			const PendingWaveExec &pw = tls_pending_waves[wi];
			const AngeProductionWaveExecuteInputV1 &in = p_input->inputs[pw.input_index];
			AngeProductionWaveExecuteResultV1 *res = &r_results[pw.input_index];
			CompiledProductionWave *wave = pw.wave;
			const CompiledProductionWave::BankPlan &bank = wave->banks[pw.parity_bank];

			if (bank.dispatch_count > 0u) {
				// Hazard check: if this wave writes any buffer currently awaited by a deferred
				// StatusRing gather from an earlier wave, flush deferred gathers before this wave runs.
				if (!tls_deferred_src_tracker_set.is_empty()) {
					bool write_hazard = false;
					const uint32_t cl_tr_count = bank.compute_list.trackers.size();
					for (uint32_t ti = 0; ti < cl_tr_count; ++ti) {
						RDG::ResourceTracker *tr = bank.compute_list.trackers[ti];
						if (tr && RDG::is_write_usage(bank.compute_list.usages[ti]) && tls_deferred_src_tracker_set.has(tr)) {
							write_hazard = true;
							break;
						}
					}
					if (!write_hazard && pw.extra_count > 0u) {
						for (uint32_t ti = 0; ti < pw.extra_count; ++ti) {
							RDG::ResourceTracker *tr = tls_batch_extra_trackers[pw.extra_begin + ti];
							if (tr && RDG::is_write_usage(tls_batch_extra_usages[pw.extra_begin + ti]) && tls_deferred_src_tracker_set.has(tr)) {
								write_hazard = true;
								break;
							}
						}
					}
					if (write_hazard) {
						flush_deferred_gathers();
					}
				}

				const RDG::PrecompiledComputeListPatch *patch_ptr = pw.patches_count > 0u ? (tls_batch_patches.ptr() + pw.patches_begin) : nullptr;
				RDG::ResourceTracker *const *extra_tr_ptr = pw.extra_count > 0u ? (tls_batch_extra_trackers.ptr() + pw.extra_begin) : nullptr;
				const RDG::ResourceUsage *extra_us_ptr = pw.extra_count > 0u ? (tls_batch_extra_usages.ptr() + pw.extra_begin) : nullptr;
				rd->draw_graph.add_precompiled_compute_list(
						bank.compute_list,
						VectorView(patch_ptr, pw.patches_count),
						VectorView(extra_tr_ptr, pw.extra_count),
						VectorView(extra_us_ptr, pw.extra_count));
			}

			if (pw.uses_ring) {
				WaveCompletionTicket *ticket = acquire_wave_completion_ticket(
						wave->shared_state,
						pw.next_internal_seq,
						in.wave_exec_seq,
						pw.ring_slot,
						pw.parity_bank,
						wave->status_ring_enabled);

				const bool untrackable_status_src = wave->status_ring_enabled &&
						!bank.status_gathers.is_empty() &&
						bank.status_src_trackers.is_empty();
				if (allow_batch_status_gather && !untrackable_status_src) {
					if (wave->status_ring_enabled && wave->status_ring_buf.id != 0 &&
							tls_deferred_dst_bufs.has(wave->status_ring_buf.id)) {
						flush_deferred_gathers();
					}
					RDD::WaveStatusGatherBatchItem item;
					item.wave_exec_seq = in.wave_exec_seq;
					item.completion_callback = &wave_completion_callback;
					item.completion_userdata = ticket;
					if (wave->status_ring_enabled) {
						item.dst_status_buffer = wave->status_ring_buf;
						item.dst_slot_byte_offset = uint64_t(pw.ring_slot) * uint64_t(wave->status_slot_stride);
						item.fault_count = wave->shared_state->bank_fault_count[pw.parity_bank];
						item.gate_count = wave->shared_state->bank_gate_count[pw.parity_bank];
						item.count_count = wave->shared_state->bank_count_count[pw.parity_bank];
						item.desc_offset = tls_deferred_gather_descs.size();
						item.desc_count = bank.status_gathers.size();
						if (item.desc_count > 0u) {
							tls_deferred_gather_descs.reserve(tls_deferred_gather_descs.size() + item.desc_count);
							for (uint32_t di = 0; di < item.desc_count; ++di) {
								tls_deferred_gather_descs.push_back(bank.status_gathers[di]);
							}
						}
						if (wave->status_ring_buf.id != 0) {
							tls_deferred_dst_bufs.insert(wave->status_ring_buf.id);
						}
						for (uint32_t ti = 0; ti < bank.status_src_trackers.size(); ++ti) {
							RDG::ResourceTracker *tr = bank.status_src_trackers[ti];
							if (tr && !tls_deferred_src_tracker_set.has(tr)) {
								tls_deferred_src_tracker_set.insert(tr);
								tls_deferred_src_trackers.push_back(tr);
							}
						}
					}
					tls_deferred_gather_items.push_back(item);
				} else {
					flush_deferred_gathers();
					if (wave->status_ring_enabled) {
						const uint64_t status_slot_off = uint64_t(pw.ring_slot) * uint64_t(wave->status_slot_stride);
						rd->draw_graph.add_wave_status_gather(
								wave->status_ring_buf,
								status_slot_off,
								in.wave_exec_seq,
								wave->shared_state->bank_fault_count[pw.parity_bank],
								wave->shared_state->bank_gate_count[pw.parity_bank],
								wave->shared_state->bank_count_count[pw.parity_bank],
								VectorView(bank.status_gathers.ptr(), bank.status_gathers.size()),
								VectorView(bank.status_src_trackers.ptr(), bank.status_src_trackers.size()),
								&wave_completion_callback,
								ticket);
					} else {
						rd->draw_graph.add_wave_status_gather(
								RDD::BufferID(),
								0u,
								in.wave_exec_seq,
								0u,
								0u,
								0u,
								VectorView<RDD::WaveStatusGatherDesc>(),
								VectorView<RDG::ResourceTracker *>(),
								&wave_completion_callback,
								ticket);
					}
				}
			}

			wave->internal_submit_seq = pw.next_internal_seq;
			if (pw.uses_ring) {
				wave->slot_submitted_internal_seq[pw.ring_slot] = pw.next_internal_seq;
			}

			res->submitted_exec_seq = in.wave_exec_seq;
			res->exec_state = ANGE_WAVE_EXEC_OK_V1;
			res->status_ring_slot = pw.ring_slot;
			res->dispatches_recorded = bank.dispatch_count;
			res->scatter_copies_recorded = tls_scatter_counts[wi];
			res->status = wave_result(OK);
		}
		flush_deferred_gathers();
#if defined(ANDROID_ENABLED) || defined(IOS_ENABLED)
		if (emit_t2_ts && any_dispatches && uint32_t(rd->frame) < rd->frames.size() &&
				rd->frames[rd->frame].timestamp_count < rd->max_timestamp_query_elements) {
			rd->_insert_recorded_timestamp("ange_vfx_sim_e_" + itos(t2_ts_id));
		}
#endif

		tls_pending_waves.clear();
		tls_pending_wave_set.clear();
		tls_pending_touched_trackers.clear();
		tls_batch_patches.clear();
		tls_batch_patch_override_idx.clear();
		tls_batch_override_ids.clear();
		tls_batch_extra_trackers.clear();
		tls_batch_extra_usages.clear();
		tls_batch_clears.clear();
	};

	ProductionAttachment *cached_attachment = nullptr;
	uint64_t cached_attachment_serial = 0ull;

	thread_local LocalVector<RDG::PrecompiledComputeListPatch> tls_w_patches;
	thread_local LocalVector<uint32_t> tls_w_patch_ov_idx;
	thread_local LocalVector<RDD::UniformSetID> tls_w_override_ids;
	thread_local LocalVector<RDG::ResourceTracker *> tls_w_extra_trackers;
	thread_local LocalVector<RDG::ResourceUsage> tls_w_extra_usages;
	thread_local LocalVector<uint32_t> tls_w_overridden_slots;
	thread_local LocalVector<PendingWaveBufferClear> tls_w_clears;

	for (uint32_t widx = 0; widx < p_input->count; ++widx) {
		const AngeProductionWaveExecuteInputV1 &in = p_input->inputs[widx];
		AngeProductionWaveExecuteResultV1 *r_result = &r_results[widx];

		if (!wave_abi_valid(in.abi, uint32_t(sizeof(AngeProductionWaveExecuteInputV1))) ||
				(in.flags & ANGE_WAVE_EXEC_INTERNAL_RUN_AUX_V1) != 0u ||
				in.pad0 || in.pad1 || in.pad2 ||
				(in.push_patch_count && !wave_aligned(in.push_patches)) ||
				(in.set_override_count && !wave_aligned(in.set_overrides)) ||
				(in.param_slab_bytes && !in.param_slab)) {
			r_result->status = wave_result(ERR_INVALID_PARAMETER, 2u);
			continue;
		}
		if (in.wave.registry_instance != instance || in.wave.wave_serial == 0ull) {
			r_result->status = wave_result(ERR_DOES_NOT_EXIST, 16u);
			continue;
		}

		ProductionAttachment *attachment = nullptr;
		CompiledProductionWave *wave = nullptr;
		if (cached_attachment && cached_attachment->serial == cached_attachment_serial && cached_attachment->resident_waves) {
			if (CompiledProductionWave **found = cached_attachment->resident_waves->waves.getptr(in.wave.wave_serial)) {
				attachment = cached_attachment;
				wave = *found;
			}
		}
		if (!wave) {
			if (const LocalVector<uint32_t> *active_slots = production_active_attachment_slots(*this)) {
				for (uint32_t slot : *active_slots) {
					ProductionAttachment *cand = production_attachments[slot];
					if (!cand || !cand->resident_waves) {
						continue;
					}
					if (CompiledProductionWave **found = cand->resident_waves->waves.getptr(in.wave.wave_serial)) {
						attachment = cand;
						wave = *found;
						cached_attachment = cand;
						cached_attachment_serial = cand->serial;
						break;
					}
				}
			}
		}
		if (!attachment || !wave) {
			r_result->status = wave_result(ERR_DOES_NOT_EXIST, 16u);
			continue;
		}

		RenderingDevice *rd = nullptr;
		if (production_attachment_locked({ instance, attachment->serial }, true, attachment, rd) != OK || !rd) {
			r_result->exec_state = ANGE_WAVE_EXEC_STALE_DEVICE_EPOCH_V1;
			r_result->status = wave_result(OK);
			continue;
		}
		if (rd->render_thread_id != Thread::get_caller_id()) {
			r_result->exec_state = ANGE_WAVE_EXEC_FALLBACK_REQUIRED_V1;
			r_result->status = wave_result(OK);
			continue;
		}

		const uint64_t cur_phys_epoch = retained_physical_epoch.load(std::memory_order_acquire);
		bool need_phys_revalidate = (cur_phys_epoch != wave->compiled_retained_physical_epoch);
		if (device_records[attachment->device].epoch != wave->compiled_device_epoch ||
				attachment->library_generation != wave->compiled_library_generation ||
				production_attachment_is_closing_locked(*attachment, rd)) {
			r_result->exec_state = ANGE_WAVE_EXEC_STALE_DEVICE_EPOCH_V1;
			r_result->status = wave_result(OK);
			continue;
		}
		if (in.static_storage_rebind_epoch != wave->compiled_static_storage_rebind_epoch) {
			r_result->exec_state = ANGE_WAVE_EXEC_STALE_REBIND_EPOCH_V1;
			r_result->status = wave_result(OK);
			continue;
		}

		if (locked_rd != rd) {
			flush_pending_group();
			if (locked_rd) {
				locked_rd->_thread_safe_.unlock();
				locked_rd = nullptr;
			}
			if (rd->_thread_safe_.try_lock()) {
				locked_rd = rd;
			} else {
				RenderingDevice *target_rd = rd;
				const uint64_t target_att_serial = attachment->serial;
				const uint64_t target_wave_serial = wave->wave_serial;
				cached_attachment = nullptr;
				cached_attachment_serial = 0ull;
				unlock_mutex_for_call();
				target_rd->_thread_safe_.lock();
				relock_mutex_after_call();
				locked_rd = target_rd;
				attachment = nullptr;
				wave = nullptr;
				if (production_attachment_locked({ instance, target_att_serial }, true, attachment, rd) == OK &&
						rd == target_rd && attachment && attachment->resident_waves) {
					if (CompiledProductionWave **found = attachment->resident_waves->waves.getptr(target_wave_serial)) {
						wave = *found;
						cached_attachment = attachment;
						cached_attachment_serial = attachment->serial;
					}
				}
				if (!attachment || !wave) {
					r_result->status = wave_result(ERR_DOES_NOT_EXIST, 16u);
					continue;
				}
				if (device_records[attachment->device].epoch != wave->compiled_device_epoch ||
						attachment->library_generation != wave->compiled_library_generation ||
						production_attachment_is_closing_locked(*attachment, rd)) {
					r_result->exec_state = ANGE_WAVE_EXEC_STALE_DEVICE_EPOCH_V1;
					r_result->status = wave_result(OK);
					continue;
				}
				need_phys_revalidate = need_phys_revalidate ||
						(retained_physical_epoch.load(std::memory_order_acquire) != wave->compiled_retained_physical_epoch);
			}
		}

		if (unlikely(rd->_recording_error() == ERR_BUSY &&
					rd->driver && !rd->frames.is_empty() &&
					!rd->production_finalization_started.load(std::memory_order_acquire) &&
					rd->_recording_fatal_error() == OK &&
					!rd->frame_wait_native_code_valid.load(std::memory_order_acquire) &&
					!rd->frame_wait_draining.load(std::memory_order_acquire) &&
					!rd->draw_list.active && !rd->compute_list.active && !rd->raytracing_list.active &&
					!rd->production_recording_request)) {
			flush_pending_group();
			RenderingDevice *target_rd = rd;
			const uint64_t target_att_serial = attachment->serial;
			const uint64_t target_wave_serial = wave->wave_serial;
			cached_attachment = nullptr;
			cached_attachment_serial = 0ull;
			unlock_mutex_for_call();
			(void)target_rd->_ensure_recording_ready();
			relock_mutex_after_call();
			attachment = nullptr;
			wave = nullptr;
			if (production_attachment_locked({ instance, target_att_serial }, true, attachment, rd) == OK &&
					rd == target_rd && attachment && attachment->resident_waves) {
				if (CompiledProductionWave **found = attachment->resident_waves->waves.getptr(target_wave_serial)) {
					wave = *found;
					cached_attachment = attachment;
					cached_attachment_serial = attachment->serial;
				}
			}
			if (!attachment || !wave) {
				r_result->status = wave_result(ERR_DOES_NOT_EXIST, 16u);
				continue;
			}
			if (device_records[attachment->device].epoch != wave->compiled_device_epoch ||
					attachment->library_generation != wave->compiled_library_generation ||
					production_attachment_is_closing_locked(*attachment, rd)) {
				r_result->exec_state = ANGE_WAVE_EXEC_STALE_DEVICE_EPOCH_V1;
				r_result->status = wave_result(OK);
				continue;
			}
			need_phys_revalidate = need_phys_revalidate ||
					(retained_physical_epoch.load(std::memory_order_acquire) != wave->compiled_retained_physical_epoch);
		}

		if (unlikely(need_phys_revalidate)) {
			if (!production_wave_revalidate_physical_locked(*attachment, *rd, *wave)) {
				r_result->exec_state = ANGE_WAVE_EXEC_STALE_PHYSICAL_EPOCH_V1;
				r_result->status = wave_result(OK);
				continue;
			}
		}

		if (!rd->driver || rd->frames.is_empty() ||
				rd->production_finalization_started.load(std::memory_order_acquire) ||
				rd->_recording_error() != OK ||
				rd->draw_list.active || rd->compute_list.active || rd->raytracing_list.active) {
			r_result->exec_state = ANGE_WAVE_EXEC_FALLBACK_REQUIRED_V1;
			r_result->status = wave_result(OK);
			continue;
		}

		bool ext_live = true;
		for (uint32_t i = 0; i < wave->external_storage_rids.size(); ++i) {
			const RenderingDevice::Buffer *buf = rd->storage_buffer_owner.get_or_null(wave->external_storage_rids[i]);
			if (unlikely(!buf || !buf->driver_id || !buf->draw_tracker ||
						buf->native_immutable_retire_requested || buf->transfer_worker_index >= 0)) {
				ext_live = false;
				break;
			}
		}
		if (!ext_live) {
			r_result->exec_state = ANGE_WAVE_EXEC_STALE_PHYSICAL_EPOCH_V1;
			r_result->status = wave_result(OK);
			continue;
		}

		const uint32_t parity_bank = wave->dual_parity ? (in.parity_bank & 1u) : 0u;
		const CompiledProductionWave::BankPlan &exec_bank_check = wave->banks[parity_bank];
		if (in.param_slab_bytes > wave->param_slab_bytes ||
				(!exec_bank_check.scatter_copies.is_empty() && in.param_slab_bytes < exec_bank_check.min_required_param_slab_bytes)) {
			r_result->status = wave_result(ERR_INVALID_PARAMETER, 2u);
			continue;
		}

		// Flush if this exact wave handle is already queued in the pending group so its internal_submit_seq is current.
		if (tls_pending_wave_set.has(wave)) {
			flush_pending_group();
		}

		const bool uses_ring = wave->status_ring_enabled || (wave->param_ring_buf.id != 0);
		const uint64_t next_internal_seq = wave->internal_submit_seq + 1u;
		const uint32_t ring_slot = uses_ring ? uint32_t((next_internal_seq - 1u) % wave->ring_depth) : 0u;
		if (uses_ring) {
			const uint64_t prev_slot_seq = wave->slot_submitted_internal_seq[ring_slot];
			if (prev_slot_seq != 0u && wave->shared_state->completed_internal_seq.load(std::memory_order_acquire) < prev_slot_seq) {
				rd->driver->poll_wave_completions();
				if (wave->shared_state->completed_internal_seq.load(std::memory_order_acquire) < prev_slot_seq) {
					r_result->exec_state = ANGE_WAVE_EXEC_RING_FULL_BUSY_V1;
					r_result->status = wave_result(OK);
					continue;
				}
			}
		}

		// Phase 1 (slow-path SceneDepth Set-1 pre-pass, zero unlocks on steady-state hit).
		bool prepass_aborted = false;
		if (in.set_override_count > 0u) {
			const uint64_t target_att_serial = attachment->serial;
			const uint64_t target_wave_serial = wave->wave_serial;
			RenderingDevice *target_rd = rd;
			auto reverify_after_unlock = [&]() -> bool {
				attachment = nullptr;
				wave = nullptr;
				cached_attachment = nullptr;
				cached_attachment_serial = 0ull;
				if (production_attachment_locked({ instance, target_att_serial }, true, attachment, rd) == OK &&
						rd == target_rd && attachment && attachment->resident_waves) {
					if (CompiledProductionWave **found = attachment->resident_waves->waves.getptr(target_wave_serial)) {
						wave = *found;
						cached_attachment = attachment;
						cached_attachment_serial = attachment->serial;
					}
				}
				if (!attachment || !wave) {
					r_result->status = wave_result(ERR_DOES_NOT_EXIST, 16u);
					return false;
				}
				if (device_records[attachment->device].epoch != wave->compiled_device_epoch ||
						attachment->library_generation != wave->compiled_library_generation ||
						production_attachment_is_closing_locked(*attachment, rd)) {
					r_result->exec_state = ANGE_WAVE_EXEC_STALE_DEVICE_EPOCH_V1;
					r_result->status = wave_result(OK);
					return false;
				}
				if (!rd->driver || rd->frames.is_empty() ||
						rd->production_finalization_started.load(std::memory_order_acquire) ||
						rd->_recording_error() != OK ||
						rd->draw_list.active || rd->compute_list.active || rd->raytracing_list.active) {
					r_result->exec_state = ANGE_WAVE_EXEC_FALLBACK_REQUIRED_V1;
					r_result->status = wave_result(OK);
					return false;
				}
				if (unlikely(retained_physical_epoch.load(std::memory_order_acquire) != wave->compiled_retained_physical_epoch)) {
					if (!production_wave_revalidate_physical_locked(*attachment, *rd, *wave)) {
						r_result->exec_state = ANGE_WAVE_EXEC_STALE_PHYSICAL_EPOCH_V1;
						r_result->status = wave_result(OK);
						return false;
					}
				}
				for (uint32_t ei = 0; ei < wave->external_storage_rids.size(); ++ei) {
					const RenderingDevice::Buffer *ebuf = rd->storage_buffer_owner.get_or_null(wave->external_storage_rids[ei]);
					if (unlikely(!ebuf || !ebuf->driver_id || !ebuf->draw_tracker ||
								ebuf->native_immutable_retire_requested || ebuf->transfer_worker_index >= 0)) {
						r_result->exec_state = ANGE_WAVE_EXEC_STALE_PHYSICAL_EPOCH_V1;
						r_result->status = wave_result(OK);
						return false;
					}
				}
				return true;
			};

			for (uint32_t i = 0; i < in.set_override_count; ++i) {
				const AngeProductionWaveDynamicSetOverrideV1 &ov = in.set_overrides[i];
				if (ov.override_kind != ANGE_WAVE_OVERRIDE_SCENE_DEPTH_PAIR_V1 &&
						ov.override_kind != ANGE_WAVE_OVERRIDE_SCENE_DEPTH_TRIPLE_V1) {
					continue;
				}
				const LocalVector<uint32_t> *pre_patch_offsets = wave->banks[parity_bank].set_patch_offsets.getptr(ov.compiled_set_slot);
				if (!pre_patch_offsets || pre_patch_offsets->is_empty()) {
					continue;
				}
				CompiledProductionWave::DynamicSetTemplate *tmpl = wave->dynamic_set_templates.getptr(ov.compiled_set_slot);
				if (!tmpl || !tmpl->has_scene_depth || ov.primary_rid == 0ull || ov.secondary_rid == 0ull) {
					continue;
				}
				const bool want_triple = (ov.override_kind == ANGE_WAVE_OVERRIDE_SCENE_DEPTH_TRIPLE_V1) || tmpl->want_normal;
				const uint32_t req_bindings = want_triple ? 3u : 2u;
				if (tmpl->base_key.size() < req_bindings || tmpl->scene_depth_binding_count != req_bindings) {
					continue;
				}
				const RID meta_rid = RID::from_uint64(ov.primary_rid);
				const RID depth_rid = RID::from_uint64(ov.secondary_rid);
				const RenderingDevice::Buffer *meta_buf = rd->storage_buffer_owner.get_or_null(meta_rid);
				if (!meta_buf || !meta_buf->driver_id || !rd->texture_is_valid(depth_rid)) {
					continue;
				}

				uint64_t normal_rid_u64 = 0ull;
				if (want_triple) {
					normal_rid_u64 = lookup_cached_normal_rid(*tmpl, ov.secondary_rid, rd);
					if (normal_rid_u64 == 0ull) {
						flush_pending_group();
						const RID vp_rid = RID::from_uint64(tmpl->viewport_rid);
						unlock_mutex_for_call();
						target_rd->_thread_safe_.unlock();
						locked_rd = nullptr;
						RID resolved_normal;
						if (auto *cs = RendererRD::ParticlesCollisionSceneRD::get_for_device(target_rd)) {
							if (cs->is_initialized()) {
								resolved_normal = cs->get_depth_snapshot_normal_texture(vp_rid);
							}
						}
						target_rd->_thread_safe_.lock();
						locked_rd = target_rd;
						relock_mutex_after_call();
						if (!reverify_after_unlock()) {
							prepass_aborted = true;
							break;
						}
						tmpl = wave->dynamic_set_templates.getptr(ov.compiled_set_slot);
						if (!tmpl || !resolved_normal.is_valid() || !rd->texture_is_valid(resolved_normal)) {
							continue;
						}
						normal_rid_u64 = resolved_normal.get_id();
						store_cached_normal_rid(*tmpl, ov.secondary_rid, normal_rid_u64);
					}
				}

				thread_local PersistentSetKey tls_pre_key;
				tls_pre_key = tmpl->base_key;
				PersistentSetBindingKey *pkb = tls_pre_key.data();
				pkb[0].rid = ov.primary_rid;
				pkb[0].backing_serial = WAVE_PERSISTENT_SET_EXTERNAL_SERIAL;
				pkb[1].rid = ov.secondary_rid;
				pkb[1].backing_serial = WAVE_PERSISTENT_SET_EXTERNAL_SERIAL;
				if (want_triple) {
					pkb[2].rid = normal_rid_u64;
					pkb[2].backing_serial = WAVE_PERSISTENT_SET_EXTERNAL_SERIAL;
				}
				tls_pre_key.cached_hash64 = 0ull;

				bool hit_live = false;
				if (PersistentSetEntry **found = attachment->persistent_set_lookup.getptr(tls_pre_key)) {
					PersistentSetEntry *fe = *found;
					if (fe && !fe->evicted && !fe->physical.use_closed.load(std::memory_order_relaxed)) {
						const RenderingDevice::UniformSet *fus = rd->uniform_set_owner.get_or_null(fe->rid);
						if (fus && fus->driver_id && fus->shared_textures_to_update.is_empty() && fus->pending_clear_textures.is_empty()) {
							hit_live = true;
						}
					}
				}
				if (hit_live) {
					continue;
				}

				const RID shader_rid = RID::from_uint64(tmpl->shader_rid);
				const RenderingDevice::Shader *sh = rd->shader_owner.get_or_null(shader_rid);
				if (!sh || !sh->driver_id || !sh->qualification_return ||
						sh->qualification_return->use_closed.load(std::memory_order_acquire) ||
						tmpl->shader_set >= uint32_t(sh->uniform_sets.size()) ||
						req_bindings + tmpl->tail_uniforms.size() != uint32_t(sh->uniform_sets[tmpl->shader_set].size()) ||
						production_serials.exhausted || production_serials.next > UINT64_MAX - 2u) {
					continue;
				}
				LocalVector<RenderingDevice::Uniform> ov_uniforms;
				LocalVector<RenderingDevice::ProductionOutputUniformSource> ov_sources;
				bool ov_has_subrange = false;
				ov_uniforms.reserve(req_bindings + tmpl->tail_uniforms.size());
				ov_sources.reserve(req_bindings + tmpl->tail_sources.size());
				ov_uniforms.push_back(RenderingDevice::Uniform(RenderingDevice::UNIFORM_TYPE_STORAGE_BUFFER, 0, meta_rid));
				ov_sources.push_back(RenderingDevice::ProductionOutputUniformSource{});
				ov_uniforms.push_back(RenderingDevice::Uniform(RenderingDevice::UNIFORM_TYPE_TEXTURE, 1, depth_rid));
				ov_sources.push_back(RenderingDevice::ProductionOutputUniformSource{});
				if (want_triple) {
					ov_uniforms.push_back(RenderingDevice::Uniform(RenderingDevice::UNIFORM_TYPE_TEXTURE, 2, RID::from_uint64(normal_rid_u64)));
					ov_sources.push_back(RenderingDevice::ProductionOutputUniformSource{});
				}
				LocalVector<QualificationPhysicalReturn *> ov_deps;
				ov_deps.push_back(sh->qualification_return);
				for (uint32_t ti = 0; ti < tmpl->tail_uniforms.size(); ++ti) {
					const RenderingDevice::Uniform &tu = tmpl->tail_uniforms[ti];
					ov_uniforms.push_back(tu);
					RenderingDevice::ProductionOutputUniformSource ts;
					if (ti < tmpl->tail_sources.size() && tmpl->tail_sources[ti].byte_size > 0ull) {
						ts.buffer = RID::from_uint64(tmpl->tail_sources[ti].buffer_rid);
						ts.byte_offset = tmpl->tail_sources[ti].byte_offset;
						ts.byte_size = tmpl->tail_sources[ti].byte_size;
						ov_has_subrange = true;
					}
					ov_sources.push_back(ts);
					if (tu.uniform_type == RenderingDevice::UNIFORM_TYPE_STORAGE_BUFFER && tu.get_id_count() == 1u) {
						const RenderingDevice::Buffer *tb = rd->storage_buffer_owner.get_or_null(tu.get_id(0u));
						if (tb && tb->qualification_return && !ov_deps.has(tb->qualification_return)) {
							ov_deps.push_back(tb->qualification_return);
						}
					}
				}
				LocalVector<uint64_t> ov_ext_rids;
				ov_ext_rids.reserve(req_bindings + tmpl->tail_external_rids.size());
				ov_ext_rids.push_back(ov.primary_rid);
				ov_ext_rids.push_back(ov.secondary_rid);
				if (want_triple) {
					ov_ext_rids.push_back(normal_rid_u64);
				}
				for (uint32_t ei = 0; ei < tmpl->tail_external_rids.size(); ++ei) {
					ov_ext_rids.push_back(tmpl->tail_external_rids[ei]);
				}

				PersistentSetEntry *new_entry = memnew(PersistentSetEntry);
				production_serials.take(new_entry->serial);
				production_serials.take(new_entry->physical.serial);
				new_entry->physical.bridge = attachment->serial;
				new_entry->physical.child = new_entry->serial;
				new_entry->key = tls_pre_key;
				new_entry->dependencies = ov_deps;
				new_entry->external_rids = ov_ext_rids;
				if (!rd->_qualification_reserve_free_event(&new_entry->physical)) {
					memdelete(new_entry);
					continue;
				}
				flush_pending_group();
				const uint32_t create_shader_set = tmpl->shader_set;
				unlock_mutex_for_call();
				const VectorView<RenderingDevice::ProductionOutputUniformSource> ov_sources_view(ov_sources.ptr(), ov_sources.size());
				const RID created_rid = target_rd->_uniform_set_create_qualification(
						VectorView(ov_uniforms.ptr(), ov_uniforms.size()),
						shader_rid,
						create_shader_set,
						false,
						&new_entry->physical,
						&ov_deps,
						nullptr,
						nullptr,
						ov_has_subrange ? &ov_sources_view : nullptr);
				relock_mutex_after_call();

				ProductionAttachment *rechecked_att = nullptr;
				RenderingDevice *rechecked_rd = nullptr;
				const bool att_ok = (production_attachment_locked({ instance, target_att_serial }, true, rechecked_att, rechecked_rd) == OK &&
						rechecked_att != nullptr && rechecked_rd == target_rd && rechecked_att->serial == target_att_serial);
				if (created_rid.is_null()) {
					target_rd->_qualification_release_free_event(&new_entry->physical);
					memdelete(new_entry);
					if (!reverify_after_unlock()) {
						prepass_aborted = true;
						break;
					}
					continue;
				}
				new_entry->rid = created_rid;
				new_entry->physical.rid = created_rid.get_id();
				if (!att_ok || production_attachment_is_closing_locked(*rechecked_att, target_rd)) {
					if (att_ok) {
						rechecked_att->persistent_set_push_live(new_entry);
						production_persistent_set_index_deps_locked(*rechecked_att, *new_entry);
						rechecked_att->persistent_set_mark_evicted(new_entry);
					} else {
						cached_attachment = nullptr;
						cached_attachment_serial = 0ull;
						new_entry->physical.use_closed.store(true, std::memory_order_release);
						if (RenderingDevice::UniformSet *us = target_rd->uniform_set_owner.get_or_null(created_rid)) {
							if (us->qualification_return == &new_entry->physical) {
								us->qualification_return = nullptr;
							}
						}
						if (new_entry->physical.event_capacity_reserved) {
							target_rd->_qualification_release_free_event(&new_entry->physical);
						}
						memdelete(new_entry);
						unlock_mutex_for_call();
						target_rd->free_rid(created_rid);
						relock_mutex_after_call();
					}
					r_result->exec_state = ANGE_WAVE_EXEC_STALE_DEVICE_EPOCH_V1;
					r_result->status = wave_result(OK);
					prepass_aborted = true;
					break;
				}
				fill_persistent_set_meta(new_entry, target_rd->uniform_set_owner.get_or_null(created_rid));
				new_entry->last_used_tick = ++rechecked_att->persistent_set_tick;
				rechecked_att->persistent_set_push_live(new_entry);
				production_persistent_set_index_deps_locked(*rechecked_att, *new_entry);
				if (!rechecked_att->persistent_set_lookup.has(new_entry->key)) {
					rechecked_att->persistent_set_lookup.insert(new_entry->key, new_entry);
					rechecked_att->persistent_set_lru_touch(new_entry);
					production_persistent_sets_evict_lru_locked(*rechecked_att);
				} else {
					rechecked_att->persistent_set_mark_evicted(new_entry);
				}
				if (!reverify_after_unlock()) {
					prepass_aborted = true;
					break;
				}
			}
		}
		if (prepass_aborted) {
			continue;
		}

		const CompiledProductionWave::BankPlan &bank = wave->banks[parity_bank];

		tls_w_patches.clear();
		tls_w_patch_ov_idx.clear();
		tls_w_override_ids.clear();
		tls_w_extra_trackers.clear();
		tls_w_extra_usages.clear();
		tls_w_overridden_slots.clear();
		tls_w_clears.clear();

		bool wave_valid = true;
		if (in.push_patch_count > 0u) {
			tls_w_patches.reserve(in.push_patch_count + in.set_override_count * 2u);
			tls_w_patch_ov_idx.reserve(in.push_patch_count + in.set_override_count * 2u);
			for (uint32_t i = 0; i < in.push_patch_count; ++i) {
				const AngeProductionWavePushPatchV1 &pp = in.push_patches[i];
				if (unlikely(pp.reserved || pp.byte_size == 0u || pp.byte_size > 16u ||
							pp.dispatch_index >= bank.dispatch_push_locs.size())) {
					r_result->exec_state = ANGE_WAVE_EXEC_FALLBACK_REQUIRED_V1;
					r_result->status = wave_result(OK);
					wave_valid = false;
					break;
				}
				const CompiledProductionWave::PushPatchLoc &loc = bank.dispatch_push_locs[pp.dispatch_index];
				if (unlikely(loc.instruction_byte_offset == UINT32_MAX ||
							pp.push_byte_offset > loc.push_bytes ||
							pp.byte_size > loc.push_bytes - pp.push_byte_offset)) {
					r_result->exec_state = ANGE_WAVE_EXEC_FALLBACK_REQUIRED_V1;
					r_result->status = wave_result(OK);
					wave_valid = false;
					break;
				}
				tls_w_patches.push_back({ loc.instruction_byte_offset + pp.push_byte_offset, pp.byte_size, pp.data });
				tls_w_patch_ov_idx.push_back(UINT32_MAX);
			}
		}
		if (!wave_valid) {
			continue;
		}

		if (in.set_override_count > 0u) {
			tls_w_override_ids.reserve(in.set_override_count);
			for (uint32_t i = 0; i < in.set_override_count; ++i) {
				const AngeProductionWaveDynamicSetOverrideV1 &ov = in.set_overrides[i];
				if (ov.override_kind == ANGE_WAVE_OVERRIDE_NONE_V1) {
					continue;
				}
				if (ov.override_kind == ANGE_WAVE_OVERRIDE_BUFFER_CLEAR_RID_V1) {
					if (ov.primary_rid == 0ull || ov.compiled_set_slot == 0u) {
						continue;
					}
					const RID clear_rid = RID::from_uint64(ov.primary_rid);
					RenderingDevice::Buffer *cbuf = rd->storage_buffer_owner.get_or_null(clear_rid);
					const bool qual_closed = cbuf && cbuf->qualification_return &&
							(cbuf->qualification_return->use_closed.load(std::memory_order_acquire) ||
									cbuf->qualification_return->enqueued ||
									cbuf->qualification_return->free_event);
					const bool immut_blocked = rd->native_immutable_resource_is_retiring(clear_rid) ||
							(rd->native_immutable_resource_is_held(clear_rid) && !rd->_production_output_fast_refresh_buffer_permitted(clear_rid));
					if (unlikely(!cbuf || !cbuf->driver_id || qual_closed || immut_blocked ||
								cbuf->native_immutable_retire_requested || cbuf->transfer_worker_index >= 0 ||
								uint64_t(ov.compiled_set_slot) > cbuf->size || (ov.compiled_set_slot & 3u) != 0u)) {
						r_result->exec_state = ANGE_WAVE_EXEC_FALLBACK_REQUIRED_V1;
						r_result->status = wave_result(OK);
						wave_valid = false;
						break;
					}
					tls_w_clears.push_back({ cbuf, clear_rid, ov.compiled_set_slot });
					continue;
				}
				const LocalVector<uint32_t> *patch_offsets = bank.set_patch_offsets.getptr(ov.compiled_set_slot);
				if (!patch_offsets || patch_offsets->is_empty()) {
					continue;
				}
				const RenderingDevice::UniformSet *ov_us = nullptr;
				PersistentSetEntry *ov_entry = nullptr;
				CompiledProductionWave::DynamicSetTemplate *sd_tmpl = nullptr;
				if (ov.override_kind == ANGE_WAVE_OVERRIDE_EXTERNAL_SET_RID_V1) {
					ov_us = rd->uniform_set_owner.get_or_null(RID::from_uint64(ov.primary_rid));
				} else if (ov.override_kind == ANGE_WAVE_OVERRIDE_SCENE_DEPTH_PAIR_V1 ||
						ov.override_kind == ANGE_WAVE_OVERRIDE_SCENE_DEPTH_TRIPLE_V1) {
					sd_tmpl = wave->dynamic_set_templates.getptr(ov.compiled_set_slot);
					if (sd_tmpl && sd_tmpl->has_scene_depth) {
						const bool want_triple = (ov.override_kind == ANGE_WAVE_OVERRIDE_SCENE_DEPTH_TRIPLE_V1) || sd_tmpl->want_normal;
						const uint32_t req_bindings = want_triple ? 3u : 2u;
						if (sd_tmpl->base_key.size() >= req_bindings && sd_tmpl->scene_depth_binding_count == req_bindings) {
							const uint64_t normal_rid_u64 = want_triple ? lookup_cached_normal_rid(*sd_tmpl, ov.secondary_rid, rd) : 0ull;
							if (!want_triple || normal_rid_u64 != 0ull) {
								thread_local PersistentSetKey tls_ov_key;
								tls_ov_key = sd_tmpl->base_key;
								PersistentSetBindingKey *kb = tls_ov_key.data();
								kb[0].rid = ov.primary_rid;
								kb[0].backing_serial = WAVE_PERSISTENT_SET_EXTERNAL_SERIAL;
								kb[1].rid = ov.secondary_rid;
								kb[1].backing_serial = WAVE_PERSISTENT_SET_EXTERNAL_SERIAL;
								if (want_triple) {
									kb[2].rid = normal_rid_u64;
									kb[2].backing_serial = WAVE_PERSISTENT_SET_EXTERNAL_SERIAL;
								}
								tls_ov_key.cached_hash64 = 0ull;
								if (PersistentSetEntry **found = attachment->persistent_set_lookup.getptr(tls_ov_key)) {
									PersistentSetEntry *entry = *found;
									if (entry && !entry->evicted && !entry->physical.use_closed.load(std::memory_order_relaxed)) {
										ov_entry = entry;
										ov_us = rd->uniform_set_owner.get_or_null(entry->rid);
										attachment->persistent_set_lru_touch(entry);
									}
								}
							}
						}
					}
				}
				if (!ov_us || !ov_us->driver_id || !ov_us->shared_textures_to_update.is_empty() || !ov_us->pending_clear_textures.is_empty()) {
					r_result->exec_state = ANGE_WAVE_EXEC_FALLBACK_REQUIRED_V1;
					r_result->status = wave_result(OK);
					wave_valid = false;
					break;
				}
				tls_w_overridden_slots.push_back(ov.compiled_set_slot);

				if (sd_tmpl && ov_entry && sd_tmpl->default_set_serial != 0ull && sd_tmpl->default_set_serial != ov_entry->serial) {
					if (PersistentSetEntry **def_found = attachment->persistent_sets_by_serial.getptr(sd_tmpl->default_set_serial)) {
						if (*def_found && (*def_found)->pin_count > 0u) {
							--(*def_found)->pin_count;
						}
					}
					(void)wave->pinned_set_serials.erase(sd_tmpl->default_set_serial);
					sd_tmpl->default_set_serial = 0ull;

					if (!wave->scene_depth_leases.is_empty()) {
						uint32_t keep = 0u;
						for (uint32_t li = 0; li < wave->scene_depth_leases.size(); ++li) {
							Ref<RendererRD::ParticlesCollisionSceneRD::DepthReadLease> &l = wave->scene_depth_leases[li];
							const Ref<RendererRD::ParticlesCollisionSceneRD::DepthSnapshotGeneration> g = l.is_valid() ? l->get_generation() : Ref<RendererRD::ParticlesCollisionSceneRD::DepthSnapshotGeneration>();
							const bool matches_live = g.is_valid() && g->meta_buffer.get_id() == ov.primary_rid && g->depth_texture.get_id() == ov.secondary_rid;
							if (!matches_live && l.is_valid()) {
								deferred_depth_releases.rd = rd;
								deferred_depth_releases.leases.push_back(l);
								l.unref();
							} else if (l.is_valid()) {
								if (keep != li) {
									wave->scene_depth_leases[keep] = l;
								}
								++keep;
							}
						}
						wave->scene_depth_leases.resize(keep);
					}

					if (attachment->resident_waves) {
						const uint64_t lease_key = (sd_tmpl->viewport_rid << 1) | (sd_tmpl->want_normal ? 1ull : 0ull);
						bool wave_still_uses_key = false;
						for (const KeyValue<uint32_t, CompiledProductionWave::DynamicSetTemplate> &tkv : wave->dynamic_set_templates) {
							if (tkv.value.has_scene_depth && tkv.value.default_set_serial != 0ull) {
								if (tkv.value.viewport_rid == 0ull ||
										((tkv.value.viewport_rid << 1) | (tkv.value.want_normal ? 1ull : 0ull)) == lease_key) {
									wave_still_uses_key = true;
									break;
								}
							}
						}
						if (!wave_still_uses_key) {
							wave->shared_depth_lease_keys.erase_unordered(lease_key);
						}
						if (Ref<RendererRD::ParticlesCollisionSceneRD::DepthReadLease> *shared_lease =
										attachment->resident_waves->shared_depth_leases.getptr(lease_key)) {
							const Ref<RendererRD::ParticlesCollisionSceneRD::DepthSnapshotGeneration> sg =
									shared_lease->is_valid() ? (*shared_lease)->get_generation() : Ref<RendererRD::ParticlesCollisionSceneRD::DepthSnapshotGeneration>();
							const bool shared_is_stale = sg.is_null() ||
									(sg->meta.flags & RendererRD::SceneDepthSnapshotMeta256::FLAG_PRESENT) == 0u ||
									sg->meta_buffer.get_id() != ov.primary_rid ||
									sg->depth_texture.get_id() != ov.secondary_rid;
							if (shared_is_stale && !resident_pool_uses_shared_depth_key_locked(attachment->resident_waves, lease_key)) {
								if (shared_lease->is_valid()) {
									deferred_depth_releases.rd = rd;
									deferred_depth_releases.leases.push_back(*shared_lease);
								}
								attachment->resident_waves->shared_depth_leases.erase(lease_key);
							}
						}
					}
				}

				const uint32_t local_ov_slot = tls_w_override_ids.size();
				tls_w_override_ids.push_back(ov_us->driver_id);
				for (uint32_t po = 0; po < patch_offsets->size(); ++po) {
					tls_w_patches.push_back({ (*patch_offsets)[po], uint32_t(sizeof(RDD::UniformSetID)), nullptr });
					tls_w_patch_ov_idx.push_back(local_ov_slot);
				}
				for (int ti = 0; ti < ov_us->draw_trackers.size(); ++ti) {
					tls_w_extra_trackers.push_back(ov_us->draw_trackers[ti]);
					tls_w_extra_usages.push_back(ov_us->draw_trackers_usage[ti]);
				}
			}
		}
		if (!wave_valid) {
			continue;
		}

		if (!wave->dynamic_set_templates.is_empty()) {
			for (const KeyValue<uint32_t, CompiledProductionWave::DynamicSetTemplate> &kv : wave->dynamic_set_templates) {
				if (!kv.value.has_scene_depth) {
					continue;
				}
				const LocalVector<uint32_t> *slot_offsets = bank.set_patch_offsets.getptr(kv.key);
				if (!slot_offsets || slot_offsets->is_empty()) {
					continue;
				}
				if (tls_w_overridden_slots.has(kv.key)) {
					continue;
				}
				if (kv.value.default_set_serial == 0ull) {
					r_result->exec_state = ANGE_WAVE_EXEC_STALE_PHYSICAL_EPOCH_V1;
					r_result->status = wave_result(OK);
					wave_valid = false;
					break;
				}
				PersistentSetEntry **def_found = attachment->persistent_sets_by_serial.getptr(kv.value.default_set_serial);
				if (!def_found || !*def_found || (*def_found)->evicted ||
						(*def_found)->physical.use_closed.load(std::memory_order_acquire)) {
					r_result->exec_state = ANGE_WAVE_EXEC_STALE_PHYSICAL_EPOCH_V1;
					r_result->status = wave_result(OK);
					wave_valid = false;
					break;
				}
				const RenderingDevice::UniformSet *def_us = rd->uniform_set_owner.get_or_null((*def_found)->rid);
				if (!def_us || !def_us->driver_id || !def_us->shared_textures_to_update.is_empty() || !def_us->pending_clear_textures.is_empty()) {
					r_result->exec_state = ANGE_WAVE_EXEC_STALE_PHYSICAL_EPOCH_V1;
					r_result->status = wave_result(OK);
					wave_valid = false;
					break;
				}
				for (int ti = 0; ti < def_us->draw_trackers.size(); ++ti) {
					tls_w_extra_trackers.push_back(def_us->draw_trackers[ti]);
					tls_w_extra_usages.push_back(def_us->draw_trackers_usage[ti]);
				}
			}
		}
		if (!wave_valid) {
			continue;
		}

		// Hazard check: only hoist this wave's clears/scatter copies ahead of earlier pending waves
		// if every destination tracker of this wave's clears & scatters is disjoint from all trackers
		// already touched by earlier pending waves.
		if (!tls_pending_waves.is_empty()) {
			bool has_hazard = false;
			for (uint32_t ci = 0; ci < tls_w_clears.size() && !has_hazard; ++ci) {
				if (!tls_w_clears[ci].buffer->draw_tracker || tls_pending_touched_trackers.has(tls_w_clears[ci].buffer->draw_tracker)) {
					has_hazard = true;
				}
			}
			if (!has_hazard && !bank.scatter_copies.is_empty() && wave->param_ring_buf.id && wave->param_ring_mapped && in.param_slab_bytes > 0u) {
				for (uint32_t ui = 0; ui < bank.upload_dst_trackers.size(); ++ui) {
					if (tls_pending_touched_trackers.has(bank.upload_dst_trackers[ui])) {
						has_hazard = true;
						break;
					}
				}
			}
			if (has_hazard) {
				flush_pending_group();
			}
		}

		// Enqueue into pending group.
		const uint32_t ov_base = tls_batch_override_ids.size();
		for (uint32_t i = 0; i < tls_w_override_ids.size(); ++i) {
			tls_batch_override_ids.push_back(tls_w_override_ids[i]);
		}
		const uint32_t patches_begin = tls_batch_patches.size();
		for (uint32_t i = 0; i < tls_w_patches.size(); ++i) {
			tls_batch_patches.push_back(tls_w_patches[i]);
			const uint32_t local_ov = tls_w_patch_ov_idx[i];
			tls_batch_patch_override_idx.push_back(local_ov == UINT32_MAX ? UINT32_MAX : (ov_base + local_ov));
		}
		const uint32_t extra_begin = tls_batch_extra_trackers.size();
		for (uint32_t i = 0; i < tls_w_extra_trackers.size(); ++i) {
			tls_batch_extra_trackers.push_back(tls_w_extra_trackers[i]);
			tls_batch_extra_usages.push_back(tls_w_extra_usages[i]);
		}
		for (uint32_t i = 0; i < tls_w_clears.size(); ++i) {
			tls_batch_clears.push_back(tls_w_clears[i]);
			if (tls_w_clears[i].buffer->draw_tracker) {
				tls_pending_touched_trackers.insert(tls_w_clears[i].buffer->draw_tracker);
			}
		}
		for (uint32_t i = 0; i < bank.upload_dst_trackers.size(); ++i) {
			if (bank.upload_dst_trackers[i]) {
				tls_pending_touched_trackers.insert(bank.upload_dst_trackers[i]);
			}
		}
		for (uint32_t i = 0; i < bank.compute_list.trackers.size(); ++i) {
			if (bank.compute_list.trackers[i]) {
				tls_pending_touched_trackers.insert(bank.compute_list.trackers[i]);
			}
		}
		for (uint32_t i = 0; i < tls_w_extra_trackers.size(); ++i) {
			if (tls_w_extra_trackers[i]) {
				tls_pending_touched_trackers.insert(tls_w_extra_trackers[i]);
			}
		}
		for (uint32_t i = 0; i < bank.status_src_trackers.size(); ++i) {
			if (bank.status_src_trackers[i]) {
				tls_pending_touched_trackers.insert(bank.status_src_trackers[i]);
			}
		}

		PendingWaveExec pw;
		pw.input_index = widx;
		pw.wave = wave;
		pw.parity_bank = parity_bank;
		pw.ring_slot = ring_slot;
		pw.uses_ring = uses_ring;
		pw.next_internal_seq = next_internal_seq;
		pw.patches_begin = patches_begin;
		pw.patches_count = tls_w_patches.size();
		pw.extra_begin = extra_begin;
		pw.extra_count = tls_w_extra_trackers.size();
		tls_pending_waves.push_back(pw);
		tls_pending_wave_set.insert(wave);
	}

	flush_pending_group();
	return wave_result(OK);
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
	if (const LocalVector<uint32_t> *active_slots = production_active_attachment_slots(*this)) {
		for (uint32_t slot : *active_slots) {
			ProductionAttachment *cand = production_attachments[slot];
			if (!cand || !cand->resident_waves) {
				continue;
			}
			if (CompiledProductionWave **found = cand->resident_waves->waves.getptr(p_wave.wave_serial)) {
				owner_attachment = cand;
				wave = *found;
				break;
			}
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

	WaveStatusSharedState &st = *wave->shared_state;
	MutexLock st_lock(st.mutex);
	if (st.has_first_fault_snapshot && st.first_fault_snapshot.size() == wave->status_slot_logical_bytes) {
		r_result->completed_exec_seq = st.first_fault_caller_exec_seq;
		r_result->mapped_status_ptr = st.first_fault_snapshot.ptr();
		r_result->mapped_status_bytes = wave->status_slot_logical_bytes;
		r_result->fault_or_accumulator = st.first_fault_or;
		r_result->ready = 1u;
		r_result->status = wave_result(OK);
		return r_result->status;
	}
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

GDExtensionDeviceSessionResultV1 Registry::production_wave_poll_status_batch_v1(
		const AngeProductionWavePollStatusBatchInputV1 *p_input,
		AngeProductionWavePollStatusResultV1 *r_results) {
	if (!wave_aligned(p_input) || !wave_abi_valid(p_input->abi, uint32_t(sizeof(AngeProductionWavePollStatusBatchInputV1))) ||
			p_input->flags != 0u) {
		return wave_result(ERR_INVALID_PARAMETER, 2u);
	}
	if (p_input->count == 0u) {
		return wave_result(OK);
	}
	if (!wave_aligned(p_input->waves) || !wave_aligned(r_results)) {
		return wave_result(ERR_INVALID_PARAMETER, 2u);
	}
	for (uint32_t i = 0; i < p_input->count; ++i) {
		std::memset(&r_results[i], 0, sizeof(r_results[i]));
		r_results[i].abi = { ANGE_PRODUCTION_WAVE_ABI_VERSION_V1, uint32_t(sizeof(AngeProductionWavePollStatusResultV1)), 0 };
	}

	Lock lock(*this);
	ProductionAttachment *cached_attachment = nullptr;
	uint64_t cached_attachment_serial = 0ull;
	RenderingDevice *polled_rds[4] = {};
	uint32_t polled_rd_count = 0u;
	LocalVector<RenderingDevice *> polled_rds_overflow;
	auto rd_already_polled = [&](RenderingDevice *p_rd) -> bool {
		for (uint32_t k = 0; k < polled_rd_count; ++k) {
			if (polled_rds[k] == p_rd) {
				return true;
			}
		}
		for (uint32_t k = 0; k < polled_rds_overflow.size(); ++k) {
			if (polled_rds_overflow[k] == p_rd) {
				return true;
			}
		}
		return false;
	};
	auto mark_rd_polled = [&](RenderingDevice *p_rd) {
		if (polled_rd_count < 4u) {
			polled_rds[polled_rd_count++] = p_rd;
		} else {
			polled_rds_overflow.push_back(p_rd);
		}
	};

	for (uint32_t i = 0; i < p_input->count; ++i) {
		const AngeProductionWaveHandleV1 &w = p_input->waves[i];
		AngeProductionWavePollStatusResultV1 *r_result = &r_results[i];
		if (w.registry_instance != instance || w.wave_serial == 0ull) {
			r_result->status = wave_result(ERR_DOES_NOT_EXIST, 16u);
			continue;
		}

		ProductionAttachment *owner_attachment = nullptr;
		CompiledProductionWave *wave = nullptr;
		if (cached_attachment && cached_attachment->serial == cached_attachment_serial && cached_attachment->resident_waves) {
			if (CompiledProductionWave **found = cached_attachment->resident_waves->waves.getptr(w.wave_serial)) {
				owner_attachment = cached_attachment;
				wave = *found;
			}
		}
		if (!wave) {
			if (const LocalVector<uint32_t> *active_slots = production_active_attachment_slots(*this)) {
				for (uint32_t slot : *active_slots) {
					ProductionAttachment *cand = production_attachments[slot];
					if (!cand || !cand->resident_waves) {
						continue;
					}
					if (CompiledProductionWave **found = cand->resident_waves->waves.getptr(w.wave_serial)) {
						owner_attachment = cand;
						wave = *found;
						cached_attachment = cand;
						cached_attachment_serial = cand->serial;
						break;
					}
				}
			}
		}
		if (!wave) {
			r_result->status = wave_result(ERR_DOES_NOT_EXIST, 16u);
			continue;
		}
		if (!wave->status_ring_enabled || !wave->status_ring_mapped || !wave->shared_state) {
			r_result->ready = 0u;
			r_result->status = wave_result(OK);
			continue;
		}

		if (owner_attachment) {
			ProductionAttachment *live_att = nullptr;
			RenderingDevice *rd = nullptr;
			if (production_attachment_locked({ instance, owner_attachment->serial }, true, live_att, rd) == OK &&
					rd && rd->driver && !production_attachment_is_closing_locked(*owner_attachment, rd)) {
				if (!rd_already_polled(rd)) {
					rd->driver->poll_wave_completions();
					mark_rd_polled(rd);
				}
			}
		}

		WaveStatusSharedState &st = *wave->shared_state;
		MutexLock st_lock(st.mutex);
		if (st.has_first_fault_snapshot && st.first_fault_snapshot.size() == wave->status_slot_logical_bytes) {
			r_result->completed_exec_seq = st.first_fault_caller_exec_seq;
			r_result->mapped_status_ptr = st.first_fault_snapshot.ptr();
			r_result->mapped_status_bytes = wave->status_slot_logical_bytes;
			r_result->fault_or_accumulator = st.first_fault_or;
			r_result->ready = 1u;
			r_result->status = wave_result(OK);
			continue;
		}
		const uint64_t completed_internal = st.completed_internal_seq.load(std::memory_order_acquire);
		if (completed_internal == 0ull || st.completed_has_status.load(std::memory_order_relaxed) == 0u) {
			r_result->ready = 0u;
			r_result->status = wave_result(OK);
			continue;
		}

		const uint32_t slot = st.completed_ring_slot.load(std::memory_order_relaxed);
		const uint64_t caller_seq = st.completed_caller_exec_seq.load(std::memory_order_relaxed);
		if (slot >= wave->ring_depth) {
			r_result->ready = 0u;
			r_result->status = wave_result(OK);
			continue;
		}

		const uint8_t *slot_ptr = wave->status_ring_mapped + size_t(slot) * size_t(wave->status_slot_stride);
		const AngeWaveStatusHeaderV1 *hdr = reinterpret_cast<const AngeWaveStatusHeaderV1 *>(slot_ptr);
		if (hdr->magic != ANGE_WAVE_STATUS_HEADER_MAGIC_V1 || hdr->wave_exec_seq != caller_seq) {
			r_result->ready = 0u;
			r_result->status = wave_result(OK);
			continue;
		}

		r_result->completed_exec_seq = caller_seq;
		r_result->mapped_status_ptr = slot_ptr;
		r_result->mapped_status_bytes = wave->status_slot_logical_bytes;
		r_result->fault_or_accumulator = hdr->fault_or_accumulator;
		r_result->ready = 1u;
		r_result->status = wave_result(OK);
	}
	return wave_result(OK);
}

GDExtensionDeviceSessionResultV1 Registry::production_wave_destroy_v1(const AngeProductionWaveHandleV1 &p_wave) {
	if (p_wave.registry_instance != instance || p_wave.wave_serial == 0ull) {
		return wave_result(ERR_DOES_NOT_EXIST, 16u);
	}
	ProductionWaveCloseDeferred deferred;
	{
		Lock lock(*this);
		ProductionAttachment *attachment = nullptr;
		CompiledProductionWave *wave = nullptr;
		if (const LocalVector<uint32_t> *active_slots = production_active_attachment_slots(*this)) {
			for (uint32_t slot : *active_slots) {
				ProductionAttachment *cand = production_attachments[slot];
				if (!cand || !cand->resident_waves) {
					continue;
				}
				if (CompiledProductionWave **found = cand->resident_waves->waves.getptr(p_wave.wave_serial)) {
					attachment = cand;
					wave = *found;
					break;
				}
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

		deferred.device_index = attachment->device;
		deferred.device_epoch = (attachment->device < RECORD_CAPACITY && device_records.is_allocated(attachment->device))
				? device_records[attachment->device].epoch
				: 0ull;
		deferred.leases_to_release = std::move(wave->scene_depth_leases);
		if (wave->param_ring_buf.id) {
			deferred.buffers_to_dispose.push_back(wave->param_ring_buf);
			wave->param_ring_buf = RDD::BufferID();
			wave->param_ring_mapped = nullptr;
		}
		if (wave->status_ring_buf.id) {
			deferred.buffers_to_dispose.push_back(wave->status_ring_buf);
			wave->status_ring_buf = RDD::BufferID();
			wave->status_ring_mapped = nullptr;
		}
		memdelete(wave);

		if (attachment->resident_waves->waves.is_empty() && attachment->resident_waves->compiling_waves.is_empty()) {
			for (KeyValue<uint64_t, Ref<RendererRD::ParticlesCollisionSceneRD::DepthReadLease>> &lkv : attachment->resident_waves->shared_depth_leases) {
				if (lkv.value.is_valid()) {
					deferred.leases_to_release.push_back(lkv.value);
				}
			}
			attachment->resident_waves->shared_depth_leases.clear();
			memdelete(attachment->resident_waves);
			attachment->resident_waves = nullptr;
		} else {
			prune_unreferenced_shared_depth_leases_locked(attachment->resident_waves, deferred.leases_to_release);
		}
	}

	production_waves_flush_deferred_unlocked(deferred);
	return wave_result(OK);
}

} // namespace GDExtensionDeviceExit
