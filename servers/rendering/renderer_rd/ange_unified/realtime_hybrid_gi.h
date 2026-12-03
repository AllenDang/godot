/**************************************************************************/
/*  realtime_hybrid_gi.h                                                  */
/**************************************************************************/

#pragma once

#include "ange_unified_types.h"
#include "core/math/projection.h"
#include "core/math/transform_3d.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/gi_probe_update.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/gi_screen_probes.glsl.gen.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_buffers_rd.h"
#include "servers/rendering/rendering_device.h"

namespace RendererSceneRenderImplementation {

// 100% Zero-Bake Real-Time Hybrid Global Illumination:
//   Layer 1: 3-Cascade 32x16x32 Toroidal World Radiance Clipmap (1m / 4m / 16m)
//            fed by a 128x128 Directional RSM + Lit Screen Surfels + Multi-Bounce Feedback
//   Layer 2: Quarter-Resolution Screen-Space Short-Range Ray-Split GI (0..1.5m) + Contact Horizon AO
class RealtimeHybridGI {
private:
	RID irradiance_l0_ping[2]; // 32 x 16 x 96 RGBA16F
	RID direction_l1_tex; // 32 x 16 x 96 RGBA8_SNORM
	uint32_t current_ping = 0;
	uint32_t sr_ping = 0;
	bool history_valid = false;

	// Lightweight 128x128 Directional Reflective Shadow Map (RSM)
	RID rsm_flux_tex; // RGBA8_UNORM
	RID rsm_normal_tex; // RGBA8_UNORM
	RID rsm_depth_tex; // D16_UNORM / D32_SFLOAT
	RID rsm_framebuffer;
	Projection last_rsm_world_to_uv;
	Projection last_rsm_uv_to_world;
	Vector3 last_rsm_center;
	Vector3 last_rsm_sun_dir;
	Vector3 prev_probe_sun_dir;
	bool rsm_valid = false;

	Vector3 prev_cascade_origins[ANGE_GI_CASCADES];

	GiProbeUpdateShaderRD probe_shader;
	RID probe_shader_version;
	RID probe_pipeline;
	RID probe_params_ubo;

	GiScreenProbesShaderRD screen_shader;
	RID screen_shader_version;
	RID screen_pipeline;
	RID screen_params_ubo;

	RID linear_sampler;
	RID nearest_sampler;
	RID fallback_white_2d;
	bool initialized = false;

public:
	void initialize();
	void free();

	bool should_refresh_rsm(const Vector3 &p_cam_origin, const Vector3 &p_sun_dir, uint64_t p_frame) const;
	void prepare_rsm_view(const Vector3 &p_cam_origin, const Vector3 &p_sun_dir, Projection &r_proj, Transform3D &r_xform);
	void mark_rsm_rendered(const Vector3 &p_cam_origin, const Vector3 &p_sun_dir, const Projection &p_proj, const Transform3D &p_xform);
	_FORCE_INLINE_ void invalidate_rsm() { rsm_valid = false; }

	void update_world_and_screen_probes(
			uint64_t p_frame,
			Ref<RenderSceneBuffersRD> p_rb,
			const Transform3D &p_cam_transform,
			const Projection &p_cam_projection,
			const Vector3 &p_sun_dir,
			const Color &p_sun_illuminance,
			const Color &p_sky_zenith,
			const Color &p_sky_ground,
			bool p_enable_gi,
			float p_ssao_radius,
			float p_ssao_intensity,
			RID p_prev_color_tex,
			RID p_prev_depth_tex,
			const Projection &p_prev_view_proj,
			bool p_prev_frame_valid,
			AngeUnifiedParamsUBO &r_ubo,
			RID &r_screen_short_range_tex);

	_FORCE_INLINE_ RID get_rsm_framebuffer() const { return rsm_framebuffer; }
	_FORCE_INLINE_ RID get_irradiance_l0_texture() const { return irradiance_l0_ping[current_ping]; }
	_FORCE_INLINE_ RID get_direction_l1_texture() const { return direction_l1_tex; }
	_FORCE_INLINE_ RID get_fallback_screen_gi_texture() const { return fallback_white_2d; }
};

} // namespace RendererSceneRenderImplementation
