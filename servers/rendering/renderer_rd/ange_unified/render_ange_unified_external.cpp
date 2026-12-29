/**************************************************************************/
/*  render_ange_unified_external.cpp                                      */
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

#include "servers/rendering/renderer_rd/ange_unified/render_ange_unified.h"
#include "servers/rendering/renderer_rd/effects/copy_effects.h"
#include "servers/rendering/renderer_rd/storage_rd/light_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/mesh_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/particles_collision_scene_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/particles_decal_bridge_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/particles_mesh_light_sort_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/particles_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/texture_storage.h"

#include <atomic>

using namespace RendererSceneRenderImplementation;

bool RenderAngeUnified::_select_native_pass(PassMode p_pass_mode, uint32_t p_view_count, bool p_defer_opaque_fog, RD::FramebufferFormatID p_framebuffer_format, uint32_t p_subpass, NativePassSelection &r_selection, bool p_write_reactive) {
	NativePassSelection selected;
	selected.pass_mode = p_pass_mode;
	selected.framebuffer_format = p_framebuffer_format;
	selected.subpass = p_subpass;

	switch (p_pass_mode) {
		case PASS_MODE_COLOR:
		case PASS_MODE_COLOR_TRANSPARENT: {
			if (p_write_reactive) {
				selected.version = p_view_count > 1 ? SceneShaderAngeUnified::SHADER_VERSION_REACTIVE_MULTIVIEW : SceneShaderAngeUnified::SHADER_VERSION_REACTIVE;
				selected.lightmap_version = p_view_count > 1 ? SceneShaderAngeUnified::SHADER_VERSION_REACTIVE_LIGHTMAP_MULTIVIEW : SceneShaderAngeUnified::SHADER_VERSION_REACTIVE_LIGHTMAP;
			} else if (p_defer_opaque_fog && p_pass_mode == PASS_MODE_COLOR) {
				selected.version = p_view_count > 1 ? SceneShaderAngeUnified::SHADER_VERSION_COLOR_FOG_MASK_MULTIVIEW : SceneShaderAngeUnified::SHADER_VERSION_COLOR_FOG_MASK;
				selected.lightmap_version = p_view_count > 1 ? SceneShaderAngeUnified::SHADER_VERSION_LIGHTMAP_FOG_MASK_MULTIVIEW : SceneShaderAngeUnified::SHADER_VERSION_LIGHTMAP_FOG_MASK;
			} else {
				selected.version = p_view_count > 1 ? SceneShaderAngeUnified::SHADER_VERSION_COLOR_PASS_MULTIVIEW : SceneShaderAngeUnified::SHADER_VERSION_COLOR_PASS;
				selected.lightmap_version = p_view_count > 1 ? SceneShaderAngeUnified::SHADER_VERSION_LIGHTMAP_COLOR_PASS_MULTIVIEW : SceneShaderAngeUnified::SHADER_VERSION_LIGHTMAP_COLOR_PASS;
			}
		} break;
		case PASS_MODE_SEPARATE_TRANSLUCENCY: {
			selected.version = p_view_count > 1 ? SceneShaderAngeUnified::SHADER_VERSION_SEPARATE_TRANSLUCENCY_MULTIVIEW : SceneShaderAngeUnified::SHADER_VERSION_SEPARATE_TRANSLUCENCY;
			selected.lightmap_version = p_view_count > 1 ? SceneShaderAngeUnified::SHADER_VERSION_SEPARATE_TRANSLUCENCY_LIGHTMAP_MULTIVIEW : SceneShaderAngeUnified::SHADER_VERSION_SEPARATE_TRANSLUCENCY_LIGHTMAP;
		} break;
		case PASS_MODE_SHADOW: {
			selected.version = p_view_count > 1 ? SceneShaderAngeUnified::SHADER_VERSION_SHADOW_PASS_MULTIVIEW : SceneShaderAngeUnified::SHADER_VERSION_SHADOW_PASS;
			selected.lightmap_version = selected.version;
		} break;
		case PASS_MODE_SHADOW_DP: {
			if (p_view_count > 1) {
				return false;
			}
			selected.version = SceneShaderAngeUnified::SHADER_VERSION_SHADOW_PASS_DP;
			selected.lightmap_version = selected.version;
		} break;
		case PASS_MODE_DEPTH_MATERIAL: {
			if (p_view_count > 1) {
				return false;
			}
			selected.version = SceneShaderAngeUnified::SHADER_VERSION_DEPTH_PASS_WITH_MATERIAL;
			selected.lightmap_version = selected.version;
		} break;
		case PASS_MODE_MOTION_VECTORS: {
			selected.version = p_view_count > 1 ? SceneShaderAngeUnified::SHADER_VERSION_MOTION_VECTORS_MULTIVIEW : SceneShaderAngeUnified::SHADER_VERSION_MOTION_VECTORS;
			selected.lightmap_version = selected.version;
		} break;
		default:
			return false;
	}

	r_selection = selected;
	return true;
}

bool RenderAngeUnified::_select_native_surface_pipeline(const RenderListParameters &p_params, uint32_t p_element,
		const NativeSurfacePipelineOverride &p_override, NativeSurfacePipelineSelection &r_selection) {
	const GeometryInstanceSurfaceDataCache *surf = p_params.elements[p_element];
	const GeometryInstanceAngeUnified *inst = surf->owner;
	if (inst->instance_count == 0 && surf->external_surface.get_profile() != RendererRD::ExternalOutputConfig::INDEXED_144) {
		return false;
	}
	const bool allow_override = surf->external_surface_index == UINT32_MAX && p_override.shader;
	const bool shadow_pass = p_params.native_pass.pass_mode == PASS_MODE_SHADOW || p_params.native_pass.pass_mode == PASS_MODE_SHADOW_DP;
	NativeSurfacePipelineSelection selected;
	auto &specialization = selected.base_key.shader_specialization;
	specialization = p_params.base_specialization;
	specialization.multimesh = bool(inst->flags_cache & INSTANCE_DATA_FLAG_MULTIMESH);
	specialization.multimesh_format_2d = bool(inst->flags_cache & INSTANCE_DATA_FLAG_MULTIMESH_FORMAT_2D);
	specialization.multimesh_has_color = bool(inst->flags_cache & INSTANCE_DATA_FLAG_MULTIMESH_HAS_COLOR);
	specialization.multimesh_has_custom_data = bool(inst->flags_cache & INSTANCE_DATA_FLAG_MULTIMESH_HAS_CUSTOM_DATA);
	if (shadow_pass) {
		selected.material_uniform_set = surf->material_uniform_set_shadow;
		selected.shader = surf->shader_shadow;
		selected.mesh_surface = surf->surface_shadow;
	} else {
		specialization.use_light_projector = inst->use_projector;
		specialization.use_light_soft_shadows = inst->use_soft_shadow;
		const RenderElementInfo &elem_info = p_params.element_info[p_element];
		specialization.omni_lights = elem_info.omni_lights;
		specialization.spot_lights = elem_info.spot_lights;
		specialization.area_lights = elem_info.area_lights;
		specialization.reflection_probes = p_params.allow_reflection_probes ? SceneShaderAngeUnified::shader_count_for(inst->reflection_probe_count) : SceneShaderAngeUnified::SHADER_COUNT_NONE;
		const bool allow_decals = !(inst->data && inst->data->base_type == RSE::INSTANCE_PARTICLES);
		specialization.decals = allow_decals && ((inst->decals_count > 0) || (elem_info.has_decals != 0));
		selected.material_uniform_set = allow_override ? p_override.material_uniform_set : surf->material_uniform_set;
		selected.shader = allow_override ? p_override.shader : surf->shader;
		selected.used_material = allow_override ? nullptr : surf->material;
		selected.mesh_surface = surf->surface;
	}
	if (p_params.native_pass.pass_mode == PASS_MODE_DEPTH_MATERIAL || (shadow_pass && (surf->flags & GeometryInstanceSurfaceDataCache::FLAG_USES_DOUBLE_SIDED_SHADOWS))) {
		selected.cull_variant = SceneShaderAngeUnified::ShaderData::CULL_VARIANT_DOUBLE_SIDED;
	} else {
		const bool mirror = inst->mirror != p_params.reverse_cull;
		selected.cull_variant = mirror ? SceneShaderAngeUnified::ShaderData::CULL_VARIANT_REVERSED : SceneShaderAngeUnified::ShaderData::CULL_VARIANT_NORMAL;
	}
	selected.base_key.primitive_type = surf->primitive;
	selected.base_key.version = p_params.native_pass.version_for_surface(p_params.element_info[p_element].uses_lightmap);
	selected.base_key.framebuffer_format_id = p_params.native_pass.framebuffer_format;
	selected.base_key.wireframe = p_params.force_wireframe;
	selected.base_key.render_pass = p_params.native_pass.subpass;
	selected.base_key.forward_features = p_params.forward_features;
	selected.base_key.ubershader = false;
	r_selection = selected;
	return true;
}

RendererRD::ExternalPacketPipelineRequest RenderAngeUnified::_external_pipeline_request(const RenderListParameters &p_params,
		const GeometryInstanceSurfaceDataCache &p_surface, const NativeSurfacePipelineSelection &p_selection) {
	RendererRD::ExternalPacketPipelineRequest external_request;
	external_request.backend = RendererRD::ExternalPacketPipelineRequest::Backend::ANGE_UNIFIED;
	external_request.framebuffer_format = p_selection.base_key.framebuffer_format_id;
	external_request.version = p_selection.base_key.version;
	external_request.color_flags = SceneShaderAngeUnified::EXTERNAL_COLOR_FLAG_UBERSHADER;
	if (p_params.half_res_alpha && p_surface.shader &&
			p_surface.shader->blend_mode == SceneShaderAngeUnified::ShaderData::BLEND_MODE_ADD) {
		external_request.color_flags |= SceneShaderAngeUnified::EXTERNAL_COLOR_FLAG_HALF_RES_ADD_ZERO_ALPHA;
	}
	external_request.subpass = p_selection.base_key.render_pass;
	external_request.view_count = p_params.view_count;
	external_request.wireframe = p_params.force_wireframe;
	external_request.reverse_cull = p_params.reverse_cull;
	external_request.double_sided_shadow = (p_surface.flags & GeometryInstanceSurfaceDataCache::FLAG_USES_DOUBLE_SIDED_SHADOWS) != 0;
	switch (p_params.native_pass.pass_mode) {
		case PASS_MODE_COLOR:
			external_request.pass = RendererRD::ExternalPacketPass::OPAQUE;
			break;
		case PASS_MODE_COLOR_TRANSPARENT:
		case PASS_MODE_SEPARATE_TRANSLUCENCY:
			external_request.pass = RendererRD::ExternalPacketPass::TRANSPARENT;
			break;
		case PASS_MODE_SHADOW:
		case PASS_MODE_SHADOW_DP:
			external_request.pass = RendererRD::ExternalPacketPass::SHADOW;
			break;
		case PASS_MODE_MOTION_VECTORS:
			external_request.pass = RendererRD::ExternalPacketPass::MOTION;
			break;
		default:
			external_request.pass = RendererRD::ExternalPacketPass::DEPTH;
	}
	external_request.specialization[0] = 0;
	external_request.specialization[1] = 0;
	external_request.specialization[2] = 0;
	return external_request;
}

void RenderAngeUnified::_prepare_external_color(const RenderListParameters &p_params) {
	bool any_list_has_external = false;
	for (int rl = 0; rl < RENDER_LIST_MAX; ++rl) {
		if (render_list[rl].has_external_surfaces) {
			any_list_has_external = true;
			break;
		}
	}
	if (likely(!any_list_has_external)) {
		return;
	}
	const bool shadow = p_params.native_pass.pass_mode == PASS_MODE_SHADOW ||
			p_params.native_pass.pass_mode == PASS_MODE_SHADOW_DP;
	const bool transparent = p_params.native_pass.pass_mode == PASS_MODE_COLOR_TRANSPARENT ||
			p_params.native_pass.pass_mode == PASS_MODE_SEPARATE_TRANSLUCENCY;
	const bool motion = p_params.native_pass.pass_mode == PASS_MODE_MOTION_VECTORS;
	const uint32_t pass = shadow
			? RendererRD::ExternalOutputConfig::PASS_SHADOW
			: (transparent ? RendererRD::ExternalOutputConfig::PASS_TRANSPARENT : RendererRD::ExternalOutputConfig::PASS_OPAQUE);
	const uint32_t surface_flag = shadow
			? GeometryInstanceSurfaceDataCache::FLAG_PASS_SHADOW
			: (transparent ? GeometryInstanceSurfaceDataCache::FLAG_PASS_ALPHA : GeometryInstanceSurfaceDataCache::FLAG_PASS_OPAQUE);
	auto *particles_storage = RendererRD::ParticlesStorage::get_singleton();

	prepared_external_pre_draw_items.clear();
	for (int i = 0; i < p_params.element_count; i++) {
		const auto &element = *p_params.elements[i];
		const auto &surface = element.external_surface;
		if (element.external_surface_index == UINT32_MAX || surface.is_empty() ||
				!(surface.get_pass_mask() & pass) || !(element.flags & surface_flag) ||
				(motion && surface.get_motion() != RendererRD::ExternalOutputConfig::REQUIRED)) {
			continue;
		}
		NativeSurfacePipelineSelection selected;
		if (!_select_native_surface_pipeline(p_params, i, {}, selected) || !selected.mesh_surface || !selected.shader) {
			continue;
		}
		const auto request = _external_pipeline_request(p_params, element, selected);
		const bool use_ubershader = (request.color_flags & SceneShaderAngeUnified::EXTERNAL_COLOR_FLAG_UBERSHADER) != 0;
		const bool indexed144 = surface.get_profile() == RendererRD::ExternalOutputConfig::INDEXED_144;
		const bool instance192 = RendererRD::ExternalOutputConfig::is_instance_profile(surface.get_profile());
		bool shader_ready = true;
		if (indexed144 || (instance192 && selected.shader->instance192_shader_supported())) {
			const auto version = selected.base_key.version;
			selected.shader->poll_completed_shader_groups();
			RID native_shader;
			uint64_t input_mask = 0;
			const Error ready = selected.shader->get_native_shader_if_ready(version, use_ubershader, indexed144, instance192, native_shader, input_mask);
			if (ready == ERR_UNAVAILABLE || ready == ERR_BUSY) {
				RendererRD::ExternalPacketViewLease view;
				if (particles_storage->particles_external_view_acquire(surface, p_params.external_prepared_render_data, view) == OK) {
					if (particles_storage->particles_external_view_can_prepare_shader(view)) {
						// Kick async WorkerThreadPool compilation without stalling RenderThread;
						// leave shader_ready = false so the surface draws cleanly once ready.
						selected.shader->kick_shader_variant(version, use_ubershader, indexed144, instance192);
					}
					ERR_FAIL_COND(view.release_checked() != OK);
				}
			}
			shader_ready = (ready == OK);
		}
		prepared_external_pre_draw_items.push_back({ i, selected, request, shader_ready });
	}

	if (prepared_external_pre_draw_items.is_empty()) {
		return;
	}

	const bool has_pending_uploads = RD::get_singleton()->has_pending_material_transfer_uploads();

	for (const PreparedExternalPreDrawItem &item : prepared_external_pre_draw_items) {
		if (!item.shader_ready) {
			continue;
		}
		const auto &element = *p_params.elements[item.element_index];
		const auto &surface = element.external_surface;
		if (has_pending_uploads && item.selected.material_uniform_set.is_valid() &&
				!RD::get_singleton()->settle_material_transfer_worker_uploads(item.selected.material_uniform_set)) {
			continue;
		}
		RendererRD::ExternalPacketViewLease view;
		if (particles_storage->particles_external_view_acquire(surface, p_params.external_prepared_render_data, view) != OK) {
			continue;
		}
		const RendererRD::ExternalPipelinePreparation *preparation = nullptr;
		const Error prep_err = external_pipeline_prepare_for_view(surface, view, item.request, preparation, true);
		if (prep_err != OK && prep_err != ERR_BUSY) {
			static std::atomic<uint64_t> external_prep_err_count{ 0 };
			const uint64_t count = external_prep_err_count.fetch_add(1, std::memory_order_relaxed) + 1;
			if (count <= 4 || (count & (count - 1)) == 0) {
				const char *site = (preparation && preparation->prep_fail_site)
						? preparation->prep_fail_site
						: particles_storage->get_last_external_prepare_fail_site();
				const int reused = preparation ? int(preparation->last_call_reused) : 0;
				const int row_state = preparation ? int(preparation->tuple_state) : -1;
				WARN_PRINT(vformat("AngeUnified: external_pipeline_prepare_for_view failed (err=%d, count=%d, site=%s, profile=%d, pass=%d, reused=%d, row_state=%d).",
						int(prep_err), int64_t(count), site ? site : "unknown", int(view.get_profile()), int(item.request.pass), reused, row_state));
			}
		}
		ERR_FAIL_COND(view.release_checked() != OK);
	}
	prepared_external_pre_draw_items.clear();
}

RenderAngeUnified::GeometryInstanceSurfaceDataCache *RenderAngeUnified::_collect_generated_slot_surfaces(GeometryInstanceAngeUnified *p_instance, const RenderDataRD &p_render_data,
		LocalVector<GeometryInstanceSurfaceDataCache *> &r_surfaces, bool p_allow_adopted_replay, bool p_defer_transparent_replay) {
	auto *particles = RendererRD::ParticlesStorage::get_singleton();
	uint32_t slot = UINT32_MAX, count = 0;
	if (particles->particles_external_generated_surfaces_for_view(p_instance->data->base, p_render_data, slot, count, p_allow_adopted_replay, p_defer_transparent_replay) != OK) {
		return nullptr;
	}
	auto *materials = RendererRD::MaterialStorage::get_singleton();
	for (uint32_t i = 0; i < count; ++i) {
		RendererRD::ExternalSurfaceSelection selected;
		if (particles->particles_external_slot_surface_acquire(p_instance->data->base, slot, i, selected) != OK) {
			continue;
		}
		RendererRD::MaterialStorage::MaterialData *data = nullptr;
		const Error observed = materials->material_get_native_preparation_data(selected.material_selection, selected.material_generation, data);
		auto *material = static_cast<SceneShaderAngeUnified::MaterialData *>(data);
		if (observed != OK || !data || data->get_native_recipe_backend() != 3 || !material->shader_data ||
				!material->shader_data->version.is_valid() || !selected.geometry_source || !selected.geometry_source->get_retained_surface()) {
			const Error returned = particles->particles_external_surface_release(selected);
			CRASH_COND(returned != OK);
			continue;
		}
		_geometry_instance_add_surface_with_material(p_instance, i, material, selected.material_selection.get_local_index(), 0, RID(), &selected);
		r_surfaces.push_back(p_instance->surface_caches);
	}
	auto *surfaces = p_instance->surface_caches;
	p_instance->surface_caches = nullptr;
	return surfaces;
}

void RenderAngeUnified::_append_late_generated_alpha_surfaces(const RenderDataRD *p_render_data, LocalVector<GeometryInstanceSurfaceDataCache *> &r_generated_surfaces) {
	if (!p_render_data || !p_render_data->instances || !p_render_data->scene_data || p_render_data->reflection_probe.is_valid()) {
		return;
	}
	RendererRD::ParticlesStorage *ps = RendererRD::ParticlesStorage::get_singleton();
	if (likely(!ps || !ps->has_active_external_outputs())) {
		return;
	}
	const float z_max = p_render_data->scene_data->cam_projection.get_z_far() - p_render_data->scene_data->cam_projection.get_z_near();
#ifdef DEBUG_ENABLED
	const bool force_alpha = unlikely(get_debug_draw_mode() == RSE::VIEWPORT_DEBUG_DRAW_OVERDRAW);
#else
	const bool force_alpha = false;
#endif
	bool appended = false;
	bool appended_after_dof = false;
	const uint32_t existing_generated = r_generated_surfaces.size();
	for (uint32_t i = 0; i < p_render_data->instances->size(); ++i) {
		GeometryInstanceAngeUnified *inst = static_cast<GeometryInstanceAngeUnified *>((*p_render_data->instances)[i]);
		if (!inst || inst->surface_caches || !inst->data || inst->data->base_type != RSE::INSTANCE_PARTICLES) {
			continue;
		}
		bool already_collected = false;
		for (uint32_t g = 0; g < existing_generated; ++g) {
			if (r_generated_surfaces[g] && r_generated_surfaces[g]->owner == inst) {
				already_collected = true;
				break;
			}
		}
		if (already_collected) {
			continue;
		}
		GeometryInstanceSurfaceDataCache *surf = _collect_generated_slot_surfaces(inst, *p_render_data, r_generated_surfaces, true);
		if (!surf) {
			continue;
		}
		const uint32_t depth_layer = z_max > 0.0f ? uint32_t(CLAMP(int(inst->depth * 16.0f / z_max), 0, 15)) : 0u;
		const bool uses_lightmap = (inst->flags_cache & (INSTANCE_DATA_FLAG_USE_LIGHTMAP | INSTANCE_DATA_FLAG_USE_LIGHTMAP_CAPTURE)) != 0;
		while (surf) {
			if (!RenderDataRD::admission_succeeded(p_render_data->admit_surface_status(surf->material_generation))) {
				surf = surf->next;
				continue;
			}
			surf->sort.uses_lightmap = uses_lightmap ? 1 : 0;
			surf->sort.lod_index = 0;
			surf->sort.depth_layer = depth_layer;
			const bool uses_stencil = (surf->flags & GeometryInstanceSurfaceDataCache::FLAG_USES_STENCIL) != 0;
			const uint8_t postfx_stage = surf->material ? surf->material->postfx_translucency_stage : 0;
			const bool explicit_after_dof = !force_alpha && p_render_data->reflection_probe.is_null() &&
					postfx_stage == 2 &&
					!(surf->flags & GeometryInstanceSurfaceDataCache::FLAG_USES_SCREEN_TEXTURE) &&
					surf->shader->blend_mode != SceneShaderAngeUnified::ShaderData::BLEND_MODE_MUL &&
					surf->shader->blend_mode != SceneShaderAngeUnified::ShaderData::BLEND_MODE_SUB;
			if (explicit_after_dof) {
				scene_state.has_sep_trans_stencil |= uses_stencil;
				render_list[RENDER_LIST_ALPHA_AFTER_DOF].add_element(surf);
				appended_after_dof = true;
			} else if (force_alpha || (surf->flags & GeometryInstanceSurfaceDataCache::FLAG_PASS_ALPHA)) {
				scene_state.has_alpha_stencil |= uses_stencil;
				render_list[RENDER_LIST_ALPHA].add_element(surf);
				scene_state.has_depth_writing_alpha |= surf->shader->writes_color_depth();
				appended = true;
			}
			surf = surf->next;
		}
	}
	if (appended) {
		auto &alpha_list = render_list[RENDER_LIST_ALPHA];
		// Preserve any leading single_layer_water prefix [0, water_prefix) partitioned earlier in _render_scene().
		uint32_t water_prefix = 0u;
		while (water_prefix < alpha_list.elements.size() &&
				alpha_list.elements[water_prefix]->shader &&
				alpha_list.elements[water_prefix]->shader->single_layer_water) {
			++water_prefix;
		}
		if (alpha_list.elements.size() - water_prefix > 1u) {
			SortArray<GeometryInstanceSurfaceDataCache *, RenderList::SortByReverseDepthAndPriority> sorter;
			sorter.sort(alpha_list.elements.ptr() + water_prefix, alpha_list.elements.size() - water_prefix);
		}
		auto is_commutative_additive_external = [](const GeometryInstanceSurfaceDataCache *p_el) -> bool {
			if (!p_el || p_el->external_surface_index == UINT32_MAX || !p_el->shader) {
				return false;
			}
			if (p_el->shader->blend_mode != SceneShaderAngeUnified::ShaderData::BLEND_MODE_ADD) {
				return false;
			}
			if (p_el->shader->depth_draw == SceneShaderAngeUnified::ShaderData::DEPTH_DRAW_ALWAYS ||
					p_el->shader->uses_screen_texture ||
					p_el->shader->stencil_enabled ||
					(p_el->flags & (GeometryInstanceSurfaceDataCache::FLAG_USES_SCREEN_TEXTURE | GeometryInstanceSurfaceDataCache::FLAG_USES_STENCIL))) {
				return false;
			}
			return true;
		};
		const uint32_t alpha_count = alpha_list.has_external_surfaces ? alpha_list.elements.size() : 0u;
		uint32_t run_start = water_prefix;
		while (run_start < alpha_count) {
			const GeometryInstanceSurfaceDataCache *first = alpha_list.elements[run_start];
			if (!is_commutative_additive_external(first)) {
				++run_start;
				continue;
			}
			const uint64_t run_priority = first->sort.priority;
			const bool run_half_res = _is_half_res_alpha_surface(first);
			uint32_t run_end = run_start + 1u;
			while (run_end < alpha_count) {
				const GeometryInstanceSurfaceDataCache *cand = alpha_list.elements[run_end];
				if (!is_commutative_additive_external(cand) ||
						cand->sort.priority != run_priority ||
						_is_half_res_alpha_surface(cand) != run_half_res) {
					break;
				}
				++run_end;
			}
			if (run_end - run_start > 1u) {
				alpha_list.sort_by_key_range(run_start, run_end - run_start);
			}
			run_start = run_end;
		}
		_fill_instance_data(RENDER_LIST_ALPHA);
	}
	if (appended_after_dof) {
		render_list[RENDER_LIST_ALPHA_AFTER_DOF].sort_by_reverse_depth_and_priority();
		_fill_instance_data(RENDER_LIST_ALPHA_AFTER_DOF);
	}
}

Error RenderAngeUnified::external_pipeline_prepare(const RendererRD::ExternalSurfaceSelection &p_surface, RendererRD::ExternalPipelinePreparation &r_preparation) {
	using namespace RendererRD;
	auto *rd = RD::get_singleton();
	if (!rd || !rd->native_immutable_is_render_thread()) {
		return ERR_UNAUTHORIZED;
	}
	auto fail = [&](const char *p_stage, Error p_error) {
		r_preparation.last_error = p_error;
		if (p_error != OK && !r_preparation.prep_fail_site) {
			r_preparation.prep_fail_site = p_stage;
		}
		return p_error;
	};
	if (!r_preparation.owner || r_preparation.owner != p_surface.owner || r_preparation.source_sealed ||
			!r_preparation.serial || r_preparation.generation != p_surface.generation || !r_preparation.max_resources ||
			!r_preparation.pipeline_pin || !r_preparation.pipeline_owned_group || !r_preparation.pipeline_original_root ||
			!p_surface.geometry_source || !p_surface.geometry_source->is_valid()) {
		return fail("preparation_input", ERR_UNCONFIGURED);
	}
	if (r_preparation.created_pipeline.is_valid() || r_preparation.material.is_active() ||
			r_preparation.geometry[0].is_active() || r_preparation.geometry[1].is_active()) {
		return fail("preparation_reentry", ERR_ALREADY_IN_USE);
	}
	const Error prefix_ready = r_preparation._pipeline_preflight();
	if (prefix_ready != OK) {
		return fail("original_prefix", prefix_ready);
	}
	const ExternalPacketPipelineRequest &request = r_preparation.selection;
	if (request.backend != ExternalPacketPipelineRequest::Backend::ANGE_UNIFIED || request.view_count != 1 ||
			request.version >= SceneShaderAngeUnified::SHADER_VERSION_MAX ||
			p_surface.primitive >= RSE::PRIMITIVE_MAX) {
		return fail("selection_input", ERR_INVALID_PARAMETER);
	}
	auto *storage = MaterialStorage::get_singleton();
	MaterialStorage::MaterialData *original = nullptr;
	const Error selected = storage->material_get_native_preparation_data(p_surface.material_selection, p_surface.material_generation, original);
	if (selected != OK) {
		return fail("material_lookup", selected);
	}
	if (!original || original->get_native_recipe_backend() != 3) {
		return fail("material_backend", ERR_UNAVAILABLE);
	}
	auto *material = static_cast<SceneShaderAngeUnified::MaterialData *>(original);
	auto *shader = material->shader_data;
	const bool instance64 = p_surface.profile == ExternalOutputConfig::INSTANCE_64;
	const bool instance192 = ExternalOutputConfig::is_instance_profile(p_surface.profile);
	const bool indexed144 = p_surface.profile == ExternalOutputConfig::INDEXED_144;
	const bool checked_geometry = instance192 || (indexed144 && r_preparation.source_geometry);
	if (checked_geometry && (!r_preparation.source_geometry || p_surface.geometry_source != r_preparation.source_geometry || p_surface.material_selection != r_preparation.source_material || p_surface.material_generation != r_preparation.source_material_generation || !r_preparation.source_geometry->metadata_matches(p_surface.primitive, p_surface.surface_format, p_surface.surface_aabb, p_surface.surface_uv_scale))) {
		return fail("geometry_source_match", ERR_INVALID_DATA);
	}
	const auto *geometry_source = checked_geometry ? r_preparation.source_geometry : p_surface.geometry_source;
	if ((!instance192 && !indexed144) || indexed144 != p_surface.geometry_source->is_external() || !shader ||
			(instance192 && !shader->instance192_shader_supported()) || shader->uses_point_size || shader->uses_particle_trails) {
		return fail("shader_support", ERR_UNAVAILABLE);
	}
	ExternalMaterialPassClassification classification;
	classification.transparent = shader->uses_alpha_pass();
	classification.opaque = !classification.transparent;
	classification.depth = classification.opaque || shader->uses_depth_in_alpha_pass();
	classification.shadow = classification.depth;
	classification.subsurface = shader->uses_sss;
	classification.screen_texture = shader->uses_screen_texture;
	classification.depth_texture = shader->uses_depth_texture;
	classification.normal_texture = shader->uses_normal_texture;
	classification.stencil = shader->stencil_enabled;
	classification.uses_time = shader->uses_time;
	classification.motion = shader->is_animated();
	classification.double_sided_shadow = request.double_sided_shadow;
	bool eligible = false;
	switch (request.pass) {
		case ExternalPacketPass::OPAQUE:
			eligible = classification.opaque && (p_surface.pass_mask & ExternalOutputConfig::PASS_OPAQUE);
			break;
		case ExternalPacketPass::TRANSPARENT:
			eligible = classification.transparent && (p_surface.pass_mask & ExternalOutputConfig::PASS_TRANSPARENT);
			break;
		case ExternalPacketPass::DEPTH:
			eligible = classification.depth && (p_surface.pass_mask & ExternalOutputConfig::PASS_DEPTH);
			break;
		case ExternalPacketPass::SHADOW:
			eligible = classification.shadow && (p_surface.pass_mask & ExternalOutputConfig::PASS_SHADOW);
			break;
		case ExternalPacketPass::PROBE:
			eligible = (p_surface.pass_mask & ExternalOutputConfig::PASS_PROBE);
			break;
		case ExternalPacketPass::MOTION:
			eligible = classification.opaque && (p_surface.pass_mask & ExternalOutputConfig::PASS_OPAQUE) && p_surface.motion == ExternalOutputConfig::REQUIRED;
			break;
	}
	if (!eligible) {
		return fail("pass_eligibility", ERR_UNAVAILABLE);
	}
	SceneShaderAngeUnified::ShaderData::PipelineKey key = {};
	const Error keyed = shader->get_external_pipeline_key(request, p_surface.primitive, instance192, indexed144, classification.transparent, key, instance64);
	if (keyed != OK) {
		return fail("pipeline_key", keyed);
	}
	RID native_shader;
	uint64_t input_mask = 0;
	Error error = shader->get_native_shader_if_ready(key.version, key.ubershader, indexed144, instance192, native_shader, input_mask);
	if (error != OK) {
		return fail("native_shader", error);
	}
	SceneShaderAngeUnified::ShaderData::NativePipelineValuePlan observed;
	MaterialStorage::NativeMaterialFuturePipelinePlan material_observed;
	if (checked_geometry) {
		MeshStorage::mesh_surface_settle_completed_fallback_uploads(*geometry_source, input_mask);
		error = shader->get_external_pipeline_value_plan(request, p_surface.primitive, instance192, indexed144, native_shader, *geometry_source, observed, false, instance64);
		if (error != OK) {
			return fail("value_plan", error);
		}
		if (observed.native_shader != native_shader || observed.input_mask != input_mask ||
				observed.key.version != key.version || observed.key.framebuffer_format_id != key.framebuffer_format_id ||
				observed.key.primitive_type != key.primitive_type || observed.key.cull_mode != key.cull_mode ||
				observed.key.wireframe != key.wireframe || observed.key.ubershader != key.ubershader ||
				observed.key.instance192 != key.instance192 || observed.key.instance64 != key.instance64 || observed.key.indexed144 != key.indexed144 ||
				observed.key.half_res_add_zero_alpha != key.half_res_add_zero_alpha ||
				observed.key.water_depth_write != key.water_depth_write ||
				observed.key.forward_features != key.forward_features ||
				observed.key.shader_specialization.packed_0 != key.shader_specialization.packed_0 ||
				observed.key.shader_specialization.packed_1 != key.shader_specialization.packed_1 ||
				memcmp(&observed.key.shader_specialization.packed_2, &key.shader_specialization.packed_2, sizeof(key.shader_specialization.packed_2)) != 0 ||
				observed.key.render_pass != key.render_pass) {
			return fail("value_plan_match", ERR_INVALID_DATA);
		}
		error = r_preparation._prospective_admission(observed.native_shader, observed.input_mask, observed.geometry, material->uniform_set,
				observed.key.framebuffer_format_id, observed.state.primitive, observed.state.raster, observed.state.multisample,
				observed.state.depth_stencil, observed.state.blend, observed.key.render_pass, observed.state.specialization, material_observed);
		if (error != OK) {
			return fail("prospective_admission", error);
		}
	}
	const bool input_motion_vectors = indexed144 && request.pass == ExternalPacketPass::MOTION;
	error = MeshStorage::mesh_surface_hold_derive(*geometry_source, input_mask, input_motion_vectors, false, 0, r_preparation.geometry[0]);
	if (error != OK) {
		return fail("geometry_derive", error);
	}
	if (checked_geometry) {
		error = r_preparation._prospective_execution_geometry_matches(observed.geometry);
		if (error != OK) {
			return fail("geometry_exec_match", error);
		}
	}
	key.vertex_format_id = r_preparation.geometry[0].get_vertex_format();
	r_preparation.last_error = ERR_CANT_CREATE;
	r_preparation.created_pipeline = shader->create_native_pipeline(key, &r_preparation, checked_geometry ? &observed : nullptr);
	if (r_preparation.created_pipeline.is_null()) {
		return fail("create_pipeline", r_preparation.last_error);
	}
	error = storage->material_native_hold_acquire(p_surface.material_selection, native_shader,
			r_preparation.created_pipeline, material->uniform_set, r_preparation.material, r_preparation.max_resources, p_surface.material_generation, checked_geometry ? &material_observed : nullptr);
	if (error != OK) {
		return fail("material_hold_acquire", error);
	}
	r_preparation.selected_geometry = 0;
	r_preparation.classification = classification;
	r_preparation.ubershader = key.ubershader;
	r_preparation.cull_mode = key.cull_mode;
	return fail("complete", OK);
}

Error RenderAngeUnified::external_pipeline_prepare_for_view(const RendererRD::ExternalSurfaceSelection &surface, const RendererRD::ExternalPacketViewLease &view, const RendererRD::ExternalPacketPipelineRequest &selection, const RendererRD::ExternalPipelinePreparation *&out, bool p_pre_list) {
	return RendererRD::ParticlesStorage::get_singleton()->particles_external_prepare_pipeline(
			surface,
			view,
			selection,
			+[](void *renderer, const RendererRD::ExternalSurfaceSelection &source, RendererRD::ExternalPipelinePreparation &row) {
				return static_cast<RenderAngeUnified *>(renderer)->external_pipeline_prepare(source, row);
			},
			this,
			out,
			p_pre_list);
}

Error RenderAngeUnified::build_native_material_fixed_pass_data(Vector<uint8_t> &r_instance, Vector<uint8_t> &r_implementation, Vector<uint8_t> &r_cluster, Vector<uint8_t> &r_push) {
#ifdef REAL_T_IS_DOUBLE
	return ERR_UNAVAILABLE;
#else
	SceneState::InstanceData instance{};
	const Transform3D identity;
	RendererRD::MaterialStorage::store_transform(identity, instance.transform);
	RendererRD::MaterialStorage::store_transform(identity, instance.prev_transform);
	instance.layer_mask = 1;
	instance.set_compressed_aabb(AABB(Vector3(-0.5, -0.5, 0), Vector3(1, 1, 0)));
	instance.set_uv_scale(Vector4());
	auto bytes = [](const void *data, uint32_t size) {
		Vector<uint8_t> result;
		if (result.resize(size) != OK) {
			return result;
		}
		memcpy(result.ptrw(), data, size);
		return result;
	};
	Vector<uint8_t> implementation_bytes, cluster_bytes;
	for (int i = 0; i < 2; ++i) {
		instance.omni_lights[i] = instance.spot_lights[i] = instance.area_lights[i] = UINT32_MAX;
		instance.decals[i] = instance.reflection_probes[i] = UINT32_MAX;
	}
	const uint32_t push[4] = {};
	Vector<uint8_t> instance_bytes = bytes(&instance, sizeof(instance));
	Vector<uint8_t> push_bytes = bytes(push, sizeof(push));
	if (instance_bytes.size() != sizeof(instance) || push_bytes.size() != sizeof(push)) {
		return ERR_OUT_OF_MEMORY;
	}
	r_instance = instance_bytes;
	r_implementation = implementation_bytes;
	r_cluster = cluster_bytes;
	r_push = push_bytes;
	return OK;
#endif
}

Error RenderAngeUnified::_plan_native_material_recipe(RID selected_material, RID selected_mesh, uint32_t selected_surface, RD::FramebufferFormatID actual_format, RendererRD::NativeMaterialRecipeRoster &plan, uint32_t limit, uint32_t p_allowed_rejections) {
	using namespace RendererRD;
	auto *storage = MaterialStorage::get_singleton();
	auto *meshes = MeshStorage::get_singleton();
	if (!storage || !meshes || get_singleton() != this) {
		return ERR_UNCONFIGURED;
	}
	Error error = plan._begin(*storage, *meshes, selected_material, selected_mesh, selected_surface, actual_format, limit, p_allowed_rejections);
	if (error != OK) {
		return error;
	}
	auto fail = [&](Error p_err) {
		const Error returned = plan.release();
		return returned == OK ? p_err : returned;
	};
	MaterialStorage::MaterialData *original = nullptr;
	error = plan._material_data(original);
	if (error != OK) {
		return fail(error);
	}
	if (!original || original->get_native_recipe_backend() != 3) {
		return fail(ERR_UNAVAILABLE);
	}
	auto *material = static_cast<SceneShaderAngeUnified::MaterialData *>(original);
	if (!material->shader_data || material->shader_data->depth_test == SceneShaderAngeUnified::ShaderData::DEPTH_TEST_ENABLED_INVERTED) {
		return fail(ERR_UNAVAILABLE);
	}
	const bool alpha_pass = material->shader_data->uses_alpha_pass();
	const uint32_t alpha_pass_gate_bits = uint32_t(MaterialStorage::ShaderData::MATERIAL_RECIPE_ALPHA) |
			uint32_t(MaterialStorage::ShaderData::MATERIAL_RECIPE_DEPTH_MODE) |
			uint32_t(MaterialStorage::ShaderData::MATERIAL_RECIPE_FRAMEBUFFER_READ);
	if (alpha_pass && (p_allowed_rejections & alpha_pass_gate_bits) != alpha_pass_gate_bits) {
		return fail(ERR_UNAVAILABLE);
	}
	ExternalPacketPipelineRequest request;
	request.backend = ExternalPacketPipelineRequest::Backend::ANGE_UNIFIED;
	request.pass = alpha_pass ? ExternalPacketPass::TRANSPARENT : ExternalPacketPass::OPAQUE;
	request.framebuffer_format = actual_format;
	request.version = SceneShaderAngeUnified::SHADER_VERSION_COLOR_PASS;
	request.view_count = 1;
	SceneShaderAngeUnified::ShaderSpecialization specialization = {};
	specialization.omni_lights = SceneShaderAngeUnified::shader_count_for(0);
	specialization.spot_lights = SceneShaderAngeUnified::shader_count_for(0);
	specialization.area_lights = SceneShaderAngeUnified::shader_count_for(0);
	specialization.reflection_probes = SceneShaderAngeUnified::shader_count_for(0);
	specialization.directional_lights = SceneShaderAngeUnified::shader_count_for(0);
	specialization.decals = false;
	specialization.disable_fog = true;
	specialization.luminance_multiplier = 1.0f;
	request.specialization[0] = specialization.packed_0;
	request.specialization[1] = specialization.packed_1;
	memcpy(&request.specialization[2], &specialization.packed_2, sizeof(request.specialization[2]));
	SceneShaderAngeUnified::ShaderData::NativePipelineValuePlan pipeline;
	error = material->shader_data->get_external_pipeline_value_plan(request, plan.surface.get_primitive(), true, false, plan.material.get_plan().material.snapshot.shader, plan.surface, pipeline, true);
	if (error != OK) {
		return fail(error);
	}
	if (pipeline.input_mask != plan.material.get_input_mask() || pipeline.native_shader != plan.material.get_plan().material.snapshot.shader) {
		return fail(ERR_INVALID_DATA);
	}
	plan.primitive = pipeline.state.primitive;
	plan.raster = pipeline.state.raster;
	plan.multisample = pipeline.state.multisample;
	plan.depth_stencil = pipeline.state.depth_stencil;
	plan.blend = pipeline.state.blend;
	plan.specialization = pipeline.state.specialization;
	Vector<RD::Uniform> base, pass;
	_update_render_base_uniform_set(&error, &base);
	if (error != OK) {
		return fail(error);
	}
	const auto &samplers = storage->samplers_rd_get_default();
	_setup_render_pass_uniform_set(alpha_pass ? RENDER_LIST_ALPHA : RENDER_LIST_CUSTOM_FORWARD, nullptr, false, RID(), samplers, false, 0u, &error, &pass);
	if (error != OK) {
		return fail(error);
	}
	NativeMaterialRecipeRoster::FixedData fixed;
	error = RenderSceneDataRD::build_native_material_fixed_scene_data(fixed.scene, 32u, p_allowed_rejections ? 16u : 32u);
	if (error == OK) {
		error = build_native_material_fixed_pass_data(fixed.instance, fixed.implementation, fixed.cluster, fixed.push);
	}
	if (error == OK && fixed.instance.size() == sizeof(SceneState::InstanceData)) {
		auto *inst_data = reinterpret_cast<SceneState::InstanceData *>(fixed.instance.ptrw());
		const bool compressed = (plan.surface.get_format() & RSE::ARRAY_FLAG_COMPRESS_ATTRIBUTES) != 0;
		inst_data->set_compressed_aabb(compressed ? plan.surface.get_aabb() : AABB(Vector3(0.0, 0.0, 0.0), Vector3(1.0, 1.0, 1.0)));
		inst_data->set_uv_scale(compressed ? plan.surface.get_uv_scale() : Vector4(0.0, 0.0, 0.0, 0.0));
	}
	if (error != OK) {
		return fail(error);
	}
	float instance[48] = {};
	instance[0] = instance[5] = instance[10] = 1.0f;
	instance[11] = -2.0f;
	instance[12] = instance[17] = instance[22] = 1.0f;
	instance[24] = instance[29] = instance[34] = 1.0f;
	instance[35] = 2.0f;
	instance[36] = instance[37] = instance[38] = instance[39] = 1.0f;
	if (fixed.current.resize(sizeof(instance)) != OK) {
		return fail(ERR_OUT_OF_MEMORY);
	}
	memcpy(fixed.current.ptrw(), instance, sizeof(instance));
	fixed.previous = fixed.current;
	if (fixed.aux.resize_initialized(32) != OK) {
		return fail(ERR_OUT_OF_MEMORY);
	}
	error = plan._finish(NativeMaterialRecipeRoster::Backend::ANGE_UNIFIED, pipeline.geometry, base, pass, fixed, limit);
	return error == OK ? OK : fail(error);
}

RID RenderAngeUnified::get_native_default_material_3d() const {
	const_cast<SceneShaderAngeUnified &>(scene_shader).ensure_default_material();
	return scene_shader.default_material;
}

Error RenderAngeUnified::ensure_native_material_recipe_sources_ready() {
	auto *rd = RD::get_singleton();
	auto *storage = RendererRD::MaterialStorage::get_singleton();
	auto *textures = RendererRD::TextureStorage::get_singleton();
	if (!rd || !rd->native_immutable_is_render_thread() || !storage || !textures || get_singleton() != this) {
		return ERR_UNAUTHORIZED;
	}
	_ensure_3d_resources();
	if (ltc.lut1_texture.is_null() || ltc.lut2_texture.is_null()) {
		_update_render_base_uniform_set(nullptr, nullptr);
	}
	if (native_qualification_zero_storage_buffer.is_null()) {
		Vector<uint8_t> zero_storage;
		if (zero_storage.resize_initialized(512) != OK) {
			return ERR_OUT_OF_MEMORY;
		}
		native_qualification_zero_storage_buffer = rd->storage_buffer_create(uint32_t(zero_storage.size()), zero_storage);
		if (native_qualification_zero_storage_buffer.is_null()) {
			return ERR_CANT_CREATE;
		}
	}
	if (native_qualification_zero_uniform_buffer.is_null()) {
		const auto *light_storage = RendererRD::LightStorage::get_singleton();
		const uint32_t dir_light_bytes = light_storage ? light_storage->get_directional_light_buffer_size() : 0u;
		const uint32_t ubo_bytes = MAX(MAX(dir_light_bytes, uint32_t(sizeof(AngeUnifiedParamsUBO))), 512u);
		Vector<uint8_t> zero_ubo;
		if (zero_ubo.resize_initialized(ubo_bytes) != OK) {
			return ERR_OUT_OF_MEMORY;
		}
		native_qualification_zero_uniform_buffer = rd->uniform_buffer_create(ubo_bytes, zero_ubo);
		if (native_qualification_zero_uniform_buffer.is_null()) {
			return ERR_CANT_CREATE;
		}
	}
	for (RenderListType rl : { RENDER_LIST_OPAQUE, RENDER_LIST_CUSTOM_FORWARD, RENDER_LIST_ALPHA }) {
		if (scene_state.instance_buffer[rl]._get_if_ready(0u).is_null()) {
			if (scene_state.instance_buffer[rl].get_size(0u) == 0u) {
				scene_state.instance_buffer[rl].set_storage_size(0u, instance_buffer_min_elements(rl) * sizeof(SceneState::InstanceData));
			}
			scene_state.instance_buffer[rl].prepare_for_upload();
		}
	}
	if (scene_state.uniform_buffers._get_if_ready(0u).is_null()) {
		if (scene_state.uniform_buffers.get_size(0u) == 0u) {
			RenderSceneDataRD tmp_scene_data;
			scene_state.uniform_buffers.set_uniform_size(0u, tmp_scene_data.get_uniform_buffer_size_bytes());
		}
		scene_state.uniform_buffers.prepare_for_upload();
	}
	Error error = OK;
	Vector<RD::Uniform> base, pass, alpha_pass;
	_update_render_base_uniform_set(&error, &base);
	if (error != OK) {
		return error;
	}
	const auto &samplers = storage->samplers_rd_get_default();
	_setup_render_pass_uniform_set(RENDER_LIST_CUSTOM_FORWARD, nullptr, false, RID(), samplers, false, 0u, &error, &pass);
	if (error != OK) {
		return error;
	}
	_setup_render_pass_uniform_set(RENDER_LIST_ALPHA, nullptr, false, RID(), samplers, false, 0u, &error, &alpha_pass);
	if (error != OK) {
		return error;
	}
	auto settle_uniforms = [&](const Vector<RD::Uniform> &p_uniforms) -> Error {
		for (const RD::Uniform &u : p_uniforms) {
			for (uint32_t i = 0; i < u.get_id_count(); ++i) {
				const Error settled = rd->_native_settle_transfer_worker(u.get_id(i));
				if (settled != OK) {
					return settled;
				}
			}
		}
		return OK;
	};
	error = settle_uniforms(base);
	if (error != OK) {
		return error;
	}
	error = settle_uniforms(pass);
	if (error != OK) {
		return error;
	}
	return settle_uniforms(alpha_pass);
}

Error RenderAngeUnified::warm_native_material_instance192_shader(RID p_material, RSE::PrimitiveType p_primitive, uint32_t p_allowed_rejections) {
	auto *rd = RD::get_singleton();
	auto *storage = RendererRD::MaterialStorage::get_singleton();
	if (!rd || !rd->native_immutable_is_render_thread() || !storage || get_singleton() != this) {
		return ERR_UNAUTHORIZED;
	}
	const Error prep_err = storage->material_prepare_native_qualification(p_material);
	if (prep_err != OK) {
		return prep_err;
	}
	RendererRD::MaterialStorage::MaterialData *raw = storage->material_get_data(p_material, RendererRD::MaterialStorage::SHADER_TYPE_3D);
	if (!raw || raw->get_native_recipe_backend() != 3) {
		return ERR_UNAVAILABLE;
	}
	auto *material = static_cast<SceneShaderAngeUnified::MaterialData *>(raw);
	if (!material->shader_data || !material->shader_data->instance192_shader_supported() || material->shader_data->depth_test == SceneShaderAngeUnified::ShaderData::DEPTH_TEST_ENABLED_INVERTED) {
		return ERR_UNAVAILABLE;
	}
	RendererRD::MaterialStorage::ShaderData::NativeInstance192ShaderFeatures features;
	const Error classified = material->shader_data->get_native_instance192_shader_features(features);
	if (classified != OK || !features.zero_displacement || (features.material_recipe_rejections & ~p_allowed_rejections) != 0 || material->shader_data->depth_test == SceneShaderAngeUnified::ShaderData::DEPTH_TEST_ENABLED_INVERTED) {
		return classified == OK ? ERR_UNAVAILABLE : classified;
	}
	material->shader_data->poll_completed_shader_groups();
	RID native_shader;
	uint64_t input_mask = 0;
	const Error ready = material->shader_data->get_native_recipe_shader_variant_if_ready(native_shader, input_mask);
	if (ready == ERR_UNAVAILABLE || ready == ERR_BUSY) {
		const int recipe_group = scene_shader.native_recipe_shader_groups[scene_shader.use_fp16 ? 1u : 0u];
		if (recipe_group < 0 || !material->shader_data->version.is_valid()) {
			return ERR_UNAVAILABLE;
		}
		// If the recipe group already finished compiling yet the variant is still
		// unavailable, compilation failed; return ERR_UNAVAILABLE rather than spinning.
		if (ready == ERR_UNAVAILABLE && scene_shader.shader.version_is_group_compile_done(material->shader_data->version, recipe_group)) {
			return ERR_UNAVAILABLE;
		}
		scene_shader.shader.version_start_group_compile(material->shader_data->version, recipe_group);
		return ERR_BUSY;
	}
	if (ready == OK) {
		const Error settled = storage->material_settle_native_uploads(p_material);
		if (settled != OK) {
			return settled;
		}
	}
	return ready;
}

Error RenderAngeUnified::plan_native_material_recipe(RID p_material, RID p_mesh, uint32_t p_surface, RD::FramebufferFormatID p_actual_format, RendererRD::NativeMaterialRecipeRoster &r_plan, uint32_t p_limit, uint32_t p_allowed_rejections) {
	return _plan_native_material_recipe(p_material, p_mesh, p_surface, p_actual_format, r_plan, p_limit, p_allowed_rejections);
}

Error RenderAngeUnified::warm_external_particle_render_pipeline(RID p_material, RID p_mesh, uint32_t p_surface, RendererRD::ExternalOutputConfig::Profile p_profile, uint32_t p_pass_mask) {
	auto *rd = RD::get_singleton();
	auto *material_storage = RendererRD::MaterialStorage::get_singleton();
	auto *mesh_storage = RendererRD::MeshStorage::get_singleton();
	if (!rd || !rd->native_immutable_is_render_thread() || !material_storage || !mesh_storage || get_singleton() != this) {
		return ERR_UNAUTHORIZED;
	}
	if (rd->draw_list.active || rd->compute_list.active || rd->raytracing_list.active) {
		return ERR_BUSY;
	}
	const bool instance64 = p_profile == RendererRD::ExternalOutputConfig::INSTANCE_64;
	const bool instance192 = RendererRD::ExternalOutputConfig::is_instance_profile(p_profile);
	const bool indexed144 = p_profile == RendererRD::ExternalOutputConfig::INDEXED_144;
	if ((!instance192 && !indexed144) || p_material.is_null() || p_pass_mask == 0 ||
			(p_pass_mask & ~uint32_t(RendererRD::ExternalOutputConfig::PASS_KNOWN_MASK)) != 0) {
		return ERR_INVALID_PARAMETER;
	}
	if (!material_storage->owns_material(p_material)) {
		return ERR_INVALID_PARAMETER;
	}
	RendererRD::MaterialStorage::MaterialData *raw = material_storage->material_get_data(p_material, RendererRD::MaterialStorage::SHADER_TYPE_3D);
	if (!raw || raw->get_native_recipe_backend() != 3) {
		return ERR_UNAVAILABLE;
	}
	auto *material = static_cast<SceneShaderAngeUnified::MaterialData *>(raw);
	SceneShaderAngeUnified::ShaderData *shader_data = material->shader_data;
	if (!shader_data || !shader_data->version.is_valid() || shader_data->uses_point_size || shader_data->uses_particle_trails) {
		return ERR_UNAVAILABLE;
	}
	if (instance192 && !shader_data->instance192_shader_supported()) {
		return ERR_UNAVAILABLE;
	}

	void *mesh_surface = nullptr;
	RSE::PrimitiveType primitive = RSE::PRIMITIVE_TRIANGLES;
	if (instance192) {
		if (p_mesh.is_null() || !mesh_storage->owns_mesh(p_mesh)) {
			return ERR_INVALID_PARAMETER;
		}
		const int surface_count = mesh_storage->mesh_get_surface_count(p_mesh);
		if (surface_count <= 0 || p_surface >= uint32_t(surface_count)) {
			return ERR_INVALID_PARAMETER;
		}
		mesh_surface = mesh_storage->mesh_get_surface(p_mesh, p_surface);
		if (!mesh_surface) {
			return ERR_INVALID_PARAMETER;
		}
		primitive = mesh_storage->mesh_surface_get_primitive(mesh_surface);
		if (primitive >= RSE::PRIMITIVE_MAX) {
			return ERR_INVALID_PARAMETER;
		}
	}

	const bool transparent = shader_data->uses_alpha_pass();
	const bool use_ubershader = true;
	auto is_variant_compile_terminal = [&](SceneShaderAngeUnified::ShaderVersion p_version) -> bool {
		if (!shader_data->version.is_valid()) {
			return true;
		}
		int group = -1;
		const uint32_t shader_index = uint32_t(p_version) + (scene_shader.use_fp16 ? SceneShaderAngeUnified::SHADER_VERSION_MAX * 2 : 0) + (use_ubershader ? SceneShaderAngeUnified::SHADER_VERSION_MAX : 0);
		if (instance192) {
			if (int64_t(shader_index) < scene_shader.instance192_shader_groups.size()) {
				group = scene_shader.instance192_shader_groups[shader_index];
			}
		} else if (indexed144) {
			if (int64_t(shader_index) < scene_shader.indexed144_shader_groups.size()) {
				group = scene_shader.indexed144_shader_groups[shader_index];
			}
		} else {
			group = scene_shader.shader.get_variant_to_group(int(shader_index));
		}
		return group < 0 || scene_shader.shader.version_is_group_compile_done(shader_data->version, group);
	};
	auto warm_single_pass = [&](SceneShaderAngeUnified::ShaderVersion p_version, RendererRD::ExternalPacketPass p_pass, RD::FramebufferFormatID p_fb_format, uint32_t p_subpass, bool p_reverse_cull, bool p_half_res_add_zero_alpha = false) -> Error {
		if (p_fb_format == RD::INVALID_FORMAT_ID) {
			return ERR_UNAVAILABLE;
		}
		// Finalize any WorkerThreadPool group tasks that have already completed
		// without blocking RenderThread before checking native shader readiness.
		shader_data->poll_completed_shader_groups();
		RID native_shader;
		uint64_t input_mask = 0;
		const Error ready = shader_data->get_native_shader_if_ready(p_version, use_ubershader, indexed144, instance192, native_shader, input_mask);
		if (ready == ERR_UNAVAILABLE && is_variant_compile_terminal(p_version)) {
			return ERR_UNAVAILABLE;
		}
		if (ready == ERR_UNAVAILABLE || ready == ERR_BUSY) {
			// Idempotent kick: ensures dirty versions initialize and start
			// WorkerThreadPool compilation instead of staying stuck on ERR_BUSY.
			shader_data->kick_shader_variant(p_version, use_ubershader, indexed144, instance192);
			return ERR_BUSY;
		}
		if (ready != OK || native_shader.is_null()) {
			return ready == OK ? ERR_UNAVAILABLE : ready;
		}

		RD::VertexFormatID vertex_format_id = 0;
		if (instance192) {
			vertex_format_id = mesh_storage->mesh_surface_get_vertex_format(mesh_surface, input_mask, false, false, false);
		} else {
			vertex_format_id = RendererRD::MeshStorage::mesh_surface_get_external_vertex_format(input_mask, false);
		}
		if (vertex_format_id == 0 || vertex_format_id == RD::INVALID_FORMAT_ID) {
			return ERR_UNAVAILABLE;
		}

		RendererRD::ExternalPacketPipelineRequest request;
		request.backend = RendererRD::ExternalPacketPipelineRequest::Backend::ANGE_UNIFIED;
		request.pass = p_pass;
		request.framebuffer_format = p_fb_format;
		request.subpass = p_subpass;
		request.version = uint32_t(p_version);
		request.color_flags = SceneShaderAngeUnified::EXTERNAL_COLOR_FLAG_UBERSHADER;
		if (p_half_res_add_zero_alpha && shader_data->blend_mode == SceneShaderAngeUnified::ShaderData::BLEND_MODE_ADD) {
			request.color_flags |= SceneShaderAngeUnified::EXTERNAL_COLOR_FLAG_HALF_RES_ADD_ZERO_ALPHA;
		}
		request.view_count = 1;
		request.wireframe = false;
		request.reverse_cull = p_reverse_cull;
		request.double_sided_shadow = (p_pass == RendererRD::ExternalPacketPass::SHADOW) && (shader_data->cull_mode == RSE::CULL_MODE_DISABLED);
		request.specialization[0] = 0;
		request.specialization[1] = 0;
		request.specialization[2] = 0;

		SceneShaderAngeUnified::ShaderData::PipelineKey key = {};
		const Error keyed = shader_data->get_external_pipeline_key(request, primitive, instance192, indexed144, transparent, key, instance64);
		if (keyed != OK) {
			return keyed;
		}
		if (key.instance192 && key.cull_mode > RD::POLYGON_CULL_BACK) {
			return ERR_INVALID_PARAMETER;
		}
		key.vertex_format_id = vertex_format_id;

		ExternalPipelineWarmKey warm_key;
		warm_key.shader_rid = native_shader;
		warm_key.vertex_format_id = key.vertex_format_id;
		warm_key.fb_format = key.framebuffer_format_id;
		warm_key.subpass = key.render_pass;
		warm_key.cull_mode = key.cull_mode;
		warm_key.primitive = key.primitive_type;
		warm_key.pass = request.pass;
		warm_key.half_res_add_zero_alpha = key.half_res_add_zero_alpha;
		warm_key.instance64 = key.instance64;
		if (warmed_external_pipelines.has(warm_key)) {
			return OK;
		}

		const RD::TextureSamples samples = rd->framebuffer_format_get_texture_samples(key.framebuffer_format_id, 0);
		const SceneShaderAngeUnified::ShaderData::NativePipelineValueState state =
				shader_data->_build_native_pipeline_value_state(key, samples, scene_shader.emulate_point_size, false);
		const RID tmp_pipeline = rd->render_pipeline_create(
				native_shader,
				key.framebuffer_format_id,
				key.vertex_format_id,
				state.primitive,
				state.raster,
				state.multisample,
				state.depth_stencil,
				state.blend,
				0,
				key.render_pass,
				state.specialization);
		if (tmp_pipeline.is_null()) {
			return ERR_CANT_CREATE;
		}
		rd->free_rid(tmp_pipeline);
		if (warmed_external_pipelines.size() >= MAX_EXTERNAL_PIPELINE_WARM_CACHE) {
			warmed_external_pipelines.clear();
		}
		warmed_external_pipelines.insert(warm_key);
		return OK;
	};

	if (RendererRD::ParticlesMeshLightSortRD *mls = get_particles_mesh_light_sort_rd()) {
		(void)mls->ensure_light_gpu_bridge(rd);
	}
	if (RendererRD::TextureStorage *ts = RendererRD::TextureStorage::get_singleton()) {
		if (RendererRD::ParticlesDecalBridgeRD *decal_bridge = ts->get_decal_bridge_rd()) {
			(void)decal_bridge->ensure_decal_gpu_bridge(rd);
		}
	}
	if (RendererRD::ParticlesCollisionSceneRD *collision_scene = get_particles_collision_scene_rd()) {
		(void)collision_scene->warm_standalone_copy_pipelines();
	}
	if (!external_depth_copy_pso_warmed) {
		if (RendererRD::CopyEffects *copy_fx = RendererRD::CopyEffects::get_singleton()) {
			copy_fx->warm_particle_depth_copy_pipeline();
		}
		external_depth_copy_pso_warmed = true;
	}
	// Do NOT permanently latch global_surface_data.{screen,depth}_texture_used during
	// prewarm: render_ange_unified_geometry.cpp and render_ange_unified.cpp enable
	// per-frame scene_state screen/depth copies when visible external particles read
	// them, avoiding permanent latch overhead on prewarm-only / zero-VFX worlds.

	const uint32_t effective_pass_mask = transparent
			? (p_pass_mask & ~uint32_t(RendererRD::ExternalOutputConfig::PASS_OPAQUE))
			: p_pass_mask;
	const uint32_t color_pass_bit = transparent
			? uint32_t(RendererRD::ExternalOutputConfig::PASS_TRANSPARENT)
			: uint32_t(RendererRD::ExternalOutputConfig::PASS_OPAQUE);
	Error first_error = OK;
	bool any_busy = false;
	auto record_pass_err = [&](Error p_err) {
		if (p_err == ERR_BUSY) {
			any_busy = true;
		} else if (first_error == OK && p_err != OK) {
			first_error = p_err;
		}
	};
	if (effective_pass_mask & color_pass_bit) {
		const bool requires_separate_transparent = transparent &&
				(shader_data->uses_depth_texture || shader_data->uses_screen_texture) &&
				last_external_separate_transparent_fb_format != RD::INVALID_FORMAT_ID;
		RD::FramebufferFormatID color_fb_format = requires_separate_transparent
				? last_external_separate_transparent_fb_format
				: (transparent ? last_external_transparent_fb_format : last_external_opaque_fb_format);
		uint32_t color_subpass = requires_separate_transparent
				? 0u
				: (transparent ? last_external_transparent_subpass : last_external_opaque_subpass);
		RD::FramebufferFormatID fallback_single_forward_fb_format = RD::INVALID_FORMAT_ID;
		RD::FramebufferFormatID fallback_hdr_single_forward_fb_format = RD::INVALID_FORMAT_ID;
		RD::FramebufferFormatID fallback_1x_composite_fb_format = RD::INVALID_FORMAT_ID;
		if (color_fb_format == RD::INVALID_FORMAT_ID) {
			// Synthesize the single-forward color+depth FB format matching get_single_forward_fb(false)
			// so pre-first-frame cold-boot warmup (WorldWarmupStage::ExternalParticlePso) actually
			// compiles and caches the GPU PSO instead of only kicking shaders.
			const bool can_storage = _render_buffers_can_be_storage();
			const RD::TextureSamples fallback_samples = (global_pipeline_data_required.texture_samples < RD::TEXTURE_SAMPLES_MAX)
					? RD::TextureSamples(global_pipeline_data_required.texture_samples)
					: RD::TEXTURE_SAMPLES_1;
			auto make_single_forward_fb_format = [&](RD::DataFormat p_color_fmt, RD::TextureSamples p_samples) -> RD::FramebufferFormatID {
				const bool msaa = p_samples > RD::TEXTURE_SAMPLES_1;
				Vector<RD::AttachmentFormat> fallback_attachments;
				RD::AttachmentFormat color_att;
				color_att.samples = p_samples;
				color_att.format = p_color_fmt;
				color_att.usage_flags = RenderSceneBuffersRD::get_color_usage_bits(false, msaa, can_storage);
				fallback_attachments.push_back(color_att);

				RD::AttachmentFormat depth_att;
				depth_att.samples = p_samples;
				depth_att.format = RenderSceneBuffersRD::get_depth_format(false, msaa, can_storage);
				depth_att.usage_flags = RenderSceneBuffersRD::get_depth_usage_bits(false, msaa, can_storage);
				fallback_attachments.push_back(depth_att);

				if (msaa) {
					RD::AttachmentFormat resolve_att;
					resolve_att.samples = RD::TEXTURE_SAMPLES_1;
					resolve_att.format = p_color_fmt;
					resolve_att.usage_flags = RenderSceneBuffersRD::get_color_usage_bits(true, false, can_storage);
					fallback_attachments.push_back(resolve_att);
				}

				Vector<RD::FramebufferPass> fallback_passes;
				RD::FramebufferPass pass;
				pass.color_attachments.push_back(0);
				pass.depth_attachment = 1;
				if (msaa) {
					pass.resolve_attachments.push_back(2);
				}
				fallback_passes.push_back(pass);

				return rd->framebuffer_format_create_multipass(fallback_attachments, fallback_passes, 1);
			};

			const RD::DataFormat preferred_color_fmt = _render_buffers_get_preferred_color_format();
			fallback_single_forward_fb_format = make_single_forward_fb_format(preferred_color_fmt, fallback_samples);
			fallback_1x_composite_fb_format = (fallback_samples == RD::TEXTURE_SAMPLES_1)
					? fallback_single_forward_fb_format
					: make_single_forward_fb_format(preferred_color_fmt, RD::TEXTURE_SAMPLES_1);
			if (fallback_single_forward_fb_format != RD::INVALID_FORMAT_ID) {
				color_fb_format = fallback_single_forward_fb_format;
				color_subpass = 0u;
			}
			const bool fallback_msaa = fallback_samples > RD::TEXTURE_SAMPLES_1;
			const uint32_t fallback_color_usage = RenderSceneBuffersRD::get_color_usage_bits(false, fallback_msaa, can_storage);
			if (preferred_color_fmt != RD::DATA_FORMAT_R16G16B16A16_SFLOAT &&
					rd->texture_is_format_supported_for_usage(RD::DATA_FORMAT_R16G16B16A16_SFLOAT, fallback_color_usage)) {
				fallback_hdr_single_forward_fb_format = make_single_forward_fb_format(RD::DATA_FORMAT_R16G16B16A16_SFLOAT, fallback_samples);
			}
		}
		SceneShaderAngeUnified::ShaderVersion color_version = SceneShaderAngeUnified::SHADER_VERSION_COLOR_PASS;
		if (!transparent && color_fb_format != RD::INVALID_FORMAT_ID && last_external_opaque_defer_fog) {
			color_version = SceneShaderAngeUnified::SHADER_VERSION_COLOR_FOG_MASK;
		}
		const RendererRD::ExternalPacketPass color_pass = transparent
				? RendererRD::ExternalPacketPass::TRANSPARENT
				: RendererRD::ExternalPacketPass::OPAQUE;
		if (color_fb_format != RD::INVALID_FORMAT_ID) {
			record_pass_err(warm_single_pass(color_version, color_pass, color_fb_format, color_subpass, false));
			if (fallback_hdr_single_forward_fb_format != RD::INVALID_FORMAT_ID &&
					fallback_hdr_single_forward_fb_format != color_fb_format) {
				record_pass_err(warm_single_pass(color_version, color_pass, fallback_hdr_single_forward_fb_format, 0u, false));
			}
		} else {
			// Viewport has not rendered a frame yet: poll finished groups and kick
			// async shader compilation without blocking RenderThread.
			shader_data->poll_completed_shader_groups();
			RID native_shader;
			uint64_t input_mask = 0;
			const Error ready = shader_data->get_native_shader_if_ready(color_version, use_ubershader, indexed144, instance192, native_shader, input_mask);
			if (ready == ERR_UNAVAILABLE && is_variant_compile_terminal(color_version)) {
				record_pass_err(ERR_UNAVAILABLE);
			} else if (ready == ERR_UNAVAILABLE || ready == ERR_BUSY) {
				shader_data->kick_shader_variant(color_version, use_ubershader, indexed144, instance192);
				record_pass_err(ERR_BUSY);
			}
		}
		if (transparent && !requires_separate_transparent && last_external_separate_transparent_fb_format != RD::INVALID_FORMAT_ID &&
				last_external_separate_transparent_fb_format != color_fb_format) {
			// On mobile 0->N VFX transitions (e.g. W0 zero-VFX -> W1 hotfix with screen/depth-reading VFX),
			// the live pass flips from tile_output main_fb (subpass 2/3) to separate_transparents single_forward_fb
			// (subpass 0). Warm both framebuffer formats for non-depth/screen transparent shaders so the
			// first live frame hits VkPipelineCache cleanly; depth/screen-reading shaders above warm only
			// separate_transparents (subpass 0) because tile_output is unreachable for them.
			record_pass_err(warm_single_pass(color_version, color_pass, last_external_separate_transparent_fb_format, 0u, false));
		}
		if (!transparent && last_external_non_tile_opaque_fb_format != RD::INVALID_FORMAT_ID &&
				last_external_non_tile_opaque_fb_format != color_fb_format) {
			record_pass_err(warm_single_pass(color_version, color_pass, last_external_non_tile_opaque_fb_format, last_external_non_tile_opaque_subpass, false));
		}
		if (transparent && last_external_reactive_fb_format != RD::INVALID_FORMAT_ID) {
			record_pass_err(warm_single_pass(SceneShaderAngeUnified::SHADER_VERSION_REACTIVE, color_pass, last_external_reactive_fb_format, 0u, false));
		}
		if (transparent) {
			// Warm the 1-sample RGBA16F + depth half-res alpha framebuffer format & CopyEffects
			// pipelines for eligible volumetric transparent shaders so first half-res offload
			// never triggers a mid-run PSO compile hitch.
			const int bm = shader_data->blend_mode;
			const bool half_res_eligible = !shader_data->uses_screen_texture &&
					shader_data->depth_draw != SceneShaderAngeUnified::ShaderData::DEPTH_DRAW_ALWAYS &&
					!shader_data->stencil_enabled &&
					(bm == SceneShaderAngeUnified::ShaderData::BLEND_MODE_MIX ||
							bm == SceneShaderAngeUnified::ShaderData::BLEND_MODE_PREMULTIPLIED_ALPHA ||
							bm == SceneShaderAngeUnified::ShaderData::BLEND_MODE_ADD);
			if (half_res_eligible) {
				const uint32_t half_depth_usage = RD::TEXTURE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT;
				const RD::DataFormat half_depth_fmt = rd->texture_is_format_supported_for_usage(RD::DATA_FORMAT_D32_SFLOAT, half_depth_usage)
						? RD::DATA_FORMAT_D32_SFLOAT
						: RenderSceneBuffersRD::get_depth_format(false, false, false);
				if (RendererRD::CopyEffects *copy_fx = RendererRD::CopyEffects::get_singleton()) {
					// Never pass multi-attachment or MSAA framebuffers (such as main_fb subpass 0,
					// 2-attachment reactive FB, or MSAA single_forward_fb) to CopyEffects half-res composite warmup.
					RD::FramebufferFormatID composite_target_fb = RD::INVALID_FORMAT_ID;
					if (last_external_separate_transparent_fb_format != RD::INVALID_FORMAT_ID) {
						composite_target_fb = last_external_separate_transparent_fb_format;
					} else if (fallback_1x_composite_fb_format != RD::INVALID_FORMAT_ID) {
						composite_target_fb = fallback_1x_composite_fb_format;
					} else if (color_subpass == 0u && color_fb_format != RD::INVALID_FORMAT_ID &&
							rd->framebuffer_format_get_texture_samples(color_fb_format, 0) == RD::TEXTURE_SAMPLES_1) {
						composite_target_fb = color_fb_format;
					}
					copy_fx->warm_half_res_alpha_pipelines(composite_target_fb, half_depth_fmt);
					const uint32_t color_only_usage = RenderSceneBuffersRD::get_color_usage_bits(false, false, _render_buffers_can_be_storage());
					auto warm_color_only_composite = [&](RD::DataFormat p_color_fmt) {
						Vector<RD::AttachmentFormat> color_only_attachments;
						RD::AttachmentFormat color_only_att;
						color_only_att.format = p_color_fmt;
						color_only_att.samples = RD::TEXTURE_SAMPLES_1;
						color_only_att.usage_flags = color_only_usage;
						color_only_attachments.push_back(color_only_att);
						const RD::FramebufferFormatID color_only_fb_format = rd->framebuffer_format_create(color_only_attachments);
						if (color_only_fb_format != RD::INVALID_FORMAT_ID && color_only_fb_format != composite_target_fb) {
							copy_fx->warm_half_res_alpha_pipelines(color_only_fb_format, RD::DATA_FORMAT_MAX);
						}
					};
					const RD::DataFormat preferred_color_fmt = _render_buffers_get_preferred_color_format();
					warm_color_only_composite(preferred_color_fmt);
					if (preferred_color_fmt != RD::DATA_FORMAT_R16G16B16A16_SFLOAT &&
							rd->texture_is_format_supported_for_usage(RD::DATA_FORMAT_R16G16B16A16_SFLOAT, color_only_usage)) {
						warm_color_only_composite(RD::DATA_FORMAT_R16G16B16A16_SFLOAT);
					}
					if (preferred_color_fmt != RD::DATA_FORMAT_B10G11R11_UFLOAT_PACK32 &&
							rd->texture_is_format_supported_for_usage(RD::DATA_FORMAT_B10G11R11_UFLOAT_PACK32, color_only_usage)) {
						warm_color_only_composite(RD::DATA_FORMAT_B10G11R11_UFLOAT_PACK32);
					}
				}
				Vector<RD::AttachmentFormat> half_attachments;
				RD::AttachmentFormat half_color;
				half_color.format = RD::DATA_FORMAT_R16G16B16A16_SFLOAT;
				half_color.samples = RD::TEXTURE_SAMPLES_1;
				half_color.usage_flags = RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT;
				half_attachments.push_back(half_color);
				RD::AttachmentFormat half_depth;
				half_depth.format = half_depth_fmt;
				half_depth.samples = RD::TEXTURE_SAMPLES_1;
				half_depth.usage_flags = half_depth_usage;
				half_attachments.push_back(half_depth);
				const RD::FramebufferFormatID half_res_fb_format = rd->framebuffer_format_create(half_attachments);
				if (half_res_fb_format != RD::INVALID_FORMAT_ID) {
					record_pass_err(warm_single_pass(SceneShaderAngeUnified::SHADER_VERSION_COLOR_PASS, color_pass, half_res_fb_format, 0u, false, true));
				}
			}
		}
	}

	const bool can_warm_shadow = !shader_data->shadows_disabled &&
			(!transparent || shader_data->uses_depth_in_alpha_pass()) &&
			shader_data->casts_shadows();
	if (can_warm_shadow && (effective_pass_mask & uint32_t(RendererRD::ExternalOutputConfig::PASS_SHADOW))) {
		RD::FramebufferFormatID shadow_fb_format = last_external_shadow_fb_format;
		if (shadow_fb_format == RD::INVALID_FORMAT_ID) {
			if (RendererRD::LightStorage *ls = RendererRD::LightStorage::get_singleton()) {
				const RID dir_fb = ls->direction_shadow_get_fb();
				if (dir_fb.is_valid()) {
					shadow_fb_format = rd->framebuffer_get_format(dir_fb);
				}
			}
		}
		if (shadow_fb_format != RD::INVALID_FORMAT_ID) {
			record_pass_err(warm_single_pass(
					SceneShaderAngeUnified::SHADER_VERSION_SHADOW_PASS,
					RendererRD::ExternalPacketPass::SHADOW,
					shadow_fb_format,
					0u,
					true));
		} else {
			// Synthesize both 32-bit and 16-bit shadow atlas formats when mixed directional/positional
			// bit depths are configured, matching direction_shadow_get_fb() attachment usage verbatim.
			const bool want_32 = global_pipeline_data_required.use_32_bit_shadows || !global_pipeline_data_required.use_16_bit_shadows;
			const uint32_t use_16_start = want_32 ? 0u : 1u;
			const uint32_t use_16_iters = global_pipeline_data_required.use_16_bit_shadows ? 2u : 1u;
			for (uint32_t u16 = use_16_start; u16 < use_16_iters; ++u16) {
				Vector<RD::AttachmentFormat> shadow_attachments;
				RD::AttachmentFormat shadow_att;
				shadow_att.format = RendererRD::LightStorage::get_shadow_atlas_depth_format(u16 != 0u);
				shadow_att.usage_flags = RendererRD::LightStorage::get_shadow_atlas_depth_usage_bits() |
						RD::TEXTURE_USAGE_CAN_COPY_FROM_BIT | RD::TEXTURE_USAGE_CAN_COPY_TO_BIT;
				shadow_attachments.push_back(shadow_att);
				const RD::FramebufferFormatID synth_shadow_fb = rd->framebuffer_format_create(shadow_attachments);
				if (synth_shadow_fb != RD::INVALID_FORMAT_ID) {
					record_pass_err(warm_single_pass(
							SceneShaderAngeUnified::SHADER_VERSION_SHADOW_PASS,
							RendererRD::ExternalPacketPass::SHADOW,
							synth_shadow_fb,
							0u,
							true));
				}
			}
		}
	}

	return any_busy ? ERR_BUSY : first_error;
}

Error RenderAngeUnified::kick_external_particle_render_pipeline_shaders(RID p_material, RID p_mesh, uint32_t p_surface, RendererRD::ExternalOutputConfig::Profile p_profile, uint32_t p_pass_mask) {
	auto *rd = RD::get_singleton();
	auto *material_storage = RendererRD::MaterialStorage::get_singleton();
	auto *mesh_storage = RendererRD::MeshStorage::get_singleton();
	if (!rd || !rd->native_immutable_is_render_thread() || !material_storage || !mesh_storage || get_singleton() != this) {
		return ERR_UNAUTHORIZED;
	}
	const bool instance192 = RendererRD::ExternalOutputConfig::is_instance_profile(p_profile);
	const bool indexed144 = p_profile == RendererRD::ExternalOutputConfig::INDEXED_144;
	if ((!instance192 && !indexed144) || p_material.is_null() || p_pass_mask == 0 ||
			(p_pass_mask & ~uint32_t(RendererRD::ExternalOutputConfig::PASS_KNOWN_MASK)) != 0) {
		return ERR_INVALID_PARAMETER;
	}
	if (!material_storage->owns_material(p_material)) {
		return ERR_INVALID_PARAMETER;
	}
	RendererRD::MaterialStorage::MaterialData *raw = material_storage->material_get_data(p_material, RendererRD::MaterialStorage::SHADER_TYPE_3D);
	if (!raw || raw->get_native_recipe_backend() != 3) {
		return ERR_UNAVAILABLE;
	}
	auto *material = static_cast<SceneShaderAngeUnified::MaterialData *>(raw);
	SceneShaderAngeUnified::ShaderData *shader_data = material->shader_data;
	if (!shader_data || !shader_data->version.is_valid() || shader_data->uses_point_size || shader_data->uses_particle_trails) {
		return ERR_UNAVAILABLE;
	}
	if (instance192 && !shader_data->instance192_shader_supported()) {
		return ERR_UNAVAILABLE;
	}
	if (instance192) {
		if (p_mesh.is_null() || !mesh_storage->owns_mesh(p_mesh)) {
			return ERR_INVALID_PARAMETER;
		}
		const int surface_count = mesh_storage->mesh_get_surface_count(p_mesh);
		if (surface_count <= 0 || p_surface >= uint32_t(surface_count) || !mesh_storage->mesh_get_surface(p_mesh, p_surface)) {
			return ERR_INVALID_PARAMETER;
		}
	}
	const bool transparent = shader_data->uses_alpha_pass();
	const uint32_t effective_pass_mask = transparent
			? (p_pass_mask & ~uint32_t(RendererRD::ExternalOutputConfig::PASS_OPAQUE))
			: p_pass_mask;
	const uint32_t color_pass_bit = transparent
			? uint32_t(RendererRD::ExternalOutputConfig::PASS_TRANSPARENT)
			: uint32_t(RendererRD::ExternalOutputConfig::PASS_OPAQUE);
	const bool use_ubershader = true;
	auto kick_version = [&](SceneShaderAngeUnified::ShaderVersion p_version) {
		RID native_shader;
		uint64_t input_mask = 0;
		const Error ready = shader_data->get_native_shader_if_ready(p_version, use_ubershader, indexed144, instance192, native_shader, input_mask);
		if (ready == ERR_UNAVAILABLE || ready == ERR_BUSY) {
			shader_data->kick_shader_variant(p_version, use_ubershader, indexed144, instance192);
		}
	};
	if (effective_pass_mask & color_pass_bit) {
		kick_version(SceneShaderAngeUnified::SHADER_VERSION_COLOR_PASS);
		if (!transparent) {
			kick_version(SceneShaderAngeUnified::SHADER_VERSION_COLOR_FOG_MASK);
		} else if (last_external_reactive_fb_format != RD::INVALID_FORMAT_ID) {
			kick_version(SceneShaderAngeUnified::SHADER_VERSION_REACTIVE);
		}
	}
	const bool can_warm_shadow = !shader_data->shadows_disabled &&
			(!transparent || shader_data->uses_depth_in_alpha_pass()) &&
			shader_data->casts_shadows();
	if (can_warm_shadow && (effective_pass_mask & uint32_t(RendererRD::ExternalOutputConfig::PASS_SHADOW))) {
		kick_version(SceneShaderAngeUnified::SHADER_VERSION_SHADOW_PASS);
	}
	return OK;
}

RendererRD::ParticlesMeshLightSortRD *RenderAngeUnified::get_particles_mesh_light_sort_rd() const {
	RendererRD::ParticlesStorage *ps = RendererRD::ParticlesStorage::get_singleton();
	return ps ? ps->get_mesh_light_sort_rd() : nullptr;
}

RendererRD::ParticlesCollisionSceneRD *RenderAngeUnified::get_particles_collision_scene_rd() const {
	RendererRD::ParticlesStorage *ps = RendererRD::ParticlesStorage::get_singleton();
	return ps ? ps->get_collision_scene_rd() : nullptr;
}

bool RenderAngeUnified::_is_half_res_alpha_surface(const GeometryInstanceSurfaceDataCache *p_el) {
	if (!p_el || p_el->external_surface_index == UINT32_MAX || !p_el->owner || p_el->owner->force_alpha > 0.55f) {
		return false;
	}
	if (!p_el->shader || p_el->shader->uses_screen_texture) {
		return false;
	}
	if (p_el->shader->depth_draw == SceneShaderAngeUnified::ShaderData::DEPTH_DRAW_ALWAYS || p_el->shader->stencil_enabled) {
		return false;
	}
	const int bm = p_el->shader->blend_mode;
	return bm == SceneShaderAngeUnified::ShaderData::BLEND_MODE_MIX ||
			bm == SceneShaderAngeUnified::ShaderData::BLEND_MODE_PREMULTIPLIED_ALPHA ||
			bm == SceneShaderAngeUnified::ShaderData::BLEND_MODE_ADD;
}

void RenderAngeUnified::plan_order_preserving_alpha_runs(const uint8_t *p_half_flags, uint32_t p_count, uint32_t p_max_half_res_passes, LocalVector<AlphaDrawRun> &r_runs) {
	r_runs.clear();
	if (!p_half_flags || p_count == 0) {
		return;
	}

	// Step 1: Coalesce contiguous runs strictly preserving the sorted element order.
	for (uint32_t i = 0; i < p_count; ++i) {
		const bool want_half = (p_max_half_res_passes > 0u) && (p_half_flags[i] != 0u);
		if (!r_runs.is_empty() && r_runs[r_runs.size() - 1].use_half_res == want_half) {
			r_runs[r_runs.size() - 1].count += 1u;
		} else {
			AlphaDrawRun run;
			run.start = i;
			run.count = 1u;
			run.use_half_res = want_half;
			r_runs.push_back(run);
		}
	}

	// Step 2: Enforce bounded half-res pass count by demoting the smallest half-res runs to
	// full-res and coalescing adjacent full-res runs (zero element reordering).
	auto count_half_runs = [&]() -> uint32_t {
		uint32_t c = 0u;
		for (uint32_t r = 0; r < r_runs.size(); ++r) {
			if (r_runs[r].use_half_res) {
				++c;
			}
		}
		return c;
	};

	while (count_half_runs() > p_max_half_res_passes) {
		uint32_t victim = UINT32_MAX;
		for (uint32_t r = 0; r < r_runs.size(); ++r) {
			if (!r_runs[r].use_half_res) {
				continue;
			}
			if (victim == UINT32_MAX || r_runs[r].count < r_runs[victim].count) {
				victim = r;
			}
		}
		if (victim == UINT32_MAX) {
			break;
		}
		r_runs[victim].use_half_res = false;

		uint32_t write = 0u;
		for (uint32_t r = 0; r < r_runs.size(); ++r) {
			if (write > 0u && r_runs[write - 1u].use_half_res == r_runs[r].use_half_res) {
				r_runs[write - 1u].count += r_runs[r].count;
			} else {
				r_runs[write++] = r_runs[r];
			}
		}
		r_runs.resize(write);
	}
}

bool RenderAngeUnified::_is_auxiliary_warmup_viewport_size(const Size2i &p_internal_size) {
	return p_internal_size.x <= 64 && p_internal_size.y <= 64;
}

RID RenderAngeUnified::_resolve_scene_viewport(const RenderDataRD *p_render_data) {
	if (!p_render_data) {
		return RID();
	}
	RID scene_viewport = p_render_data->source_viewport.is_valid()
			? p_render_data->source_viewport
			: (p_render_data->get_native_camera_source().is_valid() ? p_render_data->get_native_camera_source()->get_viewport() : RID());
	if (scene_viewport.is_null() && p_render_data->render_buffers.is_valid() && p_render_data->render_buffers->get_render_target().is_valid()) {
		RendererRD::ParticlesStorage *ps = RendererRD::ParticlesStorage::get_singleton();
		RendererRD::ParticlesCollisionSceneRD *collision_scene = ps ? ps->get_collision_scene_rd() : nullptr;
		if (collision_scene) {
			scene_viewport = collision_scene->find_viewport_by_render_target(p_render_data->render_buffers->get_render_target());
		}
	}
	return scene_viewport;
}
