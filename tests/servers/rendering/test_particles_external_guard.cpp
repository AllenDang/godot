/**************************************************************************/
/*  test_particles_external_guard.cpp                                     */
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

TEST_FORCE_LINK(test_particles_external_guard)

#ifdef RD_ENABLED

#include "servers/rendering/renderer_rd/effects/particles_external_guard.h"
#include "servers/rendering/renderer_rd/effects/particles_external_guard_indexed144.h"
#include "servers/rendering/renderer_rd/storage_rd/external_output_owner.h"

namespace TestParticlesExternalGuard {

using Guard = RendererRD::ParticlesExternalGuard;
using GuardIndexed144 = RendererRD::ParticlesExternalGuardIndexed144;

TEST_CASE("[ParticlesExternalGuard] Default state and fail-closed guards") {
	Guard guard;
	CHECK_FALSE(guard.is_prepared());
	CHECK(guard.is_bg_idle());

	uint32_t completed_groups = 99u;
	uint32_t total_groups = 0u;
	bool done = true;
	guard.get_async_progress(completed_groups, total_groups, done);
	CHECK(completed_groups == 0u);
	CHECK(total_groups == Guard::GROUP_COUNT);
	CHECK_FALSE(done);

	for (int i = 0; i < Guard::MODE_COUNT; i++) {
		const Guard::Mode mode = Guard::Mode(i);
		CHECK(guard.get_pipeline(mode).is_null());
		CHECK(guard.get_shader(mode).is_null());
		CHECK(Guard::is_fused_mode(mode) == (mode >= Guard::INIT_FINALIZE));
	}
	CHECK_FALSE(Guard::is_fused_mode(Guard::MODE_COUNT));

	if (RenderingDevice::get_singleton() == nullptr) {
		CHECK(guard.initialize_shader_shell() == ERR_UNAVAILABLE);
		CHECK(guard.prepare_pipelines() == ERR_UNAVAILABLE);
		CHECK(guard.prepare_pipelines_standalone_rd() == ERR_UNAVAILABLE);
		CHECK_FALSE(guard.is_prepared());
		CHECK(guard.release_pipelines_standalone_rd() == ERR_UNAVAILABLE);
	}
}

TEST_CASE("[ParticlesExternalGuardIndexed144] Default state and fail-closed guards") {
	GuardIndexed144 guard;
	CHECK_FALSE(guard.is_prepared());
	CHECK(guard.is_bg_idle());

	uint32_t completed_groups = 99u;
	uint32_t total_groups = 0u;
	bool done = true;
	guard.get_async_progress(completed_groups, total_groups, done);
	CHECK(completed_groups == 0u);
	CHECK(total_groups == GuardIndexed144::GROUP_COUNT);
	CHECK_FALSE(done);

	for (int i = 0; i < GuardIndexed144::MODE_COUNT; i++) {
		const GuardIndexed144::Mode mode = GuardIndexed144::Mode(i);
		CHECK(guard.get_pipeline(mode).is_null());
		CHECK(guard.get_shader(mode).is_null());
		CHECK(GuardIndexed144::is_fused_mode(mode) == (mode >= GuardIndexed144::INIT_FINALIZE));
	}
	CHECK_FALSE(GuardIndexed144::is_fused_mode(GuardIndexed144::MODE_COUNT));

	if (RenderingDevice::get_singleton() == nullptr) {
		CHECK(guard.initialize_shader_shell() == ERR_UNAVAILABLE);
		CHECK(guard.prepare_pipelines() == ERR_UNAVAILABLE);
		CHECK(guard.prepare_pipelines_standalone_rd() == ERR_UNAVAILABLE);
		CHECK_FALSE(guard.is_prepared());
		CHECK(guard.release_pipelines_standalone_rd() == ERR_UNAVAILABLE);
	}
}

TEST_CASE("[ExternalOutputOwner] Cross-capture replay survives monotonic fast-refresh view_epoch advance") {
	using RendererRD::external_output_cross_capture_view_epoch_matches;
	const RID vp_a = RID::from_uint64(101u);
	const RID vp_b = RID::from_uint64(202u);

	// Exact view_epoch match succeeds for both SEALED_RECORDED and ADOPTED regardless of fast_refresh.
	CHECK(external_output_cross_capture_view_epoch_matches(
			false, false, vp_a, vp_a, 1u, 1u, 7u, 1u, 7u, 1u));
	CHECK(external_output_cross_capture_view_epoch_matches(
			true, true, vp_a, vp_a, 1u, 1u, 7u, 1u, 7u, 1u));

	// ADOPTED + fast_refresh_active survives monotonic forward epoch advance on the same viewport + view_id
	// (e.g., runtime scaling_3d_scale / resize / MSAA / camera switch bumping presentation epoch 1 -> 2).
	CHECK(external_output_cross_capture_view_epoch_matches(
			true, true, vp_a, vp_a, 1u, 1u, 7u, 1u, 7u, 2u));
	CHECK(external_output_cross_capture_view_epoch_matches(
			true, true, vp_a, vp_a, 1u, 1u, 7u, 1u, 7u, 5u));

	// Non-fast-refresh or non-ADOPTED slots must still require exact view_epoch equality.
	CHECK_FALSE(external_output_cross_capture_view_epoch_matches(
			false, true, vp_a, vp_a, 1u, 1u, 7u, 1u, 7u, 2u));
	CHECK_FALSE(external_output_cross_capture_view_epoch_matches(
			true, false, vp_a, vp_a, 1u, 1u, 7u, 1u, 7u, 2u));

	// Different viewport, invalid viewport, different view_id, backward epoch, or corrupted slot token fail closed.
	CHECK_FALSE(external_output_cross_capture_view_epoch_matches(
			true, true, vp_a, vp_b, 1u, 1u, 7u, 1u, 7u, 2u));
	CHECK_FALSE(external_output_cross_capture_view_epoch_matches(
			true, true, RID(), RID(), 1u, 1u, 7u, 1u, 7u, 2u));
	CHECK_FALSE(external_output_cross_capture_view_epoch_matches(
			true, true, vp_a, vp_a, 1u, 1u, 7u, 1u, 8u, 2u));
	CHECK_FALSE(external_output_cross_capture_view_epoch_matches(
			true, true, vp_a, vp_a, 3u, 3u, 7u, 3u, 7u, 2u));
	CHECK_FALSE(external_output_cross_capture_view_epoch_matches(
			true, true, vp_a, vp_a, 2u, 1u, 7u, 1u, 7u, 2u));
	CHECK_FALSE(external_output_cross_capture_view_epoch_matches(
			true, true, vp_a, vp_a, 1u, 1u, 7u, 2u, 7u, 2u));
}

} // namespace TestParticlesExternalGuard

#endif // RD_ENABLED
