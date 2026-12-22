/**************************************************************************/
/*  gdextension_production_action.cpp                                     */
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
#include "core/os/thread.h"
#include "servers/rendering/renderer_rd/storage_rd/particles_collision_scene_rd.h"
#include "servers/rendering/rendering_device.h"

namespace GDExtensionDeviceExit {
Error Registry::production_incoming_readbacks_validate_locked(const ProductionRequest &request, RenderingDevice &rd, uint64_t next_action) const {
	if (!production_has_incoming_readbacks_locked(request)) {
		return OK;
	}
	if (!request.attachment || request.attachment->held_device != &rd || request.contract_version != 2) {
		return ERR_INVALID_DATA;
	}
	auto in_range = [](uint64_t offset, uint64_t size, uint64_t total) {
		return offset <= total && size <= total - offset;
	};
	// Both ranges have already been checked against the actual buffer extent.
	auto overlaps = [](uint64_t a, uint64_t a_size, uint64_t b, uint64_t b_size) {
		return a_size && b_size && (a <= b ? b - a < a_size : a - b < b_size);
	};
	auto resolve = [&](uint32_t index, const RenderingDevice::Buffer *&buffer) -> Error {
		if (index >= request.resource_count) {
			return ERR_INVALID_DATA;
		}
		const auto &resource = request.resources[index];
		if (resource.output_alias_prepared || resource.output_set_deferred) {
			return ERR_UNAVAILABLE;
		}
		if (resource.request != &request || resource.request_serial != request.serial || !resource.imported ||
				resource.creating || resource.retiring || resource.returned || resource.declaration.resource_kind != GDEXTENSION_PRODUCTION_STORAGE_V1 ||
				!resource.primary.is_valid() || !resource.backing_serial || resource.use_count != 1) {
			return ERR_INVALID_DATA;
		}
		const auto &use = resource.uses[0];
		if (use.request != &request || use.request_serial != request.serial || !use.linked() || !use.same_physical() ||
				use.physical->use_closed.load() || use.physical->enqueued || use.physical->reserved_event || use.physical->free_event) {
			return ERR_INVALID_DATA;
		}
		buffer = rd.storage_buffer_owner.get_or_null(resource.primary);
		if (!buffer || !buffer->driver_id || buffer->backing_serial != resource.backing_serial || buffer->size != resource.declaration.physical_bytes ||
				buffer->qualification_return != use.physical || use.physical->rid != resource.primary.get_id() || use.physical->serial != resource.backing_serial ||
				(resource.declaration.required_usage & ~uint64_t(buffer->usage))) {
			return ERR_INVALID_DATA;
		}
		return OK;
	};
	for (uint32_t i = 0; i < request.readback_count; ++i) {
		const auto &cell = request.readbacks[i];
		const auto &readback = cell.declaration;
		if (readback.source_kind != GDEXTENSION_PRODUCTION_READBACK_RETAINED_INCOMING_V1 || readback.copy_action_ordinal < next_action) {
			continue;
		}
		if (cell.request != &request || readback.reserved || readback.producer_action_ordinal || !readback.incoming.original_generation || !readback.incoming.backing_serial ||
				readback.resource_slot >= request.resource_count || readback.copy_action_ordinal >= request.action_count || !readback.byte_size) {
			return ERR_INVALID_DATA;
		}
		const auto &source = request.resources[readback.resource_slot];
		const auto &copy = request.actions[readback.copy_action_ordinal];
		if (source.declaration.ownership != GDEXTENSION_PRODUCTION_RETAINED_PREPARED_V1 || source.declaration.original_generation != readback.incoming.original_generation ||
				source.backing_serial != readback.incoming.backing_serial || copy.request != &request || !copy.prepared ||
				copy.declaration.action_ordinal != readback.copy_action_ordinal || copy.declaration.action_kind != GDEXTENSION_PRODUCTION_READBACK_V1 ||
				copy.readback_slot != i || copy.declaration.readback_slot != i ||
				!production_use_matches_locked(request, copy, readback.resource_slot, readback.byte_offset, readback.byte_size, GDEXTENSION_PRODUCTION_READ_V1)) {
			return ERR_INVALID_DATA;
		}
		const RenderingDevice::Buffer *source_buffer = nullptr;
		Error error = resolve(readback.resource_slot, source_buffer);
		if (error != OK) {
			return error;
		}
		if (!in_range(readback.byte_offset, readback.byte_size, source_buffer->size)) {
			return ERR_INVALID_DATA;
		}
		auto check_write = [&](uint32_t slot, uint64_t offset, uint64_t size) -> Error {
			const RenderingDevice::Buffer *target = nullptr;
			const Error resolved = resolve(slot, target);
			if (resolved != OK) {
				return resolved;
			}
			if (!in_range(offset, size, target->size)) {
				return ERR_INVALID_DATA;
			}
			// Import slots are not physical identities. Check both the original
			// object and actual driver backing so another slot cannot hide a write.
			const bool same = target == source_buffer || target->driver_id == source_buffer->driver_id || target->qualification_return == source_buffer->qualification_return;
			return same && overlaps(offset, size, readback.byte_offset, readback.byte_size) ? ERR_INVALID_DATA : OK;
		};
		for (uint64_t ordinal = 0; ordinal < readback.copy_action_ordinal; ++ordinal) {
			const auto &action = request.actions[ordinal];
			if (action.request != &request || !action.prepared || action.declaration.action_ordinal != ordinal) {
				return ERR_INVALID_DATA;
			}
			switch (action.declaration.action_kind) {
				case GDEXTENSION_PRODUCTION_UPLOAD_V1:
					error = check_write(action.upload.destination_slot, action.upload.destination_offset, action.upload.bytes);
					break;
				case GDEXTENSION_PRODUCTION_COPY_V1:
					error = check_write(action.copy.destination_slot, action.copy.destination_offset, action.copy.bytes);
					break;
				case GDEXTENSION_PRODUCTION_DISPATCH_V1: {
					const auto &dispatch = action.dispatch;
					error = production_dispatch_closure_locked(request, rd, action, dispatch);
					if (error != OK) {
						return error;
					}
					const auto *shader = rd.shader_owner.get_or_null(request.resources[dispatch.unit_slot].secondary);
					for (uint32_t set_index = 0; set_index < dispatch.set_count; ++set_index) {
						const auto &set = request.resources[dispatch.first_set_slot + set_index];
						const uint32_t b_start = (set.scene_depth_set1 ? set.scene_depth_lease_count : 0u) +
								(set.curve_lut_set1 ? set.curve_lut_count : 0u) +
								(set.record_ring_set1 ? 2u * set.record_ring_count : 0u);
						for (uint32_t b = b_start; b < set.binding_count; ++b) {
							const auto &binding = request.uses[set.first_binding + b].binding;
							for (const auto &uniform : shader->uniform_sets[set_index]) {
								if (uniform.binding != binding.binding || uniform.type != RenderingDevice::UNIFORM_TYPE_STORAGE_BUFFER || !uniform.writable) {
									continue;
								}
								if (set.output_set_deferred || binding.offset || binding.resource_slot >= request.resource_count || binding.bytes != request.resources[binding.resource_slot].declaration.physical_bytes) {
									return ERR_UNAVAILABLE;
								}
								// The declared READ use can still bind writable shader
								// storage. Protect its whole physical binding window.
								error = check_write(binding.resource_slot, binding.offset, binding.bytes);
								if (error != OK) {
									return error;
								}
							}
						}
					}
				} break;
				case GDEXTENSION_PRODUCTION_READBACK_V1:
				case GDEXTENSION_PRODUCTION_MATERIAL_QUALIFICATION_V1:
					error = OK;
					break;
				case GDEXTENSION_PRODUCTION_NATIVE_OUTPUT_V1:
				default:
					// The independent output factory does not enter this append
					// tail. Refuse the entire prefix before schedule can freeze it.
					return ERR_UNAVAILABLE;
			}
			if (error != OK) {
				return error;
			}
		}
	}
	return OK;
}

Error Registry::production_dispatch_closure_locked(const ProductionRequest &request, RenderingDevice &rd, const ProductionActionCell &action, const GDExtensionProductionDispatchV2 &dispatch, bool *r_static_ok, ProductionBatchPrepCache *p_batch_cache) const {
	static_assert(ProductionBatchPrepCache::MAX_SETS == RenderingDevice::MAX_UNIFORM_SETS, "ProductionBatchPrepCache::MAX_SETS must match RenderingDevice::MAX_UNIFORM_SETS");
	if (dispatch.unit_slot >= request.resource_count || dispatch.first_set_slot > request.resource_count || dispatch.set_count > request.resource_count - dispatch.first_set_slot || dispatch.set_count > RenderingDevice::MAX_UNIFORM_SETS) {
		return ERR_INVALID_DATA;
	}
	ProductionBatchPrepCache::PipeSummary *pipe_cache = nullptr;
	RID pipeline_shader_rid;
	const uint32_t *pipeline_set_formats = nullptr;
	const RenderingDevice::Shader *shader = nullptr;
	bool static_ok = false;
	if (likely(p_batch_cache != nullptr)) {
		bool cached_unit_retiring = false;
		pipe_cache = p_batch_cache->find_unit_pipe(dispatch.unit_slot, cached_unit_retiring);
		if (likely(pipe_cache != nullptr)) {
			if (unlikely(pipe_cache->push_constant_size != dispatch.push_bytes || pipe_cache->set_count != dispatch.set_count)) {
				return ERR_INVALID_DATA;
			}
			pipeline_shader_rid = RID::from_uint64(pipe_cache->shader_rid);
			pipeline_set_formats = pipe_cache->set_formats;
			shader = static_cast<const RenderingDevice::Shader *>(pipe_cache->shader_ptr);
			static_ok = !cached_unit_retiring;
		}
	}
	if (!pipe_cache) {
		const auto &unit = request.resources[dispatch.unit_slot];
		if (p_batch_cache && unit.imported && !unit.primary.is_null() && !unit.secondary.is_null()) {
			pipe_cache = p_batch_cache->find_pipe(unit.primary.get_id(), unit.secondary.get_id());
		}
		if (pipe_cache) {
			if (unlikely(pipe_cache->push_constant_size != dispatch.push_bytes || pipe_cache->set_count != dispatch.set_count)) {
				return ERR_INVALID_DATA;
			}
			pipeline_shader_rid = RID::from_uint64(pipe_cache->shader_rid);
			pipeline_set_formats = pipe_cache->set_formats;
			shader = static_cast<const RenderingDevice::Shader *>(pipe_cache->shader_ptr);
			static_ok = !unit.retiring;
			if (dispatch.set_count <= ProductionBatchPrepCache::MAX_SETS) {
				p_batch_cache->record_unit_pipe(dispatch.unit_slot, pipe_cache, unit.retiring);
			}
		} else {
			const auto *pipeline = rd.compute_pipeline_owner.get_or_null(unit.primary);
			shader = rd.shader_owner.get_or_null(unit.secondary);
			if (!unit.imported || !pipeline || !shader || !pipeline->driver_id || !pipeline->shader_driver_id || pipeline->shader != unit.secondary || pipeline->push_constant_size != dispatch.push_bytes || pipeline->set_formats.size() != dispatch.set_count || shader->uniform_sets.size() != dispatch.set_count) {
				return ERR_INVALID_DATA;
			}
			pipeline_shader_rid = pipeline->shader;
			pipeline_set_formats = pipeline->set_formats.ptr();
			static_ok = !unit.retiring;
			if (p_batch_cache && dispatch.set_count <= ProductionBatchPrepCache::MAX_SETS) {
				auto &pc = p_batch_cache->slot_pipe(unit.primary.get_id(), unit.secondary.get_id());
				pc.epoch = p_batch_cache->pipe_cache_epoch;
				pc.pipe_rid = unit.primary.get_id();
				pc.shader_rid = pipeline->shader.get_id();
				pc.push_constant_size = pipeline->push_constant_size;
				pc.set_count = dispatch.set_count;
				pc.shader_ptr = shader;
				pc.set_masks_built_bits = 0u;
				for (uint32_t si = 0; si < dispatch.set_count; ++si) {
					pc.set_formats[si] = pipeline->set_formats[si];
					pc.set_uniform_counts[si] = uint32_t(shader->uniform_sets[si].size());
				}
				pipe_cache = &pc;
				pipeline_set_formats = pc.set_formats;
				p_batch_cache->record_unit_pipe(dispatch.unit_slot, pipe_cache, unit.retiring);
			}
		}
	}
	const auto &declaration = action.declaration;
	if (declaration.first_use > request.use_count || declaration.use_count > request.use_count - declaration.first_use) {
		return ERR_INVALID_DATA;
	}
	auto has_qual_dep = [](const LocalVector<QualificationPhysicalReturn *> &p_deps, const QualificationPhysicalReturn *p_phys, uint32_t p_hint, uint32_t *p_cursor = nullptr) -> bool {
		const uint32_t n = p_deps.size();
		const QualificationPhysicalReturn *const *ptr = p_deps.ptr();
		if (p_cursor && *p_cursor < n && ptr[*p_cursor] == p_phys) {
			++(*p_cursor);
			return true;
		}
		if (p_hint < n && ptr[p_hint] == p_phys) {
			if (p_cursor) {
				*p_cursor = p_hint + 1u;
			}
			return true;
		}
		if (p_cursor) {
			const uint32_t cur = *p_cursor;
			if (cur > 0u && cur - 1u < n && ptr[cur - 1u] == p_phys) {
				return true;
			}
			for (uint32_t k = cur; k < n; ++k) {
				if (ptr[k] == p_phys) {
					*p_cursor = k + 1u;
					return true;
				}
			}
			for (uint32_t k = 0; k < MIN(cur, n); ++k) {
				if (ptr[k] == p_phys) {
					return true;
				}
			}
			return false;
		}
		for (uint32_t k = 0; k < n; ++k) {
			if (ptr[k] == p_phys) {
				return true;
			}
		}
		return false;
	};
	auto build_set_masks = [](const Vector<RenderingDevice::ShaderUniform> &p_uniforms, uint64_t &r_writable_mask, uint64_t &r_storage_mask, uint64_t &r_storage_writable_mask) {
		r_writable_mask = 0;
		r_storage_mask = 0;
		r_storage_writable_mask = 0;
		for (const auto &uniform : p_uniforms) {
			if (uint32_t(uniform.binding) < 64u) {
				const uint64_t bit = uint64_t(1) << uint32_t(uniform.binding);
				if (uniform.writable) {
					r_writable_mask |= bit;
				}
				if (uniform.type == RenderingDevice::UNIFORM_TYPE_STORAGE_BUFFER) {
					r_storage_mask |= bit;
					if (uniform.writable) {
						r_storage_writable_mask |= bit;
					}
				}
			}
		}
	};
	auto lookup_set_uniform = [](const Vector<RenderingDevice::ShaderUniform> &p_uniforms, uint64_t p_writable_mask, uint64_t p_storage_mask, uint64_t p_storage_writable_mask, uint32_t p_binding, bool &r_any_writable, bool &r_has_storage, bool &r_storage_writable) {
		if (p_binding < 64u) {
			const uint64_t bit = uint64_t(1) << p_binding;
			r_any_writable = (p_writable_mask & bit) != 0;
			r_has_storage = (p_storage_mask & bit) != 0;
			r_storage_writable = (p_storage_writable_mask & bit) != 0;
			return;
		}
		r_any_writable = false;
		r_has_storage = false;
		r_storage_writable = false;
		for (const auto &uniform : p_uniforms) {
			if (uint32_t(uniform.binding) == p_binding) {
				r_any_writable |= uniform.writable;
				if (uniform.type == RenderingDevice::UNIFORM_TYPE_STORAGE_BUFFER) {
					r_has_storage = true;
					r_storage_writable |= uniform.writable;
				}
			}
		}
	};
	struct StorageUseInfo {
		uint64_t byte_offset;
		uint64_t byte_size;
		uint32_t access;
		uint8_t covered;
	};
	StorageUseInfo storage_use_info_stack[64];
	uint32_t storage_use_next_stack[64];
	LocalVector<StorageUseInfo> storage_use_info_heap;
	LocalVector<uint32_t> storage_use_next_heap;
	StorageUseInfo *storage_use_info = storage_use_info_stack;
	uint32_t *storage_use_next = storage_use_next_stack;
	if (unlikely(declaration.use_count > 64u)) {
		storage_use_info_heap.resize_uninitialized(declaration.use_count);
		storage_use_next_heap.resize_uninitialized(declaration.use_count);
		storage_use_info = storage_use_info_heap.ptr();
		storage_use_next = storage_use_next_heap.ptr();
	}
	struct UseSlotEntry {
		uint32_t epoch = 0u;
		uint32_t head = UINT32_MAX;
	};
	static thread_local LocalVector<UseSlotEntry> tls_use_slots;
	static thread_local uint32_t tls_use_epoch = 0u;
	if (unlikely(tls_use_slots.size() < request.resource_count)) {
		const uint32_t prev_sz = tls_use_slots.size();
		tls_use_slots.resize(request.resource_count);
		for (uint32_t k = prev_sz; k < request.resource_count; ++k) {
			tls_use_slots[k] = { 0u, UINT32_MAX };
		}
	}
	if (++tls_use_epoch == 0u) {
		for (uint32_t k = 0; k < tls_use_slots.size(); ++k) {
			tls_use_slots[k].epoch = 0u;
		}
		tls_use_epoch = 1u;
	}
	const uint32_t cur_use_epoch = tls_use_epoch;
	UseSlotEntry *use_slots_ptr = tls_use_slots.ptr();
	const bool fast_batch_slots = p_batch_cache != nullptr && !p_batch_cache->slots_survived_unlock;
	const ProductionBatchPrepCache::SlotSummary *batch_slot_ptr = fast_batch_slots ? p_batch_cache->slots.ptr() : nullptr;
	const uint8_t *batch_storage_bits_ptr = fast_batch_slots ? p_batch_cache->slot_storage_bits.ptr() : nullptr;
	const uint32_t batch_slot_count = fast_batch_slots ? p_batch_cache->slots.size() : 0u;
	const uint32_t batch_slot_epoch = fast_batch_slots ? p_batch_cache->slot_epoch : 0u;
	uint32_t storage_use_count = 0;
	const ProductionUseCell *action_uses = request.uses + declaration.first_use;
	for (uint32_t u = 0; u < declaration.use_count; ++u) {
#if defined(__GNUC__) || defined(__clang__)
		if (u + 4u < declaration.use_count) {
			__builtin_prefetch(&action_uses[u + 4u].declaration, 0, 1);
		}
#endif
		const auto &use = action_uses[u].declaration;
		if (unlikely(use.resource_slot >= request.resource_count)) {
			return ERR_INVALID_DATA;
		}
		bool is_storage = false;
		if (likely(fast_batch_slots && use.resource_slot < batch_slot_count)) {
			if (likely(batch_storage_bits_ptr[use.resource_slot] != 0u)) {
				is_storage = true;
			} else {
				const auto &s = batch_slot_ptr[use.resource_slot];
				is_storage = (s.epoch == batch_slot_epoch)
						? false
						: (request.resources[use.resource_slot].declaration.resource_kind == GDEXTENSION_PRODUCTION_STORAGE_V1);
			}
		} else {
			is_storage = (p_batch_cache && p_batch_cache->get_retained_storage(use.resource_slot) != nullptr) ||
					request.resources[use.resource_slot].declaration.resource_kind == GDEXTENSION_PRODUCTION_STORAGE_V1;
		}
		if (!is_storage) {
			continue;
		}
		const uint32_t idx = storage_use_count++;
		storage_use_info[idx] = { use.byte_offset, use.byte_size, use.access, 0u };
		auto &use_slot = use_slots_ptr[use.resource_slot];
		if (use_slot.epoch != cur_use_epoch) {
			use_slot.epoch = cur_use_epoch;
			storage_use_next[idx] = UINT32_MAX;
		} else {
			storage_use_next[idx] = use_slot.head;
		}
		use_slot.head = idx;
	}
	uint32_t uncovered_uses = storage_use_count;
	auto match_binding_uses = [&](const GDExtensionProductionSetBindingV1 &p_binding, bool p_storage_writable) -> bool {
		// Binding spans are physical windows; sealed uses are logical accesses.
		// A writable alias's use must not be imposed on a readonly alias.
		const uint32_t target_slot = p_binding.resource_slot;
		const auto &use_slot = use_slots_ptr[target_slot];
		if (use_slot.epoch != cur_use_epoch) {
			return false;
		}
		bool covered = false;
		const uint64_t bind_off = p_binding.offset;
		const uint64_t bind_bytes = p_binding.bytes;
		for (uint32_t u = use_slot.head; u != UINT32_MAX; u = storage_use_next[u]) {
			auto &info = storage_use_info[u];
			if (covered && info.covered) {
				continue;
			}
			if (info.byte_size && info.byte_offset >= bind_off &&
					info.byte_offset - bind_off <= bind_bytes &&
					info.byte_size <= bind_bytes - (info.byte_offset - bind_off) &&
					(p_storage_writable || info.access == GDEXTENSION_PRODUCTION_READ_V1)) {
				covered = true;
				if (!info.covered) {
					info.covered = 1u;
					if (--uncovered_uses == 0u) {
						return true;
					}
				}
			}
		}
		return covered;
	};
	for (uint32_t i = 0; i < dispatch.set_count; ++i) {
		const uint32_t set_slot_idx = dispatch.first_set_slot + i;
		const ProductionBatchPrepCache::VerifiedSetSummary *fast_vs =
				p_batch_cache ? p_batch_cache->get_verified_persistent_set_fast(set_slot_idx) : nullptr;
		if (likely(fast_vs != nullptr)) {
			const uint32_t expected_uniform_count = pipe_cache ? pipe_cache->set_uniform_counts[i] : uint32_t(shader->uniform_sets[i].size());
			if (unlikely(fast_vs->cached_shader_rid != pipeline_shader_rid.get_id() ||
						fast_vs->cached_set_format != pipeline_set_formats[i] ||
						fast_vs->imported_unit_slot != dispatch.unit_slot ||
						fast_vs->shader_set != i ||
						fast_vs->batch_binding_count != expected_uniform_count ||
						fast_vs->first_binding > request.capacity.resource_uses ||
						fast_vs->batch_binding_count > request.capacity.resource_uses - fast_vs->first_binding ||
						fast_vs->batch_bindings == nullptr)) {
				return ERR_INVALID_DATA;
			}
			uint64_t set_writable_mask = 0;
			uint64_t set_storage_mask = 0;
			uint64_t set_storage_writable_mask = 0;
			if (expected_uniform_count > 0u) {
				if (likely(pipe_cache && (pipe_cache->set_masks_built_bits & (1u << i)) != 0u)) {
					set_writable_mask = pipe_cache->writable_masks[i];
					set_storage_mask = pipe_cache->storage_masks[i];
					set_storage_writable_mask = pipe_cache->storage_writable_masks[i];
				} else {
					build_set_masks(shader->uniform_sets[i], set_writable_mask, set_storage_mask, set_storage_writable_mask);
					if (pipe_cache) {
						pipe_cache->writable_masks[i] = set_writable_mask;
						pipe_cache->storage_masks[i] = set_storage_mask;
						pipe_cache->storage_writable_masks[i] = set_storage_writable_mask;
						pipe_cache->set_masks_built_bits |= uint16_t(1u << i);
					}
				}
			}
			const GDExtensionProductionSetBindingV1 *compact_bindings = fast_vs->batch_bindings;
			for (uint32_t b = 0; b < expected_uniform_count; ++b) {
				const auto &binding = compact_bindings[b];
				bool any_writable = false;
				bool has_storage_uniform = false;
				bool storage_writable = false;
				lookup_set_uniform(shader->uniform_sets[i], set_writable_mask, set_storage_mask, set_storage_writable_mask, binding.binding, any_writable, has_storage_uniform, storage_writable);
				if (unlikely(!has_storage_uniform || !match_binding_uses(binding, storage_writable))) {
					return ERR_INVALID_DATA;
				}
			}
			continue;
		}
		const auto &slot = request.resources[set_slot_idx];
		const bool special_set1 = slot.scene_depth_set1 || slot.curve_lut_set1 || slot.record_ring_set1;
		const ProductionBatchPrepCache::VerifiedSetSummary *verified_set_summary =
				(!special_set1 && slot.cached_persistent_set && p_batch_cache != nullptr)
				? p_batch_cache->get_verified_persistent_set(set_slot_idx, slot.primary.get_id(), slot.backing_serial)
				: nullptr;
		const bool fast_verified_set = verified_set_summary != nullptr && verified_set_summary->cached_set_fast_valid && !slot.output_set_deferred;
		const RenderingDevice::UniformSet *set = nullptr;
		if (unlikely(!fast_verified_set)) {
			if (likely(slot.cached_persistent_set && slot.cached_uniform_set != nullptr)) {
				set = static_cast<const RenderingDevice::UniformSet *>(slot.cached_uniform_set);
			} else if (p_batch_cache && !slot.primary.is_null()) {
				const uint64_t set_rid = slot.primary.get_id();
				set = static_cast<const RenderingDevice::UniformSet *>(p_batch_cache->find_set_ptr(set_rid));
				if (!set) {
					set = rd.uniform_set_owner.get_or_null(slot.primary);
					if (set) {
						p_batch_cache->record_set_ptr(set_rid, set);
					}
				}
			} else {
				set = rd.uniform_set_owner.get_or_null(slot.primary);
			}
		}
		if (unlikely(special_set1)) {
			const auto &unit = request.resources[dispatch.unit_slot];
			if (slot.scene_depth_set1 || !slot.imported || slot.creating || slot.retiring || slot.output_set_deferred) {
				static_ok = false;
			}
			const uint32_t sd_entry_count = slot.scene_depth_set1 ? slot.scene_depth_lease_count : 0u;
			const uint32_t lut_count = slot.curve_lut_set1 ? slot.curve_lut_count : 0u;
			const uint32_t ring_count = slot.record_ring_set1 ? slot.record_ring_count : 0u;
			const uint32_t prefix_count = sd_entry_count + lut_count + 2u * ring_count;
			const uint32_t storage_count = slot.binding_count >= prefix_count ? (slot.binding_count - prefix_count) : 0u;
			if (i != 1u || slot.output_set_deferred || !slot.imported || slot.creating || slot.retiring || slot.returned ||
					!set || !set->driver_id || set->shader_id != pipeline_shader_rid || set->shader_set != 1u ||
					set->format != pipeline_set_formats[1] || !set->shared_textures_to_update.is_empty() ||
					!set->pending_clear_textures.is_empty() ||
					(storage_count == 0u && ring_count == 0u && !set->writable_resources.is_empty()) ||
					slot.imported_unit_slot != dispatch.unit_slot || slot.shader_set != 1u ||
					(slot.scene_depth_set1 ? (sd_entry_count < 1u || sd_entry_count > MAX_SCENE_DEPTH_SET1_PAIRS) : (sd_entry_count != 0u)) ||
					(slot.curve_lut_set1 ? (lut_count < 1u || lut_count > MAX_CURVE_LUT_SET1_SLOTS) : (lut_count != 0u)) ||
					(slot.record_ring_set1 ? (ring_count < 1u || ring_count > MAX_RECORD_RING_SET1_SLOTS) : (ring_count != 0u)) ||
					slot.binding_count < prefix_count ||
					slot.first_binding > request.capacity.resource_uses ||
					slot.binding_count > request.capacity.resource_uses - slot.first_binding ||
					slot.use_count != 1u || !slot.uses[0].linked() || !slot.uses[0].same_physical() ||
					set->qualification_return != (slot.cached_persistent_set ? slot.uses[0].physical : &slot.owned_physical) ||
					unit.use_count != 2u || !has_qual_dep(set->qualification_dependencies, unit.uses[0].physical, 0u) ||
					(storage_count == 0u && set->qualification_dependencies.size() != 1u) ||
					set->qualification_dependencies.size() > 1u + storage_count) {
				return ERR_INVALID_DATA;
			}
			uint32_t sd_expanded_bindings = 0u;
			for (uint32_t d = 0; d < sd_entry_count; ++d) {
				const auto &binding = request.uses[slot.first_binding + d].binding;
				const bool want_normal = (binding.resource_slot == SCENE_DEPTH_SNAPSHOT_TRIPLE_RESOURCE_SLOT);
				float slab_m = 0.0f;
				float jump_m = 0.0f;
				if (!production_dto_valid(binding) || binding.set != 1u || binding.binding != sd_expanded_bindings ||
						binding.array_element > 1u || !is_scene_depth_snapshot_resource_slot(binding.resource_slot) ||
						!decode_scene_depth_pair_params(binding.bytes, slab_m, jump_m)) {
					return ERR_INVALID_DATA;
				}
				uint32_t meta_matches = 0;
				uint32_t tex_matches = 0;
				uint32_t normal_matches = 0;
				for (const auto &uniform : shader->uniform_sets[1]) {
					if (uniform.binding == sd_expanded_bindings + 0u) {
						if (uniform.type != RenderingDevice::UNIFORM_TYPE_STORAGE_BUFFER || uniform.writable ||
								(uniform.length > 0 && uint32_t(uniform.length) != sizeof(RendererRD::SceneDepthSnapshotMeta256))) {
							return ERR_INVALID_DATA;
						}
						++meta_matches;
					} else if (uniform.binding == sd_expanded_bindings + 1u) {
						if (uniform.type != RenderingDevice::UNIFORM_TYPE_TEXTURE || uniform.writable || uniform.length != 1) {
							return ERR_INVALID_DATA;
						}
						++tex_matches;
					} else if (want_normal && uniform.binding == sd_expanded_bindings + 2u) {
						if (uniform.type != RenderingDevice::UNIFORM_TYPE_TEXTURE || uniform.writable || uniform.length != 1) {
							return ERR_INVALID_DATA;
						}
						++normal_matches;
					}
				}
				if (meta_matches != 1u || tex_matches != 1u || (want_normal && normal_matches != 1u)) {
					return ERR_INVALID_DATA;
				}
				if (slot.scene_depth_leases[d].is_null()) {
					return ERR_INVALID_DATA;
				}
				const auto *lease = static_cast<const RendererRD::ParticlesCollisionSceneRD::DepthReadLease *>(slot.scene_depth_leases[d].ptr());
				if (lease->is_returned()) {
					return ERR_UNAVAILABLE;
				}
				const Ref<RendererRD::ParticlesCollisionSceneRD::DepthSnapshotGeneration> gen = lease->get_generation();
				if (gen.is_null() || gen->meta_buffer.is_null() || gen->depth_texture.is_null()) {
					return ERR_INVALID_DATA;
				}
				if (set->writable_resources.has(gen->meta_buffer) || set->writable_resources.has(gen->depth_texture)) {
					return ERR_INVALID_DATA;
				}
				const auto *meta_buf = rd.storage_buffer_owner.get_or_null(gen->meta_buffer);
				const auto *depth_tex = rd.texture_owner.get_or_null(gen->depth_texture);
				if (!meta_buf || !meta_buf->driver_id || meta_buf->size != sizeof(RendererRD::SceneDepthSnapshotMeta256) ||
						!depth_tex || !depth_tex->driver_id || depth_tex->format != RenderingDevice::DATA_FORMAT_R32_SFLOAT) {
					return ERR_INVALID_DATA;
				}
				if (want_normal) {
					const RID normal_rid = slot.scene_depth_normal_textures[d];
					if (normal_rid.is_null() || set->writable_resources.has(normal_rid)) {
						return ERR_INVALID_DATA;
					}
					const auto *normal_tex = rd.texture_owner.get_or_null(normal_rid);
					if (!normal_tex || !normal_tex->driver_id || normal_tex->format != RenderingDevice::DATA_FORMAT_R8G8B8A8_UNORM) {
						return ERR_INVALID_DATA;
					}
				}
				sd_expanded_bindings += want_normal ? 3u : 2u;
			}
			if (uint32_t(shader->uniform_sets[1].size()) != sd_expanded_bindings + lut_count + 2u * ring_count + storage_count) {
				return ERR_INVALID_DATA;
			}
			if (lut_count > 0u) {
				const RID lut_zero = rd.production_curve_lut_zero_buffer;
				if (lut_zero.is_null() || set->writable_resources.has(lut_zero)) {
					return ERR_INVALID_DATA;
				}
				const auto *lut_buf = rd.storage_buffer_owner.get_or_null(lut_zero);
				if (!lut_buf || !lut_buf->driver_id || lut_buf->size != CURVE_LUT_READONLY_BYTES) {
					return ERR_INVALID_DATA;
				}
				for (uint32_t l = 0; l < lut_count; ++l) {
					const auto &binding = request.uses[slot.first_binding + sd_entry_count + l].binding;
					if (!production_dto_valid(binding) || binding.set != 1u || binding.binding != sd_expanded_bindings + l ||
							binding.array_element != 0u || binding.resource_slot != CURVE_LUT_READONLY_RESOURCE_SLOT ||
							binding.offset != l || binding.bytes != CURVE_LUT_READONLY_BYTES) {
						return ERR_INVALID_DATA;
					}
					uint32_t lut_matches = 0;
					for (const auto &uniform : shader->uniform_sets[1]) {
						if (uniform.binding == sd_expanded_bindings + l) {
							if (uniform.type != RenderingDevice::UNIFORM_TYPE_STORAGE_BUFFER || uniform.writable ||
									(uniform.length > 0 && uint32_t(uniform.length) != CURVE_LUT_READONLY_BYTES)) {
								return ERR_INVALID_DATA;
							}
							++lut_matches;
						}
					}
					if (lut_matches != 1u) {
						return ERR_INVALID_DATA;
					}
				}
			}
			if (ring_count > 0u) {
				const RID ring_stats = rd.production_record_ring_stats_scratch_buffer;
				const RID ring_payload = rd.production_record_ring_payload_scratch_buffer;
				if (ring_stats.is_null() || ring_payload.is_null()) {
					return ERR_INVALID_DATA;
				}
				const auto *stats_buf = rd.storage_buffer_owner.get_or_null(ring_stats);
				const auto *payload_buf = rd.storage_buffer_owner.get_or_null(ring_payload);
				if (!stats_buf || !stats_buf->driver_id || stats_buf->size != RECORD_RING_STATS_BYTES ||
						!payload_buf || !payload_buf->driver_id || payload_buf->size < RECORD_RING_PAYLOAD_MAX_BYTES) {
					return ERR_INVALID_DATA;
				}
				if (storage_count == 0u) {
					for (RID writable : set->writable_resources) {
						if (writable != ring_stats && writable != ring_payload) {
							return ERR_INVALID_DATA;
						}
					}
				}
				const uint32_t ring_base = sd_entry_count + lut_count;
				for (uint32_t r = 0; r < ring_count; ++r) {
					const uint32_t stats_binding_idx = sd_expanded_bindings + lut_count + 2u * r;
					const uint32_t payload_binding_idx = stats_binding_idx + 1u;
					const auto &stats_binding = request.uses[slot.first_binding + ring_base + 2u * r].binding;
					const auto &payload_binding = request.uses[slot.first_binding + ring_base + 2u * r + 1u].binding;
					if (!production_dto_valid(stats_binding) || stats_binding.set != 1u || stats_binding.binding != stats_binding_idx ||
							stats_binding.array_element != 0u || stats_binding.resource_slot != RECORD_RING_STATS_RESOURCE_SLOT ||
							stats_binding.offset != r || stats_binding.bytes != RECORD_RING_STATS_BYTES ||
							!production_dto_valid(payload_binding) || payload_binding.set != 1u || payload_binding.binding != payload_binding_idx ||
							payload_binding.array_element != 0u || payload_binding.resource_slot != RECORD_RING_PAYLOAD_RESOURCE_SLOT ||
							payload_binding.offset != r || !is_valid_record_ring_payload_bytes(payload_binding.bytes)) {
						return ERR_INVALID_DATA;
					}
					uint32_t stats_matches = 0;
					uint32_t payload_matches = 0;
					for (const auto &uniform : shader->uniform_sets[1]) {
						if (uniform.binding == stats_binding_idx) {
							if (uniform.type != RenderingDevice::UNIFORM_TYPE_STORAGE_BUFFER ||
									uniform.length < 0 ||
									(uniform.length > 0 && uint32_t(uniform.length) != RECORD_RING_STATS_BYTES)) {
								return ERR_INVALID_DATA;
							}
							++stats_matches;
						} else if (uniform.binding == payload_binding_idx) {
							if (uniform.type != RenderingDevice::UNIFORM_TYPE_STORAGE_BUFFER ||
									uniform.length < 0 ||
									(uniform.length > 0 && uint32_t(uniform.length) != uint32_t(payload_binding.bytes))) {
								return ERR_INVALID_DATA;
							}
							++payload_matches;
						}
					}
					if (stats_matches != 1u || payload_matches != 1u) {
						return ERR_INVALID_DATA;
					}
				}
			}
			uint64_t sd_writable_mask = 0;
			uint64_t sd_storage_mask = 0;
			uint64_t sd_storage_writable_mask = 0;
			if (storage_count > 0) {
				if (pipe_cache && (pipe_cache->set_masks_built_bits & (1u << 1)) != 0u) {
					sd_writable_mask = pipe_cache->writable_masks[1];
					sd_storage_mask = pipe_cache->storage_masks[1];
					sd_storage_writable_mask = pipe_cache->storage_writable_masks[1];
				} else {
					build_set_masks(shader->uniform_sets[1], sd_writable_mask, sd_storage_mask, sd_storage_writable_mask);
					if (pipe_cache) {
						pipe_cache->writable_masks[1] = sd_writable_mask;
						pipe_cache->storage_masks[1] = sd_storage_mask;
						pipe_cache->storage_writable_masks[1] = sd_storage_writable_mask;
						pipe_cache->set_masks_built_bits |= uint16_t(1u << 1);
					}
				}
			}
			uint32_t sd_dep_cursor = 1u;
			for (uint32_t s = 0; s < storage_count; ++s) {
				const auto &binding = request.uses[slot.first_binding + prefix_count + s].binding;
				if (is_scene_depth_snapshot_resource_slot(binding.resource_slot) ||
						binding.resource_slot == CURVE_LUT_READONLY_RESOURCE_SLOT ||
						binding.resource_slot == RECORD_RING_STATS_RESOURCE_SLOT ||
						binding.resource_slot == RECORD_RING_PAYLOAD_RESOURCE_SLOT ||
						binding.resource_slot >= request.resource_count || binding.set != 1u ||
						binding.array_element || binding.binding < sd_expanded_bindings + lut_count + 2u * ring_count ||
						(s > 0 && request.uses[slot.first_binding + prefix_count + s - 1].binding.binding >= binding.binding)) {
					return ERR_INVALID_DATA;
				}
				const ProductionBatchPrepCache::SlotSummary *cached_storage = p_batch_cache ? p_batch_cache->get_retained_storage(binding.resource_slot) : nullptr;
				if (cached_storage) {
					if (!has_qual_dep(set->qualification_dependencies, p_batch_cache->get_slot_phys0(binding.resource_slot), s + 1u, &sd_dep_cursor)) {
						return ERR_INVALID_DATA;
					}
					bool any_writable = false;
					bool has_storage_uniform = false;
					bool storage_writable = false;
					lookup_set_uniform(shader->uniform_sets[1], sd_writable_mask, sd_storage_mask, sd_storage_writable_mask, binding.binding, any_writable, has_storage_uniform, storage_writable);
					if (!has_storage_uniform || !match_binding_uses(binding, storage_writable)) {
						return ERR_INVALID_DATA;
					}
					continue;
				}
				const auto &storage = request.resources[binding.resource_slot];
				const bool pred_empty = storage.output_predecessor_view.is_empty();
				if (static_ok && (!storage.imported || storage.retiring || storage.output_alias_prepared || storage.output_guard_readonly || storage.output_guard_history || !pred_empty)) {
					static_ok = false;
				}
				bool physical_dependency = storage.use_count == 1 && storage.uses[0].linked() && storage.uses[0].same_physical() && has_qual_dep(set->qualification_dependencies, storage.uses[0].physical, s + 1u);
				const bool history_guard = storage.output_guard_history && production_output_history_guard_uses_locked(request, storage, action.declaration.action_ordinal) && production_output_guard_matches_locked(request, storage, rd);
				if (storage.output_guard_readonly && !history_guard) {
					return ERR_UNAUTHORIZED;
				}
				bool any_writable = false;
				bool has_storage_uniform = false;
				bool storage_writable = false;
				lookup_set_uniform(shader->uniform_sets[1], sd_writable_mask, sd_storage_mask, sd_storage_writable_mask, binding.binding, any_writable, has_storage_uniform, storage_writable);
				const bool predecessor = (!pred_empty && production_output_predecessor_matches_locked(request, storage, rd)) || history_guard;
				if (predecessor) {
					physical_dependency = false;
					for (const auto &dependency : set->production_output_dependencies) {
						physical_dependency |= dependency.cell == (history_guard ? storage.output_witness.cell : storage.output_predecessor_witness.cell);
					}
					if (any_writable) {
						return ERR_UNAUTHORIZED;
					}
				}
				if (!storage.imported || storage.retiring || storage.output_alias_prepared || storage.declaration.resource_kind != GDEXTENSION_PRODUCTION_STORAGE_V1 || !physical_dependency) {
					return ERR_INVALID_DATA;
				}
				if (!has_storage_uniform) {
					return ERR_INVALID_DATA;
				}
				if (!match_binding_uses(binding, storage_writable)) {
					return ERR_INVALID_DATA;
				}
			}
			continue;
		}
		const bool deferred = !fast_verified_set && !request.frozen && slot.output_set_deferred && !slot.imported && !set && slot.owned_serial && !slot.creating && !slot.retiring;
		const uint32_t expected_uniform_count = pipe_cache ? pipe_cache->set_uniform_counts[i] : uint32_t(shader->uniform_sets[i].size());
		if (likely(fast_verified_set)) {
			if (unlikely(!slot.imported || verified_set_summary->cached_shader_rid != pipeline_shader_rid.get_id() ||
						verified_set_summary->cached_set_format != pipeline_set_formats[i] ||
						slot.imported_unit_slot != dispatch.unit_slot || slot.shader_set != i ||
						slot.binding_count != expected_uniform_count ||
						slot.first_binding > request.capacity.resource_uses ||
						slot.binding_count > request.capacity.resource_uses - slot.first_binding)) {
				return ERR_INVALID_DATA;
			}
		} else if ((!deferred && (!slot.imported || !set || !set->driver_id || set->shader_id != pipeline_shader_rid || set->format != pipeline_set_formats[i] || !set->shared_textures_to_update.is_empty() || !set->pending_clear_textures.is_empty())) || slot.imported_unit_slot != dispatch.unit_slot || slot.shader_set != i || slot.binding_count != expected_uniform_count || slot.first_binding > request.capacity.resource_uses || slot.binding_count > request.capacity.resource_uses - slot.first_binding) {
			return ERR_INVALID_DATA;
		}
		if (static_ok && (!slot.imported || slot.creating || slot.retiring || slot.output_set_deferred)) {
			static_ok = false;
		}
		uint64_t set_writable_mask = 0;
		uint64_t set_storage_mask = 0;
		uint64_t set_storage_writable_mask = 0;
		if (slot.binding_count > 0) {
			if (pipe_cache && (pipe_cache->set_masks_built_bits & (1u << i)) != 0u) {
				set_writable_mask = pipe_cache->writable_masks[i];
				set_storage_mask = pipe_cache->storage_masks[i];
				set_storage_writable_mask = pipe_cache->storage_writable_masks[i];
			} else {
				build_set_masks(shader->uniform_sets[i], set_writable_mask, set_storage_mask, set_storage_writable_mask);
				if (pipe_cache) {
					pipe_cache->writable_masks[i] = set_writable_mask;
					pipe_cache->storage_masks[i] = set_storage_mask;
					pipe_cache->storage_writable_masks[i] = set_storage_writable_mask;
					pipe_cache->set_masks_built_bits |= uint16_t(1u << i);
				}
			}
		}
		const bool batch_verified_persistent_set = !deferred && verified_set_summary != nullptr;
		const GDExtensionProductionSetBindingV1 *compact_bindings =
				(batch_verified_persistent_set && verified_set_summary->batch_bindings != nullptr && verified_set_summary->batch_binding_count == slot.binding_count)
				? verified_set_summary->batch_bindings
				: nullptr;
		uint32_t dep_cursor = 1u;
		if (likely(batch_verified_persistent_set && compact_bindings != nullptr)) {
			// Every binding in compact_bindings was already validated in Stage 3 under this
			// unbroken lock as a live retained storage buffer with matching set/array_element.
			for (uint32_t b = 0; b < slot.binding_count; ++b) {
				const auto &binding = compact_bindings[b];
				bool any_writable = false;
				bool has_storage_uniform = false;
				bool storage_writable = false;
				lookup_set_uniform(shader->uniform_sets[i], set_writable_mask, set_storage_mask, set_storage_writable_mask, binding.binding, any_writable, has_storage_uniform, storage_writable);
				if (unlikely(!has_storage_uniform || !match_binding_uses(binding, storage_writable))) {
					return ERR_INVALID_DATA;
				}
			}
			continue;
		}
		for (uint32_t b = 0; b < slot.binding_count; ++b) {
			const auto &binding = compact_bindings ? compact_bindings[b] : request.uses[slot.first_binding + b].binding;
			if (unlikely(binding.resource_slot >= request.resource_count || binding.set != i || binding.array_element)) {
				return ERR_INVALID_DATA;
			}
			const ProductionBatchPrepCache::SlotSummary *cached_storage = nullptr;
			if (likely(fast_batch_slots && binding.resource_slot < batch_slot_count)) {
				const auto &s = batch_slot_ptr[binding.resource_slot];
				if (likely(s.epoch == batch_slot_epoch && (s.flags & ProductionBatchPrepCache::FLAG_RETAINED_STORAGE) != 0u)) {
					cached_storage = &s;
				}
			} else if (p_batch_cache) {
				cached_storage = p_batch_cache->get_retained_storage(binding.resource_slot);
			}
			if (likely(cached_storage != nullptr)) {
				if (!deferred && !batch_verified_persistent_set && !has_qual_dep(set->qualification_dependencies, p_batch_cache->get_slot_phys0(binding.resource_slot), b + 1u, &dep_cursor)) {
					return ERR_INVALID_DATA;
				}
				bool any_writable = false;
				bool has_storage_uniform = false;
				bool storage_writable = false;
				lookup_set_uniform(shader->uniform_sets[i], set_writable_mask, set_storage_mask, set_storage_writable_mask, binding.binding, any_writable, has_storage_uniform, storage_writable);
				if (unlikely(!has_storage_uniform || !match_binding_uses(binding, storage_writable))) {
					return ERR_INVALID_DATA;
				}
				continue;
			}
			if (unlikely(!deferred && set == nullptr)) {
				set = slot.cached_uniform_set ? static_cast<const RenderingDevice::UniformSet *>(slot.cached_uniform_set) : rd.uniform_set_owner.get_or_null(slot.primary);
				if (!set) {
					return ERR_INVALID_DATA;
				}
			}
			const auto &storage = request.resources[binding.resource_slot];
			const bool pred_empty = storage.output_predecessor_view.is_empty();
			if (static_ok && (!storage.imported || storage.retiring || storage.output_alias_prepared || storage.output_guard_readonly || storage.output_guard_history || !pred_empty)) {
				static_ok = false;
			}
			bool physical_dependency = storage.use_count == 1 && storage.uses[0].linked() && storage.uses[0].same_physical() && (deferred || has_qual_dep(set->qualification_dependencies, storage.uses[0].physical, b + 1u));
			if (storage.output_alias_prepared) {
				physical_dependency = deferred && !storage.imported && storage.output_action_ordinal < action.declaration.action_ordinal && storage.output_action_ordinal < request.action_count && request.actions[storage.output_action_ordinal].prepared;
				if (!deferred && production_output_alias_matches_locked(request, storage, rd)) {
					for (const auto &dependency : set->production_output_dependencies) {
						physical_dependency |= dependency.cell == storage.output_witness.cell;
					}
				}
			}
			const bool history_guard = storage.output_guard_history && production_output_history_guard_uses_locked(request, storage, action.declaration.action_ordinal) && production_output_guard_matches_locked(request, storage, rd);
			if (storage.output_guard_readonly && !history_guard) {
				return ERR_UNAUTHORIZED;
			}
			bool any_writable = false;
			bool has_storage_uniform = false;
			bool storage_writable = false;
			lookup_set_uniform(shader->uniform_sets[i], set_writable_mask, set_storage_mask, set_storage_writable_mask, binding.binding, any_writable, has_storage_uniform, storage_writable);
			const bool predecessor = (!pred_empty && production_output_predecessor_matches_locked(request, storage, rd)) || history_guard;
			if (predecessor) {
				physical_dependency = deferred;
				if (!deferred) {
					for (const auto &dependency : set->production_output_dependencies) {
						physical_dependency |= dependency.cell == (history_guard ? storage.output_witness.cell : storage.output_predecessor_witness.cell);
					}
				}
				if (any_writable) {
					return ERR_UNAUTHORIZED;
				}
			}
			if ((!storage.imported && !(deferred && storage.output_alias_prepared)) || storage.retiring || storage.declaration.resource_kind != GDEXTENSION_PRODUCTION_STORAGE_V1 || !physical_dependency) {
				return ERR_INVALID_DATA;
			}
			if (p_batch_cache && storage.declaration.ownership == GDEXTENSION_PRODUCTION_RETAINED_PREPARED_V1 &&
					storage.imported && !storage.output_alias_prepared && pred_empty &&
					!storage.output_guard_readonly && !storage.output_guard_history &&
					storage.use_count == 1 && storage.uses[0].linked() && storage.uses[0].same_physical() &&
					storage.uses[0].physical && !storage.uses[0].physical->use_closed.load(std::memory_order_acquire) &&
					!storage.primary.is_null() && storage.backing_serial != 0ull) {
				p_batch_cache->record_retained_storage(binding.resource_slot, storage.declaration.physical_bytes, storage.primary.get_id(), storage.backing_serial, storage.uses[0].physical);
			}
			if (!has_storage_uniform) {
				return ERR_INVALID_DATA;
			}
			if (!match_binding_uses(binding, storage_writable)) {
				return ERR_INVALID_DATA;
			}
		}
	}
	// Existence for each binding alone could silently drop an incompatible
	// write or out-of-window use. Every sealed storage use needs a match too.
	// UNIT/SET metadata associations retain the original reservation checks;
	// their actual owners/identities are validated above, not as SSBO spans.
	if (uncovered_uses != 0u) {
		return ERR_INVALID_DATA;
	}
	if (r_static_ok) {
		*r_static_ok = static_ok;
	}
	return OK;
}

Error Registry::production_capture_graph_locked(ProductionRequest &request, RenderingDevice &rd, uint64_t ordinal, const CheckedRecordAppend &append) {
	const auto &handle = append.handle;
	if (!append.operation_bound || append.operation.owner_request_nonce != request.operation.owner_request_nonce || append.operation.library_generation != request.attachment->library_generation || append.operation.record_generation != request.operation.record_generation || append.operation.record_range_begin != request.operation.canonical_begin || append.operation.record_range_end != request.operation.canonical_end) {
		return ERR_INVALID_DATA;
	}
	if ((!request.frozen && !production_native_camera_prefix_locked(request, rd, ordinal)) || !handle.is_valid() || request.graph_count >= request.capacity.graph_memberships || uint32_t(rd.frame) >= rd.frames.size() || !rd.frames[rd.frame].qualification_epoch || !rd.draw_graph.contains_record(handle)) {
		return ERR_INVALID_DATA;
	}
	if (ordinal >= request.action_count || request.actions[ordinal].request != &request || request.actions[ordinal].declaration.action_ordinal != ordinal) {
		return ERR_INVALID_DATA;
	}
	// A validated real action graph is append evidence. Failed preflight or
	// merely creating a resource must not be reclassified as business append.
	production_append_effect_enter_locked(request);
	const auto &declaration = request.actions[ordinal].declaration;
	const uint32_t existing = request.find_graph_by_handle(handle);
	if (existing != UINT32_MAX) {
		const auto &old = request.graphs[existing];
		return old.fact.action_ordinal == ordinal && old.fact.canonical_suboperation == declaration.canonical_suboperation && old.fact.source_recipe_substep == declaration.source_recipe_substep ? OK : ERR_INVALID_DATA;
	}
	const uint32_t g = request.graph_count++;
	if (request.lazy_top_cells) {
		// Top-down native output requests keep graph headroom zero-backed until appended.
		// Preserve any BufferUploadSourceSegment written by _record_source_buffer_upload/readback.
		const BufferUploadSourceSegment saved_captured = request.graphs[g].captured;
		new (&request.graphs[g]) ProductionGraphCell();
		request.graphs[g].captured = saved_captured;
		request.graphs[g].request = &request;
		if (g + 1u > request.graphs_touched_hwm) {
			request.graphs_touched_hwm = g + 1u;
		}
		if (request.attachment && request.attachment->graphs) {
			const uint32_t g_idx = uint32_t(&request.graphs[g] - request.attachment->graphs);
			if (g_idx >= request.attachment->graphs_hwm) {
				request.attachment->graphs_reclaim_top_lwm = MIN(request.attachment->graphs_reclaim_top_lwm, uint64_t(g_idx));
			}
		}
	}
	auto &cell = request.graphs[g];
	cell.handle = handle;
	cell.device_frame = uint32_t(rd.frame);
	cell.device_epoch = rd.frames[rd.frame].qualification_epoch;
	if (!cell.pending) {
		cell.pending = true;
		++request.pending_graph_count;
	}
	cell.action_next_graph = UINT32_MAX;
	cell.first_native = UINT32_MAX;
	cell.last_native = UINT32_MAX;
	cell.fact.action_ordinal = ordinal;
	cell.fact.canonical_suboperation = declaration.canonical_suboperation;
	cell.fact.source_recipe_substep = declaration.source_recipe_substep;
	cell.fact.graph_instance = handle.graph_instance;
	cell.fact.graph_frame = handle.graph_frame;
	cell.fact.graph_kind = handle.kind;
	cell.fact.graph_index = handle.index;
	cell.fact.graph_offset = handle.offset;
	cell.fact.command_slot = UINT32_MAX;
	cell.fact.membership_parent = UINT32_MAX;
	cell.fact.phase = 1;
	auto &action = request.actions[ordinal];
	if (action.first_graph == UINT32_MAX) {
		action.first_graph = g;
	} else {
		request.graphs[action.last_graph].action_next_graph = g;
	}
	action.last_graph = g;
	request.index_graph_handle(g, handle);
	rd.frames_pending_resources_for_processing = uint32_t(rd.frames.size());
	++request.revision;
	return OK;
}

void Registry::production_seal_graphs_locked(RenderingDevice &rd) {
	const LocalVector<uint32_t> *active_att = production_active_attachment_slots(*this);
	if (!active_att) {
		return;
	}
	const uint32_t cur_frame = uint32_t(rd.frame);
	const uint64_t cur_epoch = cur_frame < rd.frames.size() ? rd.frames[cur_frame].qualification_epoch : 0;
	for (uint32_t a_slot : *active_att) {
		ProductionAttachment *attachment = production_attachments[a_slot];
		if (!attachment || attachment->held_device != &rd) {
			continue;
		}
		for (uint32_t r : attachment->active_request_slots) {
			auto &request = attachment->requests[r];
			if (!request.serial || request.pending_seal_graph_begin >= request.graph_count) {
				continue;
			}
			bool all_prefix_done = true;
			uint32_t cached_kind = 0;
			uint32_t cached_index = UINT32_MAX;
			uint32_t cached_slot = UINT32_MAX;
			uint32_t cached_limit = 0;
			uint32_t cached_compute_cursor = 0;
			uint64_t sealed_revisions = 0;
			for (uint32_t g = request.pending_seal_graph_begin; g < request.graph_count; ++g) {
#if defined(__GNUC__) || defined(__clang__)
				if (g + 4u < request.graph_count) {
					__builtin_prefetch(&request.graphs[g + 4u], 1, 1);
				}
#endif
				auto &cell = request.graphs[g];
				if (!cell.pending || cell.fact.phase >= 2) {
					if (all_prefix_done) {
						request.pending_seal_graph_begin = g + 1;
					}
					continue;
				}
				if (cell.device_frame != cur_frame || cell.device_epoch != cur_epoch) {
					all_prefix_done = false;
					continue;
				}
				uint32_t slot = UINT32_MAX;
				if (!rd.draw_graph.resolve_record_command_buffer_slot_batch(cell.handle, slot, cached_kind, cached_index, cached_slot, cached_limit, cached_compute_cursor)) {
					cell.fact.issue_error = FAILED;
					request.effects_pending = true;
					all_prefix_done = false;
				} else {
					cell.fact.command_slot = slot;
					cell.fact.phase = 2;
					// Source issue has not occurred; mapping alone is no native fact.
					if (all_prefix_done) {
						request.pending_seal_graph_begin = g + 1;
					}
				}
				++sealed_revisions;
			}
			request.revision += sealed_revisions;
		}
	}
}

void Registry::production_capture_issue_locked(RenderingDevice &rd, uint32_t slot, const NativeSourceIssueView &view, Error error, uint32_t worker, uint64_t first_operation, uint64_t last_operation) {
	const auto &report = view.report;
	// A supported preparation phase may perform no native issue (for example
	// Vulkan). Its empty successful report is no new membership or prefix.
	if (slot == UINT32_MAX && worker == UINT32_MAX && report.calls.is_empty() && !report.issued && (error == OK || error == ERR_BUSY) && (report.error == OK || report.error == ERR_BUSY)) {
		return;
	}
	const LocalVector<uint32_t> *active_att = production_active_attachment_slots(*this);
	if (!active_att) {
		return;
	}
	const uint32_t cur_frame = uint32_t(rd.frame);
	const uint64_t cur_epoch = cur_frame < rd.frames.size() ? rd.frames[cur_frame].qualification_epoch : 0;
	const bool hidden = worker == UINT32_MAX && slot == UINT32_MAX;
	for (uint32_t a_slot : *active_att) {
		ProductionAttachment *attachment = production_attachments[a_slot];
		if (!attachment || attachment->held_device != &rd) {
			continue;
		}
		for (uint32_t r : attachment->active_request_slots) {
			auto &request = attachment->requests[r];
			if (!request.serial || request.pending_issue_graph_begin >= request.graph_count) {
				continue;
			}
			bool any_matching_resource_transfer = false;
			if (worker != UINT32_MAX && request.pending_resource_transfer_count > 0) {
				for (uint32_t u = 0; u < request.resource_count; ++u) {
					const auto &resource = request.resources[u];
					if (resource.transfer_pending && resource.transfer_worker == worker && resource.transfer_operation >= first_operation && resource.transfer_operation <= last_operation) {
						any_matching_resource_transfer = true;
						break;
					}
				}
			}
			bool all_prefix_done = true;
			uint64_t issue_revisions = 0;
			const uint32_t call_count = report.calls.size();
			uint32_t call_owner_cache[8] = { UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX };
			uint8_t call_owner_state[8] = { 0, 0, 0, 0, 0, 0, 0, 0 }; // 0=unknown, 1=owner cached, 2=source mismatch
			for (uint32_t g = request.pending_issue_graph_begin; g < request.graph_count; ++g) {
#if defined(__GNUC__) || defined(__clang__)
				if (g + 4u < request.graph_count) {
					__builtin_prefetch(&request.graphs[g + 4u], 1, 1);
				}
				if (request.native_count + 4u < request.capacity.native_memberships) {
					__builtin_prefetch(&request.natives[request.native_count + 4u], 1, 1);
				}
#endif
				auto &graph = request.graphs[g];
				bool transfer = false, read_transfer = false;
				bool any_output_read_transfer_pending = false;
				if (unlikely(graph.output_read_transfer_count > 0)) {
					for (uint32_t t = 0; t < graph.output_read_transfer_count; ++t) {
						const auto &dependency = graph.output_read_transfers[t];
						if (dependency.pending) {
							any_output_read_transfer_pending = true;
							if (worker != UINT32_MAX && dependency.worker == worker && dependency.operation >= first_operation && dependency.operation <= last_operation) {
								read_transfer = true;
							}
						}
					}
				}
				transfer = read_transfer;
				const bool same_frame_epoch = graph.device_frame == cur_frame && graph.device_epoch == cur_epoch;
				if (unlikely(any_matching_resource_transfer && same_frame_epoch)) {
					for (uint32_t u = 0; u < request.resource_count; ++u) {
						const auto &resource = request.resources[u];
						if (resource.transfer_pending && resource.transfer_worker == worker && resource.transfer_operation >= first_operation && resource.transfer_operation <= last_operation && resource.transfer_action_ordinal == graph.fact.action_ordinal) {
							transfer = true;
							break;
						}
					}
				}
				if ((!read_transfer && !same_frame_epoch) || (!transfer && !hidden && (graph.fact.phase < 2 || graph.fact.command_slot != slot))) {
					if (all_prefix_done) {
						if (!graph.pending && !any_output_read_transfer_pending && graph.device_epoch < cur_epoch && request.pending_resource_transfer_count == 0) {
							request.pending_issue_graph_begin = g + 1;
						} else {
							all_prefix_done = false;
						}
					}
					continue;
				}
				const uint32_t native_before = request.native_count;
				const bool pending_before = graph.pending;
				const int32_t error_before = graph.fact.issue_error;
				bool captured = false;
				bool any_bad_call = false;
				for (uint32_t ci = 0; ci < call_count; ++ci) {
					const auto &source = report.calls[ci];
					// Presentation-only records (e.g. Vulkan vkQueuePresentKHR appended after
					// vkQueueSubmit on the final swapchain-presenting command buffer) do not
					// execute graph work and carry no completion fence of their own. Skip them
					// without failing capture as long as a real execution source was captured.
					if (source.presentation_only) {
						continue;
					}
					// A source fact comes only from this real command-slot issue.
					// Aliases preserve every edge; only one row owns retain/release.
					if (!source.serial || !source.queue_index || !source.completion_serial || source.completion == RDD::CompletionCapability::Disabled) {
						any_bad_call = true;
						continue;
					}
					captured = true;
					uint32_t owner = UINT32_MAX;
					bool duplicate = false;
					if (likely(ci < 8u && call_owner_state[ci] != 0u)) {
						if (unlikely(call_owner_state[ci] == 2u)) {
							any_bad_call = true;
							duplicate = true;
						} else {
							owner = call_owner_cache[ci];
							if (unlikely(graph.first_native != UINT32_MAX)) {
								for (uint32_t n = graph.first_native; n != UINT32_MAX; n = request.natives[n].graph_next_native) {
									if (n >= request.native_count) {
										break;
									}
									const auto &gn = request.natives[n];
									if (gn.owner_index == owner && gn.fact.membership_parent == g) {
										duplicate = true;
										break;
									}
								}
							}
						}
					} else if (request.native_count > 0 && request.native_owner_count == 0 && !request.native_owners_overflowed) {
						for (uint32_t n = 0; n < request.native_count; ++n) {
							const auto &old = request.natives[n];
							if (old.member.source.serial == source.serial && old.member.source.queue_index == source.queue_index && old.member.source.completion_serial == source.completion_serial) {
								const auto &prior = old.member.source;
								if (prior.issue != source.issue || prior.error != source.error || prior.native_code != source.native_code || prior.completion != source.completion || prior.present != source.present || prior.presentation_only != source.presentation_only || prior.source_owner_returned != source.source_owner_returned || prior.frame_observer_owned != source.frame_observer_owned) {
									any_bad_call = true;
									duplicate = true;
									if (ci < 8u) {
										call_owner_state[ci] = 2u;
									}
									break;
								}
								owner = old.owner_index;
								duplicate |= old.fact.membership_parent == g;
							}
						}
						if (ci < 8u && call_owner_state[ci] == 0u && owner != UINT32_MAX) {
							call_owner_cache[ci] = owner;
							call_owner_state[ci] = 1u;
						}
					} else {
						const uint32_t existing_owner = request.find_native_owner_by_source(source.serial, source.queue_index, source.completion_serial);
						if (existing_owner != UINT32_MAX) {
							const auto &old = request.natives[existing_owner];
							const auto &prior = old.member.source;
							if (prior.issue != source.issue || prior.error != source.error || prior.native_code != source.native_code || prior.completion != source.completion || prior.present != source.present || prior.presentation_only != source.presentation_only || prior.source_owner_returned != source.source_owner_returned || prior.frame_observer_owned != source.frame_observer_owned) {
								any_bad_call = true;
								duplicate = true;
								if (ci < 8u) {
									call_owner_state[ci] = 2u;
								}
							} else {
								owner = old.owner_index;
								if (ci < 8u) {
									call_owner_cache[ci] = owner;
									call_owner_state[ci] = 1u;
								}
								if (unlikely(graph.first_native != UINT32_MAX)) {
									for (uint32_t n = graph.first_native; n != UINT32_MAX; n = request.natives[n].graph_next_native) {
										if (n >= request.native_count) {
											break;
										}
										const auto &gn = request.natives[n];
										if (gn.owner_index == owner && gn.fact.membership_parent == g) {
											duplicate = true;
											break;
										}
									}
								}
							}
						}
					}
					if (duplicate) {
						continue;
					}
					if (request.native_count == request.capacity.native_memberships) {
						any_bad_call = true;
						continue;
					}
					const uint32_t index = request.native_count++;
					if (unlikely(index == 0 && (request.native_owner_count != 0 || request.native_owners_overflowed || !request.native_owner_map.is_empty()))) {
						request.native_owner_count = 0;
						request.native_owners_overflowed = false;
						request.native_owner_map.clear();
					}
					auto &native = request.natives[index];
					native.request = &request;
					native.member = NativeSourceMember{};
					native.observation = NativeSourceObservation{};
					native.release_error = OK;
					native.owner_index = owner == UINT32_MAX ? index : owner;
					native.member.source = source;
					if (unlikely(owner == UINT32_MAX)) {
						request.note_native_owner(index);
						if (ci < 8u) {
							call_owner_cache[ci] = index;
							call_owner_state[ci] = 1u;
						}
					}
					native.member.frame = cur_frame;
					native.member.epoch = read_transfer ? cur_epoch : graph.device_epoch;
					native.member.slot = slot;
					native.member.fact = index;
					native.fact = graph.fact;
					native.fact.membership_parent = g;
					native.fact.backend_queue = source.queue_index;
					native.fact.issue = uint32_t(source.issue);
					native.fact.phase = 3;
					native.fact.native_serial = source.serial;
					native.fact.completion_serial = source.completion_serial;
					native.fact.issue_native_code = source.native_code;
					native.fact.issue_error = source.error;
					native.graph_next_native = UINT32_MAX;
					if (likely(graph.first_native == UINT32_MAX)) {
						graph.first_native = index;
					} else {
						request.natives[graph.last_native].graph_next_native = index;
					}
					graph.last_native = index;
				}
				if (any_bad_call) {
					captured = false;
				}
				if (!transfer && !hidden) {
					const bool next_pending = !captured;
					if (graph.pending != next_pending) {
						graph.pending = next_pending;
						if (next_pending) {
							++request.pending_graph_count;
						} else {
							CRASH_COND(!request.pending_graph_count);
							--request.pending_graph_count;
						}
					}
				} else if (transfer && captured) {
					any_output_read_transfer_pending = false;
					for (uint32_t t = 0; t < graph.output_read_transfer_count; ++t) {
						auto &dependency = graph.output_read_transfers[t];
						if (dependency.worker == worker && dependency.operation >= first_operation && dependency.operation <= last_operation) {
							dependency.pending = false;
						}
						if (dependency.pending) {
							any_output_read_transfer_pending = true;
						}
					}
					if (any_matching_resource_transfer) {
						for (uint32_t u = 0; u < request.resource_count; ++u) {
							auto &resource = request.resources[u];
							if (resource.transfer_pending && resource.transfer_worker == worker && resource.transfer_operation >= first_operation && resource.transfer_operation <= last_operation && resource.transfer_action_ordinal == graph.fact.action_ordinal) {
								resource.transfer_pending = false;
								--request.pending_resource_transfer_count;
							}
						}
					}
				}
				if (!captured || (error != OK && error != ERR_BUSY) || report.error != OK) {
					request.effects_pending |= !captured;
					graph.fact.issue_error = error != OK ? error : report.error != OK ? report.error
																					  : FAILED;
				}
				if (native_before != request.native_count || pending_before != graph.pending || error_before != graph.fact.issue_error) {
					++issue_revisions;
				}
				if (all_prefix_done) {
					if (!graph.pending && !any_output_read_transfer_pending && graph.device_epoch < cur_epoch && request.pending_resource_transfer_count == 0) {
						request.pending_issue_graph_begin = g + 1;
					} else {
						all_prefix_done = false;
					}
				}
			}
			if (issue_revisions > 0) {
				CRASH_COND(request.revision > UINT64_MAX - issue_revisions);
				request.revision += issue_revisions;
			}
		}
	}
}

Error Registry::production_retain_sources_locked(RenderingDevice &rd, uint32_t frame, uint64_t epoch, const NativeSourceIssueView *view) {
	const LocalVector<uint32_t> *active_att = production_active_attachment_slots(*this);
	if (!active_att) {
		return OK;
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
		const uint32_t a_slot = att_slots[a_i];
		ProductionAttachment *attachment = production_attachments[a_slot];
		if (!attachment || attachment->held_device != &rd || attachment->active_request_slots.is_empty()) {
			continue;
		}
		const uint64_t attachment_serial = attachment->serial;
		const uint32_t req_count = attachment->active_request_slots.size();
		uint32_t *req_slots = req_stack;
		if (req_count > 64u) {
			req_heap.resize(req_count);
			req_slots = req_heap.ptr();
		}
		std::memcpy(req_slots, attachment->active_request_slots.ptr(), sizeof(uint32_t) * req_count);
		for (uint32_t r_i = 0; r_i < req_count; ++r_i) {
			if (production_attachments[a_slot] != attachment || attachment->serial != attachment_serial) {
				break;
			}
			const uint32_t r = req_slots[r_i];
			auto &request = attachment->requests[r];
			if (!request.serial) {
				continue;
			}
			// An uncaptured issue prefix must keep its original frame owner alive;
			// absence of a metadata row is never proof that no source exists.
			if (!view && request.effects_pending) {
				for (uint32_t g = 0; g < request.graph_count; ++g) {
					if (request.graphs[g].device_frame == frame && request.graphs[g].device_epoch == epoch) {
						return FAILED;
					}
				}
			}
			const bool use_owner_index = request.native_owner_count > 0 && !request.native_owners_overflowed;
			const uint32_t scan_limit = use_owner_index ? request.native_owner_count : request.native_count;
			for (uint32_t k = 0; k < scan_limit; ++k) {
				const uint32_t n = use_owner_index ? request.native_owner_indices[k] : k;
				if (n >= request.native_count) {
					continue;
				}
				auto &native = request.natives[n];
				if (native.owner_index != n || native.member.retained || native.member.owner_released || native.member.source.issue == RDD::IssueFact::NotIssued) {
					continue;
				}
				bool selected = !view && native.member.frame == frame && native.member.epoch == epoch;
				if (view) {
					for (const auto &source : view->report.calls) {
						selected |= source.serial == native.member.source.serial && source.queue_index == native.member.source.queue_index && source.completion_serial == native.member.source.completion_serial;
					}
				}
				if (!selected) {
					continue;
				}
				if (!rd._native_disposal_admit(RenderingDevice::NativeDisposalWork::RETAIN)) {
					return ERR_BUSY;
				}
				const uint64_t serial = request.serial;
				auto member = native.member;
				++request.capture_inflight;
				unlock_mutex_for_call();
				const Error error = retain_native_source(*rd.driver, member);
				relock_mutex_after_call();
				CRASH_COND(request.serial != serial || !request.capture_inflight || native.request != &request);
				native.member = member;
				--request.capture_inflight;
				native.observation.retention_error = error;
				if (error != OK) {
					native.observation.state = NativeSourceObservation::State::Unknown;
					return error;
				}
				CRASH_COND(request.revision == UINT64_MAX);
				++request.revision;
			}
		}
	}
	return OK;
}

// Only the original authenticated record-window receiver may invoke this
// private mechanical tail in its checked physical scope. Original B/Runtime
// logical operation and window authority remain separate.
CheckedRecordAppend Registry::production_record_effect_locked(ProductionRequest &request, RenderingDevice &rd, uint32_t index, const OriginalOperationIdentity &identity) {
	CheckedRecordAppend observed;
	observed.error = bind_checked_record_append(observed, identity);
	if (observed.error != OK) {
		return observed;
	}
	if (identity.owner_request_nonce != request.operation.owner_request_nonce || identity.library_generation != request.attachment->library_generation || identity.record_generation != request.operation.record_generation || identity.record_range_begin != request.operation.canonical_begin || identity.record_range_end != request.operation.canonical_end || request.attachment->held_device != &rd || index != request.next_action || index >= request.action_count || request.capture_inflight || request.effects_pending || request.source_device_lost || rd.production_recording_request || rd.render_thread_id != Thread::get_caller_id()) {
		observed.error = ERR_UNAUTHORIZED;
		return observed;
	}
	observed.error = production_native_camera_prefix_locked(request, rd, index) ? OK : production_freeze_rd_locked(request, &rd);
	if (observed.error != OK) {
		return observed;
	}
	// Frozen declarations do not replace the current RD identity check. This
	// must precede transfer staging, capture writes and every ordinary effect.
	observed.error = production_incoming_readbacks_validate_locked(request, rd, index);
	if (observed.error != OK) {
		return observed;
	}
	if (request.segment.segment != request.acknowledged_segment && !production_native_batch_frame_locked(request)) {
		observed.error = ERR_BUSY;
		return observed;
	}
	const uint32_t later_graphs = request.guarded_schedule_required() ? request.actions[index].graph_suffix_bound : request.action_count - index - 1;
	if (request.graph_count >= request.capacity.graph_memberships || later_graphs >= request.capacity.graph_memberships - request.graph_count || request.revision > UINT64_MAX - uint64_t(request.capacity.graph_memberships) * 2 - uint64_t(request.capacity.native_memberships) * 2 - request.capacity.readbacks - request.capacity.resources - 8 || rd.draw_list.active || rd.raytracing_list.active || rd.compute_list.active != request.compute_list_open || rd._recording_error() != OK) {
		observed.error = ERR_BUSY;
		return observed;
	}
	// Pending inherited wrapper sources can change after reservation. Recheck
	// all still-unissued graph edges before entering any actual append effect.
	const uint32_t uncaptured_graphs = (request.capacity.graph_memberships - request.graph_count) + request.pending_graph_count;
	const uint64_t active_frame_serial_pre = production_physical_frame_serial();
	const uint64_t current_permission_epoch_pre = resource_permission_epoch.load(std::memory_order_acquire);
	const bool val_cache_static_hit = active_frame_serial_pre != 0 &&
			rd.production_resource_validation_cache.valid &&
			rd.production_resource_validation_cache.request == &request &&
			rd.production_resource_validation_cache.request_serial == request.serial &&
			rd.production_resource_validation_cache.frame_serial == active_frame_serial_pre &&
			rd.production_resource_validation_cache.permission_epoch == current_permission_epoch_pre &&
			rd.production_resource_validation_cache.resource_count == request.resource_count &&
			rd.production_resource_validation_cache.index_dependent_slots.is_empty();
	struct MembershipBoundCache {
		const ProductionRequest *request = nullptr;
		const RenderingDevice *rd = nullptr;
		uint64_t request_serial = 0;
		uint64_t frame_serial = 0;
		uint32_t workers_bound = 0;
		uint32_t max_graphs = 0;
		uint32_t max_native_count = 0;
		uint32_t native_cap = 0;
	};
	static thread_local MembershipBoundCache mb_cache;
	const bool mb_cache_hit = val_cache_static_hit &&
			request.pending_graph_count == 0 &&
			mb_cache.request == &request &&
			mb_cache.rd == &rd &&
			mb_cache.request_serial == request.serial &&
			mb_cache.frame_serial == active_frame_serial_pre &&
			mb_cache.workers_bound == request.native_workers_bound &&
			mb_cache.native_cap == request.capacity.native_memberships &&
			uncaptured_graphs <= mb_cache.max_graphs &&
			request.native_count <= mb_cache.max_native_count;
	if (!mb_cache_hit) {
		uint32_t memberships = 0;
		observed.error = production_membership_bound_locked(rd, uncaptured_graphs, request.native_workers_bound, memberships);
		if (observed.error != OK) {
			return observed;
		}
		if (request.native_count > request.capacity.native_memberships || memberships > request.capacity.native_memberships - request.native_count) {
			if (request.native_count <= request.capacity.native_memberships) {
				if (!rd.screen_swap_chains.is_empty()) {
					observed.error = ERR_BUSY;
					return observed;
				}
				if (rd.driver && rd.driver->qualification_pending_completion_record_count() > 0) {
					uint32_t idle_memberships = 0;
					if (production_membership_bound_idle_locked(rd, uncaptured_graphs, request.native_workers_bound, idle_memberships) == OK &&
							idle_memberships <= request.capacity.native_memberships - request.native_count) {
						observed.error = ERR_BUSY;
						return observed;
					}
				}
			}
			observed.error = ERR_PARAMETER_RANGE_ERROR;
			return observed;
		}
		if (active_frame_serial_pre != 0 && request.pending_graph_count == 0) {
			mb_cache = { &request, &rd, request.serial, active_frame_serial_pre, request.native_workers_bound, uncaptured_graphs, request.native_count, request.capacity.native_memberships };
		}
	}
	auto &action = request.actions[index];
	const uint32_t first_graph = request.graph_count;
	const uint32_t room = request.capacity.graph_memberships - first_graph - later_graphs;
	BufferUploadSourceCapture upload;
	upload.segments = &request.graphs[first_graph].captured;
	upload.segment_stride = sizeof(ProductionGraphCell);
	upload.capacity = room;
	upload.consumed = action.recorded_bytes;
	BufferReadbackSourceCapture *readback = nullptr;
	RID pipeline;
	if (action.declaration.action_kind == GDEXTENSION_PRODUCTION_DISPATCH_V1) {
		const auto &dispatch = action.dispatch;
		pipeline = request.resources[dispatch.unit_slot].primary;
		if (!(request.frozen && action.prepared && action.dispatch_closure_static_ok && val_cache_static_hit)) {
			observed.error = production_dispatch_closure_locked(request, rd, action, dispatch);
			if (observed.error != OK) {
				return observed;
			}
		}
	} else if (action.declaration.action_kind == GDEXTENSION_PRODUCTION_READBACK_V1) {
		if (action.readback_slot >= request.readback_count) {
			observed.error = ERR_INVALID_DATA;
			return observed;
		}
		auto &cell = request.readbacks[action.readback_slot];
		const auto &declaration = cell.declaration;
		if (cell.request != &request || declaration.copy_action_ordinal != index || declaration.resource_slot >= request.resource_count ||
				!production_use_matches_locked(request, action, declaration.resource_slot, declaration.byte_offset, declaration.byte_size, GDEXTENSION_PRODUCTION_READ_V1)) {
			observed.error = ERR_INVALID_DATA;
			return observed;
		}
		auto &resource = request.resources[declaration.resource_slot];
		if (declaration.source_kind == GDEXTENSION_PRODUCTION_READBACK_NATIVE_OUTPUT_GUARD_V1) {
			observed.error = production_output_guard_bind_locked(request, resource, rd);
			rd.production_resource_validation_cache.invalidate();
			if (observed.error != OK || resource.output_guard_consumer != index) {
				return observed;
			}
		}
		if (resource.output_alias_prepared) {
			// Only this exact original output action/root/source and factory
			// witness permit the alias. No qualification return cell is invented.
			if (declaration.producer_action_ordinal >= index || resource.output_action_ordinal != declaration.producer_action_ordinal ||
					!production_output_alias_matches_locked(request, resource, rd)) {
				observed.error = ERR_UNAUTHORIZED;
				return observed;
			}
			const auto &writer = request.actions[declaration.producer_action_ordinal];
			if (writer.output_state != ProductionActionCell::OutputState::BOUND || !production_output_source_matches_locked(request, writer, rd) ||
					!declaration.byte_size || declaration.byte_offset > resource.declaration.physical_bytes ||
					declaration.byte_size > resource.declaration.physical_bytes - declaration.byte_offset) {
				observed.error = ERR_UNAUTHORIZED;
				return observed;
			}
		}
		if (cell.declaration.byte_offset > UINT32_MAX || cell.declaration.byte_size > UINT32_MAX) {
			observed.error = ERR_PARAMETER_RANGE_ERROR;
			return observed;
		}
		readback = &cell.capture;
		readback->segments = &request.graphs[first_graph].captured;
		readback->segment_stride = sizeof(ProductionGraphCell);
		readback->capacity = room;
		readback->count = 0;
	}
	bool transfer_effect_entered = false;
	bool any_transfer_staged = false;
	auto finish_transfer_staging = [&]() {
		if (!any_transfer_staged) {
			return;
		}
		for (uint32_t i = 0; i < request.resource_count; ++i) {
			auto &resource = request.resources[i];
			if (resource.transfer_staged) {
				if (!transfer_effect_entered || observed.state == CheckedRecordAppend::State::Rejected) {
					if (resource.transfer_pending) {
						resource.transfer_pending = false;
						--request.pending_resource_transfer_count;
					}
				}
				resource.transfer_staged = false;
			}
		}
	};
	struct TransferStagingReturn {
		decltype(finish_transfer_staging) &finish;
		~TransferStagingReturn() { finish(); }
	} transfer_staging_return{ finish_transfer_staging };
	auto check_transfer_resource = [&](uint32_t resource_slot) -> Error {
		if (resource_slot >= request.resource_count) {
			return OK;
		}
		auto &resource = request.resources[resource_slot];
		if (resource.declaration.resource_kind != GDEXTENSION_PRODUCTION_STORAGE_V1 || resource.transfer_staged) {
			return OK;
		}
		const auto *buffer = rd._get_buffer_from_owner(resource.primary);
		if (buffer && buffer->transfer_worker_index >= 0) {
			const uint32_t worker_index = uint32_t(buffer->transfer_worker_index);
			if (worker_index >= rd.transfer_worker_pool_size || !rd.transfer_worker_pool[worker_index]->operations_mutex.try_lock()) {
				return ERR_BUSY;
			}
			const bool already_returned = rd.transfer_worker_pool[worker_index]->operations_processed >= buffer->transfer_worker_operation;
			rd.transfer_worker_pool[worker_index]->operations_mutex.unlock();
			if (already_returned) {
				return OK;
			}
			const bool was_pending = resource.transfer_pending;
			resource.transfer_staged = !was_pending;
			if (resource.transfer_staged) {
				any_transfer_staged = true;
			}
			request.ever_had_transfer = true;
			resource.transfer_worker = uint32_t(buffer->transfer_worker_index);
			resource.transfer_operation = buffer->transfer_worker_operation;
			resource.transfer_action_ordinal = action.declaration.action_ordinal;
			resource.transfer_pending = true;
			if (!was_pending) {
				++request.pending_resource_transfer_count;
			}
		}
		return OK;
	};
	if (rd.transfer_worker_pool_size > 0) {
		if (action.declaration.action_kind == GDEXTENSION_PRODUCTION_DISPATCH_V1) {
			const auto &dispatch = action.dispatch;
			for (uint32_t set_index = 0; set_index < dispatch.set_count; ++set_index) {
				const auto &set = request.resources[dispatch.first_set_slot + set_index];
				const uint32_t b_start = (set.scene_depth_set1 ? set.scene_depth_lease_count : 0u) +
						(set.curve_lut_set1 ? set.curve_lut_count : 0u) +
						(set.record_ring_set1 ? 2u * set.record_ring_count : 0u);
				for (uint32_t b = b_start; b < set.binding_count; ++b) {
					if (check_transfer_resource(request.uses[set.first_binding + b].binding.resource_slot) == ERR_BUSY) {
						observed.error = ERR_BUSY;
						return observed;
					}
				}
			}
		} else {
			for (uint32_t u = 0; u < action.declaration.use_count; ++u) {
				if (check_transfer_resource(request.uses[action.declaration.first_use + u].declaration.resource_slot) == ERR_BUSY) {
					observed.error = ERR_BUSY;
					return observed;
				}
			}
		}
	}
	// Fixed request and entity/RD ownership survive synchronous driver loss.
	// Release/close observe capture_inflight before reclaiming this arena.
	const uint64_t serial = request.serial;
	++request.capture_inflight;
	rd.production_recording_request = &request;
	const uint64_t anchor = request.native_staged_anchor;
	const bool prepared_upload_before_acquire = request.contract_version == 2 && request.native_prepared_executor && request.native_static_sealed &&
			action.prepared && action.declaration.action_kind == GDEXTENSION_PRODUCTION_UPLOAD_V1 &&
			index < anchor && anchor < request.action_count && request.actions[anchor].output_plan_prepared &&
			request.actions[anchor].output_state == ProductionActionCell::OutputState::UNBOUND;
	auto has_no_backing = [&](const ProductionResourceSlot &slot) {
		return slot.request == &request && slot.request_serial == serial && !slot.imported &&
				slot.primary.is_null() && slot.secondary.is_null() && !slot.backing_serial && !slot.use_count &&
				!slot.creating && !slot.retiring && !slot.returned;
	};
	auto awaits_output = [&](const ProductionResourceSlot &slot) {
		return has_no_backing(slot) && slot.declaration.resource_kind == GDEXTENSION_PRODUCTION_STORAGE_V1 &&
				slot.declaration.ownership == GDEXTENSION_PRODUCTION_OUTPUT_ALIAS_V1 && slot.output_alias_prepared &&
				slot.output_action_ordinal == anchor && !slot.owned_serial && !slot.output_guard_readonly;
	};
	auto awaits_output_set = [&](const ProductionResourceSlot &slot) {
		if (!has_no_backing(slot) || slot.declaration.resource_kind != GDEXTENSION_PRODUCTION_SET_V1 ||
				slot.declaration.ownership != GDEXTENSION_PRODUCTION_CREATED_BY_OWNER_V1 || !slot.output_set_deferred ||
				!slot.owned_serial || slot.first_binding < request.use_count ||
				slot.first_binding - request.use_count > request.binding_used ||
				slot.binding_count > request.binding_used - (slot.first_binding - request.use_count)) {
			return false;
		}
		bool waits = false;
		for (uint32_t b = 0; b < slot.binding_count; ++b) {
			const uint32_t dependency = request.uses[slot.first_binding + b].binding.resource_slot;
			if (dependency >= request.resource_count) {
				return false;
			}
			const auto &bound = request.resources[dependency];
			if (!bound.imported) {
				if (!awaits_output(bound)) {
					return false;
				}
				waits = true;
			}
		}
		return waits;
	};
	auto validate_slot = [&](uint32_t i) -> bool {
		if (i >= request.resource_count) {
			return true;
		}
		const auto &resource = request.resources[i];
		// CPU metadata has no RD backing or physical use; reserve forbids it
		// in action use rows. Actual resources retain the permission checks below.
		if (resource.declaration.resource_kind == GDEXTENSION_PRODUCTION_OUTPUT_METADATA_V1) {
			return true;
		}
		// An unbound current guard is not a resource of earlier actions. Its
		// sole declared READBACK row resolves and admits it after Finalize.
		if (resource.output_guard_readonly && (resource.output_guard_history ? !production_output_history_guard_uses_locked(request, resource, index) : resource.output_guard_consumer != index)) {
			return true;
		}
		// A sealed output prefix can upload camera, control and reset data
		// before Acquire provides output aliases and their dependent sets.
		// Each upload's actual destination and declared uses still require permission.
		if (prepared_upload_before_acquire && (awaits_output(resource) || awaits_output_set(resource))) {
			bool used = action.upload.destination_slot == i;
			for (uint32_t u = 0; u < action.declaration.use_count; ++u) {
				used |= request.uses[action.declaration.first_use + u].declaration.resource_slot == i;
			}
			if (!used) {
				return true;
			}
		}
		return rd._production_resource_slot_permitted(resource, resource.primary) &&
				(!resource.secondary.is_valid() || rd._production_resource_slot_permitted(resource, resource.secondary));
	};
	// BUG-184A: Cache whole-table static resource validation per physical frame
	// while frozen with unchanged permission epoch and anchor output state, and
	// build an O(1) RID->slot index for RD::_production_resource_permitted().
	auto &val_cache = rd.production_resource_validation_cache;
	val_cache.rid_index_active = false;
	const uint64_t active_frame_serial = production_physical_frame_serial();
	const uint64_t current_permission_epoch = resource_permission_epoch.load(std::memory_order_acquire);
	const uint8_t current_anchor_output_state = anchor < request.action_count ? uint8_t(request.actions[anchor].output_state) : 0u;
	const bool cache_hit = active_frame_serial != 0 &&
			val_cache.valid &&
			val_cache.request == &request &&
			val_cache.request_serial == serial &&
			val_cache.frame_serial == active_frame_serial &&
			val_cache.permission_epoch == current_permission_epoch &&
			val_cache.anchor_ordinal == anchor &&
			val_cache.anchor_output_state == current_anchor_output_state &&
			val_cache.prepared_upload_before_acquire == prepared_upload_before_acquire &&
			val_cache.resource_count == request.resource_count;
	auto fail_unauthorized = [&]() {
		val_cache.invalidate();
		rd.production_recording_request = nullptr;
		--request.capture_inflight;
		observed.error = ERR_UNAUTHORIZED;
		return observed;
	};
	if (cache_hit) {
		for (uint32_t k = 0; k < val_cache.index_dependent_slots.size(); ++k) {
			if (!validate_slot(val_cache.index_dependent_slots[k])) {
				return fail_unauthorized();
			}
		}
		for (uint32_t u = 0; u < action.declaration.use_count; ++u) {
			if (!validate_slot(request.uses[action.declaration.first_use + u].declaration.resource_slot)) {
				return fail_unauthorized();
			}
		}
		if (action.declaration.action_kind == GDEXTENSION_PRODUCTION_DISPATCH_V1) {
			const auto &dispatch = action.dispatch;
			if (!validate_slot(dispatch.unit_slot)) {
				return fail_unauthorized();
			}
			for (uint32_t s = 0; s < dispatch.set_count; ++s) {
				if (!validate_slot(dispatch.first_set_slot + s)) {
					return fail_unauthorized();
				}
			}
		} else if (action.declaration.action_kind == GDEXTENSION_PRODUCTION_UPLOAD_V1) {
			if (!validate_slot(action.upload.destination_slot)) {
				return fail_unauthorized();
			}
		} else if (action.declaration.action_kind == GDEXTENSION_PRODUCTION_COPY_V1) {
			if (!validate_slot(action.copy.source_slot) || !validate_slot(action.copy.destination_slot)) {
				return fail_unauthorized();
			}
		} else if (action.declaration.action_kind == GDEXTENSION_PRODUCTION_READBACK_V1) {
			if (!validate_slot(request.readbacks[action.readback_slot].declaration.resource_slot)) {
				return fail_unauthorized();
			}
		}
	} else {
		val_cache.invalidate();
		val_cache.index_dependent_slots.clear();
		for (uint32_t i = 0; i < request.resource_count; ++i) {
			const auto &resource = request.resources[i];
			if (resource.output_guard_readonly ||
					(prepared_upload_before_acquire && (awaits_output(resource) || awaits_output_set(resource)))) {
				val_cache.index_dependent_slots.push_back(i);
			}
			if (!validate_slot(i)) {
				return fail_unauthorized();
			}
		}
		if (active_frame_serial != 0) {
			val_cache.request = &request;
			val_cache.request_serial = serial;
			val_cache.frame_serial = active_frame_serial;
			val_cache.permission_epoch = current_permission_epoch;
			val_cache.anchor_ordinal = anchor;
			val_cache.anchor_output_state = current_anchor_output_state;
			val_cache.prepared_upload_before_acquire = prepared_upload_before_acquire;
			val_cache.resource_count = request.resource_count;
			val_cache.valid = true;
			if (request.resource_count >= 16) {
				uint32_t table_cap = 64;
				const uint64_t target_cap = uint64_t(request.resource_count) * 4u;
				while (uint64_t(table_cap) < target_cap && table_cap <= (1u << 24)) {
					table_cap <<= 1;
				}
				if (uint64_t(table_cap) >= target_cap) {
					val_cache.rid_to_slot.resize(table_cap);
					std::memset(val_cache.rid_to_slot.ptr(), 0, sizeof(RenderingDevice::ProductionResourceValidationCache::SlotEntry) * table_cap);
					val_cache.rid_mask = table_cap - 1u;
					auto insert_rid = [&](uint64_t rid_id, uint32_t slot_index, bool match_primary) -> uint32_t {
						if (!rid_id) {
							return slot_index;
						}
						uint64_t h = rid_id;
						h ^= h >> 33;
						h *= 0xff51afd7ed558ccdULL;
						h ^= h >> 33;
						uint32_t pos = uint32_t(h) & val_cache.rid_mask;
						uint32_t first_slot = slot_index;
						while (val_cache.rid_to_slot[pos].rid_id != 0) {
							if (match_primary && val_cache.rid_to_slot[pos].rid_id == rid_id) {
								const uint32_t cand = val_cache.rid_to_slot[pos].slot_index;
								if (cand < first_slot && request.resources[cand].primary.get_id() == rid_id) {
									first_slot = cand;
								}
							}
							pos = (pos + 1u) & val_cache.rid_mask;
						}
						val_cache.rid_to_slot[pos].rid_id = rid_id;
						val_cache.rid_to_slot[pos].slot_index = slot_index;
						return first_slot;
					};
					for (uint32_t i = 0; i < request.resource_count; ++i) {
						auto &resource = request.resources[i];
						resource.hazard_canonical_slot = i;
						if (!resource.imported) {
							continue;
						}
						if (resource.primary.is_valid()) {
							resource.hazard_canonical_slot = insert_rid(resource.primary.get_id(), i, true);
						}
						if (resource.secondary.is_valid() && resource.secondary != resource.primary) {
							insert_rid(resource.secondary.get_id(), i, false);
						}
					}
					val_cache.rid_index_valid = true;
				}
			}
		}
		if (!val_cache.rid_index_valid) {
			for (uint32_t i = 0; i < request.resource_count; ++i) {
				auto &resource = request.resources[i];
				resource.hazard_canonical_slot = i;
				if (!resource.imported || !resource.primary.is_valid()) {
					continue;
				}
				const uint64_t rid_id = resource.primary.get_id();
				for (uint32_t j = 0; j < i; ++j) {
					const auto &prior = request.resources[j];
					if (prior.imported && prior.primary.is_valid() && prior.primary.get_id() == rid_id) {
						resource.hazard_canonical_slot = j;
						break;
					}
				}
			}
		}
	}
	val_cache.rid_index_active = val_cache.rid_index_valid;
	production_append_effect_enter_locked(request);
	transfer_effect_entered = true;
	bool list_open = request.compute_list_open;
	unlock_mutex_for_call();
	if (list_open && action.declaration.action_kind != GDEXTENSION_PRODUCTION_DISPATCH_V1) {
		rd.compute_list_end();
		list_open = rd.compute_list.active;
	}
	switch (action.declaration.action_kind) {
		case GDEXTENSION_PRODUCTION_DISPATCH_V1: {
			const auto &dispatch = action.dispatch;
			const bool continuing_compute_list = list_open;
			auto list = list_open ? RenderingDevice::ComputeListID(RenderingDevice::ID_TYPE_COMPUTE_LIST) : rd.compute_list_begin();
			if (list == RenderingDevice::INVALID_ID) {
				observed.error = ERR_CANT_CREATE;
				break;
			}
			list_open = true;
			// A production request may intentionally keep several dispatches in
			// one compute list (MTL::DispatchTypeConcurrent runs dispatches in
			// parallel on Apple Metal with zero implicit sync).  Track both
			// last-writer and last-reader byte spans per canonical physical RID
			// slot in O(1) for the active barrier epoch and split the compute
			// list cleanly on any overlapping RAW, WAW, or WAR edge (BUG-195A).
			auto range_end = [](uint64_t p_offset, uint64_t p_bytes) -> uint64_t {
				return p_bytes > UINT64_MAX - p_offset ? UINT64_MAX : p_offset + p_bytes;
			};
			auto canonical_slot = [&](uint32_t p_slot) -> uint32_t {
				const uint32_t c = request.resources[p_slot].hazard_canonical_slot;
				return c < request.resource_count ? c : p_slot;
			};
			auto is_write_access = [](uint32_t p_access) -> bool {
				return p_access == GDEXTENSION_PRODUCTION_WRITE_V1 ||
						p_access == GDEXTENSION_PRODUCTION_READ_WRITE_V1 ||
						p_access == GDEXTENSION_PRODUCTION_ATOMIC_V1;
			};
			auto is_read_access = [](uint32_t p_access) -> bool {
				return p_access == GDEXTENSION_PRODUCTION_READ_V1 ||
						p_access == GDEXTENSION_PRODUCTION_READ_WRITE_V1 ||
						p_access == GDEXTENSION_PRODUCTION_ATOMIC_V1;
			};
			auto spans_overlap = [](const ProductionResourceSlot::HazardSpan *p_spans, uint32_t p_count, uint64_t p_begin, uint64_t p_end) -> bool {
				for (uint32_t i = 0; i < p_count; ++i) {
					if (p_spans[i].begin < p_end && p_begin < p_spans[i].end) {
						return true;
					}
					if (p_spans[i].begin >= p_end) {
						break;
					}
				}
				return false;
			};
			auto record_span = [](uint32_t &r_epoch, uint32_t &r_count, ProductionResourceSlot::HazardSpan *p_spans, uint32_t p_epoch, uint64_t p_begin, uint64_t p_end) {
				if (r_epoch != p_epoch || r_count == 0) {
					r_epoch = p_epoch;
					r_count = 1;
					p_spans[0] = { p_begin, p_end };
					return;
				}
				// Maintain sorted disjoint spans, coalescing overlapping or adjacent ranges.
				uint32_t first = 0;
				while (first < r_count && p_spans[first].end < p_begin) {
					++first;
				}
				uint32_t last = first;
				uint64_t merged_begin = p_begin;
				uint64_t merged_end = p_end;
				while (last < r_count && p_spans[last].begin <= merged_end) {
					if (p_spans[last].begin < merged_begin) {
						merged_begin = p_spans[last].begin;
					}
					if (p_spans[last].end > merged_end) {
						merged_end = p_spans[last].end;
					}
					++last;
				}
				const uint32_t merged_removed = last - first;
				if (merged_removed > 0) {
					p_spans[first] = { merged_begin, merged_end };
					if (merged_removed > 1) {
						const uint32_t tail = r_count - last;
						for (uint32_t i = 0; i < tail; ++i) {
							p_spans[first + 1 + i] = p_spans[last + i];
						}
						r_count -= (merged_removed - 1);
					}
					return;
				}
				if (r_count < ProductionResourceSlot::MAX_HAZARD_SPANS) {
					for (uint32_t i = r_count; i > first; --i) {
						p_spans[i] = p_spans[i - 1];
					}
					p_spans[first] = { merged_begin, merged_end };
					++r_count;
					return;
				}
				// Overflow past MAX_HAZARD_SPANS disjoint spans: conservatively collapse
				// to a single bounding hull covering all recorded spans plus the new span.
				p_spans[0] = { MIN(p_spans[0].begin, merged_begin), MAX(p_spans[r_count - 1].end, merged_end) };
				r_count = 1;
			};
			auto bump_dispatch_epoch = [&]() {
				if (++request.dispatch_barrier_epoch == 0) {
					for (uint32_t r = 0; r < request.resource_count; ++r) {
						request.resources[r].last_dispatch_write_epoch = 0;
						request.resources[r].last_dispatch_write_span_count = 0;
						request.resources[r].last_dispatch_read_epoch = 0;
						request.resources[r].last_dispatch_read_span_count = 0;
					}
					request.dispatch_barrier_epoch = 1;
				}
			};
			if (!continuing_compute_list) {
				bump_dispatch_epoch();
			} else {
				bool needs_barrier = false;
				const uint32_t epoch = request.dispatch_barrier_epoch;
				for (uint32_t use_index = 0; use_index < action.declaration.use_count; ++use_index) {
					const auto &use = request.uses[action.declaration.first_use + use_index].declaration;
					if (!use.byte_size || use.resource_slot >= request.resource_count) {
						continue;
					}
					const auto &res = request.resources[canonical_slot(use.resource_slot)];
					const uint64_t use_begin = use.byte_offset;
					const uint64_t use_end = range_end(use.byte_offset, use.byte_size);
					// RAW / WAW: any use overlapping a prior write span in this epoch.
					if (res.last_dispatch_write_epoch == epoch &&
							spans_overlap(res.last_dispatch_write_spans, res.last_dispatch_write_span_count, use_begin, use_end)) {
						needs_barrier = true;
						break;
					}
					// WAR: any write overlapping a prior read span in this epoch.
					if (is_write_access(use.access) && res.last_dispatch_read_epoch == epoch &&
							spans_overlap(res.last_dispatch_read_spans, res.last_dispatch_read_span_count, use_begin, use_end)) {
						needs_barrier = true;
						break;
					}
				}
				if (needs_barrier) {
					rd._compute_list_add_intra_pass_barrier(list);
					bump_dispatch_epoch();
				}
			}
			{
				const uint32_t epoch = request.dispatch_barrier_epoch;
				for (uint32_t use_index = 0; use_index < action.declaration.use_count; ++use_index) {
					const auto &use = request.uses[action.declaration.first_use + use_index].declaration;
					if (!use.byte_size || use.resource_slot >= request.resource_count) {
						continue;
					}
					const bool use_writes = is_write_access(use.access);
					const bool use_reads = is_read_access(use.access);
					if (!use_writes && !use_reads) {
						continue;
					}
					auto &res = request.resources[canonical_slot(use.resource_slot)];
					const uint64_t span_begin = use.byte_offset;
					const uint64_t span_end = range_end(use.byte_offset, use.byte_size);
					if (use_writes) {
						record_span(res.last_dispatch_write_epoch, res.last_dispatch_write_span_count, res.last_dispatch_write_spans, epoch, span_begin, span_end);
					}
					if (use_reads) {
						record_span(res.last_dispatch_read_epoch, res.last_dispatch_read_span_count, res.last_dispatch_read_spans, epoch, span_begin, span_end);
					}
				}
			}
			rd.compute_list_bind_compute_pipeline(list, pipeline);
			for (uint32_t i = 0; i < dispatch.set_count; ++i) {
				rd.compute_list_bind_uniform_set(list, request.resources[dispatch.first_set_slot + i].primary, i);
			}
			observed = rd._record_source_dispatch(identity, list, dispatch.groups_x, dispatch.groups_y, dispatch.groups_z, request.attachment->payload + action.payload_offset, dispatch.push_bytes);
			if (observed.state == CheckedRecordAppend::State::Rejected) {
				// The original list/bind prefix exists even if dispatch refused.
				observed.state = CheckedRecordAppend::State::Unknown;
			}
		} break;
		case GDEXTENSION_PRODUCTION_COPY_V1: {
			const auto &copy = action.copy;
			observed = rd._record_source_buffer_copy(identity, request.resources[copy.source_slot].primary, request.resources[copy.destination_slot].primary, uint32_t(copy.source_offset), uint32_t(copy.destination_offset), uint32_t(copy.bytes));
		} break;
		case GDEXTENSION_PRODUCTION_UPLOAD_V1: {
			const auto &value = action.upload;
			observed = rd._record_source_buffer_upload(identity, request.resources[value.destination_slot].primary, uint32_t(value.destination_offset), uint32_t(value.bytes), request.attachment->payload + action.payload_offset, upload);
		} break;
		case GDEXTENSION_PRODUCTION_READBACK_V1: {
			const auto &declaration = request.readbacks[action.readback_slot].declaration;
			observed.error = rd._buffer_get_data_async(request.resources[declaration.resource_slot].primary, Callable(), uint32_t(declaration.byte_offset), uint32_t(declaration.byte_size), {}, readback);
			if (readback->count) {
				observed.handle = readback->segment(readback->count - 1).handle;
				observed.state = readback->state->issued == declaration.byte_size ? CheckedRecordAppend::State::Appended : CheckedRecordAppend::State::KnownPrefix;
			}
		} break;
	}
	if (list_open && (action.declaration.list_boundary == GDEXTENSION_PRODUCTION_LIST_CLOSE_AFTER_V1 || observed.state == CheckedRecordAppend::State::Unknown)) {
		const auto closed = rd._compute_list_end_recorded();
		list_open = rd.compute_list.active;
		if (!observed.handle.is_valid() && closed.is_valid()) {
			observed.handle = closed;
			observed.state = CheckedRecordAppend::State::KnownPrefix;
		}
	}
	val_cache.rid_index_active = false;
	rd.production_recording_request = nullptr;
	relock_mutex_after_call();
	CRASH_COND(request.serial != serial || !request.capture_inflight);
	--request.capture_inflight;
	request.compute_list_open = list_open;
	uint32_t captures = readback ? readback->count : upload.count;
	for (uint32_t i = 0; i < captures; ++i) {
		CheckedRecordAppend segment = observed;
		segment.handle = readback ? readback->segment(i).handle : upload.segment(i).handle;
		if (production_capture_graph_locked(request, rd, action.declaration.action_ordinal, segment) != OK) {
			observed.state = CheckedRecordAppend::State::Unknown;
		}
	}
	if (!captures && observed.handle.is_valid() && production_capture_graph_locked(request, rd, action.declaration.action_ordinal, observed) != OK) {
		observed.state = CheckedRecordAppend::State::Unknown;
	}
	if (action.declaration.action_kind == GDEXTENSION_PRODUCTION_UPLOAD_V1) {
		action.recorded_bytes = upload.consumed;
	}
	if (observed.state == CheckedRecordAppend::State::KnownPrefix && action.declaration.action_kind != GDEXTENSION_PRODUCTION_UPLOAD_V1) {
		// Only the registered partial-upload parent has continuation permission.
		request.cancelled = true;
	}
	if (request.source_device_lost || observed.state == CheckedRecordAppend::State::Unknown) {
		request.effects_pending = true;
		observed.state = CheckedRecordAppend::State::Unknown;
	} else if (observed.state == CheckedRecordAppend::State::Appended) {
		++request.next_action;
	}
	// The original checked append is the sole operation fact, even before owner
	// report observation. KnownPrefix/Unknown are never reminted as NotIssued.
	action.original_append = observed;
	++request.revision;
	return observed;
}

Error Registry::production_close_segment_locked(ProductionRequest &request, GDExtensionProductionSegmentV2 &out, bool physical_scope_exit) {
	if (request.capture_inflight || (request.compute_list_open || request.draw_list_open) || request.effects_pending || request.source_device_lost || request.cancelled || (request.segment.segment != request.acknowledged_segment && !production_native_batch_frame_locked(request))) {
		return ERR_BUSY;
	}
	if (request.graph_count == request.segment_graph_begin || request.segment.segment == UINT64_MAX || request.revision == UINT64_MAX) {
		return ERR_UNAVAILABLE;
	}
	const bool incomplete = request.next_action < request.action_count && request.actions[request.next_action].recorded_bytes != 0;
	const uint32_t cutoff = incomplete ? request.next_action : request.next_action ? request.next_action - 1
																				   : UINT32_MAX;
	if (cutoff == UINT32_MAX || (!physical_scope_exit && request.actions[cutoff].declaration.list_boundary != GDEXTENSION_PRODUCTION_LIST_CLOSE_AFTER_V1)) {
		return ERR_INVALID_DATA;
	}
	request.segment.abi = production_dto_abi<GDExtensionProductionSegmentV2>();
	++request.segment.segment;
	request.segment.segment_revision = ++request.revision;
	request.segment.first_action_ordinal = request.segment_action_begin;
	request.segment.end_action_ordinal = request.next_action;
	request.segment.incomplete_upload_action_ordinal = incomplete ? cutoff : UINT64_MAX;
	request.segment_graph_begin = request.graph_count;
	request.segment_action_begin = request.next_action;
	if (request.native_batch_enabled && production_native_batch_frame_locked(request)) {
		auto *tail = production_native_batch_cell_locked(request, request.native_batch_tail);
		if (!tail || !tail->live || tail->control != request.control.serial || tail->has_segment) {
			return ERR_INVALID_DATA;
		}
		tail->segment = request.segment;
		tail->has_segment = true;
	}
	out = request.segment;
	return OK;
}
// Authentication belongs to the original ACK call frame, before this private
// immutable-segment comparison. A numeric public RequestRef never reaches it.
Error Registry::production_ack_segment_locked(ProductionRequest &request, uint64_t segment, uint64_t revision) {
	if (request.native_batch_enabled) {
		if (!segment || request.capture_inflight || request.effects_pending || request.source_device_lost || request.control.state != ProductionControlState::OWNER_CONSUMED) {
			return ERR_BUSY;
		}
		if (segment == request.acknowledged_segment && revision == request.native_batch_last_ack_revision) {
			return OK;
		}
		const auto &control = request.control;
		// Slot Cancel executes on the original FIFO outside a camera batch.
		// Its consumed control is the source of any new physical cutoff.
		const bool cancel_segment = control.input.kind == ProductionControlKind::RECORD && control.input.output_cancel &&
				control.output.result.native_error == OK && control.output.request_serial == request.serial &&
				control.output.control_serial == control.serial && control.output.segment.segment == segment &&
				control.output.segment.segment_revision == revision && request.segment.segment == segment &&
				request.segment.segment_revision == revision;
		if (cancel_segment) {
			if (request.native_batch_pending_ack || request.native_prepared_unread) {
				return ERR_INVALID_DATA;
			}
		} else {
			const auto *cell = production_native_batch_cell_locked(request, request.native_batch_pending_ack);
			if (!cell || !cell->live || !cell->read || !cell->has_segment || cell->control != request.native_batch_control ||
					cell->segment.segment != segment || cell->segment.segment_revision != revision) {
				return ERR_DOES_NOT_EXIST;
			}
		}
		if (segment != request.acknowledged_segment + 1 || request.revision == UINT64_MAX) {
			return ERR_INVALID_DATA;
		}
		request.acknowledged_segment = segment;
		request.native_batch_last_ack_revision = revision;
		request.native_batch_pending_ack = 0;
		++request.revision;
		return OK;
	}

	if (!segment || segment != request.segment.segment || revision != request.segment.segment_revision) {
		return ERR_DOES_NOT_EXIST;
	}
	if (request.capture_inflight || request.effects_pending || request.source_device_lost) {
		return ERR_BUSY;
	}
	if (request.acknowledged_segment == segment) {
		return OK;
	}
	if (request.revision == UINT64_MAX) {
		return ERR_PARAMETER_RANGE_ERROR;
	}
	request.acknowledged_segment = segment;
	++request.revision;
	return OK;
}

bool Registry::production_readback_ready_to_pump(const BufferReadbackSourceCapture &capture) {
	Lock lock(*this);
	if (capture.registry != this || !capture.request_serial) {
		return false;
	}
	const ProductionRequest *target = nullptr;
	RenderingDevice *target_rd = nullptr;
	uint32_t target_att_slot = UINT32_MAX;
	uint32_t target_req_idx = UINT32_MAX;
	if (production_serial_index_lookup_request(*this, capture.request_serial, target_att_slot, target_req_idx) && target_att_slot < RECORD_CAPACITY) {
		ProductionAttachment *attachment = production_attachments[target_att_slot];
		if (attachment && attachment->requests && target_req_idx < attachment->quote.capacity.requests) {
			const auto &candidate = attachment->requests[target_req_idx];
			if (candidate.serial == capture.request_serial && candidate.attachment == attachment) {
				target = &candidate;
				target_rd = attachment->held_device;
			}
		}
	}
	if (!target || !target_rd) {
		return false;
	}
	if (target->control.state != ProductionControlState::OWNER_CONSUMED &&
			target->control.input.kind == ProductionControlKind::RECORD) {
		return false;
	}
	if (!((target->cancelled || target->next_action == target->action_count) &&
				target->acknowledged_segment == target->segment.segment &&
				!target->compute_list_open && !target->draw_list_open &&
				!target->capture_inflight && !target->continuation_inflight)) {
		return false;
	}
	// Do not advance the RD frame while any sibling request on this device has an
	// actively open compute/draw list or an in-flight RT recording call. Idle siblings
	// with closed lists (even mid-plan or with a queued/returned RECORD control) must
	// not starve a completed sibling's readback pump (BUG-120).
	if (const LocalVector<uint32_t> *active_att = production_active_attachment_slots(*this)) {
		for (uint32_t a_slot : *active_att) {
			ProductionAttachment *attachment = production_attachments[a_slot];
			if (!attachment || attachment->held_device != target_rd) {
				continue;
			}
			for (uint32_t i : attachment->active_request_slots) {
				const auto &other = attachment->requests[i];
				if (!other.serial || &other == target) {
					continue;
				}
				if (other.compute_list_open || other.draw_list_open ||
						other.capture_inflight || other.continuation_inflight ||
						(other.control.state == ProductionControlState::EXECUTING &&
								other.control.input.kind == ProductionControlKind::RECORD)) {
					return false;
				}
			}
		}
	}
	return true;
}

Error Registry::production_readback_delivery(BufferReadbackSourceCapture &capture, bool begin) {
	Lock lock(*this);
	ProductionRequest *request = nullptr;
	RenderingDevice *rd = nullptr;
	if (capture.registry != this || !capture.request_serial) {
		return ERR_INVALID_DATA;
	}
	// This is the original Frame's internal RT return, not a public owner
	// request. Its fixed accepted arena and held device survive owner close.
	uint32_t att_slot = UINT32_MAX;
	uint32_t req_idx = UINT32_MAX;
	if (production_serial_index_lookup_request(*this, capture.request_serial, att_slot, req_idx) && att_slot < RECORD_CAPACITY) {
		ProductionAttachment *attachment = production_attachments[att_slot];
		if (attachment && attachment->requests && req_idx < attachment->quote.capacity.requests) {
			auto &candidate = attachment->requests[req_idx];
			if (candidate.serial == capture.request_serial && candidate.attachment == attachment) {
				request = &candidate;
				rd = attachment->held_device;
			}
		}
	}
	if (!request || !rd || rd->render_thread_id != Thread::get_caller_id()) {
		return ERR_UNAUTHORIZED;
	}
	bool original = false;
	if (request->readback_count > 0 && request->readbacks) {
		const uintptr_t cap_addr = reinterpret_cast<uintptr_t>(&capture);
		const uintptr_t base_addr = reinterpret_cast<uintptr_t>(&request->readbacks[0].capture);
		const uintptr_t stride = sizeof(ProductionReadbackCell);
		const uintptr_t max_offset = uintptr_t(request->readback_count - 1) * stride;
		if (cap_addr >= base_addr) {
			const uintptr_t delta = cap_addr - base_addr;
			if (delta <= max_offset && (delta % stride) == 0) {
				const uint32_t idx = uint32_t(delta / stride);
				original = &request->readbacks[idx].capture == &capture && capture.state == &request->readbacks[idx].source;
			}
		}
	}
	if (!original && request->material_qualification_action_count > 0) {
		for (uint32_t i = 0; i < request->action_count; ++i) {
			if (production_material_qualification_owns_readback_capture(request->actions[i], capture)) {
				original = true;
				break;
			}
		}
	}
	if (!original) {
		return ERR_INVALID_DATA;
	}
	if (begin) {
		if (request->capture_inflight == UINT32_MAX || request->revision == UINT64_MAX || (request->capture_inflight && (!rd || rd->render_thread_id != Thread::get_caller_id() || rd->production_recording_request))) {
			return ERR_BUSY;
		}
		++request->capture_inflight;
	} else {
		CRASH_COND(!request->capture_inflight);
		--request->capture_inflight;
		++request->revision;
	}
	return OK;
}

Error Registry::production_readback_delivery_batch_begin(uint64_t p_request_serial, BufferReadbackSourceCapture *const *p_captures, uint32_t p_count, void *&r_request_cookie) {
	r_request_cookie = nullptr;
	if (!p_request_serial || !p_captures || p_count == 0) {
		return ERR_INVALID_DATA;
	}
	Lock lock(*this);
	ProductionRequest *request = nullptr;
	RenderingDevice *rd = nullptr;
	uint32_t att_slot = UINT32_MAX;
	uint32_t req_idx = UINT32_MAX;
	if (production_serial_index_lookup_request(*this, p_request_serial, att_slot, req_idx) && att_slot < RECORD_CAPACITY) {
		ProductionAttachment *attachment = production_attachments[att_slot];
		if (attachment && attachment->requests && req_idx < attachment->quote.capacity.requests) {
			auto &candidate = attachment->requests[req_idx];
			if (candidate.serial == p_request_serial && candidate.attachment == attachment) {
				request = &candidate;
				rd = attachment->held_device;
			}
		}
	}
	if (!request || !rd || rd->render_thread_id != Thread::get_caller_id()) {
		return ERR_UNAUTHORIZED;
	}
	if (request->readback_count == 0 || !request->readbacks) {
		return ERR_INVALID_DATA;
	}
	if (request->capture_inflight == UINT32_MAX || request->revision > UINT64_MAX - uint64_t(p_count) ||
			(request->capture_inflight && (!rd || rd->render_thread_id != Thread::get_caller_id() || rd->production_recording_request))) {
		return ERR_BUSY;
	}
	const uintptr_t base_addr = reinterpret_cast<uintptr_t>(&request->readbacks[0].capture);
	const uintptr_t stride = sizeof(ProductionReadbackCell);
	const uintptr_t max_offset = uintptr_t(request->readback_count - 1) * stride;
	for (uint32_t i = 0; i < p_count; ++i) {
		const BufferReadbackSourceCapture *cap = p_captures[i];
		if (!cap || cap->registry != this || cap->request_serial != p_request_serial) {
			return ERR_INVALID_DATA;
		}
		const uintptr_t cap_addr = reinterpret_cast<uintptr_t>(cap);
		if (cap_addr < base_addr) {
			return ERR_INVALID_DATA;
		}
		const uintptr_t delta = cap_addr - base_addr;
		if (delta > max_offset || (delta % stride) != 0) {
			return ERR_INVALID_DATA;
		}
		const uint32_t idx = uint32_t(delta / stride);
		if (&request->readbacks[idx].capture != cap || cap->state != &request->readbacks[idx].source) {
			return ERR_INVALID_DATA;
		}
	}
	++request->capture_inflight;
	r_request_cookie = request;
	return OK;
}

void Registry::production_readback_delivery_batch_end(void *p_request_cookie, uint32_t p_revision_steps) {
	if (!p_request_cookie) {
		return;
	}
	Lock lock(*this);
	auto *request = static_cast<ProductionRequest *>(p_request_cookie);
	CRASH_COND(!request->capture_inflight);
	--request->capture_inflight;
	request->revision += uint64_t(p_revision_steps);
}

Error Registry::production_close_lists_locked(ProductionRequest &request, RenderingDevice &rd) {
	if (request.draw_list_open) {
		return production_raster_close_locked(request, rd);
	}
	if (!request.compute_list_open) {
		return OK;
	}
	if (request.capture_inflight || rd.render_thread_id != Thread::get_caller_id() || !rd.compute_list.active || rd.draw_list.active || rd.raytracing_list.active || request.revision == UINT64_MAX) {
		return ERR_BUSY;
	}
	++request.capture_inflight;
	production_append_effect_enter_locked(request);
	unlock_mutex_for_call();
	const auto closed = rd._compute_list_end_recorded();
	relock_mutex_after_call();
	CRASH_COND(!request.capture_inflight);
	--request.capture_inflight;
	request.compute_list_open = rd.compute_list.active;
	if (!closed.is_valid() || request.compute_list_open || request.draw_list_open) {
		request.effects_pending = true;
	}
	++request.revision;
	return request.effects_pending ? ERR_BUSY : OK;
}
} // namespace GDExtensionDeviceExit
