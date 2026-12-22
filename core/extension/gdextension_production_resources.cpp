/**************************************************************************/
/*  gdextension_production_resources.cpp                                  */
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
#include "core/extension/gdextension_qualification_internal.h"

namespace GDExtensionDeviceExit {
namespace {
template <class T>
bool aligned(const T *p_value) {
	return p_value && uintptr_t(p_value) % alignof(T) == 0;
}
bool abi(const GDExtensionDeviceExitAbi &p_abi) {
	return p_abi.abi_version == 1 && p_abi.struct_size == sizeof(p_abi) && !p_abi.reserved;
}
GDExtensionDeviceSessionResultV1 result(Error p_error) {
	return { int32_t(p_error), p_error == OK ? 0u : 16u, 0, 0 };
}
using RdUnlock = MutexScopeUnlock<Mutex>;
} // namespace

GDExtensionDeviceSessionResultV1 Registry::production_import_storage_locked(ProductionRequest &request, RenderingDevice &rd, uint32_t p_slot, const GDExtensionStorageBackingV1 &p_backing, ProductionBatchPrepCache *p_batch_cache) {
	if (unlikely(!abi(p_backing.abi))) {
		return result(ERR_INVALID_PARAMETER);
	}
	if (unlikely(p_slot >= request.resource_count || !request.serial || !request.attachment)) {
		return result(ERR_INVALID_PARAMETER);
	}
	ProductionResourceSlot *slot = &request.resources[p_slot];
	if (unlikely(slot->request != &request || slot->request_serial != request.serial)) {
		return result(ERR_INVALID_DATA);
	}
	const auto &decl = slot->declaration;
	if (unlikely(decl.resource_kind != GDEXTENSION_PRODUCTION_STORAGE_V1 || decl.ownership != GDEXTENSION_PRODUCTION_RETAINED_PREPARED_V1 || p_backing.backing.registry_instance != instance || !p_backing.backing.handle_serial || request.frozen)) {
		return result(ERR_INVALID_DATA);
	}
	// Fast path across & within locked Stage-2 batches while resource_permission_epoch
	// is unchanged: reuse verified (handle_serial -> phys/backing) without re-hashing
	// the bridge or acquiring rd.storage_buffer_owner's SpinLock.
	if (likely(p_batch_cache && p_backing.state == 1 && p_backing.native_error == OK)) {
		const ProductionBatchPrepCache::StorageSerialSummary *cached = p_batch_cache->find_storage_serial(p_backing.backing.handle_serial);
		if (likely(cached && cached->phys &&
					cached->rid == p_backing.rid &&
					cached->backing_serial == p_backing.backing_serial &&
					cached->byte_size == p_backing.byte_size &&
					cached->usage_bits == p_backing.usage_bits &&
					cached->origin_slot == decl.original_slot &&
					cached->origin_part == decl.original_part &&
					cached->origin_generation == decl.original_generation &&
					cached->byte_size == decl.physical_bytes &&
					(decl.required_usage & ~uint64_t(cached->usage_bits)) == 0ull)) {
			if (unlikely(slot->imported && (slot->primary.get_id() != cached->rid || slot->backing_serial != cached->backing_serial || slot->use_count != 1))) {
				return result(ERR_INVALID_DATA);
			}
			const Error attach_error = slot->uses[0].attach_locked_fast(*cached->phys, request, request.serial);
			if (unlikely(attach_error != OK)) {
				return result(attach_error);
			}
			slot->primary = RID::from_uint64(cached->rid);
			slot->backing_serial = cached->backing_serial;
			slot->use_count = 1;
			slot->imported = true;
			if (likely(!slot->retiring && !slot->output_alias_prepared && !slot->output_guard_readonly && !slot->output_guard_history && (!request.ever_had_output_predecessor || slot->output_predecessor_view.is_empty()) && cached->rid != 0ull && cached->backing_serial != 0ull)) {
				p_batch_cache->record_retained_storage(p_slot, decl.physical_bytes, cached->rid, cached->backing_serial, cached->phys);
			}
			return result(OK);
		}
	}
	Error error = OK;
	auto try_import_storage_from_bridge = [&](QualificationBridge *bridge, uint32_t bridge_slot, GDExtensionDeviceSessionResultV1 &out_res) -> bool {
		if (!bridge || bridge->library != request.attachment->library || bridge->device != request.attachment->device || bridge->epoch != request.attachment->epoch) {
			return false;
		}
		auto *child = bridge->find_storage_by_serial_locked(p_backing.backing.handle_serial);
		if (!child) {
			return false;
		}
		request.attachment->cached_bridge_slot = bridge_slot;
		const auto &stored = child->backing;
		auto *buffer = rd.storage_buffer_owner.get_or_null(RID::from_uint64(stored.rid));
		if (child->creating || child->retiring || child->acknowledged || child->maintenance_error != OK || !abi(stored.abi) || stored.state != 1 || stored.native_error != OK || stored.backing.registry_instance != instance || stored.backing.handle_serial != child->serial || stored.rid != p_backing.rid || stored.backing_serial != p_backing.backing_serial || stored.byte_size != p_backing.byte_size || stored.usage_bits != p_backing.usage_bits || stored.native_error != p_backing.native_error || stored.state != p_backing.state || child->origin.allocation_slot != decl.original_slot || child->origin.part != decl.original_part || child->origin.allocation_generation != decl.original_generation || child->origin.bytes != decl.physical_bytes || stored.byte_size != decl.physical_bytes || (decl.required_usage & ~stored.usage_bits) || !buffer || !buffer->driver_id || buffer->qualification_return != &child->physical || buffer->backing_serial != stored.backing_serial || buffer->size != stored.byte_size || child->physical.bridge != bridge->serial || child->physical.child != child->serial || child->physical.rid != stored.rid || child->physical.serial != stored.backing_serial) {
			out_res = result(ERR_INVALID_DATA);
			return true;
		}
		if (slot->imported && (slot->primary.get_id() != stored.rid || slot->backing_serial != stored.backing_serial || slot->use_count != 1)) {
			out_res = result(ERR_INVALID_DATA);
			return true;
		}
		error = slot->uses[0].attach(child->physical, request, request.serial);
		if (error != OK) {
			out_res = result(error);
			return true;
		}
		slot->primary = RID::from_uint64(stored.rid);
		slot->backing_serial = stored.backing_serial;
		slot->use_count = 1;
		slot->imported = true;
		if (p_batch_cache) {
			p_batch_cache->record_storage_serial(
					child->serial, bridge_slot,
					child->origin.allocation_slot, child->origin.part, child->origin.allocation_generation,
					stored.rid, stored.backing_serial, stored.byte_size, stored.usage_bits, &child->physical);
			if (!slot->retiring && !slot->output_alias_prepared && !slot->output_guard_readonly && !slot->output_guard_history && slot->output_predecessor_view.is_empty() && stored.rid != 0ull && stored.backing_serial != 0ull) {
				p_batch_cache->record_retained_storage(p_slot, decl.physical_bytes, stored.rid, stored.backing_serial, &child->physical);
			}
		}
		out_res = result(OK);
		return true;
	};
	GDExtensionDeviceSessionResultV1 out_res = {};
	const uint32_t cached_slot = request.attachment->cached_bridge_slot;
	if (cached_slot < RECORD_CAPACITY && try_import_storage_from_bridge(qualification_bridges[cached_slot], cached_slot, out_res)) {
		return out_res;
	}
	for (uint32_t bi = 0; bi < RECORD_CAPACITY; ++bi) {
		if (bi == cached_slot) {
			continue;
		}
		if (try_import_storage_from_bridge(qualification_bridges[bi], bi, out_res)) {
			return out_res;
		}
	}
	return result(ERR_DOES_NOT_EXIST);
}

GDExtensionDeviceSessionResultV1 Registry::production_import_storage_batch_locked(
		ProductionRequest &request,
		RenderingDevice &rd,
		const AngeProductionStorageImportItemV1 *p_items,
		uint32_t p_count,
		uint32_t &r_done,
		ProductionBatchPrepCache *p_batch_cache) {
	if (p_count == 0u) {
		return result(OK);
	}
	if (unlikely(!request.serial || !request.attachment || !p_batch_cache || p_batch_cache->slots_survived_unlock || p_batch_cache->serial_cache_epoch == 0u)) {
		for (uint32_t i = 0; i < p_count; ++i) {
			if (unlikely(p_items[i].reserved)) {
				return { int32_t(ERR_INVALID_PARAMETER), 2u, 0, 0 };
			}
			const auto res = production_import_storage_locked(request, rd, p_items[i].resource_slot, p_items[i].backing, p_batch_cache);
			if (unlikely(res.native_error != OK)) {
				return res;
			}
			++r_done;
		}
		return result(OK);
	}
	const uint64_t req_serial = request.serial;
	const uint32_t res_count = request.resource_count;
	const bool req_frozen = request.frozen;
	const bool ever_had_pred = request.ever_had_output_predecessor;
	const uint64_t reg_inst = instance;
	ProductionResourceSlot *const res_ptr = request.resources;
	ProductionBatchPrepCache::SlotSummary *const batch_slots = p_batch_cache->slots.ptr();
	QualificationPhysicalReturn **const batch_phys0 = p_batch_cache->slot_phys0.ptr();
	uint8_t *const batch_storage_bits = p_batch_cache->slot_storage_bits.ptr();
	const uint32_t batch_slot_count = p_batch_cache->slots.size();
	const uint32_t batch_slot_epoch = p_batch_cache->slot_epoch;

	// 8-entry lookahead ring avoids repeating find_storage_serial() per item
	// and pipelines 3 dependent cache fetches (serial table -> phys -> phys->production_uses).
	constexpr uint32_t RING_MASK = 7u;
	const ProductionBatchPrepCache::StorageSerialSummary *cached_ring[8] = {};
	const uint32_t prefill = MIN(p_count, 4u);
	for (uint32_t p = 0; p < prefill; ++p) {
		const auto &it = p_items[p];
		const auto *c = p_batch_cache->find_storage_serial(it.backing.backing.handle_serial);
		cached_ring[p & RING_MASK] = c;
#if defined(__GNUC__) || defined(__clang__)
		if (likely(it.resource_slot < res_count)) {
			const uint8_t *sb = reinterpret_cast<const uint8_t *>(&res_ptr[it.resource_slot]);
			__builtin_prefetch(sb, 1, 1);
			__builtin_prefetch(sb + 128, 1, 1);
		}
		if (likely(c && c->phys)) {
			__builtin_prefetch(c->phys, 1, 1);
		}
#endif
	}

	for (uint32_t i = 0; i < p_count; ++i) {
#if defined(__GNUC__) || defined(__clang__)
		if (i + 8u < p_count) {
			const auto &pf8 = p_items[i + 8u];
			if (likely(pf8.resource_slot < res_count)) {
				const uint8_t *sb = reinterpret_cast<const uint8_t *>(&res_ptr[pf8.resource_slot]);
				__builtin_prefetch(sb, 1, 1);
				__builtin_prefetch(sb + 128, 1, 1);
			}
			p_batch_cache->prefetch_storage_serial(pf8.backing.backing.handle_serial);
		}
		if (i + 4u < p_count) {
			const auto &pf4 = p_items[i + 4u];
			const auto *c4 = p_batch_cache->find_storage_serial(pf4.backing.backing.handle_serial);
			cached_ring[(i + 4u) & RING_MASK] = c4;
			if (likely(c4 && c4->phys)) {
				__builtin_prefetch(c4->phys, 1, 1);
			}
			if (likely(pf4.resource_slot < batch_slot_count)) {
				__builtin_prefetch(&batch_slots[pf4.resource_slot], 1, 1);
			}
		}
		if (i + 2u < p_count) {
			if (const auto *c2 = cached_ring[(i + 2u) & RING_MASK]; likely(c2 && c2->phys)) {
				if (ProductionResourceUse *head2 = c2->phys->production_uses; likely(head2 != nullptr)) {
					__builtin_prefetch(head2, 1, 1);
				}
			}
		}
#else
		if (i + 4u < p_count) {
			cached_ring[(i + 4u) & RING_MASK] = p_batch_cache->find_storage_serial(p_items[i + 4u].backing.backing.handle_serial);
		}
#endif
		const auto &item = p_items[i];
		if (unlikely(item.reserved)) {
			return { int32_t(ERR_INVALID_PARAMETER), 2u, 0, 0 };
		}
		const uint32_t p_slot = item.resource_slot;
		const auto &p_backing = item.backing;
		const auto *cached = cached_ring[i & RING_MASK];
		if (likely(cached && cached->phys &&
					p_slot < res_count && !req_frozen &&
					abi(p_backing.abi) &&
					p_backing.state == 1 && p_backing.native_error == OK &&
					p_backing.backing.registry_instance == reg_inst &&
					cached->rid == p_backing.rid &&
					cached->backing_serial == p_backing.backing_serial &&
					cached->byte_size == p_backing.byte_size &&
					cached->usage_bits == p_backing.usage_bits)) {
			ProductionResourceSlot *slot = &res_ptr[p_slot];
			const auto &decl = slot->declaration;
			if (likely(slot->request == &request && slot->request_serial == req_serial &&
						decl.resource_kind == GDEXTENSION_PRODUCTION_STORAGE_V1 &&
						decl.ownership == GDEXTENSION_PRODUCTION_RETAINED_PREPARED_V1 &&
						cached->origin_slot == decl.original_slot &&
						cached->origin_part == decl.original_part &&
						cached->origin_generation == decl.original_generation &&
						cached->byte_size == decl.physical_bytes &&
						(decl.required_usage & ~uint64_t(cached->usage_bits)) == 0ull &&
						!slot->imported)) {
				const Error attach_error = slot->uses[0].attach_locked_fast(*cached->phys, request, req_serial);
				if (likely(attach_error == OK)) {
					slot->primary = RID::from_uint64(cached->rid);
					slot->backing_serial = cached->backing_serial;
					slot->use_count = 1;
					slot->imported = true;
					if (likely(p_slot < batch_slot_count && !slot->retiring && !slot->output_alias_prepared &&
								!slot->output_guard_readonly && !slot->output_guard_history &&
								(!ever_had_pred || slot->output_predecessor_view.is_empty()) &&
								cached->rid != 0ull && cached->backing_serial != 0ull)) {
						auto &s = batch_slots[p_slot];
						s.epoch = batch_slot_epoch;
						s.flags = ProductionBatchPrepCache::FLAG_RETAINED_STORAGE;
						s.physical_bytes = decl.physical_bytes;
						s.primary_rid = cached->rid;
						s.backing_serial = cached->backing_serial;
						batch_phys0[p_slot] = cached->phys;
						batch_storage_bits[p_slot] = 1u;
					}
					++r_done;
					continue;
				}
				return result(attach_error);
			}
		}
		// Cache miss, re-import, or validation failure: route through full path.
		const auto res = production_import_storage_locked(request, rd, p_slot, p_backing, p_batch_cache);
		if (unlikely(res.native_error != OK)) {
			return res;
		}
		++r_done;
	}
	return result(OK);
}

GDExtensionDeviceSessionResultV1 Registry::production_import_storage(GDExtensionProductionRequestRefV1 p_ref, uint32_t p_slot, const GDExtensionStorageBackingV1 *p_backing) {
	if (!aligned(p_backing) || !abi(p_backing->abi)) {
		return result(ERR_INVALID_PARAMETER);
	}
	Lock lock(*this);
	ProductionRequest *request = nullptr;
	RenderingDevice *rd = nullptr;
	Error error = production_request_locked(p_ref, true, request, rd);
	if (error != OK) {
		return result(error);
	}
	if (!rd->_thread_safe_.try_lock()) {
		return result(ERR_BUSY);
	}
	RdUnlock unlock{ rd->_thread_safe_ };
	return production_import_storage_locked(*request, *rd, p_slot, *p_backing);
}

GDExtensionDeviceSessionResultV1 Registry::production_import_unit_locked(ProductionRequest &request, RenderingDevice &rd, uint32_t p_slot, const GDExtensionNativeUnitBackingV1 &p_backing, ProductionBatchPrepCache *p_batch_cache) {
	if (unlikely(!abi(p_backing.abi))) {
		return result(ERR_INVALID_PARAMETER);
	}
	if (unlikely(p_slot >= request.resource_count || !request.serial || !request.attachment)) {
		return result(ERR_INVALID_PARAMETER);
	}
	ProductionResourceSlot *slot = &request.resources[p_slot];
	if (unlikely(slot->request != &request || slot->request_serial != request.serial)) {
		return result(ERR_INVALID_DATA);
	}
	const auto &decl = slot->declaration;
	if (unlikely(decl.resource_kind != GDEXTENSION_PRODUCTION_UNIT_V1 || decl.ownership != GDEXTENSION_PRODUCTION_RETAINED_PREPARED_V1 || p_backing.unit.registry_instance != instance || !p_backing.unit.handle_serial || request.frozen || decl.physical_bytes || decl.required_usage)) {
		return result(ERR_INVALID_DATA);
	}
	if (likely(p_batch_cache && p_backing.known_mask == 3 && !p_backing.possible_mask && p_backing.native_error == OK && p_backing.state == 1)) {
		const ProductionBatchPrepCache::UnitSerialSummary *cached = p_batch_cache->find_unit_serial(p_backing.unit.handle_serial);
		if (likely(cached && cached->shader_phys && cached->pipeline_phys &&
					cached->shader_rid == p_backing.shader_rid &&
					cached->pipeline_rid == p_backing.pipeline_rid &&
					cached->shader_serial == p_backing.shader_serial &&
					cached->pipeline_serial == p_backing.pipeline_serial &&
					cached->effective_flags == p_backing.effective_flags &&
					cached->phase == p_backing.phase &&
					cached->event_seq == p_backing.event_seq &&
					cached->library_generation == request.attachment->library_generation &&
					cached->origin_slot == decl.original_slot &&
					cached->origin_part == decl.original_part &&
					cached->origin_generation == decl.original_generation)) {
			if (unlikely(slot->imported && (slot->primary.get_id() != cached->pipeline_rid || slot->secondary.get_id() != cached->shader_rid || slot->use_count != 2))) {
				return result(ERR_INVALID_DATA);
			}
			if (unlikely(cached->shader_phys->use_closed.load(std::memory_order_relaxed) || cached->pipeline_phys->use_closed.load(std::memory_order_relaxed) ||
						cached->shader_phys->enqueued || cached->pipeline_phys->enqueued ||
						cached->shader_phys->reserved_event || cached->pipeline_phys->reserved_event ||
						cached->shader_phys->free_event || cached->pipeline_phys->free_event)) {
				return result(ERR_UNAVAILABLE);
			}
			Error error = slot->uses[0].attach_locked_fast(*cached->shader_phys, request, request.serial);
			if (unlikely(error != OK)) {
				return result(error);
			}
			error = slot->uses[1].attach_locked_fast(*cached->pipeline_phys, request, request.serial);
			if (unlikely(error != OK)) {
				if (!slot->imported) {
					const Error rollback = slot->uses[0].detach(request, request.serial);
					if (rollback != OK) {
						return result(rollback);
					}
				}
				return result(error);
			}
			slot->primary = RID::from_uint64(cached->pipeline_rid);
			slot->secondary = RID::from_uint64(cached->shader_rid);
			slot->backing_serial = cached->pipeline_serial;
			slot->use_count = 2;
			slot->imported = true;
			if (likely(!slot->retiring && cached->shader_rid != 0ull && cached->shader_serial != 0ull)) {
				p_batch_cache->record_retained_unit(p_slot, cached->shader_rid, cached->shader_serial, cached->shader_phys);
			}
			return result(OK);
		}
	}
	Error error = OK;
	auto try_import_unit_from_bridge = [&](QualificationBridge *bridge, uint32_t bridge_slot, GDExtensionDeviceSessionResultV1 &out_res) -> bool {
		if (!bridge || bridge->library != request.attachment->library || bridge->device != request.attachment->device || bridge->epoch != request.attachment->epoch) {
			return false;
		}
		QualificationBridge::NativeUnit *child = bridge->find_unit_by_serial_locked(p_backing.unit.handle_serial);
		if (!child) {
			return false;
		}
		request.attachment->cached_bridge_slot = bridge_slot;
		{
			const auto &stored = child->backing;
			auto *shader = rd.shader_owner.get_or_null(RID::from_uint64(stored.shader_rid));
			auto *pipeline = rd.compute_pipeline_owner.get_or_null(RID::from_uint64(stored.pipeline_rid));
			if (child->creating || child->retiring || child->acknowledged || child->maintenance_error != OK || !abi(stored.abi) || stored.unit.registry_instance != instance || stored.unit.handle_serial != child->serial || stored.known_mask != 3 || stored.possible_mask || stored.native_error != OK || stored.state != 1 || stored.shader_rid != p_backing.shader_rid || stored.pipeline_rid != p_backing.pipeline_rid || stored.shader_serial != p_backing.shader_serial || stored.pipeline_serial != p_backing.pipeline_serial || stored.known_mask != p_backing.known_mask || stored.possible_mask != p_backing.possible_mask || stored.state != p_backing.state || stored.effective_flags != p_backing.effective_flags || stored.native_error != p_backing.native_error || stored.phase != p_backing.phase || stored.event_seq != p_backing.event_seq || child->origin.library_generation != request.attachment->library_generation || child->origin.record_slot != decl.original_slot || child->origin.physical_unit != decl.original_part || child->origin.preparation_generation != decl.original_generation || !shader || !shader->driver_id || !pipeline || !pipeline->driver_id || pipeline->shader.get_id() != stored.shader_rid || pipeline->shader_driver_id != shader->driver_id || shader->qualification_return != &child->shader || pipeline->qualification_return != &child->pipeline || child->shader.bridge != bridge->serial || child->pipeline.bridge != bridge->serial || child->shader.child != child->serial || child->pipeline.child != child->serial || child->shader.rid != stored.shader_rid || child->pipeline.rid != stored.pipeline_rid || child->shader.serial != stored.shader_serial || child->pipeline.serial != stored.pipeline_serial) {
				out_res = result(ERR_INVALID_DATA);
				return true;
			}
			if (slot->imported && (slot->primary.get_id() != stored.pipeline_rid || slot->secondary.get_id() != stored.shader_rid || slot->use_count != 2)) {
				out_res = result(ERR_INVALID_DATA);
				return true;
			}
			// Check both original physical children before installing either edge.
			if (child->shader.use_closed.load(std::memory_order_acquire) || child->pipeline.use_closed.load(std::memory_order_acquire) || child->shader.enqueued || child->pipeline.enqueued || child->shader.reserved_event || child->pipeline.reserved_event || child->shader.free_event || child->pipeline.free_event) {
				out_res = result(ERR_UNAVAILABLE);
				return true;
			}
			error = slot->uses[0].attach(child->shader, request, request.serial);
			if (error != OK) {
				out_res = result(error);
				return true;
			}
			error = slot->uses[1].attach(child->pipeline, request, request.serial);
			if (error != OK) {
				// The first edge was either preexisting or this no-effect prefix.
				if (!slot->imported) {
					const Error rollback = slot->uses[0].detach(request, request.serial);
					if (rollback != OK) {
						out_res = result(rollback);
						return true;
					}
				}
				out_res = result(error);
				return true;
			}
			slot->primary = RID::from_uint64(stored.pipeline_rid);
			slot->secondary = RID::from_uint64(stored.shader_rid);
			slot->backing_serial = stored.pipeline_serial;
			slot->use_count = 2;
			slot->imported = true;
			if (p_batch_cache) {
				p_batch_cache->record_unit_serial(
						child->serial, bridge_slot,
						child->origin.library_generation, child->origin.record_slot, child->origin.physical_unit, child->origin.preparation_generation,
						stored.shader_rid, stored.pipeline_rid, stored.shader_serial, stored.pipeline_serial,
						stored.effective_flags, stored.phase, stored.event_seq,
						&child->shader, &child->pipeline);
				if (!slot->retiring && stored.shader_rid != 0ull && stored.shader_serial != 0ull) {
					p_batch_cache->record_retained_unit(p_slot, stored.shader_rid, stored.shader_serial, &child->shader);
				}
			}
			out_res = result(OK);
			return true;
		}
	};
	GDExtensionDeviceSessionResultV1 out_res = {};
	const uint32_t cached_slot = request.attachment->cached_bridge_slot;
	if (cached_slot < RECORD_CAPACITY && try_import_unit_from_bridge(qualification_bridges[cached_slot], cached_slot, out_res)) {
		return out_res;
	}
	for (uint32_t bi = 0; bi < RECORD_CAPACITY; ++bi) {
		if (bi == cached_slot) {
			continue;
		}
		if (try_import_unit_from_bridge(qualification_bridges[bi], bi, out_res)) {
			return out_res;
		}
	}
	return result(ERR_DOES_NOT_EXIST);
}

GDExtensionDeviceSessionResultV1 Registry::production_import_unit(GDExtensionProductionRequestRefV1 p_ref, uint32_t p_slot, const GDExtensionNativeUnitBackingV1 *p_backing) {
	if (!aligned(p_backing) || !abi(p_backing->abi)) {
		return result(ERR_INVALID_PARAMETER);
	}
	Lock lock(*this);
	ProductionRequest *request = nullptr;
	RenderingDevice *rd = nullptr;
	Error error = production_request_locked(p_ref, true, request, rd);
	if (error != OK) {
		return result(error);
	}
	if (!rd->_thread_safe_.try_lock()) {
		return result(ERR_BUSY);
	}
	RdUnlock unlock{ rd->_thread_safe_ };
	return production_import_unit_locked(*request, *rd, p_slot, *p_backing);
}

Error Registry::production_unpin_resources_locked(ProductionRequest &p_request) {
	if (p_request.output_consumer_count > 0) {
		for (uint32_t i = 0, end = p_request.uses_touched_end(); i < end; ++i) {
			if (p_request.uses[i].output_consumer) {
				return ERR_BUSY;
			}
		}
	}
	if (p_request.effects_pending) {
		return ERR_BUSY;
	}
	if (p_request.use_count > p_request.capacity.resource_uses || p_request.binding_used > p_request.capacity.resource_uses - p_request.use_count || (p_request.binding_used && !p_request.uses)) {
		return ERR_INVALID_DATA;
	}
	const uint32_t binding_end = p_request.use_count + p_request.binding_used;
	for (uint32_t i = p_request.use_count; i < binding_end; ++i) {
#if defined(__GNUC__) || defined(__clang__)
		if (i + 8u < binding_end) {
			__builtin_prefetch(&p_request.uses[i + 8u], 0, 1);
		}
#endif
		if (unlikely(p_request.uses[i].request != &p_request || p_request.uses[i].dependency.physical)) {
			return ERR_INVALID_DATA;
		}
	}
	const uint32_t res_count = p_request.resource_count;
	ProductionResourceSlot *const slots = p_request.resources;
	const uint64_t req_serial = p_request.serial;
	// Validate the whole reverse relation before dropping any retained child.
	for (uint32_t i = 0; i < res_count; i++) {
#if defined(__GNUC__) || defined(__clang__)
		if (i + 4u < res_count) {
			__builtin_prefetch(&slots[i + 4u], 0, 1);
			__builtin_prefetch(reinterpret_cast<const uint8_t *>(&slots[i + 4u]) + 128, 0, 1);
			__builtin_prefetch(reinterpret_cast<const uint8_t *>(&slots[i + 4u]) + 256, 0, 1);
		}
		if (i + 2u < res_count && slots[i + 2u].use_count > 0u && slots[i + 2u].uses[0].physical) {
			__builtin_prefetch(slots[i + 2u].uses[0].physical, 0, 1);
		}
#endif
		auto &slot = slots[i];
		const uint32_t uc = slot.use_count;
		if (unlikely(uc > 2u)) {
			return ERR_INVALID_DATA;
		}
		if (unlikely(!slot.output_predecessor_view.is_empty())) {
			return ERR_BUSY;
		} // Original RT release must return it first.
		if (unlikely(slot.scene_depth_lease_count != 0u)) {
			return ERR_BUSY;
		}
		if (unlikely(slot.output_alias_prepared && slot.output_witness.cell.is_valid() && slot.output_witness.cell->state != NativeDisposalWitness::State::RETURNED)) {
			return ERR_BUSY;
		}
		for (uint32_t j = 0; j < uc; j++) {
			const auto &use = slot.uses[j];
			if (unlikely(use.request != &p_request || use.request_serial != req_serial || !use.same_physical() || !use.linked())) {
				return ERR_INVALID_DATA;
			}
		}
	}
	const bool clear_predecessor = p_request.ever_had_output_predecessor;
	bool any_unpinned = false;
	for (uint32_t i = 0; i < res_count; i++) {
#if defined(__GNUC__) || defined(__clang__)
		if (i + 4u < res_count) {
			__builtin_prefetch(&slots[i + 4u], 1, 1);
			__builtin_prefetch(reinterpret_cast<const uint8_t *>(&slots[i + 4u]) + 128, 1, 1);
			__builtin_prefetch(reinterpret_cast<const uint8_t *>(&slots[i + 4u]) + 256, 1, 1);
		}
		if (i + 2u < res_count && slots[i + 2u].use_count > 0u && slots[i + 2u].uses[0].physical) {
			__builtin_prefetch(slots[i + 2u].uses[0].physical, 1, 1);
			if (slots[i + 2u].uses[0].next) {
				__builtin_prefetch(slots[i + 2u].uses[0].next, 1, 1);
			}
			if (slots[i + 2u].uses[0].previous) {
				__builtin_prefetch(slots[i + 2u].uses[0].previous, 1, 1);
			}
		}
#endif
		auto &slot = slots[i];
		// Prior guard aliases borrow the anchor's existing ViewLease. Sets have
		// returned above and RT has returned that lease before this observation.
		if (unlikely(slot.output_guard_history)) {
			slot.output_witness = {};
			slot.primary = {};
			slot.backing_serial = 0;
			slot.output_guard_readonly = false;
			slot.output_guard_history = false;
			slot.output_guard_anchor = UINT32_MAX;
		}
		if (unlikely(clear_predecessor)) {
			slot.output_predecessor_witness = {};
			slot.output_predecessor_token = {};
			slot.output_predecessor_ref = {};
			slot.output_predecessor_input = {};
			slot.output_predecessor_use = UINT32_MAX;
			slot.output_predecessor_action = UINT64_MAX;
		}
		while (slot.use_count) {
			Error error = slot.uses[slot.use_count - 1].detach(p_request, req_serial);
			if (unlikely(error != OK)) {
				if (any_unpinned) {
					bump_resource_permission_epoch(false);
				}
				return error;
			}
			slot.use_count--;
			any_unpinned = true;
		}
		if (unlikely(slot.output_alias_prepared)) {
			// All original root pins have returned above. Release this observer
			// only after its sole disposal owner observed actual driver return.
			slot.output_witness = NativeDisposalWitness();
		}
		slot.imported = false;
		any_unpinned = true;
		slot.cached_persistent_set = false;
		if (unlikely(slot.scene_depth_set1)) {
			slot.scene_depth_set1 = false;
			for (uint32_t d = 0; d < MAX_SCENE_DEPTH_SET1_PAIRS; ++d) {
				slot.scene_depth_normal_textures[d] = RID();
			}
		}
		slot.curve_lut_set1 = false;
		slot.curve_lut_count = 0;
		slot.record_ring_set1 = false;
		slot.record_ring_count = 0;
		slot.first_binding = UINT32_MAX;
		slot.binding_count = 0;
		slot.imported_unit_slot = UINT32_MAX;
		slot.shader_set = UINT32_MAX;
	}
	if (any_unpinned) {
		bump_resource_permission_epoch(false);
	}
	for (uint32_t i = p_request.use_count; i < binding_end; ++i) {
#if defined(__GNUC__) || defined(__clang__)
		if (i + 8u < binding_end) {
			__builtin_prefetch(&p_request.uses[i + 8u], 1, 1);
		}
#endif
		p_request.uses[i].binding = {};
	}
	p_request.binding_used = 0;
	return OK;
}
} // namespace GDExtensionDeviceExit
