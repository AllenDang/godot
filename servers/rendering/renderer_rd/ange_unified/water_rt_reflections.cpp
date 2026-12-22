/**************************************************************************/
/*  water_rt_reflections.cpp                                              */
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

#include "water_rt_reflections.h"

#include "servers/rendering/renderer_rd/ange_unified/render_ange_unified.h"
#include "servers/rendering/renderer_rd/ange_unified/water_render_contract.h"
#include "servers/rendering/renderer_rd/storage_rd/mesh_storage.h"
#include "servers/rendering/renderer_scene_cull.h"
#include "servers/rendering/rendering_server_globals.h"

namespace RendererSceneRenderImplementation {

using namespace WaterRenderContract;

static InstanceRTData reflection_material(SceneShaderAngeUnified::MaterialData *p_material) {
	auto parameter = [&](const StringName &name) {
		Variant value = RendererRD::MaterialStorage::get_singleton()->material_get_param(p_material->get_material_rid(), name);
		return value.get_type() == Variant::NIL ? p_material->shader_data->get_default_parameter(name) : value;
	};
	auto scalar = [&](const StringName &name, float fallback) {
		const Variant value = parameter(name);
		return value.is_num() ? float(value) : fallback;
	};
	auto linear = [&](const StringName &name, const Color &fallback) {
		const Variant value = parameter(name);
		if (value.get_type() == Variant::COLOR) {
			return Color(value).srgb_to_linear();
		}
		if (value.get_type() == Variant::VECTOR4) {
			const Vector4 v = value;
			return Color(v.x, v.y, v.z);
		}
		if (value.get_type() == Variant::VECTOR3) {
			const Vector3 v = value;
			return Color(v.x, v.y, v.z);
		}
		return fallback;
	};
	const Color albedo = linear(SNAME("albedo"), Color(0.5, 0.5, 0.5));
	const Color emission = linear(SNAME("emission"), Color()) * scalar(SNAME("emission_energy"), 1.0f);
	return { { albedo.r, albedo.g, albedo.b, scalar(SNAME("roughness"), 1.0f) },
		{ emission.r, emission.g, emission.b, scalar(SNAME("metallic"), 0.0f) } };
}

uint32_t WaterRTReflections::build(const RenderDataRD *p_view, uint64_t p_frame) {
	RD *rd = RD::get_singleton();
	// RD frees a BLAS transitively with either of its input buffers on mesh_clear/free.
	for (auto it = surfaces.begin(); it;) {
		auto current = it;
		++it;
		if (!rd->acceleration_structure_is_valid(current->value.blas)) {
			surfaces.remove(current);
		}
	}
	if (quota_frame != p_frame) {
		quota_frame = p_frame;
		builds = 0;
	}
	const Vector3 eye = p_view->scene_data->cam_transform.origin;
	LocalVector<RenderGeometryInstance *> meshes;
	static_cast<RendererSceneCull *>(RSG::scene)->cull_reflection_meshes(p_view->sdfgi_update_data->scenario, AABB(eye, Vector3()).grow(rt_distance), p_view->scene_data->camera_visible_layers, meshes);
	using Surface = RenderAngeUnified::GeometryInstanceSurfaceDataCache;
	struct Candidate {
		float priority;
		Surface *surface;
	};
	LocalVector<Candidate> candidates;
	for (RenderGeometryInstance *mesh : meshes) {
		auto *instance = static_cast<RenderAngeUnified::GeometryInstanceAngeUnified *>(mesh);
		if (instance->mesh_instance.is_valid() || instance->data->skeleton.is_valid() || instance->force_alpha < 1.0f ||
				instance->parent_fade_alpha < 1.0f || instance->transform.basis.determinant() == 0) {
			continue;
		}
		const AABB &bounds = instance->transformed_aabb;
		const float priority = rt_priority(0.5f * bounds.size.length(), eye.distance_to(bounds.get_center()));
		if (priority <= 0.0f) {
			continue;
		}
		for (Surface *surface = instance->surface_caches; surface; surface = surface->next) {
			// Caches are prepended. Only the base pass contributes geometry.
			if ((surface->next && surface->next->surface == surface->surface) || !(surface->flags & Surface::FLAG_PASS_OPAQUE) ||
					surface->shader->single_layer_water || surface->shader->uses_vertex || surface->shader->uses_discard ||
					surface->shader->uses_override_position || surface->shader->writes_modelview_or_projection) {
				continue;
			}
			candidates.push_back({ priority, surface });
		}
	}

	RD::AccelerationStructureInstance instances[max_rt_instances];
	InstanceRTData data[max_rt_instances];
	auto append = [&](const Candidate &candidate, uint32_t slot) {
		Surface *surface = candidate.surface;
		RD::AccelerationStructureGeometry geometry;
		uint64_t revision;
		if (!RendererRD::MeshStorage::get_singleton()->mesh_surface_get_blas_input(surface->surface, geometry, revision)) {
			return false;
		}
		Transform3D transform = surface->owner->transform;
		if (geometry.vertex_format == RD::DATA_FORMAT_R16G16B16A16_UNORM) {
			const AABB &aabb = surface->compressed_aabb;
			if (!aabb.has_volume()) {
				return false;
			}
			transform *= Transform3D(Basis::from_scale(aabb.size), aabb.position);
		}
		CachedSurface *cached = surfaces.getptr(geometry.vertex_buffer);
		if (!cached || cached->revision != revision) {
			if (builds >= max_blas_per_frame || !rd->blas_format_supported(geometry.vertex_format)) {
				return false;
			}
			++builds;
			if (cached) {
				rd->free_rid(cached->blas);
				surfaces.erase(geometry.vertex_buffer);
			}
			RID blas = rd->blas_create({ &geometry, 1 }, RD::ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT);
			if (blas.is_null()) {
				return false;
			}
			if (rd->blas_build(blas) != OK) {
				rd->free_rid(blas);
				return false;
			}
			cached = &surfaces.insert(geometry.vertex_buffer, { blas, revision })->value;
		}
		auto &instance = instances[slot];
		instance.blas = cached->blas;
		instance.transform = transform;
		instance.id = slot;
		instance.mask = 0xff;
		instance.flags = RD::ACCELERATION_STRUCTURE_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT;
		data[slot] = reflection_material(surface->material);
		return true;
	};
	const uint32_t count = select_instances(candidates.ptr(), candidates.size(), append);
	if (!count) {
		tlas_built = false;
		last_count = 0;
		return 0;
	}
	// Canonicalize selected slot order by BLAS + transform so smooth camera motion within the
	// same active mesh set preserves an identical TLAS layout without per-frame BVH rebuilds.
	uint32_t order[max_rt_instances];
	for (uint32_t i = 0; i < count; ++i) {
		order[i] = i;
	}
	std::sort(order, order + count, [&](uint32_t a, uint32_t b) {
		const auto &ia = instances[a];
		const auto &ib = instances[b];
		if (ia.blas.get_id() != ib.blas.get_id()) {
			return ia.blas.get_id() < ib.blas.get_id();
		}
		if (ia.transform.origin.x != ib.transform.origin.x) {
			return ia.transform.origin.x < ib.transform.origin.x;
		}
		if (ia.transform.origin.y != ib.transform.origin.y) {
			return ia.transform.origin.y < ib.transform.origin.y;
		}
		if (ia.transform.origin.z != ib.transform.origin.z) {
			return ia.transform.origin.z < ib.transform.origin.z;
		}
		return a < b;
	});
	RD::AccelerationStructureInstance sorted_instances[max_rt_instances];
	InstanceRTData sorted_data[max_rt_instances];
	for (uint32_t i = 0; i < count; ++i) {
		sorted_instances[i] = instances[order[i]];
		sorted_instances[i].id = i;
		sorted_data[i] = data[order[i]];
	}
	if (tlas.is_null()) {
		tlas = rd->tlas_create(max_rt_instances, RD::ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT);
		materials = rd->storage_buffer_create(sizeof(data));
		tlas_built = false;
	}
	if (tlas.is_null() || materials.is_null()) {
		tlas_built = false;
		return 0;
	}
	bool instances_dirty = !tlas_built || count != last_count;
	bool materials_dirty = !tlas_built || count != last_count;
	if (!instances_dirty) {
		for (uint32_t i = 0; i < count; ++i) {
			const auto &a = sorted_instances[i];
			const auto &b = last_instances[i];
			if (a.blas != b.blas || a.id != b.id || a.mask != b.mask || a.flags != b.flags ||
					a.transform.origin != b.transform.origin ||
					a.transform.basis.rows[0] != b.transform.basis.rows[0] ||
					a.transform.basis.rows[1] != b.transform.basis.rows[1] ||
					a.transform.basis.rows[2] != b.transform.basis.rows[2]) {
				instances_dirty = true;
				break;
			}
		}
	}
	if (!materials_dirty) {
		materials_dirty = memcmp(sorted_data, last_materials, count * sizeof(InstanceRTData)) != 0;
	}
	if (materials_dirty) {
		if (rd->buffer_update(materials, 0, count * sizeof(InstanceRTData), sorted_data) != OK) {
			tlas_built = false;
			return 0;
		}
		memcpy(last_materials, sorted_data, count * sizeof(InstanceRTData));
	}
	if (instances_dirty) {
		if (rd->tlas_build(tlas, { sorted_instances, count }) != OK) {
			tlas_built = false;
			return 0;
		}
		for (uint32_t i = 0; i < count; ++i) {
			last_instances[i] = sorted_instances[i];
		}
	}
	tlas_built = true;
	last_count = count;
	return count;
}

void WaterRTReflections::free() {
	RD *rd = RD::get_singleton();
	if (tlas.is_valid()) {
		rd->free_rid(tlas);
	}
	if (materials.is_valid()) {
		rd->free_rid(materials);
	}
	tlas = materials = RID();
	tlas_built = false;
	last_count = 0;
	for (const auto &entry : surfaces) {
		if (rd->acceleration_structure_is_valid(entry.value.blas)) {
			rd->free_rid(entry.value.blas);
		}
	}
	surfaces.clear();
}

} // namespace RendererSceneRenderImplementation
