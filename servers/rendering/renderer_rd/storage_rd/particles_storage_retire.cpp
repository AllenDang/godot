/**************************************************************************/
/*  particles_storage_retire.cpp                                          */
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

#include "core/io/native_drain_diagnostic.h"
#include "core/os/os.h"
#include "servers/rendering/renderer_rd/storage_rd/external_output_owner.h"
#include "servers/rendering/renderer_rd/storage_rd/external_output_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/particles_decal_bridge_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/particles_mesh_light_sort_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/particles_storage.h"

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>

namespace RendererRD {
Error ParticlesStorage::_external_storage_prepare_owned_prefix(GDExtensionProductionPhysicalContextRefV1 context, RID particle_rid, uint32_t slot_index) {
	Particles *particles = particles_owner.get_or_null(particle_rid);
	if (!particles || !particles->external) {
		return ERR_INVALID_PARAMETER;
	}
	auto &owner = *particles->external;
	if (!owner.device || owner.device != RenderingDevice::get_singleton() || slot_index >= owner.slot_count ||
			(!ExternalOutputConfig::is_instance_profile(owner.config.profile) &&
					owner.config.profile != ExternalOutputConfig::INDEXED_144 &&
					owner.config.profile != ExternalOutputConfig::PARTICLE_LIGHT_64 &&
					owner.config.profile != ExternalOutputConfig::PARTICLE_DECAL_128)) {
		return ERR_UNCONFIGURED;
	}
	auto &slot = owner.slots[slot_index];
	const bool expects_surfaces = owner.config.profile != ExternalOutputConfig::PARTICLE_LIGHT_64 &&
			owner.config.profile != ExternalOutputConfig::PARTICLE_DECAL_128;
	if (slot.state != ExternalOutputOwner::LeaseState::RESERVED || !slot.original_registry || !slot.storage || &slot.storage->device != owner.device ||
			slot.publication_closed || slot.pass_uses_closed || (expects_surfaces ? (!slot.surface_count || !slot.surfaces) : (slot.surface_count != 0 || slot.surfaces != nullptr)) ||
			!_production_output_owner_matches(GDExtensionDeviceExit::ProductionOutputOwnerKind::SLOT, particle_rid, owner.generation, slot_index, slot.lease_serial, slot.original_pin, *owner.device, slot.original_request)) {
		return ERR_UNAUTHORIZED;
	}
	// Idempotently link the already-installed original stable slot. The original
	// source/charge receiver, generation successor join and lease commit are
	// deliberately outside this internal component entry point.
	Error error = slot.original_registry->production_output_owner_bind(slot.original_pin, *owner.device, particle_rid, owner.generation, slot_index, slot.lease_serial);
	if (error != OK) {
		return error;
	}
	if (owner.config.profile == ExternalOutputConfig::INDEXED_144) {
		error = slot.storage->allocate_indexed144_owned(context, slot.original_pin, slot.owned_group, owner.config.capacity, owner.config.motion == ExternalOutputConfig::REQUIRED, slot.surface_count);
	} else if (owner.config.profile == ExternalOutputConfig::PARTICLE_LIGHT_64) {
		error = slot.storage->allocate_light64_owned(context, slot.original_pin, slot.owned_group, owner.config.capacity);
	} else if (owner.config.profile == ExternalOutputConfig::PARTICLE_DECAL_128) {
		using Storage = ExternalOutputStorage;
		Storage &st = *slot.storage;
		if (st.attempted || st.retirement_requested || slot.owned_group) {
			error = ERR_ALREADY_IN_USE;
		} else if (owner.config.capacity > ParticlesDecalBridgeRD::MAX_PARTICLE_DECALS) {
			error = ERR_INVALID_PARAMETER;
		} else {
			uint32_t role_bytes[Storage::RESOURCE_COUNT] = {};
			error = ExternalOutputConfig::checked_buffer_bytes(owner.config.capacity, 128, UINT32_MAX, role_bytes[Storage::CURRENT_RECORDS]);
			if (error == OK) {
				role_bytes[Storage::OUTPUT_META] = 32;
				role_bytes[Storage::GUARD_STATUS] = 32;
				uint64_t planned_total = 0;
				uint32_t res_count = 0;
				for (uint32_t i = 0; i < Storage::RESOURCE_COUNT; ++i) {
					planned_total += role_bytes[i];
					res_count += role_bytes[i] != 0;
				}
				error = st.device._production_output_owned_reserve(context, slot.original_pin, res_count, slot.owned_group);
				if (error == OK) {
					for (uint32_t i = 0; i < Storage::RESOURCE_COUNT; ++i) {
						st.resources[i].bytes = role_bytes[i];
					}
					st.total_bytes = planned_total;
					st.attempted = true;
					uint32_t res_ordinal = 0;
					for (uint32_t i = 0; i < Storage::RESOURCE_COUNT; ++i) {
						if (!st.resources[i].bytes) {
							continue;
						}
						st.creation_error = st.device._production_output_owned_storage_create(
								context, slot.original_pin, slot.owned_group, res_ordinal++, st.resources[i].bytes,
								BitField<RenderingDevice::StorageBufferUsage>(), st.resources[i].rid, st.resources[i].witness);
						if (st.creation_error != OK) {
							if (st.creation_error == ERR_BUSY && res_ordinal == 1 && st.resources[i].rid.is_null()) {
								if (st.device._production_output_owned_rollback(context, slot.original_pin, slot.owned_group) == OK) {
									for (uint32_t j = 0; j < Storage::RESOURCE_COUNT; ++j) {
										st.resources[j].bytes = 0;
									}
									st.total_bytes = 0;
									st.attempted = false;
									st.creation_error = OK;
									error = ERR_BUSY;
									break;
								}
							}
							st.device._production_output_owned_cancel_unbound(slot.original_pin, slot.owned_group);
							error = st.creation_error;
							break;
						}
					}
				}
			}
		}
	} else if (owner.config.profile == ExternalOutputConfig::INSTANCE_64) {
		error = slot.storage->allocate_instance64_owned(context, slot.original_pin, slot.owned_group, owner.config.capacity, slot.surface_count);
	} else {
		error = slot.storage->allocate_instance192_owned(context, slot.original_pin, slot.owned_group, owner.config.capacity, slot.surface_count, slot.allocate_previous_records);
	}
	if (error != OK && slot.storage->attempted) {
		owner.cancel_slot(slot_index);
	}
	return error;
}

Error ParticlesStorage::_external_pipeline_prepare_owned_prefix(GDExtensionProductionPhysicalContextRefV1 context, RID particle_rid, uint32_t slot_index, uint32_t surface_index, ExternalPipelinePreparation &preparation, uint32_t max_resources) {
	Particles *particles = particles_owner.get_or_null(particle_rid);
	if (!particles || !particles->external) {
		return ERR_INVALID_PARAMETER;
	}
	if (!max_resources) {
		return ERR_INVALID_PARAMETER;
	}
	auto &owner = *particles->external;
	if (preparation.owner != &owner || preparation.generation != owner.generation || !preparation.serial ||
			!owner.device || owner.device != RenderingDevice::get_singleton() || slot_index >= owner.slot_count) {
		return ERR_UNCONFIGURED;
	}
	auto &slot = owner.slots[slot_index];
	if (!owner.admits_work() || slot.state != ExternalOutputOwner::LeaseState::RESERVED ||
			!slot.original_registry || !slot.surfaces || surface_index >= slot.surface_count || slot.publication_closed || slot.pass_uses_closed ||
			!_production_output_owner_matches(GDExtensionDeviceExit::ProductionOutputOwnerKind::SLOT, particle_rid, owner.generation, slot_index, slot.lease_serial, slot.original_pin, *owner.device, slot.original_request)) {
		return ERR_UNAUTHORIZED;
	}
	auto &surface = slot.surfaces[surface_index];
	if (!owner.preparation_row_matches(slot_index, surface_index, preparation)) {
		return ERR_UNAUTHORIZED;
	}
	if (surface.preparation || surface.pipeline_owned_group || surface.created_pipeline.is_valid() || surface.pipeline_group_returned ||
			!preparation.source_sealed || preparation.max_resources || preparation.pipeline_pin || preparation.pipeline_original_root || preparation.pipeline_owned_group ||
			preparation.pipeline_context.registry_instance || preparation.pipeline_context.frame_serial || preparation.native_cache_queried ||
			preparation.created_pipeline.is_valid() || preparation.geometry[0].is_active() || preparation.geometry[1].is_active() || preparation.material.is_active()) {
		return ERR_ALREADY_IN_USE;
	}
	// The real Acquire has already linked this exact row's original action
	// owner. Do not re-run the pre-action owner_bind gate. The owned factory
	// authenticates the current physical invocation and original RESERVING
	// action; a later BOUND pin is not a new preparation opportunity.
	const Error error = owner.device->_production_output_owned_reserve(context, slot.original_pin, 1, preparation.pipeline_owned_group);
	if (error != OK) {
		// Reserve refuses before assigning any group. The row is still closed,
		// with no allowance or cached context, and needs no rollback grant.
		return error;
	}
	// Only a successfully retained original group can open the row. There is
	// no failing operation between that reservation and installing its owner.
	surface.preparation = &preparation;
	preparation.max_resources = max_resources;
	preparation.source_sealed = false;
	preparation.pipeline_context = context;
	preparation.pipeline_pin = &slot.original_pin;
	preparation.pipeline_original_root = &preparation.owned_pipeline_root;
	return OK;
}

Error ParticlesStorage::_external_preparation_bank_reserve_owned_prefix(GDExtensionProductionPhysicalContextRefV1 context, RID particle_rid, uint32_t slot_index, uint32_t max_resources) {
	Particles *particles = particles_owner.get_or_null(particle_rid);
	if (!particles || !particles->external || !max_resources) {
		return ERR_INVALID_PARAMETER;
	}
	auto &owner = *particles->external;
	if (!owner.admits_work() || !owner.device || owner.device != RenderingDevice::get_singleton() || slot_index >= owner.slot_count) {
		return ERR_UNCONFIGURED;
	}
	uint32_t material_capacity = max_resources;
	if (owner.generation_config_inline) {
		const Error capacity_error = ExternalOutputOwner::plan_material_disposal_capacity(max_resources, owner.preparation_capacity, material_capacity);
		if (capacity_error != OK) {
			return capacity_error;
		}
	}
	auto &slot = owner.slots[slot_index];
	if (slot.state != ExternalOutputOwner::LeaseState::RESERVED || slot.publication_closed || slot.pass_uses_closed || !slot.preparation_reserved_count ||
			!_production_output_owner_matches(GDExtensionDeviceExit::ProductionOutputOwnerKind::SLOT, particle_rid, owner.generation, slot_index, slot.lease_serial, slot.original_pin, *owner.device, slot.original_request)) {
		return ERR_UNAUTHORIZED;
	}
	uint32_t claimed = 0;
	for (uint32_t i = 0; i < owner.preparation_capacity; ++i) {
		const auto &row = owner.preparation_rows[i];
		if (row.owner != &owner || row.owner_slot != slot_index) {
			continue;
		}
		++claimed;
		if (!owner.preparation_bank_row_matches(slot_index, i, row) || !row.source_sealed || row.max_resources || row.pipeline_scope ||
				row.pipeline_pin || row.pipeline_original_root || row.pipeline_owned_group || row.geometry_reserved_group || row.material_reserved_group || row.transforms_owned_group || row.transforms_uniform_set.is_valid() || row.bank_groups_reserved ||
				row.owned_pipeline_root.is_valid() || row.created_pipeline.is_valid() || row.geometry[0].is_active() || row.geometry[1].is_active() || row.material.is_active()) {
			return ERR_ALREADY_IN_USE;
		}
		if (row.owner_surface != UINT32_MAX ? !owner.preparation_row_matches(slot_index, row.owner_surface, row) : (row.source_geometry || row.source_material.is_valid() || row.source_material_generation)) {
			return ERR_UNAUTHORIZED;
		}
	}
	if (claimed != slot.preparation_reserved_count) {
		return ERR_INVALID_DATA;
	}
	for (uint32_t i = 0; i < owner.preparation_capacity; ++i) {
		auto &row = owner.preparation_rows[i];
		if (row.owner != &owner || row.owner_slot != slot_index) {
			continue;
		}
		if (!owner.preparation_bank_row_matches(slot_index, i, row) || row.pipeline_pin || row.pipeline_owned_group || row.geometry_reserved_group || row.material_reserved_group || row.transforms_owned_group || row.transforms_uniform_set.is_valid() || row.bank_groups_reserved) {
			return ERR_ALREADY_IN_USE;
		}
		// Install stable row custody before the first reservation. Any successful
		// group is an original retained prefix even if a later group refuses.
		row.pipeline_pin = &slot.original_pin;
		row.pipeline_original_root = &row.owned_pipeline_root;
		row.max_resources = max_resources;
		if (row.owner_surface != UINT32_MAX) {
			slot.surfaces[row.owner_surface].preparation = &row;
		}
		Error error = owner.device->_production_output_owned_reserve(context, slot.original_pin, 1, row.pipeline_owned_group);
		if (error == OK) {
			error = owner.device->_production_output_owned_reserve(context, slot.original_pin, max_resources, row.geometry_reserved_group);
		}
		if (error == OK) {
			error = owner.device->_production_output_owned_reserve(context, slot.original_pin, material_capacity, row.material_reserved_group);
		}
		if (error == OK) {
			error = owner.device->_production_output_owned_reserve(context, slot.original_pin, 1, row.transforms_owned_group);
		}
		if (error != OK) {
			// A bank row is still in its reservation prefix here: no group has
			// been bound or sealed yet. Roll back the groups that did succeed so a
			// transient refusal does not leave row custody that makes the next
			// retry look already in use. Keep the original error as the API result.
			for (uint64_t *group : { &row.transforms_owned_group, &row.material_reserved_group,
						 &row.geometry_reserved_group, &row.pipeline_owned_group }) {
				if (*group) {
					const Error rollback = owner.device->_production_output_owned_rollback(context, slot.original_pin, *group);
					if (rollback == OK) {
						*group = 0;
					}
				}
			}
			if (!row.pipeline_owned_group && !row.geometry_reserved_group && !row.material_reserved_group && !row.transforms_owned_group) {
				row.pipeline_pin = nullptr;
				row.pipeline_original_root = nullptr;
				row.max_resources = 0;
				if (row.owner_surface != UINT32_MAX) {
					slot.surfaces[row.owner_surface].preparation = nullptr;
				}
			}
			return error;
		}
		row.bank_groups_reserved = true;
	}
	return OK;
}

Error ParticlesStorage::_external_pipeline_reserve_owned_prefix(GDExtensionProductionPhysicalContextRefV1 context, RID particle_rid, uint32_t slot_index, uint32_t surface_index, ExternalPipelinePreparation &preparation, uint32_t max_resources) {
	Particles *particles = particles_owner.get_or_null(particle_rid);
	if (!particles || !particles->external) {
		return ERR_INVALID_PARAMETER;
	}
	if (!max_resources) {
		return ERR_INVALID_PARAMETER;
	}
	auto &owner = *particles->external;
	if (preparation.owner != &owner || preparation.generation != owner.generation || !preparation.serial ||
			!owner.device || owner.device != RenderingDevice::get_singleton() || slot_index >= owner.slot_count) {
		return ERR_UNCONFIGURED;
	}
	auto &slot = owner.slots[slot_index];
	if (!owner.admits_work() || slot.state != ExternalOutputOwner::LeaseState::RESERVED ||
			!slot.original_registry || !slot.surfaces || surface_index >= slot.surface_count || slot.publication_closed || slot.pass_uses_closed ||
			!_production_output_owner_matches(GDExtensionDeviceExit::ProductionOutputOwnerKind::SLOT, particle_rid, owner.generation, slot_index, slot.lease_serial, slot.original_pin, *owner.device, slot.original_request)) {
		return ERR_UNAUTHORIZED;
	}
	auto &surface = slot.surfaces[surface_index];
	if (!owner.preparation_row_matches(slot_index, surface_index, preparation)) {
		return ERR_UNAUTHORIZED;
	}
	if (surface.preparation || surface.pipeline_owned_group || surface.created_pipeline.is_valid() || surface.pipeline_group_returned ||
			!preparation.source_sealed || preparation.max_resources || preparation.pipeline_pin || preparation.pipeline_original_root || preparation.pipeline_owned_group ||
			preparation.pipeline_context.registry_instance || preparation.pipeline_context.frame_serial || preparation.native_cache_queried ||
			preparation.created_pipeline.is_valid() || preparation.geometry[0].is_active() || preparation.geometry[1].is_active() || preparation.material.is_active()) {
		return ERR_ALREADY_IN_USE;
	}
	// The real Acquire has already linked this exact row's original action
	// owner. Do not re-run the pre-action owner_bind gate. The owned factory
	// authenticates the current physical invocation and original RESERVING
	// action; a later BOUND pin is not a new preparation opportunity.
	const Error error = owner.device->_production_output_owned_reserve(context, slot.original_pin, 1, preparation.pipeline_owned_group);
	if (error != OK) {
		// Reserve refuses before assigning any group. The row is still closed,
		// with no allowance or cached context, and needs no rollback grant.
		return error;
	}
	// Retain custody while the original action is RESERVING. Native preparation
	// later authenticates this closed row through its private continuation scope.
	surface.preparation = &preparation;
	preparation.max_resources = max_resources;
	preparation.source_sealed = true;
	// The original physical context expires on receiver return; retain no copy.
	preparation.pipeline_pin = &slot.original_pin;
	preparation.pipeline_original_root = &preparation.owned_pipeline_root;
	return OK;
}

Error ParticlesStorage::_production_output_preparation_prepare_finish_row(ExternalPipelinePreparation &row) {
	if (!row.owner || !row.max_resources) {
		return ERR_UNAUTHORIZED;
	}
	if (row.finish_complete || row.geometry_adopted) {
		return OK;
	}
	for (auto &geometry : row.geometry) {
		if (geometry.is_active()) {
			const Error prepared = MeshStorage::_native_hold_prepare_tuple_directory(geometry, row.max_resources);
			if (prepared != OK) {
				return prepared;
			}
		}
	}
	return OK;
}

Error ParticlesStorage::_production_output_preparation_finish_locked(GDExtensionDeviceExit::ProductionOutputPreparationScope &scope, RenderingDevice &device, GDExtensionDeviceExit::ProductionRequest &request) {
	if (!scope.registry || !scope.row || scope.device != &device) {
		return ERR_UNAUTHORIZED;
	}
	GDExtensionDeviceExit::ProductionRequest *authenticated = nullptr;
	const Error proof = scope.registry->production_output_preparation_cleanup_matches_locked(scope, device, authenticated);
	if (proof != OK || authenticated != &request) {
		return proof != OK ? proof : ERR_UNAUTHORIZED;
	}
	return _production_output_preparation_finish_row_locked(*scope.row, device, request, scope.root_serial);
}

Error ParticlesStorage::_production_output_preparation_finish_row_locked(ExternalPipelinePreparation &row, RenderingDevice &device, GDExtensionDeviceExit::ProductionRequest &request, uint64_t pin_serial) {
	// Caller owns original Registry lock and either exact retained scope cleanup
	// proof or the authenticated original OBSERVE owner/budget. No NewWork grant.
	if (!row.owner || row.owner_slot >= row.owner->slot_count || !pin_serial || row.pipeline_pin != &row.owner->slots[row.owner_slot].original_pin ||
			row.pipeline_original_root != &row.owned_pipeline_root || !row.pipeline_owned_group || !row.max_resources) {
		return ERR_UNAUTHORIZED;
	}
	if (row.finish_complete) {
		return OK;
	}
	if (!device._thread_safe_.try_lock()) {
		return ERR_BUSY;
	}
	MutexScopeUnlock<Mutex> unlock(device._thread_safe_);
	RD::NativeImmutableHold *geometry[2];
	uint32_t geometry_count = 0;
	RD::NativeImmutableHold *material[1];
	uint32_t material_count = 0;
	if (!row.geometry_adopted) {
		for (uint32_t i = 0; i < 2; ++i) {
			if (row.geometry[i].is_active()) {
				auto *physical = MeshStorage::_native_hold_tuple_transfer_source(row.geometry[i]);
				if (!physical) {
					return ERR_BUSY;
				}
				geometry[geometry_count++] = physical;
			}
		}
	}
	if (!row.material_adopted && row.material.is_active()) {
		auto *physical = MaterialStorage::_native_hold_transfer_source(row.material);
		if (!physical) {
			return ERR_BUSY;
		}
		material[material_count++] = physical;
	}
	// Generated indexed144 geometry shares slot-owned SSBOs, and Instance192 meshes
	// share MeshStorage's global mesh_default_rd_buffers[] with unrelated scene meshes.
	// In both cases the draw group borrows only its own VA/IA dependency closure.
	const auto geometry_disposal_mode = (row.owner->slots[row.owner_slot].generated_indexed_mesh.is_valid() ||
												ExternalOutputConfig::is_instance_profile(row.owner->config.profile))
			? RD::NativeClosureMode::DEPENDENCIES
			: RD::NativeClosureMode::BIDIRECTIONAL;
	const auto material_disposal_mode = (ExternalOutputConfig::is_instance_profile(row.owner->config.profile) || row.owner->config.profile == ExternalOutputConfig::INDEXED_144) ? RD::NativeClosureMode::MATERIAL_DISPOSAL : RD::NativeClosureMode::BIDIRECTIONAL;
	uint32_t material_capacity = row.max_resources;
	Vector<RID> pass_observers;
	const bool bounded_material_observers = row.owner->generation_config_inline && material_disposal_mode == RD::NativeClosureMode::MATERIAL_DISPOSAL;
	if (!row.material_adopted && bounded_material_observers) {
		Error budget_error = ExternalOutputOwner::plan_material_disposal_capacity(row.max_resources, row.owner->preparation_capacity, material_capacity);
		if (budget_error == OK) {
			budget_error = row._material_pass_observers_locked(device, pass_observers);
		}
		if (budget_error != OK) {
			return budget_error;
		}
	}
	const RD::NativeMaterialDisposalBudget budget{ row.max_resources, { pass_observers.ptr(), uint32_t(pass_observers.size()) } };
	const auto *material_budget = bounded_material_observers ? &budget : nullptr;
	uint32_t count = 0;
	// Inventory both complete batches before moving even one physical counter.
	// Each dry inventory restores all its original DISPOSAL_RESERVED cells.
	if (!row.geometry_adopted) {
		const Error inventory = device._production_output_hold_inventory_locked(request, row.geometry_reserved_group, VectorView<RD::NativeImmutableHold *>(geometry, geometry_count), row.max_resources, count, geometry_disposal_mode);
		if (inventory != OK) {
			return inventory;
		}
	}
	if (!row.material_adopted) {
		const Error inventory = device._production_output_hold_inventory_locked(request, row.material_reserved_group, VectorView<RD::NativeImmutableHold *>(material, material_count), material_capacity, count, material_disposal_mode, material_budget);
		if (inventory != OK) {
			return inventory;
		}
	}
	if (!row.geometry_adopted) {
		uint64_t adopted = 0;
		const Error moved = device._production_output_hold_adopt_locked(request, pin_serial, row.geometry_reserved_group, VectorView<RD::NativeImmutableHold *>(geometry, geometry_count), row.max_resources, adopted, geometry_disposal_mode);
		if (moved != OK) {
			return moved;
		}
		row.geometry_adopted = true;
	}
	if (!row.material_adopted) {
		uint64_t adopted = 0;
		const Error moved = device._production_output_hold_adopt_locked(request, pin_serial, row.material_reserved_group, VectorView<RD::NativeImmutableHold *>(material, material_count), material_capacity, adopted, material_disposal_mode, material_budget);
		if (moved != OK) {
			return moved;
		}
		row.material_adopted = true;
	}
	for (uint32_t i = 0; i < 2; ++i) {
		if (row.geometry[i].is_active() && !row.geometry_transferred[i]) {
			const Error captured = MeshStorage::_native_hold_capture_tuple_directory(*row.pipeline_pin, row.geometry_reserved_group, row.geometry[i]);
			if (captured != OK) {
				return captured;
			}
			const Error marked = MeshStorage::_native_hold_mark_transferred(row.geometry[i]);
			if (marked != OK) {
				return marked;
			}
			row.geometry_transferred[i] = true;
		}
	}
	if (row.material.is_active() && !row.material_transferred) {
		const Error marked = MaterialStorage::_native_hold_mark_transferred(row.material);
		if (marked != OK) {
			return marked;
		}
		row.material_transferred = true;
	}
	if (row.transforms_uniform_set.is_valid() && !row.transforms_source_group) {
		const Error sealed = device._production_output_owned_seal_locked(request, pin_serial, row.transforms_owned_group);
		if (sealed != OK) {
			return sealed;
		}
	}
	if (!row.pipeline_sealed) {
		if (row.owned_pipeline_root.is_valid()) {
			const Error sealed = device._production_output_owned_seal_locked(request, pin_serial, row.pipeline_owned_group);
			if (sealed != OK) {
				return sealed;
			}
		}
		row.pipeline_sealed = true;
	}
	row.finish_complete = true;
	row.finish_error = OK;
	if (row.tuple_state != ExternalPipelinePreparation::TupleState::UNSELECTED) {
		row.tuple_state = row.backend_error == OK && row.owned_pipeline_root.is_valid() ? ExternalPipelinePreparation::TupleState::READY : ExternalPipelinePreparation::TupleState::FAILED;
		if (row.owner->preparation_rows && &row >= row.owner->preparation_rows && &row < row.owner->preparation_rows + row.owner->preparation_capacity) {
			const uint32_t row_idx = uint32_t(&row - row.owner->preparation_rows);
			auto &slot = row.owner->slots[row.owner_slot];
			if (row.tuple_state == ExternalPipelinePreparation::TupleState::READY && row.tuple_surface != UINT32_MAX) {
				slot.set_replay_row_index(row.tuple_surface, uint32_t(row.selection.pass), row_idx);
			} else {
				slot.invalidate_replay_row(row_idx);
			}
		}
	}
	return OK;
}

bool ParticlesStorage::_production_output_preparation_matches(RID particle_rid, uint64_t generation, uint32_t slot_index, uint64_t lease_serial, uint32_t surface_index, uint64_t group, const GDExtensionDeviceExit::ProductionOutputPin &pin, RenderingDevice &device, RID *&r_root, ExternalPipelinePreparation *&r_row, const GDExtensionDeviceExit::ProductionOutputPreparationScope *scope, bool cleanup, uint32_t preparation_index) {
	ParticlesStorage *storage = get_singleton();
	if (!storage || !device.native_immutable_is_render_thread()) {
		return false;
	}
	auto *particles = storage->particles_owner.get_or_null(particle_rid);
	if (!particles || !particles->external) {
		return false;
	}
	auto &owner = *particles->external;
	if ((!cleanup && !owner.admits_work()) || owner.device != &device || owner.generation != generation || slot_index >= owner.slot_count) {
		return false;
	}
	auto &slot = owner.slots[slot_index];
	if (slot.lease_serial != lease_serial || &slot.original_pin != &pin || !slot.surfaces || surface_index >= slot.surface_count ||
			slot.state == ExternalOutputOwner::LeaseState::RELEASED || (!cleanup && (slot.pass_uses_closed || slot.state == ExternalOutputOwner::LeaseState::RETIRING))) {
		return false;
	}
	ExternalPipelinePreparation *row = nullptr;
	if (preparation_index == UINT32_MAX) {
		auto &surface = slot.surfaces[surface_index];
		row = surface.preparation_row;
		if (!row || surface.preparation != row || !owner.preparation_row_matches(slot_index, surface_index, *row) ||
				(row->tuple_state != ExternalPipelinePreparation::TupleState::UNSELECTED && row->tuple_surface != surface_index)) {
			return false;
		}
	} else {
		if (!owner.preparation_rows || preparation_index >= owner.preparation_capacity) {
			return false;
		}
		row = &owner.preparation_rows[preparation_index];
		if (!owner.preparation_bank_row_matches(slot_index, preparation_index, *row) || !owner.preparation_source_matches(*row) ||
				(row->tuple_state != ExternalPipelinePreparation::TupleState::UNSELECTED ? row->tuple_surface != surface_index : row->owner_surface != surface_index)) {
			return false;
		}
	}
	if (!group || row->pipeline_owned_group != group || row->pipeline_pin != &pin || row->pipeline_original_root != &row->owned_pipeline_root ||
			!row->max_resources || row->pipeline_scope != scope || (!scope ? !row->source_sealed : (!cleanup && row->source_sealed)) ||
			row->pipeline_context.registry_instance || row->pipeline_context.frame_serial) {
		return false;
	}
	if (!cleanup) {
		const bool packet = slot.state == ExternalOutputOwner::LeaseState::SEALED_RECORDED || slot.state == ExternalOutputOwner::LeaseState::ADOPTED;
		const bool legacy = (slot.state == ExternalOutputOwner::LeaseState::RESERVED || slot.state == ExternalOutputOwner::LeaseState::WRITING) && !slot.publication_closed;
		if (!packet && !legacy) {
			return false;
		}
	}
	r_root = row->pipeline_original_root;
	r_row = row;
	return true;
}

bool ParticlesStorage::_production_output_owner_matches(GDExtensionDeviceExit::ProductionOutputOwnerKind kind, RID particle_rid, uint64_t generation, uint32_t slot, uint64_t lease_serial, const GDExtensionDeviceExit::ProductionOutputPin &pin, RenderingDevice &device, GDExtensionProductionRequestRefV1 request) {
	ParticlesStorage *storage = get_singleton();
	if (!storage || !generation || pin.is_empty()) {
		return false;
	}
	const Particles *particles = storage->particles_owner.get_or_null(particle_rid);
	if (!particles || !particles->external) {
		return false;
	}
	const ExternalOutputOwner &owner = *particles->external;
	if (owner.generation != generation || owner.device != &device || owner.state == ExternalOutputOwner::GenerationState::RELEASED) {
		return false;
	}
	if (kind == GDExtensionDeviceExit::ProductionOutputOwnerKind::GENERATION) {
		return slot == UINT32_MAX && !lease_serial && owner.generation_root_matches(pin) && request.registry_instance && request.handle_serial &&
				owner.generation_request.registry_instance == request.registry_instance && owner.generation_request.handle_serial == request.handle_serial;
	}
	if (kind != GDExtensionDeviceExit::ProductionOutputOwnerKind::SLOT || !lease_serial || slot >= owner.slot_count) {
		return false;
	}
	const auto &actual = owner.slots[slot];
	return request.registry_instance && request.handle_serial && actual.original_request.registry_instance == request.registry_instance && actual.original_request.handle_serial == request.handle_serial && actual.lease_serial == lease_serial && &actual.original_pin == &pin && actual.state != ExternalOutputOwner::LeaseState::EMPTY && actual.state != ExternalOutputOwner::LeaseState::RELEASED;
}

Error ParticlesStorage::_production_output_generation_ready(RID particles, uint64_t generation,
		const GDExtensionDeviceExit::ProductionOutputPin &pin, RenderingDevice &device, GDExtensionProductionRequestRefV1 request,
		uint32_t &unused, uint32_t &returned) {
	if (!_production_output_owner_matches(GDExtensionDeviceExit::ProductionOutputOwnerKind::GENERATION, particles, generation, UINT32_MAX, 0, pin, device, request)) {
		return ERR_UNAUTHORIZED;
	}
	const auto &owner = *get_singleton()->particles_owner.get_or_null(particles)->external;
	if (owner.surface_cells || owner.view_cells || owner.read_cells || owner.generation_meshes || owner.generation_materials || owner.preparation_rows || owner.preparation_capacity || owner.has_generation_selection_custody() || owner.surface_capacity || owner.view_capacity || owner.read_capacity) {
		return ERR_BUSY;
	}
	return owner.generation_returnable(unused, returned);
}

Error ParticlesStorage::_production_output_service(GDExtensionDeviceExit::ProductionOutputOwnerKind p_kind, RID p_particles, uint64_t p_generation, uint32_t p_slot,
		uint64_t p_lease_serial, GDExtensionDeviceExit::ProductionOutputPin &p_pin,
		const GDExtensionProductionServiceBudgetV1 &p_budget, GDExtensionDeviceExit::ProductionServiceUsage &r_usage) {
	ParticlesStorage *storage = get_singleton();
	if (!storage || !p_generation || p_pin.is_empty()) {
		return ERR_INVALID_PARAMETER;
	}
	Particles *particles = storage->particles_owner.get_or_null(p_particles);
	if (!particles || !particles->external) {
		return ERR_DOES_NOT_EXIST;
	}
	auto &owner = *particles->external;
	if (owner.generation != p_generation || !owner.device) {
		return ERR_INVALID_PARAMETER;
	}
	if (owner.has_inflight_preparation()) {
		return ERR_BUSY;
	}
	if (p_kind == GDExtensionDeviceExit::ProductionOutputOwnerKind::GENERATION) {
		if (p_slot != UINT32_MAX || p_lease_serial || !owner.generation_root_matches(p_pin) ||
				!owner.generation_registry->production_output_pin_matches(p_pin, owner.generation_request, *owner.device)) {
			return ERR_UNAUTHORIZED;
		}
		GDExtensionDeviceExit::ProductionDisposalObservation observation;
		Error error = owner.device->_production_output_retire_service(p_pin, 0, p_budget, r_usage, observation);
		if (error != OK) {
			return error;
		}
		uint32_t unused = 0, returned = 0;
		error = owner.generation_returnable(unused, returned);
		if (error != OK) {
			return error;
		}
		if (owner.has_generation_selection_custody()) {
			// One original CPU lease per admitted OBSERVE slice; no physical-return claim.
			if (!p_budget.controls || r_usage.passes >= MIN(p_budget.passes, 64u) ||
					r_usage.receipts >= MIN(p_budget.receipts, 128u) || !p_budget.deadline_micros || OS::get_singleton()->get_ticks_usec() >= p_budget.deadline_micros) {
				return ERR_BUSY;
			}
			if (owner.retained_surface_count) {
				// These source-only holds have never been recorded or transferred.
				// Per-entry derived holds retain all actual later native uses.
				auto &row = owner.generation_materials[owner.retained_surface_count - 1];
				error = MeshStorage::mesh_surface_hold_release(row.geometry_source);
				if (error != OK) {
					return error;
				}
				row.mesh = RID();
				row.native_surface = UINT32_MAX;
				--owner.retained_surface_count;
			} else if (owner.retained_material_count) {
				auto *materials = MaterialStorage::get_singleton();
				if (!materials) {
					return ERR_UNAVAILABLE;
				}
				error = materials->material_selection_release(owner.generation_materials[owner.retained_material_count - 1].lease);
				if (error != OK) {
					return error;
				}
				--owner.retained_material_count;
			} else {
				auto *meshes = MeshStorage::get_singleton();
				if (!meshes) {
					return ERR_UNAVAILABLE;
				}
				error = meshes->mesh_selection_release(owner.generation_meshes[owner.retained_mesh_count - 1].lease);
				if (error != OK) {
					return error;
				}
				--owner.retained_mesh_count;
			}
			++r_usage.passes;
			r_usage.controls = 1;
			return OK;
		}
		if (owner.surface_cells || owner.view_cells || owner.read_cells || owner.generation_meshes || owner.generation_materials || owner.preparation_rows) {
			// Directory destruction is its own charged phase. A one-pass turn
			// retains the generation root and terminal result until a later turn.
			if (r_usage.passes >= MIN(p_budget.passes, 64u) || r_usage.receipts >= MIN(p_budget.receipts, 128u) ||
					OS::get_singleton()->get_ticks_usec() >= p_budget.deadline_micros) {
				return ERR_BUSY;
			}
			error = owner.return_reserved_cells();
			if (error != OK) {
				return error;
			}
			++r_usage.passes;
			r_usage.controls = 1;
			return OK;
		}
		// Root return and unpublished CPU-owner destruction are one admitted
		// terminal phase. Preflight before unlink; no later cursor can find it.
		const bool free_unpublished = owner.generation_selection_unpublished;
		if (free_unpublished && (!p_budget.controls || r_usage.passes >= MIN(p_budget.passes, 64u) || r_usage.receipts >= MIN(p_budget.receipts, 128u) || !p_budget.deadline_micros || OS::get_singleton()->get_ticks_usec() >= p_budget.deadline_micros)) {
			return ERR_BUSY;
		}
		error = owner.generation_registry->production_output_generation_return(p_pin, *owner.device, p_particles, p_generation, p_budget, r_usage);
		if (error != OK) {
			return error;
		}
		owner.state = ExternalOutputOwner::GenerationState::RELEASED;
		if (free_unpublished) {
			storage->particles_free(p_particles);
			return OK;
		}
		// Preserve original ref/serial for correlation; they cannot reissue a pin.
		return OK;
	}
	if (p_kind != GDExtensionDeviceExit::ProductionOutputOwnerKind::SLOT || !p_lease_serial || p_slot >= owner.slot_count) {
		return ERR_INVALID_PARAMETER;
	}
	auto &slot = owner.slots[p_slot];
	if (&p_pin != &slot.original_pin || slot.lease_serial != p_lease_serial || !slot.original_registry ||
			!slot.original_registry->production_output_pin_matches(p_pin, slot.original_request, *owner.device)) {
		return ERR_UNAUTHORIZED;
	}
	GDExtensionDeviceExit::ProductionDisposalObservation observation;
	const uint32_t passes_at_entry = r_usage.passes;
	// Temporary first failed return per authenticated SLOT phase. The selector
	// is only a diagnostic lease, independently joined to original Registry logs.
	auto trace_failure = [&](uint32_t phase, const char *site, Error outcome, uint64_t group = 0,
								 const GDExtensionDeviceExit::ProductionDisposalObservation *native = nullptr, uint32_t witness = UINT32_MAX) {
		if (outcome == OK) {
			return outcome;
		}
		if (outcome == ERR_BUSY && p_budget.passes <= 1 && r_usage.passes > passes_at_entry) {
			return OK;
		}
		const NativeDrainDiagnostic::EnvironmentValue enabled_val("ANGE_TRACE_OUTPUT_RELEASE_BUSY");
		const NativeDrainDiagnostic::EnvironmentValue target_val("ANGE_TRACE_OUTPUT_RETIRE_LEASE");
		const char *enabled = enabled_val.get();
		const char *target = target_val.get();
		if (!enabled || enabled[0] != '1' || !target || target[0] < '0' || target[0] > '9') {
			return outcome;
		}
		const int saved_errno = errno;
		errno = 0;
		char *end = nullptr;
		const auto wanted = std::strtoull(target, &end, 10);
		const bool exact = errno == 0 && *end == '\0';
		errno = saved_errno;
		if (!exact || wanted != slot.lease_serial) {
			return outcome;
		}
		static std::atomic<uint32_t> emitted{ 0 };
		const uint32_t bit = uint32_t(1) << phase;
		if (emitted.fetch_or(bit, std::memory_order_relaxed) & bit) {
			return outcome;
		}
		const auto *preparation = slot.preparation_reserved_count && owner.preparation_rows && slot.retire_preparation_index < owner.preparation_capacity ? &owner.preparation_rows[slot.retire_preparation_index] : nullptr;
		const auto *surface = slot.surfaces && slot.retire_surface < slot.surface_count ? &slot.surfaces[slot.retire_surface] : nullptr;
		const unsigned preparation_flags = preparation ? unsigned(preparation->finish_complete) | (unsigned(preparation->geometry_adopted) << 1) | (unsigned(preparation->material_adopted) << 2) | (unsigned(preparation->material_transferred) << 3) | (unsigned(preparation->geometry_transferred[0]) << 4) | (unsigned(preparation->geometry_transferred[1]) << 5) : 0;
		const unsigned surface_flags = surface ? unsigned(surface->geometry_transferred) | (unsigned(surface->material_transferred) << 1) | (unsigned(surface->geometry_directory_returned) << 2) | (unsigned(surface->geometry_metadata_returned) << 3) | (unsigned(surface->material_metadata_returned) << 4) | (unsigned(surface->geometry_group_returned) << 5) | (unsigned(surface->material_group_returned) << 6) : 0;
		std::fprintf(stderr, "[OUTPUT-SLOT-RETIRE-RETURN] site=%s error=%d registry=%llu request=%llu generation=%llu slot=%u lease=%llu state=%u publication_closed=%u pass_uses_closed=%u cached_original_revision=%llu read_cursor=%u preparation_cursor=%u preparation_reserved=%u preparation_selected=%u surface_cursor=%u surface_count=%u resource_cursor=%u consumed_borrow=%llu proof_requested=%u color_read=%llu color_cell=%u current_group=%llu guard_group=%llu storage_group=%llu storage=%u preparation=%u tuple_state=%u preparation_flags=%u transforms_group=%llu pipeline_group=%llu geometry_group=%llu material_group=%llu surface=%u surface_flags=%u witness=%u usage_controls=%u usage_receipts=%u usage_passes=%u budget_controls=%u budget_receipts=%u budget_passes=%u native_local=%u native_held=%u native_queued=%u native_physical_returned=%u native_borrowed_detached=%u native_uncreated=%u native_owner_returned=%u native_unknown=%u native_dropped=%u native_settled=%u\n",
				site,
				int(outcome),
				(unsigned long long)slot.original_request.registry_instance,
				(unsigned long long)slot.original_request.handle_serial,
				(unsigned long long)p_generation,
				p_slot,
				(unsigned long long)slot.lease_serial,
				unsigned(slot.state),
				unsigned(slot.publication_closed),
				unsigned(slot.pass_uses_closed),
				(unsigned long long)slot.original_revision,
				slot.read_settle_cursor,
				slot.retire_preparation_index,
				slot.preparation_reserved_count,
				slot.preparation_selected_count,
				slot.retire_surface,
				slot.surface_count,
				slot.retire_resource,
				(unsigned long long)slot.consumed_borrow_serial,
				unsigned(slot.consumed_proof_requested),
				(unsigned long long)slot.native_color_read_serial,
				slot.native_color_read_cell,
				(unsigned long long)group,
				(unsigned long long)slot.guard_owned_group,
				(unsigned long long)slot.owned_group,
				unsigned(slot.storage != nullptr),
				unsigned(preparation != nullptr),
				preparation ? unsigned(preparation->tuple_state) : UINT32_MAX,
				preparation_flags,
				(unsigned long long)(preparation ? preparation->transforms_owned_group : 0),
				(unsigned long long)(preparation ? preparation->pipeline_owned_group : 0),
				(unsigned long long)(preparation ? preparation->geometry_reserved_group : 0),
				(unsigned long long)(preparation ? preparation->material_reserved_group : 0),
				unsigned(surface != nullptr),
				surface_flags,
				witness,
				r_usage.controls,
				r_usage.receipts,
				r_usage.passes,
				p_budget.controls,
				p_budget.receipts,
				p_budget.passes,
				unsigned(native != nullptr),
				native ? native->held : 0,
				native ? native->queued : 0,
				native ? native->physical_returned : 0,
				native ? native->borrowed_detached : 0,
				native ? native->uncreated : 0,
				native ? native->owner_returned : 0,
				native ? native->unknown : 0,
				unsigned(native && native->dropped),
				unsigned(native && native->settled));
		std::fflush(stderr);
		return outcome;
	};
	// Exact original control/budget/usage identity and original complete-source
	// facts are authenticated before logical history or physical metadata changes.
	Error error = owner.device->_production_output_retire_service(p_pin, 0, p_budget, r_usage, observation);
	if (error != OK) {
		return trace_failure(0, "group0.L643", error, 0, &observation);
	}
	// Polling already ran in this original OBSERVE. Settle paid read cells
	// before their own custody edge can block physical slot retirement.
	error = slot.original_registry->production_output_reads_settle(owner, p_slot, p_budget, r_usage);
	if (error != OK) {
		return trace_failure(1, "read_settle.L649", error);
	}
	// A V2 proof reservation with no exported borrow belongs to original
	// cancel/release cleanup. Settle it before its own ViewCell can block the
	// normal custody gate. One bounded metadata phase, no native-use return.
	if (slot.state == ExternalOutputOwner::LeaseState::RETIRING && slot.publication_closed && slot.pass_uses_closed &&
			!slot.consumed_borrow_serial && !slot.consumed_proof_view.is_empty()) {
		if (!p_budget.controls || r_usage.passes >= MIN(p_budget.passes, 64u) ||
				r_usage.receipts >= MIN(p_budget.receipts, 128u) || !p_budget.deadline_micros ||
				OS::get_singleton()->get_ticks_usec() >= p_budget.deadline_micros) {
			return trace_failure(2, "proof.L658", ERR_BUSY);
		}
		error = owner.view_return(slot.consumed_proof_view);
		if (error != OK) {
			return trace_failure(2, "proof.L660", error);
		}
		++r_usage.passes;
		r_usage.controls = 1;
	}
	// The sealed packet remains live. Its exact preflight and read-cell
	// settlement above complete OBSERVE while the original pin stays held.
	if (slot.state == ExternalOutputOwner::LeaseState::SEALED_RECORDED ||
			slot.state == ExternalOutputOwner::LeaseState::ADOPTED ||
			slot.state == ExternalOutputOwner::LeaseState::EMPTY_OR_FAULT_PACKET) {
		return OK;
	}
	if (slot.state != ExternalOutputOwner::LeaseState::RETIRING || !slot.publication_closed ||
			!slot.pass_uses_closed || owner.slot_has_custody(p_slot)) {
		return trace_failure(3, "custody.L674", ERR_BUSY);
	}
	if (owner.device && owner.device == RenderingDevice::get_singleton() && owner.device->native_immutable_is_render_thread()) {
		owner.device->production_output_fast_refresh.remove_owner(&owner, p_slot);
		slot.release_fast_refresh_resources(owner.device);
		storage->flush_deferred_fast_refresh_guard_sets(owner.device, &owner, p_slot, false);
		if (storage->mesh_light_sort_rd) {
			storage->mesh_light_sort_rd->unregister_external_light_slot(p_particles.get_id(), p_generation, p_slot);
		}
		if (ParticlesDecalBridgeRD *decal_bridge = storage->peek_decal_bridge_rd()) {
			decal_bridge->unregister_external_decal_slot(p_particles.get_id(), p_generation, p_slot);
		}
		storage->reregister_fallback_external_slot_if_live(p_particles, owner);
	}
	auto spend = [&]() {
		if (r_usage.passes >= MIN(p_budget.passes, 64u) || r_usage.receipts >= MIN(p_budget.receipts, 128u) ||
				OS::get_singleton()->get_ticks_usec() >= p_budget.deadline_micros) {
			return false;
		}
		++r_usage.passes;
		r_usage.controls = 1;
		return true;
	};
	bool cleared_history_view = false;
	for (uint32_t i = 0; i < owner.config.max_views; ++i) {
		if (owner.views[i].history_slot == p_slot) {
			if (!owner.views[i].closed && (!slot.publication_closed || !slot.pass_uses_closed)) {
				return trace_failure(4, "history.L688", ERR_BUSY);
			}
			if (!cleared_history_view) {
				if (!spend()) {
					return trace_failure(4, "history.L688", ERR_BUSY);
				}
				cleared_history_view = true;
			}
			// Closing the view removes a future logical reference only. Native
			// groups and old payload storage remain pinned below until returned.
			owner.views[i].history_slot = UINT32_MAX;
		}
	}
	while (slot.preparation_reserved_count) {
		while (slot.retire_preparation_index < owner.preparation_capacity) {
			auto &row = owner.preparation_rows[slot.retire_preparation_index];
			if (row.owner == &owner && row.owner_slot == p_slot) {
				break;
			}
			++slot.retire_preparation_index;
		}
		if (slot.retire_preparation_index >= owner.preparation_capacity) {
			return trace_failure(5, "preparation.L705", ERR_INVALID_DATA);
		}
		auto &row = owner.preparation_rows[slot.retire_preparation_index];
		if (!owner.preparation_bank_row_matches(p_slot, slot.retire_preparation_index, row) || row.pipeline_scope || !row.source_sealed) {
			return trace_failure(5, "preparation.L709", ERR_INVALID_DATA);
		}
		// Retry retained mandatory capture before groups or wrappers can return.
		if (!row.finish_complete && (row.tuple_state != ExternalPipelinePreparation::TupleState::UNSELECTED || row.owned_pipeline_root.is_valid() || row.geometry[0].is_active() || row.geometry[1].is_active() || row.material.is_active())) {
			auto *original = owner.preparation_request(p_slot);
			if (!original || !spend()) {
				return trace_failure(5, "preparation.L715", ERR_BUSY);
			}
			row.finish_error = _production_output_preparation_prepare_finish_row(row);
			if (row.finish_error != OK) {
				return trace_failure(5, "preparation.L719", row.finish_error);
			}
			{
				GDExtensionDeviceExit::Registry::Lock lock(*slot.original_registry);
				row.finish_error = _production_output_preparation_finish_row_locked(row, *owner.device, *original, owner.preparation_pin_serial(p_slot));
			}
			if (row.finish_error != OK) {
				return trace_failure(5, "preparation.L723", row.finish_error);
			}
		}
		if (row.transforms_owned_group) {
			error = owner.device->_production_output_retire_service(p_pin, row.transforms_owned_group, p_budget, r_usage, observation);
			if (error != OK) {
				return trace_failure(5, "preparation.L732", error, row.transforms_owned_group, &observation);
			}
			row.transforms_owned_group = 0;
			row.transforms_source_group = 0;
			row.transforms_set_format = 0;
			row.transforms_source_count = 0;
			for (uint32_t bi = 0; bi < 3; ++bi) {
				row.transforms_source_buffers[bi] = RID();
			}
			row.transforms_uniform_set = RID();
			row.transforms_uniform_witness = NativeDisposalWitness();
		}
		if (row.pipeline_owned_group) {
			const uint32_t before = r_usage.passes;
			error = owner.device->_production_output_retire_service(p_pin, row.pipeline_owned_group, p_budget, r_usage, observation);
			if (error == OK) {
				row.pipeline_owned_group = 0;
				row.owned_pipeline_root = RID();
				row.created_pipeline = RID();
			} else if (error != ERR_BUSY || r_usage.passes != before) {
				return trace_failure(5, "preparation.L744", error, row.pipeline_owned_group, &observation);
			}
			// A waiting owned pipeline allows its original borrowed groups to
			// progress below without a second budget or a hidden owner sweep.
		}

		// Detached directory owners must mark their complete original roots (or
		// return their shared metadata share) before the common G group releases.
		for (auto &geometry : row.geometry) {
			while (geometry.is_active()) {
				const uint32_t before_prep = r_usage.passes;
				error = MeshStorage::_native_hold_prepare_tuple_directory_return(p_pin, geometry, p_budget, r_usage);
				if (error == OK) {
					break;
				}
				if (error == ERR_BUSY && r_usage.passes != before_prep) {
					continue;
				}
				return trace_failure(5, "preparation.L756", error);
			}
		}
		for (uint64_t *group : { &row.geometry_reserved_group, &row.material_reserved_group }) {
			if (*group) {
				error = owner.device->_production_output_retire_service(p_pin, *group, p_budget, r_usage, observation);
				if (error != OK) {
					return trace_failure(5, "preparation.L766", error, *group, &observation);
				}
				*group = 0;
			}
		}
		for (uint32_t i = 0; i < 2; ++i) {
			while (row.geometry[i].is_active()) {
				if (!row.geometry_adopted || !row.geometry_transferred[i]) {
					return trace_failure(5, "preparation.L772", ERR_BUSY);
				}
				if (!row.geometry_metadata_returned[i] && row.geometry[i].has_retirement_directory()) {
					// The original directory service charges its own bounded pass.
					error = MeshStorage::_native_hold_return_directory(p_pin, row.geometry[i], p_budget, r_usage);
					if (error != OK) {
						return trace_failure(5, "preparation.L776", error);
					}
					continue;
				}
				if (!spend()) {
					return trace_failure(5, "preparation.L779", ERR_BUSY);
				}
				if (!row.geometry_metadata_returned[i]) {
					error = MeshStorage::_native_hold_begin_return(row.geometry[i]);
					if (error != OK) {
						return trace_failure(5, "preparation.L786", error);
					}
					row.geometry_metadata_returned[i] = true;
				}
				error = MeshStorage::_native_hold_finish_return(row.geometry[i]);
				if (error != OK) {
					return trace_failure(5, "preparation.L788", error);
				}
			}
		}
		if (row.material.is_active()) {
			if (!row.material_adopted || !row.material_transferred || !spend()) {
				return trace_failure(5, "preparation.L793", ERR_BUSY);
			}
			if (!row.material_metadata_returned) {
				error = MaterialStorage::_native_hold_begin_return(row.material);
				if (error != OK) {
					return trace_failure(5, "preparation.L800", error);
				}
				row.material_metadata_returned = true;
			}
			error = MaterialStorage::_native_hold_finish_return(row.material);
			if (error != OK) {
				return trace_failure(5, "preparation.L802", error);
			}
		}
		if (row.pipeline_owned_group || !spend()) {
			return trace_failure(5, "preparation.L805", ERR_BUSY);
		}
		if (row.owned_pipeline_root.is_valid()) {
			return trace_failure(5, "preparation.L808", ERR_INVALID_DATA);
		}
		row.pipeline_pin = nullptr;
		row.pipeline_original_root = nullptr;
		row.created_pipeline = RID();
		if (row.owner_surface != UINT32_MAX) {
			slot.surfaces[row.owner_surface].preparation = nullptr;
		}
		error = owner.return_preparation_bank_row(p_slot, slot.retire_preparation_index);
		if (error != OK) {
			return trace_failure(5, "preparation.L820", error);
		}
		++slot.retire_preparation_index;
	}
	while (slot.retire_surface < slot.surface_count) {
		if (!slot.surfaces) {
			return trace_failure(6, "surface.L824", ERR_INVALID_DATA);
		}
		auto &surface = slot.surfaces[slot.retire_surface];
		if (surface.pipeline_owned_group) {
			const uint32_t before = r_usage.passes;
			error = owner.device->_production_output_retire_service(p_pin, surface.pipeline_owned_group, p_budget, r_usage, observation);
			if (error == OK) {
				surface.pipeline_owned_group = 0;
				surface.created_pipeline = RID();
				surface.pipeline_group_returned = true;
			} else if (error != ERR_BUSY || r_usage.passes != before) {
				return trace_failure(6, "surface.L837", error, surface.pipeline_owned_group, &observation);
			}
			// The owned group must start release before its material borrow.
			// Once waiting, allow the original borrow group below to release;
			// neither gets an extra budget or a hidden maintenance sweep.
		}
		if (surface.created_pipeline.is_valid() && !surface.pipeline_owned_group) {
			return trace_failure(6, "surface.L844", ERR_INVALID_DATA);
		}
		if (!surface.geometry.is_active() && (surface.geometry_group || surface.geometry.has_retirement_directory())) {
			return trace_failure(6, "surface.L847", ERR_INVALID_DATA);
		}
		if (surface.geometry.is_active()) {
			if (!surface.geometry_transferred) {
				if (slot.generated_indexed_mesh.is_valid()) {
					auto *meshes = MeshStorage::get_singleton();
					if (!meshes || !meshes->_mesh_generated_source_matches(slot.generated_indexed_mesh, slot.retire_surface, surface.geometry)) {
						return trace_failure(6, "surface.L854", ERR_INVALID_DATA);
					}
					if (!spend()) {
						return trace_failure(6, "surface.L857", ERR_BUSY);
					}
					error = MeshStorage::mesh_surface_hold_release(surface.geometry);
					if (error != OK) {
						return trace_failure(6, "surface.L859", error);
					}
				} else {
					// Missing original capture/transfer prefix cannot be inferred
					// from a live wrapper. Retain it for original prefix recovery.
					return trace_failure(6, "surface.L863", ERR_BUSY);
				}
			} else {
				if (surface.geometry_group) {
					error = owner.device->_production_output_retire_service(p_pin, surface.geometry_group, p_budget, r_usage, observation);
					if (error != OK) {
						return trace_failure(6, "surface.L871", error, surface.geometry_group, &observation);
					}
					surface.geometry_group = 0;
					surface.geometry_group_returned = true;
				}
				if (!surface.geometry_group_returned) {
					return trace_failure(6, "surface.L874", ERR_INVALID_DATA);
				}
				if (surface.geometry.is_transferred_live_snapshot()) {
					// The original group has observed actual use closure and returned
					// this native reference. Still-live borrowed objects can report
					// borrowed_detached; they remain owned by MeshStorage. No complete
					// Surface retirement directory was captured or is being claimed.
					if (surface.geometry.has_retirement_directory()) {
						return trace_failure(6, "surface.L882", ERR_INVALID_DATA);
					}
					if (!spend()) {
						return trace_failure(6, "surface.L885", ERR_BUSY);
					}
					error = MeshStorage::_native_hold_finish_return(surface.geometry);
					if (error != OK) {
						return trace_failure(6, "surface.L887", error);
					}
				} else {
					while (!surface.geometry_directory_returned) {
						if (!surface.geometry.has_retirement_directory()) {
							return trace_failure(6, "surface.L891", ERR_INVALID_DATA);
						}
						const uint32_t before = r_usage.passes;
						error = MeshStorage::_native_hold_return_directory(p_pin, surface.geometry, p_budget, r_usage);
						if (error == OK) {
							surface.geometry_directory_returned = true;
							break;
						}
						if (error != ERR_BUSY || r_usage.passes != before) {
							return trace_failure(6, "surface.L900", error);
						}
						bool marked = false;
						error = MeshStorage::_native_hold_mark_next_retirement_root(p_pin, surface.geometry, p_budget, r_usage, marked);
						if (error != OK) {
							return trace_failure(6, "surface.L903", error);
						}
					}
					if (!spend()) {
						return trace_failure(6, "surface.L906", ERR_BUSY);
					}
					if (!surface.geometry_metadata_returned) {
						error = MeshStorage::_native_hold_begin_return(surface.geometry);
						if (error != OK) {
							return trace_failure(6, "surface.L913", error);
						}
						surface.geometry_metadata_returned = true;
					}
					error = MeshStorage::_native_hold_finish_return(surface.geometry);
					if (error != OK) {
						return trace_failure(6, "surface.L915", error);
					}
				}
			}
		}
		if (!surface.material.is_active() && surface.material_group) {
			return trace_failure(6, "surface.L918", ERR_INVALID_DATA);
		}
		if (surface.material.is_active()) {
			if (!surface.material_transferred) {
				return trace_failure(6, "surface.L922", ERR_BUSY);
			}
			if (surface.material_group) {
				error = owner.device->_production_output_retire_service(p_pin, surface.material_group, p_budget, r_usage, observation);
				if (error != OK) {
					return trace_failure(6, "surface.L930", error, surface.material_group, &observation);
				}
				surface.material_group = 0;
				surface.material_group_returned = true;
			}
			if (!surface.material_group_returned) {
				return trace_failure(6, "surface.L933", ERR_INVALID_DATA);
			}
			if (!spend()) {
				return trace_failure(6, "surface.L936", ERR_BUSY);
			}
			if (!surface.material_metadata_returned) {
				error = MaterialStorage::_native_hold_begin_return(surface.material);
				if (error != OK) {
					return trace_failure(6, "surface.L943", error);
				}
				surface.material_metadata_returned = true;
			}
			error = MaterialStorage::_native_hold_finish_return(surface.material);
			if (error != OK) {
				return trace_failure(6, "surface.L945", error);
			}
		}
		if (surface.pipeline_owned_group) {
			return trace_failure(6, "surface.L948", ERR_BUSY); // Preserve this pass for original native progress.
		}
		if (surface.preparation) {
			const auto &row = *surface.preparation;
			if (row.owner != &owner || row.generation != owner.generation || row.pipeline_pin != &slot.original_pin || row.pipeline_original_root != &surface.created_pipeline) {
				return trace_failure(6, "surface.L953", ERR_INVALID_DATA);
			}
			if (row.geometry[0].is_active() || row.geometry[1].is_active() || row.material.is_active()) {
				return trace_failure(6, "surface.L956", ERR_BUSY); // Original capture/return of the row's other prefixes is still required.
			}
		}
		if (!spend()) {
			return trace_failure(6, "surface.L960", ERR_BUSY);
		}
		if (surface.preparation) {
			auto &row = *surface.preparation;
			row.pipeline_pin = nullptr;
			row.pipeline_original_root = nullptr;
			row.pipeline_owned_group = 0;
			row.pipeline_context = {};
			row.created_pipeline = RID();
			row.source_sealed = true;
			surface.preparation = nullptr;
		}
		error = owner.return_preparation_row(p_slot, slot.retire_surface);
		if (error != OK) {
			return trace_failure(6, "surface.L974", error);
		}
		++slot.retire_surface;
	}
	if (slot.surfaces) {
		if (!spend()) {
			return trace_failure(6, "surface.L981", ERR_BUSY);
		}
		if (slot.surfaces_placement) {
			for (uint32_t i = 0; i < slot.surface_count; ++i) {
				slot.surfaces[i].~SurfaceBinding();
			}
		} else {
			memdelete_arr(slot.surfaces);
		}
		slot.surfaces = nullptr;
		slot.surface_count = slot.retire_surface = 0;
	}
	if (slot.generated_indexed_mesh.is_valid()) {
		auto *meshes = MeshStorage::get_singleton();
		if (!meshes) {
			return trace_failure(6, "surface.L997", ERR_UNCONFIGURED);
		}
		if (!spend()) {
			return trace_failure(6, "surface.L1000", ERR_BUSY);
		}
		meshes->mesh_free(slot.generated_indexed_mesh);
		slot.generated_indexed_mesh = RID();
	}
	if (slot.generated_index_array.is_valid()) {
		if (!owner.device) {
			return trace_failure(6, "surface.L1005", ERR_UNCONFIGURED);
		}
		if (!spend()) {
			return trace_failure(6, "surface.L1008", ERR_BUSY);
		}
		owner.device->free_rid(slot.generated_index_array);
		slot.generated_index_array = RID();
	}
	if (slot.guard_owned_group) {
		if (slot.original_pin.is_empty()) {
			return trace_failure(7, "guard_SET.L1008", ERR_INVALID_DATA);
		}
		// Guard uniform sets retain the exact original disposal group;
		// the storage group follows after all dependent sets have returned.
		// Retire before clearing any witness/slot fields so retries preserve
		// the native prefix and provenance.
		error = owner.device->_production_output_retire_service(p_pin, slot.guard_owned_group, p_budget, r_usage, observation);
		if (error != OK) {
			return trace_failure(7, "guard_SET.L1016", error, slot.guard_owned_group, &observation);
		}
		slot.guard_owned_group = 0;
		for (uint32_t mode = 0; mode < ExternalOutputOwner::GUARD_MODE_CAPACITY; ++mode) {
			slot.guard_uniform_sets[mode] = RID();
			slot.guard_uniform_witnesses[mode] = NativeDisposalWitness();
		}
		slot.guard_resources_ready = false;
		slot.guard_proof_payload = nullptr;
		slot.guard_proof_bytes = 0;
	}
	if (slot.owned_group) {
		// Before dropping an owned group, every real storage RID must belong
		// to that exact original group. Primitive RID equality is insufficient.
		if (slot.output_membership_group && slot.output_membership_group != slot.owned_group) {
			return trace_failure(8, "storage.L1032", ERR_INVALID_DATA);
		}
		if (slot.storage && !slot.output_membership_group) {
			for (uint32_t i = 0; i < ExternalOutputStorage::RESOURCE_COUNT; ++i) {
				const RID rid = slot.storage->resources[i].rid;
				if (rid.is_valid() && !owner.device->_production_output_owned_storage_contains(p_pin, slot.owned_group, rid)) {
					return trace_failure(8, "storage.L1038", ERR_INVALID_DATA);
				}
			}
			slot.output_membership_group = slot.owned_group;
		}
		error = owner.device->_production_output_retire_service(p_pin, slot.owned_group, p_budget, r_usage, observation);
		if (error != OK) {
			return trace_failure(8, "storage.L1057", error, slot.owned_group, &observation);
		}
		slot.owned_group = 0;
		// The returning typed role-6 owner frees its dependent index array.
		slot.generated_index_array = RID();
		slot.output_group_returned = true;
		if (slot.storage) {
			slot.storage->retirement_requested = true;
		}
	}
	if (slot.storage) {
		if (!slot.output_group_returned || !slot.storage->retirement_requested || slot.storage->unknown) {
			return trace_failure(9, "witness.L1061", ERR_INVALID_DATA);
		}
		while (slot.retire_resource < ExternalOutputStorage::RESOURCE_COUNT) {
			const auto &resource = slot.storage->resources[slot.retire_resource];
			if (resource.rid.is_valid()) {
				if (OS::get_singleton()->get_ticks_usec() >= p_budget.deadline_micros) {
					return trace_failure(9, "witness.L1067", ERR_BUSY);
				}
				NativeDisposalWitness::Report report;
				error = owner.device->_native_disposal_observe(resource.witness, report);
				if (report.state == NativeDisposalWitness::State::UNKNOWN) {
					if (!spend()) {
						return trace_failure(9, "witness.L1073", ERR_BUSY, 0, nullptr, uint32_t(report.state));
					}
					slot.storage->unknown = true;
					return trace_failure(9, "witness.L1076", error == OK ? ERR_INVALID_DATA : error, 0, nullptr, uint32_t(report.state));
				}
				if (error != OK) {
					return trace_failure(9, "witness.L1079", error, 0, nullptr, uint32_t(report.state));
				}
				if (report.state != NativeDisposalWitness::State::RETURNED) {
					return trace_failure(9, "witness.L1082", ERR_BUSY, 0, nullptr, uint32_t(report.state)); // Preserve budget for original native cursor.
				}
				if (!spend()) {
					return trace_failure(9, "witness.L1086", ERR_BUSY);
				}
				++r_usage.receipts;
				++slot.physical_returned;
			}
			++slot.retire_resource;
		}
		if (!spend()) {
			return trace_failure(8, "storage.L1096", ERR_BUSY);
		}
		// Each exact original witness was observed physically returned above.
		// No ordinary disposal cursor or speculative free is used here.
		if (slot.storage_placement) {
			slot.storage->~ExternalOutputStorage();
		} else {
			delete slot.storage;
		}
		slot.storage = nullptr;
	}
	if (!spend()) {
		return trace_failure(10, "final_unpin.L1109", ERR_BUSY);
	}
	// Registry independently blocks any original groups still pending. E05
	// source/result acknowledgment remains its original owner responsibility.
	error = owner.return_slot_pin(p_slot);
	if (error != OK) {
		return trace_failure(10, "final_unpin.L1115", error);
	}
	// The older slot-only component path has no installed generation root and
	// never emits a terminal generation result/public Poll grant. A real root
	// keeps the owner alive for its own subsequent OBSERVE turn.
	if (owner.generation_pin.is_empty() && !owner.generation_registry && !owner.generation_root_serial &&
			!owner.generation_request.registry_instance && !owner.generation_request.handle_serial &&
			(owner.state == ExternalOutputOwner::GenerationState::WITHDRAWING ||
					owner.state == ExternalOutputOwner::GenerationState::RETIRING ||
					owner.state == ExternalOutputOwner::GenerationState::FAULTED_RETIRING) &&
			!owner.has_live_slots()) {
		// This is original native owner closure only; G still retains its E05
		// source obligations and cannot infer its own acknowledgment here.
		error = owner.return_reserved_cells();
		if (error != OK) {
			return error;
		}
		owner.state = ExternalOutputOwner::GenerationState::RELEASED;
	}
	return OK;
}
} // namespace RendererRD
