/**************************************************************************/
/*  test_shader_rd_and_cache_hardening.cpp                                */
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

TEST_FORCE_LINK(test_shader_rd_and_cache_hardening)

#ifdef RD_ENABLED

#include "core/io/dir_access.h"
#include "core/io/file_access.h"
#include "core/os/thread.h"
#include "servers/rendering/renderer_rd/ange_unified/ange_directional_shadow_cache.h"
#include "servers/rendering/renderer_rd/deferred_shader_warmup.h"
#include "servers/rendering/renderer_rd/effects/particles_external_guard.h"
#include "servers/rendering/renderer_rd/effects/particles_external_guard_indexed144.h"
#include "servers/rendering/renderer_rd/forward_mobile/render_forward_mobile.h"
#include "servers/rendering/renderer_rd/shader_rd.h"
#include "servers/rendering/rendering_device.h"
#include "tests/test_utils.h"

#include <zlib.h>

#include <atomic>
#include <cstring>

#if defined(__APPLE__)
#include <sys/sysctl.h>
#include <sys/time.h>
#elif defined(UNIX_ENABLED)
#include <sys/time.h>
#elif defined(WINDOWS_ENABLED)
#include <sys/utime.h>
#endif

#ifdef METAL_ENABLED
#include "core/os/os.h"
#include "core/version.h"
#include "drivers/metal/rendering_context_driver_metal.h"
#include "drivers/metal/rendering_device_driver_metal.h"

extern String metal_compute_pipeline_cache_fingerprint(const String &p_device_name, uint32_t p_api_major, uint32_t p_api_minor);
extern bool metal_test_failed_pso_negative_cache_and_library_errors(String &r_error);
#endif
#include "core/extension/gdextension_production_request.h"

class TestShaderCompilePolicyAccess {
public:
	static void lock_rd_thread_safe(RenderingDevice *p_rd) {
		p_rd->_thread_safe_.lock();
	}
	static void unlock_rd_thread_safe(RenderingDevice *p_rd) {
		p_rd->_thread_safe_.unlock();
	}
};

#ifdef VULKAN_ENABLED
extern uint32_t vulkan_resolve_max_descriptor_sets_per_pool(uint32_t p_configured, bool p_is_mobile);
#endif

namespace TestShaderRDAndCacheHardening {

static PackedByteArray build_v5_shader_cache_bytes(const LocalVector<int> &p_variants, const Vector<Vector<uint8_t>> &p_variant_data) {
	uint32_t variant_count = p_variants.size();
	int64_t total_size = 4 + sizeof(uint32_t) * 2;
	for (uint32_t i = 0; i < variant_count; ++i) {
		total_size += sizeof(uint32_t) + p_variant_data[p_variants[i]].size();
	}
	PackedByteArray bytes;
	bytes.resize(total_size);
	uint8_t *ptr = bytes.ptrw();
	memcpy(ptr, "GDSC", 4);
	ptr += 4;
	const uint32_t version = 5;
	memcpy(ptr, &version, sizeof(uint32_t));
	ptr += sizeof(uint32_t);
	memcpy(ptr, &variant_count, sizeof(uint32_t));
	ptr += sizeof(uint32_t);
	for (uint32_t i = 0; i < variant_count; ++i) {
		const Vector<uint8_t> &vd = p_variant_data[p_variants[i]];
		const uint32_t vsize = static_cast<uint32_t>(vd.size());
		memcpy(ptr, &vsize, sizeof(uint32_t));
		ptr += sizeof(uint32_t);
		if (vsize > 0) {
			memcpy(ptr, vd.ptr(), vsize);
			ptr += vsize;
		}
	}
	return bytes;
}

TEST_CASE("[ShaderRD] v6 CRC32 round-trip, corruption rejection, v5 AOT compat, and variant_size OOM guard") {
	LocalVector<int> group_variants;
	group_variants.push_back(0);
	group_variants.push_back(1);

	Vector<bool> variants_enabled;
	variants_enabled.push_back(true);
	variants_enabled.push_back(true);

	Vector<Vector<uint8_t>> src_data;
	src_data.resize(2);
	src_data.write[0] = { 0x03, 0x02, 0x23, 0x07, 0x11, 0x22, 0x33, 0x44 };
	src_data.write[1] = { 0xDE, 0xAD, 0xBE, 0xEF, 0x55, 0x66 };

	// 1. Valid v6 round-trip.
	PackedByteArray v6 = ShaderRD::save_shader_cache_bytes(group_variants, src_data);
	REQUIRE(v6.size() > 16);
	uint32_t written_version = 0;
	memcpy(&written_version, v6.ptr() + 4, sizeof(uint32_t));
	CHECK_EQ(written_version, 6u);

	Vector<Vector<uint8_t>> dst_data;
	dst_data.resize(2);
	bool corrupt = false;
	CHECK(ShaderRD::load_shader_cache_bytes(v6, group_variants, variants_enabled, false, dst_data, corrupt));
	CHECK_FALSE(corrupt);
	CHECK_EQ(dst_data[0], src_data[0]);
	CHECK_EQ(dst_data[1], src_data[1]);

	// 2. Bit-flip in v6 fails CRC32 check and marks corrupt without modifying dst_data.
	PackedByteArray flipped_v6 = v6;
	flipped_v6.write[16] ^= 0xFF;
	Vector<Vector<uint8_t>> untouched_data;
	untouched_data.resize(2);
	corrupt = false;
	CHECK_FALSE(ShaderRD::load_shader_cache_bytes(flipped_v6, group_variants, variants_enabled, false, untouched_data, corrupt));
	CHECK(corrupt);
	CHECK(untouched_data[0].is_empty());
	CHECK(untouched_data[1].is_empty());

	// 3. Corrupt v6 with huge variant_size = 0x7FFFFFFF (even with matching CRC32) must be rejected without huge allocation.
	PackedByteArray oom_v6;
	oom_v6.resize(4 + 4 + 4 + 4 + 4);
	uint8_t *p6 = oom_v6.ptrw();
	memcpy(p6, "GDSC", 4);
	const uint32_t ver6 = 6u;
	const uint32_t vcnt1 = 1u;
	const uint32_t huge_size = 0x7FFFFFFFu;
	memcpy(p6 + 4, &ver6, 4);
	memcpy(p6 + 8, &vcnt1, 4);
	memcpy(p6 + 12, &huge_size, 4);
	const uint32_t valid_crc = static_cast<uint32_t>(crc32(0, p6, 16));
	memcpy(p6 + 16, &valid_crc, 4);

	LocalVector<int> single_variant;
	single_variant.push_back(0);
	Vector<bool> single_enabled;
	single_enabled.push_back(true);
	Vector<Vector<uint8_t>> single_out;
	single_out.resize(1);
	corrupt = false;
	CHECK_FALSE(ShaderRD::load_shader_cache_bytes(oom_v6, single_variant, single_enabled, false, single_out, corrupt));
	CHECK(corrupt);
	CHECK(single_out[0].is_empty());

	// 4. Readonly AOT v5 loads when p_allow_v5 == true, and is rejected when p_allow_v5 == false.
	PackedByteArray v5 = build_v5_shader_cache_bytes(group_variants, src_data);
	Vector<Vector<uint8_t>> v5_out;
	v5_out.resize(2);
	corrupt = false;
	CHECK(ShaderRD::load_shader_cache_bytes(v5, group_variants, variants_enabled, true, v5_out, corrupt));
	CHECK_FALSE(corrupt);
	CHECK_EQ(v5_out[0], src_data[0]);
	CHECK_EQ(v5_out[1], src_data[1]);

	Vector<Vector<uint8_t>> v5_user_out;
	v5_user_out.resize(2);
	corrupt = false;
	CHECK_FALSE(ShaderRD::load_shader_cache_bytes(v5, group_variants, variants_enabled, false, v5_user_out, corrupt));
	CHECK(corrupt);

	// 5. Corrupt AOT v5 with huge variant_size = 0x7FFFFFFF must be rejected without allocation.
	PackedByteArray oom_v5;
	oom_v5.resize(4 + 4 + 4 + 4);
	uint8_t *p5 = oom_v5.ptrw();
	memcpy(p5, "GDSC", 4);
	const uint32_t ver5 = 5u;
	memcpy(p5 + 4, &ver5, 4);
	memcpy(p5 + 8, &vcnt1, 4);
	memcpy(p5 + 12, &huge_size, 4);
	corrupt = false;
	CHECK_FALSE(ShaderRD::load_shader_cache_bytes(oom_v5, single_variant, single_enabled, true, single_out, corrupt));
	CHECK(corrupt);
	CHECK(single_out[0].is_empty());
}

TEST_CASE("[ShaderRD] Atomic write, orphan tmp cleanup, and LRU soft cap pruning") {
	const String root = TestUtils::get_temp_path("shader_rd_cache_hardening_test");
	DirAccess::make_dir_recursive_absolute(root);

	const String sub = root.path_join("TestShader/group_a");
	const String empty_sub = root.path_join("TestShader/empty_group");
	const String file_old = sub.path_join("old.metal.cache");
	const String file_new = sub.path_join("new.metal.cache");
	const String fresh_tmp = sub.path_join("inflight.metal.cache.tmp.123.1");
	const String stale_tmp = sub.path_join("stale.metal.cache.tmp.999.1");

	PackedByteArray payload_a;
	payload_a.resize(600);
	memset(payload_a.ptrw(), 0xAA, 600);
	PackedByteArray payload_b;
	payload_b.resize(600);
	memset(payload_b.ptrw(), 0xBB, 600);

	CHECK(ShaderRD::save_shader_cache_file_atomic(file_old, payload_a));
	CHECK(ShaderRD::save_shader_cache_file_atomic(file_new, payload_b));
	DirAccess::make_dir_recursive_absolute(empty_sub);
	{
		Ref<FileAccess> tf = FileAccess::open(fresh_tmp, FileAccess::WRITE);
		REQUIRE(tf.is_valid());
		tf->store_8(0x44);
	}
	{
		Ref<FileAccess> tf = FileAccess::open(stale_tmp, FileAccess::WRITE);
		REQUIRE(tf.is_valid());
		tf->store_8(0x55);
	}

#if defined(UNIX_ENABLED) || defined(__APPLE__)
	// Backdate file_old and stale_tmp so LRU and orphan age checks are deterministic.
	struct timeval old_times[2];
	old_times[0].tv_sec = 1700000000;
	old_times[0].tv_usec = 0;
	old_times[1].tv_sec = 1700000000;
	old_times[1].tv_usec = 0;
	CharString old_utf8 = file_old.utf8();
	CHECK_EQ(::utimes(old_utf8.get_data(), old_times), 0);
	CharString stale_tmp_utf8 = stale_tmp.utf8();
	CHECK_EQ(::utimes(stale_tmp_utf8.get_data(), old_times), 0);
#elif defined(WINDOWS_ENABLED)
	// Backdate file_old and stale_tmp on Windows so LRU and orphan age checks are deterministic.
	struct __utimbuf64 old_times;
	old_times.actime = 1700000000;
	old_times.modtime = 1700000000;
	Char16String old_utf16 = file_old.utf16();
	CHECK_EQ(::_wutime64(reinterpret_cast<const wchar_t *>(old_utf16.get_data()), &old_times), 0);
	Char16String stale_tmp_utf16 = stale_tmp.utf16();
	CHECK_EQ(::_wutime64(reinterpret_cast<const wchar_t *>(stale_tmp_utf16.get_data()), &old_times), 0);
#endif

	// Runtime prune (p_startup_cleanup = false): preserves freshly-written .tmp.* and empty dirs,
	// while removing stale (>60s) orphan .tmp.* files.
	ShaderRD::prune_shader_cache_dir(root, 4096u, false);
	CHECK(FileAccess::exists(fresh_tmp));
	CHECK(DirAccess::dir_exists_absolute(empty_sub));
#if defined(UNIX_ENABLED) || defined(__APPLE__) || defined(WINDOWS_ENABLED)
	CHECK_FALSE(FileAccess::exists(stale_tmp));
#endif

	// Startup prune (p_startup_cleanup = true) with 800-byte cap: removes remaining .tmp.* and
	// empty dirs, and evicts older cache file while keeping newer file intact.
	ShaderRD::prune_shader_cache_dir(root, 800u, true);
	CHECK_FALSE(FileAccess::exists(fresh_tmp));
	CHECK_FALSE(FileAccess::exists(stale_tmp));
	CHECK_FALSE(DirAccess::dir_exists_absolute(empty_sub));
	CHECK_FALSE(FileAccess::exists(file_old));
	CHECK(FileAccess::exists(file_new));

	// Cleanup temp dir.
	DirAccess::remove_absolute(file_new);
	DirAccess::remove_absolute(sub);
	DirAccess::remove_absolute(root.path_join("TestShader"));
	DirAccess::remove_absolute(root);
}

TEST_CASE("[ForwardMobile] External warmup packed HDR format selection and 64x64 auxiliary SubViewport filter") {
	using RendererSceneRenderImplementation::RenderForwardMobile;

	// Pre-first-draw color format matches RenderSceneBuffersRD::configure():
	// non-transparent Mobile 3D viewports use B10G11R11 whenever supported, even when HDR is enabled.
	CHECK_EQ(
			RenderForwardMobile::_select_external_warmup_color_format(false, true, RenderingDevice::DATA_FORMAT_A2B10G10R10_UNORM_PACK32),
			RenderingDevice::DATA_FORMAT_B10G11R11_UFLOAT_PACK32);
	CHECK_EQ(
			RenderForwardMobile::_select_external_warmup_color_format(true, true, RenderingDevice::DATA_FORMAT_A2B10G10R10_UNORM_PACK32),
			RenderingDevice::DATA_FORMAT_B10G11R11_UFLOAT_PACK32);
	// Falls back to preferred format (LDR) or R16G16B16A16_SFLOAT (HDR) when packed HDR is unsupported.
	CHECK_EQ(
			RenderForwardMobile::_select_external_warmup_color_format(false, false, RenderingDevice::DATA_FORMAT_A2B10G10R10_UNORM_PACK32),
			RenderingDevice::DATA_FORMAT_A2B10G10R10_UNORM_PACK32);
	CHECK_EQ(
			RenderForwardMobile::_select_external_warmup_color_format(true, false, RenderingDevice::DATA_FORMAT_A2B10G10R10_UNORM_PACK32),
			RenderingDevice::DATA_FORMAT_R16G16B16A16_SFLOAT);

	// Auxiliary <= 64x64 warmup SubViewports must be filtered out from overwriting last_external_*_fb_format.
	CHECK(RenderForwardMobile::_is_auxiliary_warmup_viewport_size(Size2i(2, 2)));
	CHECK(RenderForwardMobile::_is_auxiliary_warmup_viewport_size(Size2i(16, 16)));
	CHECK(RenderForwardMobile::_is_auxiliary_warmup_viewport_size(Size2i(64, 64)));
	CHECK_FALSE(RenderForwardMobile::_is_auxiliary_warmup_viewport_size(Size2i(65, 64)));
	CHECK_FALSE(RenderForwardMobile::_is_auxiliary_warmup_viewport_size(Size2i(64, 65)));
	CHECK_FALSE(RenderForwardMobile::_is_auxiliary_warmup_viewport_size(Size2i(1280, 720)));
}

#ifdef METAL_ENABLED
TEST_CASE("[Metal] Pipeline cache fingerprint excludes Mach-O LC_UUID and stays deterministic") {
	const String dev_name = "Apple M3 Test GPU";
	const uint32_t api_major = 3;
	const uint32_t api_minor = 2;

	const String fp1 = metal_compute_pipeline_cache_fingerprint(dev_name, api_major, api_minor);
	const String fp2 = metal_compute_pipeline_cache_fingerprint(dev_name, api_major, api_minor);
	CHECK_EQ(fp1, fp2);
	CHECK(fp1.begins_with("b"));
	CHECK_EQ(fp1.length(), 17);

	// Different device name or API version produces a distinct fingerprint.
	CHECK_NE(fp1, metal_compute_pipeline_cache_fingerprint("Apple M4 Test GPU", api_major, api_minor));
	CHECK_NE(fp1, metal_compute_pipeline_cache_fingerprint(dev_name, api_major, api_minor + 1));

	// Independently compute expected FNV-1a over {GODOT_VERSION_FULL_BUILD, dev_name, api_ver, kern.osversion}
	// WITHOUT LC_UUID to prove Mach-O LC_UUID is not mixed into the fingerprint.
	if (OS::get_singleton()->get_environment("ANGE_METAL_CACHE_FINGERPRINT").strip_edges().is_empty()) {
		uint64_t expected_hash = 14695981039346656037ull;
		auto mix_bytes = [&expected_hash](const uint8_t *p_data, size_t p_len) {
			for (size_t i = 0; i < p_len; ++i) {
				expected_hash ^= static_cast<uint64_t>(p_data[i]);
				expected_hash *= 1099511628211ull;
			}
		};
		const char *build_str = GODOT_VERSION_FULL_BUILD;
		if (build_str != nullptr) {
			mix_bytes(reinterpret_cast<const uint8_t *>(build_str), strlen(build_str));
		}
		CharString dev_utf8 = dev_name.utf8();
		mix_bytes(reinterpret_cast<const uint8_t *>(dev_utf8.get_data()), static_cast<size_t>(dev_utf8.length()));
		const uint32_t api_ver[2] = { api_major, api_minor };
		mix_bytes(reinterpret_cast<const uint8_t *>(api_ver), sizeof(api_ver));
#ifdef __APPLE__
		char os_build[64] = {};
		size_t os_build_len = sizeof(os_build) - 1;
		if (sysctlbyname("kern.osversion", os_build, &os_build_len, nullptr, 0) == 0 && os_build_len > 0) {
			mix_bytes(reinterpret_cast<const uint8_t *>(os_build), os_build_len);
		}
#endif
		char expected_buf[20];
		snprintf(expected_buf, sizeof(expected_buf), "b%016llx", static_cast<unsigned long long>(expected_hash));
		CHECK_EQ(fp1, String::utf8(expected_buf));
	}
}
#endif // METAL_ENABLED

TEST_CASE("[DeferredShaderWarmup] 5-frame startup defer, high-priority bypass, strict serial execution, pause/resume, and cancel/shutdown safety") {
	using RendererRD::DeferredShaderWarmup;

	struct MockTask {
		uint32_t total_groups = 0;
		uint32_t completed_groups = 0;
		bool group_in_flight = false;
		bool bg_idle = true;
		uint32_t step_calls = 0;
		uint32_t cancel_calls = 0;
		MockTask *peer = nullptr;
		bool saw_peer_concurrent = false;

		static DeferredShaderWarmup::StepResult step_cb(void *p_ud, bool p_paused) {
			MockTask *self = static_cast<MockTask *>(p_ud);
			++self->step_calls;
			if (self->peer && self->peer->group_in_flight) {
				self->saw_peer_concurrent = true;
			}
			if (self->completed_groups >= self->total_groups) {
				return DeferredShaderWarmup::StepResult::DONE;
			}
			if (self->group_in_flight) {
				// Finish current group on second step.
				self->group_in_flight = false;
				self->bg_idle = true;
				++self->completed_groups;
				if (self->completed_groups >= self->total_groups) {
					return DeferredShaderWarmup::StepResult::DONE;
				}
				if (p_paused) {
					return DeferredShaderWarmup::StepResult::IDLE;
				}
				// Kick next group immediately when unpaused.
				self->group_in_flight = true;
				self->bg_idle = false;
				return DeferredShaderWarmup::StepResult::IN_PROGRESS;
			}
			if (p_paused) {
				return DeferredShaderWarmup::StepResult::IDLE;
			}
			self->group_in_flight = true;
			self->bg_idle = false;
			return DeferredShaderWarmup::StepResult::IN_PROGRESS;
		}

		static DeferredShaderWarmup::Progress progress_cb(void *p_ud) {
			MockTask *self = static_cast<MockTask *>(p_ud);
			DeferredShaderWarmup::Progress p;
			p.completed_groups = self->completed_groups;
			p.total_groups = self->total_groups;
			p.done = self->completed_groups >= self->total_groups;
			return p;
		}

		static bool idle_cb(void *p_ud) {
			return static_cast<MockTask *>(p_ud)->bg_idle;
		}

		static void cancel_cb(void *p_ud) {
			MockTask *self = static_cast<MockTask *>(p_ud);
			++self->cancel_calls;
			self->group_in_flight = false;
			self->bg_idle = true;
		}
	};

	// Scenario 1: 5-frame defer, strict serial execution across two tasks, pause/resume & wait_idle_bounded.
	{
		DeferredShaderWarmup warmup;
		MockTask task_a;
		task_a.total_groups = 3;
		MockTask task_b;
		task_b.total_groups = 2;
		task_a.peer = &task_b;
		task_b.peer = &task_a;

		DeferredShaderWarmup::TaskCallbacks cb_a{ "TaskA", &task_a, &MockTask::step_cb, &MockTask::progress_cb, &MockTask::idle_cb, &MockTask::cancel_cb };
		DeferredShaderWarmup::TaskCallbacks cb_b{ "TaskB", &task_b, &MockTask::step_cb, &MockTask::progress_cb, &MockTask::idle_cb, &MockTask::cancel_cb };
		warmup.register_task(cb_a);
		warmup.register_task(cb_b);

		// Frames 1..4 must not start any warmup work.
		for (int f = 0; f < 4; ++f) {
			warmup.on_frame_presented();
		}
		CHECK_EQ(task_a.step_calls, 0u);
		CHECK_EQ(task_b.step_calls, 0u);
		CHECK(warmup.wait_idle_bounded(0));

		// Frame 5 starts Task A group 0 (and does NOT touch Task B).
		warmup.on_frame_presented();
		CHECK_EQ(task_a.step_calls, 1u);
		CHECK(task_a.group_in_flight);
		CHECK_EQ(task_b.step_calls, 0u);
		CHECK_FALSE(warmup.wait_idle_bounded(0));

		// Pause freezes new group kicks after reaping current group.
		warmup.set_paused(true);
		warmup.step(false); // Reaps Task A group 0, stops without kicking group 1.
		CHECK_EQ(task_a.completed_groups, 1u);
		CHECK_FALSE(task_a.group_in_flight);
		CHECK(warmup.wait_idle_bounded(0));

		bool done = false;
		uint32_t completed = 0;
		uint32_t total = 0;
		bool paused = false;
		CHECK(warmup.get_status(done, completed, total, paused));
		CHECK_FALSE(done);
		CHECK_EQ(completed, 1u);
		CHECK_EQ(total, 5u);
		CHECK(paused);

		// Additional steps while paused must not advance any group.
		warmup.step(false);
		CHECK_EQ(task_a.completed_groups, 1u);
		CHECK_FALSE(task_a.group_in_flight);
		CHECK_EQ(task_b.step_calls, 0u);

		// Resume and pump to completion.
		warmup.set_paused(false);
		for (int i = 0; i < 16; ++i) {
			warmup.step(false);
		}
		CHECK(warmup.get_status(done, completed, total, paused));
		CHECK(done);
		CHECK_EQ(completed, 5u);
		CHECK_EQ(total, 5u);
		CHECK_FALSE(paused);
		CHECK_FALSE(task_a.saw_peer_concurrent);
		CHECK_FALSE(task_b.saw_peer_concurrent);
	}

	// Scenario 2: High-priority step bypasses 5-frame startup delay immediately at frame 0.
	{
		DeferredShaderWarmup warmup;
		MockTask task_a;
		task_a.total_groups = 2;
		DeferredShaderWarmup::TaskCallbacks cb_a{ "TaskA", &task_a, &MockTask::step_cb, &MockTask::progress_cb, &MockTask::idle_cb, &MockTask::cancel_cb };
		warmup.register_task(cb_a);

		CHECK_EQ(warmup.get_frames_presented(), 0u);
		warmup.step(true);
		CHECK_EQ(task_a.step_calls, 1u);
		CHECK(task_a.group_in_flight);
	}

	// Scenario 3: shutdown_and_wait cancels every registered task once and blocks post-shutdown callbacks.
	{
		DeferredShaderWarmup warmup;
		MockTask task_a;
		task_a.total_groups = 3;
		DeferredShaderWarmup::TaskCallbacks cb_a{ "TaskA", &task_a, &MockTask::step_cb, &MockTask::progress_cb, &MockTask::idle_cb, &MockTask::cancel_cb };
		warmup.register_task(cb_a);

		warmup.step(true);
		CHECK(task_a.group_in_flight);
		const uint32_t calls_before_shutdown = task_a.step_calls;

		warmup.shutdown_and_wait();
		CHECK(warmup.is_shutting_down());
		CHECK_EQ(task_a.cancel_calls, 1u);
		CHECK_FALSE(task_a.group_in_flight);
		CHECK(task_a.bg_idle);

		// get_status returns false once shutting down; subsequent frame/step calls are no-ops.
		bool done = true;
		uint32_t completed = 99;
		uint32_t total = 99;
		bool paused = false;
		CHECK_FALSE(warmup.get_status(done, completed, total, paused));
		warmup.on_frame_presented();
		warmup.step(true);
		CHECK_EQ(task_a.step_calls, calls_before_shutdown);
	}

	// Scenario 4: shared_ptr singleton lifetime stays valid across concurrent destroy_singleton.
	{
		DeferredShaderWarmup::destroy_singleton();
		CHECK_FALSE(static_cast<bool>(DeferredShaderWarmup::acquire_singleton()));
		std::shared_ptr<DeferredShaderWarmup> held = DeferredShaderWarmup::ensure_singleton();
		REQUIRE(static_cast<bool>(held));
		CHECK_EQ(DeferredShaderWarmup::acquire_singleton().get(), held.get());
		DeferredShaderWarmup::destroy_singleton();
		CHECK_FALSE(static_cast<bool>(DeferredShaderWarmup::acquire_singleton()));
		// Held reference remains safely usable until caller exits scope.
		CHECK(held->wait_idle_bounded(0));
		held->shutdown_and_wait();
		CHECK(held->is_shutting_down());
	}
}

TEST_CASE("[ParticlesExternalGuard] Grouped VariantDefine coverage for Guard (9 modes / 2 warmup + 6 lazy) and Indexed144 (5 modes / 2 warmup + 2 lazy)") {
	using RendererRD::ParticlesExternalGuard;
	using RendererRD::ParticlesExternalGuardIndexed144;

	// ParticlesExternalGuard: 3 startup warmup variants (groups 0..1) + 6 lazy VALIDATE* variants (groups 2..7).
	{
		const Vector<ShaderRD::VariantDefine> defines = ParticlesExternalGuard::build_variant_defines();
		REQUIRE_EQ(defines.size(), int(ParticlesExternalGuard::MODE_COUNT));
		uint32_t group_counts[ParticlesExternalGuard::GROUP_COUNT] = {};
		uint32_t lazy_validate_count = 0u;
		for (int i = 0; i < defines.size(); ++i) {
			const ShaderRD::VariantDefine &vd = defines[i];
			const ParticlesExternalGuard::Mode mode = ParticlesExternalGuard::Mode(i);
			CHECK_FALSE(vd.default_enabled);
			CHECK(vd.text.length() > 0);
			CHECK_EQ(vd.group, ParticlesExternalGuard::group_for_mode(mode));
			if (ParticlesExternalGuard::is_validate_mode(mode)) {
				CHECK(vd.group >= int(ParticlesExternalGuard::GROUP_COUNT));
				++lazy_validate_count;
			} else {
				REQUIRE(vd.group >= 0);
				REQUIRE(vd.group < int(ParticlesExternalGuard::GROUP_COUNT));
				++group_counts[vd.group];
				const bool is_fused = ParticlesExternalGuard::is_fused_mode(mode);
				if (is_fused) {
					CHECK_EQ(vd.group, int(ParticlesExternalGuard::FUSED_GROUP_INDEX));
				} else {
					CHECK_NE(vd.group, int(ParticlesExternalGuard::FUSED_GROUP_INDEX));
				}
			}
		}
		CHECK_EQ(group_counts[0], 2u);
		CHECK_EQ(group_counts[1], 1u);
		CHECK_EQ(lazy_validate_count, 6u);
		CHECK_EQ(group_counts[0] + group_counts[1] + lazy_validate_count, uint32_t(ParticlesExternalGuard::MODE_COUNT));
		CHECK_EQ(sizeof(ParticlesExternalGuard::PushConstant), 32u);
	}

	// ParticlesExternalGuardIndexed144: 3 startup warmup variants (groups 0..1) + 2 lazy VALIDATE* variants (groups 2..3).
	{
		const Vector<ShaderRD::VariantDefine> defines = ParticlesExternalGuardIndexed144::build_variant_defines();
		REQUIRE_EQ(defines.size(), int(ParticlesExternalGuardIndexed144::MODE_COUNT));
		uint32_t group_counts[ParticlesExternalGuardIndexed144::GROUP_COUNT] = {};
		uint32_t lazy_validate_count = 0u;
		for (int i = 0; i < defines.size(); ++i) {
			const ShaderRD::VariantDefine &vd = defines[i];
			const ParticlesExternalGuardIndexed144::Mode mode = ParticlesExternalGuardIndexed144::Mode(i);
			CHECK_FALSE(vd.default_enabled);
			CHECK(vd.text.length() > 0);
			CHECK_EQ(vd.group, ParticlesExternalGuardIndexed144::group_for_mode(mode));
			if (ParticlesExternalGuardIndexed144::is_validate_mode(mode)) {
				CHECK(vd.group >= int(ParticlesExternalGuardIndexed144::GROUP_COUNT));
				++lazy_validate_count;
			} else {
				REQUIRE(vd.group >= 0);
				REQUIRE(vd.group < int(ParticlesExternalGuardIndexed144::GROUP_COUNT));
				++group_counts[vd.group];
				const bool is_fused = ParticlesExternalGuardIndexed144::is_fused_mode(mode);
				if (is_fused) {
					CHECK_EQ(vd.group, int(ParticlesExternalGuardIndexed144::FUSED_GROUP_INDEX));
				} else {
					CHECK_NE(vd.group, int(ParticlesExternalGuardIndexed144::FUSED_GROUP_INDEX));
				}
			}
		}
		CHECK_EQ(group_counts[0], 2u);
		CHECK_EQ(group_counts[1], 1u);
		CHECK_EQ(lazy_validate_count, 2u);
		CHECK_EQ(group_counts[0] + group_counts[1] + lazy_validate_count, uint32_t(ParticlesExternalGuardIndexed144::MODE_COUNT));
		CHECK_EQ(sizeof(ParticlesExternalGuardIndexed144::PushConstant), 32u);
	}
}

#ifdef METAL_ENABLED
TEST_CASE("[Metal] failed PSO negative cache bounds/eviction and MDLazyLibrary error diagnostics") {
	String err;
	ERR_PRINT_OFF;
	const bool ok = metal_test_failed_pso_negative_cache_and_library_errors(err);
	ERR_PRINT_ON;
	INFO(err.utf8().get_data());
	CHECK(ok);
}
#endif

TEST_CASE("[RenderingDevice] Post-RAM-release pipeline cache overwrite guard") {
	// Before any RAM release, saves and overwrites are never blocked.
	CHECK_FALSE(RenderingDevice::should_skip_post_release_pipeline_cache_save(false, false, 0u));
	CHECK_FALSE(RenderingDevice::should_skip_post_release_pipeline_cache_save(false, true, 0u));
	CHECK_FALSE(RenderingDevice::should_skip_post_release_pipeline_cache_save(false, false, 16u));
	CHECK_FALSE(RenderingDevice::should_skip_post_release_pipeline_cache_overwrite(false, 64u, 8u * 1024u * 1024u));

	// After RAM release: skip save if RAM is still released OR no new dirty pipelines accumulated.
	CHECK(RenderingDevice::should_skip_post_release_pipeline_cache_save(true, true, 0u));
	CHECK(RenderingDevice::should_skip_post_release_pipeline_cache_save(true, true, 12u));
	CHECK(RenderingDevice::should_skip_post_release_pipeline_cache_save(true, false, 0u));
	// Allow save check to proceed only when RAM is no longer released and new dirty pipelines exist.
	CHECK_FALSE(RenderingDevice::should_skip_post_release_pipeline_cache_save(true, false, 1u));

	// File-size overwrite guard: never shrink an existing larger on-disk cache after RAM release.
	CHECK(RenderingDevice::should_skip_post_release_pipeline_cache_overwrite(true, 128u, 12u * 1024u * 1024u));
	CHECK(RenderingDevice::should_skip_post_release_pipeline_cache_overwrite(true, 0u, 64u));
	// Allow writing if no prior file exists on disk or the new blob is at least as large.
	CHECK_FALSE(RenderingDevice::should_skip_post_release_pipeline_cache_overwrite(true, 128u, 0u));
	CHECK_FALSE(RenderingDevice::should_skip_post_release_pipeline_cache_overwrite(true, 12u * 1024u * 1024u, 12u * 1024u * 1024u));
	CHECK_FALSE(RenderingDevice::should_skip_post_release_pipeline_cache_overwrite(true, 16u * 1024u * 1024u, 12u * 1024u * 1024u));
}

#ifdef VULKAN_ENABLED
TEST_CASE("[Vulkan] Descriptor pool floor uses 256 on mobile and desktop") {
	// Mobile (Android / iOS) floor raised to 256u to cut cold vkCreateDescriptorPool churn.
	CHECK_EQ(vulkan_resolve_max_descriptor_sets_per_pool(0u, true), 256u);
	CHECK_EQ(vulkan_resolve_max_descriptor_sets_per_pool(32u, true), 256u);
	CHECK_EQ(vulkan_resolve_max_descriptor_sets_per_pool(64u, true), 256u);
	CHECK_EQ(vulkan_resolve_max_descriptor_sets_per_pool(128u, true), 256u);
	CHECK_EQ(vulkan_resolve_max_descriptor_sets_per_pool(512u, true), 512u);

	// Desktop floor remains 256u.
	CHECK_EQ(vulkan_resolve_max_descriptor_sets_per_pool(0u, false), 256u);
	CHECK_EQ(vulkan_resolve_max_descriptor_sets_per_pool(64u, false), 256u);
	CHECK_EQ(vulkan_resolve_max_descriptor_sets_per_pool(255u, false), 256u);
	CHECK_EQ(vulkan_resolve_max_descriptor_sets_per_pool(256u, false), 256u);
	CHECK_EQ(vulkan_resolve_max_descriptor_sets_per_pool(512u, false), 512u);
}
#endif // VULKAN_ENABLED

TEST_CASE("[ForwardMobile] external_color_version_supported covers reactive and separate translucency versions") {
	using ShaderData = RendererSceneRenderImplementation::SceneShaderForwardMobile::ShaderData;
	using ShaderVersion = RendererSceneRenderImplementation::SceneShaderForwardMobile::ShaderVersion;

	// Standard color pass versions: supported for both opaque and transparent.
	CHECK(ShaderData::external_color_version_supported(ShaderVersion::SHADER_VERSION_COLOR_PASS, false));
	CHECK(ShaderData::external_color_version_supported(ShaderVersion::SHADER_VERSION_COLOR_PASS, true));
	CHECK(ShaderData::external_color_version_supported(ShaderVersion::SHADER_VERSION_LIGHTMAP_COLOR_PASS, false));
	CHECK(ShaderData::external_color_version_supported(ShaderVersion::SHADER_VERSION_LIGHTMAP_COLOR_PASS, true));

	// Fog-mask versions: opaque only.
	CHECK(ShaderData::external_color_version_supported(ShaderVersion::SHADER_VERSION_COLOR_FOG_MASK, false));
	CHECK_FALSE(ShaderData::external_color_version_supported(ShaderVersion::SHADER_VERSION_COLOR_FOG_MASK, true));
	CHECK(ShaderData::external_color_version_supported(ShaderVersion::SHADER_VERSION_LIGHTMAP_FOG_MASK, false));
	CHECK_FALSE(ShaderData::external_color_version_supported(ShaderVersion::SHADER_VERSION_LIGHTMAP_FOG_MASK, true));

	// Reactive versions: supported for both opaque and transparent.
	CHECK(ShaderData::external_color_version_supported(ShaderVersion::SHADER_VERSION_REACTIVE, false));
	CHECK(ShaderData::external_color_version_supported(ShaderVersion::SHADER_VERSION_REACTIVE, true));
	CHECK(ShaderData::external_color_version_supported(ShaderVersion::SHADER_VERSION_REACTIVE_LIGHTMAP, false));
	CHECK(ShaderData::external_color_version_supported(ShaderVersion::SHADER_VERSION_REACTIVE_LIGHTMAP, true));

	// Separate translucency versions: transparent only.
	CHECK_FALSE(ShaderData::external_color_version_supported(ShaderVersion::SHADER_VERSION_SEPARATE_TRANSLUCENCY, false));
	CHECK(ShaderData::external_color_version_supported(ShaderVersion::SHADER_VERSION_SEPARATE_TRANSLUCENCY, true));
	CHECK_FALSE(ShaderData::external_color_version_supported(ShaderVersion::SHADER_VERSION_SEPARATE_TRANSLUCENCY_LIGHTMAP, false));
	CHECK(ShaderData::external_color_version_supported(ShaderVersion::SHADER_VERSION_SEPARATE_TRANSLUCENCY_LIGHTMAP, true));

	// Non-color / multiview versions remain unsupported for external color-pass preparation.
	CHECK_FALSE(ShaderData::external_color_version_supported(ShaderVersion::SHADER_VERSION_SHADOW_PASS, false));
	CHECK_FALSE(ShaderData::external_color_version_supported(ShaderVersion::SHADER_VERSION_MOTION_VECTORS, true));
	CHECK_FALSE(ShaderData::external_color_version_supported(ShaderVersion::SHADER_VERSION_REACTIVE_MULTIVIEW, true));
	CHECK_FALSE(ShaderData::external_color_version_supported(ShaderVersion::SHADER_VERSION_SEPARATE_TRANSLUCENCY_MULTIVIEW, true));

	// Compacted external variant table skips impossible MULTIVIEW and DEPTH_PASS_WITH_MATERIAL entries.
	using SceneShader = RendererSceneRenderImplementation::SceneShaderForwardMobile;
	uint32_t supported_count = 0u;
	for (uint32_t sv = 0; sv < uint32_t(ShaderVersion::SHADER_VERSION_MAX); ++sv) {
		if (SceneShader::is_external_shader_version_supported(static_cast<ShaderVersion>(sv))) {
			++supported_count;
		}
	}
	CHECK_EQ(supported_count, 11u);
	CHECK_FALSE(SceneShader::is_external_shader_version_supported(ShaderVersion::SHADER_VERSION_DEPTH_PASS_WITH_MATERIAL));
	CHECK_FALSE(SceneShader::is_external_shader_version_supported(ShaderVersion::SHADER_VERSION_COLOR_PASS_MULTIVIEW));
	CHECK_FALSE(SceneShader::is_external_shader_version_supported(ShaderVersion::SHADER_VERSION_LIGHTMAP_COLOR_PASS_MULTIVIEW));
	CHECK_FALSE(SceneShader::is_external_shader_version_supported(ShaderVersion::SHADER_VERSION_SHADOW_PASS_MULTIVIEW));
	CHECK_FALSE(SceneShader::is_external_shader_version_supported(ShaderVersion::SHADER_VERSION_MOTION_VECTORS_MULTIVIEW));
	CHECK_FALSE(SceneShader::is_external_shader_version_supported(ShaderVersion::SHADER_VERSION_COLOR_FOG_MASK_MULTIVIEW));
	CHECK_FALSE(SceneShader::is_external_shader_version_supported(ShaderVersion::SHADER_VERSION_LIGHTMAP_FOG_MASK_MULTIVIEW));
	CHECK_FALSE(SceneShader::is_external_shader_version_supported(ShaderVersion::SHADER_VERSION_REACTIVE_MULTIVIEW));
	CHECK_FALSE(SceneShader::is_external_shader_version_supported(ShaderVersion::SHADER_VERSION_REACTIVE_LIGHTMAP_MULTIVIEW));
	CHECK_FALSE(SceneShader::is_external_shader_version_supported(ShaderVersion::SHADER_VERSION_SEPARATE_TRANSLUCENCY_MULTIVIEW));
	CHECK_FALSE(SceneShader::is_external_shader_version_supported(ShaderVersion::SHADER_VERSION_SEPARATE_TRANSLUCENCY_LIGHTMAP_MULTIVIEW));
}

TEST_CASE("[RenderingDevice][AngeUnified] Directional shadow scroll planner matches shadow_mtx UV and partitions rect") {
	using Scroll = RendererSceneRenderImplementation::AngeDirectionalShadowScroll;

	constexpr float atlas_size = 2048.0f;
	constexpr float half_extent = 16.0f;
	const Projection ortho = Projection::create_orthogonal(-half_extent, half_extent, -half_extent, half_extent, 0.0f, 128.0f);
	const Basis sun_basis = Basis::from_euler(Vector3(-0.72f, 0.45f, 0.13f)).orthonormalized();
	const Transform3D prev_xform(sun_basis, Vector3(12.5f, 34.0f, -8.25f));

	auto build_shadow_mtx = [&](const Rect2i &p_rect, const Projection &p_proj, const Transform3D &p_xform) -> Projection {
		Projection correction;
		correction.set_depth_correction(false, true, false);
		Projection bias;
		bias.set_light_bias();
		Rect2 rect_norm(Vector2(p_rect.position) / atlas_size, Vector2(p_rect.size) / atlas_size);
		Projection rectm;
		rectm.set_light_atlas_rect(rect_norm);
		return rectm * bias * (correction * p_proj) * Projection(p_xform.affine_inverse());
	};

	auto project_atlas_px = [&](const Projection &p_shadow_mtx, const Vector3 &p_world) -> Vector2 {
		const Vector4 uv = p_shadow_mtx.xform(Vector4(p_world.x, p_world.y, p_world.z, 1.0f));
		return Vector2(uv.x * atlas_size, uv.y * atlas_size);
	};

	const Rect2i cascade_rects[] = {
		Rect2i(0, 0, 1024, 1024),
		Rect2i(1024, 1024, 1024, 1024),
	};
	const Vector2i texel_shifts[] = {
		Vector2i(5, 7),
		Vector2i(5, -7),
		Vector2i(-5, 7),
		Vector2i(-5, -7),
		Vector2i(4, 0),
		Vector2i(0, -6),
	};
	const Vector3 probe_world_points[] = {
		prev_xform.xform(Vector3(0.0f, 0.0f, -40.0f)),
		prev_xform.xform(Vector3(4.5f, -3.25f, -25.0f)),
		prev_xform.xform(Vector3(-6.0f, 5.5f, -72.0f)),
	};

	for (const Rect2i &rect : cascade_rects) {
		const float texel_world_x = (2.0f * half_extent) / float(rect.size.x);
		const float texel_world_y = (2.0f * half_extent) / float(rect.size.y);
		const Projection prev_mtx = build_shadow_mtx(rect, ortho, prev_xform);

		for (const Vector2i &expected_shift : texel_shifts) {
			// Light-space origin translation opposite to expected pixel shift.
			const Vector3 delta_light(-float(expected_shift.x) * texel_world_x, -float(expected_shift.y) * texel_world_y, 0.0f);
			const Transform3D cur_xform(sun_basis, prev_xform.origin + sun_basis.xform(delta_light));
			const Scroll plan = Scroll::plan(rect, ortho, prev_xform, ortho, cur_xform);

			REQUIRE(plan.can_scroll);
			CHECK_EQ(plan.shift_x, expected_shift.x);
			CHECK_EQ(plan.shift_y, expected_shift.y);

			const Projection cur_mtx = build_shadow_mtx(rect, ortho, cur_xform);
			for (const Vector3 &world_p : probe_world_points) {
				const Vector2 prev_px = project_atlas_px(prev_mtx, world_p);
				const Vector2 cur_px = project_atlas_px(cur_mtx, world_p);
				CHECK(Math::abs((cur_px.x - prev_px.x) - float(plan.shift_x)) < 1e-3f);
				CHECK(Math::abs((cur_px.y - prev_px.y) - float(plan.shift_y)) < 1e-3f);

				// Texture copy src_copy -> dst_copy must move prev_px onto cur_px identically.
				const Vector2 offset_in_src = prev_px - Vector2(plan.src_copy.position);
				const Vector2 offset_in_dst = cur_px - Vector2(plan.dst_copy.position);
				CHECK(offset_in_src.distance_to(offset_in_dst) < 1e-3f);
			}

			// Verify src_copy, dst_copy, and strips partition rect cleanly with zero overlap.
			CHECK(rect.encloses(plan.src_copy));
			CHECK(rect.encloses(plan.dst_copy));
			CHECK_EQ(plan.src_copy.size, plan.dst_copy.size);
			REQUIRE(plan.strip_count >= 1u);
			REQUIRE(plan.strip_count <= 2u);

			int64_t total_area = plan.dst_copy.get_area();
			for (uint32_t s = 0; s < plan.strip_count; s++) {
				CHECK(rect.encloses(plan.strips[s]));
				CHECK(plan.strips[s].has_area());
				CHECK_FALSE(plan.dst_copy.intersects(plan.strips[s]));
				total_area += plan.strips[s].get_area();
			}
			if (plan.strip_count == 2u) {
				CHECK_FALSE(plan.strips[0].intersects(plan.strips[1]));
			}
			CHECK_EQ(total_area, int64_t(rect.get_area()));
		}

		// Reject sub-texel shift, light-space Z shift, and oversized shift (> size / 3).
		{
			const Transform3D sub_texel(sun_basis, prev_xform.origin + sun_basis.xform(Vector3(0.35f * texel_world_x, 0.0f, 0.0f)));
			CHECK_FALSE(Scroll::plan(rect, ortho, prev_xform, ortho, sub_texel).can_scroll);

			const Transform3D z_shifted(sun_basis, prev_xform.origin + sun_basis.xform(Vector3(texel_world_x, 0.0f, 0.5f)));
			CHECK_FALSE(Scroll::plan(rect, ortho, prev_xform, ortho, z_shifted).can_scroll);

			const Transform3D huge_shift(sun_basis, prev_xform.origin + sun_basis.xform(Vector3(400.0f * texel_world_x, 0.0f, 0.0f)));
			CHECK_FALSE(Scroll::plan(rect, ortho, prev_xform, ortho, huge_shift).can_scroll);
		}
	}
}

TEST_CASE("[RenderingDeviceDriver] ScopedScudoPurgeDefer coalesces nested mid-drain purges into one flush on exit") {
	static int s_purge_calls = 0;
	auto cb = []() { ++s_purge_calls; };
	s_purge_calls = 0;
	struct ScudoCbRestoreGuard {
		RenderingDeviceDriver::ScudoPurgeFn prev = nullptr;
		explicit ScudoCbRestoreGuard(RenderingDeviceDriver::ScudoPurgeFn p_prev) :
				prev(p_prev) {}
		~ScudoCbRestoreGuard() {
			(void)RenderingDeviceDriver::scudo_purge_swap_callback_for_test(prev);
		}
	};
	ScudoCbRestoreGuard restore_guard(RenderingDeviceDriver::scudo_purge_swap_callback_for_test(cb));

	// Outside any defer scope, record returns false.
	CHECK_FALSE(RenderingDeviceDriver::scudo_purge_defer_record_if_active());
	CHECK_EQ(s_purge_calls, 0);

	// Empty scope does not purge.
	{
		RenderingDeviceDriver::ScopedScudoPurgeDefer outer;
		(void)outer;
	}
	CHECK_EQ(s_purge_calls, 0);

	// Nested scope records multiple pending requests and flushes once on outermost exit.
	{
		RenderingDeviceDriver::ScopedScudoPurgeDefer outer;
		CHECK(RenderingDeviceDriver::scudo_purge_defer_record_if_active());
		{
			RenderingDeviceDriver::ScopedScudoPurgeDefer inner;
			CHECK(RenderingDeviceDriver::scudo_purge_defer_record_if_active());
			CHECK(RenderingDeviceDriver::scudo_purge_defer_record_if_active());
			CHECK_EQ(s_purge_calls, 0);
		}
		// Inner exit must not flush yet.
		CHECK_EQ(s_purge_calls, 0);
	}
	CHECK_EQ(s_purge_calls, 1);

	// Outside again -> pending was cleared.
	CHECK_FALSE(RenderingDeviceDriver::scudo_purge_defer_record_if_active());
	CHECK_EQ(s_purge_calls, 1);

	// Concurrent stress test: overlapping defer scopes + record_if_active must never lose a pending purge.
	s_purge_calls = 0;
	for (int iter = 0; iter < 200; ++iter) {
		std::atomic<bool> start{ false };
		std::atomic<int> recorded_active{ 0 };
		Thread t1;
		Thread t2;
		struct Ctx {
			std::atomic<bool> *start;
			std::atomic<int> *recorded_active;
		} ctx{ &start, &recorded_active };
		t1.start([](void *p_ud) {
			Ctx *c = static_cast<Ctx *>(p_ud);
			while (!c->start->load(std::memory_order_acquire)) {
			}
			RenderingDeviceDriver::ScopedScudoPurgeDefer d;
			if (RenderingDeviceDriver::scudo_purge_defer_record_if_active()) {
				c->recorded_active->fetch_add(1, std::memory_order_relaxed);
			}
		},
				&ctx);
		t2.start([](void *p_ud) {
			Ctx *c = static_cast<Ctx *>(p_ud);
			while (!c->start->load(std::memory_order_acquire)) {
			}
			if (RenderingDeviceDriver::scudo_purge_defer_record_if_active()) {
				c->recorded_active->fetch_add(1, std::memory_order_relaxed);
			}
		},
				&ctx);
		start.store(true, std::memory_order_release);
		t1.wait_to_finish();
		t2.wait_to_finish();
		CHECK(recorded_active.load(std::memory_order_relaxed) >= 1);
	}
	CHECK_EQ(s_purge_calls, 200);
}

#ifdef METAL_ENABLED
TEST_CASE("[ShaderRD][ParticlesExternalGuard] Lazy MODE_VALIDATE* compile completes without deadlocking while RD::_thread_safe_ is held") {
	using RendererRD::ParticlesExternalGuard;
	using RendererRD::ParticlesExternalGuardIndexed144;

	RenderingContextDriverMetal *ctx = nullptr;
	RenderingDevice *owned_rd = nullptr;
	RenderingDevice *target_rd = RenderingDevice::get_singleton();
	if (target_rd == nullptr) {
		ctx = memnew(RenderingContextDriverMetal);
		const Error ctx_err = ctx->initialize();
		if (ctx_err != OK) {
			memdelete(ctx);
			FAIL("RenderingContextDriverMetal::initialize() failed");
		}
		owned_rd = memnew(RenderingDevice);
		const Error rd_err = owned_rd->initialize(ctx, DisplayServerEnums::INVALID_WINDOW_ID);
		if (rd_err != OK) {
			memdelete(owned_rd);
			memdelete(ctx);
			FAIL("RenderingDevice::initialize() failed");
		}
		target_rd = owned_rd;
	}
	REQUIRE(target_rd != nullptr);

	ParticlesExternalGuard guard;
	ParticlesExternalGuardIndexed144 guard_144;
	const Error g_err = guard.prepare_pipelines_standalone_rd();
	const Error g144_err = guard_144.prepare_pipelines_standalone_rd();
	if (g_err == OK && g144_err == OK) {
		// Hold RD::_thread_safe_ on the calling render thread (matching
		// production_finalize_output() holding it across get_pipeline(VALIDATE*)).
		// Wave 8.1 Fix A: uncompiled MODE_VALIDATE* lookups are strictly non-blocking,
		// return RID(), and enqueue background prewarm instead of stalling or deadlocking.
		CHECK_FALSE(guard.has_pending_validate_prewarm());
		CHECK_FALSE(guard_144.has_pending_validate_prewarm());
		TestShaderCompilePolicyAccess::lock_rd_thread_safe(target_rd);
		const RID miss_guard_shader = guard.get_shader(ParticlesExternalGuard::VALIDATE);
		const RID miss_guard_pipe = guard.get_pipeline(ParticlesExternalGuard::VALIDATE);
		const RID miss_guard144_shader = guard_144.get_shader(ParticlesExternalGuardIndexed144::VALIDATE);
		const RID miss_guard144_pipe = guard_144.get_pipeline(ParticlesExternalGuardIndexed144::VALIDATE);
		TestShaderCompilePolicyAccess::unlock_rd_thread_safe(target_rd);

		CHECK(miss_guard_shader.is_null());
		CHECK(miss_guard_pipe.is_null());
		CHECK(miss_guard144_shader.is_null());
		CHECK(miss_guard144_pipe.is_null());
		CHECK(guard.has_pending_validate_prewarm());
		CHECK(guard_144.has_pending_validate_prewarm());
		CHECK_FALSE(guard.is_validate_mode_failed(ParticlesExternalGuard::VALIDATE));
		CHECK_FALSE(guard_144.is_validate_mode_failed(ParticlesExternalGuardIndexed144::VALIDATE));

		// Requested-only async prewarm completes ONLY VALIDATE (not unrequested modes).
		bool guard_done = false;
		bool guard144_done = false;
		for (int iter = 0; iter < 5000 && (!guard_done || !guard144_done); ++iter) {
			if (!guard_done && guard.step_post_ready_validate_prewarm(false) == ParticlesExternalGuard::AsyncStepStatus::COMPLETED) {
				guard_done = true;
			}
			if (!guard144_done && guard_144.step_post_ready_validate_prewarm(false) == ParticlesExternalGuardIndexed144::AsyncStepStatus::COMPLETED) {
				guard144_done = true;
			}
			OS::get_singleton()->delay_usec(1000);
		}
		CHECK(guard_done);
		CHECK(guard144_done);
		CHECK_EQ(guard.get_prewarm_completed_validate_mask(), 1u << uint32_t(ParticlesExternalGuard::VALIDATE));
		CHECK_EQ(guard_144.get_prewarm_completed_validate_mask(), 1u << uint32_t(ParticlesExternalGuardIndexed144::VALIDATE));
		CHECK_FALSE(guard.has_pending_validate_prewarm());
		CHECK_FALSE(guard_144.has_pending_validate_prewarm());

		// Once compiled asynchronously, reads succeed cleanly even while RD::_thread_safe_ is held.
		TestShaderCompilePolicyAccess::lock_rd_thread_safe(target_rd);
		const RID guard_validate_shader = guard.get_shader(ParticlesExternalGuard::VALIDATE);
		const RID guard_validate_pipe = guard.get_pipeline(ParticlesExternalGuard::VALIDATE);
		const RID guard144_validate_shader = guard_144.get_shader(ParticlesExternalGuardIndexed144::VALIDATE);
		const RID guard144_validate_pipe = guard_144.get_pipeline(ParticlesExternalGuardIndexed144::VALIDATE);
		TestShaderCompilePolicyAccess::unlock_rd_thread_safe(target_rd);

		CHECK(guard_validate_shader.is_valid());
		CHECK(guard_validate_pipe.is_valid());
		CHECK(guard144_validate_shader.is_valid());
		CHECK(guard144_validate_pipe.is_valid());

		// Calling again hits the cached path cleanly.
		CHECK_EQ(guard.get_pipeline(ParticlesExternalGuard::VALIDATE), guard_validate_pipe);
		CHECK_EQ(guard_144.get_pipeline(ParticlesExternalGuardIndexed144::VALIDATE), guard144_validate_pipe);
	} else {
		const String dev_name = target_rd->get_device_name();
		if (dev_name.to_lower().contains("paravirtual") || !dev_name.contains("Apple M")) {
			MESSAGE("Skipping Metal external guard compile test on non-Tier2/virtual GPU: ", dev_name);
		} else {
			CHECK_EQ(g_err, OK);
			CHECK_EQ(g144_err, OK);
		}
	}

	if (g_err == OK) {
		CHECK_EQ(guard.release_pipelines_standalone_rd(), OK);
	}
	if (g144_err == OK) {
		CHECK_EQ(guard_144.release_pipelines_standalone_rd(), OK);
	}
	if (owned_rd != nullptr) {
		owned_rd->finalize();
		memdelete(owned_rd);
		memdelete(ctx);
	}
}

TEST_CASE("[Wave8][MetalCache] Compute archive reopen policy, 4-layer overflow selection, and non-destructive rotation") {
	using Mode = RenderingDeviceDriverMetal::PipelineCacheMode;

	// 1. Reopen policy: RELEASE_AFTER_WARMUP permanent release MUST block even p_enable_disk == true.
	CHECK_FALSE(RenderingDeviceDriverMetal::compute_archive_should_reopen(Mode::DISABLED, false, false, 0, 100, 60, true));
	CHECK_FALSE(RenderingDeviceDriverMetal::compute_archive_should_reopen(Mode::RELEASE_AFTER_WARMUP, true, false, 0, 1000, 60, true));
	CHECK_FALSE(RenderingDeviceDriverMetal::compute_archive_should_reopen(Mode::RELEASE_AFTER_WARMUP, true, false, 0, 1000, 60, false));

	// Transient RAM release (pipeline_cache_release_ram()) must NOT poison future world switches:
	// block passive probes and pre-cooldown reopens, allow explicit disk reopen after cooldown.
	CHECK_FALSE(RenderingDeviceDriverMetal::compute_archive_should_reopen(Mode::RELEASE_AFTER_WARMUP, false, true, 10, 100, 60, false));
	CHECK_FALSE(RenderingDeviceDriverMetal::compute_archive_should_reopen(Mode::RELEASE_AFTER_WARMUP, false, true, 10, 50, 60, true));
	CHECK(RenderingDeviceDriverMetal::compute_archive_should_reopen(Mode::RELEASE_AFTER_WARMUP, false, true, 10, 70, 60, true));
	CHECK(RenderingDeviceDriverMetal::compute_archive_should_reopen(Mode::PERSIST, false, true, 100, 160, 60, true));
	CHECK_FALSE(RenderingDeviceDriverMetal::compute_archive_should_reopen(Mode::PERSIST, false, true, 100, 120, 60, true));
	// Wrap-safe unsigned cooldown check across UINT32_MAX frame rollover.
	CHECK_FALSE(RenderingDeviceDriverMetal::compute_archive_should_reopen(Mode::PERSIST, false, true, UINT32_MAX - 10u, 10u, 60, true));
	CHECK(RenderingDeviceDriverMetal::compute_archive_should_reopen(Mode::PERSIST, false, true, UINT32_MAX - 10u, 60u, 60, true));

	// 2. 4-layer write slot selection avoids silent layer-3 overwrite, preserves base layer 0, and never picks shipped AOT.
	bool overflow = false;
	const bool no_shipped[4] = { false, false, false, false };
	const bool partial_exists[4] = { true, true, false, true };
	const uint64_t partial_mtimes[4] = { 10, 20, 0, 30 };
	CHECK_EQ(RenderingDeviceDriverMetal::select_archive_write_layer_index(partial_exists, partial_mtimes, no_shipped, 4, overflow), 2u);
	CHECK_FALSE(overflow);

	const bool full_exists[4] = { true, true, true, true };
	const uint64_t full_mtimes[4] = { 1, 500, 100, 900 };
	CHECK_EQ(RenderingDeviceDriverMetal::select_archive_write_layer_index(full_exists, full_mtimes, no_shipped, 4, overflow), 2u);
	CHECK(overflow);

	const bool some_shipped[4] = { true, true, false, false };
	CHECK_EQ(RenderingDeviceDriverMetal::select_archive_write_layer_index(full_exists, full_mtimes, some_shipped, 4, overflow), 2u);
	CHECK(overflow);

	const bool oldest_shipped[4] = { true, true, true, false };
	CHECK_EQ(RenderingDeviceDriverMetal::select_archive_write_layer_index(full_exists, full_mtimes, oldest_shipped, 4, overflow), 3u);
	CHECK(overflow);

	const bool all_shipped[4] = { true, true, true, true };
	CHECK_EQ(RenderingDeviceDriverMetal::select_archive_write_layer_index(full_exists, full_mtimes, all_shipped, 4, overflow), 4u);
	CHECK(overflow);

	// 3. Non-destructive rotation preserves valid PSOs in .gen1 and keeps .gen1 when primary is oversized.
	const String root = TestUtils::get_temp_path("wave8_metal_cache_rotation_test");
	DirAccess::make_dir_recursive_absolute(root);
	const String cache_path = root.path_join("compute_pipelines.test.cache");
	const String gen1_path = cache_path + ".gen1";
	if (FileAccess::exists(cache_path)) {
		DirAccess::remove_absolute(cache_path);
	}
	if (FileAccess::exists(gen1_path)) {
		DirAccess::remove_absolute(gen1_path);
	}

	PackedByteArray valid_data;
	valid_data.resize(128);
	memset(valid_data.ptrw(), 0x5A, 128);
	{
		Ref<FileAccess> f = FileAccess::open(cache_path, FileAccess::WRITE);
		REQUIRE(f.is_valid());
		f->store_buffer(valid_data);
	}
	CHECK(RenderingDeviceDriverMetal::rotate_cache_generation_file_non_destructive(cache_path, 4096));
	CHECK_FALSE(FileAccess::exists(cache_path));
	REQUIRE(FileAccess::exists(gen1_path));
	CHECK_EQ(FileAccess::get_size(gen1_path), 128);

	// Now write an oversized primary file: rotation must drop the oversized primary while keeping valid .gen1!
	PackedByteArray huge_data;
	huge_data.resize(8192);
	memset(huge_data.ptrw(), 0xEE, 8192);
	{
		Ref<FileAccess> f = FileAccess::open(cache_path, FileAccess::WRITE);
		REQUIRE(f.is_valid());
		f->store_buffer(huge_data);
	}
	CHECK(RenderingDeviceDriverMetal::rotate_cache_generation_file_non_destructive(cache_path, 4096));
	CHECK_FALSE(FileAccess::exists(cache_path));
	REQUIRE(FileAccess::exists(gen1_path));
	CHECK_EQ(FileAccess::get_size(gen1_path), 128);

	// Empty 0-byte primary file must also be treated as invalid and preserve valid .gen1.
	{
		Ref<FileAccess> f = FileAccess::open(cache_path, FileAccess::WRITE);
		REQUIRE(f.is_valid());
	}
	CHECK(RenderingDeviceDriverMetal::rotate_cache_generation_file_non_destructive(cache_path, 4096));
	CHECK_FALSE(FileAccess::exists(cache_path));
	REQUIRE(FileAccess::exists(gen1_path));
	CHECK_EQ(FileAccess::get_size(gen1_path), 128);

	DirAccess::remove_absolute(gen1_path);
	DirAccess::remove_absolute(root);
}

TEST_CASE("[Wave8][ParticlesExternalGuard] Post-ready async MODE_VALIDATE* prewarm is non-blocking for startup status and deadlock-safe") {
	using RendererRD::DeferredShaderWarmup;
	using RendererRD::ParticlesExternalGuard;
	using RendererRD::ParticlesExternalGuardIndexed144;

	CHECK_EQ(ParticlesExternalGuard::GROUP_COUNT, 2u);
	CHECK_EQ(ParticlesExternalGuardIndexed144::GROUP_COUNT, 2u);

	// Verify optional_post_ready task does NOT block DeferredShaderWarmup::get_status() `done`,
	// and runs strictly AFTER required tasks even when registered BEFORE them.
	DeferredShaderWarmup warmup;
	warmup.set_startup_defer_frames(0);
	std::atomic<int> optional_steps{ 0 };
	std::atomic<int> required_steps{ 0 };

	DeferredShaderWarmup::TaskCallbacks opt_cb;
	opt_cb.name = "OptPostReady";
	opt_cb.optional_post_ready = true;
	opt_cb.userdata = &optional_steps;
	opt_cb.step_fn = [](void *p_ud, bool) {
		auto *cnt = static_cast<std::atomic<int> *>(p_ud);
		return cnt->fetch_add(1, std::memory_order_acq_rel) >= 1
				? DeferredShaderWarmup::StepResult::DONE
				: DeferredShaderWarmup::StepResult::IN_PROGRESS;
	};
	opt_cb.progress_fn = [](void *) { return DeferredShaderWarmup::Progress{ 0u, 6u, false }; };
	warmup.register_task(opt_cb);

	DeferredShaderWarmup::TaskCallbacks required_cb;
	required_cb.name = "Req";
	required_cb.userdata = &required_steps;
	required_cb.step_fn = [](void *p_ud, bool) {
		auto *cnt = static_cast<std::atomic<int> *>(p_ud);
		return cnt->fetch_add(1, std::memory_order_acq_rel) >= 0
				? DeferredShaderWarmup::StepResult::DONE
				: DeferredShaderWarmup::StepResult::IN_PROGRESS;
	};
	required_cb.progress_fn = [](void *) { return DeferredShaderWarmup::Progress{ 1u, 1u, true }; };
	warmup.register_task(required_cb);

	bool done = false;
	uint32_t completed = 0;
	uint32_t total = 0;
	bool paused = false;
	CHECK(warmup.get_status(done, completed, total, paused));
	CHECK(done);
	CHECK_EQ(completed, 1u);
	CHECK_EQ(total, 1u);

	warmup.step(false);
	CHECK_EQ(required_steps.load(std::memory_order_acquire), 1);
	CHECK_EQ(optional_steps.load(std::memory_order_acquire), 1);
	warmup.step(false);
	CHECK_EQ(optional_steps.load(std::memory_order_acquire), 2);
	warmup.shutdown_and_wait();

	// Verify DeferredShaderWarmup priority ordering: optional_post_ready tasks with
	// has_priority_work() == true run strictly BEFORE unrequested optional tasks even
	// when registered later.
	{
		DeferredShaderWarmup prio_warmup;
		prio_warmup.set_startup_defer_frames(0);
		std::atomic<int> unrequested_steps{ 0 };
		std::atomic<int> priority_steps{ 0 };

		DeferredShaderWarmup::TaskCallbacks unreq_cb;
		unreq_cb.name = "UnreqGuard";
		unreq_cb.optional_post_ready = true;
		unreq_cb.userdata = &unrequested_steps;
		unreq_cb.has_priority_work = [](void *) { return false; };
		unreq_cb.step_fn = [](void *p_ud, bool) {
			static_cast<std::atomic<int> *>(p_ud)->fetch_add(1, std::memory_order_acq_rel);
			return DeferredShaderWarmup::StepResult::IDLE;
		};
		prio_warmup.register_task(unreq_cb);

		DeferredShaderWarmup::TaskCallbacks prio_cb;
		prio_cb.name = "PrioGuard144";
		prio_cb.optional_post_ready = true;
		prio_cb.userdata = &priority_steps;
		prio_cb.has_priority_work = [](void *p_ud) {
			return static_cast<std::atomic<int> *>(p_ud)->load(std::memory_order_acquire) == 0;
		};
		prio_cb.step_fn = [](void *p_ud, bool) {
			static_cast<std::atomic<int> *>(p_ud)->fetch_add(1, std::memory_order_acq_rel);
			return DeferredShaderWarmup::StepResult::IDLE;
		};
		prio_warmup.register_task(prio_cb);

		prio_warmup.step(false);
		CHECK_EQ(priority_steps.load(std::memory_order_acquire), 1);
		CHECK_EQ(unrequested_steps.load(std::memory_order_acquire), 0);

		// Re-triggering works cleanly because IDLE never marked the entry finished.
		priority_steps.store(0, std::memory_order_release);
		prio_warmup.step(false);
		CHECK_EQ(priority_steps.load(std::memory_order_acquire), 1);
		CHECK_EQ(unrequested_steps.load(std::memory_order_acquire), 0);

		// mark_high_priority_pending() is lock-free and never invokes step_fn inline, while
		// setting high_priority_requested so the next end_frame() bypasses startup_defer_frames (5).
		std::atomic<int> async_steps{ 0 };
		DeferredShaderWarmup async_warmup;
		async_warmup.set_startup_defer_frames(5u);
		DeferredShaderWarmup::TaskCallbacks async_cb;
		async_cb.name = "AsyncHighPrio";
		async_cb.optional_post_ready = true;
		async_cb.userdata = &async_steps;
		async_cb.has_priority_work = [](void *p_ud) {
			return static_cast<std::atomic<int> *>(p_ud)->load(std::memory_order_acquire) == 0;
		};
		async_cb.step_fn = [](void *p_ud, bool) {
			static_cast<std::atomic<int> *>(p_ud)->fetch_add(1, std::memory_order_acq_rel);
			return DeferredShaderWarmup::StepResult::IDLE;
		};
		async_warmup.register_task(async_cb);
		async_warmup.mark_high_priority_pending();
		CHECK_EQ(async_steps.load(std::memory_order_acquire), 0);
		async_warmup.on_frame_presented();
		CHECK_EQ(async_steps.load(std::memory_order_acquire), 1);
		async_warmup.shutdown_and_wait();

		prio_warmup.shutdown_and_wait();
	}

	// Real Metal RD test: requested-only prewarm compiles ONLY VALIDATE_NO_MOTION,
	// allows later re-triggering for a new mode, and serves reads while RD::_thread_safe_ is held.
	RenderingContextDriverMetal *ctx = nullptr;
	RenderingDevice *owned_rd = nullptr;
	RenderingDevice *target_rd = RenderingDevice::get_singleton();
	if (target_rd == nullptr) {
		ctx = memnew(RenderingContextDriverMetal);
		REQUIRE_EQ(ctx->initialize(), OK);
		owned_rd = memnew(RenderingDevice);
		REQUIRE_EQ(owned_rd->initialize(ctx, DisplayServerEnums::INVALID_WINDOW_ID), OK);
		target_rd = owned_rd;
	}

	ParticlesExternalGuard guard;
	const Error g_err = guard.prepare_pipelines_standalone_rd();
	if (g_err != OK) {
		const String dev_name = target_rd->get_device_name();
		if (dev_name.to_lower().contains("paravirtual") || !dev_name.contains("Apple M")) {
			MESSAGE("Skipping Metal external guard async prewarm test on non-Tier2/virtual GPU: ", dev_name);
		} else {
			CHECK_EQ(g_err, OK);
		}
		if (owned_rd != nullptr) {
			owned_rd->finalize();
			memdelete(owned_rd);
			memdelete(ctx);
		}
		return;
	}

	// With zero requests, step_post_ready_validate_prewarm() compiles nothing speculatively.
	CHECK_FALSE(guard.has_pending_validate_prewarm());
	CHECK_EQ(guard.step_post_ready_validate_prewarm(false), ParticlesExternalGuard::AsyncStepStatus::COMPLETED);
	CHECK_EQ(guard.get_prewarm_completed_validate_mask(), 0u);

	guard.request_validate_prewarm(1u << uint32_t(ParticlesExternalGuard::VALIDATE_NO_MOTION));
	CHECK(guard.has_pending_validate_prewarm());

	bool completed_prewarm = false;
	for (int iter = 0; iter < 5000; ++iter) {
		const ParticlesExternalGuard::AsyncStepStatus st = guard.step_post_ready_validate_prewarm(false);
		if (st == ParticlesExternalGuard::AsyncStepStatus::COMPLETED) {
			completed_prewarm = true;
			break;
		}
		if (st == ParticlesExternalGuard::AsyncStepStatus::FAILED) {
			break;
		}
		OS::get_singleton()->delay_usec(1000);
	}
	CHECK(completed_prewarm);
	CHECK_EQ(guard.get_prewarm_completed_validate_mask(), 1u << uint32_t(ParticlesExternalGuard::VALIDATE_NO_MOTION));
	CHECK_FALSE(guard.has_pending_validate_prewarm());

	// Re-trigger with a newly requested bit: compiles ONLY that additional mode.
	guard.request_validate_prewarm(1u << uint32_t(ParticlesExternalGuard::VALIDATE_AUX));
	CHECK(guard.has_pending_validate_prewarm());
	bool completed_retrigger = false;
	for (int iter = 0; iter < 5000; ++iter) {
		const ParticlesExternalGuard::AsyncStepStatus st = guard.step_post_ready_validate_prewarm(false);
		if (st == ParticlesExternalGuard::AsyncStepStatus::COMPLETED) {
			completed_retrigger = true;
			break;
		}
		if (st == ParticlesExternalGuard::AsyncStepStatus::FAILED) {
			break;
		}
		OS::get_singleton()->delay_usec(1000);
	}
	CHECK(completed_retrigger);
	const uint32_t expected_mask = (1u << uint32_t(ParticlesExternalGuard::VALIDATE_NO_MOTION)) | (1u << uint32_t(ParticlesExternalGuard::VALIDATE_AUX));
	CHECK_EQ(guard.get_prewarm_completed_validate_mask(), expected_mask);

	TestShaderCompilePolicyAccess::lock_rd_thread_safe(target_rd);
	const RID warm_pipe = guard.get_pipeline(ParticlesExternalGuard::VALIDATE_NO_MOTION);
	const RID cold_pipe = guard.get_pipeline(ParticlesExternalGuard::VALIDATE_INSTANCE64);
	TestShaderCompilePolicyAccess::unlock_rd_thread_safe(target_rd);
	CHECK(warm_pipe.is_valid());
	CHECK(cold_pipe.is_null());
	CHECK(guard.has_pending_validate_prewarm());

	guard.request_cancel_and_wait_async();
	CHECK_EQ(guard.release_pipelines_standalone_rd(), OK);
	if (owned_rd != nullptr) {
		owned_rd->finalize();
		memdelete(owned_rd);
		memdelete(ctx);
	}
}
#endif

TEST_CASE("[Wave8][WaveDAG] Subrange PersistentSetKey distinction, normalization, and barrier elision") {
	using GDExtensionDeviceExit::normalize_persistent_set_range;
	using GDExtensionDeviceExit::PersistentSetKey;
	using GDExtensionDeviceExit::PersistentSetKeyHasher;
	using GDExtensionDeviceExit::wave_ranges_overlap;

	uint64_t off = 99;
	uint64_t sz = 99;
	CHECK(normalize_persistent_set_range(0, 0, 4096, off, sz));
	CHECK_EQ(off, 0u);
	CHECK_EQ(sz, 0u);
	CHECK(normalize_persistent_set_range(0, 4096, 4096, off, sz));
	CHECK_EQ(off, 0u);
	CHECK_EQ(sz, 0u);
	CHECK(normalize_persistent_set_range(0, UINT64_MAX, 4096, off, sz));
	CHECK_EQ(off, 0u);
	CHECK_EQ(sz, 0u);
	CHECK(normalize_persistent_set_range(256, 512, 4096, off, sz));
	CHECK_EQ(off, 256u);
	CHECK_EQ(sz, 512u);

	// Reject invalid non-zero offset with unknown/WHOLE_SIZE and overflow ranges.
	CHECK_FALSE(normalize_persistent_set_range(256, 0, 4096, off, sz));
	CHECK_FALSE(normalize_persistent_set_range(256, UINT64_MAX, 4096, off, sz));
	CHECK_FALSE(normalize_persistent_set_range(4096, 4, 4096, off, sz));
	CHECK_FALSE(normalize_persistent_set_range(UINT64_MAX, 4, 4096, off, sz));
	CHECK_FALSE(normalize_persistent_set_range(UINT64_MAX - 1ull, 8, 0, off, sz));

	// Distinct subranges on the same buffer MUST NOT collide in PersistentSetKey.
	PersistentSetKey k_a;
	k_a.shader_rid = 10;
	k_a.shader_serial = 20;
	k_a.shader_set = 0;
	auto *ba = k_a.prepare_bindings(1);
	ba[0] = { 0, 100, 200, 0, 256 };

	PersistentSetKey k_b;
	k_b.shader_rid = 10;
	k_b.shader_serial = 20;
	k_b.shader_set = 0;
	auto *bb = k_b.prepare_bindings(1);
	bb[0] = { 0, 100, 200, 256, 256 };

	PersistentSetKey k_full;
	k_full.shader_rid = 10;
	k_full.shader_serial = 20;
	k_full.shader_set = 0;
	auto *bf = k_full.prepare_bindings(1);
	bf[0] = { 0, 100, 200, 0, 0 };

	CHECK_FALSE(k_a == k_b);
	CHECK_FALSE(k_a == k_full);
	CHECK_NE(PersistentSetKeyHasher::hash(k_a), PersistentSetKeyHasher::hash(k_b));
	CHECK_NE(PersistentSetKeyHasher::hash(k_a), PersistentSetKeyHasher::hash(k_full));

	// Overlap & VK_WHOLE_SIZE conservative fallback checks.
	CHECK_FALSE(wave_ranges_overlap(0, 256, 256, 256));
	CHECK(wave_ranges_overlap(0, 256, 255, 256));
	CHECK(wave_ranges_overlap(0, 0, 256, 256));
	CHECK(wave_ranges_overlap(0, UINT64_MAX, 256, 256));
	CHECK(wave_ranges_overlap(256, 256, 512, UINT64_MAX));
	CHECK(wave_ranges_overlap(UINT64_MAX - 1ull, 8, 0, 16));

	// 24 disjoint subrange dispatches on a shared slab buffer collapse to level 0 (0 false barriers).
	uint32_t max_disjoint_level = 0;
	for (uint32_t i = 0; i < 24; ++i) {
		uint32_t lvl = 0;
		for (uint32_t j = 0; j < i; ++j) {
			if (wave_ranges_overlap(uint64_t(i) * 256u, 256u, uint64_t(j) * 256u, 256u)) {
				lvl = MAX(lvl, 1u);
			}
		}
		max_disjoint_level = MAX(max_disjoint_level, lvl);
	}
	CHECK_EQ(max_disjoint_level, 0u);
}

} // namespace TestShaderRDAndCacheHardening

#endif // RD_ENABLED
