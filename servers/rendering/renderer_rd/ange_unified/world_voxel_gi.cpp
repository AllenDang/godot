/**************************************************************************/
/*  world_voxel_gi.cpp                                                    */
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

#include "world_voxel_gi.h"

#include "core/config/project_settings.h"
#include "servers/rendering/renderer_rd/storage_rd/light_storage.h"
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"
#include "servers/rendering/rendering_server_globals.h" // IWYU pragma: keep. RENDER_TIMESTAMP macro uses RSG.
#include "servers/rendering/storage/camera_attributes_storage.h"
#include "servers/rendering/storage/utilities.h"

namespace RendererSceneRenderImplementation {

void WorldVoxelGI::allocate_volume(Volume &r_volume) {
	RD *rd = RD::get_singleton();
	r_volume.geometry = rd->storage_buffer_create(GEOMETRY_BYTES);
	rd->buffer_clear(r_volume.geometry, 0, GEOMETRY_BYTES);
	r_volume.geometry_dirty = false;
	r_volume.params = rd->uniform_buffer_create(sizeof(VoxelParams));
	RD::TextureFormat tf;
	tf.texture_type = RD::TEXTURE_TYPE_3D;
	tf.format = RD::DATA_FORMAT_R16G16B16A16_SFLOAT;
	tf.width = 64; // Surface radiance and escaped environment, side by side.
	tf.height = 16;
	tf.depth = 32 * 6;
	tf.usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_STORAGE_BIT;
	r_volume.probes = rd->texture_create(tf, RD::TextureView());
	r_volume.clear_set = RID();
	r_volume.light_set = RID();
	r_volume.trace_set = RID();
	r_volume.gather_set = RID();
	r_volume.bounce_gather_set = RID();
	r_volume.reflect_set = RID();
}

void WorldVoxelGI::initialize(bool p_array_sky) {
	array_sky = p_array_sky;
	default_reflections = GLOBAL_GET("rendering/reflections/world_space/enabled");
	const int requested_rays = GLOBAL_GET("rendering/global_illumination/ange_unified/world_probe_ray_count");
	default_rays = requested_rays <= 32 ? 32 : 64;
	// Defer the ~34-48 MiB 3D textures, geometry SSBOs, and compute pipelines
	// until a view actually requests voxel_visibility or world_reflections.
	// Keep only 224 bytes of zeroed dummy buffers for safe descriptor binding.
	RD *rd = RD::get_singleton();
	Vector<uint8_t> z_geom;
	z_geom.resize(128);
	memset(z_geom.ptrw(), 0, z_geom.size());
	dummy_geometry = rd->storage_buffer_create(z_geom.size(), z_geom);
	Vector<uint8_t> z_params;
	z_params.resize(sizeof(VoxelParams));
	memset(z_params.ptrw(), 0, z_params.size());
	dummy_params = rd->uniform_buffer_create(sizeof(VoxelParams), z_params);
}

void WorldVoxelGI::ensure_allocated() {
	if (gpu_allocated) {
		return;
	}
	RD *rd = RD::get_singleton();
	allocate_volume(volumes[published]);
	RD::TextureFormat tf;
	tf.texture_type = RD::TEXTURE_TYPE_3D;
	tf.format = RD::DATA_FORMAT_R16G16B16A16_SFLOAT;
	tf.width = 64 * 3;
	tf.height = 32 * 2;
	tf.depth = 64;
	tf.usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_STORAGE_BIT;
	lit_faces = rd->texture_create(tf, RD::TextureView());
	// Bounce deltas must never replace the cached RGBA16F direct light. Its packed
	// reflection seed is encoded from FP32 and cannot be recovered from RGBA16F.
	bounce_faces = rd->texture_create(tf, RD::TextureView());
	direct_radiance = rd->storage_buffer_create(6 * CELL_COUNT * sizeof(uint32_t));
	tf.width = 32;
	tf.height = 16;
	tf.depth = 32 * 6;
	incident = rd->texture_create(tf, RD::TextureView());
	tf = RD::TextureFormat();
	tf.width = 128;
	tf.height = 128;
	tf.format = RD::DATA_FORMAT_R8_UNORM;
	tf.usage_bits = RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_TRANSIENT_BIT;
	tf.is_discardable = true;
	raster_target = rd->texture_create(tf, RD::TextureView());
	framebuffer = rd->framebuffer_create({ raster_target });
	RD::SamplerState linear;
	linear.min_filter = RD::SAMPLER_FILTER_LINEAR;
	linear.mag_filter = RD::SAMPLER_FILTER_LINEAR;
	sampler = rd->sampler_create(linear);
	// ShaderRD::initialize() must only run once per ShaderRD instance: release_gpu_resources()
	// frees GPU versions/pipelines on idle eviction while variant_defines persist on the
	// ShaderRD members, so re-initializing on re-allocation triggers shader_rd.cpp:1688.
	if (!shaders_initialized) {
		Vector<String> variants = { "" };
		const Vector<String> ray_variants = { "#define ANGE_WORLD_PROBE_RAYS 32\n", "#define ANGE_WORLD_PROBE_RAYS 64\n" };
		String boundary_defines;
		if (array_sky) {
			boundary_defines += "#define USE_RADIANCE_OCTMAP_ARRAY\n";
		}
#ifdef REAL_T_IS_DOUBLE
		boundary_defines += "#define USE_DOUBLE_PRECISION\n";
#endif
		boundary_shader.initialize(ray_variants, boundary_defines, {}, { ShaderRD::DynamicBuffer::encode(0, 0) });
		clear_shader.initialize(variants);
		light_shader.initialize(variants);
		bounce_shader.initialize(variants);
		trace_shader.initialize(ray_variants);
		probe_shader.initialize(ray_variants, rd->has_feature(RD::SUPPORTS_HALF_FLOAT) ? "#define EXPLICIT_FP16\n" : "");
		shaders_initialized = true;
	}
	boundary_version = boundary_shader.version_create();
	clear_version = clear_shader.version_create();
	clear_pipeline = rd->compute_pipeline_create(clear_shader.version_get_shader(clear_version, 0));
	light_version = light_shader.version_create();
	light_pipeline = rd->compute_pipeline_create(light_shader.version_get_shader(light_version, 0));
	bounce_version = bounce_shader.version_create();
	bounce_pipeline = rd->compute_pipeline_create(bounce_shader.version_get_shader(bounce_version, 0));
	trace_version = trace_shader.version_create();
	probe_version = probe_shader.version_create();
	set_probe_rays(default_rays);
	gpu_allocated = true;
	idle_frames = 0;
}

void WorldVoxelGI::release_gpu_resources() {
	if (!gpu_allocated) {
		return;
	}
	invalidate_for(owner);
	RD *rd = RD::get_singleton();
	for (Volume &volume : volumes) {
		volume.clear_set = RID();
		volume.light_set = RID();
		volume.trace_set = RID();
		volume.gather_set = RID();
		volume.bounce_gather_set = RID();
		volume.reflect_set = RID();
		if (volume.geometry.is_valid()) {
			rd->free_rid(volume.geometry);
			rd->free_rid(volume.params);
			rd->free_rid(volume.probes);
		}
		volume.geometry = RID();
		volume.params = RID();
		volume.probes = RID();
		volume.bounds = AABB();
		volume.reflection_atlas = RID();
		volume.region_layers = 0;
		volume.geometry_dirty = false;
	}
	boundary_uset_cache = BoundaryUsetCache();
	auto free_rid = [&](RID &r_id) {
		if (r_id.is_valid()) {
			rd->free_rid(r_id);
			r_id = RID();
		}
	};
	free_rid(framebuffer);
	free_rid(raster_target);
	free_rid(lights);
	free_rid(lit_faces);
	free_rid(bounce_faces);
	free_rid(direct_radiance);
	free_rid(incident);
	free_rid(ray_hits);
	free_rid(boundary_radiance);
	free_rid(boundary_pipeline);
	free_rid(clear_pipeline);
	free_rid(sampler);
	free_rid(light_pipeline);
	free_rid(bounce_pipeline);
	free_rid(trace_pipeline);
	free_rid(probe_pipeline);
	free_rid(cached_gather_pipeline);
	if (boundary_version.is_valid()) {
		boundary_shader.version_free(boundary_version);
		boundary_version = RID();
	}
	if (clear_version.is_valid()) {
		clear_shader.version_free(clear_version);
		clear_version = RID();
	}
	if (bounce_version.is_valid()) {
		bounce_shader.version_free(bounce_version);
		bounce_version = RID();
	}
	if (light_version.is_valid()) {
		light_shader.version_free(light_version);
		light_version = RID();
	}
	if (trace_version.is_valid()) {
		trace_shader.version_free(trace_version);
		trace_version = RID();
	}
	if (probe_version.is_valid()) {
		probe_shader.version_free(probe_version);
		probe_version = RID();
	}
	active_rays = 0;
	light_capacity = 0;
	previous_lights.clear();
	previous_params = {};
	published = 0;
	building = 0;
	gpu_allocated = false;
	idle_frames = 0;
}

void WorldVoxelGI::mark_unused_frame() {
	if (!gpu_allocated) {
		return;
	}
	if (++idle_frames >= IDLE_RELEASE_FRAMES) {
		release_gpu_resources();
	}
}

void WorldVoxelGI::set_probe_rays(uint32_t p_rays) {
	if (active_rays == p_rays) {
		return;
	}
	RD *rd = RD::get_singleton();
	if (active_rays != 0) {
		for (RID resource : { boundary_pipeline, trace_pipeline, probe_pipeline, cached_gather_pipeline, boundary_radiance, ray_hits }) {
			if (resource.is_valid()) {
				rd->free_rid(resource);
			}
		}
	}
	active_rays = p_rays;
	ray_variant = p_rays == 64 ? 1 : 0;
	boundary_pipeline = rd->compute_pipeline_create(boundary_shader.version_get_shader(boundary_version, ray_variant));
	trace_pipeline = rd->compute_pipeline_create(trace_shader.version_get_shader(trace_version, ray_variant));
	probe_pipeline = rd->compute_pipeline_create(probe_shader.version_get_shader(probe_version, ray_variant));
	RD::PipelineSpecializationConstant spec;
	spec.type = RD::PIPELINE_SPECIALIZATION_CONSTANT_TYPE_BOOL;
	spec.constant_id = 0;
	spec.bool_value = false;
	cached_gather_pipeline = rd->compute_pipeline_create(probe_shader.version_get_shader(probe_version, ray_variant), { spec });
	boundary_radiance = rd->storage_buffer_create(8 * p_rays * 8 * sizeof(float));
	ray_hits = rd->storage_buffer_create(32 * 16 * 32 * p_rays * sizeof(uint32_t));
	for (Volume &v : volumes) {
		v.trace_set = RID();
		v.gather_set = RID();
		v.bounce_gather_set = RID();
	}
	boundary_uset_cache = BoundaryUsetCache();
	hits_valid = false;
	valid = false;
}

void WorldVoxelGI::invalidate_for(ObjectID p_owner) {
	if (owner == p_owner) {
		valid = false;
		hits_valid = false;
		incremental_pending = false;
		incremental_capture = false;
		has_prev_dynamic_aabb = false;
		next_group_z = -1;
		pending_bounce = 0;
		capture_defer_pending = false;
		RendererUtilities::voxel_scenario = RID();
		RendererUtilities::voxel_bounds = AABB();
	}
}

void WorldVoxelGI::free() {
	release_gpu_resources();
	RD *rd = RD::get_singleton();
	if (dummy_geometry.is_valid()) {
		rd->free_rid(dummy_geometry);
		dummy_geometry = RID();
	}
	if (dummy_params.is_valid()) {
		rd->free_rid(dummy_params);
		dummy_params = RID();
	}
}

AABB WorldVoxelGI::request_region(ObjectID p_owner, RID p_scenario, RID p_environment, uint32_t p_layers, const Vector3 &p_camera, uint64_t p_frame, int p_rays, uint32_t p_refresh_frames, bool p_reflections) {
	idle_frames = 0;
	ensure_allocated();
	if (incremental_pending) {
		// A canceled render consumed the mask without rasterizing it.
		RendererUtilities::voxel_all_dirty.store(true, std::memory_order_release);
		incremental_pending = false;
	}
	set_probe_rays(p_rays == 0 ? default_rays : uint32_t(p_rays));
	if (reflections_enabled != p_reflections) {
		reflections_enabled = p_reflections;
		valid = false;
	}
	const Vector3 size(32, 16, 32);
	const AABB next((p_camera + Vector3(0.5, 0.5, 0.5)).floor() - size * 0.5, size);
	const bool same_view = owner == p_owner && scenario == p_scenario && layers == p_layers && environment == p_environment;
	const Vector3 shift = (next.position - volumes[published].bounds.position).abs();
	// A camera cut or an incompatible view must never sample the old scene. A
	// walking camera can use its completed world-space grid during the refresh.
	const bool immediate = !valid || !same_view || shift[shift.max_axis_index()] >= size.y * 0.25f;
	// First-hit traversal is substantially heavier than the three cached gathers.
	// When p_refresh_frames >= 6, amortize across the full double-buffered window:
	// Frame 0 = voxel capture + sky boundary only; middle frames = light + Z-slab trace/probe;
	// final 3 frames = 1 bounce per frame (publishing on bounce 3). Immediate builds stay 1-frame.
	const uint64_t gi_epoch = RendererUtilities::get_voxel_mutation_epoch();
	const uint64_t lighting_epoch = RendererUtilities::get_gi_lighting_mutation_epoch();
	const bool relight = lighting_epoch != published_lighting_epoch;
	const bool in_flight = next_group_z >= 0 || pending_bounce > 0;
	if (!immediate && p_refresh_frames > 1 && in_flight) {
		return AABB();
	}
	if (!immediate && !in_flight && next == volumes[published].bounds &&
			((published_gi_epoch == gi_epoch && !relight) || p_frame - last_refresh < p_refresh_frames)) {
		return AABB();
	}
	// Consume only on a scheduled refresh. A mutation after this snapshot must
	// survive until the next capture, including during an amortized build.
	const bool all_dirty = RendererUtilities::voxel_all_dirty.exchange(false, std::memory_order_acq_rel);
	const bool reuse = !all_dirty && !immediate && !in_flight && hits_valid &&
			next == volumes[published].bounds && RendererUtilities::voxel_bounds == next && RendererUtilities::voxel_scenario == scenario;
	dirty_bmin = Vector3i(15, 7, 15);
	dirty_bmax = Vector3i();
	int dirty_count = 0;
	for (int i = 0; i < 64; i++) {
		uint32_t bits = RendererUtilities::voxel_dirty_bricks[i].exchange(0, std::memory_order_relaxed);
		for (int bit = 0; reuse && bits && dirty_count <= 32; bit++, bits >>= 1) {
			if (bits & 1u) {
				const Vector3i brick(bit & 15, (i % 4) * 2 + (bit >> 4), i / 4);
				dirty_bmin = dirty_bmin.min(brick);
				dirty_bmax = dirty_bmax.max(brick);
				dirty_count++;
			}
		}
	}
	relight_pending = reuse && dirty_count == 0 && relight;
	if (reuse && dirty_count == 0 && !relight) {
		published_gi_epoch = gi_epoch;
		return AABB();
	}
	const Vector3i span = dirty_bmax - dirty_bmin + Vector3i(1, 1, 1);
	incremental_pending = reuse && dirty_count > 0 && dirty_count <= 32 && span.x * span.y * span.z <= 64;
	if (incremental_pending) {
		dirty_aabb = AABB(next.position + Vector3(dirty_bmin) * 2, Vector3(span) * 2);
	}
	hits_valid = false;
	const bool single_frame = immediate || incremental_pending || relight_pending;
	const bool full_amortize = !single_frame && p_refresh_frames >= 6u;
	uint32_t frames = 1u;
	if (full_amortize) {
		const uint32_t trace_frames = CLAMP(p_refresh_frames - 4u, 1u, uint32_t(PROBE_GROUPS_Z));
		frames = trace_frames;
		groups_per_frame = Math::division_round_up(uint32_t(PROBE_GROUPS_Z), trace_frames);
		defer_scatter = false;
		defer_integrate = true;
		split_bounces = true;
	} else {
		frames = single_frame ? 1u : CLAMP(p_refresh_frames, 1u, 4u);
		groups_per_frame = Math::division_round_up(uint32_t(PROBE_GROUPS_Z), frames);
		defer_scatter = !single_frame && p_refresh_frames > 4;
		defer_integrate = false;
		split_bounces = false;
	}
	building = !full_amortize && frames == 1u ? published : 1 - published;
	if (building == published && !incremental_pending) {
		valid = false;
	}
	volumes[building].bounds = next;
	// Keep both grids covered while an amortized capture is in flight.
	RendererUtilities::voxel_scenario = p_scenario;
	RendererUtilities::voxel_bounds = valid ? next.merge(volumes[published].bounds) : next;
	next_group_z = -1;
	pending_bounce = 0;
	capture_defer_pending = false;
	owner = p_owner;
	scenario = p_scenario;
	environment = p_environment;
	layers = p_layers;
	last_refresh = p_frame;
	// Allow one amortized settle refresh after an immediate scene-mount/camera-cut capture
	// (when sky/async textures/lights may still settle on frame 0), then gate steady-state to 0 ms.
	building_gi_epoch = immediate ? 0u : gi_epoch;
	building_lighting_epoch = lighting_epoch;
	return next;
}

void WorldVoxelGI::begin_capture(const RenderDataRD *p_data, const Vector3 &p_sun_direction, const Color &p_sun_power, uint32_t p_sun_mask, bool p_physical_units, bool p_reusable, bool p_same_surfaces, bool p_has_dynamic_aabb, const AABB &p_dynamic_aabb) {
	static_assert(sizeof(VoxelParams) == 96);
	static_assert(sizeof(VoxelLight) == 80);
	RD *rd = RD::get_singleton();
	Volume &volume = volumes[building];
	if (volume.geometry.is_null()) {
		allocate_volume(volume);
	}
	next_group_z = 0;
	pending_bounce = 0;
	capture_defer_pending = defer_integrate;
	last_step_frame = UINT64_MAX;
	VoxelParams gpu = {};
	for (int k = 0; k < 3; k++) {
		gpu.origin_scale[k] = volume.bounds.position[k];
		gpu.sun_direction[k] = p_sun_direction[k];
		gpu.sun_power[k] = p_sun_power[k];
	}
	gpu.origin_scale[3] = 2.0f;
	LocalVector<VoxelLight> local;
	auto *storage = RendererRD::LightStorage::get_singleton();
	float exposure = p_data->camera_attributes.is_valid() ? RendererCameraAttributes::get_singleton()->camera_attributes_get_exposure_normalization_factor(p_data->camera_attributes) : 1.0f;
	gpu.sun_power[3] = exposure;
	if (p_data->sdfgi_update_data && p_data->sdfgi_update_data->update_static) {
		const PagedArray<RID> &region_lights = p_data->sdfgi_update_data->static_positional_lights[0];
		for (uint32_t i = 0; i < region_lights.size(); i++) {
			RID li = region_lights[i];
			RID base = storage->light_instance_get_base_light(li);
			RSE::LightType type = storage->light_get_type(base);
			if (type == RSE::LIGHT_DIRECTIONAL) {
				continue;
			}
			Transform3D transform = storage->light_instance_get_base_transform(li);
			Vector3 dir = -transform.basis.get_column(2).normalized();
			Color color = storage->light_get_color(base).srgb_to_linear();
			float energy = storage->light_get_param(base, RSE::LIGHT_PARAM_ENERGY) * storage->light_get_param(base, RSE::LIGHT_PARAM_INDIRECT_ENERGY) * exposure;
			if (p_physical_units) {
				float solid_angle = type == RSE::LIGHT_OMNI ? 4.0f : (type == RSE::LIGHT_AREA ? 2.0f : 1.0f);
				energy *= storage->light_get_param(base, RSE::LIGHT_PARAM_INTENSITY) / (Math::PI * solid_angle);
			} else {
				energy *= Math::PI;
			}
			if (storage->light_is_negative(base)) {
				energy = -energy;
			}
			if (Math::is_zero_approx(energy)) {
				continue;
			}
			VoxelLight light = {};
			light.mask[0] = storage->light_get_cull_mask(base);
			for (int k = 0; k < 3; k++) {
				light.position_range[k] = transform.origin[k];
				light.direction_cosine[k] = dir[k];
				light.power_attenuation[k] = color[k] * energy;
			}
			light.position_range[3] = MAX(0.001f, storage->light_get_param(base, RSE::LIGHT_PARAM_RANGE));
			light.power_attenuation[3] = storage->light_get_param(base, RSE::LIGHT_PARAM_ATTENUATION);
			if (type == RSE::LIGHT_SPOT) {
				light.shape[3] = 1.0f;
				light.shape[0] = 1.0f / MAX(0.001f, storage->light_get_param(base, RSE::LIGHT_PARAM_SPOT_ATTENUATION));
				light.direction_cosine[3] = Math::cos(Math::deg_to_rad(storage->light_get_param(base, RSE::LIGHT_PARAM_SPOT_ANGLE)));
			} else if (type == RSE::LIGHT_AREA) {
				const Vector2 size = storage->light_area_get_size(base);
				light.shape[3] = 2.0f;
				light.shape[1] = size.x * 0.5f;
				light.shape[2] = size.y * 0.5f;
				if (storage->light_area_get_normalize_energy(base)) {
					for (int k = 0; k < 3; k++) {
						light.power_attenuation[k] /= MAX(0.001f, float(size.x * size.y));
					}
				}
			}
			local.push_back(light);
		}
	}
	gpu.counts[0] = local.size();
	gpu.counts[1] = p_sun_mask;
	gpu.counts[2] = reflections_enabled;
	// Include time/vertex/skin-animated instances in the dirty brick box instead of
	// disqualifying the entire volume, preserving both their previous and current bounds.
	bool dyn_fits = true;
	auto expand_dirty = [&](const AABB &p_box) {
		const AABB padded = p_box.grow(RendererUtilities::VOXEL_CAPTURE_MARGIN);
		if (!volume.bounds.intersects_inclusive(padded)) {
			return;
		}
		const Vector3 limit(15, 7, 15);
		const Vector3i lo = ((padded.position - volume.bounds.position) * 0.5).clamp(Vector3(), limit).floor();
		const Vector3i hi = ((padded.get_end() - volume.bounds.position) * 0.5).clamp(Vector3(), limit).floor();
		dirty_bmin = dirty_bmin.min(lo);
		dirty_bmax = dirty_bmax.max(hi);
	};
	if (incremental_pending && (has_prev_dynamic_aabb || p_has_dynamic_aabb)) {
		if (has_prev_dynamic_aabb) {
			expand_dirty(prev_dynamic_aabb);
		}
		if (p_has_dynamic_aabb) {
			expand_dirty(p_dynamic_aabb);
		}
		const Vector3i span = dirty_bmax - dirty_bmin + Vector3i(1, 1, 1);
		if (span.x <= 0 || span.y <= 0 || span.z <= 0 || span.x * span.y * span.z > 64) {
			dyn_fits = false;
		} else {
			dirty_aabb = AABB(volume.bounds.position + Vector3(dirty_bmin) * 2, Vector3(span) * 2);
		}
	}
	has_prev_dynamic_aabb = p_has_dynamic_aabb;
	prev_dynamic_aabb = p_dynamic_aabb;
	// The culler always supplies the full region. A late change can therefore
	// fall back to a full, single-frame rebuild in the same volume.
	const bool epoch_ok = building_gi_epoch == RendererUtilities::get_voxel_mutation_epoch();
	const bool not_all_dirty = !RendererUtilities::voxel_all_dirty.load(std::memory_order_acquire);
	capture_reusable = p_reusable && epoch_ok && not_all_dirty;
	const bool cam_ok = previous_camera == p_data->scene_data->cam_transform;
	const bool layers_ok = volume.region_layers == p_data->render_sdfgi_regions[0].world_region_layers;
	const bool bounds_ok = volume.bounds == RendererUtilities::voxel_bounds;
	const bool params_ok = memcmp(&gpu, &previous_params, sizeof(gpu)) == 0;
	const bool lights_ok = local.size() == previous_lights.size() &&
			(local.is_empty() || memcmp(local.ptr(), previous_lights.ptr(), local.size() * sizeof(VoxelLight)) == 0);
	relight_only = relight_pending && p_same_surfaces && !p_has_dynamic_aabb && capture_reusable && layers_ok && bounds_ok;
	relight_pending = false;
	incremental_capture = incremental_pending && dyn_fits && capture_reusable && cam_ok && layers_ok && bounds_ok && params_ok && lights_ok;
	incremental_pending = false;
	previous_params = gpu;
	previous_camera = p_data->scene_data->cam_transform;
	if (incremental_capture) {
		for (int k = 0; k < 3; k++) {
			gpu.dirty_bmin[k] = dirty_bmin[k];
			gpu.dirty_bmax[k] = dirty_bmax[k];
		}
		gpu.dirty_bmin[3] = 1;
	}
	volume.reflection_atlas = p_data->reflection_atlas;
	volume.region_layers = p_data->render_sdfgi_regions[0].world_region_layers;
	if (volume.geometry_dirty && !relight_only) {
		if (volume.clear_set.is_null() || !rd->uniform_set_is_valid(volume.clear_set)) {
			volume.clear_set = UniformSetCacheRD::get_singleton()->get_cache(clear_shader.version_get_shader(clear_version, 0), 0,
					RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 0, volume.geometry));
		}
		RD::ComputeListID cl = rd->compute_list_begin();
		rd->compute_list_bind_compute_pipeline(cl, clear_pipeline);
		rd->compute_list_bind_uniform_set(cl, volume.clear_set, 0);
		auto pack_brick = [](const uint32_t *p_b) { return p_b[0] | (p_b[1] << 8) | (p_b[2] << 16) | (p_b[3] << 24); };
		uint32_t clear_pc[4] = { 0u, pack_brick(gpu.dirty_bmin), pack_brick(gpu.dirty_bmax), 0u };
		rd->compute_list_set_push_constant(cl, clear_pc, sizeof(clear_pc));
		if (incremental_capture) {
			const Vector3i span = dirty_bmax - dirty_bmin + Vector3i(1, 1, 1);
			rd->compute_list_dispatch(cl, span.x, span.y, span.z);
		} else {
			rd->compute_list_dispatch(cl, 16, 8, 16);
		}
		rd->compute_list_add_barrier(cl);
		clear_pc[0] = 1u;
		rd->compute_list_set_push_constant(cl, clear_pc, sizeof(clear_pc));
		rd->compute_list_dispatch(cl, 1, 1, 1);
		rd->compute_list_end();
	}
	volume.geometry_dirty = true;
	const uint32_t needed = MAX(1u, local.size());
	if (needed > light_capacity) {
		if (lights.is_valid()) {
			rd->free_rid(lights);
		}
		light_capacity = Math::next_power_of_2(needed);
		lights = rd->storage_buffer_create(light_capacity * sizeof(VoxelLight));
		for (Volume &v : volumes) {
			v.light_set = RID();
		}
	}
	if (!incremental_capture && !local.is_empty()) {
		rd->buffer_update(lights, 0, local.size() * sizeof(VoxelLight), local.ptr());
	}
	previous_lights = std::move(local);
	rd->buffer_update(volume.params, 0, sizeof(gpu), &gpu);
}

void WorldVoxelGI::update_boundary(RID p_camera, RID p_sky, RID p_next_sky) {
	if (!gpu_allocated) {
		return;
	}
	RD *rd = RD::get_singleton();
	RID set;
	if (boundary_uset_cache.camera == p_camera && boundary_uset_cache.sky == p_sky && boundary_uset_cache.next_sky == p_next_sky &&
			boundary_uset_cache.uset.is_valid() && rd->uniform_set_is_valid(boundary_uset_cache.uset)) {
		set = boundary_uset_cache.uset;
	} else {
		set = UniformSetCacheRD::get_singleton()->get_cache(boundary_shader.version_get_shader(boundary_version, ray_variant), 0,
				RD::Uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER_DYNAMIC, 0, p_camera), RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 1, p_sky),
				RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 2, p_next_sky), RD::Uniform(RD::UNIFORM_TYPE_SAMPLER, 3, sampler),
				RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 4, boundary_radiance));
		boundary_uset_cache = { p_camera, p_sky, p_next_sky, set };
	}
	RD::ComputeListID cl = rd->compute_list_begin();
	rd->compute_list_bind_compute_pipeline(cl, boundary_pipeline);
	rd->compute_list_bind_uniform_set(cl, set, 0);
	rd->compute_list_dispatch(cl, 8, 1, 1);
	rd->compute_list_end();
}

void WorldVoxelGI::integrate(uint64_t p_frame) {
	if (!gpu_allocated || (next_group_z < 0 && pending_bounce == 0) || last_step_frame == p_frame) {
		return;
	}
	last_step_frame = p_frame;
	if (capture_defer_pending) {
		capture_defer_pending = false;
		return;
	}
	RENDER_TIMESTAMP("Unified: GI Voxel Integrate");
	Volume &volume = volumes[building];
	RD *rd = RD::get_singleton();
	auto *cache = UniformSetCacheRD::get_singleton();
	const RD::Uniform cells(RD::UNIFORM_TYPE_STORAGE_BUFFER, 0, volume.geometry);
	const RD::Uniform grid(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 1, volume.params);
	const RD::Uniform direct(RD::UNIFORM_TYPE_STORAGE_BUFFER, 4, direct_radiance);
	if (next_group_z == 0 && (volume.light_set.is_null() || !rd->uniform_set_is_valid(volume.light_set))) {
		volume.light_set = cache->get_cache(light_shader.version_get_shader(light_version, 0), 0, cells, grid,
				RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 2, lights), RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 3, lit_faces), direct);
	}
	auto gather_set = [&](RID &r_set, RID p_faces) {
		if (r_set.is_null() || !rd->uniform_set_is_valid(r_set)) {
			r_set = cache->get_cache(probe_shader.version_get_shader(probe_version, ray_variant), 0, cells, grid,
					RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 2, Vector<RID>({ sampler, p_faces })), RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 3, volume.probes),
					RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 4, boundary_radiance), RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 5, ray_hits),
					RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 6, incident));
		}
		return r_set;
	};
	RD::ComputeListID cl = rd->compute_list_begin();
	bool dispatched = false;
	auto dispatch = [&](RID p_pipeline, RID p_set, int p_size, bool p_first, bool p_last = false, int p_z = 0, int p_depth = 0) {
		if (dispatched) {
			// RD splits the graph command here, including storage/sampled layout transitions.
			rd->compute_list_add_barrier(cl);
		}
		rd->compute_list_bind_compute_pipeline(cl, p_pipeline);
		rd->compute_list_bind_uniform_set(cl, p_set, 0);
		const int32_t push[4] = { int32_t(p_first), int32_t(p_last), p_z, 0 };
		rd->compute_list_set_push_constant(cl, push, sizeof(push));
		rd->compute_list_dispatch_threads(cl, p_size, p_size / 2, p_depth ? p_depth : p_size);
		dispatched = true;
	};
	// Accumulate four distinct diffuse path lengths. Each step scatters only the
	// preceding increment. Visibility and energy never feed back between frames.
	if (next_group_z < PROBE_GROUPS_Z) {
		// Capture and direct lighting share the first frame. Give part of that
		// frame's gather to the reserved scatter frame and publish on the same frame.
		const bool share_scatter_frame = defer_scatter && groups_per_frame > 1;
		const int budget = share_scatter_frame && next_group_z == 0 ? groups_per_frame / 2 : groups_per_frame;
		const int groups = MIN(budget, PROBE_GROUPS_Z - next_group_z);
		if (volume.trace_set.is_null() || !rd->uniform_set_is_valid(volume.trace_set)) {
			volume.trace_set = cache->get_cache(trace_shader.version_get_shader(trace_version, ray_variant), 0, cells, grid,
					RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 4, boundary_radiance),
					RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 5, ray_hits));
		}
		if (incremental_capture) {
			rd->compute_list_bind_compute_pipeline(cl, clear_pipeline);
			rd->compute_list_bind_uniform_set(cl, volume.clear_set, 0);
			const uint32_t rebuild[4] = { 2u, 0u, 0u, 0u };
			rd->compute_list_set_push_constant(cl, rebuild, sizeof(rebuild));
			rd->compute_list_dispatch(cl, 1, 1, 1);
			rd->compute_list_add_barrier(cl);
		}
		// Lighting and primary traversal read the same geometry and write disjoint results.
		if (next_group_z == 0) {
			rd->compute_list_bind_compute_pipeline(cl, light_pipeline);
			rd->compute_list_bind_uniform_set(cl, volume.light_set, 0);
			rd->compute_list_dispatch_threads(cl, 64, 32, 64);
		}
		if (!relight_only) {
			rd->compute_list_bind_compute_pipeline(cl, trace_pipeline);
			rd->compute_list_bind_uniform_set(cl, volume.trace_set, 0);
			const int32_t push[4] = { 1, 0, next_group_z * 4, 0 };
			rd->compute_list_set_push_constant(cl, push, sizeof(push));
			rd->compute_list_dispatch(cl, 8u * active_rays, 4u, uint32_t(groups));
		}
		dispatched = true;
		dispatch(probe_pipeline, gather_set(volume.gather_set, lit_faces), 32, true, false, next_group_z * 4, groups * 4);
		next_group_z += groups;
		if (next_group_z == PROBE_GROUPS_Z && split_bounces) {
			pending_bounce = 1;
		}
		if (next_group_z < PROBE_GROUPS_Z || split_bounces || (defer_scatter && !share_scatter_frame)) {
			rd->compute_list_end();
			return;
		}
	}
	if (volume.reflect_set.is_null() || !rd->uniform_set_is_valid(volume.reflect_set)) {
		volume.reflect_set = cache->get_cache(bounce_shader.version_get_shader(bounce_version, 0), 0, cells, grid,
				RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 2, Vector<RID>({ sampler, incident })), RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 3, bounce_faces), direct);
	}
	const RID gather = gather_set(volume.bounce_gather_set, bounce_faces);
	const int first = split_bounces ? pending_bounce : 1;
	const int last = split_bounces ? pending_bounce : 3;
	for (int bounce = first; bounce <= last; bounce++) {
		dispatch(bounce_pipeline, volume.reflect_set, 64, bounce == 1, bounce == 3);
		dispatch(cached_gather_pipeline.is_valid() ? cached_gather_pipeline : probe_pipeline, gather, 32, false, bounce == 3);
	}
	rd->compute_list_end();
	if (last < 3) {
		pending_bounce = last + 1;
		return;
	}
	published = building;
	RendererUtilities::voxel_bounds = volumes[published].bounds;
	published_gi_epoch = building_gi_epoch;
	published_lighting_epoch = building_lighting_epoch;
	hits_valid = capture_reusable;
	incremental_capture = false;
	valid = true;
	next_group_z = -1;
	pending_bounce = 0;
}
} // namespace RendererSceneRenderImplementation
