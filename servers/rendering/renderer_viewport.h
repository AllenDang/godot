/**************************************************************************/
/*  renderer_viewport.h                                                   */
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

#include "core/object/ref_counted.h"
#include "core/templates/rid_owner.h"
#include "servers/display/display_server_enums.h"
#include "servers/rendering/renderer_scene_render.h"
#include "servers/rendering/rendering_server_enums.h"
#include "servers/rendering/rendering_server_types.h"
#include "servers/rendering/storage/render_scene_buffers.h"

#include <atomic>

class TestRendererInvocationAccess;
#ifdef TESTS_ENABLED
namespace RendererRD {
class TestParticleP0OwnerAccess;
}
#endif
class RendererSceneRenderRD;
class RenderingDevice;
namespace GDExtensionDeviceExit {
class Registry;
}

class RendererViewport {
public:
	struct CanvasBase {
	};

	class CameraInvocationScope;
	struct Viewport {
		struct ViewPresentationKey {
			uint64_t view_id = 0;
			uint64_t view_epoch = 0;
			uint64_t present_seq = 0;
		};

		struct CameraSourceToken {
			uint64_t view_id = 0;
			uint64_t view_epoch = 0;
			uint64_t capture_ordinal = 0;

			bool is_valid() const { return view_id != 0 && capture_ordinal != 0; }
			bool operator==(const CameraSourceToken &p_other) const {
				return view_id == p_other.view_id && view_epoch == p_other.view_epoch && capture_ordinal == p_other.capture_ordinal;
			}
			bool operator!=(const CameraSourceToken &p_other) const { return !(*this == p_other); }
		};

		// Original native invocation facts. A buffer Ref keeps the owner object
		// alive, not its mutable attachments or permission for a later invocation.
		struct CameraInvocation {
			RID camera;
			Ref<RenderSceneBuffers> render_buffers;
			RID render_target;
			Size2i target_size;
			Size2i internal_size;
			uint32_t view_count = 0;
			bool use_xr = false;
		};

		// Retains source data only, not a live viewport or rendering permission.
		// Lazily copied from the existing completed-camera capture on first borrow.
		class CameraCapture : public RefCounted {
			friend class RendererViewport;
#ifdef TESTS_ENABLED
			friend class RendererRD::TestParticleP0OwnerAccess;
#endif

			const RID viewport;
			const ViewPresentationKey presentation_key;
			const CameraSourceToken token;
			const CameraInvocation invocation;
			const RendererSceneRender::CameraData camera_data;
			// Exactly one value snapshot, never a chain retaining earlier captures.
			const CameraSourceToken previous_token;
			const RendererSceneRender::CameraData previous_camera_data;

			CameraCapture(RID p_viewport, const ViewPresentationKey &p_key, const CameraSourceToken &p_token, const RendererSceneRender::CameraData &p_camera_data, const CameraInvocation &p_invocation, const CameraSourceToken &p_previous_token, const RendererSceneRender::CameraData &p_previous_camera_data) :
					viewport(p_viewport), presentation_key(p_key), token(p_token), invocation(p_invocation), camera_data(p_camera_data), previous_token(p_previous_token), previous_camera_data(p_previous_camera_data) {}

		public:
			RID get_viewport() const { return viewport; }
			const CameraInvocation &get_invocation() const { return invocation; }
			const ViewPresentationKey &get_presentation_key() const { return presentation_key; }
			const CameraSourceToken &get_token() const { return token; }
			const RendererSceneRender::CameraData &get_camera_data() const { return camera_data; }
			const CameraSourceToken &get_previous_camera_token() const { return previous_token; }
			const RendererSceneRender::CameraData *get_previous_camera_data() const { return previous_token.is_valid() && previous_token.view_epoch ? &previous_camera_data : nullptr; }
		};

		// Core-native facet only. The original registration owns any external
		// service/DSO custody; the renderer stores no extension callback pointer.
		class CameraSourceSubscriber {
			friend class RendererViewport;
			friend class RendererSceneRenderRD;
			friend class CameraInvocationScope;
			RendererViewport *registered_owner = nullptr;
			RID registered_viewport;
			CameraSourceSubscriber *next_subscriber = nullptr;
			RefCounted *legacy_owner = nullptr;
			Ref<RefCounted> registration_keepalive;
			CameraSourceToken subscriber_notified_token;
			bool registered_subscriber = false;
			bool detach_pending = false;
			CameraSourceSubscriber *pending_next = nullptr;
			Ref<CameraCapture> pending_capture;
			bool pending_queued = false;
			CameraSourceSubscriber *pending_close_next = nullptr;
			bool close_queued = false;

		protected:
			CameraSourceSubscriber(RefCounted *p_legacy_owner) : legacy_owner(p_legacy_owner) {}

		public:
			CameraSourceSubscriber() = default;
			CameraSourceSubscriber(const CameraSourceSubscriber &) = delete;
			CameraSourceSubscriber &operator=(const CameraSourceSubscriber &) = delete;
			virtual ~CameraSourceSubscriber() = default;
			bool is_camera_source_detaching() const { return detach_pending; }
			// Retained notifications are drained at the original RS safe point,
			// after the complete viewport draw stack has returned.
			// Native-only entry. Default is closed: the existing delayed retained
			// relay and DSO ProductionRecordReceiver are never called here.
			virtual bool camera_source_has_native_executor() const { return false; }
			virtual void camera_source_native_invocation(const CameraInvocationScope &) {}
			virtual void camera_source_native_pre_cull(const CameraInvocationScope &) {}
			virtual void camera_source_retained(const Ref<CameraCapture> &p_capture) = 0;
			virtual void camera_source_closed() = 0;
		};

		// Compatibility observers retain Object/RefCounted identity. Embedded native
		// subscribers use only the plain facet and their original owner custody.
		class CameraSourceObserver : public RefCounted, public CameraSourceSubscriber {
		public:
			CameraSourceObserver() : CameraSourceSubscriber(this) {}
		};

		// One preallocated original observer per registered viewport.
		CameraSourceSubscriber *camera_source_observer = nullptr;
		// Nodes are supplied by finite original association owners, never allocated here.
		CameraSourceSubscriber *camera_source_subscribers = nullptr;
		uint64_t camera_source_subscriber_count = 0;
		CameraSourceToken camera_source_notified_token;

		RID self;
		RID parent;

		// use xr interface to override camera positioning and projection matrices and control output
		bool use_xr = false;

		Size2i internal_size;
		Size2i size;
		uint32_t view_count;
		RID camera;
		RID scenario;

		RSE::ViewportScaling3DMode scaling_3d_mode = RSE::VIEWPORT_SCALING_3D_MODE_BILINEAR;
		float scaling_3d_scale = 1.0;
		float fsr_sharpness = 0.2f;
		ViewportPostFX postfx;
		float texture_mipmap_bias = 0.0f;
		RSE::ViewportAnisotropicFiltering anisotropic_filtering_level = RSE::VIEWPORT_ANISOTROPY_4X;
		bool fsr_enabled = false;
		uint32_t jitter_phase_count = 0;
		RSE::ViewportUpdateMode update_mode = RSE::VIEWPORT_UPDATE_WHEN_VISIBLE;
		RID render_target;
		RID render_target_texture;
		Ref<RenderSceneBuffers> render_buffers;

		RSE::ViewportMSAA msaa_2d = RSE::VIEWPORT_MSAA_DISABLED;
		RSE::ViewportMSAA msaa_3d = RSE::VIEWPORT_MSAA_DISABLED;
		RSE::ViewportScreenSpaceAA screen_space_aa = RSE::VIEWPORT_SCREEN_SPACE_AA_DISABLED;
		bool use_taa = false;
		bool use_debanding = false;
		bool force_motion_vectors = false;

		RendererSceneRender::CameraData prev_camera_data;
		uint64_t prev_camera_data_frame = 0;
		RendererSceneRender::CameraData staged_camera_data;
		CameraSourceToken staged_camera_token;
		bool staged_camera_data_valid = false;
		// Frozen at the actual pre-cull camera invocation, independently of
		// post-render staging and previous-camera adoption.
		RendererSceneRender::CameraData captured_camera_data;
		// Frozen at the same invocation, before this camera can be adopted.
		RendererSceneRender::CameraData captured_previous_camera_data = {};
		CameraSourceToken captured_previous_camera_token;
		bool captured_camera_data_valid = false;
		// Fixed F32 key inputs frozen with the native camera, never latest state.
		float captured_camera_origin[3] = {};
		float captured_camera_forward[3] = {};
		ViewPresentationKey captured_presentation_key;
		CameraInvocation captured_invocation;
		mutable Ref<CameraCapture> captured_camera;
		// Track 3A-2: One-shot Frame-Start Direct Camera Injection capture slot.
		// Valid only between frame_pre_draw capture and the matching draw_viewports() pass.
		bool frame_start_camera_capture_valid = false;
		uint64_t frame_start_camera_capture_pass = 0;

		// E15/E16 identity is owned by the registered viewport. These fields
		// are updated only at the real camera invocation and color adoption
		// boundaries; they are never inferred from the global frame counter.
		ViewPresentationKey presentation_key;
		ViewPresentationKey revoked_resource_key;
		// One original view lineage for this viewport RID lifetime. Withdrawal
		// cannot substitute another view and overwrite its epoch tombstone.
		uint64_t presentation_view_id = 0;
		uint64_t highest_presentation_epoch = 0;
		CameraSourceToken previous_camera_token;
		CameraSourceToken current_camera_token;
		uint64_t camera_capture_ordinal = 0;
		bool presentation_registered = false;
		bool native_presentation_issued = false;

		bool use_occlusion_culling = false;
		bool occlusion_buffer_dirty = false;

		bool use_parent_output = false;
		DisplayServerEnums::WindowID viewport_to_screen = DisplayServerEnums::INVALID_WINDOW_ID;
		Rect2 viewport_to_screen_rect;
		bool viewport_render_direct_to_screen = false;

		bool disable_2d = false;
		RSE::ViewportEnvironmentMode disable_environment = RSE::VIEWPORT_ENVIRONMENT_INHERIT;
		bool disable_3d = false;
		bool measure_render_time = false;

		bool snap_2d_transforms_to_pixel = false;
		bool snap_2d_vertices_to_pixel = false;

		uint64_t time_cpu_begin;
		uint64_t time_cpu_end;

		uint64_t time_gpu_begin;
		uint64_t time_gpu_end;

		RID shadow_atlas;
		int shadow_atlas_size = 2048;
		bool shadow_atlas_16_bits = true;

		bool sdf_active = false;

		float mesh_lod_threshold = 1.0;

		uint64_t last_pass = 0;

		RSE::ViewportDebugDraw debug_draw = RSE::VIEWPORT_DEBUG_DRAW_DISABLED;

		RSE::ViewportClearMode clear_mode = RSE::VIEWPORT_CLEAR_ALWAYS;

		RSE::CanvasItemTextureFilter texture_filter = RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR;
		RSE::CanvasItemTextureRepeat texture_repeat = RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED;

		bool transparent_bg = false;
		bool use_hdr_2d = false;
		float window_output_max_value = 1.0;

		uint32_t canvas_cull_mask = 0xffffffff;

		struct CanvasKey {
			int64_t stacking;
			RID canvas;
			bool operator<(const CanvasKey &p_canvas) const {
				if (stacking == p_canvas.stacking) {
					return canvas < p_canvas.canvas;
				}
				return stacking < p_canvas.stacking;
			}
			CanvasKey() {
				stacking = 0;
			}
			CanvasKey(const RID &p_canvas, int p_layer, int p_sublayer) {
				canvas = p_canvas;
				int64_t sign = p_layer < 0 ? -1 : 1;
				stacking = sign * (((int64_t)Math::abs(p_layer)) << 32) + p_sublayer;
			}
			int get_layer() const { return stacking >> 32; }
		};

		struct CanvasData {
			CanvasBase *canvas = nullptr;
			Transform2D transform;
			int layer;
			int sublayer;
		};

		Transform2D global_transform;

		HashMap<RID, CanvasData> canvas_map;

		struct DRSState {
			bool enabled = false;
			float target_fps = 60.0f;
			float min_scale = 0.55f;
			float max_scale = 1.0f;
			float allocated_max_scale = 1.0f;
			float current_scale = 1.0f;
			float ema_gpu_ms = 0.0f;
			bool has_ema = false;
			int cooldown = 0;
			uint64_t realloc_count = 0;
			Size2i active_effective_size;
		} drs;

		RenderingServerTypes::RenderInfo render_info;

		Viewport() {
			view_count = 1;
			update_mode = RSE::VIEWPORT_UPDATE_WHEN_VISIBLE;
			clear_mode = RSE::VIEWPORT_CLEAR_ALWAYS;
			transparent_bg = false;
			use_hdr_2d = false;
			window_output_max_value = 1.0;

			viewport_to_screen = DisplayServerEnums::INVALID_WINDOW_ID;
			shadow_atlas_size = 0;
			measure_render_time = false;

			debug_draw = RSE::VIEWPORT_DEBUG_DRAW_DISABLED;
			screen_space_aa = RSE::VIEWPORT_SCREEN_SPACE_AA_DISABLED;
			use_debanding = false;
			use_occlusion_culling = false;
			occlusion_buffer_dirty = true;

			snap_2d_transforms_to_pixel = false;
			snap_2d_vertices_to_pixel = false;

			use_xr = false;
			sdf_active = false;

			time_cpu_begin = 0;
			time_cpu_end = 0;

			time_gpu_begin = 0;
			time_gpu_end = 0;
		}
	};

	// A native invocation owns one exact capture and selects one ORIGINAL
	// subscriber. Retaining the capture outside this stack grants no permission.
	class CameraInvocationScope {
		friend class RendererSceneRenderRD;
		friend class RendererViewport;
		friend class TestRendererInvocationAccess;
		friend class GDExtensionDeviceExit::Registry;
		RendererViewport &owner;
		Ref<Viewport::CameraCapture> capture;
		Viewport::CameraSourceSubscriber *selected = nullptr;
		Ref<RefCounted> registration_keepalive;
		RenderingDevice *device = nullptr;
		bool active = false, pre_cull = false;
		CameraInvocationScope(RendererViewport &, const Ref<Viewport::CameraCapture> &, bool p_pre_cull = false);
		bool select(Viewport::CameraSourceSubscriber *);
		bool is_recordable_with_original_compute_list(const Viewport::CameraSourceSubscriber *,
				const Ref<Viewport::CameraCapture> &, bool p_original_compute_list_open) const;

	public:
		CameraInvocationScope(const CameraInvocationScope &) = delete;
		CameraInvocationScope &operator=(const CameraInvocationScope &) = delete;
		~CameraInvocationScope();
		bool is_current(const Viewport::CameraSourceSubscriber *, const Ref<Viewport::CameraCapture> &) const;
		bool is_recordable(const Viewport::CameraSourceSubscriber *, const Ref<Viewport::CameraCapture> &) const;
		bool is_pre_cull() const { return active && pre_cull; }
		const Ref<Viewport::CameraCapture> &get_capture() const { return capture; }
		RenderingDevice *get_device() const { return device; }
	};

	HashMap<String, RID> timestamp_vp_map;

	uint64_t draw_viewports_pass = 0;

	mutable RID_Owner<Viewport, true> viewport_owner;
	// Original native viewport lineage issuer; never a Runtime view registry.
	uint64_t next_native_presentation_view_id = 1;

	Vector<Viewport *> active_viewports;
	Vector<RID> sorted_active_viewports;
	bool sorted_active_viewports_dirty = false;

	int total_objects_drawn = 0;
	int total_vertices_drawn = 0;
	int total_draw_calls_used = 0;

	int num_viewports_with_motion_vectors = 0;

private:
	Viewport::CameraSourceSubscriber *pending_camera_source_observers = nullptr;
	uint64_t pending_camera_source_observer_count = 0;
	bool draining_camera_source_observers = false;
	uint32_t camera_invocation_stack_depth = 0;
	std::atomic<uint32_t> frame_pre_draw_depth{ 0 };
	Viewport::CameraSourceSubscriber *pending_camera_source_closes = nullptr;
	friend class RendererSceneRenderRD;
	friend class TestRendererInvocationAccess;
	void _remove_pending_camera_source_observer(Viewport::CameraSourceSubscriber *p_observer);
	Viewport::CameraSourceSubscriber *_detach_camera_source_observer(Viewport *p_viewport);
	void _close_camera_source_observers(Viewport::CameraSourceSubscriber *p_observers);
	Vector<RID> _sort_active_viewports();
	void _viewport_set_size(Viewport *p_viewport, int p_width, int p_height, uint32_t p_view_count);
	bool _viewport_requires_motion_vectors(Viewport *p_viewport);
	void _viewport_set_force_motion_vectors(Viewport *p_viewport, bool p_force_motion_vectors);
	void _configure_3d_render_buffers(Viewport *p_viewport, bool p_preserve_initial_presentation_key = false);
	void _draw_3d(Viewport *p_viewport);
	void _draw_viewport(Viewport *p_viewport);
	DisplayServerEnums::WindowID _resolve_output_window(const Viewport *p_viewport) const;

	int occlusion_rays_per_thread = 512;

	void _resize_occlusion_culling_buffer(const Size2i &p_size);

public:
	RID viewport_allocate();
	void viewport_initialize(RID p_rid);

#ifndef XR_DISABLED
	void viewport_set_use_xr(RID p_viewport, bool p_use_xr);
#endif // XR_DISABLED

	void viewport_set_size(RID p_viewport, int p_width, int p_height, int p_view_count = 1);

	void viewport_set_use_parent_output(RID p_viewport, bool p_enable);
	void viewport_attach_to_screen(RID p_viewport, const Rect2 &p_rect = Rect2(), DisplayServerEnums::WindowID p_screen = DisplayServerEnums::MAIN_WINDOW_ID);
	void viewport_set_render_direct_to_screen(RID p_viewport, bool p_enable);

	void viewport_set_active(RID p_viewport, bool p_active);
	void viewport_set_parent_viewport(RID p_viewport, RID p_parent_viewport);

	void viewport_set_scaling_3d_mode(RID p_viewport, RSE::ViewportScaling3DMode p_mode);
	void viewport_set_scaling_3d_scale(RID p_viewport, float p_scaling_3d_scale);
	void viewport_set_fsr_sharpness(RID p_viewport, float p_sharpness);
	Dictionary viewport_get_postfx(RID p_viewport) const;
	void viewport_set_postfx(RID p_viewport, int p_profile, int p_upscaler, float p_mip_lod_bias_offset, float p_sharpness);
	void viewport_set_postfx_tier(RID p_viewport, int p_tier);
	Dictionary viewport_get_postfx_tier(RID p_viewport) const;
	void viewport_set_drs(RID p_viewport, bool p_enabled, float p_target_fps, float p_min_scale, float p_max_scale);
	Dictionary viewport_get_drs_info(RID p_viewport) const;
	void viewport_set_texture_mipmap_bias(RID p_viewport, float p_mipmap_bias);
	void viewport_set_anisotropic_filtering_level(RID p_viewport, RSE::ViewportAnisotropicFiltering p_anisotropic_filtering_level);

	void viewport_set_update_mode(RID p_viewport, RSE::ViewportUpdateMode p_mode);
	RSE::ViewportUpdateMode viewport_get_update_mode(RID p_viewport) const;
	void viewport_set_vflip(RID p_viewport, bool p_enable);

	void viewport_set_clear_mode(RID p_viewport, RSE::ViewportClearMode p_clear_mode);

	RID viewport_get_render_target(RID p_viewport) const;
	RID viewport_get_texture(RID p_viewport) const;
	RID viewport_get_occluder_debug_texture(RID p_viewport) const;

	void viewport_set_prev_camera_data(RID p_viewport, const RendererSceneRender::CameraData *p_camera_data);
	void viewport_set_prev_camera_data(RID p_viewport, const RendererSceneRender::CameraData *p_camera_data, const Viewport::CameraSourceToken &p_token);
	bool viewport_stage_camera_data(RID p_viewport, const RendererSceneRender::CameraData *p_camera_data, const Viewport::CameraSourceToken &p_token);
	bool viewport_adopt_camera_data(RID p_viewport);
	const RendererSceneRender::CameraData *viewport_get_prev_camera_data(RID p_viewport);
	Viewport::CameraSourceToken viewport_get_previous_camera_token(RID p_viewport) const;
	Viewport::CameraSourceToken viewport_get_current_camera_token(RID p_viewport) const;
	Viewport::CameraSourceToken viewport_begin_camera_capture(RID p_viewport);
	// Internal registered-viewport association only. Freeze the completed actual
	// camera before culling; lookup copies it without granting a view/permit.
	Viewport::CameraSourceToken viewport_begin_camera_capture(RID p_viewport, RendererSceneRender::CameraData &r_camera_data);
	// Actual renderer entry: validates original camera/buffer owner before issuing
	// an ordinal. One invocation retains all real eye projections in CameraData;
	// this does not invent a selected-eye binding for an external mono profile.
	Viewport::CameraSourceToken viewport_begin_camera_capture(RID p_viewport, RendererSceneRender::CameraData &r_camera_data, RID p_camera, const Ref<RenderSceneBuffers> &p_render_buffers);

	// Track 3A-2: Frame-Start Direct Camera Injection helpers.
	class FramePreDrawScope {
		RendererViewport *owner = nullptr;

	public:
		explicit FramePreDrawScope(RendererViewport *p_owner) : owner(p_owner) {
			if (owner) {
				owner->frame_pre_draw_depth.fetch_add(1, std::memory_order_acq_rel);
			}
		}
		~FramePreDrawScope() {
			if (owner) {
				owner->frame_pre_draw_depth.fetch_sub(1, std::memory_order_acq_rel);
			}
		}
		FramePreDrawScope(const FramePreDrawScope &) = delete;
		FramePreDrawScope &operator=(const FramePreDrawScope &) = delete;
	};
	bool is_frame_pre_draw_active() const { return frame_pre_draw_depth.load(std::memory_order_acquire) != 0; }
	void ensure_active_3d_viewport_render_buffers();
	bool viewport_prepare_frame_start_camera_target(RID p_viewport, RID p_camera, Ref<RenderSceneBuffers> &r_render_buffers, Size2 &r_internal_size, uint32_t &r_jitter_phase_count);
	bool viewport_ensure_frame_start_camera_capture(RID p_viewport, RID p_camera, RendererSceneRender::CameraData &r_camera_data, Ref<Viewport::CameraCapture> &r_capture);
	bool viewport_try_reuse_frame_start_camera_capture(RID p_viewport, RID p_camera, const Ref<RenderSceneBuffers> &p_render_buffers, RendererSceneRender::CameraData &r_camera_data, Ref<Viewport::CameraCapture> &r_capture);

	// Only the current invocation is available. Failure leaves the output intact.
	bool viewport_get_camera_capture(RID p_viewport, const Viewport::CameraSourceToken &p_token, RendererSceneRender::CameraData &r_camera_data) const;
	// Exact retained source borrow. Later captures, invalidation and viewport free
	// do not rewrite this immutable payload. Failure leaves the output intact.
	// Render-thread access only, like the source capture. The viewport caches only
	// its current borrow; old payloads live only while a caller retains them.
	// This ordinary source primitive does not settle external-output budgets:
	// an accepted output arena must account native bytes before retaining it.
	bool viewport_get_camera_capture_ref(RID p_viewport, const Viewport::CameraSourceToken &p_token, Ref<Viewport::CameraCapture> &r_capture) const;
	// Internal core-owner association only; numeric RID/key values do not issue
	// U05/service authority. No camera notification is made by registration.
	bool viewport_bind_camera_source_observer(RID p_viewport, const Ref<Viewport::CameraSourceObserver> &p_observer);
	bool viewport_unbind_camera_source_observer(RID p_viewport, const Ref<Viewport::CameraSourceObserver> &p_observer);
	// Core-only fanout for independently retained original associations. No U05 grant.
	bool has_active_camera_source_subscribers() const;
	bool viewport_subscribe_camera_source(RID p_viewport, Viewport::CameraSourceSubscriber *p_observer);
	bool viewport_unsubscribe_camera_source(RID p_viewport, Viewport::CameraSourceSubscriber *p_observer);
	bool viewport_subscribe_camera_source(RID p_viewport, const Ref<Viewport::CameraSourceObserver> &p_observer);
	bool viewport_unsubscribe_camera_source(RID p_viewport, const Ref<Viewport::CameraSourceObserver> &p_observer);
	// The common RD renderer calls this only after its exact RenderData retain.
	bool viewport_notify_camera_source_retained(RID p_viewport, const Ref<Viewport::CameraCapture> &p_capture);
	// One finite drain at the original RS boundary after all viewport draw stacks.
	// A notification queued by a callback cannot replenish this drain's budget.
	void drain_camera_source_observers();
	Viewport::ViewPresentationKey viewport_get_presentation_key(RID p_viewport) const;
	// Core RT receiver only, reached from authenticated paid Host-view action.
	Error viewport_receive_host_view(RID p_viewport, RID p_camera, Viewport::ViewPresentationKey &r_key);
	bool viewport_register_presentation_key(RID p_viewport, const Viewport::ViewPresentationKey &p_key);
	void viewport_invalidate_presentation_key(RID p_viewport, bool p_resource_change = false);

	void viewport_set_disable_2d(RID p_viewport, bool p_disable);
	void viewport_set_environment_mode(RID p_viewport, RSE::ViewportEnvironmentMode p_mode);
	void viewport_set_disable_3d(RID p_viewport, bool p_disable);

	bool viewport_is_environment_disabled(Viewport *viewport);

	void viewport_attach_camera(RID p_viewport, RID p_camera);
	void viewport_set_scenario(RID p_viewport, RID p_scenario);
	void viewport_attach_canvas(RID p_viewport, RID p_canvas);
	void viewport_remove_canvas(RID p_viewport, RID p_canvas);
	void viewport_set_canvas_transform(RID p_viewport, RID p_canvas, const Transform2D &p_offset);
	void viewport_set_transparent_background(RID p_viewport, bool p_enabled);
	void viewport_set_use_hdr_2d(RID p_viewport, bool p_use_hdr_2d);

	bool viewport_is_using_hdr_2d(RID p_viewport) const;
	bool viewport_is_compositing_linear(RID p_viewport) const;
	float viewport_get_display_paper_white(RID p_viewport) const;
	void viewport_set_hdr_ui_calibration(RID p_viewport, float p_paper_white_nits, float p_scrim_nits);

	void viewport_set_global_canvas_transform(RID p_viewport, const Transform2D &p_transform);
	void viewport_set_canvas_stacking(RID p_viewport, RID p_canvas, int p_layer, int p_sublayer);

	void viewport_set_canvas_cull_mask(RID p_viewport, uint32_t p_canvas_cull_mask);

	void viewport_set_positional_shadow_atlas_size(RID p_viewport, int p_size, bool p_16_bits = true);
	void viewport_set_positional_shadow_atlas_quadrant_subdivision(RID p_viewport, int p_quadrant, int p_subdiv);

	void viewport_set_msaa_2d(RID p_viewport, RSE::ViewportMSAA p_msaa);
	void viewport_set_msaa_3d(RID p_viewport, RSE::ViewportMSAA p_msaa);
	void viewport_set_screen_space_aa(RID p_viewport, RSE::ViewportScreenSpaceAA p_mode);
	void viewport_set_use_taa(RID p_viewport, bool p_use_taa);
	void viewport_set_use_debanding(RID p_viewport, bool p_use_debanding);
	void viewport_set_force_motion_vectors(RID p_viewport, bool p_force_motion_vectors);
	void viewport_set_use_occlusion_culling(RID p_viewport, bool p_use_occlusion_culling);
	void viewport_set_occlusion_rays_per_thread(int p_rays_per_thread);
	void viewport_set_occlusion_culling_build_quality(RSE::ViewportOcclusionCullingBuildQuality p_quality);
	void viewport_set_mesh_lod_threshold(RID p_viewport, float p_pixels);

	virtual int viewport_get_render_info(RID p_viewport, RSE::ViewportRenderInfoType p_type, RSE::ViewportRenderInfo p_info);
	virtual void viewport_set_debug_draw(RID p_viewport, RSE::ViewportDebugDraw p_draw);

	void viewport_set_measure_render_time(RID p_viewport, bool p_enable);
	float viewport_get_measured_render_time_cpu(RID p_viewport) const;
	float viewport_get_measured_render_time_gpu(RID p_viewport) const;

	void viewport_set_snap_2d_transforms_to_pixel(RID p_viewport, bool p_enabled);
	void viewport_set_snap_2d_vertices_to_pixel(RID p_viewport, bool p_enabled);

	void viewport_set_default_canvas_item_texture_filter(RID p_viewport, RSE::CanvasItemTextureFilter p_filter);
	void viewport_set_default_canvas_item_texture_repeat(RID p_viewport, RSE::CanvasItemTextureRepeat p_repeat);

	void viewport_set_sdf_oversize_and_scale(RID p_viewport, RSE::ViewportSDFOversize p_over_size, RSE::ViewportSDFScale p_scale);

	virtual RID viewport_find_from_screen_attachment(DisplayServerEnums::WindowID p_id = DisplayServerEnums::MAIN_WINDOW_ID) const;

	void viewport_set_vrs_mode(RID p_viewport, RSE::ViewportVRSMode p_mode);
	void viewport_set_vrs_update_mode(RID p_viewport, RSE::ViewportVRSUpdateMode p_mode);
	void viewport_set_vrs_texture(RID p_viewport, RID p_texture);

	void handle_timestamp(String p_timestamp, uint64_t p_cpu_time, uint64_t p_gpu_time);

	void viewport_prepare_native_output_cull(const Ref<Viewport::CameraCapture> &p_capture);
	void viewport_invoke_native_camera_subscribers(const Ref<Viewport::CameraCapture> &p_capture);
	bool is_camera_invocation_active() const { return camera_invocation_stack_depth != 0; }

	void draw_viewports(bool p_swap_buffers);

	bool free(RID p_rid);

	int get_total_objects_drawn() const;
	int get_total_primitives_drawn() const;
	int get_total_draw_calls_used() const;
	int get_num_viewports_with_motion_vectors() const;

	// Workaround for setting this on thread.
	void call_set_vsync_mode(DisplayServerEnums::VSyncMode p_mode, DisplayServerEnums::WindowID p_window);

	RendererViewport();
	virtual ~RendererViewport() {}
};
