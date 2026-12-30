/**************************************************************************/
/*  render_ange_unified_shadows.cpp                                       */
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

#include "core/object/callable_mp.h"
#include "servers/rendering/renderer_rd/ange_unified/ange_directional_shadow_cache.h"
#include "servers/rendering/renderer_rd/ange_unified/render_ange_unified.h"
#include "servers/rendering/renderer_rd/effects/separate_translucency.h"
#include "servers/rendering/renderer_rd/environment/hemioct_cloud_cache.h"
#include "servers/rendering/renderer_rd/storage_rd/light_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/mesh_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/particles_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/texture_storage.h"
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"
#include "servers/rendering/rendering_device.h"
#include "servers/rendering/rendering_server_default.h"
#include "servers/rendering/storage/environment_storage.h"
#include "servers/rendering/storage/ltc_lut.gen.h"
#include "servers/rendering/storage/utilities.h"

#include "modules/modules_enabled.gen.h" // IWYU pragma: keep

#ifdef MODULE_TEXTURE_STREAMING_ENABLED
#include "modules/texture_streaming/texture_streaming.h"
#endif

using namespace RendererSceneRenderImplementation;

Vector2 RenderAngeUnified::get_shadow_receiver_depths(const Ref<RenderSceneBuffers> &p_buffers, RID p_scenario, uint32_t p_layers, const CameraData &p_camera) {
	Ref<RenderSceneBuffersRD> rb = p_buffers;
	if (rb.is_null() || !rb->has_custom_data(RB_SCOPE_ANGE_UNIFIED)) {
		return Vector2();
	}
	Ref<RenderBufferDataAngeUnified> data = rb->get_custom_data(RB_SCOPE_ANGE_UNIFIED);
	auto &state = data->sdsm;
	const uint64_t frame = RSG::rasterizer->get_frame_number();
	const Transform3D &camera = p_camera.main_transform;
	if (state.scenario != p_scenario || state.layers != p_layers || frame > state.last_view_frame + 1 ||
			state.size != rb->get_effective_internal_size() || state.projection != p_camera.main_projection ||
			state.camera.origin.distance_to(camera.origin) > MAX(real_t(1.0), state.depths.x * 0.5) ||
			state.camera.basis.get_column(2).dot(camera.basis.get_column(2)) < 0.94 ||
			state.camera.basis.get_column(0).dot(camera.basis.get_column(0)) < 0.94) {
		state.generation++;
		state.depths = Vector2();
		state.next_sample_frame = frame;
	}
	state.size = rb->get_effective_internal_size();
	state.scenario = p_scenario;
	state.layers = p_layers;
	state.last_view_frame = frame;
	state.camera = camera;
	state.projection = p_camera.main_projection;
	state.requested = true;
	return state.depths;
}

void RenderAngeUnified::_receive_shadow_depths(const PackedByteArray &p_bytes, const Ref<RenderBufferDataAngeUnified> &p_data, uint64_t p_generation) {
	auto &state = p_data->sdsm;
	if (state.pending_generation == p_generation) {
		state.pending = false;
	}
	if (p_generation != state.generation || p_bytes.size() != 32 * sizeof(float)) {
		return;
	}
	float ranges[32];
	memcpy(ranges, p_bytes.ptr(), sizeof(ranges));
	float near_depth = std::numeric_limits<float>::max();
	float far_depth = 0.0f;
	for (int i = 0; i < 16; i++) {
		near_depth = MIN(near_depth, ranges[i * 2]);
		far_depth = MAX(far_depth, ranges[i * 2 + 1]);
	}
	if (!(near_depth > 0.0f && far_depth >= near_depth)) {
		state.depths = Vector2();
		return;
	}

	// Quarter-octave bins with a dead band. Camera motion inside a bin keeps
	// the cascade projection scale fixed, so the existing texel snapping works.
	for (int i = 0; i < 2; i++) {
		const real_t observation = i == 0 ? near_depth : far_depth;
		real_t &held = state.depths[i];
		if (held == 0.0 || observation < held * 0.84 || observation > held * 1.19) {
			held = Math::pow(2.0, Math::round(Math::log2(observation) * 4.0) * 0.25);
		}
	}
}

void RenderAngeUnified::_sample_shadow_depths(const Ref<RenderBufferDataAngeUnified> &p_data, const Projection &p_projection, uint64_t p_frame) {
	auto &state = p_data->sdsm;
	if (state.pending || p_frame < state.next_sample_frame || p_data->allocated_views != 1) {
		return;
	}

	RD *rd = RD::get_singleton();
	if (sdsm_version.is_null()) {
		Vector<String> variants;
		variants.push_back("");
		sdsm_shader.initialize(variants);
		sdsm_version = sdsm_shader.version_create();
		sdsm_pipeline = rd->compute_pipeline_create(sdsm_shader.version_get_shader(sdsm_version, 0));
	}
	if (state.buffer.is_null()) {
		state.buffer = rd->storage_buffer_create(32 * sizeof(float));
	}
	const RID sampler = RendererRD::MaterialStorage::get_singleton()->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
	const RID depth = p_data->get_depth_ping(p_data->last_valid_depth_ping);
	const RID set = UniformSetCacheRD::get_singleton()->get_cache(sdsm_shader.version_get_shader(sdsm_version, 0), 0,
			RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0, Vector<RID>({ sampler, depth })),
			RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1, state.buffer));
	const Projection inverse = p_projection.inverse();
	const float inverse_z[4] = { float(inverse[2][2]), float(inverse[3][2]), float(inverse[2][3]), float(inverse[3][3]) };
	RD::ComputeListID cl = rd->compute_list_begin();
	rd->compute_list_bind_compute_pipeline(cl, sdsm_pipeline);
	rd->compute_list_bind_uniform_set(cl, set, 0);
	rd->compute_list_set_push_constant(cl, inverse_z, sizeof(inverse_z));
	rd->compute_list_dispatch(cl, 4, 4, 1);
	rd->compute_list_end();
	state.next_sample_frame = p_frame + 8;
	state.pending_generation = state.generation;
	state.pending = rd->buffer_get_data_async(state.buffer, callable_mp_static(&RenderAngeUnified::_receive_shadow_depths).bind(p_data, state.generation)) == OK;
}

/* Unified Pre-Opaque Orchestration: D32 Directional PSSM + Local Shadows + Z-Bin Light Grid + Hybrid GI */

AABB RenderAngeUnified::get_world_probe_region(const Ref<RenderSceneBuffers> &p_buffers, RID p_scenario, RID p_environment, uint32_t p_layers, const Vector3 &p_camera) {
	world_voxels_touched_frame = RSG::rasterizer ? RSG::rasterizer->get_frame_number() : 0u;
	const auto quality = RendererEnvironmentStorage::get_singleton()->environment_get_unified_lighting(p_environment);
	const bool reflections = world_voxels.wants_reflections(quality.world_reflections) &&
			(!is_environment(p_environment) || environment_get_reflection_source(p_environment) != RSE::ENV_REFLECTION_SOURCE_DISABLED);
	// Lightweight sparse_probe / sparse_probe_ao profiles run world_bounce solely
	// on the <1 MiB 3-cascade irradiance grid + RSM without allocating WorldVoxelGI.
	const bool need_voxels = quality.voxel_visibility || reflections;
	if (!need_voxels) {
		world_voxels.invalidate_for(p_buffers->get_instance_id());
		world_voxels.mark_unused_frame();
		return AABB();
	}
	return world_voxels.request_region(p_buffers->get_instance_id(), p_scenario, p_environment, p_layers, p_camera,
			RSG::rasterizer->get_frame_number(), quality.world_rays, quality.world_refresh_frames, reflections);
}

uint32_t RenderAngeUnified::_prepare_directional_shadow_cache(const RenderDataRD *p_render_data, bool p_far_leaf_cutout) {
	auto &cache = directional_cache;
	const auto &passes = p_render_data->directional_shadows;
	const auto &rb = p_render_data->render_buffers;
	const auto &scene = *p_render_data->scene_data;
	auto *lights = RendererRD::LightStorage::get_singleton();
	const RID atlas = lights->directional_shadow_get_texture();
	if (passes.is_empty() || passes.size() > 4 || p_render_data->reflection_probe.is_valid() ||
			p_render_data->directional_light_count != 1 || scene.view_count != 1 || atlas.is_null() ||
			lights->directional_shadow_is_exposed() || RD::get_singleton()->texture_is_discardable(atlas) ||
			(rb->is_flora_tile_vis_active() && rb->get_flora_shadow_callback().is_valid())) {
		cache.invalidate();
		return 0;
	}

	const auto &first = p_render_data->render_shadows[passes[0]];
	const RID base = lights->light_instance_get_base_light(first.light);
	const auto mode = lights->light_directional_get_shadow_mode(base);
	const uint32_t count = mode == RSE::LIGHT_DIRECTIONAL_SHADOW_PARALLEL_4_SPLITS ? 4u : (mode == RSE::LIGHT_DIRECTIONAL_SHADOW_PARALLEL_2_SPLITS ? 2u : 1u);
	const int size = lights->directional_shadow_get_size();
	if (passes.size() != count || lights->light_instance_get_directional_rect(first.light) != Rect2(0, 0, size, size)) {
		cache.invalidate();
		return 0;
	}
	// These exact power-of-two rectangles were assigned before update_light_buffers.
	Rect2i rects[4];
	for (uint32_t i = 0; i < count; ++i) {
		const auto &pass = p_render_data->render_shadows[passes[i]];
		if (pass.light != first.light || pass.pass != int(i)) {
			cache.invalidate();
			return 0;
		}
		const Rect2 normalized = lights->light_instance_get_directional_shadow_atlas_rect(pass.light, i);
		const Rect2i rect(normalized.position * size, normalized.size * size);
		if (!rect.has_area() || ((rect.position.x | rect.position.y | rect.size.x | rect.size.y) & 15)) {
			cache.invalidate();
			return 0;
		}
		rects[i] = rect;
	}

	const uint64_t epoch = RendererUtilities::get_shadow_mutation_epoch();
	const uint64_t light_version = lights->light_get_version(base);
	const float threshold = get_debug_draw_mode() == RSE::VIEWPORT_DEBUG_DRAW_DISABLE_LOD ? 0.0f : scene.screen_mesh_lod_threshold;
	if (cache.atlas != atlas || cache.light != first.light || cache.scenario != first.scenario ||
			cache.environment != p_render_data->environment || cache.buffers != rb->get_instance_id() ||
			cache.camera != scene.camera || cache.camera_transform != scene.cam_transform || cache.camera_projection != scene.cam_projection ||
			cache.layers != scene.camera_visible_layers || cache.count != count || cache.epoch != epoch || cache.light_version != light_version ||
			cache.lod_threshold != threshold || cache.far_leaf_cutout != p_far_leaf_cutout) {
		cache.invalidate();
		cache.atlas = atlas;
		cache.light = first.light;
		cache.scenario = first.scenario;
		cache.environment = p_render_data->environment;
		cache.buffers = rb->get_instance_id();
		cache.camera = scene.camera;
		cache.camera_transform = scene.cam_transform;
		cache.camera_projection = scene.cam_projection;
		cache.layers = scene.camera_visible_layers;
		cache.count = count;
		cache.epoch = epoch;
		cache.light_version = light_version;
		cache.lod_threshold = threshold;
		cache.far_leaf_cutout = p_far_leaf_cutout;
	}

	_update_dirty_geometry_instances();
	const uint64_t frame = RSG::rasterizer->get_frame_number();
	auto *meshes = RendererRD::MeshStorage::get_singleton();
	uint32_t hits = 0;
	for (uint32_t i = 0; i < count; ++i) {
		auto &entry = cache.cascades[i];
		const auto &instances = p_render_data->render_shadows[passes[i]].instances;
		const Projection projection = lights->light_instance_get_shadow_camera(first.light, i);
		const Transform3D transform = lights->light_instance_get_shadow_transform(first.light, i);
		bool same = entry.valid && entry.rect == rects[i] && entry.projection == projection && entry.transform == transform && entry.casters.size() == instances.size();
		entry.rect = rects[i];
		entry.projection = projection;
		entry.transform = transform;
		entry.casters.resize(instances.size());
		entry.valid = true;
		// Compare the actual culled sequence instead of trusting a hash. Revisions
		// cover surface rebuilds, transformed bounds and transforms. Together with
		// camera, threshold and mesh epoch this includes every shadow LOD input.
		for (uint32_t j = 0; j < instances.size(); ++j) {
			const auto *inst = static_cast<const GeometryInstanceAngeUnified *>(instances[j]);
			RID mesh = inst->data->base;
			if (inst->prev_transform_dirty || frame == inst->prev_transform_change_frame || inst->data->skeleton.is_valid() ||
					inst->mesh_instance.is_valid() || (inst->base_flags & INSTANCE_DATA_FLAG_PARTICLES)) {
				entry.valid = false;
				break;
			}
			if (inst->data->base_type == RSE::INSTANCE_MULTIMESH && !meshes->multimesh_has_dynamic_shadow_data(mesh)) {
				mesh = meshes->_multimesh_get_mesh(mesh);
			} else if (inst->data->base_type != RSE::INSTANCE_MESH) {
				entry.valid = false;
				break;
			}
			if (mesh.is_null() || meshes->mesh_get_blend_shape_count(mesh) != 0) {
				entry.valid = false;
				break;
			}
			for (const auto *surf = inst->surface_caches; surf; surf = surf->next) {
				if (!(surf->flags & GeometryInstanceSurfaceDataCache::FLAG_PASS_SHADOW)) {
					continue;
				}
				const auto *shader = surf->shader;
				// A non-shared shader can read a viewport, streamed texture or
				// externally updated RD image without a TextureStorage mutation.
				if (!shader || !surf->shader_shadow || shader->is_animated() || shader->uses_time || shader->uses_vertex_time ||
						shader->uses_camera_dependent_vertex() || shader->stencil_enabled ||
						shader->uses_screen_texture || shader->uses_depth_texture || shader->uses_normal_texture ||
						(surf->material_uniform_set_shadow.is_valid() && !RD::get_singleton()->uniform_set_is_valid(surf->material_uniform_set_shadow)) ||
						(!surf->shader_shadow->texture_uniforms.is_empty() && (!surf->material || !surf->material->has_only_immutable_textures())) ||
						!surf->surface || !surf->surface_shadow || meshes->mesh_surface_is_dynamic(surf->surface) || meshes->mesh_surface_is_dynamic(surf->surface_shadow)) {
					entry.valid = false;
					break;
				}
			}
			if (!entry.valid) {
				break;
			}
			auto &caster = entry.casters[j];
			if (!same || caster.instance != inst || caster.revision != inst->shadow_revision || caster.lod_bias != inst->lod_bias) {
				same = false;
				caster = { inst, inst->shadow_revision, inst->lod_bias };
			}
		}
		if (same && entry.valid) {
			hits |= 1u << i;
		}
	}
	return hits;
}

void RenderAngeUnified::_update_shadow_minmax(bool p_needed, bool p_draw_directional) {
	auto *lights = RendererRD::LightStorage::get_singleton();
	RD *rd = RD::get_singleton();
	const RID atlas = lights->directional_shadow_get_texture();
	const int size = lights->directional_shadow_get_size();
	auto &mm = shadow_minmax;
	if (mm.atlas != atlas || mm.size != size) {
		if (mm.texture.is_valid()) {
			// Freeing the parent also releases its four views and their uniform set.
			rd->free_rid(mm.texture);
			mm.texture = RID();
		}
		mm.atlas = atlas;
		mm.size = size;
		mm.valid = false;
	}
	// An exported atlas can have writers outside the directional shadow passes.
	const bool exposed = lights->directional_shadow_is_exposed();
	if (p_draw_directional || exposed) {
		mm.valid = false;
	}
	if (!p_needed || mm.valid || exposed || atlas.is_null() || size < 64 || size % 32 != 0) {
		return;
	}

	if (mm.texture.is_null()) {
		RD::TextureFormat format;
		format.format = RD::DATA_FORMAT_R32G32_SFLOAT;
		format.width = format.height = size / 4;
		format.mipmaps = 4;
		format.usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_STORAGE_BIT;
		format.is_discardable = false;
		if (!rd->texture_is_format_supported_for_usage(format.format, format.usage_bits)) {
			return;
		}
		if (mm.version.is_null()) {
			mm.shader.initialize(Vector<String>{ "" });
			mm.version = mm.shader.version_create();
			mm.pipeline = rd->compute_pipeline_create(mm.shader.version_get_shader(mm.version, 0));
		}
		ERR_FAIL_COND(mm.pipeline.is_null());
		mm.texture = rd->texture_create(format, RD::TextureView());
		ERR_FAIL_COND(mm.texture.is_null());
		const RID sampler = RendererRD::MaterialStorage::get_singleton()->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
		Vector<RD::Uniform> uniforms;
		uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0, Vector<RID>({ sampler, atlas })));
		for (uint32_t mip = 0; mip < format.mipmaps; mip++) {
			const RID view = rd->texture_create_shared_from_slice(RD::TextureView(), mm.texture, 0, mip);
			if (mip == 1) {
				mm.tiles_8 = view;
			}
			uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_IMAGE, mip + 1, view));
		}
		mm.uniform_set = rd->uniform_set_create(uniforms, mm.shader.version_get_shader(mm.version, 0), 0);
	}
	ERR_FAIL_COND(!rd->uniform_set_is_valid(mm.uniform_set));
	RD::ComputeListID cl = rd->compute_list_begin();
	rd->compute_list_bind_compute_pipeline(cl, mm.pipeline);
	rd->compute_list_bind_uniform_set(cl, mm.uniform_set, 0);
	rd->compute_list_dispatch(cl, size / 32, size / 32, 1);
	rd->compute_list_end();
	mm.valid = true;
}

void RenderAngeUnified::_update_directional_shadow_tiles(const RenderDataRD *p_render_data, bool p_directional_reused) {
	auto *light_storage = RendererRD::LightStorage::get_singleton();
	const RID atlas = light_storage->directional_shadow_get_texture();
	RD *rd = RD::get_singleton();
	const uint32_t usage = RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT;
	if (atlas.is_null()) {
		return;
	}
	if (shadow_tiles.version.is_null()) {
		if (!rd->texture_is_format_supported_for_usage(RD::DATA_FORMAT_R32G32_SFLOAT, usage)) {
			return;
		}
		shadow_tiles.shader.initialize({ "", "#define DILATE\n" });
		shadow_tiles.version = shadow_tiles.shader.version_create();
		for (int i = 0; i < 2; i++) {
			RID shader = shadow_tiles.shader.version_get_shader(shadow_tiles.version, i);
			if (shader.is_valid()) {
				shadow_tiles.pipelines[i] = rd->compute_pipeline_create(shader);
			}
		}
	}
	if (shadow_tiles.pipelines[0].is_null() || shadow_tiles.pipelines[1].is_null()) {
		return;
	}

	const Size2i atlas_size = rd->texture_size(atlas);
	const Size2i size((atlas_size.x + 7) / 8, (atlas_size.y + 7) / 8);
	const bool use_pyramid = shadow_minmax.valid && shadow_minmax.atlas == atlas;
	if (shadow_tiles.size != size || (!use_pyramid && shadow_tiles.raw.is_null()) || shadow_tiles.dilated.is_null()) {
		shadow_tiles.source_atlas = RID();
		for (RID rid : { shadow_tiles.raw, shadow_tiles.dilated }) {
			if (rid.is_valid()) {
				rd->free_rid(rid);
			}
		}
		RD::TextureFormat format;
		format.format = RD::DATA_FORMAT_R32G32_SFLOAT;
		format.usage_bits = usage;
		format.width = size.x;
		format.height = size.y;
		shadow_tiles.raw = use_pyramid ? RID() : rd->texture_create(format, RD::TextureView());
		shadow_tiles.dilated = rd->texture_create(format, RD::TextureView());
		shadow_tiles.size = size;
	}
	if ((!use_pyramid && shadow_tiles.raw.is_null()) || shadow_tiles.dilated.is_null()) {
		return;
	}

	struct {
		Size2i atlas_last;
		Size2i tile_size;
		Size2i quadrant_tiles;
	} pc = { atlas_size - Size2i(1, 1), size, size };
	static_assert(sizeof(pc) == 24);

	// Only isolate exact tile-aligned halves when the sampler also clamps to them.
	// Match its split epsilon even for nearly coincident cascade distances.
	if (p_render_data->directional_light_count == 1 && !active_ubo_cpu.sdsm_active) {
		const RID light = p_render_data->render_shadows[p_render_data->directional_shadows[0]].light;
		const auto mode = light_storage->light_directional_get_shadow_mode(light_storage->light_instance_get_base_light(light));
		if (mode != RSE::LIGHT_DIRECTIONAL_SHADOW_ORTHOGONAL && light_storage->light_instance_get_directional_rect(light) == Rect2(Vector2(), atlas_size)) {
			const bool four = mode == RSE::LIGHT_DIRECTIONAL_SHADOW_PARALLEL_4_SPLITS;
			const float end = light_storage->light_instance_get_directional_shadow_split(light, four ? 3 : 1) - 1e-3f;
			if (atlas_size.y % 16 == 0 && light_storage->light_instance_get_directional_shadow_split(light, 0) < end &&
					(!four || (atlas_size.x % 16 == 0 && light_storage->light_instance_get_directional_shadow_split(light, 1) < end))) {
				pc.quadrant_tiles = Size2i(four ? size.x / 2 : size.x, size.y / 2);
			}
		}
	}

	// The two kernels depend only on atlas contents and these three push constants.
	// The atlas RID fixes its extent. Even on a hit the per-view UBO needs restoring.
	if (!p_directional_reused || shadow_tiles.source_atlas != atlas || shadow_tiles.quadrant_tiles != pc.quadrant_tiles) {
		shadow_tiles.source_atlas = RID();
		const RID sampler = RendererRD::MaterialStorage::get_singleton()->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
		RID sets[2];
		for (int i = use_pyramid ? 1 : 0; i < 2; i++) {
			sets[i] = UniformSetCacheRD::get_singleton()->get_cache(shadow_tiles.shader.version_get_shader(shadow_tiles.version, i), 0,
					RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0, { sampler, i == 0 ? atlas : (use_pyramid ? shadow_minmax.tiles_8 : shadow_tiles.raw) }),
					RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 1, i == 0 ? shadow_tiles.raw : shadow_tiles.dilated));
			if (sets[i].is_null()) {
				return;
			}
		}

		RD::ComputeListID cl = rd->compute_list_begin();
		if (cl == RD::INVALID_ID) {
			return;
		}
		if (!use_pyramid) {
			rd->compute_list_bind_compute_pipeline(cl, shadow_tiles.pipelines[0]);
			rd->compute_list_set_push_constant(cl, &pc, sizeof(pc));
			rd->compute_list_bind_uniform_set(cl, sets[0], 0);
			rd->compute_list_dispatch(cl, size.x, size.y, 1);
			rd->compute_list_add_barrier(cl);
		}
		rd->compute_list_bind_compute_pipeline(cl, shadow_tiles.pipelines[1]);
		rd->compute_list_set_push_constant(cl, &pc, sizeof(pc));
		rd->compute_list_bind_uniform_set(cl, sets[1], 0);
		rd->compute_list_dispatch_threads(cl, size.x, size.y, 1);
		rd->compute_list_end();
		shadow_tiles.source_atlas = atlas;
		shadow_tiles.quadrant_tiles = pc.quadrant_tiles;
	}
	shadow_tiles.active = true;
	// The per-view zero initialization leaves the fallback indexed at (0, 0).
	active_ubo_cpu.shadow_dimensions[0] = atlas_size.x;
	active_ubo_cpu.shadow_dimensions[1] = atlas_size.y;
	active_ubo_cpu.shadow_dimensions[2] = size.x - 1;
	active_ubo_cpu.shadow_dimensions[3] = size.y - 1;
}

void RenderAngeUnified::_render_scene_shadows(RenderDataRD *p_render_data, RID p_primary_sun, const Vector3 &p_sun_direction, bool p_tile_pcss) {
	auto *light_storage = RendererRD::LightStorage::get_singleton();
	const Transform3D &cam_xform = p_render_data->scene_data->cam_transform;
	// 3. Partition & Render Frustum-Fitted D32_SFLOAT Directional PSSM Cascades + Local Shadows + 128x128 RSM:
	p_render_data->cube_shadows.clear();
	p_render_data->shadows.clear();
	p_render_data->directional_shadows.clear();

	LocalVector<RenderGeometryInstance *> dir_casters_static;
	const uint64_t cloud_generation = HemioctCloudCache::generation(p_render_data->environment);
	const RID cloud_environment = cloud_generation ? p_render_data->environment : RID();
	const bool cloud_changed = cloud_generation != rsm_cloud_generation || cloud_environment != rsm_cloud_environment;
	const bool refresh_rsm = p_primary_sun.is_valid() && (cloud_changed || hybrid_gi.should_refresh_rsm(cam_xform.origin, p_sun_direction, RSG::rasterizer->get_frame_number()));
	const uint64_t visit_tag = refresh_rsm ? ++caster_visit_counter : 0;
	bool sun_casts_rsm = false;

	for (int i = 0; i < p_render_data->render_shadow_count; i++) {
		RID li = p_render_data->render_shadows[i].light;
		RID base = light_storage->light_instance_get_base_light(li);
		RSE::LightType ltype = light_storage->light_get_type(base);

		if (ltype == RSE::LIGHT_DIRECTIONAL) {
			p_render_data->directional_shadows.push_back(i);
			if (li == p_primary_sun && (refresh_rsm || !sun_casts_rsm)) {
				const auto &src_arr = p_render_data->render_shadows[i].instances;
				for (uint32_t j = 0; j < src_arr.size(); j++) {
					GeometryInstanceAngeUnified *inst = static_cast<GeometryInstanceAngeUnified *>(src_arr[j]);
					if (!refresh_rsm) {
						// Preserve immediate invalidation when the final static caster disappears.
						if (inst->data->skeleton.is_null()) {
							sun_casts_rsm = true;
							break;
						}
						continue;
					}
					if (inst->pvsc_visit_tag == visit_tag) {
						continue;
					}
					inst->pvsc_visit_tag = visit_tag;
					if (!inst->data->skeleton.is_valid()) {
						sun_casts_rsm = true;
						dir_casters_static.push_back(inst);
					}
				}
			}
		} else if (ltype == RSE::LIGHT_OMNI && light_storage->light_omni_get_shadow_mode(base) == RSE::LIGHT_OMNI_SHADOW_CUBE) {
			p_render_data->cube_shadows.push_back(i);
		} else {
			p_render_data->shadows.push_back(i);
		}
	}

	const float lod_distance_multiplier = p_render_data->scene_data->cam_projection.get_lod_multiplier();
	RD *rd = RD::get_singleton();

	auto compute_local_atlas_rects = [&](RID p_light, Rect2i &r_rect0, Rect2i &r_rect1, bool &r_is_omni) -> bool {
		if (!p_render_data->shadow_atlas.is_valid() || !light_storage->owns_shadow_atlas(p_render_data->shadow_atlas) || !light_storage->shadow_atlas_owns_light_instance(p_render_data->shadow_atlas, p_light)) {
			return false;
		}
		light_storage->shadow_atlas_update(p_render_data->shadow_atlas);
		const uint32_t key = light_storage->shadow_atlas_get_light_instance_key(p_render_data->shadow_atlas, p_light);
		const uint32_t quadrant = (key >> RendererRD::LightStorage::QUADRANT_SHIFT) & 0x3;
		const uint32_t shadow = key & RendererRD::LightStorage::SHADOW_INDEX_MASK;
		const uint32_t subdivision = light_storage->shadow_atlas_get_quadrant_subdivision(p_render_data->shadow_atlas, quadrant);
		if (subdivision == 0 || int(shadow) >= light_storage->shadow_atlas_get_quadrant_shadow_size(p_render_data->shadow_atlas, quadrant)) {
			return false;
		}
		const uint32_t atlas_size = light_storage->shadow_atlas_get_size(p_render_data->shadow_atlas);
		const uint32_t quadrant_size = atlas_size >> 1;
		const uint32_t shadow_size = quadrant_size / subdivision;
		r_rect0 = Rect2i(
				(quadrant & 1) * quadrant_size + (shadow % subdivision) * shadow_size,
				(quadrant >> 1) * quadrant_size + (shadow / subdivision) * shadow_size,
				shadow_size,
				shadow_size);
		RID base = light_storage->light_instance_get_base_light(p_light);
		r_is_omni = (light_storage->light_get_type(base) == RSE::LIGHT_OMNI);
		if (r_is_omni) {
			const bool wrap = (shadow + 1) % subdivision == 0;
			const Vector2i dp_offset = wrap ? Vector2i(1 - int(subdivision), 1) : Vector2i(1, 0);
			r_rect1 = Rect2i(r_rect0.position + dp_offset * r_rect0.size, r_rect0.size);
		} else {
			r_rect1 = Rect2i();
		}
		return true;
	};

	auto copy_atlas_rect = [&](RID p_src, RID p_dst, const Rect2i &p_rect) {
		if (p_src.is_valid() && p_dst.is_valid() && p_rect.size.x > 0 && p_rect.size.y > 0) {
			rd->texture_copy(
					p_src, p_dst,
					Vector3(p_rect.position.x, p_rect.position.y, 0),
					Vector3(p_rect.position.x, p_rect.position.y, 0),
					Vector3(p_rect.size.x, p_rect.size.y, 1),
					0, 0, 0, 0);
		}
	};

	if (!p_render_data->cube_shadows.is_empty()) {
		RENDER_TIMESTAMP("Unified LocalShadows");
		PagedArray<RenderGeometryInstance *> slice_instances;
		slice_instances.set_page_pool(&scratch_page_pool);

		uint32_t ci = 0;
		while (ci < p_render_data->cube_shadows.size()) {
			const int idx0 = p_render_data->cube_shadows[ci];
			const RendererSceneRender::RenderShadowData &sd0 = p_render_data->render_shadows[idx0];
			const RID light_rid = sd0.light;
			uint32_t group_end = ci + 1;
			while (group_end < p_render_data->cube_shadows.size() && p_render_data->render_shadows[p_render_data->cube_shadows[group_end]].light == light_rid) {
				group_end++;
			}

			Rect2i rect0, rect1;
			bool is_omni = false;
			const bool can_cache = (group_end - ci == 6u) && sd0.static_version != 0 && sd0.has_dynamic_casters && compute_local_atlas_rects(light_rid, rect0, rect1, is_omni) && is_omni;
			if (!can_cache) {
				for (uint32_t k = ci; k < group_end; k++) {
					const int idx = p_render_data->cube_shadows[k];
					_render_shadow_pass(p_render_data->render_shadows[idx].light, p_render_data->shadow_atlas, p_render_data->render_shadows[idx].pass, p_render_data->render_shadows[idx].instances, lod_distance_multiplier, p_render_data->scene_data->screen_mesh_lod_threshold, true, true, true, p_render_data->render_info, cam_xform, p_render_data);
				}
				ci = group_end;
				continue;
			}

			const RID base = light_storage->light_instance_get_base_light(light_rid);
			const float zfar = light_storage->light_get_param(base, RSE::LIGHT_PARAM_RANGE);
			const int cube_sz = rect0.size.width / 2;
			const RID render_texture = light_storage->get_cubemap(cube_sz);
			const RID atlas_fb = light_storage->shadow_atlas_get_fb(p_render_data->shadow_atlas);
			const RID atlas_depth = light_storage->shadow_atlas_get_texture(p_render_data->shadow_atlas);
			const RID static_depth = light_storage->shadow_atlas_ensure_static_depth(p_render_data->shadow_atlas);
			const Projection proj0 = light_storage->light_instance_get_shadow_camera(light_rid, 0);
			const float znear = proj0.get_z_near();

			// Determine which cubemap faces actually contain dynamic casters BEFORE deciding
			// whether we need to copy static_depth -> atlas_depth.
			uint32_t active_face_mask = 0u;
			for (uint32_t k = ci; k < group_end; k++) {
				const RendererSceneRender::RenderShadowData &sd = p_render_data->render_shadows[p_render_data->cube_shadows[k]];
				if (sd.static_instance_count < sd.instances.size()) {
					active_face_mask |= (1u << uint32_t(sd.pass));
				}
			}

			const bool cache_hit = light_storage->shadow_atlas_static_cache_matches(p_render_data->shadow_atlas, light_rid, sd0.static_version, lod_distance_multiplier);
			if (cache_hit) {
				// Only copy static_depth -> atlas_depth when there are no dynamic casters to merge;
				// when active_face_mask != 0, copy_cubemap_to_dp_pair(MERGE_DEPTH) reads static_depth directly
				// and writes max(static_d, dynamic_d) into atlas_depth with zero vkCmdCopyImage.
				if (active_face_mask == 0u) {
					copy_atlas_rect(static_depth, atlas_depth, rect0);
					copy_atlas_rect(static_depth, atlas_depth, rect1);
				}
			} else {
				// Build static-only shadow map once and cache into static_depth.
				_render_shadow_begin();
				for (uint32_t k = ci; k < group_end; k++) {
					const RendererSceneRender::RenderShadowData &sd = p_render_data->render_shadows[p_render_data->cube_shadows[k]];
					const uint32_t scnt = MIN(sd.static_instance_count, uint32_t(sd.instances.size()));
					slice_instances.clear();
					for (uint32_t j = 0; j < scnt; j++) {
						slice_instances.push_back(sd.instances[j]);
					}
					const RID face_fb = light_storage->get_cubemap_fb(cube_sz, sd.pass);
					const Projection lproj = light_storage->light_instance_get_shadow_camera(light_rid, sd.pass);
					const Transform3D lxform = light_storage->light_instance_get_shadow_transform(light_rid, sd.pass);
					_render_shadow_append(face_fb, slice_instances, lproj, lxform, zfar, 0, 0, false, false, false, lod_distance_multiplier, p_render_data->scene_data->screen_mesh_lod_threshold, Rect2i(), false, true, true, true, p_render_data->render_info, cam_xform, false, 0);
				}
				_render_shadow_process();
				_render_shadow_end(Ref<RenderSceneBuffersRD>(), true, 0, false, false);
				copy_effects->copy_cubemap_to_dp_pair(render_texture, atlas_fb, rect0, rect1, znear, zfar, false, 0x3Fu);
				copy_atlas_rect(atlas_depth, static_depth, rect0);
				copy_atlas_rect(atlas_depth, static_depth, rect1);
				light_storage->shadow_atlas_static_cache_store(p_render_data->shadow_atlas, light_rid, sd0.static_version, lod_distance_multiplier);
			}

			// Overlay ONLY dynamic casters on the cubemap face(s) that actually contain dynamic casters.
			if (active_face_mask != 0u) {
				_render_shadow_begin();
				for (uint32_t k = ci; k < group_end; k++) {
					const RendererSceneRender::RenderShadowData &sd = p_render_data->render_shadows[p_render_data->cube_shadows[k]];
					if (sd.static_instance_count >= sd.instances.size()) {
						continue;
					}
					slice_instances.clear();
					for (uint32_t j = sd.static_instance_count; j < sd.instances.size(); j++) {
						slice_instances.push_back(sd.instances[j]);
					}
					const RID face_fb = light_storage->get_cubemap_fb(cube_sz, sd.pass);
					const Projection lproj = light_storage->light_instance_get_shadow_camera(light_rid, sd.pass);
					const Transform3D lxform = light_storage->light_instance_get_shadow_transform(light_rid, sd.pass);
					_render_shadow_append(face_fb, slice_instances, lproj, lxform, zfar, 0, 0, false, false, false, lod_distance_multiplier, p_render_data->scene_data->screen_mesh_lod_threshold, Rect2i(), false, true, true, true, p_render_data->render_info, cam_xform, false, 0);
				}
				_render_shadow_process();
				_render_shadow_end(Ref<RenderSceneBuffersRD>(), true, 0, false, false, true, p_render_data);
				copy_effects->copy_cubemap_to_dp_pair(render_texture, atlas_fb, rect0, rect1, znear, zfar, true, active_face_mask, static_depth);
			}
			light_storage->light_instance_set_shadow_transform(light_rid, Projection(), light_storage->light_instance_get_base_transform(light_rid), zfar, 0, 0, 0);
			ci = group_end;
		}
		slice_instances.reset();
	}

	if (!p_render_data->directional_shadows.is_empty()) {
		light_storage->update_directional_shadow_atlas();
	} else {
		directional_shadow_cache.valid = false;
	}

	const bool far_leaf_cutout = RendererEnvironmentStorage::get_singleton()->environment_get_unified_lighting(p_render_data->environment).far_leaf_cutout;
	const uint32_t hits = _prepare_directional_shadow_cache(p_render_data, far_leaf_cutout);
	const bool all_cached = hits != 0 && hits == (1u << directional_cache.count) - 1u;
	bool directional_reused = false;
	const bool draw_directional = !p_render_data->directional_shadows.is_empty() && !all_cached;
	if (!sun_casts_rsm && p_render_data->reflection_probe.is_null()) {
		hybrid_gi.invalidate_rsm();
	}
	const bool want_rsm = sun_casts_rsm && refresh_rsm;
	if (want_rsm) {
		rsm_cloud_generation = cloud_generation;
		rsm_cloud_environment = cloud_environment;
	}

	if (!p_render_data->directional_shadows.is_empty() || !p_render_data->shadows.is_empty() || want_rsm) {
		// Pre-build static shadow caches for any non-cube local light (spot/DP/area) with dynamic casters
		// whose static cache missed this frame, then copy cached static depth for hits before dynamic overlay.
		struct CachedLocalShadowInfo {
			int sidx = -1;
			Rect2i rect0;
			Rect2i rect1;
			bool is_omni = false;
			bool cache_hit = false;
		};
		LocalVector<CachedLocalShadowInfo> local_cache_info;
		bool any_static_miss = false;
		if (!p_render_data->shadows.is_empty()) {
			local_cache_info.resize(p_render_data->shadows.size());
			for (uint32_t i = 0; i < p_render_data->shadows.size(); i++) {
				const int sidx = p_render_data->shadows[i];
				const RendererSceneRender::RenderShadowData &sd = p_render_data->render_shadows[sidx];
				CachedLocalShadowInfo &info = local_cache_info[i];
				if (sd.static_version != 0 && sd.has_dynamic_casters && compute_local_atlas_rects(sd.light, info.rect0, info.rect1, info.is_omni)) {
					info.sidx = sidx;
					info.cache_hit = light_storage->shadow_atlas_static_cache_matches(p_render_data->shadow_atlas, sd.light, sd.static_version, lod_distance_multiplier);
					if (!info.cache_hit) {
						any_static_miss = true;
					}
				}
			}
			if (any_static_miss) {
				PagedArray<RenderGeometryInstance *> slice_instances;
				slice_instances.set_page_pool(&scratch_page_pool);
				_render_shadow_begin();
				for (uint32_t i = 0; i < local_cache_info.size(); i++) {
					const CachedLocalShadowInfo &info = local_cache_info[i];
					if (info.sidx < 0 || info.cache_hit) {
						continue;
					}
					const RendererSceneRender::RenderShadowData &sd = p_render_data->render_shadows[info.sidx];
					const uint32_t scnt = MIN(sd.static_instance_count, uint32_t(sd.instances.size()));
					slice_instances.clear();
					for (uint32_t j = 0; j < scnt; j++) {
						slice_instances.push_back(sd.instances[j]);
					}
					_render_shadow_pass(sd.light, p_render_data->shadow_atlas, sd.pass, slice_instances, lod_distance_multiplier, p_render_data->scene_data->screen_mesh_lod_threshold, false, false, true, p_render_data->render_info, cam_xform);
				}
				_render_shadow_process();
				_render_shadow_end(Ref<RenderSceneBuffersRD>(), true, 0, false, p_render_data->cube_shadows.is_empty());
				slice_instances.reset();

				const RID atlas_depth = light_storage->shadow_atlas_get_texture(p_render_data->shadow_atlas);
				const RID static_depth = light_storage->shadow_atlas_ensure_static_depth(p_render_data->shadow_atlas);
				for (uint32_t i = 0; i < local_cache_info.size(); i++) {
					const CachedLocalShadowInfo &info = local_cache_info[i];
					if (info.sidx < 0 || info.cache_hit) {
						continue;
					}
					const RendererSceneRender::RenderShadowData &sd = p_render_data->render_shadows[info.sidx];
					if (info.is_omni) {
						copy_atlas_rect(atlas_depth, static_depth, sd.pass == 0 ? info.rect0 : info.rect1);
						if (sd.pass == 1) {
							light_storage->shadow_atlas_static_cache_store(p_render_data->shadow_atlas, sd.light, sd.static_version, lod_distance_multiplier);
						}
					} else {
						copy_atlas_rect(atlas_depth, static_depth, info.rect0);
						light_storage->shadow_atlas_static_cache_store(p_render_data->shadow_atlas, sd.light, sd.static_version, lod_distance_multiplier);
					}
				}
			}
			// Restore static depth for cache hits (misses already have static depth in atlas_depth).
			const RID atlas_depth = light_storage->shadow_atlas_get_texture(p_render_data->shadow_atlas);
			for (uint32_t i = 0; i < local_cache_info.size(); i++) {
				const CachedLocalShadowInfo &info = local_cache_info[i];
				if (info.sidx < 0 || !info.cache_hit) {
					continue;
				}
				const RID static_depth = light_storage->shadow_atlas_ensure_static_depth(p_render_data->shadow_atlas);
				const RendererSceneRender::RenderShadowData &sd = p_render_data->render_shadows[info.sidx];
				copy_atlas_rect(static_depth, atlas_depth, (info.is_omni && sd.pass == 1) ? info.rect1 : info.rect0);
			}
		}

		// Directional Per-Cascade Static Shadow Cache:
		// Partition directional shadow casters into static vs dynamic (skinned, animated shader,
		// GPU-driven instances, particles, camera-dependent vertex) and cache static depth per cascade in
		// directional_shadow.static_depth keyed on exact (light, cascade, rect, proj, xform, zfar,
		// LOD params, order-independent static caster + transform + material-version hash).
		// On cache hits, restore static depth via GPU DMA copy and overlay ONLY dynamic casters +
		// live animated ANGE Flora via Reverse-Z depth test (no clear), skipping 100% of static
		// terrain/architecture rasterization with zero visual loss.
		struct CachedDirCascadeInfo {
			int didx = -1;
			Rect2i rect;
			Rect2i cur_overlay_rect;
			Rect2i restore_rect;
			Projection proj;
			Transform3D xform;
			float zfar = 0.0f;
			Vector3 lod_origin;
			uint64_t static_hash = 0;
			uint32_t static_count = 0;
			bool cache_hit = false;
			bool needs_overlay = false;
			bool needs_copy = false;
			AngeDirectionalShadowScroll scroll;
			LocalVector<RenderGeometryInstance *> static_casters;
			LocalVector<RenderGeometryInstance *> dynamic_casters;
			LocalVector<RenderGeometryInstance *> scroll_extra_casters;
		};
		LocalVector<CachedDirCascadeInfo> dir_cache_info;
		bool can_use_dir_cache = draw_directional && hits == 0 &&
				p_render_data->reflection_probe.is_null() &&
				p_render_data->directional_shadows.size() <= uint32_t(RendererRD::LightStorage::MAX_DIRECTIONAL_STATIC_CASCADES);
		const bool has_flora_shadow_cb = p_render_data->render_buffers.is_valid() &&
				p_render_data->render_buffers->is_flora_tile_vis_active() &&
				p_render_data->render_buffers->get_flora_shadow_callback().is_valid();
		bool dir_timestamp_stamped = false;
		uint32_t last_overlay = UINT32_MAX;
		uint32_t next_atlas_mask = 0;

		if (can_use_dir_cache) {
			_update_dirty_geometry_instances();
			const uint32_t dcount = p_render_data->directional_shadows.size();
			const uint64_t frame = RSG::rasterizer->get_frame_number();
			const bool cam_ortho = p_render_data->scene_data->cam_orthogonal;
			const float lod_thresh = p_render_data->scene_data->screen_mesh_lod_threshold;
			const float effective_lod_thresh = (get_debug_draw_mode() == RSE::VIEWPORT_DEBUG_DRAW_DISABLE_LOD) ? 0.0f : lod_thresh;
			const uint64_t mesh_epoch = RendererUtilities::get_mesh_mutation_epoch();
			const uint64_t static_shadow_epoch = RendererUtilities::get_static_shadow_mutation_epoch();
			auto splitmix64 = [](uint64_t x) -> uint64_t {
				x += 0x9E3779B97F4A7C15ULL;
				x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
				x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
				return x ^ (x >> 31);
			};
			const uint64_t combined_epochs = splitmix64(mesh_epoch ^ splitmix64(static_shadow_epoch));
			dir_cache_info.resize(dcount);
			uint32_t hit_count = 0;
			uint32_t scroll_count = 0;
			uint32_t total_static_casters = 0;
			const uint32_t atlas_mask = light_storage->directional_shadow_atlas_matches_static_mask();
			const RID cur_dir_atlas = light_storage->directional_shadow_get_texture();
			const int cur_atlas_sz = light_storage->directional_shadow_get_size();
			if (dir_overlay_dirty_atlas != cur_dir_atlas) {
				dir_overlay_dirty_atlas = cur_dir_atlas;
				for (uint32_t ci = 0; ci < RendererRD::LightStorage::MAX_DIRECTIONAL_STATIC_CASCADES; ci++) {
					dir_overlay_dirty_rect[ci] = Rect2i(0, 0, cur_atlas_sz, cur_atlas_sz);
				}
			}
			uint32_t copy_count = 0;
			uint32_t full_copy_count = 0;
			uint32_t partial_copy_count = 0;
			auto *mesh_storage = RendererRD::MeshStorage::get_singleton();

			PackedVector3Array flora_shadow_bounds;
			bool has_flora_shadow_bounds = false;
			if (has_flora_shadow_cb) {
				static const StringName flora_bounds_key("_ange_flora_shadow_bounds");
				if (p_render_data->render_buffers->has_meta(flora_bounds_key)) {
					const Variant meta = p_render_data->render_buffers->get_meta(flora_bounds_key);
					if (meta.get_type() == Variant::PACKED_VECTOR3_ARRAY) {
						flora_shadow_bounds = meta;
						has_flora_shadow_bounds = (flora_shadow_bounds.size() % 2 == 0);
					}
				}
			}

			auto project_aabb_to_rect = [](const Projection &p_light_vp, const Rect2i &p_rect, const AABB &p_aabb, int p_pad_px) -> Rect2i {
				if (!p_aabb.is_finite()) {
					return p_rect;
				}
				const float r0x = p_light_vp.columns[0][0], r0y = p_light_vp.columns[1][0], r0z = p_light_vp.columns[2][0], r0w = p_light_vp.columns[3][0];
				const float r1x = p_light_vp.columns[0][1], r1y = p_light_vp.columns[1][1], r1z = p_light_vp.columns[2][1], r1w = p_light_vp.columns[3][1];
				const Vector3 ext = p_aabb.size * 0.5f;
				const Vector3 cen = p_aabb.position + ext;
				const float cx = r0x * cen.x + r0y * cen.y + r0z * cen.z + r0w;
				const float rx = Math::abs(r0x) * ext.x + Math::abs(r0y) * ext.y + Math::abs(r0z) * ext.z;
				const float cy = r1x * cen.x + r1y * cen.y + r1z * cen.z + r1w;
				const float ry = Math::abs(r1x) * ext.x + Math::abs(r1y) * ext.y + Math::abs(r1z) * ext.z;
				const float ndc_min_x = cx - rx;
				const float ndc_max_x = cx + rx;
				const float ndc_min_y = cy - ry;
				const float ndc_max_y = cy + ry;
				if (ndc_max_x < -1.0f || ndc_min_x > 1.0f || ndc_max_y < -1.0f || ndc_min_y > 1.0f) {
					return Rect2i();
				}
				const float w = float(p_rect.size.x);
				const float h = float(p_rect.size.y);
				const int x0 = MAX(p_rect.position.x, p_rect.position.x + int(Math::floor((ndc_min_x * 0.5f + 0.5f) * w)) - p_pad_px);
				const int x1 = MIN(p_rect.position.x + p_rect.size.x, p_rect.position.x + int(Math::ceil((ndc_max_x * 0.5f + 0.5f) * w)) + p_pad_px);
				const int y0 = MAX(p_rect.position.y, p_rect.position.y + int(Math::floor((ndc_min_y * 0.5f + 0.5f) * h)) - p_pad_px);
				const int y1 = MIN(p_rect.position.y + p_rect.size.y, p_rect.position.y + int(Math::ceil((ndc_max_y * 0.5f + 0.5f) * h)) + p_pad_px);
				if (x1 <= x0 || y1 <= y0) {
					return Rect2i();
				}
				return Rect2i(x0, y0, x1 - x0, y1 - y0);
			};

			auto is_static_dir_caster = [&](GeometryInstanceAngeUnified *p_inst, const Vector3 &p_lod_origin, uint64_t &r_hash) -> bool {
				if (!p_inst || !p_inst->data) {
					return false;
				}
				// Keep recently moved casters dynamic for 60 frames (~1s) so fixed-tick moving
				// objects (e.g. 30Hz physics at 60Hz render) never flicker into static_casters and
				// poison static_shadow_mutation_epoch on the next physics tick.
				static constexpr uint64_t STATIC_SETTLE_FRAMES = 60;
				if (p_inst->mesh_instance.is_valid() || p_inst->data->skeleton.is_valid() ||
						p_inst->data->base_type == RSE::INSTANCE_PARTICLES ||
						p_inst->prev_transform_dirty ||
						(p_inst->prev_transform_change_frame != 0 && frame >= p_inst->prev_transform_change_frame && (frame - p_inst->prev_transform_change_frame) < STATIC_SETTLE_FRAMES) ||
						p_inst->fade_near || p_inst->fade_far || p_inst->parent_fade_alpha < 1.0f) {
					return false;
				}
				uint32_t lod_bits[2];
				memcpy(&lod_bits[0], &p_inst->lod_bias, 4);
				memcpy(&lod_bits[1], &p_inst->lod_model_scale, 4);
				const uint64_t layer_ds = uint64_t(p_inst->layer_mask) | (uint64_t(p_inst->data->cast_double_sided_shadows ? 1u : 0u) << 32);
				const uint64_t lod_packed = uint64_t(lod_bits[0]) | (uint64_t(lod_bits[1]) << 32);
				const bool can_memoize = (p_inst->data->base_type != RSE::INSTANCE_MULTIMESH);
				const uint64_t meta_sig = layer_ds ^ (lod_packed * 0x9E3779B97F4A7C15ULL) ^ (p_inst->data->base.get_id() * 0xBF58476D1CE4E5B9ULL);
				if (can_memoize &&
						(p_inst->dir_shadow_hash_flags & 1u) != 0u &&
						p_inst->dir_shadow_hash_rev == p_inst->shadow_revision &&
						p_inst->dir_shadow_hash_epochs == combined_epochs &&
						p_inst->dir_shadow_hash_meta == meta_sig) {
					if ((p_inst->dir_shadow_hash_flags & 2u) == 0u) {
						return false;
					}
					if ((p_inst->dir_shadow_hash_flags & 8u) == 0u) {
						const bool has_lod = (p_inst->dir_shadow_hash_flags & 4u) != 0u;
						if (!has_lod ||
								(effective_lod_thresh <= 0.0f && p_inst->dir_shadow_hash_lod_thresh <= 0.0f) ||
								(p_inst->dir_shadow_hash_lod_origin == p_lod_origin &&
										p_inst->dir_shadow_hash_lod_mult == lod_distance_multiplier &&
										p_inst->dir_shadow_hash_lod_thresh == effective_lod_thresh)) {
							r_hash = p_inst->dir_shadow_hash_cache;
							return true;
						}
					}
				}
				uint64_t h = splitmix64(uint64_t(uintptr_t(p_inst)));
				h = splitmix64(h ^ p_inst->data->base.get_id());
				if (p_inst->data->base_type == RSE::INSTANCE_MULTIMESH) {
					const RID multimesh = p_inst->data->base;
					if (!mesh_storage->multimesh_is_shadow_cacheable(multimesh)) {
						return false;
					}
					h = splitmix64(h ^ mesh_storage->multimesh_get_data_version(multimesh));
					h = splitmix64(h ^ mesh_storage->multimesh_get_mesh(multimesh).get_id());
					const uint32_t instances = mesh_storage->multimesh_get_instance_count(multimesh);
					const uint32_t visible = uint32_t(mesh_storage->multimesh_get_visible_instances(multimesh));
					h = splitmix64(h ^ (uint64_t(visible) << 32) ^ instances);
				}
				h = splitmix64(h ^ layer_ds);
				h = splitmix64(h ^ lod_packed);
				static_assert(sizeof(p_inst->transform.basis) == 9 * sizeof(real_t) && sizeof(p_inst->transform.origin) == 3 * sizeof(real_t));
				uint64_t xf_words[6 * (sizeof(real_t) / 4)];
				real_t raw_xf[12];
				memcpy(raw_xf, &p_inst->transform.basis, sizeof(p_inst->transform.basis));
				memcpy(raw_xf + 9, &p_inst->transform.origin, sizeof(p_inst->transform.origin));
				memcpy(xf_words, raw_xf, sizeof(xf_words));
				for (size_t wi = 0; wi < sizeof(xf_words) / sizeof(xf_words[0]); wi++) {
					h = splitmix64(h ^ xf_words[wi]);
				}
				static_assert(sizeof(p_inst->transformed_aabb.position) == 3 * sizeof(real_t) && sizeof(p_inst->transformed_aabb.size) == 3 * sizeof(real_t));
				uint64_t aabb_words[3 * (sizeof(real_t) / 4)];
				real_t raw_aabb[6];
				memcpy(raw_aabb, &p_inst->transformed_aabb.position, sizeof(p_inst->transformed_aabb.position));
				memcpy(raw_aabb + 3, &p_inst->transformed_aabb.size, sizeof(p_inst->transformed_aabb.size));
				memcpy(aabb_words, raw_aabb, sizeof(aabb_words));
				for (size_t wi = 0; wi < sizeof(aabb_words) / sizeof(aabb_words[0]); wi++) {
					h = splitmix64(h ^ aabb_words[wi]);
				}
				float lod_distance = cam_ortho ? 1.0f : -1.0f;
				uint8_t cache_flags = 1u | 2u;
				for (GeometryInstanceSurfaceDataCache *surf = p_inst->surface_caches; surf; surf = surf->next) {
					if (!(surf->flags & GeometryInstanceSurfaceDataCache::FLAG_PASS_SHADOW)) {
						continue;
					}
					SceneShaderAngeUnified::ShaderData *sd = surf->shader_shadow ? surf->shader_shadow : surf->shader;
					if (sd && (sd->uses_shadow_time() || sd->uses_camera_dependent_vertex())) {
						if (can_memoize) {
							p_inst->dir_shadow_hash_rev = p_inst->shadow_revision;
							p_inst->dir_shadow_hash_epochs = combined_epochs;
							p_inst->dir_shadow_hash_meta = meta_sig;
							p_inst->dir_shadow_hash_flags = 1u;
						}
						return false;
					}
					if (sd && sd->uses_vertex) {
						cache_flags |= 16u;
					}
					if (surf->surface && mesh_storage->mesh_surface_has_lod(surf->surface)) {
						cache_flags |= 4u;
						if (effective_lod_thresh > 0.0f) {
							if (lod_distance < 0.0f) {
								const Vector3 aabb_min = p_inst->transformed_aabb.position;
								const Vector3 aabb_max = p_inst->transformed_aabb.position + p_inst->transformed_aabb.size;
								lod_distance = Vector3(0, 0, 0).max(aabb_min - p_lod_origin).max(p_lod_origin - aabb_max).length();
							}
							uint32_t indices = 0;
							const uint32_t lod_index = mesh_storage->mesh_surface_get_lod(surf->surface, p_inst->lod_model_scale * p_inst->lod_bias, lod_distance * lod_distance_multiplier, effective_lod_thresh, indices);
							h = splitmix64(h ^ uint64_t(lod_index));
						}
					}
					h = splitmix64(h ^ uint64_t(uintptr_t(surf->surface_shadow ? surf->surface_shadow : surf->surface)));
					h = splitmix64(h ^ uint64_t(uintptr_t(sd)));
					h = splitmix64(h ^ surf->material_uniform_set_shadow.get_id());
					if (surf->material && sd && !sd->uses_shared_shadow_material() &&
							(sd->uses_vertex || sd->uses_discard || sd->uses_alpha_clip || sd->uses_depth_prepass_alpha || sd->writes_depth)) {
						cache_flags |= 8u;
						h = splitmix64(h ^ surf->material->param_version);
					}
				}
				if (can_memoize) {
					p_inst->dir_shadow_hash_cache = h;
					p_inst->dir_shadow_hash_rev = p_inst->shadow_revision;
					p_inst->dir_shadow_hash_epochs = combined_epochs;
					p_inst->dir_shadow_hash_meta = meta_sig;
					p_inst->dir_shadow_hash_lod_origin = p_lod_origin;
					p_inst->dir_shadow_hash_lod_mult = lod_distance_multiplier;
					p_inst->dir_shadow_hash_lod_thresh = effective_lod_thresh;
					p_inst->dir_shadow_hash_flags = cache_flags;
				} else {
					// Record uses_vertex_shadow flag for scroll strip culling without memoizing MultiMesh hash.
					p_inst->dir_shadow_hash_flags = (cache_flags & 16u);
				}
				r_hash = h;
				return true;
			};

			for (uint32_t i = 0; i < dcount; i++) {
				const int didx = p_render_data->directional_shadows[i];
				const RendererSceneRender::RenderShadowData &sd = p_render_data->render_shadows[didx];
				CachedDirCascadeInfo &info = dir_cache_info[i];
				info.didx = didx;
				const RID base = light_storage->light_instance_get_base_light(sd.light);
				if (light_storage->light_instance_get_shadow_pass(sd.light) != get_scene_pass()) {
					light_storage->light_instance_set_directional_rect(sd.light, light_storage->get_directional_shadow_rect());
					light_storage->directional_shadow_increase_current_light();
					light_storage->light_instance_set_shadow_pass(sd.light, get_scene_pass());
				}
				Rect2i rect = light_storage->light_instance_get_directional_rect(sd.light);
				if (light_storage->light_directional_get_shadow_mode(base) == RSE::LIGHT_DIRECTIONAL_SHADOW_PARALLEL_4_SPLITS) {
					rect.size.width /= 2;
					rect.size.height /= 2;
					if (sd.pass == 1) {
						rect.position.x += rect.size.width;
					} else if (sd.pass == 2) {
						rect.position.y += rect.size.height;
					} else if (sd.pass == 3) {
						rect.position += rect.size;
					}
				} else if (light_storage->light_directional_get_shadow_mode(base) == RSE::LIGHT_DIRECTIONAL_SHADOW_PARALLEL_2_SPLITS) {
					rect.size.height /= 2;
					if (sd.pass != 0) {
						rect.position.y += rect.size.height;
					}
				}
				const float dir_size = MAX(1.0f, float(light_storage->directional_shadow_get_size()));
				Rect2 rect_norm = rect;
				rect_norm.position /= dir_size;
				rect_norm.size /= dir_size;
				light_storage->light_instance_set_directional_shadow_atlas_rect(sd.light, sd.pass, rect_norm);

				info.rect = rect;
				info.proj = light_storage->light_instance_get_shadow_camera(sd.light, sd.pass);
				info.xform = light_storage->light_instance_get_shadow_transform(sd.light, sd.pass);
				info.zfar = light_storage->light_get_param(base, RSE::LIGHT_PARAM_RANGE);
				const float cascade_span = 2.0f / MAX(Math::abs(float(info.proj.columns[0][0])), 1e-4f);
				const float lod_grid = MAX(cascade_span * 0.5f, 4.0f);
				info.lod_origin = Vector3(
						Math::snapped(float(cam_xform.origin.x), lod_grid),
						Math::snapped(float(cam_xform.origin.y), lod_grid),
						Math::snapped(float(cam_xform.origin.z), lod_grid));

				uint64_t h_xor = splitmix64(mesh_epoch);
				uint64_t h_sum = 0;
				const uint32_t total_insts = uint32_t(sd.instances.size());
				info.static_casters.reserve(total_insts);
				for (uint32_t j = 0; j < total_insts; j++) {
					GeometryInstanceAngeUnified *ginst = static_cast<GeometryInstanceAngeUnified *>(sd.instances[j]);
					uint64_t ih = 0;
					if (is_static_dir_caster(ginst, info.lod_origin, ih)) {
						info.static_casters.push_back(ginst);
						h_xor ^= ih;
						h_sum += ih;
					} else {
						info.dynamic_casters.push_back(ginst);
					}
				}
				info.static_count = info.static_casters.size();
				total_static_casters += info.static_count;
				info.static_hash = splitmix64(h_xor ^ (h_sum * 0x9E3779B97F4A7C15ULL));
				info.cache_hit = light_storage->directional_shadow_static_cache_matches(int(i), sd.light, sd.pass, info.rect, info.proj, info.xform, info.zfar, lod_distance_multiplier, effective_lod_thresh, info.lod_origin, info.static_hash, info.static_count);
				const Projection light_vp = info.proj * Projection(info.xform.affine_inverse());
				if (!info.cache_hit) {
					const auto *prev_c = light_storage->directional_shadow_static_cache_get(int(i));
					if (prev_c && prev_c->light_instance == sd.light && prev_c->cascade_index == sd.pass && prev_c->rect == info.rect &&
							prev_c->zfar == info.zfar && prev_c->shadow_epoch == static_shadow_epoch &&
							prev_c->lod_origin.distance_squared_to(info.lod_origin) <= 1e-4f &&
							Math::abs(prev_c->lod_distance_multiplier - lod_distance_multiplier) <= 1e-4f &&
							Math::abs(prev_c->screen_mesh_lod_threshold - effective_lod_thresh) <= 1e-5f) {
						info.scroll = AngeDirectionalShadowScroll::plan(info.rect, prev_c->projection, prev_c->transform, info.proj, info.xform);
						if (info.scroll.can_scroll) {
							// Collect newly arrived static casters (not previously baked into this cascade's
							// static cache) whose unpadded bounds overlap dst_copy so we merge them via Reverse-Z
							// instead of aborting the hardware scroll.
							const uint8_t cbit = uint8_t(1u << i);
							const Rect2i &dst_r = info.scroll.dst_copy;
							for (uint32_t j = 0; j < info.static_casters.size(); j++) {
								GeometryInstanceAngeUnified *ginst = static_cast<GeometryInstanceAngeUnified *>(info.static_casters[j]);
								if ((ginst->dir_static_cascade_mask & cbit) != 0u) {
									continue;
								}
								const Rect2i proj_r = ((ginst->dir_shadow_hash_flags & 16u) != 0u || !ginst->transformed_aabb.is_finite())
										? info.rect
										: project_aabb_to_rect(light_vp, info.rect, ginst->transformed_aabb, 0);
								if (proj_r.intersects(dst_r)) {
									info.scroll_extra_casters.push_back(ginst);
								}
							}
							if (info.scroll_extra_casters.size() * 5u > info.static_casters.size() * 2u) {
								info.scroll.can_scroll = false;
								info.scroll_extra_casters.clear();
							} else {
								scroll_count++;
							}
						}
					}
				}
				// Compute conservative light-space pixel rect touched by dynamic casters + Flora overlay.
				Rect2i overlay_rect;
				bool overlay_full = false;
				for (uint32_t j = 0; j < info.dynamic_casters.size(); j++) {
					GeometryInstanceAngeUnified *ginst = static_cast<GeometryInstanceAngeUnified *>(info.dynamic_casters[j]);
					bool uses_vtx = false;
					for (GeometryInstanceSurfaceDataCache *surf = ginst->surface_caches; surf; surf = surf->next) {
						if (!(surf->flags & GeometryInstanceSurfaceDataCache::FLAG_PASS_SHADOW)) {
							continue;
						}
						SceneShaderAngeUnified::ShaderData *sd_s = surf->shader_shadow ? surf->shader_shadow : surf->shader;
						if (sd_s && sd_s->uses_vertex) {
							uses_vtx = true;
							break;
						}
					}
					if (uses_vtx || !ginst->transformed_aabb.is_finite()) {
						overlay_rect = info.rect;
						overlay_full = true;
						break;
					}
					const Rect2i dr = project_aabb_to_rect(light_vp, info.rect, ginst->transformed_aabb, 8);
					if (dr.has_area()) {
						overlay_rect = overlay_rect.has_area() ? overlay_rect.merge(dr) : dr;
					}
				}
				if (has_flora_shadow_cb && !overlay_full) {
					if (!has_flora_shadow_bounds) {
						overlay_rect = info.rect;
						overlay_full = true;
					} else {
						const Vector3 *bptr = flora_shadow_bounds.ptr();
						const int bcount = flora_shadow_bounds.size();
						for (int b = 0; b + 1 < bcount; b += 2) {
							const Vector3 &bmin = bptr[b];
							const Vector3 &bmax = bptr[b + 1];
							const Rect2i fr = project_aabb_to_rect(light_vp, info.rect, AABB(bmin, bmax - bmin), 8);
							if (fr.has_area()) {
								overlay_rect = overlay_rect.has_area() ? overlay_rect.merge(fr) : fr;
								if (overlay_rect == info.rect) {
									overlay_full = true;
									break;
								}
							}
						}
					}
				}
				info.cur_overlay_rect = overlay_rect;
				const uint32_t bit = 1u << i;
				info.needs_overlay = info.cur_overlay_rect.has_area();
				if (info.needs_overlay) {
					last_overlay = i;
				} else {
					next_atlas_mask |= bit;
				}
				if (info.cache_hit) {
					if ((atlas_mask & bit) != 0u) {
						info.restore_rect = Rect2i();
					} else {
						Rect2i rr = dir_overlay_dirty_rect[i].intersection(info.rect);
						if (rr.has_area()) {
							const int x0 = MAX(info.rect.position.x, rr.position.x & ~15);
							const int y0 = MAX(info.rect.position.y, rr.position.y & ~15);
							const int x1 = MIN(info.rect.position.x + info.rect.size.x, (rr.position.x + rr.size.x + 15) & ~15);
							const int y1 = MIN(info.rect.position.y + info.rect.size.y, (rr.position.y + rr.size.y + 15) & ~15);
							rr = (x1 > x0 && y1 > y0) ? Rect2i(x0, y0, x1 - x0, y1 - y0) : Rect2i();
						}
						info.restore_rect = rr;
					}
					info.needs_copy = info.restore_rect.has_area();
					if (info.needs_copy) {
						copy_count++;
						if (info.restore_rect == info.rect) {
							full_copy_count++;
						} else {
							partial_copy_count++;
						}
					}
				}
				hit_count += info.cache_hit;
			}
			if (total_static_casters < 32) {
				// Too few static Godot casters to amortize the cache overhead.
				can_use_dir_cache = false;
			} else if (hit_count < dcount || copy_count > 0) {
				RENDER_TIMESTAMP("Unified DirShadows");
				dir_timestamp_stamped = true;
				const RID dir_atlas = light_storage->directional_shadow_get_texture();
				const RID dir_static = light_storage->directional_shadow_ensure_static_depth();
				const bool any_miss = (hit_count < dcount);
				if (any_miss) {
					// Preserve clean hits, partial-restore hits, and scrolled overlap sub-rects in place.
					// A full-atlas clear is safe only when no hit keeps any existing pixels in dir_atlas.
					const bool preserve_hits = (full_copy_count < hit_count) || (scroll_count > 0);
					if (scroll_count > 0) {
						RD *scroll_rd = RD::get_singleton();
						for (uint32_t i = 0; i < dcount; i++) {
							const CachedDirCascadeInfo &info = dir_cache_info[i];
							if (!info.cache_hit && info.scroll.can_scroll) {
								scroll_rd->texture_copy(dir_static, dir_atlas,
										Vector3(info.scroll.src_copy.position.x, info.scroll.src_copy.position.y, 0),
										Vector3(info.scroll.dst_copy.position.x, info.scroll.dst_copy.position.y, 0),
										Vector3(info.scroll.src_copy.size.x, info.scroll.src_copy.size.y, 1), 0, 0, 0, 0);
							}
						}
					}
					PagedArray<RenderGeometryInstance *> static_slice;
					static_slice.set_page_pool(&scratch_page_pool);
					_render_shadow_begin();
					for (uint32_t i = 0; i < dcount; i++) {
						const CachedDirCascadeInfo &info = dir_cache_info[i];
						if (info.cache_hit) {
							continue;
						}
						const RendererSceneRender::RenderShadowData &sd = p_render_data->render_shadows[info.didx];
						const Transform3D static_lod_cam_xform(cam_xform.basis, info.lod_origin);
						if (info.scroll.can_scroll) {
							// Conservatively cull static casters whose ortho light-space AABB does not
							// intersect each narrow scroll border strip (2-texel NDC safety guard; always
							// keep non-finite bounds or vertex-displacing shadow shaders).
							const Projection light_vp = info.proj * Projection(info.xform.affine_inverse());
							const float r0x = light_vp.columns[0][0], r0y = light_vp.columns[1][0], r0z = light_vp.columns[2][0], r0w = light_vp.columns[3][0];
							const float r1x = light_vp.columns[0][1], r1y = light_vp.columns[1][1], r1z = light_vp.columns[2][1], r1w = light_vp.columns[3][1];
							const float ar0x = Math::abs(r0x), ar0y = Math::abs(r0y), ar0z = Math::abs(r0z);
							const float ar1x = Math::abs(r1x), ar1y = Math::abs(r1y), ar1z = Math::abs(r1z);
							const float inv_w = 1.0f / float(MAX(info.rect.size.x, 1));
							const float inv_h = 1.0f / float(MAX(info.rect.size.y, 1));
							const float pad_x = 4.0f * inv_w;
							const float pad_y = 4.0f * inv_h;
							for (uint32_t s = 0; s < info.scroll.strip_count; s++) {
								const Rect2i &strip = info.scroll.strips[s];
								const float min_x = float(strip.position.x - info.rect.position.x) * (2.0f * inv_w) - 1.0f - pad_x;
								const float max_x = float(strip.position.x + strip.size.x - info.rect.position.x) * (2.0f * inv_w) - 1.0f + pad_x;
								const float min_y = float(strip.position.y - info.rect.position.y) * (2.0f * inv_h) - 1.0f - pad_y;
								const float max_y = float(strip.position.y + strip.size.y - info.rect.position.y) * (2.0f * inv_h) - 1.0f + pad_y;
								static_slice.clear();
								for (uint32_t j = 0; j < info.static_casters.size(); j++) {
									GeometryInstanceAngeUnified *ginst = static_cast<GeometryInstanceAngeUnified *>(info.static_casters[j]);
									const AABB &aabb = ginst->transformed_aabb;
									if (!aabb.is_finite() || (ginst->dir_shadow_hash_flags & 16u) != 0u) {
										static_slice.push_back(ginst);
										continue;
									}
									const Vector3 ext = aabb.size * 0.5f;
									const Vector3 cen = aabb.position + ext;
									const float cx = r0x * cen.x + r0y * cen.y + r0z * cen.z + r0w;
									const float rx = ar0x * ext.x + ar0y * ext.y + ar0z * ext.z;
									if (cx + rx < min_x || cx - rx > max_x) {
										continue;
									}
									const float cy = r1x * cen.x + r1y * cen.y + r1z * cen.z + r1w;
									const float ry = ar1x * ext.x + ar1y * ext.y + ar1z * ext.z;
									if (cy + ry < min_y || cy - ry > max_y) {
										continue;
									}
									static_slice.push_back(ginst);
								}
								const uint32_t before_count = scene_state.shadow_passes.size();
								_render_shadow_pass(sd.light, p_render_data->shadow_atlas, sd.pass, static_slice, lod_distance_multiplier, effective_lod_thresh, true, false, true, p_render_data->render_info, static_lod_cam_xform);
								if (scene_state.shadow_passes.size() > before_count) {
									scene_state.shadow_passes[scene_state.shadow_passes.size() - 1].scissor_rect = strip;
								}
							}
							if (!info.scroll_extra_casters.is_empty()) {
								static_slice.clear();
								for (uint32_t j = 0; j < info.scroll_extra_casters.size(); j++) {
									static_slice.push_back(info.scroll_extra_casters[j]);
								}
								// Non-clearing pass (clear_depth = false): merges newly arrived static casters
								// into dst_copy via Reverse-Z depth test without rebuilding the entire cascade.
								_render_shadow_pass(sd.light, p_render_data->shadow_atlas, sd.pass, static_slice, lod_distance_multiplier, effective_lod_thresh, false, false, false, p_render_data->render_info, static_lod_cam_xform);
							}
						} else {
							static_slice.clear();
							for (uint32_t j = 0; j < info.static_casters.size(); j++) {
								static_slice.push_back(info.static_casters[j]);
							}
							_render_shadow_pass(sd.light, p_render_data->shadow_atlas, sd.pass, static_slice, lod_distance_multiplier, effective_lod_thresh, true, false, true, p_render_data->render_info, static_lod_cam_xform);
						}
					}
					_render_shadow_process();
					_render_shadow_end(Ref<RenderSceneBuffersRD>(), true, 0, preserve_hits, false, false);
					static_slice.reset();

					// An atlas layout change can overwrite inactive slots from a larger layout.
					light_storage->directional_shadow_invalidate_static_cache(dcount);
					if (hit_count == 0) {
						const int atlas_sz = light_storage->directional_shadow_get_size();
						copy_atlas_rect(dir_atlas, dir_static, Rect2i(0, 0, atlas_sz, atlas_sz));
					} else {
						for (uint32_t i = 0; i < dcount; i++) {
							if (!dir_cache_info[i].cache_hit) {
								copy_atlas_rect(dir_atlas, dir_static, dir_cache_info[i].rect);
							}
						}
					}
					for (uint32_t i = 0; i < dcount; i++) {
						const CachedDirCascadeInfo &info = dir_cache_info[i];
						if (!info.cache_hit) {
							const RendererSceneRender::RenderShadowData &sd = p_render_data->render_shadows[info.didx];
							const uint8_t cbit = uint8_t(1u << i);
							for (uint32_t j = 0; j < info.static_casters.size(); j++) {
								GeometryInstanceAngeUnified *ginst = static_cast<GeometryInstanceAngeUnified *>(info.static_casters[j]);
								ginst->dir_static_cascade_mask |= cbit;
								if (ginst->data->base_type == RSE::INSTANCE_MULTIMESH) {
									mesh_storage->multimesh_mark_shadow_static_cached(ginst->data->base);
								}
							}
							light_storage->directional_shadow_static_cache_store(int(i), sd.light, sd.pass, info.rect, info.proj, info.xform, info.zfar, lod_distance_multiplier, effective_lod_thresh, info.lod_origin, info.static_hash, info.static_count, static_shadow_epoch);
						}
					}
				}
				if (full_copy_count == dcount) {
					const int atlas_sz = light_storage->directional_shadow_get_size();
					copy_atlas_rect(dir_static, dir_atlas, Rect2i(0, 0, atlas_sz, atlas_sz));
				} else if (copy_count > 0) {
					for (const CachedDirCascadeInfo &info : dir_cache_info) {
						if (info.needs_copy) {
							copy_atlas_rect(dir_static, dir_atlas, info.restore_rect);
						}
					}
				}
			}
			if (can_use_dir_cache) {
				for (uint32_t i = 0; i < dcount; i++) {
					dir_overlay_dirty_rect[i] = dir_cache_info[i].needs_overlay ? dir_cache_info[i].cur_overlay_rect : Rect2i();
				}
			}
		}

		_render_shadow_begin();

		if (can_use_dir_cache) {
			if (has_flora_shadow_cb) {
				// Report skipped cascades (no flora/dynamic overlap) via draw_list == -1 so Flora's
				// ResolveParamsUbo still receives exact cascade matrices and split distances.
				const Callable &flora_cb = p_render_data->render_buffers->get_flora_shadow_callback();
				for (uint32_t i = 0; i < dir_cache_info.size(); i++) {
					const CachedDirCascadeInfo &info = dir_cache_info[i];
					if (info.needs_overlay) {
						continue;
					}
					const RendererSceneRender::RenderShadowData &sd = p_render_data->render_shadows[info.didx];
					const float split_far = light_storage->light_instance_get_directional_shadow_split(sd.light, sd.pass);
					flora_cb.call(int64_t(-1), int64_t(0), int32_t(sd.pass), info.rect, info.proj, info.xform, split_far > 0.0f ? split_far : info.zfar);
				}
			}
			if (last_overlay != UINT32_MAX) {
				PagedArray<RenderGeometryInstance *> dir_dyn_slice;
				dir_dyn_slice.set_page_pool(&scratch_page_pool);
				for (uint32_t i = 0; i <= last_overlay; i++) {
					const CachedDirCascadeInfo &info = dir_cache_info[i];
					if (!info.needs_overlay) {
						continue;
					}
					const RendererSceneRender::RenderShadowData &sd = p_render_data->render_shadows[info.didx];
					dir_dyn_slice.clear();
					for (uint32_t j = 0; j < info.dynamic_casters.size(); j++) {
						dir_dyn_slice.push_back(info.dynamic_casters[j]);
					}
					// Clear disabled: Reverse-Z depth test merges dynamic casters + ANGE Flora directly onto static depth!
					_render_shadow_pass(sd.light, p_render_data->shadow_atlas, sd.pass, dir_dyn_slice, lod_distance_multiplier, p_render_data->scene_data->screen_mesh_lod_threshold, false, i == last_overlay, false, p_render_data->render_info, cam_xform);
				}
				dir_dyn_slice.reset();
			}
		} else if (draw_directional) {
			const int atlas_sz = light_storage->directional_shadow_get_size();
			for (uint32_t ci = 0; ci < RendererRD::LightStorage::MAX_DIRECTIONAL_STATIC_CASCADES; ci++) {
				dir_overlay_dirty_rect[ci] = Rect2i(0, 0, atlas_sz, atlas_sz);
			}
			for (uint32_t i = 0; i < p_render_data->directional_shadows.size(); i++) {
				if (i < directional_cache.count && (hits & (1u << i))) {
					continue;
				}
				int didx = p_render_data->directional_shadows[i];
				_render_shadow_pass(p_render_data->render_shadows[didx].light, p_render_data->shadow_atlas, p_render_data->render_shadows[didx].pass, p_render_data->render_shadows[didx].instances, lod_distance_multiplier, p_render_data->scene_data->screen_mesh_lod_threshold, true, i == p_render_data->directional_shadows.size() - 1, true, p_render_data->render_info, cam_xform);
			}
		}

		PagedArray<RenderGeometryInstance *> dyn_slice;
		if (!p_render_data->shadows.is_empty()) {
			dyn_slice.set_page_pool(&scratch_page_pool);
			for (uint32_t i = 0; i < p_render_data->shadows.size(); i++) {
				int sidx = p_render_data->shadows[i];
				const RendererSceneRender::RenderShadowData &sd = p_render_data->render_shadows[sidx];
				if (i < local_cache_info.size() && local_cache_info[i].sidx >= 0) {
					if (sd.static_instance_count >= sd.instances.size()) {
						continue;
					}
					dyn_slice.clear();
					for (uint32_t j = sd.static_instance_count; j < sd.instances.size(); j++) {
						dyn_slice.push_back(sd.instances[j]);
					}
					// Clear disabled: reverse-Z depth test merges dynamic casters directly onto static depth!
					_render_shadow_pass(sd.light, p_render_data->shadow_atlas, sd.pass, dyn_slice, lod_distance_multiplier, p_render_data->scene_data->screen_mesh_lod_threshold, false, false, false, p_render_data->render_info, cam_xform);
				} else {
					_render_shadow_pass(sd.light, p_render_data->shadow_atlas, sd.pass, sd.instances, lod_distance_multiplier, p_render_data->scene_data->screen_mesh_lod_threshold, i == 0 && p_render_data->directional_shadows.is_empty(), i == p_render_data->shadows.size() - 1 && !want_rsm, true, p_render_data->render_info, cam_xform);
				}
			}
			dyn_slice.reset();
		}

		Projection rsm_proj;
		Transform3D rsm_xform;
		PagedArray<RenderGeometryInstance *> page_instances;
		if (want_rsm) {
			page_instances.set_page_pool(&scratch_page_pool);
			hybrid_gi.prepare_rsm_view(cam_xform.origin, p_sun_direction, rsm_proj, rsm_xform);
			page_instances.clear();
			const AABB rsm_box(cam_xform.origin - Vector3(64, 64, 64), Vector3(128, 128, 128));
			for (uint32_t k = 0; k < dir_casters_static.size(); k++) {
				GeometryInstanceAngeUnified *inst = static_cast<GeometryInstanceAngeUnified *>(dir_casters_static[k]);
				if (rsm_box.intersects(inst->transformed_aabb)) {
					page_instances.push_back(inst);
				}
			}
			_render_shadow_append(
					hybrid_gi.get_rsm_framebuffer(),
					page_instances,
					rsm_proj,
					rsm_xform,
					256.0f,
					0.0f,
					0.0f,
					false,
					false,
					true,
					lod_distance_multiplier * 2.0f,
					MAX(p_render_data->scene_data->screen_mesh_lod_threshold, 0.05f),
					Rect2i(),
					true,
					true,
					true,
					true,
					nullptr,
					cam_xform,
					false,
					0,
					PASS_MODE_RSM);
		}

		if (want_rsm) {
			page_instances.reset();
		}
		_render_shadow_process();
		directional_reused = _render_shadow_end(p_render_data->render_buffers, far_leaf_cutout, !can_use_dir_cache && hits == 0 ? p_render_data->directional_shadows.size() : 0, !can_use_dir_cache && hits != 0, true, !dir_timestamp_stamped, p_render_data);
		light_storage->set_directional_shadow_atlas_matches_static_mask(can_use_dir_cache ? next_atlas_mask : 0u);

		if (want_rsm) {
			hybrid_gi.mark_rsm_rendered(cam_xform.origin, p_sun_direction, rsm_proj, rsm_xform);
		}
	} else {
		light_storage->set_directional_shadow_atlas_matches_static_mask(0);
	}
	const bool reused = all_cached || directional_reused;
	_update_shadow_minmax(p_tile_pcss && !p_render_data->directional_shadows.is_empty(), draw_directional && !reused);
	if (!p_render_data->directional_shadows.is_empty() && p_render_data->directional_light_soft_shadows &&
			light_storage->has_directional_shadows(p_render_data->directional_light_count)) {
		_update_directional_shadow_tiles(p_render_data, reused);
	}
}

/* Shadow & Secondary Pass Helpers */

void RenderAngeUnified::_render_shadow_pass(RID p_light, RID p_shadow_atlas, int p_pass, const PagedArray<RenderGeometryInstance *> &p_instances, float p_lod_distance_multiplier, float p_screen_mesh_lod_threshold, bool p_open_pass, bool p_close_pass, bool p_clear_region, RenderingServerTypes::RenderInfo *p_render_info, const Transform3D &p_main_cam_transform, const RenderDataRD *p_scene_render_data) {
	RendererRD::LightStorage *light_storage = RendererRD::LightStorage::get_singleton();
	ERR_FAIL_COND(!light_storage->owns_light_instance(p_light));
	RID base = light_storage->light_instance_get_base_light(p_light);

	Rect2i atlas_rect;
	uint32_t shadow_atlas_size = 1;
	RID atlas_fb;
	float zfar = 0.0f;
	float split_far = 0.0f;
	bool using_dp = false;
	bool using_dp_flip = false;
	bool use_pancake = false;
	bool render_cubemap = false;
	bool finalize_cubemap = false;
	Vector2i dp_offset;
	Rect2i dp_render_area;
	RID render_fb;
	RID render_texture;
	Projection light_projection;
	Transform3D light_transform;
	bool flip_y = false;
	const bool is_directional_light = (light_storage->light_get_type(base) == RSE::LIGHT_DIRECTIONAL);

	if (is_directional_light) {
		if (light_storage->light_instance_get_shadow_pass(p_light) != get_scene_pass()) {
			light_storage->light_instance_set_directional_rect(p_light, light_storage->get_directional_shadow_rect());
			light_storage->directional_shadow_increase_current_light();
			light_storage->light_instance_set_shadow_pass(p_light, get_scene_pass());
		}

		use_pancake = light_storage->light_get_param(base, RSE::LIGHT_PARAM_SHADOW_PANCAKE_SIZE) > 0.0f;
		light_projection = light_storage->light_instance_get_shadow_camera(p_light, p_pass);
		light_transform = light_storage->light_instance_get_shadow_transform(p_light, p_pass);

		atlas_rect = light_storage->light_instance_get_directional_rect(p_light);
		if (light_storage->light_directional_get_shadow_mode(base) == RSE::LIGHT_DIRECTIONAL_SHADOW_PARALLEL_4_SPLITS) {
			atlas_rect.size.width /= 2;
			atlas_rect.size.height /= 2;
			if (p_pass == 1) {
				atlas_rect.position.x += atlas_rect.size.width;
			} else if (p_pass == 2) {
				atlas_rect.position.y += atlas_rect.size.height;
			} else if (p_pass == 3) {
				atlas_rect.position += atlas_rect.size;
			}
		} else if (light_storage->light_directional_get_shadow_mode(base) == RSE::LIGHT_DIRECTIONAL_SHADOW_PARALLEL_2_SPLITS) {
			atlas_rect.size.height /= 2;
			if (p_pass != 0) {
				atlas_rect.position.y += atlas_rect.size.height;
			}
		}

		float directional_shadow_size = MAX(1.0f, float(light_storage->directional_shadow_get_size()));
		Rect2 atlas_rect_norm = atlas_rect;
		atlas_rect_norm.position /= directional_shadow_size;
		atlas_rect_norm.size /= directional_shadow_size;
		light_storage->light_instance_set_directional_shadow_atlas_rect(p_light, p_pass, atlas_rect_norm);

		zfar = RSG::light_storage->light_get_param(base, RSE::LIGHT_PARAM_RANGE);
		split_far = light_storage->light_instance_get_directional_shadow_split(p_light, p_pass);
		render_fb = light_storage->direction_shadow_get_fb();
		flip_y = true;
	} else {
		ERR_FAIL_COND(!light_storage->owns_shadow_atlas(p_shadow_atlas));
		ERR_FAIL_COND(!light_storage->shadow_atlas_owns_light_instance(p_shadow_atlas, p_light));
		RSG::light_storage->shadow_atlas_update(p_shadow_atlas);

		uint32_t key = light_storage->shadow_atlas_get_light_instance_key(p_shadow_atlas, p_light);
		uint32_t quadrant = (key >> RendererRD::LightStorage::QUADRANT_SHIFT) & 0x3;
		uint32_t shadow = key & RendererRD::LightStorage::SHADOW_INDEX_MASK;
		uint32_t subdivision = light_storage->shadow_atlas_get_quadrant_subdivision(p_shadow_atlas, quadrant);
		ERR_FAIL_INDEX((int)shadow, light_storage->shadow_atlas_get_quadrant_shadow_size(p_shadow_atlas, quadrant));

		shadow_atlas_size = light_storage->shadow_atlas_get_size(p_shadow_atlas);
		uint32_t quadrant_size = shadow_atlas_size >> 1;
		uint32_t shadow_size = quadrant_size / subdivision;

		atlas_rect = Rect2i(
				(quadrant & 1) * quadrant_size + (shadow % subdivision) * shadow_size,
				(quadrant >> 1) * quadrant_size + (shadow / subdivision) * shadow_size,
				shadow_size,
				shadow_size);

		zfar = light_storage->light_get_param(base, RSE::LIGHT_PARAM_RANGE);

		if (light_storage->light_get_type(base) == RSE::LIGHT_OMNI) {
			bool wrap = (shadow + 1) % subdivision == 0;
			dp_offset = wrap ? Vector2i(1 - subdivision, 1) : Vector2i(1, 0);
			if (light_storage->light_omni_get_shadow_mode(base) == RSE::LIGHT_OMNI_SHADOW_CUBE) {
				render_texture = light_storage->get_cubemap(shadow_size / 2);
				render_fb = light_storage->get_cubemap_fb(shadow_size / 2, p_pass);
				light_projection = light_storage->light_instance_get_shadow_camera(p_light, p_pass);
				light_transform = light_storage->light_instance_get_shadow_transform(p_light, p_pass);
				render_cubemap = true;
				finalize_cubemap = (p_pass == 5);
				atlas_fb = light_storage->shadow_atlas_get_fb(p_shadow_atlas);
				if (p_pass == 0) {
					_render_shadow_begin();
				}
			} else {
				atlas_rect.position += p_pass * atlas_rect.size * dp_offset;
				// Clear the entire tile. Only rasterization excludes the one-pixel gutter.
				dp_render_area = atlas_rect;
				atlas_rect = atlas_rect.grow(-1);
				light_projection = light_storage->light_instance_get_shadow_camera(p_light, 0);
				light_transform = light_storage->light_instance_get_shadow_transform(p_light, 0);
				using_dp = true;
				using_dp_flip = (p_pass == 1);
				render_fb = light_storage->shadow_atlas_get_fb(p_shadow_atlas);
				flip_y = true;
			}
		} else if (light_storage->light_get_type(base) == RSE::LIGHT_SPOT) {
			light_projection = light_storage->light_instance_get_shadow_camera(p_light, 0);
			light_transform = light_storage->light_instance_get_shadow_transform(p_light, 0);
			render_fb = light_storage->shadow_atlas_get_fb(p_shadow_atlas);
			flip_y = true;
		} else if (light_storage->light_get_type(base) == RSE::LIGHT_AREA) {
			Vector2 area_sz = light_storage->light_area_get_size(base);
			zfar += area_sz.length() * 0.5f;
			light_transform = light_storage->light_instance_get_shadow_transform(p_light, 0);
			light_projection = light_storage->light_instance_get_shadow_camera(p_light, 0);
			render_fb = light_storage->shadow_atlas_get_fb(p_shadow_atlas);
			flip_y = true;
			using_dp = true;
		}
	}

	if (render_cubemap) {
		_render_shadow_append(render_fb, p_instances, light_projection, light_transform, zfar, 0, 0, false, false, use_pancake, p_lod_distance_multiplier, p_screen_mesh_lod_threshold, Rect2i(), false, true, true, true, p_render_info, p_main_cam_transform, false, 0);
		if (finalize_cubemap) {
			_render_shadow_process();
			_render_shadow_end(Ref<RenderSceneBuffersRD>(), true, 0, false, false, true, p_scene_render_data);
			const Rect2i rect1(atlas_rect.position + dp_offset * atlas_rect.size, atlas_rect.size);
			copy_effects->copy_cubemap_to_dp_pair(render_texture, atlas_fb, atlas_rect, rect1, light_projection.get_z_near(), zfar, false, 0x3Fu);
			light_storage->light_instance_set_shadow_transform(p_light, Projection(), light_storage->light_instance_get_base_transform(p_light), zfar, 0, 0, 0);
		}
	} else {
		_render_shadow_append(render_fb, p_instances, light_projection, light_transform, zfar, 0, 0, using_dp, using_dp_flip, use_pancake, p_lod_distance_multiplier, p_screen_mesh_lod_threshold, atlas_rect, flip_y, p_clear_region, p_open_pass, p_close_pass, p_render_info, p_main_cam_transform, is_directional_light, p_pass, PASS_MODE_SHADOW, split_far);
		if (is_directional_light) {
			auto &pass = scene_state.shadow_passes[scene_state.shadow_passes.size() - 1];
			pass.light = p_light;
			pass.light_version = light_storage->light_get_version(base);
			pass.pancake = use_pancake;
		}
		if (dp_render_area.has_area()) {
			scene_state.shadow_passes[scene_state.shadow_passes.size() - 1].dp_render_area = dp_render_area;
		}
	}
}

void RenderAngeUnified::_render_shadow_begin() {
	scene_state.shadow_passes.clear();
	_update_render_base_uniform_set();
	render_list[RENDER_LIST_SECONDARY].clear();
}

void RenderAngeUnified::_render_shadow_append(RID p_framebuffer, const PagedArray<RenderGeometryInstance *> &p_instances, const Projection &p_projection, const Transform3D &p_transform, float p_zfar, float p_bias, float p_normal_bias, bool p_use_dp, bool p_use_dp_flip, bool p_use_pancake, float p_lod_distance_multiplier, float p_screen_mesh_lod_threshold, const Rect2i &p_rect, bool p_flip_y, bool p_clear_region, bool p_begin, bool p_end, RenderingServerTypes::RenderInfo *p_render_info, const Transform3D &p_main_cam_transform, bool p_is_directional, int32_t p_cascade_index, PassMode p_override_mode, float p_split_far) {
	if (p_render_info) {
		p_render_info->info[RSE::VIEWPORT_RENDER_INFO_TYPE_SHADOW][RSE::VIEWPORT_RENDER_INFO_DRAW_CALLS_IN_FRAME] += p_instances.size();
		p_render_info->info[RSE::VIEWPORT_RENDER_INFO_TYPE_SHADOW][RSE::VIEWPORT_RENDER_INFO_OBJECTS_IN_FRAME] += p_instances.size();
	}

	RenderSceneDataRD scene_data;
	scene_data.flip_y = !p_flip_y;
	scene_data.cam_projection = p_projection;
	scene_data.cam_transform = p_transform;
	scene_data.view_projection[0] = p_projection;
	scene_data.z_near = 0.0f;
	scene_data.z_far = p_zfar;
	scene_data.lod_distance_multiplier = p_lod_distance_multiplier;
	scene_data.dual_paraboloid_side = p_use_dp_flip ? -1 : 1;
	scene_data.opaque_prepass_threshold = 0.1f;
	scene_data.time = time;
	scene_data.time_step = time_step;
	scene_data.main_cam_transform = p_main_cam_transform;
	scene_data.shadow_pass = p_override_mode != PASS_MODE_RSM && p_override_mode != PASS_MODE_VOXEL;

	RenderDataRD render_data;
	render_data.scene_data = &scene_data;
	render_data.instances = &p_instances;
	if (p_override_mode == PASS_MODE_RSM) {
		render_data.environment = rsm_cloud_environment;
	}
	render_data.render_info = p_render_info;

	Size2i screen_size = RD::get_singleton()->framebuffer_get_size(p_framebuffer);
	Size2i viewport_size = p_rect.size == Size2i() ? screen_size : p_rect.size;
	_setup_environment(&render_data, true, screen_size, viewport_size, Color(), false, p_use_pancake);

	scene_data.screen_mesh_lod_threshold = (get_debug_draw_mode() == RSE::VIEWPORT_DEBUG_DRAW_DISABLE_LOD) ? 0.0f : p_screen_mesh_lod_threshold;

	PassMode pass_mode = (p_override_mode == PASS_MODE_RSM || p_override_mode == PASS_MODE_VOXEL) ? p_override_mode : (p_use_dp ? PASS_MODE_SHADOW_DP : PASS_MODE_SHADOW);

	uint32_t from = render_list[RENDER_LIST_SECONDARY].elements.size();
	const RenderDataRD *prev_active_rd = active_render_data;
	_fill_render_list(RENDER_LIST_SECONDARY, &render_data, pass_mode, true);
	active_render_data = prev_active_rd;
	uint32_t count = render_list[RENDER_LIST_SECONDARY].elements.size() - from;
	if (pass_mode == PASS_MODE_SHADOW || pass_mode == PASS_MODE_SHADOW_DP) {
		render_list[RENDER_LIST_SECONDARY].sort_shadow_range(from, count);
	} else {
		render_list[RENDER_LIST_SECONDARY].sort_by_key_range(from, count);
	}
	_fill_instance_data(RENDER_LIST_SECONDARY, from, count, false);

	bool flip_cull = p_use_dp_flip;
	if (p_flip_y) {
		flip_cull = !flip_cull;
	}

	SceneState::ShadowPass sp;
	sp.element_from = from;
	sp.element_count = count;
	sp.flip_cull = flip_cull;
	sp.flip_y = p_flip_y;
	sp.pass_mode = pass_mode;
	sp.screen_mesh_lod_threshold = scene_data.screen_mesh_lod_threshold;
	sp.lod_distance_multiplier = scene_data.lod_distance_multiplier;
	sp.framebuffer = p_framebuffer;
	sp.clear_depth = p_begin || p_clear_region;
	sp.rect = p_rect;
	sp.is_directional = p_is_directional;
	sp.cascade_index = p_cascade_index;
	sp.projection = p_projection;
	sp.transform = p_transform;
	sp.zfar = p_zfar;
	sp.split_far = p_split_far;
	scene_state.shadow_passes.push_back(sp);
}

void RenderAngeUnified::_render_shadow_process() {
	RD *rd = RD::get_singleton();
	if (scene_state.instance_buffer[RENDER_LIST_SECONDARY].get_size(0u) > 0u) {
		RID inst_buf = scene_state.instance_buffer[RENDER_LIST_SECONDARY]._get_if_ready(0u);
		if (inst_buf.is_valid()) {
			rd->buffer_flush(inst_buf);
		} else {
			scene_state.shadow_passes.clear();
			return;
		}
	}
	if (scene_state.shadow_passes.is_empty()) {
		return;
	}
	_ensure_3d_resources();
	const RendererRD::MaterialStorage::Samplers &default_samplers = RendererRD::MaterialStorage::get_singleton()->samplers_rd_get_default();
	RenderPassUsetKey base_key;
	_build_base_render_pass_uset_key(base_key, scene_shader.default_shader_rd, RENDER_LIST_SECONDARY, nullptr, false, RID(), default_samplers, false, 0u, false);
	const RID non_voxel_geom = base_key.voxel_geom;
	const RID non_voxel_params = base_key.voxel_params;
	RID voxel_shader;
	RID voxel_geom;
	RID voxel_params;

	const uint32_t pass_count = scene_state.shadow_passes.size();
	for (uint32_t i = 0; i < pass_count; i++) {
		SceneState::ShadowPass &sp = scene_state.shadow_passes[i];
		const uint32_t pass_offset = pass_count - 1u - i;
		const bool is_voxel = (sp.pass_mode == PASS_MODE_VOXEL);
		RenderPassUsetKey key = base_key;
		if (sp.pass_mode == PASS_MODE_RSM && rsm_cloud_environment.is_valid()) {
			key.cloud_plate = RenderSceneDataRD::cloud_plate_resources(rsm_cloud_environment);
		}
		key.scene_ubo = scene_state.uniform_buffers._get(uint32_t(0u - pass_offset));
		if (is_voxel) {
			if (voxel_shader.is_null()) {
				voxel_shader = scene_shader.default_material_shader_ptr->get_shader_variant(SceneShaderAngeUnified::SHADER_VERSION_VOXEL_PASS, false);
				voxel_geom = world_voxels.get_geometry(true);
				voxel_params = world_voxels.get_params(true);
			}
			key.shader_rd = voxel_shader;
			key.voxel_geom = voxel_geom;
			key.voxel_params = voxel_params;
		} else {
			key.voxel_geom = non_voxel_geom;
			key.voxel_params = non_voxel_params;
		}
		uint32_t bh = hash_murmur3_one_64(key.shader_rd.get_id());
		bh = hash_murmur3_one_32((uint32_t(RENDER_LIST_SECONDARY) << 8) | (pass_offset & 0x3Fu) | (is_voxel ? 0x40u : 0u), bh);
		bh = hash_murmur3_one_64(key.scene_ubo.get_id(), bh);
		const uint32_t bucket = hash_fmix32(bh) & (RP_USET_MEMO_HASH_BUCKETS - 1u);
		sp.rp_uniform_set = _resolve_cached_render_pass_uset(key, bucket, default_samplers);
	}
}

bool RenderAngeUnified::_reuse_directional_shadow_atlas(uint32_t p_end, RID p_atlas, Size2i p_size, bool p_far_leaf_cutout, const DirectionalShadowCache::Flora &p_flora) {
	auto &cache = directional_shadow_cache;
	const uint64_t frame = RSG::rasterizer->get_frame_number();
	const uint64_t epoch = RendererUtilities::get_shadow_mutation_epoch();
	bool match = cache.valid && cache.atlas == p_atlas && cache.flora == p_flora && frame == cache.frame + 1 && cache.epoch == epoch && cache.size == p_size &&
			cache.far_leaf_cutout == p_far_leaf_cutout && cache.cascades.size() == p_end;
	cache.valid = false;
	const auto &samplers = RendererRD::MaterialStorage::get_singleton()->samplers_rd_get_default();
	match = match && memcmp(cache.samplers.rids, samplers.rids, sizeof(samplers.rids)) == 0;
	cache.samplers = samplers;
	cache.cascades.resize(p_end);
	const auto &list = render_list[RENDER_LIST_SECONDARY];
	const auto *meshes = RendererRD::MeshStorage::get_singleton();
	const SceneShaderAngeUnified::MaterialData *checked_material = nullptr;
	bool request_redraw = false;
	uint32_t caster = 0;
	for (uint32_t i = 0; i < p_end; ++i) {
		const auto &pass = scene_state.shadow_passes[i];
		if (!pass.is_directional || pass.pass_mode != PASS_MODE_SHADOW || pass.cascade_index < 0 || pass.light.is_null() ||
				pass.element_from != caster || pass.element_from > list.elements.size() || pass.element_count > list.elements.size() - pass.element_from ||
				(pass.element_count && (pass.rp_uniform_set.is_null() || !RD::get_singleton()->uniform_set_is_valid(pass.rp_uniform_set)))) {
			return false;
		}
		auto &prev = cache.cascades[i];
		match = match && prev.framebuffer == pass.framebuffer && prev.light == pass.light && prev.light_version == pass.light_version &&
				prev.cascade_index == pass.cascade_index && prev.rect == pass.rect && prev.projection == pass.projection &&
				prev.transform == pass.transform && prev.zfar == pass.zfar && prev.split_far == pass.split_far &&
				prev.lod_distance_multiplier == pass.lod_distance_multiplier && prev.screen_mesh_lod_threshold == pass.screen_mesh_lod_threshold &&
				prev.flip_cull == pass.flip_cull && prev.flip_y == pass.flip_y && prev.pancake == pass.pancake && prev.element_count == pass.element_count;
		prev = pass;

		for (uint32_t j = pass.element_from; j < pass.element_from + pass.element_count; ++j) {
			const auto *surface = list.elements[j];
			const auto *owner = surface->owner;
			const bool shared = surface->flags & GeometryInstanceSurfaceDataCache::FLAG_USES_SHARED_SHADOW_MATERIAL;
			const auto *shader = surface->shader_shadow;
			const auto *material = shared ? nullptr : surface->material;
			void *shadow_surface = shared ? surface->surface_shadow : surface->surface;
			if (owner->data->base_type != RSE::INSTANCE_MESH || owner->data->skeleton.is_valid() || owner->mesh_instance.is_valid() ||
					owner->instance_count != 1 || owner->prev_transform_dirty || !surface->surface || !shadow_surface ||
					!shader || shader->version.is_null()) {
				return false;
			}
			if (!shared) {
				if (owner->shader_uniforms_offset >= 0 || !material || material->shader_data != shader ||
						(surface->surface_shadow && surface->surface_shadow != shadow_surface) ||
						material->uniform_set != surface->material_uniform_set || material->uniform_set != surface->material_uniform_set_shadow) {
					return false;
				}
				if (material != checked_material) {
					if (!material->has_static_shadow_inputs()) {
						return false;
					}
					checked_material = material;
				}
			}
			request_redraw |= shader->uses_time;
			const DirectionalShadowCache::Caster current = {
				meshes->mesh_surface_get_vertex_buffer(surface->surface), meshes->mesh_surface_get_vertex_buffer(shadow_surface),
				shadow_surface, shader->version, material ? material->get_material_rid() : RID(), surface->material_uniform_set_shadow,
				shader->code_revision, material ? material->param_revision : 0, owner->transform, list.element_info[j].lod_index,
				bool(surface->flags & GeometryInstanceSurfaceDataCache::FLAG_USES_DOUBLE_SIDED_SHADOWS), owner->mirror, owner->non_uniform_scale, shared
			};
			if (current.vertices.is_null() || current.shadow_vertices.is_null()) {
				return false;
			}
			if (caster < cache.casters.size()) {
				auto &old = cache.casters[caster];
				match = match && old == current;
				old = current;
			} else {
				cache.casters.push_back(current);
				match = false;
			}
			++caster;
		}
	}
	cache.casters.resize(caster);
	cache.atlas = p_atlas;
	cache.flora = p_flora;
	cache.size = p_size;
	cache.epoch = epoch;
	cache.frame = frame;
	cache.far_leaf_cutout = p_far_leaf_cutout;
	cache.valid = true;
	if (match && request_redraw) {
		// Preserve _render_list's redraw request for color-only TIME users.
		RenderingServerDefault::redraw_request();
	}
	return match;
}

bool RenderAngeUnified::_render_shadow_end(Ref<RenderSceneBuffersRD> p_rb, bool p_far_leaf_cutout, uint32_t p_directional_count, bool p_partial_directional, bool p_stamp_timestamps, bool p_stamp_dir_timestamp, const RenderDataRD *p_scene_render_data) {
	auto *light_storage = RendererRD::LightStorage::get_singleton();
	const RID atlas = light_storage->directional_shadow_get_texture();
	const RID atlas_fb = light_storage->direction_shadow_get_fb();
	bool directional_reused = false;
	RD *rd = RD::get_singleton();
	const bool valid_atlas = !light_storage->directional_shadow_is_exposed() && p_directional_count > 0 && p_directional_count <= scene_state.shadow_passes.size() &&
			rd->texture_is_valid(atlas) && rd->framebuffer_is_valid(atlas_fb);
	if (!valid_atlas) {
		directional_shadow_cache.valid = false;
	}
	const bool has_flora_shadow = p_rb.is_valid() && p_rb->is_flora_tile_vis_active() && p_rb->get_flora_shadow_callback().is_valid();
	DirectionalShadowCache::Flora flora;
	if (has_flora_shadow) {
		flora.has_shadow = true;
		flora.rb_id = uint64_t(p_rb->get_instance_id());
		const Callable &callback = p_rb->get_flora_shadow_callback();
		// Only a producer opting in to the static draw and metadata-only callback
		// contract can skip rasterization. Older extensions always redraw.
		if (!callback.is_custom() && p_rb->has_meta(SNAME("_ange_flora_shadow_key"))) {
			const Variant key = p_rb->get_meta(SNAME("_ange_flora_shadow_key"), int64_t(0));
			if (key.get_type() == Variant::INT) {
				flora.shadow_key = uint64_t(int64_t(key));
				flora.callback_id = callback.get_object_id();
				flora.method = callback.get_method();
			}
		}
	}
	if (has_flora_shadow && !p_far_leaf_cutout) {
		const Callable &callback = p_rb->get_flora_shadow_callback();
		int cb_argc = 0;
		if (!callback.is_custom()) {
			const ObjectID oid = callback.get_object_id();
			const StringName method = callback.get_method();
			if (oid == cached_flora_shadow_obj && method == cached_flora_shadow_method && cached_flora_shadow_argc >= 0) {
				cb_argc = cached_flora_shadow_argc;
			} else {
				cb_argc = callback.get_argument_count();
				cached_flora_shadow_obj = oid;
				cached_flora_shadow_method = method;
				cached_flora_shadow_argc = cb_argc;
			}
		} else {
			cb_argc = callback.get_argument_count();
		}
		flora.accepts_cutout = (cb_argc == 8);
	}

	bool stamped_local_shadows = !p_stamp_timestamps;
	for (uint32_t pass_idx = 0; pass_idx < scene_state.shadow_passes.size();) {
		SceneState::ShadowPass &sp = scene_state.shadow_passes[pass_idx];
		if (sp.is_directional && sp.pass_mode == PASS_MODE_SHADOW) {
			if (p_stamp_timestamps && p_stamp_dir_timestamp) {
				RENDER_TIMESTAMP("Unified DirShadows");
			}
			// Consolidate all directional cascades sharing the directional shadow atlas
			// into a single render pass (DRAW_CLEAR_DEPTH on static build/miss, DRAW_DEFAULT_ALL
			// on cached static-depth dynamic/Flora overlay) with per-cascade viewport+scissor.
			const RID dir_fb = sp.framebuffer;
			const RD::FramebufferFormatID fb_format = rd->framebuffer_get_format(dir_fb);
			if (p_scene_render_data && p_scene_render_data->reflection_probe.is_null() &&
					(!p_scene_render_data->render_buffers.is_valid() || !_is_auxiliary_warmup_viewport_size(p_scene_render_data->render_buffers->get_internal_size()))) {
				last_external_shadow_fb_format = fb_format;
			}
			const Size2i fb_size = rd->framebuffer_get_size(dir_fb);
			uint32_t end = pass_idx + 1;
			while (end < scene_state.shadow_passes.size()) {
				const auto &next = scene_state.shadow_passes[end];
				if (!next.is_directional || next.pass_mode != PASS_MODE_SHADOW || next.framebuffer != dir_fb) {
					break;
				}
				++end;
			}
			// Only a complete directional prefix can own the persistent atlas. Local
			// shadows and the RSM may follow in the same batch on other framebuffers.
			if (!valid_atlas || pass_idx != 0 || end != p_directional_count || dir_fb != atlas_fb ||
					(has_flora_shadow && flora.shadow_key == 0)) {
				directional_shadow_cache.valid = false;
				directional_reused = false;
			} else {
				directional_reused = _reuse_directional_shadow_atlas(end, atlas, fb_size, p_far_leaf_cutout, flora);
			}
			// A negative draw list with a real cascade records its transform and
			// pending mask for the final resolve callback without issuing draws.
			const auto submit_flora = [&](const SceneState::ShadowPass &p_pass, int64_t p_list) {
				const Callable &callback = p_rb->get_flora_shadow_callback();
				const float zfar = p_pass.split_far > 0.0f ? p_pass.split_far : p_pass.zfar;
				if (flora.accepts_cutout && p_pass.cascade_index > 0) {
					callback.call(p_list, int64_t(fb_format), p_pass.cascade_index, p_pass.rect, p_pass.projection, p_pass.transform, zfar, false);
				} else {
					callback.call(p_list, int64_t(fb_format), p_pass.cascade_index, p_pass.rect, p_pass.projection, p_pass.transform, zfar);
				}
			};
			if (directional_reused) {
				if (has_flora_shadow) {
					for (uint32_t i = pass_idx; i < end; ++i) {
						submit_flora(scene_state.shadow_passes[i], -1);
					}
				}
				pass_idx = end;
				continue;
			}
			shadow_tiles.source_atlas = RID();
			bool partial_dir_batch = p_partial_directional;
			for (uint32_t pi = pass_idx; !partial_dir_batch && pi < end; ++pi) {
				partial_dir_batch = scene_state.shadow_passes[pi].scissor_rect.has_area();
			}
			const bool prep_ext_shadow = p_scene_render_data && p_scene_render_data->reflection_probe.is_null() && p_scene_render_data->get_native_camera_source().is_valid() && render_list[RENDER_LIST_SECONDARY].has_external_surfaces;
			if (prep_ext_shadow) {
				for (uint32_t pi = pass_idx; pi < end; ++pi) {
					const SceneState::ShadowPass &csp = scene_state.shadow_passes[pi];
					if (csp.element_count > 0) {
						RenderListParameters params(render_list[RENDER_LIST_SECONDARY].elements.ptr() + csp.element_from, render_list[RENDER_LIST_SECONDARY].element_info.ptr() + csp.element_from, csp.element_count, csp.flip_cull, csp.pass_mode, csp.rp_uniform_set, scene_shader.default_specialization, false, Vector2(), csp.lod_distance_multiplier, csp.screen_mesh_lod_threshold, 1, csp.element_from);
						params.framebuffer_format = fb_format;
						if (_select_native_pass(params.pass_mode, 1, false, fb_format, 0, params.native_pass)) {
							params.external_prepared_render_data = p_scene_render_data;
							_prepare_external_color(params);
						}
					}
				}
			}
			RD::DrawListID dl = RD::INVALID_ID;
			if (partial_dir_batch) {
				// Coalesce all partial cascade/strip updates into a single 32px TBDR tile-aligned
				// LoadOpLoad render pass and clear exact depth rectangles via ClearAttachments so
				// adjacent cached pixels inside shared hardware tiles are never clobbered.
				Rect2i clear_rects_buf[16];
				LocalVector<Rect2i> clear_rects_heap;
				Rect2i *clear_rects = clear_rects_buf;
				const uint32_t batch_count = end - pass_idx;
				if (batch_count > 16u) {
					clear_rects_heap.resize(batch_count);
					clear_rects = clear_rects_heap.ptr();
				}
				uint32_t clear_count = 0;
				Rect2i union_rect;
				bool has_union = false;
				for (uint32_t pi = pass_idx; pi < end; ++pi) {
					const SceneState::ShadowPass &csp = scene_state.shadow_passes[pi];
					const Rect2i target_rect = csp.scissor_rect.has_area() ? csp.scissor_rect : ((csp.rect.size == Size2i()) ? Rect2i(Point2i(), fb_size) : csp.rect);
					if (!target_rect.has_area()) {
						continue;
					}
					union_rect = has_union ? union_rect.merge(target_rect) : target_rect;
					has_union = true;
					if (csp.clear_depth) {
						clear_rects[clear_count++] = target_rect;
					}
				}
				Rect2i aligned_region;
				if (has_union) {
					const int x0 = MAX(0, union_rect.position.x & ~31);
					const int y0 = MAX(0, union_rect.position.y & ~31);
					const int x1 = MIN(fb_size.x, (union_rect.position.x + union_rect.size.x + 31) & ~31);
					const int y1 = MIN(fb_size.y, (union_rect.position.y + union_rect.size.y + 31) & ~31);
					aligned_region = Rect2i(x0, y0, MAX(0, x1 - x0), MAX(0, y1 - y0));
				}
				dl = rd->draw_list_begin(dir_fb, RD::DRAW_DEFAULT_ALL, Vector<Color>(), 0.0f, 0, aligned_region);
				if (dl != RD::INVALID_ID && clear_count > 0) {
					rd->draw_list_clear_depth_rects(dl, 0.0f, VectorView(clear_rects, clear_count));
				}
			} else {
				dl = rd->draw_list_begin(dir_fb, sp.clear_depth ? RD::DRAW_CLEAR_DEPTH : RD::DRAW_DEFAULT_ALL, Vector<Color>(), 0.0f, 0, Rect2i());
			}
			if (dl == RD::INVALID_ID) {
				directional_cache.invalidate();
				directional_shadow_cache.valid = false;
				pass_idx = end;
				continue;
			}
			while (pass_idx < end) {
				SceneState::ShadowPass &csp = scene_state.shadow_passes[pass_idx];
				const Rect2 cascade_rect = (csp.rect.size == Size2i()) ? Rect2(Vector2(), fb_size) : Rect2(csp.rect);
				rd->draw_list_set_viewport(dl, cascade_rect);
				if (csp.scissor_rect.has_area()) {
					rd->draw_list_enable_scissor(dl, Rect2(Vector2(csp.scissor_rect.position - csp.rect.position), Vector2(csp.scissor_rect.size)));
				} else {
					rd->draw_list_enable_scissor(dl, Rect2(Vector2(), cascade_rect.size)); // Relative to the current viewport.
				}
				if (csp.element_count > 0) {
					RenderListParameters params(render_list[RENDER_LIST_SECONDARY].elements.ptr() + csp.element_from, render_list[RENDER_LIST_SECONDARY].element_info.ptr() + csp.element_from, csp.element_count, csp.flip_cull, csp.pass_mode, csp.rp_uniform_set, scene_shader.default_specialization, false, Vector2(), csp.lod_distance_multiplier, csp.screen_mesh_lod_threshold, 1, csp.element_from);
					params.framebuffer_format = fb_format;
					if (prep_ext_shadow && _select_native_pass(params.pass_mode, 1, false, fb_format, 0, params.native_pass)) {
						params.external_prepared_render_data = p_scene_render_data;
					}
					_render_list(dl, fb_format, &params, 0, params.element_count);
					if (params.incomplete_shadow) {
						directional_cache.invalidate();
						directional_shadow_cache.valid = false;
					}
				}
				if (has_flora_shadow) {
					submit_flora(csp, int64_t(dl));
				}
				pass_idx++;
			}
			rd->draw_list_end();
			continue;
		}
		if (pass_idx < p_directional_count || sp.framebuffer == atlas_fb) {
			directional_shadow_cache.valid = false;
			directional_reused = false;
			shadow_tiles.source_atlas = RID();
		}
		if (sp.pass_mode == PASS_MODE_VOXEL) {
			// Consolidate all 3 voxelization axes sharing the same dummy 128x128 framebuffer into
			// a single render pass with DRAW_IGNORE_COLOR_0 (voxel_dummy is never read).
			const RID voxel_fb = sp.framebuffer;
			const RD::FramebufferFormatID fb_format = rd->framebuffer_get_format(voxel_fb);
			bool has_any = false;
			uint32_t end_idx = pass_idx;
			while (end_idx < scene_state.shadow_passes.size()) {
				const SceneState::ShadowPass &vsp = scene_state.shadow_passes[end_idx];
				if (vsp.pass_mode != PASS_MODE_VOXEL || vsp.framebuffer != voxel_fb) {
					break;
				}
				has_any = has_any || (vsp.element_count > 0);
				end_idx++;
			}
			if (has_any) {
				const RD::DrawListID dl = rd->draw_list_begin(voxel_fb, RD::DRAW_IGNORE_COLOR_0);
				for (uint32_t vi = pass_idx; vi < end_idx; vi++) {
					SceneState::ShadowPass &vsp = scene_state.shadow_passes[vi];
					if (vsp.element_count == 0) {
						continue;
					}
					if (vsp.cascade_index != 1) {
						// X/Z orthographic views cover 32m vertically while the voxel grid spans only 16m (+/-8m -> y in [32, 96)); keep +/-2px guard.
						rd->draw_list_enable_scissor(dl, Rect2(0, 30, 128, 68));
					} else {
						rd->draw_list_disable_scissor(dl);
					}
					RenderListParameters params(render_list[RENDER_LIST_SECONDARY].elements.ptr() + vsp.element_from, render_list[RENDER_LIST_SECONDARY].element_info.ptr() + vsp.element_from, vsp.element_count, vsp.flip_cull, vsp.pass_mode, vsp.rp_uniform_set, scene_shader.default_specialization, false, Vector2(), vsp.lod_distance_multiplier, vsp.screen_mesh_lod_threshold, 1, vsp.element_from);
					params.framebuffer_format = fb_format;
					_render_list(dl, fb_format, &params, 0, params.element_count);
				}
				rd->draw_list_end();
			}
			pass_idx = end_idx;
			continue;
		}
		if (sp.pass_mode == PASS_MODE_RSM) {
			pass_idx++;
			RenderListParameters params(render_list[RENDER_LIST_SECONDARY].elements.ptr() + sp.element_from, render_list[RENDER_LIST_SECONDARY].element_info.ptr() + sp.element_from, sp.element_count, sp.flip_cull, sp.pass_mode, sp.rp_uniform_set, scene_shader.default_specialization, false, Vector2(), sp.lod_distance_multiplier, sp.screen_mesh_lod_threshold, 1, sp.element_from);
			if (p_stamp_timestamps) {
				RENDER_TIMESTAMP("Unified RSM");
			}
			Vector<Color> rsm_clear = { Color(0, 0, 0, 0), Color(0.5f, 0.5f, 0.5f, 0) };
			_render_list_with_draw_list(&params, sp.framebuffer, RD::DRAW_CLEAR_ALL, rsm_clear, 0.0f, 0, sp.rect);
			continue;
		}
		if (!stamped_local_shadows) {
			RENDER_TIMESTAMP("Unified LocalShadows");
			stamped_local_shadows = true;
		}
		// Batch consecutive non-clearing dynamic-overlay local shadow passes sharing the same atlas FB
		// into a single TBDR RenderPass with per-tile viewport + scissor.
		if (!sp.clear_depth) {
			const RID local_fb = sp.framebuffer;
			const RD::FramebufferFormatID fb_format = rd->framebuffer_get_format(local_fb);
			const Size2i fb_size = rd->framebuffer_get_size(local_fb);
			uint32_t end_idx = pass_idx;
			Rect2i union_rect;
			bool has_rect = false;
			bool has_any_elem = false;
			while (end_idx < scene_state.shadow_passes.size()) {
				const SceneState::ShadowPass &lsp = scene_state.shadow_passes[end_idx];
				if (lsp.is_directional || lsp.pass_mode == PASS_MODE_RSM || lsp.pass_mode == PASS_MODE_VOXEL || lsp.clear_depth || lsp.framebuffer != local_fb) {
					break;
				}
				if (lsp.element_count > 0) {
					has_any_elem = true;
					const Rect2i r = (lsp.rect.size == Size2i()) ? Rect2i(Point2i(), fb_size) : lsp.rect;
					union_rect = has_rect ? union_rect.merge(r) : r;
					has_rect = true;
				}
				end_idx++;
			}
			if (has_any_elem) {
				const bool prep_ext_local = p_scene_render_data && p_scene_render_data->reflection_probe.is_null() && p_scene_render_data->get_native_camera_source().is_valid() && render_list[RENDER_LIST_SECONDARY].has_external_surfaces;
				if (prep_ext_local) {
					for (uint32_t li = pass_idx; li < end_idx; li++) {
						const SceneState::ShadowPass &lsp = scene_state.shadow_passes[li];
						if (lsp.element_count == 0) {
							continue;
						}
						RenderListParameters params(render_list[RENDER_LIST_SECONDARY].elements.ptr() + lsp.element_from, render_list[RENDER_LIST_SECONDARY].element_info.ptr() + lsp.element_from, lsp.element_count, lsp.flip_cull, lsp.pass_mode, lsp.rp_uniform_set, scene_shader.default_specialization, false, Vector2(), lsp.lod_distance_multiplier, lsp.screen_mesh_lod_threshold, 1, lsp.element_from);
						params.framebuffer_format = fb_format;
						if (_select_native_pass(params.pass_mode, 1, false, fb_format, 0, params.native_pass)) {
							params.external_prepared_render_data = p_scene_render_data;
							_prepare_external_color(params);
						}
					}
				}
				const RD::DrawListID dl = rd->draw_list_begin(local_fb, RD::DRAW_DEFAULT_ALL, Vector<Color>(), 0.0f, 0, union_rect);
				for (uint32_t li = pass_idx; li < end_idx; li++) {
					SceneState::ShadowPass &lsp = scene_state.shadow_passes[li];
					if (lsp.element_count == 0) {
						continue;
					}
					const Rect2 tile_rect = (lsp.rect.size == Size2i()) ? Rect2(Vector2(), fb_size) : Rect2(lsp.rect);
					rd->draw_list_set_viewport(dl, tile_rect);
					rd->draw_list_enable_scissor(dl, Rect2(Vector2(), tile_rect.size));
					RenderListParameters params(render_list[RENDER_LIST_SECONDARY].elements.ptr() + lsp.element_from, render_list[RENDER_LIST_SECONDARY].element_info.ptr() + lsp.element_from, lsp.element_count, lsp.flip_cull, lsp.pass_mode, lsp.rp_uniform_set, scene_shader.default_specialization, false, Vector2(), lsp.lod_distance_multiplier, lsp.screen_mesh_lod_threshold, 1, lsp.element_from);
					params.framebuffer_format = fb_format;
					if (prep_ext_local && _select_native_pass(params.pass_mode, 1, false, fb_format, 0, params.native_pass)) {
						params.external_prepared_render_data = p_scene_render_data;
					}
					_render_list(dl, fb_format, &params, 0, params.element_count);
				}
				rd->draw_list_end();
			}
			pass_idx = end_idx;
			continue;
		}
		pass_idx++;
		RenderListParameters params(render_list[RENDER_LIST_SECONDARY].elements.ptr() + sp.element_from, render_list[RENDER_LIST_SECONDARY].element_info.ptr() + sp.element_from, sp.element_count, sp.flip_cull, sp.pass_mode, sp.rp_uniform_set, scene_shader.default_specialization, false, Vector2(), sp.lod_distance_multiplier, sp.screen_mesh_lod_threshold, 1, sp.element_from);
		if (sp.dp_render_area.has_area()) {
			params.framebuffer_format = rd->framebuffer_get_format(sp.framebuffer);
			if (p_scene_render_data && p_scene_render_data->reflection_probe.is_null() && p_scene_render_data->get_native_camera_source().is_valid() && render_list[RENDER_LIST_SECONDARY].has_external_surfaces) {
				if (_select_native_pass(params.pass_mode, 1, false, params.framebuffer_format, 0, params.native_pass)) {
					params.external_prepared_render_data = p_scene_render_data;
					_prepare_external_color(params);
				}
			}
			const RD::DrawListID dl = rd->draw_list_begin(sp.framebuffer, RD::DRAW_CLEAR_DEPTH, Vector<Color>(), 0.0f, 0, sp.dp_render_area);
			rd->draw_list_set_viewport(dl, sp.rect);
			rd->draw_list_disable_scissor(dl);
			_render_list(dl, params.framebuffer_format, &params, 0, params.element_count);
			rd->draw_list_end();
		} else {
			_render_list_with_draw_list(&params, sp.framebuffer, sp.clear_depth ? RD::DRAW_CLEAR_DEPTH : RD::DRAW_DEFAULT_ALL, Vector<Color>(), 0.0f, 0, sp.rect, (p_scene_render_data && p_scene_render_data->reflection_probe.is_null()) ? p_scene_render_data : nullptr);
		}
	}

	if (has_flora_shadow) {
		p_rb->get_flora_shadow_callback().call(int64_t(-1), int64_t(0), int32_t(-1), Rect2i(), Projection(), Transform3D(), 0.0);
	}
	return directional_reused;
}
