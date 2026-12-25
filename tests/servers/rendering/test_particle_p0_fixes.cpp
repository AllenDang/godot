/**************************************************************************/
/*  test_particle_p0_fixes.cpp                                            */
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

#include "tests/test_macros.h"

TEST_FORCE_LINK(test_particle_p0_fixes)

#ifdef RD_ENABLED

#include "core/extension/gdextension_library_exit_guard.h"
#include "servers/rendering/renderer_rd/storage_rd/external_output_owner.h"
#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/particles_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/texture_storage.h"
#include "servers/rendering/rendering_device.h"

#include <cstring>

namespace RendererRD {

class TestParticleP0OwnerAccess {
	static PackedByteArray make_tag_bytes(uint8_t p_fill) {
		PackedByteArray bytes;
		bytes.resize(32);
		memset(bytes.ptrw(), p_fill, 32);
		return bytes;
	}

public:
	static void run_view_epoch_transition_test() {
		ExternalOutputConfig cfg;
		cfg.profile = ExternalOutputConfig::INSTANCE_192;
		cfg.capacity = 4;
		cfg.max_views = 2;
		cfg.max_inflight = 2;
		cfg.pass_mask = ExternalOutputConfig::PASS_OPAQUE;
		cfg.motion = ExternalOutputConfig::DISABLED;
		cfg.producer_tag = make_tag_bytes(0x11);
		cfg.device_tag = make_tag_bytes(0x22);
		cfg.layout_digest = make_tag_bytes(0x33);
		cfg.mapping_digest = make_tag_bytes(0x44);
		cfg.numeric_profile_digest = make_tag_bytes(0x55);

		ExternalOutputOwner owner(cfg, 1);
		owner.state = ExternalOutputOwner::GenerationState::ACTIVE;
		owner.views[0].occupied = true;
		owner.views[0].closed = false;
		owner.views[0].tag = make_tag_bytes(0xAA);
		owner.views[0].epoch = 5;
		owner.views[0].last_present = 10;
		owner.views[0].history_slot = 0;

		owner.slots[0].state = ExternalOutputOwner::LeaseState::ADOPTED;
		owner.slots[0].request.view_epoch = 5;
		owner.slots[0].request.common.generation = 1;
		owner.slots[0].request.common.present_seq = 10;
		owner.slots[0].request.common.output_tag = make_tag_bytes(0xB0);

		owner.slots[1].state = ExternalOutputOwner::LeaseState::SEALED_RECORDED;
		owner.slots[1].request.view_epoch = 5;
		owner.slots[1].request.common.generation = 1;
		owner.slots[1].request.common.present_seq = 9;
		owner.slots[1].request.common.output_tag = make_tag_bytes(0xB1);

		ExternalOutputRequest req;
		req.common.generation = 1;
		req.common.view_tag = make_tag_bytes(0xAA);
		req.common.output_tag = make_tag_bytes(0xC0);
		req.common.present_seq = 11;
		req.pass_mask = ExternalOutputConfig::PASS_OPAQUE;
		req.layout_digest = make_tag_bytes(0x33);
		req.mapping_digest = make_tag_bytes(0x44);

		uint32_t out_view = UINT32_MAX;
		uint32_t out_slot = UINT32_MAX;

		// 1. Regressing view_epoch must be rejected with ERR_INVALID_DATA without mutating old slots.
		req.view_epoch = 4;
		CHECK(owner.select_slot(req, out_view, out_slot, true) == ERR_INVALID_DATA);
		CHECK(owner.slots[0].state == ExternalOutputOwner::LeaseState::ADOPTED);
		CHECK(owner.slots[1].state == ExternalOutputOwner::LeaseState::SEALED_RECORDED);
		CHECK_FALSE(owner.slots[0].publication_closed);
		CHECK_FALSE(owner.slots[0].pass_uses_closed);
		CHECK_FALSE(owner.slots[1].publication_closed);
		CHECK_FALSE(owner.slots[1].pass_uses_closed);
		CHECK(owner.views[0].history_slot == 0u);

		// 2a. Default read-only preflight (p_retire_stale_epoch == false) must return ERR_BUSY
		//     without mutating old slots even on a forward view_epoch transition.
		req.view_epoch = 6;
		CHECK(owner.select_slot(req, out_view, out_slot) == ERR_BUSY);
		CHECK(owner.slots[0].state == ExternalOutputOwner::LeaseState::ADOPTED);
		CHECK(owner.slots[1].state == ExternalOutputOwner::LeaseState::SEALED_RECORDED);
		CHECK_FALSE(owner.slots[0].publication_closed);
		CHECK_FALSE(owner.slots[0].pass_uses_closed);
		CHECK_FALSE(owner.slots[1].publication_closed);
		CHECK_FALSE(owner.slots[1].pass_uses_closed);
		CHECK(owner.views[0].history_slot == 0u);

		// 2b. Lawful forward view_epoch with p_retire_stale_epoch == true transitions
		//     SEALED_RECORDED/ADOPTED slots to RETIRING and returns ERR_BUSY.
		CHECK(owner.select_slot(req, out_view, out_slot, true) == ERR_BUSY);
		CHECK(owner.slots[0].state == ExternalOutputOwner::LeaseState::RETIRING);
		CHECK(owner.slots[0].publication_closed);
		CHECK(owner.slots[0].pass_uses_closed);
		CHECK(owner.slots[1].state == ExternalOutputOwner::LeaseState::RETIRING);
		CHECK(owner.slots[1].publication_closed);
		CHECK(owner.slots[1].pass_uses_closed);
		// Must not prematurely clear history_slot before OBSERVE drains custody.
		CHECK(owner.views[0].history_slot == 0u);

		// 3. Repeated forward view_epoch while old slots are still RETIRING is idempotent and returns ERR_BUSY.
		CHECK(owner.select_slot(req, out_view, out_slot, true) == ERR_BUSY);
		CHECK(owner.slots[0].state == ExternalOutputOwner::LeaseState::RETIRING);
		CHECK(owner.slots[1].state == ExternalOutputOwner::LeaseState::RETIRING);

		// 4. After OBSERVE clears history_slot and releases old slots, the next frame acquires cleanly.
		owner.slots[0].state = ExternalOutputOwner::LeaseState::RELEASED;
		owner.slots[1].state = ExternalOutputOwner::LeaseState::RELEASED;
		owner.views[0].history_slot = UINT32_MAX;
		CHECK(owner.select_slot(req, out_view, out_slot, true) == OK);
		CHECK(out_view == 0u);
		CHECK(out_slot == 0u);
		CHECK(owner.get_epoch_mismatch_skip_count() == 0u);

		// 5. FastRefresh selection fails closed when RSG::viewport presentation is unavailable.
		ParticlesStorage::FastRefreshViewFilter filter;
		filter.mode = GDEXTENSION_FAST_REFRESH_VIEW_SELECT_LEGACY_ANY;
		CHECK(ParticlesStorage::particles_external_select_fast_refresh_slot(owner, filter) == UINT32_MAX);

		owner.state = ExternalOutputOwner::GenerationState::RELEASED;
	}
};

} // namespace RendererRD

class TestParticleP0DeviceAccess {
public:
	static void run_material_disposal_singleton_fanout_test() {
		RenderingDevice *prev_rd = RenderingDevice::get_singleton();
		REQUIRE(prev_rd == nullptr);
		RenderingDevice rd;
		CHECK(RenderingDevice::get_singleton() == &rd);

		RendererRD::TextureStorage::NativeHoldTestTag ts_tag;
		RendererRD::TextureStorage ts(ts_tag);
		RendererRD::MaterialStorage::NativeHoldTestTag ms_tag;
		RendererRD::MaterialStorage ms(ms_tag);

		const RID default_white = RID::from_uint64(0x1001);
		const RID default_sampler = RID::from_uint64(0x1002);
		const RID ordinary_tex = RID::from_uint64(0x1003);
		const RID unrelated_set_a = RID::from_uint64(0x2001);
		const RID unrelated_set_b = RID::from_uint64(0x2002);
		const RID owned_set = RID::from_uint64(0x2003);

		ts.default_rd_textures[RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_WHITE] = default_white;
		ms.default_samplers.rids[0][0] = default_sampler;

		rd.dependency_map[default_white].insert(unrelated_set_a);
		rd.dependency_map[default_sampler].insert(unrelated_set_b);
		rd.dependency_map[ordinary_tex].insert(owned_set);

		// MATERIAL_DISPOSAL must skip dependent fan-out for default singleton texture and sampler.
		Vector<RID> visited_default_tex;
		CHECK(rd._test_native_immutable_visit_related_locked(default_white, RenderingDevice::NativeClosureMode::MATERIAL_DISPOSAL, visited_default_tex) == OK);
		CHECK(visited_default_tex.is_empty());

		Vector<RID> visited_default_sampler;
		CHECK(rd._test_native_immutable_visit_related_locked(default_sampler, RenderingDevice::NativeClosureMode::MATERIAL_DISPOSAL, visited_default_sampler) == OK);
		CHECK(visited_default_sampler.is_empty());

		// Ordinary non-singleton textures must still visit their dependents under MATERIAL_DISPOSAL.
		Vector<RID> visited_ordinary;
		CHECK(rd._test_native_immutable_visit_related_locked(ordinary_tex, RenderingDevice::NativeClosureMode::MATERIAL_DISPOSAL, visited_ordinary) == OK);
		CHECK(visited_ordinary.size() == 1);
		CHECK(visited_ordinary[0] == owned_set);

		// BIDIRECTIONAL mode still visits dependents for default singletons as before.
		Vector<RID> visited_bidirectional;
		CHECK(rd._test_native_immutable_visit_related_locked(default_white, RenderingDevice::NativeClosureMode::BIDIRECTIONAL, visited_bidirectional) == OK);
		CHECK(visited_bidirectional.size() == 1);
		CHECK(visited_bidirectional[0] == unrelated_set_a);

		rd.dependency_map.clear();
		rd.native_finalization_returned = true;
	}

	static void run_indexed144_no_reentrant_ensure_recording_ready_test() {
		RenderingDevice *prev_rd = RenderingDevice::get_singleton();
		REQUIRE(prev_rd == nullptr);
		RenderingDevice rd;
		rd.qualification_frame_advance_pending = true;
		rd.test_ensure_recording_ready_calls = 0;

		NativeDisposalWitness witness;

		// Hold Registry::Lock to mirror _production_output_owned_indexed144_buffer_create.
		auto &registry = GDExtensionDeviceExit::Registry::get_singleton();
		CHECK_FALSE(GDExtensionDeviceExit::Registry::Lock::owns(registry));
		{
			GDExtensionDeviceExit::Registry::Lock block_lock(registry, GDExtensionDeviceExit::Registry::Lock::BLOCK);
			CHECK(GDExtensionDeviceExit::Registry::Lock::owns(registry));

			// Legitimate BLOCK_OR_BORROW and TRY_OR_BORROW re-entrancy must succeed cleanly.
			{
				GDExtensionDeviceExit::Registry::Lock borrow_lock(registry, GDExtensionDeviceExit::Registry::Lock::BLOCK_OR_BORROW);
				CHECK(borrow_lock.is_locked());
			}
			{
				GDExtensionDeviceExit::Registry::Lock try_borrow_lock(registry, GDExtensionDeviceExit::Registry::Lock::TRY_OR_BORROW);
				CHECK(try_borrow_lock.is_locked());
			}

			// Internal vertex/index buffer creation with p_native_disposal must only check
			// _recording_error() and MUST NOT invoke _ensure_recording_ready().
			ERR_PRINT_OFF;
			const RID vb = rd._vertex_buffer_create_internal(576u, {}, RenderingDevice::BUFFER_CREATION_AS_STORAGE_BIT, &witness);
			const RID ib = rd._index_buffer_create_internal(6u, RenderingDevice::INDEX_BUFFER_FORMAT_UINT32, {}, false, RenderingDevice::BUFFER_CREATION_AS_STORAGE_BIT, &witness);
			ERR_PRINT_ON;
			CHECK(vb.is_null());
			CHECK(ib.is_null());
			CHECK(rd.test_ensure_recording_ready_calls == 0u);
		}
		CHECK_FALSE(GDExtensionDeviceExit::Registry::Lock::owns(registry));

		// Public vertex_buffer_create / index_buffer_create still route through _ensure_recording_ready().
		ERR_PRINT_OFF;
		CHECK(rd.vertex_buffer_create(576u, {}, RenderingDevice::BUFFER_CREATION_AS_STORAGE_BIT).is_null());
		CHECK(rd.index_buffer_create(6u, RenderingDevice::INDEX_BUFFER_FORMAT_UINT32, {}, false, RenderingDevice::BUFFER_CREATION_AS_STORAGE_BIT).is_null());
		ERR_PRINT_ON;
		CHECK(rd.test_ensure_recording_ready_calls == 2u);

		rd.native_finalization_returned = true;
	}
};

namespace TestParticleP0Fixes {

TEST_CASE("[ExternalOutputOwner] view_epoch forward transition retires old slots and regression rejects") {
	RendererRD::TestParticleP0OwnerAccess::run_view_epoch_transition_test();
}

TEST_CASE("[RenderingDevice] MATERIAL_DISPOSAL skips engine singleton default texture dependent fan-out") {
	TestParticleP0DeviceAccess::run_material_disposal_singleton_fanout_test();
}

TEST_CASE("[ProductionOutput] Registry::Lock non-reentrant and INDEXED_144 skips _ensure_recording_ready") {
	TestParticleP0DeviceAccess::run_indexed144_no_reentrant_ensure_recording_ready_test();
}

} // namespace TestParticleP0Fixes

#endif // RD_ENABLED
