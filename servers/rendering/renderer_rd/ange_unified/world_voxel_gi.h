/**************************************************************************/
/*  world_voxel_gi.h                                                      */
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

#include "core/math/aabb.h"
#include "core/object/object_id.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/gi_voxel_bounce.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/gi_voxel_boundary.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/gi_voxel_clear.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/gi_voxel_light.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/gi_voxel_probe.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/gi_voxel_trace.glsl.gen.h"
#include "servers/rendering/renderer_rd/storage_rd/render_data_rd.h"

namespace RendererSceneRenderImplementation {

// The near world-probe cascade covers 32 x 16 x 32 meters at 1 m spacing.
// Capture the material shells at twice that resolution, independently of the eye.
class WorldVoxelGI {
	static constexpr uint32_t CELL_COUNT = 64 * 32 * 64;
	static constexpr uint32_t GEOMETRY_BYTES = (CELL_COUNT * (1 + 6 * 3) + CELL_COUNT / (64 * 32) + 8) * sizeof(uint32_t);

	GiVoxelBoundaryShaderRD boundary_shader;
	RID boundary_version, boundary_pipeline, boundary_radiance;
	GiVoxelClearShaderRD clear_shader;
	RID clear_version, clear_pipeline;
	GiVoxelLightShaderRD light_shader;
	GiVoxelBounceShaderRD bounce_shader;
	RID bounce_version, bounce_pipeline;
	GiVoxelTraceShaderRD trace_shader;
	GiVoxelProbeShaderRD probe_shader;
	RID light_version, trace_version, probe_version, light_pipeline, trace_pipeline, probe_pipeline, cached_gather_pipeline;
	// Geometry, its transform, and all four diffuse path lengths are published together.
	struct Volume {
		RID geometry, params, probes;
		RID clear_set, light_set, trace_set, gather_set, reflect_set;
		AABB bounds;
		RID reflection_atlas;
		uint32_t region_layers = 0;
		bool geometry_dirty = false;
	};
	struct BoundaryUsetCache {
		RID camera, sky, next_sky, uset;
	} boundary_uset_cache;
	Volume volumes[2];
	int published = 0;
	int building = 0;
	static constexpr int PROBE_GROUPS_Z = 8; // 32 probes, four per workgroup.
	int next_group_z = -1;
	int groups_per_frame = PROBE_GROUPS_Z;
	bool defer_scatter = false;
	bool defer_integrate = false;
	bool capture_defer_pending = false;
	bool split_bounces = false;
	int pending_bounce = 0;
	uint64_t last_step_frame = UINT64_MAX;
	void allocate_volume(Volume &r_volume);
	RID lights, lit_faces, incident, ray_hits, sampler, framebuffer, raster_target;
	uint32_t light_capacity = 0;
	ObjectID owner;
	RID scenario, environment;
	uint32_t layers = 0;
	uint64_t last_refresh = 0;
	uint64_t building_gi_epoch = 0;
	uint64_t published_gi_epoch = 0;
	uint64_t building_geometry_epoch = 0;
	uint64_t published_geometry_epoch = 0;
	bool ray_hits_valid = false;
	bool geometry_buffers_match = false;
	bool relight = false;
	bool valid = false;
	bool default_reflections = false;
	uint32_t default_rays = 32;
	uint32_t active_rays = 0;
	int ray_variant = 0;
	void set_probe_rays(uint32_t p_rays);
	bool reflections_enabled = false;

public:
	void initialize(bool p_array_sky);
	bool wants_reflections(int p_requested) const { return p_requested < 0 ? default_reflections : p_requested != 0; }
	void invalidate_for(ObjectID p_owner) {
		if (owner == p_owner) {
			valid = false;
			ray_hits_valid = false;
			next_group_z = -1;
			pending_bounce = 0;
			capture_defer_pending = false;
		}
	}
	void update_boundary(RID p_camera, RID p_sky, RID p_next_sky);
	void free();
	AABB request_region(ObjectID p_owner, RID p_scenario, RID p_environment, uint32_t p_layers, const Vector3 &p_camera, uint64_t p_frame, int p_rays, uint32_t p_refresh_frames, bool p_reflections);
	// Returns true when the caller must rasterize the three capture axes.
	bool begin_capture(const RenderDataRD *p_data, const Vector3 &p_sun_direction, const Color &p_sun_power, uint32_t p_sun_mask, bool p_physical_units, bool p_same_surfaces);
	void integrate(uint64_t p_frame);
	RID get_framebuffer() const { return framebuffer; }
	RID get_geometry(bool p_capture = false) const { return volumes[p_capture ? building : published].geometry; }
	RID get_params(bool p_capture = false) const { return volumes[p_capture ? building : published].params; }
	RID get_probes() const { return volumes[published].probes; }
	const AABB &get_bounds(bool p_capture = false) const { return volumes[p_capture ? building : published].bounds; }
	bool matches_reflection(RID p_atlas, RID p_environment) const { return p_atlas.is_valid() && volumes[published].reflection_atlas == p_atlas && environment == p_environment; }
	bool matches_layers(uint32_t p_mask) const { return ((p_mask ^ layers) & volumes[published].region_layers) == 0; }
	bool uses_reflections() const { return reflections_enabled; }
	bool is_valid() const { return valid; }
};
} // namespace RendererSceneRenderImplementation
