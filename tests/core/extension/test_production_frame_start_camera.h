/**************************************************************************/
/*  test_production_frame_start_camera.h                                  */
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

#pragma once

#include "core/extension/gdextension.h"
#include "core/extension/gdextension_camera_ready.h"
#include "core/os/os.h"
#include "servers/rendering/renderer_compositor.h"
#include "servers/rendering/renderer_scene_cull.h"
#include "servers/rendering/renderer_viewport.h"
#include "servers/rendering/rendering_device.h"
#include "servers/rendering/rendering_server_globals.h"
#include "tests/test_macros.h"

#include <cstdlib>
#include <memory>

#if defined(METAL_ENABLED) && defined(MACOS_ENABLED)
#include "drivers/metal/rendering_context_driver_metal.h"
#endif

namespace TestProductionFrameStartCamera {

struct ScopedEnvOverride {
	const char *name = nullptr;
	bool had_previous = false;
	String previous;

	ScopedEnvOverride(const char *p_name, const char *p_value) : name(p_name) {
		if (const char *cur = std::getenv(p_name)) {
			had_previous = true;
			previous = String::utf8(cur);
		}
#if defined(WINDOWS_ENABLED)
		_putenv_s(p_name, p_value ? p_value : "");
#else
		if (p_value) {
			setenv(p_name, p_value, 1);
		} else {
			unsetenv(p_name);
		}
#endif
	}

	~ScopedEnvOverride() {
		if (!name) {
			return;
		}
#if defined(WINDOWS_ENABLED)
		if (had_previous) {
			_putenv_s(name, previous.utf8().get_data());
		} else {
			_putenv_s(name, "");
		}
#else
		if (had_previous) {
			setenv(name, previous.utf8().get_data(), 1);
		} else {
			unsetenv(name);
		}
#endif
	}
};

struct RecordingNativeSubscriber final : public RendererViewport::Viewport::CameraSourceSubscriber {
	int pre_cull_count = 0;
	int invocation_count = 0;
	int retained_count = 0;
	int closed_count = 0;
	Ref<RendererViewport::Viewport::CameraCapture> last_pre_cull;
	Ref<RendererViewport::Viewport::CameraCapture> last_invocation;
	Ref<RendererViewport::Viewport::CameraCapture> last_retained;

	bool camera_source_has_native_executor() const override { return true; }

	void camera_source_native_pre_cull(const RendererViewport::CameraInvocationScope &p_scope) override {
		++pre_cull_count;
		last_pre_cull = p_scope.get_capture();
	}

	void camera_source_native_invocation(const RendererViewport::CameraInvocationScope &p_scope) override {
		++invocation_count;
		last_invocation = p_scope.get_capture();
	}

	void camera_source_retained(const Ref<RendererViewport::Viewport::CameraCapture> &p_capture) override {
		++retained_count;
		last_retained = p_capture;
	}

	void camera_source_closed() override {
		++closed_count;
	}
};

struct ScopedViewportAndCamera {
	RID viewport;
	RID camera;
	bool active = false;

	void init(int p_width, int p_height, const Transform3D &p_xform = Transform3D(Basis(), Vector3(0, 2, 6))) {
		viewport = RSG::viewport->viewport_allocate();
		RSG::viewport->viewport_initialize(viewport);
		RSG::viewport->viewport_set_size(viewport, p_width, p_height);
		camera = RSG::scene->camera_allocate();
		RSG::scene->camera_initialize(camera);
		RSG::scene->camera_set_perspective(camera, 60.0f, 0.1f, 1000.0f);
		RSG::scene->camera_set_transform(camera, p_xform);
		RSG::viewport->viewport_attach_camera(viewport, camera);
		RSG::viewport->viewport_set_active(viewport, true);
		active = true;
	}

	~ScopedViewportAndCamera() {
		if (viewport.is_valid() && RSG::viewport) {
			if (active) {
				RSG::viewport->viewport_set_active(viewport, false);
			}
			RSG::viewport->free(viewport);
		}
		if (camera.is_valid() && RSG::scene) {
			RSG::scene->free(camera);
		}
	}
};

TEST_CASE("[frame_start_camera][abi] optional proc registration, non-pre-draw rejection, and env kill-switch") {
	using InvokeFn = int32_t (*)(uint64_t, uint64_t);
	const auto fn = reinterpret_cast<InvokeFn>(GDExtension::get_interface_function("ange_invoke_frame_start_camera_v1"));
	REQUIRE(fn != nullptr);

	// Zero RIDs are rejected with ERR_INVALID_PARAMETER.
	CHECK(fn(0, 0) == int32_t(ERR_INVALID_PARAMETER));
	CHECK(fn(1, 0) == int32_t(ERR_INVALID_PARAMETER));
	CHECK(fn(0, 1) == int32_t(ERR_INVALID_PARAMETER));

	// Outside frame_pre_draw, invocation must reject cleanly with ERR_UNAVAILABLE.
	REQUIRE(RSG::viewport != nullptr);
	CHECK_FALSE(RSG::viewport->is_frame_pre_draw_active());
	CHECK(fn(1, 1) == int32_t(ERR_UNAVAILABLE));

	// Inside frame_pre_draw, ANGE_DISABLE_FRAME_START_CAMERA=1 forces ERR_UNAVAILABLE fallback.
	{
		RendererViewport::FramePreDrawScope pre_draw_scope(RSG::viewport);
		CHECK(RSG::viewport->is_frame_pre_draw_active());
		ScopedEnvOverride kill_switch("ANGE_DISABLE_FRAME_START_CAMERA", "1");
		CHECK(fn(1, 1) == int32_t(ERR_UNAVAILABLE));
	}
	CHECK_FALSE(RSG::viewport->is_frame_pre_draw_active());
}

#if defined(METAL_ENABLED) && defined(MACOS_ENABLED)
TEST_CASE("[frame_start_camera] pointer identity reuse, script mutation invalidation, resize, XR, and secondary viewport isolation") {
	REQUIRE(RSG::viewport != nullptr);
	REQUIRE(RSG::scene != nullptr);

	// Ensure a live main-thread RD exists in the doctest harness without mutating private RD fields.
	RenderingContextDriverMetal local_context;
	std::unique_ptr<RenderingDevice> local_rd;
	if (RenderingDevice::get_singleton() == nullptr) {
		REQUIRE(local_context.initialize() == OK);
		local_rd = std::make_unique<RenderingDevice>();
		REQUIRE(local_rd->initialize(&local_context) == OK);
	}
	REQUIRE(RenderingDevice::get_singleton() != nullptr);
	REQUIRE(RenderingDevice::get_singleton()->native_immutable_is_render_thread());

	auto *scene = static_cast<RendererSceneCull *>(RSG::scene);
	ScopedEnvOverride enable_feature("ANGE_DISABLE_FRAME_START_CAMERA", nullptr);

	// 1. Primary viewport: pre-create 3D render_buffers, receive host view, inject during frame_pre_draw,
	//    and verify exact CameraCapture pointer reuse + repeated-call idempotency.
	{
		ScopedViewportAndCamera vp_cam;
		vp_cam.init(1280, 720, Transform3D(Basis(), Vector3(1.0f, 2.0f, 5.0f)));

		RSG::viewport->ensure_active_3d_viewport_render_buffers();
		auto *vp = RSG::viewport->viewport_owner.get_or_null(vp_cam.viewport);
		REQUIRE(vp != nullptr);
		REQUIRE(vp->render_buffers.is_valid());

		RendererViewport::Viewport::ViewPresentationKey key{};
		REQUIRE(RSG::viewport->viewport_receive_host_view(vp_cam.viewport, vp_cam.camera, key) == OK);
		CHECK(vp->native_presentation_issued);
		CHECK(key.view_id != 0);
		CHECK(key.view_epoch == 1);

		RecordingNativeSubscriber subscriber;
		REQUIRE(RSG::viewport->viewport_subscribe_camera_source(vp_cam.viewport, &subscriber));

		// Outside frame_pre_draw must fail closed.
		CHECK(scene->publish_and_invoke_frame_start_camera(vp_cam.viewport, vp_cam.camera) == ERR_UNAVAILABLE);
		CHECK(subscriber.pre_cull_count == 0);
		CHECK(subscriber.invocation_count == 0);

		Ref<RendererViewport::Viewport::CameraCapture> first_capture;
		uint64_t first_ordinal = 0;
		uint64_t first_present_seq = 0;

		{
			RendererViewport::FramePreDrawScope pre_draw_scope(RSG::viewport);

			// Env kill-switch must reject even inside frame_pre_draw.
			{
				ScopedEnvOverride disable_guard("ANGE_DISABLE_FRAME_START_CAMERA", "1");
				CHECK(scene->publish_and_invoke_frame_start_camera(vp_cam.viewport, vp_cam.camera) == ERR_UNAVAILABLE);
			}
			CHECK(subscriber.pre_cull_count == 0);

			// First Frame-0 injection: captures CameraCapture and delivers pre_cull + native_invocation + retained.
			REQUIRE(GDExtensionDeviceExit::ange_invoke_frame_start_camera_v1(vp_cam.viewport.get_id(), vp_cam.camera.get_id()) == int32_t(OK));
			CHECK(subscriber.pre_cull_count == 1);
			CHECK(subscriber.invocation_count == 1);
			CHECK(subscriber.retained_count == 1);
			REQUIRE(subscriber.last_pre_cull.is_valid());
			CHECK(subscriber.last_pre_cull == subscriber.last_invocation);
			CHECK(subscriber.last_invocation == subscriber.last_retained);
			CHECK(vp->frame_start_camera_capture_valid);

			first_capture = subscriber.last_invocation;
			first_ordinal = first_capture->get_token().capture_ordinal;
			first_present_seq = first_capture->get_presentation_key().present_seq;
			CHECK(first_ordinal != 0);
			CHECK(first_present_seq != 0);

			// Second injection in the same frame_pre_draw (e.g., 2nd cold emitter on same viewport)
			// must reuse the EXACT same CameraCapture pointer without advancing ordinal or present_seq.
			REQUIRE(GDExtensionDeviceExit::ange_invoke_frame_start_camera_v1(vp_cam.viewport.get_id(), vp_cam.camera.get_id()) == int32_t(OK));
			CHECK(subscriber.pre_cull_count == 2);
			CHECK(subscriber.invocation_count == 2);
			CHECK(subscriber.retained_count == 1); // Same token is not double-notified.
			CHECK(subscriber.last_invocation.ptr() == first_capture.ptr());
			CHECK(subscriber.last_invocation->get_token().capture_ordinal == first_ordinal);
			CHECK(subscriber.last_invocation->get_presentation_key().present_seq == first_present_seq);
		}

		// Simulate render_camera() in draw_viewports() reusing the exact frame-start CameraCapture.
		RendererSceneRender::CameraData draw_cam_data;
		const uint64_t next_frame = RSG::rasterizer ? (RSG::rasterizer->get_frame_number() + 1) : 0;
		REQUIRE(scene->build_viewport_camera_data(vp->render_buffers, vp_cam.camera, vp->internal_size, vp->jitter_phase_count, draw_cam_data, next_frame));

		Ref<RendererViewport::Viewport::CameraCapture> reused_capture;
		REQUIRE(RSG::viewport->viewport_try_reuse_frame_start_camera_capture(vp_cam.viewport, vp_cam.camera, vp->render_buffers, draw_cam_data, reused_capture));
		CHECK(reused_capture.ptr() == first_capture.ptr());
		CHECK(draw_cam_data.source_viewport == vp_cam.viewport);
		CHECK(draw_cam_data.source_view_id == key.view_id);
		CHECK(draw_cam_data.source_view_epoch == key.view_epoch);
		CHECK(draw_cam_data.source_capture_ordinal == first_ordinal);
		CHECK_FALSE(vp->frame_start_camera_capture_valid);

		// One-shot latch: second reuse attempt in same pass returns false.
		Ref<RendererViewport::Viewport::CameraCapture> second_reuse;
		CHECK_FALSE(RSG::viewport->viewport_try_reuse_frame_start_camera_capture(vp_cam.viewport, vp_cam.camera, vp->render_buffers, draw_cam_data, second_reuse));

		// 2. Script mutation between frame_pre_draw and draw_viewports() must invalidate reuse
		//    and fall back cleanly to normal viewport_begin_camera_capture().
		{
			RendererViewport::FramePreDrawScope pre_draw_scope(RSG::viewport);
			REQUIRE(scene->publish_and_invoke_frame_start_camera(vp_cam.viewport, vp_cam.camera) == OK);
			CHECK(vp->frame_start_camera_capture_valid);
		}
		RSG::scene->camera_set_transform(vp_cam.camera, Transform3D(Basis(), Vector3(12.0f, -3.0f, 9.0f)));
		RendererSceneRender::CameraData mutated_cam_data;
		REQUIRE(scene->build_viewport_camera_data(vp->render_buffers, vp_cam.camera, vp->internal_size, vp->jitter_phase_count, mutated_cam_data, next_frame));
		Ref<RendererViewport::Viewport::CameraCapture> mutated_reuse;
		CHECK_FALSE(RSG::viewport->viewport_try_reuse_frame_start_camera_capture(vp_cam.viewport, vp_cam.camera, vp->render_buffers, mutated_cam_data, mutated_reuse));
		CHECK_FALSE(vp->frame_start_camera_capture_valid);
		CHECK(mutated_reuse.is_null());

		// Normal fallback capture succeeds with a new ordinal.
		mutated_cam_data.source_viewport = vp_cam.viewport;
		const auto fallback_token = RSG::viewport->viewport_begin_camera_capture(vp_cam.viewport, mutated_cam_data, vp_cam.camera, vp->render_buffers);
		CHECK(fallback_token.is_valid());
		CHECK(fallback_token.capture_ordinal > first_ordinal);

		// 3. Viewport resize clears frame_start_camera_capture_valid.
		{
			RendererViewport::FramePreDrawScope pre_draw_scope(RSG::viewport);
			REQUIRE(scene->publish_and_invoke_frame_start_camera(vp_cam.viewport, vp_cam.camera) == OK);
			CHECK(vp->frame_start_camera_capture_valid);
		}
		RSG::viewport->viewport_set_size(vp_cam.viewport, 640, 360);
		CHECK_FALSE(vp->frame_start_camera_capture_valid);

		RSG::viewport->viewport_unsubscribe_camera_source(vp_cam.viewport, &subscriber);
		RSG::viewport->drain_camera_source_observers();
	}

	// 4. Guards: !native_presentation_issued (manual test key), XR/multiview, and secondary viewport isolation.
	{
		ScopedViewportAndCamera test_key_vp;
		test_key_vp.init(640, 480);
		RSG::viewport->ensure_active_3d_viewport_render_buffers();
		RendererViewport::Viewport::ViewPresentationKey manual_key{ 777001, 1, 1 };
		REQUIRE(RSG::viewport->viewport_register_presentation_key(test_key_vp.viewport, manual_key));
		{
			RendererViewport::FramePreDrawScope pre_draw_scope(RSG::viewport);
			CHECK(scene->publish_and_invoke_frame_start_camera(test_key_vp.viewport, test_key_vp.camera) == ERR_UNAVAILABLE);
		}

		// Multiview (view_count == 2) must reject cleanly.
		ScopedViewportAndCamera multiview_vp;
		multiview_vp.init(640, 480);
		RSG::viewport->viewport_set_size(multiview_vp.viewport, 640, 480, 2);
		{
			RendererViewport::FramePreDrawScope pre_draw_scope(RSG::viewport);
			CHECK(scene->publish_and_invoke_frame_start_camera(multiview_vp.viewport, multiview_vp.camera) == ERR_UNAVAILABLE);
		}

		// Secondary viewport isolation: main + secondary both capture independently; resizing main leaves secondary intact.
		ScopedViewportAndCamera main_vp;
		ScopedViewportAndCamera sec_vp;
		main_vp.init(1280, 720, Transform3D(Basis(), Vector3(0.0f, 1.0f, 4.0f)));
		sec_vp.init(512, 512, Transform3D(Basis(), Vector3(-5.0f, 3.0f, 2.0f)));
		RSG::viewport->ensure_active_3d_viewport_render_buffers();

		RendererViewport::Viewport::ViewPresentationKey main_key{};
		RendererViewport::Viewport::ViewPresentationKey sec_key{};
		REQUIRE(RSG::viewport->viewport_receive_host_view(main_vp.viewport, main_vp.camera, main_key) == OK);
		REQUIRE(RSG::viewport->viewport_receive_host_view(sec_vp.viewport, sec_vp.camera, sec_key) == OK);
		CHECK(main_key.view_id != sec_key.view_id);

		auto *main_ptr = RSG::viewport->viewport_owner.get_or_null(main_vp.viewport);
		auto *sec_ptr = RSG::viewport->viewport_owner.get_or_null(sec_vp.viewport);
		REQUIRE(main_ptr != nullptr);
		REQUIRE(sec_ptr != nullptr);

		{
			RendererViewport::FramePreDrawScope pre_draw_scope(RSG::viewport);
			REQUIRE(scene->publish_and_invoke_frame_start_camera(main_vp.viewport, main_vp.camera) == OK);
			REQUIRE(scene->publish_and_invoke_frame_start_camera(sec_vp.viewport, sec_vp.camera) == OK);
		}
		REQUIRE(main_ptr->captured_camera.is_valid());
		REQUIRE(sec_ptr->captured_camera.is_valid());
		CHECK(main_ptr->captured_camera.ptr() != sec_ptr->captured_camera.ptr());
		const auto *sec_expected_ptr = sec_ptr->captured_camera.ptr();

		// Resize main viewport: invalidates main only, secondary remains reusable.
		RSG::viewport->viewport_set_size(main_vp.viewport, 800, 600);
		CHECK_FALSE(main_ptr->frame_start_camera_capture_valid);
		CHECK(sec_ptr->frame_start_camera_capture_valid);

		RendererSceneRender::CameraData sec_cam_data;
		const uint64_t next_frame = RSG::rasterizer ? (RSG::rasterizer->get_frame_number() + 1) : 0;
		REQUIRE(scene->build_viewport_camera_data(sec_ptr->render_buffers, sec_vp.camera, sec_ptr->internal_size, sec_ptr->jitter_phase_count, sec_cam_data, next_frame));
		Ref<RendererViewport::Viewport::CameraCapture> sec_reused;
		REQUIRE(RSG::viewport->viewport_try_reuse_frame_start_camera_capture(sec_vp.viewport, sec_vp.camera, sec_ptr->render_buffers, sec_cam_data, sec_reused));
		CHECK(sec_reused.ptr() == sec_expected_ptr);
	}
}
#endif // METAL_ENABLED && MACOS_ENABLED

} // namespace TestProductionFrameStartCamera
