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

} // namespace TestParticlesExternalGuard

#endif // RD_ENABLED
