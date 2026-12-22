/**************************************************************************/
/*  gdextension_camera_ready.h                                            */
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

#include "core/extension/gdextension_library_exit_guard.h"
#include "servers/rendering/renderer_viewport.h"

namespace GDExtensionDeviceExit {
// Non-owning private bridge around an actual renderer stack scope. Constructing
// it grants no authority: every use validates the original live scope again.
class ProductionCameraInvocationBorrow {
	friend class ProductionCameraReadySubscriber;
	const RendererViewport::CameraInvocationScope &scope;
	explicit ProductionCameraInvocationBorrow(const RendererViewport::CameraInvocationScope &p_scope) : scope(p_scope) {}

public:
	ProductionCameraInvocationBorrow() = delete;
	ProductionCameraInvocationBorrow(const ProductionCameraInvocationBorrow &) = delete;
	ProductionCameraInvocationBorrow &operator=(const ProductionCameraInvocationBorrow &) = delete;
	const RendererViewport::CameraInvocationScope &get_scope() const { return scope; }
};

// Legacy attachment owner. RefCounted compatibility does not pay for the
// request facet: each request's subscriber is embedded in its original arena.
class ProductionCameraReadyObserver final : public RendererViewport::Viewport::CameraSourceObserver {
	friend class Registry;
	Registry &registry;
	const GDExtensionProductionAttachmentRefV1 attachment;
	Ref<RendererViewport::Viewport::CameraCapture> delivery;
	Error last_error = ERR_UNAVAILABLE;
	bool closed = false;

public:
	ProductionCameraReadyObserver(Registry &p_registry, GDExtensionProductionAttachmentRefV1 p_attachment) : registry(p_registry), attachment(p_attachment) {}
	void camera_source_retained(const Ref<RendererViewport::Viewport::CameraCapture> &p_capture) override;
	void camera_source_closed() override;
	Error get_last_error() const { return last_error; }
	bool is_closed() const { return closed; }
};

// Plain native facet, constructed with the original paid ActionCell. The
// locator is initialized once at bind and unchanged until RT RELEASE unlinks
// every subscription/pending delivery; only then may the arena be reclaimed.
class ProductionCameraReadySubscriber final : public RendererViewport::Viewport::CameraSourceSubscriber {
	friend class Registry;
#ifdef TESTS_ENABLED
	friend struct ::TestProductionNativeObserve::Access;
#endif
	Registry *registry = nullptr;
	GDExtensionProductionAttachmentRefV1 attachment{};
	GDExtensionProductionRequestRefV1 request{};
	uint64_t action_ordinal = UINT64_MAX;
	Ref<RendererViewport::Viewport::CameraCapture> delivery;
	Error last_error = ERR_UNAVAILABLE;
	bool closed = false, subscribed = false, released = false, delivery_pinned = false;

public:
	ProductionCameraReadySubscriber() = default;
	bool camera_source_has_native_executor() const override { return true; }
	void camera_source_native_pre_cull(const RendererViewport::CameraInvocationScope &) override;
	void camera_source_native_invocation(const RendererViewport::CameraInvocationScope &) override;
	void camera_source_retained(const Ref<RendererViewport::Viewport::CameraCapture> &p_capture) override;
	void camera_source_closed() override;
	Error get_last_error() const { return last_error; }
	bool is_closed() const { return closed; }
};

// Track 3A-2: Optional C-ABI proc for Frame-Start Direct Camera Injection during frame_pre_draw.
int32_t ange_invoke_frame_start_camera_v1(uint64_t p_viewport_rid, uint64_t p_camera_rid);
} // namespace GDExtensionDeviceExit
