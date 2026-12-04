#pragma once

#include "core/math/aabb.h"
#include "core/object/object_id.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/gi_voxel_bounce.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/gi_voxel_boundary.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/gi_voxel_light.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/gi_voxel_probe.glsl.gen.h"
#include "servers/rendering/renderer_rd/storage_rd/render_data_rd.h"

namespace RendererSceneRenderImplementation {

// The near world-probe cascade covers 32 x 16 x 32 metres at 1 m spacing.
// Capture the material shells at twice that resolution, independently of the eye.
class WorldVoxelGI {
	static constexpr uint32_t CELL_COUNT = 64 * 32 * 64;
	static constexpr uint32_t GEOMETRY_BYTES = (CELL_COUNT * (1 + 6 * 3) + CELL_COUNT / (64 * 32)) * sizeof(uint32_t);

	GiVoxelBoundaryShaderRD boundary_shader;
	RID boundary_version, boundary_pipeline, boundary_radiance;
	GiVoxelLightShaderRD light_shader;
	GiVoxelBounceShaderRD bounce_shader;
	RID bounce_version, bounce_pipeline;
	GiVoxelProbeShaderRD probe_shader;
	RID light_version, probe_version, light_pipeline, probe_pipeline;
	RID geometry, params, lights, lit_faces, probes, incident, ray_hits, sampler, framebuffer, raster_target;
	uint32_t light_capacity = 0;
	AABB bounds;
	ObjectID owner;
	RID scenario;
	uint32_t layers = 0;
	uint64_t last_refresh = 0;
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
	void invalidate_for(ObjectID p_owner) { if (owner == p_owner) { valid = false; } }
	void update_boundary(RID p_camera, RID p_sky, RID p_next_sky);
	void free();
	AABB request_region(ObjectID p_owner, RID p_scenario, uint32_t p_layers, const Vector3 &p_camera, uint64_t p_frame, int p_rays, uint32_t p_refresh_frames, bool p_reflections);
	void begin_capture(const RenderDataRD *p_data, const Vector3 &p_sun_direction, const Color &p_sun_power, uint32_t p_sun_mask, bool p_physical_units);
	void integrate();
	RID get_framebuffer() const { return framebuffer; }
	RID get_geometry() const { return geometry; }
	RID get_params() const { return params; }
	RID get_probes() const { return probes; }
	const AABB &get_bounds() const { return bounds; }
	bool matches_layers(uint32_t p_mask, uint32_t p_region_layers) const { return ((p_mask ^ layers) & p_region_layers) == 0; }
	bool uses_reflections() const { return reflections_enabled; }
	bool is_valid() const { return valid; }
};
} // namespace RendererSceneRenderImplementation
