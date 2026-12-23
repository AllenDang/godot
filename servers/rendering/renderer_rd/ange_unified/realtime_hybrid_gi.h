/**************************************************************************/
/*  realtime_hybrid_gi.h                                                  */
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

#include "core/math/projection.h"
#include "core/math/transform_3d.h"
#include "servers/rendering/renderer_rd/ange_unified/ange_unified_types.h"
#include "servers/rendering/renderer_rd/pipeline_cache_rd.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/gi_hiz_pyramid.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/gi_probe_update.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/gi_screen_denoise.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/gi_screen_guide.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/gi_screen_probes.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/lake_ppr.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/local_fog_lighting.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/water_caustics.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/water_near_profile.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/water_reflect_denoise.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/water_reflect_trace.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/water_shafts_denoise.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/water_underwater_godrays.glsl.gen.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_buffers_rd.h"
#include "servers/rendering/storage/environment_storage.h"

namespace RendererSceneRenderImplementation {

// Per render buffer: raster camera for the pending input and for the last filtered output.
struct WaterReflectionBuffers {
	bool ray_query = false;
	Size2i size;
	int tier = 0;
	uint64_t frame = 0;
	uint32_t ping = 0;
	RID water_pre_depth, water_pre_normal_rough, framebuffer, dispatch;
	RID water_refl_raw, water_refl_hit_dist, water_refl_history[2];

	void prepare(Ref<RenderSceneBuffersRD> p_rb, Size2i p_size, int p_tier);
};

struct WaterCausticsCache {
	RID gen_set, mip_set;
	float push_constants[12] = {};
};

struct ScreenGIHistory {
	uint64_t input_frame = 0;
	Projection projection;
	Transform3D camera;
	Vector2 color_uv_offset;
	float luminance_multiplier = 1.0f;
	RID exposure;
	Projection filtered_projection;
	Transform3D filtered_camera;
	uint32_t ping = 0;
	uint32_t filter_signature = 0;
	bool valid = false;

	// Per-render-buffer cached textures, mip slices, extents, and UniformSetCacheRD handles
	// so steady frames avoid RenderSceneBuffersRD HashMap lookups and Vector<RID> heap allocations.
	struct CachedResources {
		Size2i half_size;
		int levels = 0;
		bool use_guide = false;
		bool radiance = false;
		bool screen_trace = false;
		bool ao_only = false;
		bool filter = false;
		bool spatial_filter = false;
		bool populated = false;

		// RD texture dimensions are uint32_t; even the largest chain fits.
		static constexpr int MAX_MIPS = 32;
		Size2i mip_extents[MAX_MIPS];
		bool water_layout = false;
		bool fused_guide = false;
		uint64_t produced_frame = 0;
		RID produced_depth;
		RID produced_exposure;
		RID ppr_sets[2][3];
		Projection produced_projection;
		uint32_t produced_slot = 0;
		RID depth_tex[2];
		RID depth_mip[2][MAX_MIPS];
		RID radiance_tex[2];
		RID radiance_mip[2][MAX_MIPS];
		RID guide_tex;
		RID guide_mip[MAX_MIPS];
		RID raw_gi_tex;
		RID raw_bent_tex;
		RID mid_gi_tex;
		RID mid_bent_tex;
		RID mid_sigma_tex;
		RID filtered_gi_tex[2];
		RID filtered_bent_tex[2];

		RID guide_uset[2][MAX_MIPS];
		RID screen_uset[2];
		RID denoise_p1_uset[2];
		RID denoise_p2_uset[2];
		struct PyramidEntry {
			RID src_z;
			RID src_color;
			RID exposure;
			RID uset;
		};
		struct ReductionSets {
			PyramidEntry pyramid_l0[2][2];
			uint8_t pyramid_l0_next[2] = {};
			RID pyramid_uset[2][MAX_MIPS];
			int levels = 0;
			bool radiance = false;
		};
		ReductionSets gi_sets, water_sets;

		void clear() {
			*this = CachedResources();
		}
	} cache;
};

struct ScreenGITextures {
	RID short_range;
	RID bent_normal;
	RID linear_depth, quarter_depth;
	RID radiance;
};

// 100% Zero-Bake Real-Time Hybrid Global Illumination:
//   Layer 1: 3-Cascade 32x16x32 Toroidal World Radiance Clipmap (1m / 4m / 16m)
//            fed by a 128x128 Directional RSM + Lit Screen Surfels + Multi-Bounce Feedback
//   Layer 2: Half-resolution GT-SSILVB, bent normals and depth-guided reconstruction.
class RealtimeHybridGI {
private:
	LocalFogLightingShaderRD fog_shader;
	RID fog_version, fog_pipeline;
	RID irradiance_l0_ping[2]; // 32 x 16 x 96 RGBA16F
	RID direction_l1_tex; // 32 x 16 x 96 RGBA8_SNORM
	uint32_t current_ping = 0;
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
	uint64_t last_rsm_epoch = 0;
	uint64_t rsm_generation = 0;
	bool rsm_valid = false;

	Vector3 prev_cascade_origins[ANGE_GI_CASCADES];

	GiProbeUpdateShaderRD probe_shader;
	RID probe_shader_version;
	RID probe_pipeline;
	RID probe_params_ubo;
	RID convergence_pipeline;
	RID convergence_buffer;

	class ProbeComparison : public RefCounted {
		GDSOFTCLASS(ProbeComparison, RefCounted);

	public:
		bool equal = false;
		static void receive(const PackedByteArray &p_bytes, const Ref<ProbeComparison> &p_result);
	};
	Ref<ProbeComparison> comparison;
	uint32_t steady_frames = 0;
	uint64_t probe_rsm_generation = 0;
	Vector3 probe_sun_dir;
	Color probe_sun_color;
	Color probe_sky_top;
	Color probe_sky_ground;
	bool probe_rsm_valid = false;

	enum ScreenVariant {
		SCREEN_FULL,
		SCREEN_AO_ONLY,
		SCREEN_WITH_GUIDE,
		SCREEN_VARIANT_COUNT,
	};

	enum DenoiseVariant {
		DENOISE_P1_DEPTH,
		DENOISE_P1_GUIDE,
		DENOISE_P2_DEPTH,
		DENOISE_P2_GUIDE,
		DENOISE_AO_ONLY,
		DENOISE_VARIANT_COUNT,
	};

	GiScreenGuideShaderRD guide_shader;
	RID guide_version;
	PipelineCacheRD guide_pipeline;
	bool guide_shader_initialized = false;
	bool guide_supported = false;
	bool guide_storage_supported = false;
	bool use_packed_radiance = false;
	bool use_packed_sigma = false;
	LakePprShaderRD ppr_shader;
	bool ppr_shader_initialized = false;
	WaterReflectTraceShaderRD water_reflect_trace_shader;
	bool water_reflect_trace_shader_initialized = false;
	RID water_reflect_trace_version, water_reflect_trace_pipeline;
	RID water_reflect_trace_rt_pipeline;
	bool rt_supported = false;
	WaterReflectDenoiseShaderRD water_reflect_denoise_shader;
	bool water_reflect_denoise_shader_initialized = false;
	RID water_reflect_denoise_version, water_reflect_denoise_pipeline;
	WaterCausticsShaderRD water_caustics_shader;
	bool water_caustics_shader_initialized = false;
	WaterNearProfileShaderRD near_shader;
	bool near_shader_initialized = false;
	RID near_version, near_pipeline, near_buffer;
	WaterUnderwaterGodraysShaderRD water_underwater_godrays_shader;
	RID water_caustics_version, water_caustics_pipeline, water_caustics_mip_pipeline;
	RID water_underwater_godrays_version, water_underwater_godrays_pipeline;
	WaterShaftsDenoiseShaderRD water_shafts_denoise_shader;
	bool water_shafts_shaders_initialized = false;
	RID water_shafts_denoise_version, water_shafts_denoise_pipeline;
	RID water_mip_sampler, water_repeat_sampler;
	RID ppr_version, ppr_pipeline[3], ppr_bounds;
	uint32_t ppr_bounds_capacity = 0;
	GiHizPyramidShaderRD pyramid_shader;
	bool pyramid_shader_initialized = false;
	RID pyramid_version;
	RID pyramid_pipeline[2][7];
	GiScreenDenoiseShaderRD denoise_shader;
	bool denoise_shader_initialized = false;
	RID denoise_version;
	PipelineCacheRD denoise_pipeline[DENOISE_VARIANT_COUNT];
	bool denoise_pipeline_ready[DENOISE_VARIANT_COUNT] = {};

	GiScreenProbesShaderRD screen_shader;
	bool screen_shader_initialized = false;
	RID screen_shader_version;
	PipelineCacheRD screen_pipeline[SCREEN_VARIANT_COUNT];
	bool screen_pipeline_ready[SCREEN_VARIANT_COUNT] = {};
	bool probe_shader_initialized = false;
	bool fog_shader_initialized = false;
	RID screen_params_ubo;

	RID linear_sampler;
	RID nearest_sampler;
	RID fallback_white_2d;
	RID fallback_exposure_2d;
	RID fallback_bent;
	struct ProbeUsetEntry {
		RID prev_col;
		RID prev_dep;
		RID exposure;
		RID plate;
		RID uset;
	};
	ProbeUsetEntry probe_uset_cache[2][2];
	uint8_t probe_uset_next[2] = {};
	bool initialized = false;

	void ensure_screen_params_ubo();
	void ensure_rsm_targets();
	void ensure_world_probes();
	void ensure_convergence_pipeline();
	RID ensure_pyramid_shader(int p_mode);
	RID ensure_pyramid_pipeline(bool p_first_mip, int p_mode);
	RID ensure_guide_shader();
	RID ensure_screen_shader(ScreenVariant p_variant);
	RID ensure_denoise_shader(DenoiseVariant p_variant);
	RID ensure_water_ppr_shader(int p_variant);
	void ensure_water_reflect(bool p_need_rt);
	void ensure_water_caustics();
	void ensure_water_shafts();

	void prepare_pyramid(Ref<RenderSceneBuffersRD> p_rb, ScreenGIHistory &r_history, const RendererEnvironmentStorage::UnifiedLighting &p_quality, bool p_radiance, bool p_water);
	void reduce_pyramid(ScreenGIHistory::CachedResources &rc, uint32_t dst, RID src_z, RID src_color, bool water, bool full_water_hiz, RID exposure, Size2i effective_size);

public:
	RID project_lake(Ref<RenderSceneBuffersRD> rb, ScreenGIHistory &history, const Vector4 &plane, const LocalVector<float> &layer_bounds);
	struct WaterRayInputs {
		RID tlas, materials, scene, sky, next_sky, lights, shadow, shadow_sampler, probes;
	};
	bool supports_water_rt() const { return rt_supported; }
	RID reflect_water(WaterReflectionBuffers &r, const ScreenGIHistory::CachedResources &cache, RID scene_color_full, RID lake_reflection, RID unified, RID geometry, RID voxel_params, const ScreenGITextures &screen, const WaterRayInputs &rt, RID indirect_dispatch);
	RID project_caustics(Ref<RenderSceneBuffersRD> rb, WaterCausticsCache &previous, int size, RID detail, const Vector3 &sun, float time, Vector4 wind, RID normals, Vector2 sea_origin, Vector2 center);
	RID project_water_profile(RID unified, const WaterNearSource &source, Vector2 eye, float time);
	RID project_water_shafts(Ref<RenderSceneBuffersRD> rb, RID unified, RID lights, RID atlas,
			RID shadow_sampler, RID caustics, const Projection &projection, const Transform3D &camera, float time, int frame, int tier);
	void produce_water_pyramid(Ref<RenderSceneBuffersRD> p_rb, ScreenGIHistory &r_history, const RendererEnvironmentStorage::UnifiedLighting &p_quality, const Projection &p_projection, const Transform3D &p_camera, RID p_saved_depth, uint64_t p_frame, bool p_full_water_hiz, bool p_m1_valid);
	void initialize();
	RID prepare_transparent_depth(Ref<RenderSceneBuffersRD> p_rb, RID p_depth, const Projection &p_projection);
	void free();

	bool should_refresh_rsm(const Vector3 &p_cam_origin, const Vector3 &p_sun_dir, uint64_t p_frame) const;
	void prepare_rsm_view(const Vector3 &p_cam_origin, const Vector3 &p_sun_dir, Projection &r_proj, Transform3D &r_xform);
	void mark_rsm_rendered(const Vector3 &p_cam_origin, const Vector3 &p_sun_dir, const Projection &p_proj, const Transform3D &p_xform);
	_FORCE_INLINE_ void invalidate_rsm() { rsm_valid = false; }

	void update_world_and_screen_probes(
			Ref<RenderSceneBuffersRD> p_rb, RID p_environment,
			const Transform3D &p_cam_transform,
			const AABB &p_voxel_bounds,
			ScreenGIHistory &r_screen_history,
			const Vector3 &p_sun_dir,
			const Color &p_sun_illuminance,
			const Color &p_sky_zenith,
			const Color &p_sky_ground,
			const RendererEnvironmentStorage::UnifiedLighting &p_quality,
			bool p_world_reflections,
			bool p_enable_gi,
			float p_ssao_radius,
			float p_ssao_intensity,
			RID p_prev_color_tex,
			RID p_prev_depth_tex,
			bool p_prev_frame_valid, bool p_water,
			AngeUnifiedParamsUBO &r_ubo,
			ScreenGITextures &r_screen);

	_FORCE_INLINE_ RID get_rsm_framebuffer() const { return rsm_framebuffer; }
	void light_local_fog(RID p_volumes, uint32_t p_count, const AngeUnifiedParamsUBO &p_view,
			const Color &p_ambient, RID p_distant_sky, bool p_has_probes);
	RID get_irradiance_l0_texture() const;
	RID get_direction_l1_texture() const;
	_FORCE_INLINE_ RID get_fallback_screen_gi_texture() const { return fallback_white_2d; }
	_FORCE_INLINE_ RID get_fallback_bent_texture() const { return fallback_bent; }
};

} // namespace RendererSceneRenderImplementation
