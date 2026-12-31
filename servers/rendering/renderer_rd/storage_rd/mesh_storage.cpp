/**************************************************************************/
/*  mesh_storage.cpp                                                      */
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

#include "mesh_storage.h"

#include "core/io/marshalls.h"
#include "core/object/callable_mp.h"
#ifdef TESTS_ENABLED
#include "core/os/os.h"

#include <cstdio>
#endif
#include "servers/rendering/render_capture_test_hooks.h" // IWYU pragma: keep
#include "servers/rendering/renderer_viewport.h"
#include "servers/rendering/rendering_server.h"
#include "servers/rendering/rendering_server_types.h"

#include "modules/modules_enabled.gen.h" // IWYU pragma: keep

using namespace RendererRD;

MeshStorage *MeshStorage::singleton = nullptr;

MeshStorage *MeshStorage::get_singleton() {
	return singleton;
}

#ifdef TESTS_ENABLED
MeshStorage::MeshStorage(NativeHoldTestTag) {
	singleton = this;
	native_hold_test_minimal = true;
}
#endif

MeshStorage::MeshStorage() {
	singleton = this;

	default_rd_storage_buffer = RD::get_singleton()->storage_buffer_create(sizeof(uint32_t) * 4);

	//default rd buffers
	{
		Vector<uint8_t> buffer;
		{
			buffer.resize(sizeof(float) * 3);
			{
				uint8_t *w = buffer.ptrw();
				float *fptr = reinterpret_cast<float *>(w);
				fptr[0] = 0.0;
				fptr[1] = 0.0;
				fptr[2] = 0.0;
			}
			mesh_default_rd_buffers[DEFAULT_RD_BUFFER_VERTEX] = RD::get_singleton()->vertex_buffer_create(buffer.size(), buffer);
		}

		{ //normal
			buffer.resize(sizeof(float) * 3);
			{
				uint8_t *w = buffer.ptrw();
				float *fptr = reinterpret_cast<float *>(w);
				fptr[0] = 1.0;
				fptr[1] = 0.0;
				fptr[2] = 0.0;
			}
			mesh_default_rd_buffers[DEFAULT_RD_BUFFER_NORMAL] = RD::get_singleton()->vertex_buffer_create(buffer.size(), buffer);
		}

		{ //tangent
			buffer.resize(sizeof(float) * 4);
			{
				uint8_t *w = buffer.ptrw();
				float *fptr = reinterpret_cast<float *>(w);
				fptr[0] = 1.0;
				fptr[1] = 0.0;
				fptr[2] = 0.0;
				fptr[3] = 0.0;
			}
			mesh_default_rd_buffers[DEFAULT_RD_BUFFER_TANGENT] = RD::get_singleton()->vertex_buffer_create(buffer.size(), buffer);
		}

		{ //color
			buffer.resize(sizeof(float) * 4);
			{
				uint8_t *w = buffer.ptrw();
				float *fptr = reinterpret_cast<float *>(w);
				fptr[0] = 1.0;
				fptr[1] = 1.0;
				fptr[2] = 1.0;
				fptr[3] = 1.0;
			}
			mesh_default_rd_buffers[DEFAULT_RD_BUFFER_COLOR] = RD::get_singleton()->vertex_buffer_create(buffer.size(), buffer);
		}

		{ //tex uv 1
			buffer.resize(sizeof(float) * 2);
			{
				uint8_t *w = buffer.ptrw();
				float *fptr = reinterpret_cast<float *>(w);
				fptr[0] = 0.0;
				fptr[1] = 0.0;
			}
			mesh_default_rd_buffers[DEFAULT_RD_BUFFER_TEX_UV] = RD::get_singleton()->vertex_buffer_create(buffer.size(), buffer);
		}
		{ //tex uv 2
			buffer.resize(sizeof(float) * 2);
			{
				uint8_t *w = buffer.ptrw();
				float *fptr = reinterpret_cast<float *>(w);
				fptr[0] = 0.0;
				fptr[1] = 0.0;
			}
			mesh_default_rd_buffers[DEFAULT_RD_BUFFER_TEX_UV2] = RD::get_singleton()->vertex_buffer_create(buffer.size(), buffer);
		}

		for (int i = 0; i < RSE::ARRAY_CUSTOM_COUNT; i++) {
			buffer.resize(sizeof(float) * 4);
			{
				uint8_t *w = buffer.ptrw();
				float *fptr = reinterpret_cast<float *>(w);
				fptr[0] = 0.0;
				fptr[1] = 0.0;
				fptr[2] = 0.0;
				fptr[3] = 0.0;
			}
			mesh_default_rd_buffers[DEFAULT_RD_BUFFER_CUSTOM0 + i] = RD::get_singleton()->vertex_buffer_create(buffer.size(), buffer);
		}

		{ //bones
			buffer.resize(sizeof(uint32_t) * 4);
			{
				uint8_t *w = buffer.ptrw();
				uint32_t *fptr = reinterpret_cast<uint32_t *>(w);
				fptr[0] = 0;
				fptr[1] = 0;
				fptr[2] = 0;
				fptr[3] = 0;
			}
			mesh_default_rd_buffers[DEFAULT_RD_BUFFER_BONES] = RD::get_singleton()->vertex_buffer_create(buffer.size(), buffer);
		}

		{ //weights
			buffer.resize(sizeof(float) * 4);
			{
				uint8_t *w = buffer.ptrw();
				float *fptr = reinterpret_cast<float *>(w);
				fptr[0] = 0.0;
				fptr[1] = 0.0;
				fptr[2] = 0.0;
				fptr[3] = 0.0;
			}
			mesh_default_rd_buffers[DEFAULT_RD_BUFFER_WEIGHTS] = RD::get_singleton()->vertex_buffer_create(buffer.size(), buffer);
		}
	}

	{
		Vector<String> skeleton_modes;
		skeleton_modes.push_back("\n#define MODE_2D\n");
		skeleton_modes.push_back("");

		skeleton_shader.shader.initialize(skeleton_modes);
		skeleton_shader.version = skeleton_shader.shader.version_create();
		for (int i = 0; i < SkeletonShader::SHADER_MODE_MAX; i++) {
			skeleton_shader.version_shader[i] = skeleton_shader.shader.version_get_shader(skeleton_shader.version, i);
			skeleton_shader.pipeline[i] = RD::get_singleton()->compute_pipeline_create(skeleton_shader.version_shader[i]);
		}

		{
			Vector<RD::Uniform> uniforms;
			{
				RD::Uniform u;
				u.binding = 0;
				u.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
				u.append_id(default_rd_storage_buffer);
				uniforms.push_back(u);
			}
			skeleton_shader.default_skeleton_uniform_set = RD::get_singleton()->uniform_set_create(uniforms, skeleton_shader.version_shader[0], SkeletonShader::UNIFORM_SET_SKELETON);
		}
	}
}

MeshStorage::~MeshStorage() {
#ifdef TESTS_ENABLED
	if (native_hold_test_minimal) {
		singleton = nullptr;
		return;
	}
#endif
	//def buffers
	for (int i = 0; i < DEFAULT_RD_BUFFER_MAX; i++) {
		RD::get_singleton()->free_rid(mesh_default_rd_buffers[i]);
	}

	skeleton_shader.shader.version_free(skeleton_shader.version);

	RD::get_singleton()->free_rid(default_rd_storage_buffer);

	singleton = nullptr;
}

bool MeshStorage::free(RID p_rid) {
	if (owns_mesh(p_rid)) {
		mesh_free(p_rid);
		return true;
	} else if (owns_mesh_instance(p_rid)) {
		mesh_instance_free(p_rid);
		return true;
	} else if (owns_multimesh(p_rid)) {
		multimesh_free(p_rid);
		return true;
	} else if (owns_skeleton(p_rid)) {
		skeleton_free(p_rid);
		return true;
	}

	return false;
}

/* MESH API */

void MeshStorage::_mesh_revision_advance(Mesh *p_mesh) {
	// Never wrap a new state onto an old revision. Exhausted owners remain
	// usable by ordinary renderer APIs, but cannot issue new selections.
	if (p_mesh->revision) {
		p_mesh->revision = p_mesh->revision == UINT64_MAX ? 0 : p_mesh->revision + 1;
	}
}

void MeshStorage::_mesh_invalidate_shadow_owners(Mesh *p_mesh) {
	for (Mesh *owner : p_mesh->shadow_owners) {
		// Preserve original notifications for every reverse entry, including
		// already cleared ones. Only actual source changes advance revision.
		if (owner->shadow_mesh.is_valid()) {
			DEV_ASSERT(!owner->selection_holds);
			owner->shadow_mesh = RID();
			_mesh_revision_advance(owner);
		}
		owner->dependency.changed_notify(Dependency::DEPENDENCY_CHANGED_MESH);
	}
}

Error MeshStorage::mesh_selection_acquire(RID p_rid, NativeSelectionLease &r_lease) {
	auto *rd = RD::get_singleton();
	if (!rd || !rd->native_immutable_is_render_thread()) {
		return ERR_UNAUTHORIZED;
	}
	if (r_lease.is_active()) {
		return ERR_ALREADY_IN_USE;
	}
	auto *mesh = mesh_owner.get_or_null(p_rid);
	if (!mesh || !mesh->surface_count) {
		return ERR_INVALID_PARAMETER;
	}
	if (!mesh->revision || mesh->selection_holds == UINT32_MAX) {
		return ERR_PARAMETER_RANGE_ERROR;
	}
	if (mesh->blend_shape_count || !mesh->instances.is_empty() || mesh->shadow_mesh.is_valid()) {
		return ERR_UNAVAILABLE;
	}
	for (uint32_t i = 0; i < mesh->surface_count; ++i) {
		const auto *surface = mesh->surfaces[i];
		if (surface->external || surface->immutable_retired || surface->skin_buffer.is_valid()) {
			return ERR_UNAVAILABLE;
		}
	}
	++mesh->selection_holds;
	r_lease.owner = this;
	r_lease.device = rd;
	r_lease.rid = p_rid;
	r_lease.generation = mesh->revision;
	return OK;
}

Error MeshStorage::mesh_selection_get_surface_observation(const NativeSelectionLease &lease, uint32_t surface, NativeSelectionSurfaceObservation &out) const {
	if (lease.owner != this || !lease.device || lease.device != RD::get_singleton() || !lease.device->native_immutable_is_render_thread()) {
		return ERR_UNAUTHORIZED;
	}
	const auto *mesh = mesh_owner.get_or_null(lease.rid);
	if (!mesh || !lease.generation || mesh->revision != lease.generation || !mesh->selection_holds || surface >= mesh->surface_count) {
		return ERR_INVALID_DATA;
	}
	const auto *source = mesh->surfaces[surface];
	if (!source || source->external || source->immutable_retired || source->skin_buffer.is_valid() ||
			!source->aabb.is_finite() || !source->aabb.get_end().is_finite()) {
		return ERR_UNAVAILABLE;
	}
	NativeSelectionSurfaceObservation observed;
	observed.mesh = lease.rid;
	observed.mesh_revision = lease.generation;
	observed.native_surface = surface;
	observed.bounds = source->aabb;
	observed.vertex_count = source->vertex_count;
	observed.index_count = source->index_count;
	observed.format = source->format;
	observed.primitive = source->primitive;
	out = observed;
	return OK;
}

Error MeshStorage::mesh_selection_release(NativeSelectionLease &r_lease) {
	if (r_lease.owner != this || !r_lease.device || r_lease.device != RD::get_singleton() || !r_lease.device->native_immutable_is_render_thread()) {
		return ERR_UNAUTHORIZED;
	}
	auto *mesh = mesh_owner.get_or_null(r_lease.rid);
	if (!mesh || !mesh->selection_holds || !r_lease.generation || mesh->revision != r_lease.generation) {
		return ERR_INVALID_DATA;
	}
	--mesh->selection_holds;
	r_lease.owner = nullptr;
	r_lease.device = nullptr;
	r_lease.rid = RID();
	r_lease.generation = 0;
	return OK;
}

RID MeshStorage::mesh_allocate() {
	return mesh_owner.allocate_rid();
}

void MeshStorage::mesh_initialize(RID p_rid) {
	mesh_owner.initialize_rid(p_rid, Mesh());
}

void MeshStorage::mesh_free(RID p_rid) {
	const Mesh *selected = mesh_owner.get_or_null(p_rid);
	ERR_FAIL_NULL(selected);
	ERR_FAIL_COND_MSG(selected->selection_holds, "Mesh selection must return before free.");
	mesh_clear(p_rid);
	mesh_set_shadow_mesh(p_rid, RID());
	Mesh *mesh = mesh_owner.get_or_null(p_rid);
	ERR_FAIL_NULL(mesh);

	mesh->dependency.deleted_notify(p_rid);
	if (mesh->instances.size()) {
		ERR_PRINT("deleting mesh with active instances");
	}
	_mesh_invalidate_shadow_owners(mesh);
	mesh_owner.free(p_rid);
}

void MeshStorage::mesh_set_blend_shape_count(RID p_mesh, int p_blend_shape_count) {
	ERR_FAIL_COND(p_blend_shape_count < 0);

	Mesh *mesh = mesh_owner.get_or_null(p_mesh);
	ERR_FAIL_NULL(mesh);
	ERR_FAIL_COND_MSG(mesh->selection_holds, "Mesh selection must return before mutation.");

	ERR_FAIL_COND(mesh->surface_count > 0); //surfaces already exist

	if (mesh->blend_shape_count != uint32_t(p_blend_shape_count)) {
		RendererUtilities::bump_static_shadow_mutation_epoch();
	}
	mesh->blend_shape_count = p_blend_shape_count;
	_mesh_revision_advance(mesh);
}

/// Returns stride
void MeshStorage::mesh_add_surface(RID p_mesh, const RenderingServerTypes::SurfaceData &p_surface) {
	Mesh *mesh = mesh_owner.get_or_null(p_mesh);
	ERR_FAIL_NULL(mesh);
	ERR_FAIL_COND_MSG(mesh->selection_holds, "Mesh selection must return before mutation.");

	ERR_FAIL_COND(mesh->surface_count == RSE::MAX_MESH_SURFACES);
	RendererUtilities::bump_gi_scene_mutation_epoch();
	RendererUtilities::bump_static_shadow_mutation_epoch();
	RendererUtilities::bump_mesh_mutation_epoch();

#ifdef DEBUG_ENABLED
	//do a validation, to catch errors first
	{
		uint32_t stride = 0;
		uint32_t attrib_stride = 0;
		uint32_t skin_stride = 0;

		for (int i = 0; i < RSE::ARRAY_WEIGHTS; i++) {
			if ((p_surface.format & (1ULL << i))) {
				switch (i) {
					case RSE::ARRAY_VERTEX: {
						if ((p_surface.format & RSE::ARRAY_FLAG_USE_2D_VERTICES) || (p_surface.format & RSE::ARRAY_FLAG_COMPRESS_ATTRIBUTES)) {
							stride += sizeof(float) * 2;
						} else {
							stride += sizeof(float) * 3;
						}

					} break;
					case RSE::ARRAY_NORMAL: {
						stride += sizeof(uint16_t) * 2;

					} break;
					case RSE::ARRAY_TANGENT: {
						if (!(p_surface.format & RSE::ARRAY_FLAG_COMPRESS_ATTRIBUTES)) {
							stride += sizeof(uint16_t) * 2;
						}
					} break;
					case RSE::ARRAY_COLOR: {
						attrib_stride += sizeof(uint32_t);
					} break;
					case RSE::ARRAY_TEX_UV: {
						if (p_surface.format & RSE::ARRAY_FLAG_COMPRESS_ATTRIBUTES) {
							attrib_stride += sizeof(uint16_t) * 2;
						} else {
							attrib_stride += sizeof(float) * 2;
						}

					} break;
					case RSE::ARRAY_TEX_UV2: {
						if (p_surface.format & RSE::ARRAY_FLAG_COMPRESS_ATTRIBUTES) {
							attrib_stride += sizeof(uint16_t) * 2;
						} else {
							attrib_stride += sizeof(float) * 2;
						}

					} break;
					case RSE::ARRAY_CUSTOM0:
					case RSE::ARRAY_CUSTOM1:
					case RSE::ARRAY_CUSTOM2:
					case RSE::ARRAY_CUSTOM3: {
						int idx = i - RSE::ARRAY_CUSTOM0;
						const uint32_t fmt_shift[RSE::ARRAY_CUSTOM_COUNT] = { RSE::ARRAY_FORMAT_CUSTOM0_SHIFT, RSE::ARRAY_FORMAT_CUSTOM1_SHIFT, RSE::ARRAY_FORMAT_CUSTOM2_SHIFT, RSE::ARRAY_FORMAT_CUSTOM3_SHIFT };
						uint32_t fmt = (p_surface.format >> fmt_shift[idx]) & RSE::ARRAY_FORMAT_CUSTOM_MASK;
						const uint32_t fmtsize[RSE::ARRAY_CUSTOM_MAX] = { 4, 4, 4, 8, 4, 8, 12, 16 };
						attrib_stride += fmtsize[fmt];

					} break;
					case RSE::ARRAY_WEIGHTS:
					case RSE::ARRAY_BONES: {
						//uses a separate array
						bool use_8 = p_surface.format & RSE::ARRAY_FLAG_USE_8_BONE_WEIGHTS;
						skin_stride += sizeof(int16_t) * (use_8 ? 16 : 8);
					} break;
				}
			}
		}

		int expected_size = stride * p_surface.vertex_count;
		ERR_FAIL_COND_MSG(expected_size != p_surface.vertex_data.size(), "Size of vertex data provided (" + itos(p_surface.vertex_data.size()) + ") does not match expected (" + itos(expected_size) + ")");

		int bs_expected_size = expected_size * mesh->blend_shape_count;

		ERR_FAIL_COND_MSG(bs_expected_size != p_surface.blend_shape_data.size(), "Size of blend shape data provided (" + itos(p_surface.blend_shape_data.size()) + ") does not match expected (" + itos(bs_expected_size) + ")");

		int expected_attrib_size = attrib_stride * p_surface.vertex_count;
		ERR_FAIL_COND_MSG(expected_attrib_size != p_surface.attribute_data.size(), "Size of attribute data provided (" + itos(p_surface.attribute_data.size()) + ") does not match expected (" + itos(expected_attrib_size) + ")");

		if ((p_surface.format & RSE::ARRAY_FORMAT_WEIGHTS) && (p_surface.format & RSE::ARRAY_FORMAT_BONES)) {
			expected_size = skin_stride * p_surface.vertex_count;
			ERR_FAIL_COND_MSG(expected_size != p_surface.skin_data.size(), "Size of skin data provided (" + itos(p_surface.skin_data.size()) + ") does not match expected (" + itos(expected_size) + ")");
		}
	}

#endif

	uint64_t surface_version = p_surface.format & (uint64_t(RSE::ARRAY_FLAG_FORMAT_VERSION_MASK) << RSE::ARRAY_FLAG_FORMAT_VERSION_SHIFT);
	RenderingServerTypes::SurfaceData new_surface = p_surface;
#ifdef DISABLE_DEPRECATED

	ERR_FAIL_COND_MSG(surface_version != RSE::ARRAY_FLAG_FORMAT_CURRENT_VERSION, "Surface version provided (" + itos(int(surface_version >> RSE::ARRAY_FLAG_FORMAT_VERSION_SHIFT)) + ") does not match current version (" + itos(RSE::ARRAY_FLAG_FORMAT_CURRENT_VERSION >> RSE::ARRAY_FLAG_FORMAT_VERSION_SHIFT) + ")");

#else

	if (surface_version != uint64_t(RSE::ARRAY_FLAG_FORMAT_CURRENT_VERSION)) {
		RS::get_singleton()->fix_surface_compatibility(new_surface);
		surface_version = new_surface.format & (RSE::ARRAY_FLAG_FORMAT_VERSION_MASK << RSE::ARRAY_FLAG_FORMAT_VERSION_SHIFT);
		ERR_FAIL_COND_MSG(surface_version != RSE::ARRAY_FLAG_FORMAT_CURRENT_VERSION,
				vformat("Surface version provided (%d) does not match current version (%d).",
						(surface_version >> RSE::ARRAY_FLAG_FORMAT_VERSION_SHIFT) & RSE::ARRAY_FLAG_FORMAT_VERSION_MASK,
						(RSE::ARRAY_FLAG_FORMAT_CURRENT_VERSION >> RSE::ARRAY_FLAG_FORMAT_VERSION_SHIFT) & RSE::ARRAY_FLAG_FORMAT_VERSION_MASK));
	}
#endif

	ERR_FAIL_COND_MSG(!new_surface.index_count && !new_surface.vertex_count, "Meshes must contain a vertex array, an index array, or both");

	Mesh::Surface *s = memnew(Mesh::Surface);

	s->format = new_surface.format;
	s->primitive = new_surface.primitive;
	// Source classification is admitted only for static 3D geometry with an
	// explicit bounded provenance record. This does not mint a capture lease.
	s->static_capture_supported =
			new_surface.skin_data.is_empty() && mesh->blend_shape_count == 0 &&
			!new_surface.vertex_data.is_empty() &&
			!new_surface.index_data.is_empty() &&
			!(new_surface.format & RSE::ARRAY_FLAG_USE_2D_VERTICES) &&
			new_surface.index_provenance_schema == 1 &&
			new_surface.index_provenance_kind != RenderingServerTypes::SurfaceData::IndexProvenanceKind::NONE &&
			new_surface.index_provenance_word_count == uint32_t(new_surface.index_provenance_words.size());
	if (s->static_capture_supported) {
		s->source_generation = 1;
		s->source_revision = 1;
	}

	const bool use_as_storage = (new_surface.skin_data.size() || mesh->blend_shape_count > 0);
	const bool requested_storage_buffer = (new_surface.format & RSE::ARRAY_FLAG_USE_STORAGE_BUFFER);
	const BitField<RD::BufferCreationBits> as_storage_flag = (use_as_storage || requested_storage_buffer) ? RD::BUFFER_CREATION_AS_STORAGE_BIT : 0;
	const BitField<RD::BufferCreationBits> requested_storage_flag = requested_storage_buffer ? RD::BUFFER_CREATION_AS_STORAGE_BIT : 0;
	BitField<RD::BufferCreationBits> build_flags = 0;
	if (new_surface.primitive == RSE::PRIMITIVE_TRIANGLES && !(new_surface.format & RSE::ARRAY_FLAG_USE_2D_VERTICES) && RD::get_singleton()->has_feature(RD::SUPPORTS_RAY_QUERY)) {
		build_flags.set_flag(RD::BUFFER_CREATION_DEVICE_ADDRESS_BIT);
		build_flags.set_flag(RD::BUFFER_CREATION_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT);
	}

	if (new_surface.vertex_data.size()) {
		// If we have an uncompressed surface that contains normals, but not tangents, we need to differentiate the array
		// from a compressed array in the shader. To do so, we allow the normal to read 4 components out of the buffer
		// But only give it 2 components per normal. So essentially, each vertex reads the next normal in normal.zw.
		// This allows us to avoid adding a shader permutation, and avoid passing dummy tangents. Since the stride is kept small
		// this should still be a net win for bandwidth.
		// If we do this, then the last normal will read past the end of the array. So we need to pad the array with dummy data.
		if (!(new_surface.format & RSE::ARRAY_FLAG_COMPRESS_ATTRIBUTES) && (new_surface.format & RSE::ARRAY_FORMAT_NORMAL) && !(new_surface.format & RSE::ARRAY_FORMAT_TANGENT)) {
			// Unfortunately, we need to copy the buffer, which is fine as doing a resize triggers a CoW anyway.
			Vector<uint8_t> new_vertex_data;
			new_vertex_data.resize_initialized(new_surface.vertex_data.size() + sizeof(uint16_t) * 2);
			memcpy(new_vertex_data.ptrw(), new_surface.vertex_data.ptr(), new_surface.vertex_data.size());
			s->vertex_buffer = RD::get_singleton()->vertex_buffer_create(new_vertex_data.size(), new_vertex_data, as_storage_flag | build_flags);
			s->vertex_buffer_size = new_vertex_data.size();
		} else {
			s->vertex_buffer = RD::get_singleton()->vertex_buffer_create(new_surface.vertex_data.size(), new_surface.vertex_data, as_storage_flag | build_flags);
			s->vertex_buffer_size = new_surface.vertex_data.size();
		}
		if (!s->vertex_buffer.is_valid()) {
			_mesh_surface_dispose(s);
			return;
		}
	}

	if (new_surface.attribute_data.size()) {
		s->attribute_buffer = RD::get_singleton()->vertex_buffer_create(new_surface.attribute_data.size(), new_surface.attribute_data, requested_storage_flag);
		s->attribute_buffer_size = new_surface.attribute_data.size();
		if (!s->attribute_buffer.is_valid()) {
			_mesh_surface_dispose(s);
			return;
		}
	}
	if (new_surface.skin_data.size()) {
		s->skin_buffer = RD::get_singleton()->vertex_buffer_create(new_surface.skin_data.size(), new_surface.skin_data, as_storage_flag);
		s->skin_buffer_size = new_surface.skin_data.size();
		if (!s->skin_buffer.is_valid()) {
			_mesh_surface_dispose(s);
			return;
		}
	}

	s->vertex_count = new_surface.vertex_count;

	if (new_surface.index_count) {
		bool is_index_16 = new_surface.vertex_count <= 65536 && new_surface.vertex_count > 0;

		s->index_buffer = RD::get_singleton()->index_buffer_create(new_surface.index_count, is_index_16 ? RD::INDEX_BUFFER_FORMAT_UINT16 : RD::INDEX_BUFFER_FORMAT_UINT32, new_surface.index_data, false, requested_storage_flag | build_flags);
		if (!s->index_buffer.is_valid()) {
			_mesh_surface_dispose(s);
			return;
		}
		s->index_buffer_size = new_surface.index_data.size();
		s->index_count = new_surface.index_count;
		s->index_array = RD::get_singleton()->index_array_create(s->index_buffer, 0, s->index_count);
		if (!s->index_array.is_valid()) {
			_mesh_surface_dispose(s);
			return;
		}
		if (new_surface.lods.size()) {
			s->lods = memnew_arr(Mesh::Surface::LOD, new_surface.lods.size());
			s->lod_count = new_surface.lods.size();

			for (int i = 0; i < new_surface.lods.size(); i++) {
				uint32_t indices = new_surface.lods[i].index_data.size() / (is_index_16 ? 2 : 4);
				s->lods[i].index_buffer = RD::get_singleton()->index_buffer_create(indices, is_index_16 ? RD::INDEX_BUFFER_FORMAT_UINT16 : RD::INDEX_BUFFER_FORMAT_UINT32, new_surface.lods[i].index_data, false, build_flags);
				if (!s->lods[i].index_buffer.is_valid()) {
					_mesh_surface_dispose(s);
					return;
				}
				s->lods[i].index_buffer_size = new_surface.lods[i].index_data.size();
				s->lods[i].index_array = RD::get_singleton()->index_array_create(s->lods[i].index_buffer, 0, indices);
				if (!s->lods[i].index_array.is_valid()) {
					_mesh_surface_dispose(s);
					return;
				}
				s->lods[i].edge_length = new_surface.lods[i].edge_length;
				s->lods[i].index_count = indices;
			}
		}
	}

	s->aabb = new_surface.aabb;
	s->bone_aabbs = new_surface.bone_aabbs; //only really useful for returning them.
	s->mesh_to_skeleton_xform = p_surface.mesh_to_skeleton_xform;

	s->uv_scale = new_surface.uv_scale;

	if (mesh->blend_shape_count > 0) {
		s->blend_shape_buffer = RD::get_singleton()->storage_buffer_create(new_surface.blend_shape_data.size(), new_surface.blend_shape_data);
		s->blend_shape_buffer_size = new_surface.blend_shape_data.size();
		if (new_surface.blend_shape_data.size() && !s->blend_shape_buffer.is_valid()) {
			_mesh_surface_dispose(s);
			return;
		}
	}

	if (use_as_storage) {
		Vector<RD::Uniform> uniforms;
		{
			RD::Uniform u;
			u.binding = 0;
			u.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
			if (s->vertex_buffer.is_valid()) {
				u.append_id(s->vertex_buffer);
			} else {
				u.append_id(default_rd_storage_buffer);
			}
			uniforms.push_back(u);
		}
		{
			RD::Uniform u;
			u.binding = 1;
			u.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
			if (s->skin_buffer.is_valid()) {
				u.append_id(s->skin_buffer);
			} else {
				u.append_id(default_rd_storage_buffer);
			}
			uniforms.push_back(u);
		}
		{
			RD::Uniform u;
			u.binding = 2;
			u.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
			if (s->blend_shape_buffer.is_valid()) {
				u.append_id(s->blend_shape_buffer);
			} else {
				u.append_id(default_rd_storage_buffer);
			}
			uniforms.push_back(u);
		}

		s->uniform_set = RD::get_singleton()->uniform_set_create(uniforms, skeleton_shader.version_shader[0], SkeletonShader::UNIFORM_SET_SURFACE);
		if (!s->uniform_set.is_valid()) {
			_mesh_surface_dispose(s);
			return;
		}
	}

	if (mesh->surface_count == 0) {
		mesh->aabb = new_surface.aabb;
	} else {
		mesh->aabb.merge_with(new_surface.aabb);
	}
	mesh->skeleton_aabb_version = 0;

	s->material = new_surface.material;

	mesh->surfaces = (Mesh::Surface **)memrealloc(mesh->surfaces, sizeof(Mesh::Surface *) * (mesh->surface_count + 1));
	mesh->surfaces[mesh->surface_count] = s;
	if (new_surface.format & RSE::ARRAY_FORMAT_BONES) {
		mesh->has_bone_weights = true;
	}
	mesh->surface_count++;
	_mesh_revision_advance(mesh);

	for (MeshInstance *mi : mesh->instances) {
		_mesh_instance_add_surface(mi, mesh, mesh->surface_count - 1);
	}

	_multimesh_mesh_changed(mesh);
	mesh->dependency.changed_notify(Dependency::DEPENDENCY_CHANGED_MESH);

	_mesh_invalidate_shadow_owners(mesh);

	mesh->material_cache.clear();
}

Error MeshStorage::mesh_add_external_surface(RID p_mesh, const ExternalSurfaceDescriptor &p_surface, uint32_t &r_surface_index, uint64_t &r_generation) {
	return _mesh_add_external_surface(p_mesh, p_surface, r_surface_index, r_generation, false);
}

Error MeshStorage::_mesh_add_generated_indexed144_surface(RID p_mesh, ExternalSurfaceDescriptor p_surface,
		const NativeDisposalWitness &p_vertices, const NativeDisposalWitness &p_indices, uint32_t &r_surface_index) {
	auto *device = RD::get_singleton();
	if (!device || !device->native_immutable_is_render_thread()) {
		return ERR_UNAUTHORIZED;
	}
	p_surface.current_allocation_generation = device->_generated_indexed144_backing_serial(p_surface.current_vertex_buffer, p_vertices, false);
	if (!p_surface.current_allocation_generation || !device->_generated_indexed144_backing_serial(p_surface.index_buffer, p_indices, true)) {
		return ERR_INVALID_DATA;
	}
	uint64_t generation = 0;
	return _mesh_add_external_surface(p_mesh, p_surface, r_surface_index, generation, true);
}

Error MeshStorage::_mesh_add_external_surface(RID p_mesh, const ExternalSurfaceDescriptor &p_surface, uint32_t &r_surface_index, uint64_t &r_generation, bool p_no_motion) {
	Mesh *mesh = mesh_owner.get_or_null(p_mesh);
	ERR_FAIL_NULL_V(mesh, ERR_DOES_NOT_EXIST);
	if (mesh->selection_holds) {
		return ERR_BUSY;
	}
	ERR_FAIL_COND_V(mesh->surface_count == RSE::MAX_MESH_SURFACES, ERR_OUT_OF_MEMORY);
	ERR_FAIL_COND_V(p_surface.vertex_count == 0 || p_surface.index_count == 0, ERR_INVALID_PARAMETER);
	ERR_FAIL_COND_V(p_surface.primitive != RSE::PRIMITIVE_TRIANGLES || mesh->blend_shape_count != 0 || !mesh->instances.is_empty(), ERR_INVALID_PARAMETER);
	ERR_FAIL_COND_V(p_surface.current_vertex_buffer.is_null() || p_surface.index_buffer.is_null() || p_surface.index_array.is_null(), ERR_INVALID_PARAMETER);
	ERR_FAIL_COND_V(p_surface.material.is_null() || !p_surface.generation || !p_surface.current_allocation_generation, ERR_INVALID_PARAMETER);
	const uint64_t vertex_bytes = uint64_t(p_surface.vertex_count) * 144;
	if (p_no_motion) {
		ERR_FAIL_COND_V(p_surface.previous_allocation_generation || p_surface.previous_vertex_buffer_size, ERR_INVALID_PARAMETER);
	} else {
		ERR_FAIL_COND_V(!p_surface.previous_allocation_generation || p_surface.current_allocation_generation == p_surface.previous_allocation_generation ||
						p_surface.previous_vertex_buffer_size < vertex_bytes,
				ERR_INVALID_PARAMETER);
	}
	ERR_FAIL_COND_V(p_surface.vertex_buffer_size < vertex_bytes || p_surface.index_buffer_size < uint64_t(p_surface.index_count) * sizeof(uint32_t), ERR_INVALID_PARAMETER);
	ERR_FAIL_COND_V(!RD::get_singleton()->_validate_external_indexed_surface_buffers(p_surface.current_vertex_buffer, p_surface.previous_vertex_buffer,
							p_surface.index_buffer, p_surface.index_array, p_surface.vertex_count, p_surface.index_count, p_no_motion),
			ERR_INVALID_PARAMETER);

	Mesh::Surface *surface = memnew(Mesh::Surface);
	surface->external = true;
	surface->format = RSE::ARRAY_FORMAT_VERTEX | RSE::ARRAY_FORMAT_NORMAL | RSE::ARRAY_FORMAT_TANGENT | RSE::ARRAY_FORMAT_COLOR | RSE::ARRAY_FORMAT_TEX_UV | RSE::ARRAY_FORMAT_TEX_UV2 | RSE::ARRAY_FORMAT_CUSTOM0 | RSE::ARRAY_FORMAT_CUSTOM1 | RSE::ARRAY_FORMAT_CUSTOM2 | RSE::ARRAY_FORMAT_CUSTOM3 | RSE::ARRAY_FORMAT_INDEX;
	for (uint32_t shift : { RSE::ARRAY_FORMAT_CUSTOM0_SHIFT, RSE::ARRAY_FORMAT_CUSTOM1_SHIFT, RSE::ARRAY_FORMAT_CUSTOM2_SHIFT, RSE::ARRAY_FORMAT_CUSTOM3_SHIFT }) {
		surface->format |= uint64_t(RSE::ARRAY_CUSTOM_RGBA_FLOAT) << shift;
	}

	surface->external_generation = p_surface.generation;
	surface->current_allocation_generation = p_surface.current_allocation_generation;
	surface->previous_allocation_generation = p_surface.previous_allocation_generation;
	surface->primitive = p_surface.primitive;
	surface->vertex_count = p_surface.vertex_count;
	surface->vertex_buffer = p_surface.current_vertex_buffer;
	surface->previous_vertex_buffer = p_surface.previous_vertex_buffer;
	surface->vertex_buffer_size = p_surface.vertex_buffer_size;
	surface->index_buffer = p_surface.index_buffer;
	surface->index_buffer_size = p_surface.index_buffer_size;
	surface->index_count = p_surface.index_count;
	surface->index_array = p_surface.index_array;
	surface->material = p_surface.material;
	surface->aabb = p_surface.aabb;

	Mesh::Surface **new_surfaces = (Mesh::Surface **)memrealloc(mesh->surfaces, sizeof(Mesh::Surface *) * (mesh->surface_count + 1));
	if (!new_surfaces) {
		memdelete(surface);
		return ERR_OUT_OF_MEMORY;
	}
	mesh->surfaces = new_surfaces;
	if (mesh->surface_count == 0) {
		mesh->aabb = p_surface.aabb;
	} else {
		mesh->aabb.merge_with(p_surface.aabb);
	}
	mesh->skeleton_aabb_version = 0;
	mesh->surfaces[mesh->surface_count] = surface;
	r_surface_index = mesh->surface_count++;
	_mesh_revision_advance(mesh);
	r_generation = surface->external_generation;
	_multimesh_mesh_changed(mesh);
	mesh->dependency.changed_notify(Dependency::DEPENDENCY_CHANGED_MESH);
	_mesh_invalidate_shadow_owners(mesh);
	mesh->material_cache.clear();
	return OK;
}

void MeshStorage::_mesh_surface_get_external_arrays(Mesh::Surface *s, uint64_t p_input_mask, bool p_input_motion_vectors, bool p_point_size_emulated, RID &r_vertex_array_rd, RD::VertexFormatID &r_vertex_format) {
	r_vertex_array_rd = RID();
	r_vertex_format = 0;
	if (p_input_motion_vectors && s->previous_vertex_buffer.is_null()) {
		return;
	}
	s->version_lock.lock();
	for (uint32_t i = 0; i < s->version_count; i++) {
		const Mesh::Surface::Version &version = s->versions[i];
		if (version.input_mask == p_input_mask && version.input_motion_vectors == p_input_motion_vectors && version.point_size_emulated == p_point_size_emulated && version.current_allocation_generation == s->current_allocation_generation && version.previous_allocation_generation == s->previous_allocation_generation) {
			r_vertex_format = version.vertex_format;
			r_vertex_array_rd = version.vertex_array;
			s->version_lock.unlock();
			return;
		}
	}
	if (s->output_directory_holds) {
		s->version_lock.unlock();
		return;
	}
	if (s->version_count == UINT32_MAX || uint64_t(s->version_count + 1) > SIZE_MAX / sizeof(Mesh::Surface::Version)) {
		s->version_lock.unlock();
		return;
	}
	Mesh::Surface::Version candidate;
	_mesh_surface_generate_external_version(candidate, s, p_input_mask, p_input_motion_vectors, p_point_size_emulated);
	if (candidate.vertex_array.is_null()) {
		s->version_lock.unlock();
		return;
	}
	auto *versions = static_cast<Mesh::Surface::Version *>(memrealloc(s->versions, sizeof(Mesh::Surface::Version) * (s->version_count + 1)));
	if (!versions) {
		s->version_lock.unlock();
		RD::get_singleton()->free_rid(candidate.vertex_array);
		return;
	}
	s->versions = versions;
	s->versions[s->version_count++] = candidate;
	r_vertex_format = candidate.vertex_format;
	r_vertex_array_rd = candidate.vertex_array;
	s->version_lock.unlock();
}

Error MeshStorage::_mesh_surface_external_vertex_attributes(uint64_t p_input_mask, bool p_input_motion_vectors, Vector<RD::VertexAttribute> &attributes) {
	const uint64_t supported_inputs = ((1ull << 10) - 1) | (p_input_motion_vectors ? (7ull << 12) : 0);
	if (p_input_mask & ~supported_inputs) {
		return ERR_UNAVAILABLE;
	}
	attributes.clear();
	auto add = [&attributes](uint32_t p_location, uint32_t p_binding, uint32_t p_offset, RD::DataFormat p_format) {
		RD::VertexAttribute a;
		a.binding = p_binding;
		a.location = p_location;
		a.offset = p_offset;
		a.format = p_format;
		a.stride = 144;
		a.frequency = RD::VERTEX_FREQUENCY_VERTEX;
		attributes.push_back(a);
	};
	add(0, 0, 0, RD::DATA_FORMAT_R32G32B32A32_SFLOAT);
	add(1, 0, 16, RD::DATA_FORMAT_R32G32B32A32_SFLOAT);
	add(2, 0, 32, RD::DATA_FORMAT_R32G32B32A32_SFLOAT);
	add(3, 0, 48, RD::DATA_FORMAT_R32G32B32A32_SFLOAT);
	add(4, 0, 64, RD::DATA_FORMAT_R32G32_SFLOAT);
	add(5, 0, 72, RD::DATA_FORMAT_R32G32_SFLOAT);
	for (uint32_t i = 0; i < 4; i++) {
		add(6 + i, 0, 80 + i * 16, RD::DATA_FORMAT_R32G32B32A32_SFLOAT);
	}
	if (p_input_motion_vectors) {
		add(12, 1, 0, RD::DATA_FORMAT_R32G32B32A32_SFLOAT);
		add(13, 1, 16, RD::DATA_FORMAT_R32G32B32A32_SFLOAT);
		add(14, 1, 32, RD::DATA_FORMAT_R32G32B32A32_SFLOAT);
	}
	return OK;
}

RD::VertexFormatID MeshStorage::_mesh_surface_generate_external_vertex_format(uint64_t p_input_mask, bool p_input_motion_vectors) {
	Vector<RD::VertexAttribute> attributes;
	ERR_FAIL_COND_V(_mesh_surface_external_vertex_attributes(p_input_mask, p_input_motion_vectors, attributes) != OK, 0);
	return RD::get_singleton()->vertex_format_create(attributes);
}

void MeshStorage::_mesh_surface_external_vertex_bindings(Mesh::Surface *s, bool p_input_motion_vectors, Vector<RID> &r_buffers) {
	r_buffers.clear();
	r_buffers.push_back(s->vertex_buffer);
	if (p_input_motion_vectors) {
		r_buffers.push_back(s->previous_vertex_buffer);
	}
}

void MeshStorage::_mesh_surface_generate_external_version(Mesh::Surface::Version &v, Mesh::Surface *s, uint64_t p_input_mask, bool p_input_motion_vectors, bool p_point_size_emulated) {
	v.vertex_format = _mesh_surface_generate_external_vertex_format(p_input_mask, p_input_motion_vectors);
	if (!v.vertex_format) {
		v.vertex_array = RID();
		return;
	}
	Vector<RID> buffers;
	_mesh_surface_external_vertex_bindings(s, p_input_motion_vectors, buffers);
	v.vertex_array = RD::get_singleton()->vertex_array_create(s->vertex_count, v.vertex_format, buffers);
	v.input_mask = p_input_mask;
	v.input_motion_vectors = p_input_motion_vectors;
	v.point_size_emulated = p_point_size_emulated;
	v.current_allocation_generation = s->current_allocation_generation;
	v.previous_allocation_generation = s->previous_allocation_generation;
}

Error MeshStorage::mesh_surface_source_hold_acquire(RID mesh_rid, uint32_t index, NativeSurfaceHold &out) {
	return _mesh_surface_source_hold_acquire(mesh_rid, index, out, false);
}

Error MeshStorage::_mesh_surface_source_hold_acquire(RID mesh_rid, uint32_t index, NativeSurfaceHold &out, bool p_no_motion) {
	auto *device = RD::get_singleton();
	if (!device || !device->native_immutable_is_render_thread()) {
		return ERR_UNAUTHORIZED;
	}
	if (device->draw_list.active || device->compute_list.active || device->raytracing_list.active || device->draw_graph.has_driver_callbacks() || device->production_finalization_started.load(std::memory_order_acquire)) {
		return ERR_BUSY;
	}
	auto *mesh = mesh_owner.get_or_null(mesh_rid);
	if (!mesh || index >= mesh->surface_count) {
		return ERR_DOES_NOT_EXIST;
	}
	auto *surface = mesh->surfaces[index];
	if (out.device || surface->immutable_retired || surface->immutable_holds == UINT32_MAX) {
		return ERR_INVALID_PARAMETER;
	}
	if (surface->external != p_no_motion || (p_no_motion && (surface->previous_vertex_buffer.is_valid() || surface->index_array.is_null())) ||
			mesh->blend_shape_count || !mesh->instances.is_empty() || surface->skin_buffer.is_valid()) {
		return ERR_UNAVAILABLE;
	}
	if (!surface->vertex_count || surface->vertex_buffer.is_null() || (surface->index_count && surface->index_buffer.is_null())) {
		return ERR_INVALID_DATA;
	}
	// Source retention must not create a shader input-mask Version. Later exact
	// native preparation derives that Version from this same retained Surface.
	RID roots[3];
	uint32_t root_count = 0;
	for (RID root : { surface->vertex_buffer, p_no_motion ? surface->index_array : surface->attribute_buffer, surface->index_buffer }) {
		if (root.is_valid()) {
			roots[root_count++] = root;
		}
	}
	// Initial uploads can be complete while the original buffers still name
	// their worker. Settle only those completed associations before retention.
	{
		MutexLock rd_lock(device->_thread_safe_);
		if (device->native_renderer_recording_window_available()) {
			for (uint32_t i = 0; i < root_count; ++i) {
				device->_settle_completed_mesh_buffer_upload_locked(roots[i]);
			}
		}
	}
	const Error error = device->native_immutable_hold_acquire(VectorView<RID>(roots, root_count), out.physical, root_count);
	if (error != OK) {
		return error;
	}
	++surface->immutable_holds;
	out.surface = surface;
	out.device = device;
	out.index_array = surface->index_array;
	out.current_generation = surface->current_allocation_generation;
	out.vertex_count = surface->vertex_count;
	out.index_count = surface->index_count;
	out.surface_format = surface->format;
	out.surface_aabb = surface->aabb;
	out.surface_uv_scale = surface->uv_scale;
	out.primitive = surface->primitive;
	out.material = surface->material;
	return OK;
}

bool MeshStorage::_mesh_generated_source_matches(RID p_mesh, uint32_t p_surface, const NativeSurfaceHold &p_hold) const {
	const Mesh *mesh = mesh_owner.get_or_null(p_mesh);
	return mesh && p_surface < mesh->surface_count && p_hold.is_external() && !p_hold.physical_transferred &&
			p_hold.surface == mesh->surfaces[p_surface] && p_hold.surface->previous_vertex_buffer.is_null();
}

Error MeshStorage::mesh_surface_hold_acquire(RID mesh_rid, uint32_t index, uint64_t mask, bool motion, bool point_size, uint32_t lod, NativeSurfaceHold &out) {
	auto *device = RD::get_singleton();
	if (!device || !device->native_immutable_is_render_thread()) {
		return ERR_UNAUTHORIZED;
	}
	if (device->draw_list.active || device->compute_list.active || device->raytracing_list.active || device->draw_graph.has_driver_callbacks() || device->production_finalization_started.load(std::memory_order_acquire)) {
		return ERR_BUSY;
	}
	auto *mesh = mesh_owner.get_or_null(mesh_rid);
	if (!mesh || index >= mesh->surface_count) {
		return ERR_DOES_NOT_EXIST;
	}
	if (out.device || mesh->surfaces[index]->immutable_retired || lod > mesh->surfaces[index]->lod_count) {
		return ERR_INVALID_PARAMETER;
	}
	if (point_size || mesh->blend_shape_count || !mesh->instances.is_empty() || mesh->surfaces[index]->skin_buffer.is_valid()) {
		return ERR_UNAVAILABLE;
	}
	RID array;
	RD::VertexFormatID format = 0;
	mesh_surface_get_vertex_arrays_and_format(mesh->surfaces[index], mask, motion, point_size, array, format);
	if (array.is_null() || !format) {
		return ERR_CANT_CREATE;
	}
	return _mesh_surface_hold_acquire(mesh->surfaces[index], mask, motion, point_size, lod, out);
}

void MeshStorage::mesh_surface_settle_completed_fallback_uploads(const NativeSurfaceHold &source, uint64_t mask) {
	auto *device = source.device;
	auto *storage = get_singleton();
	auto *surface = source.surface;
	if (!device || device != RD::get_singleton() || !storage || !device->native_immutable_is_render_thread() ||
			!surface || !source.is_valid() || source.physical_transferred || source.metadata_returned || source.metadata_return_active ||
			!surface->immutable_holds || surface->immutable_holds == UINT32_MAX || surface->external || surface->skin_buffer.is_valid()) {
		return;
	}

	// The retained ordinary surface and ready shader mask select the same
	// fallback owners used by the immutable plan and actual VA factory.
	uint32_t stride = 0;
	const auto attributes = _mesh_surface_vertex_attributes(surface->format, mask, false, false, false, stride);
	Vector<RID> buffers;
	Vector<uint64_t> offsets;
	storage->_mesh_surface_vertex_bindings(surface, mask, false, stride, buffers, offsets);
	if (attributes.size() != buffers.size()) {
		return;
	}
	MutexLock rd_lock(device->_thread_safe_);
	if (!device->native_renderer_recording_window_available()) {
		return;
	}
	for (int i = 0; i < attributes.size(); ++i) {
		const uint32_t location = attributes[i].location;
		if (location < DEFAULT_RD_BUFFER_MAX && buffers[i] == storage->mesh_default_rd_buffers[location]) {
			device->_settle_completed_mesh_buffer_upload_locked(buffers[i]);
		}
	}
}

Error MeshStorage::mesh_surface_hold_plan_vertex_array(const NativeSurfaceHold &source, uint64_t mask, bool motion, bool point_size, uint32_t lod, NativeVertexArrayPlan &out) {
#ifdef TESTS_ENABLED
	const OS *os = OS::get_singleton();
	const bool trace_enabled = os && os->get_environment("ANGE_TEST_STAGED_MOBILE_PIPELINE_PHASE") == "1";
	auto trace_unavailable = [&](const char *p_stage) {
		if (trace_enabled) {
			std::fprintf(stdout, "STAGED_MOBILE_VERTEX_PREFLIGHT stage=%s error=%d\n", p_stage, int(ERR_UNAVAILABLE));
			std::fflush(stdout);
		}
	};
#endif
	out = NativeVertexArrayPlan();
	RenderingDevice *device = source.device;
	if (!device || device != RD::get_singleton() || !device->native_immutable_is_render_thread()) {
		return ERR_UNAUTHORIZED;
	}
	if (!source.surface || !source.is_valid() || source.physical_transferred || source.metadata_returned || source.metadata_return_active || !source.surface->immutable_holds || source.surface->immutable_holds == UINT32_MAX) {
		return ERR_INVALID_PARAMETER;
	}
	if ((motion && (!source.surface->external || source.surface->previous_vertex_buffer.is_null())) || point_size || lod || source.surface->skin_buffer.is_valid()) {
#ifdef TESTS_ENABLED
		trace_unavailable("mesh_unsupported_layout");
#endif
		return ERR_UNAVAILABLE;
	}
	if (device->draw_list.active || device->compute_list.active || device->raytracing_list.active || device->draw_graph.has_driver_callbacks() || device->production_finalization_started.load(std::memory_order_acquire)) {
		return ERR_BUSY;
	}
	MeshStorage *storage = get_singleton();
	if (!storage) {
#ifdef TESTS_ENABLED
		trace_unavailable("mesh_storage");
#endif
		return ERR_UNAVAILABLE;
	}
	Mesh::Surface *s = source.surface;
	// Same order as Version factories: Surface first; never acquire it under RD.
	s->version_lock.lock();
	struct VersionUnlock {
		SpinLock &spin;
		~VersionUnlock() { spin.unlock(); }
	} unlock{ s->version_lock };
	NativeVertexArrayPlan plan;
	bool matched_version = false;
	for (uint32_t i = 0; i < s->version_count; ++i) {
		const Mesh::Surface::Version &version = s->versions[i];
		if (version.input_mask != mask || version.input_motion_vectors != motion || version.point_size_emulated) {
			continue;
		}
		if (s->external && (version.current_allocation_generation != s->current_allocation_generation || version.previous_allocation_generation != s->previous_allocation_generation)) {
			continue;
		}
		matched_version = true;
		plan.existing_vertex_array = version.vertex_array;
		plan.existing_vertex_format = version.vertex_format;
		break;
	}
	// A failed published Version is cached by the actual factory lookup; it
	// cannot be represented as a future VA that derive would create.
	if (matched_version && (plan.existing_vertex_array.is_null() || !plan.existing_vertex_format)) {
		return ERR_CANT_CREATE;
	}
	if (!matched_version) {
		if (s->output_directory_holds) {
#ifdef TESTS_ENABLED
			trace_unavailable("mesh_directory");
#endif
			return ERR_UNAVAILABLE;
		}
		if (s->version_count == UINT32_MAX || uint64_t(s->version_count + 1) > SIZE_MAX / sizeof(Mesh::Surface::Version)) {
			return ERR_OUT_OF_MEMORY;
		}
	}
	plan.vertex_count = s->vertex_count;
	if (s->external) {
		const Error error = _mesh_surface_external_vertex_attributes(mask, motion, plan.attributes);
		if (error != OK) {
			return error;
		}
		_mesh_surface_external_vertex_bindings(s, motion, plan.buffers);
	} else {
		uint32_t position_stride = 0;
		plan.attributes = _mesh_surface_vertex_attributes(s->format, mask, false, false, false, position_stride);
		storage->_mesh_surface_vertex_bindings(s, mask, false, position_stride, plan.buffers, plan.offsets);
	}
	// Minimal native fixtures bypass eager default creation. Never invent roots.
	for (const RID &buffer : plan.buffers) {
		if (buffer.is_null()) {
			return ERR_INVALID_DATA;
		}
	}
	// Keep raw attribute bindings for the factory's original cache key. Only
	// direct VB eligibility is checked here; existing VA/IA and full G remain
	// separate gates. Surface-before-RD matches the actual factory lock order.
	RD::NativeVertexArrayPreflight scratch;
	const Error preflight = device->_native_vertex_array_preflight(plan.vertex_count, plan.attributes, plan.buffers, plan.offsets, scratch);
	if (preflight != OK) {
#ifdef TESTS_ENABLED
		if (trace_enabled && preflight == ERR_UNAVAILABLE && !s->external) {
			uint64_t fallback_mask = 0;
			for (int i = 0; i < plan.attributes.size(); ++i) {
				const uint32_t location = plan.attributes[i].location;
				if (plan.buffers[i] == storage->mesh_default_rd_buffers[location]) {
					fallback_mask |= uint64_t(1) << location;
				}
			}
			std::fprintf(stdout, "STAGED_MOBILE_VERTEX_PREFLIGHT stage=mesh_layout error=%d shader_mask=%llu fallback_mask=%llu\n",
					int(preflight), (unsigned long long)mask, (unsigned long long)fallback_mask);
			std::fflush(stdout);
		}
#endif
		return preflight;
	}
	out = std::move(plan);
	return OK;
}

Error MeshStorage::_native_hold_prospective_geometry(const NativeSurfaceHold &source, uint64_t mask, const NativeVertexArrayPlan &given, uint32_t limit, NativeProspectiveGeometryPlan &out) {
	out = NativeProspectiveGeometryPlan();
	NativeVertexArrayPlan actual;
	Error error = mesh_surface_hold_plan_vertex_array(source, mask, false, false, 0, actual);
	if (error != OK) {
		return error;
	}
	RD::VertexDescriptionKey given_key{ given.attributes };
	RD::VertexDescriptionKey actual_key{ actual.attributes };
	if (given.vertex_count != actual.vertex_count || !(given_key == actual_key) || given.buffers != actual.buffers || given.offsets != actual.offsets || given.existing_vertex_array != actual.existing_vertex_array || given.existing_vertex_format != actual.existing_vertex_format) {
		return ERR_INVALID_DATA;
	}
	// Binding is deliberately absent from the original VF cache key. Compare it
	// separately to associate the supplied literal plan with actual execution;
	// this check never establishes VA factory identity or changes cache equality.
	for (int i = 0; i < actual.attributes.size(); ++i) {
		if (given.attributes[i].binding != actual.attributes[i].binding) {
			return ERR_INVALID_DATA;
		}
	}
	if (source.surface->external && (source.surface->previous_vertex_buffer.is_valid() || source.surface->previous_allocation_generation || !source.current_generation || source.current_generation != source.surface->current_allocation_generation || source.index_array.is_null() || source.index_array != source.surface->index_array)) {
		return ERR_UNAVAILABLE;
	}
	NativeProspectiveGeometryPlan plan;
	plan.surface = source.surface;
	plan.version_key.input_mask = mask;
	plan.version_key.current_allocation_generation = source.surface->current_allocation_generation;
	plan.version_key.previous_allocation_generation = source.surface->previous_allocation_generation;
	plan.raw_vertex_description = actual.attributes; // Raw VertexDescriptionKey inputs, never normalized equality.
	plan.future_vertex_array = actual.existing_vertex_array.is_null();
	plan.detached = source.surface->immutable_retired;
	plan.directory.limit = limit;
	plan.vertex_array.kind = RD::NativeProspectiveSymbol::FUTURE_VERTEX_ARRAY;
	RD::NativeVertexArrayPreflight checked;
	error = source.device->_native_vertex_array_preflight(actual.vertex_count, actual.attributes, actual.buffers, actual.offsets, checked);
	if (error != OK) {
		return error;
	}
	plan.vertex_array.dependencies = checked.used_buffers;
	RD::NativeProspectiveKey selected;
	selected.actual = actual.existing_vertex_array;
	if (plan.future_vertex_array) {
		selected.future = 1; // This row's single actual Surface+Version factory call.
	}
	if (plan.initial.roots.push_back(selected)) {
		return ERR_OUT_OF_MEMORY;
	}
	if (source.surface->index_count && source.surface->index_array.is_null()) {
		return ERR_INVALID_DATA;
	}
	if (source.surface->index_array.is_valid()) {
		RD::NativeProspectiveKey index;
		index.actual = source.surface->index_array;
		if (plan.initial.roots.push_back(index)) {
			return ERR_OUT_OF_MEMORY;
		}
	}
	if (plan.detached) {
		uint32_t count = 0;
		error = _native_hold_retirement_root_count(source, count);
		if (error != OK) {
			return error;
		}
		for (uint32_t i = 0; i < count; ++i) {
			RD::NativeProspectiveKey key;
			error = _native_hold_retirement_root_at(source, i, key.actual);
			if (error != OK) {
				return error;
			}
			if (key.actual.is_valid() && !plan.directory.roots.has(key)) {
				if (uint64_t(plan.directory.roots.size()) >= limit || plan.directory.roots.push_back(key)) {
					return ERR_OUT_OF_MEMORY;
				}
			}
		}
		// Derive publishes this missing Version before the real directory expansion.
		if (plan.future_vertex_array) {
			if (uint64_t(plan.directory.roots.size()) >= limit || plan.directory.roots.push_back(selected)) {
				return ERR_OUT_OF_MEMORY;
			}
		}
	}
	// Directory is an additional temporary hold while initial and material live.
	// The aggregate caller must prove all three increments before any acquisition.
	out = std::move(plan);
	return OK;
}

Error MeshStorage::mesh_surface_hold_derive(const NativeSurfaceHold &source, uint64_t mask, bool motion, bool point_size, uint32_t lod, NativeSurfaceHold &out) {
	RenderingDevice *device = source.device;
	if (!device || device != RD::get_singleton() || !device->native_immutable_is_render_thread()) {
		return ERR_UNAUTHORIZED;
	}
	if (!source.is_valid() || source.physical_transferred || source.metadata_returned || source.metadata_return_active || out.device || !source.surface->immutable_holds || point_size || lod > source.surface->lod_count) {
		return ERR_INVALID_PARAMETER;
	}
	if (device->draw_list.active || device->compute_list.active || device->raytracing_list.active || device->draw_graph.has_driver_callbacks() || device->production_finalization_started.load(std::memory_order_acquire)) {
		return ERR_BUSY;
	}
	// Existing prepared Versions need no new factory. A different input mask
	// may be prepared only while the original metadata and physical holds live.
	const Error existing = _mesh_surface_hold_acquire(source.surface, mask, motion, point_size, lod, out, true);
	if (existing != ERR_UNAVAILABLE) {
		return existing;
	}
	MeshStorage *storage = get_singleton();
	if (!storage) {
		return ERR_UNAVAILABLE;
	}
	RID array;
	RD::VertexFormatID format = 0;
	storage->mesh_surface_get_vertex_arrays_and_format(source.surface, mask, motion, point_size, array, format);
	if (array.is_null() || !format) {
		return ERR_CANT_CREATE;
	}
	return _mesh_surface_hold_acquire(source.surface, mask, motion, point_size, lod, out, true);
}

Error MeshStorage::_mesh_surface_hold_acquire(Mesh::Surface *surface, uint64_t mask, bool motion, bool point_size, uint32_t lod, NativeSurfaceHold &out, bool retained_surface) {
	auto *device = RD::get_singleton();
	if (!device || !device->native_immutable_is_render_thread()) {
		return ERR_UNAUTHORIZED;
	}
	if (!surface || out.device || (surface->immutable_retired && !retained_surface) || surface->immutable_holds == UINT32_MAX || point_size || lod > surface->lod_count) {
		return ERR_INVALID_PARAMETER;
	}
	RID vertex_array;
	RD::VertexFormatID format = 0;
	{
		surface->version_lock.lock();
		for (uint32_t i = 0; i < surface->version_count; ++i) {
			const auto &version = surface->versions[i];
			if (version.input_mask != mask || version.input_motion_vectors != motion || version.point_size_emulated != point_size) {
				continue;
			}
			if (surface->external && (version.current_allocation_generation != surface->current_allocation_generation || version.previous_allocation_generation != surface->previous_allocation_generation)) {
				continue;
			}
			vertex_array = version.vertex_array;
			format = version.vertex_format;
			break;
		}
		surface->version_lock.unlock();
	}
	if (vertex_array.is_null() || !format) {
		return ERR_UNAVAILABLE;
	}
	RID index_array = lod ? surface->lods[lod - 1].index_array : surface->index_array;
	const uint32_t indices = lod ? surface->lods[lod - 1].index_count : surface->index_count;
	if (indices && index_array.is_null()) {
		return ERR_INVALID_DATA;
	}
	LocalVector<RID> roots;
	roots.push_back(vertex_array);
	if (index_array.is_valid()) {
		roots.push_back(index_array);
	}
	// Indexed144's history backing remains part of the same immutable surface,
	// even if this selected material's input mask reads only current positions.
	if (surface->external) {
		roots.push_back(surface->vertex_buffer);
		if (surface->previous_vertex_buffer.is_valid()) {
			roots.push_back(surface->previous_vertex_buffer);
		}
		roots.push_back(surface->index_buffer);
	}
	const Error error = device->native_immutable_hold_acquire(VectorView<RID>(roots.ptr(), roots.size()), out.physical);
	if (error != OK) {
		return error;
	}
	++surface->immutable_holds;
	out.surface = surface;
	out.device = device;
	out.vertex_array = vertex_array;
	out.index_array = index_array;
	out.vertex_format = format;
	out.vertex_count = surface->vertex_count;
	out.index_count = indices;
	out.surface_format = surface->format;
	out.surface_aabb = surface->aabb;
	out.surface_uv_scale = surface->uv_scale;
	out.primitive = surface->primitive;
	out.material = surface->material;
	out.current_generation = surface->current_allocation_generation;
	out.previous_generation = surface->previous_allocation_generation;
	return OK;
}

Error MeshStorage::_native_hold_retirement_root_count(const NativeSurfaceHold &hold, uint32_t &count) {
	count = 0;
	if (!hold.device || !hold.device->native_immutable_is_render_thread()) {
		return ERR_UNAUTHORIZED;
	}
	if (!hold.surface || !hold.surface->immutable_holds || hold.metadata_returned || hold.metadata_return_active || (!hold.physical_transferred && !hold.physical.is_valid())) {
		return ERR_BUSY;
	}
	Mesh::Surface &surface = *hold.surface;
	surface.version_lock.lock();
	struct VersionUnlock {
		SpinLock &spin;
		~VersionUnlock() { spin.unlock(); }
	} unlock{ surface.version_lock };
	const uint64_t total = uint64_t(7) + surface.version_count + uint64_t(2) * surface.lod_count;
	if (total > UINT32_MAX) {
		return ERR_OUT_OF_MEMORY;
	}
	count = uint32_t(total);
	return OK;
}

Error MeshStorage::_native_hold_retirement_root_at(const NativeSurfaceHold &hold, uint32_t ordinal, RID &root) {
	root = RID();
	uint32_t count = 0;
	const Error error = _native_hold_retirement_root_count(hold, count);
	if (error != OK) {
		return error;
	}
	if (ordinal >= count) {
		return ERR_INVALID_PARAMETER;
	}
	Mesh::Surface &surface = *hold.surface;
	surface.version_lock.lock();
	struct VersionUnlock {
		SpinLock &spin;
		~VersionUnlock() { spin.unlock(); }
	} unlock{ surface.version_lock };
	switch (ordinal) {
		case 0:
			root = surface.vertex_buffer;
			return OK;
		case 1:
			root = surface.previous_vertex_buffer;
			return OK;
		case 2:
			root = surface.attribute_buffer;
			return OK;
		case 3:
			root = surface.skin_buffer;
			return OK;
		case 4:
			root = surface.index_buffer;
			return OK;
		case 5:
			root = surface.index_array;
			return OK;
		case 6:
			root = surface.blend_shape_buffer;
			return OK;
	}
	ordinal -= 7;
	if (ordinal < surface.version_count) {
		root = surface.versions[ordinal].vertex_array;
	} else {
		ordinal -= surface.version_count;
		const auto &lod = surface.lods[ordinal / 2];
		root = ordinal % 2 ? lod.index_array : lod.index_buffer;
	}
	return OK;
}

RD::NativeImmutableHold *MeshStorage::_native_hold_transfer_source(NativeSurfaceHold &hold) {
	if (!hold.device || !hold.device->native_immutable_is_render_thread() || hold.physical_transferred || hold.metadata_return_active || !hold.physical.is_valid() || !hold.surface || !hold.surface->immutable_holds) {
		return nullptr;
	}
	if (hold.surface->immutable_retired) {
		// A detached Surface can be the last owner of its entire directory.
		if (hold.retirement_group.is_empty() || !hold.directory_frozen) {
			return nullptr;
		}
	} else if (!hold.retirement_group.is_empty() || hold.directory_frozen) {
		return nullptr;
	}
	return &hold.physical;
}

Error MeshStorage::_native_hold_prepare_tuple_directory(NativeSurfaceHold &hold, uint32_t limit) {
	if (!hold.device || !hold.device->native_immutable_is_render_thread()) {
		return ERR_UNAUTHORIZED;
	}
	if (hold.physical_transferred || hold.tuple_directory_prepared) {
		return OK;
	}
	if (!hold.surface || hold.metadata_returned || hold.metadata_return_active || !hold.retirement_group.is_empty()) {
		return ERR_INVALID_DATA;
	}
	if (!hold.surface->immutable_retired) {
		return OK; // MeshStorage still owns the complete live directory.
	}
	// VA factories use version_lock -> RD. No Registry or RD lock here.
	const Error frozen = _native_hold_freeze_directory(hold);
	if (frozen != OK) {
		return frozen;
	}
	auto rollback = [&](Error error) {
		hold.tuple_directory_roots.clear();
		const Error thawed = _native_hold_thaw_directory(hold);
		return thawed == OK ? error : thawed;
	};
	uint32_t count = 0;
	Error error = _native_hold_retirement_root_count(hold, count);
	if (error != OK) {
		return rollback(error);
	}
	for (uint32_t i = 0; i < count; ++i) {
		RID root;
		error = _native_hold_retirement_root_at(hold, i, root);
		if (error != OK) {
			return rollback(error);
		}
		if (root.is_valid() && !hold.tuple_directory_roots.has(root)) {
			if (uint32_t(hold.tuple_directory_roots.size()) == limit) {
				return rollback(ERR_OUT_OF_MEMORY);
			}
			if (hold.tuple_directory_roots.push_back(root)) {
				return rollback(ERR_OUT_OF_MEMORY);
			}
		}
	}
	// RD atomically acquires the complete closure, verifies it contains every
	// original selected physical share, then replaces that hold. On refusal the
	// original hold is untouched and the temporary hold is fully rolled back.
	error = hold.device->_native_immutable_hold_expand_directory(hold.tuple_directory_roots, hold.physical, limit);
	if (error != OK) {
		return rollback(error);
	}
	hold.retirement_root_count = count;
	hold.retirement_mark_cursor = 0;
	hold.tuple_directory_prepared = true;
	return OK;
}

RD::NativeImmutableHold *MeshStorage::_native_hold_tuple_transfer_source(NativeSurfaceHold &hold) {
	if (hold.tuple_directory_prepared && hold.directory_frozen && hold.retirement_group.is_empty() &&
			hold.surface && hold.surface->immutable_retired && !hold.physical_transferred && !hold.metadata_returned && hold.physical.is_valid()) {
		return &hold.physical;
	}
	return _native_hold_transfer_live_source(hold);
}

Error MeshStorage::_native_hold_capture_tuple_directory(GDExtensionDeviceExit::ProductionOutputPin &pin, uint64_t group, NativeSurfaceHold &hold) {
	if (!hold.tuple_directory_prepared) {
		return OK;
	}
	if (!hold.device || !hold.directory_frozen || hold.physical.is_active() || hold.metadata_returned || !hold.surface || !hold.surface->immutable_retired) {
		return ERR_INVALID_DATA;
	}
	if (!hold.retirement_group.is_empty()) {
		return OK;
	}
	// Stamp only after the actual whole-directory hold was moved into this
	// original prepaid group; RD verifies every original directory root.
	return hold.device->_production_output_directory_bind_adopted_locked(pin, group, hold.tuple_directory_roots, hold.retirement_group);
}

Error MeshStorage::_native_hold_prepare_tuple_directory_return(GDExtensionDeviceExit::ProductionOutputPin &pin, NativeSurfaceHold &hold, const GDExtensionProductionServiceBudgetV1 &budget, GDExtensionDeviceExit::ProductionServiceUsage &usage) {
	if (!hold.tuple_directory_prepared || hold.tuple_directory_return_ready) {
		return OK;
	}
	if (!hold.device || !hold.device->native_immutable_is_render_thread() || !hold.physical_transferred || hold.retirement_group.is_empty()) {
		return ERR_INVALID_DATA;
	}
	if (hold.surface && hold.surface->immutable_holds > 1) {
		// Every wrapper sharing the batch must return its metadata share before
		// the shared native group starts release. Reuse the original OBSERVE
		// proof/budget check; the complete directory remains frozen until now.
		const Error admitted = hold.device->_production_output_directory_mark_root(pin, hold.retirement_group, RID(), false, budget, usage);
		if (admitted != OK) {
			return admitted;
		}
		auto *surface = hold.surface;
		surface->version_lock.lock();
		CRASH_COND(!surface->output_directory_holds || surface->immutable_holds <= 1);
		--surface->output_directory_holds;
		--surface->immutable_holds;
		hold.directory_frozen = false;
		hold.surface = nullptr;
		hold.metadata_returned = true;
		surface->version_lock.unlock();
	}
	if (hold.surface) {
		bool done = false;
		const Error marked = _native_hold_mark_next_retirement_root(pin, hold, budget, usage, done);
		if (marked != OK || !done) {
			return marked == OK ? ERR_BUSY : marked;
		}
	}
	hold.tuple_directory_return_ready = true;
	return OK;
}

RD::NativeImmutableHold *MeshStorage::_native_hold_transfer_live_source(NativeSurfaceHold &hold) {
	if (!hold.surface || hold.surface->immutable_retired || hold.metadata_returned || hold.directory_frozen || !hold.retirement_group.is_empty()) {
		return nullptr;
	}
	return _native_hold_transfer_source(hold);
}

Error MeshStorage::_native_hold_mark_transferred(NativeSurfaceHold &hold) {
	if (!hold.device || !hold.device->native_immutable_is_render_thread()) {
		return ERR_UNAUTHORIZED;
	}
	if (hold.physical_transferred || hold.physical.is_active() || hold.metadata_return_active || !hold.surface || !hold.surface->immutable_holds) {
		return ERR_INVALID_DATA;
	}
	if (hold.surface->immutable_retired) {
		if (hold.retirement_group.is_empty() || !hold.directory_frozen) {
			return ERR_INVALID_DATA;
		}
	} else {
		if (!hold.retirement_group.is_empty() || hold.directory_frozen || hold.metadata_returned) {
			return ERR_INVALID_DATA;
		}
		// The original Core capture has moved the actual selected physical
		// counters, not copied their RIDs. Cache values were frozen at acquire.
		// Return this live metadata share now: MeshStorage still owns Surface,
		// and later ordinary owner mutation/free remains its responsibility.
		// This snapshot cannot derive another Version after transfer.
		hold.live_snapshot_external = hold.surface->external;
		--hold.surface->immutable_holds;
		hold.surface = nullptr;
		hold.metadata_returned = true;
		hold.live_snapshot_transferred = true;
	}
	hold.physical_transferred = true;
	return OK;
}

Error MeshStorage::_native_hold_freeze_directory(NativeSurfaceHold &hold) {
	if (!hold.device || !hold.device->native_immutable_is_render_thread()) {
		return ERR_UNAUTHORIZED;
	}
	if (!hold.is_valid() || hold.physical_transferred || hold.metadata_returned || hold.metadata_return_active) {
		return ERR_BUSY;
	}
	if (hold.directory_frozen) {
		return OK;
	}
	// The VA factory takes version_lock before RD. This handshake must run
	// outside Registry/RD locks, before complete original-root capture.
	auto *surface = hold.surface;
	surface->version_lock.lock();
	if (!surface->immutable_retired || !surface->immutable_holds) {
		surface->version_lock.unlock();
		return ERR_BUSY;
	}
	if (surface->output_directory_holds == UINT32_MAX) {
		surface->version_lock.unlock();
		return ERR_PARAMETER_RANGE_ERROR;
	}
	++surface->output_directory_holds;
	hold.directory_frozen = true;
	surface->version_lock.unlock();
	return OK;
}

Error MeshStorage::_native_hold_capture_directory(GDExtensionProductionPhysicalContextRefV1 context, GDExtensionDeviceExit::ProductionOutputPin &pin, NativeSurfaceHold &hold, uint32_t limit) {
	if (!hold.device || !hold.device->native_immutable_is_render_thread()) {
		return ERR_UNAUTHORIZED;
	}
	if (!hold.surface || !hold.directory_frozen || !hold.surface->immutable_retired || !hold.surface->immutable_holds || hold.metadata_return_active || hold.metadata_returned || hold.retirement_directory_returned || !hold.retirement_group.is_empty()) {
		return ERR_BUSY;
	}
	uint32_t count = 0;
	const Error counted = _native_hold_retirement_root_count(hold, count);
	if (counted != OK) {
		return counted;
	}
	Vector<RID> roots;
	for (uint32_t i = 0; i < count; ++i) {
		RID root;
		const Error resolved = _native_hold_retirement_root_at(hold, i, root);
		if (resolved != OK) {
			return resolved;
		}
		if (root.is_valid() && !roots.has(root)) {
			if (uint32_t(roots.size()) == limit) {
				return ERR_OUT_OF_MEMORY;
			}
			if (roots.push_back(root)) {
				return ERR_OUT_OF_MEMORY;
			}
		}
	}
	if (roots.is_empty()) {
		return ERR_UNAVAILABLE;
	}
	// Only this original frozen Surface can supply the roots. The RD
	// transaction stamps the exact pin/request/group after real capture.
	const Error captured = hold.device->_production_output_directory_capture(context, pin, roots, limit, hold.retirement_group);
	if (captured == OK) {
		hold.retirement_root_count = count;
		hold.retirement_mark_cursor = 0;
	}
	return captured;
}

Error MeshStorage::_native_hold_mark_next_retirement_root(GDExtensionDeviceExit::ProductionOutputPin &pin, NativeSurfaceHold &hold, const GDExtensionProductionServiceBudgetV1 &budget, GDExtensionDeviceExit::ProductionServiceUsage &usage, bool &done) {
	done = false;
	if (!hold.device || !hold.device->native_immutable_is_render_thread()) {
		return ERR_UNAUTHORIZED;
	}
	if (!hold.surface || !hold.directory_frozen || !hold.surface->immutable_retired || hold.surface->immutable_holds != 1 || hold.retirement_group.is_empty() || !hold.physical_transferred || hold.metadata_return_active || hold.metadata_returned) {
		return ERR_BUSY;
	}
	uint32_t count = 0;
	const Error counted = _native_hold_retirement_root_count(hold, count);
	if (counted != OK || count != hold.retirement_root_count) {
		return counted == OK ? ERR_INVALID_DATA : counted;
	}
	if (hold.retirement_mark_cursor == count) {
		done = true;
		return OK;
	}
	const uint32_t ordinal = hold.retirement_mark_cursor;
	RID root;
	const Error resolved = _native_hold_retirement_root_at(hold, ordinal, root);
	if (resolved != OK) {
		return resolved;
	}
	// External current/previous/index buffers and its supplied index array
	// belong to their original producer. Versions and LOD objects are ours.
	const bool owned = ordinal != 1 && !(hold.surface->external && (ordinal == 0 || ordinal == 4 || ordinal == 5));
	const Error marked = hold.device->_production_output_directory_mark_root(pin, hold.retirement_group, root, owned, budget, usage);
	if (marked != OK) {
		return marked;
	}
	++hold.retirement_mark_cursor;
	done = hold.retirement_mark_cursor == count;
	return OK;
}

Error MeshStorage::_native_hold_return_directory(GDExtensionDeviceExit::ProductionOutputPin &pin, NativeSurfaceHold &hold, const GDExtensionProductionServiceBudgetV1 &budget, GDExtensionDeviceExit::ProductionServiceUsage &usage) {
	if (!hold.device || !hold.device->native_immutable_is_render_thread()) {
		return ERR_UNAUTHORIZED;
	}
	if (hold.retirement_group.is_empty() || hold.metadata_return_active || (!hold.surface && !hold.metadata_returned)) {
		return ERR_BUSY;
	}
	if (!hold.physical_transferred) {
		// An uncommitted preparation prefix returns only its new directory
		// shares after original cancellation/completion. The selected original
		// Mesh hold stays intact for its ordinary explicit owner return.
		const Error returned = hold.device->_production_output_directory_return(pin, hold.retirement_group, budget, usage);
		if (returned == OK) {
			hold.retirement_root_count = hold.retirement_mark_cursor = 0;
		}
		return returned;
	}
	if (hold.surface) {
		auto *surface = hold.surface;
		if (!hold.directory_frozen || !surface->immutable_retired || !surface->immutable_holds) {
			return ERR_BUSY;
		}
		if (surface->immutable_holds > 1) {
			// Authenticate and admit the original metadata-share return before
			// changing custody. The group is still held and cannot yet retire.
			const Error admitted = hold.device->_production_output_directory_mark_root(pin, hold.retirement_group, RID(), false, budget, usage);
			if (admitted != OK) {
				return admitted;
			}
			surface->version_lock.lock();
			CRASH_COND(!surface->output_directory_holds || surface->immutable_holds <= 1);
			--surface->output_directory_holds;
			hold.directory_frozen = false;
			--surface->immutable_holds;
			hold.surface = nullptr;
			hold.metadata_returned = true;
			surface->version_lock.unlock();
			// A later turn uses only the exact accepted group. Another wrapper
			// may now be last owner and delete this Surface before we return.
		} else if (hold.retirement_mark_cursor != hold.retirement_root_count) {
			return ERR_BUSY;
		}
	}
	const Error returned = hold.device->_production_output_directory_return(pin, hold.retirement_group, budget, usage);
	if (returned == OK) {
		hold.retirement_directory_returned = hold.surface != nullptr;
		hold.retirement_root_count = hold.retirement_mark_cursor = 0;
	}
	return returned;
}

Error MeshStorage::_native_hold_thaw_directory(NativeSurfaceHold &hold) {
	if (!hold.device || !hold.device->native_immutable_is_render_thread()) {
		return ERR_UNAUTHORIZED;
	}
	if (!hold.retirement_group.is_empty()) {
		return ERR_BUSY;
	}
	if (!hold.directory_frozen) {
		return OK;
	}
	auto *surface = hold.surface;
	if (!surface || hold.metadata_return_active) {
		return ERR_BUSY;
	}
	surface->version_lock.lock();
	if (!surface->output_directory_holds) {
		surface->version_lock.unlock();
		return ERR_INVALID_DATA;
	}
	--surface->output_directory_holds;
	hold.directory_frozen = false;
	surface->version_lock.unlock();
	return OK;
}

Error MeshStorage::_native_hold_begin_return(NativeSurfaceHold &hold) {
	if (!hold.device || !hold.device->native_immutable_is_render_thread()) {
		return ERR_UNAUTHORIZED;
	}
	if (!hold.retirement_group.is_empty() || !hold.physical_transferred || hold.physical.is_active() || hold.metadata_return_active) {
		return ERR_BUSY;
	}
	if (hold.metadata_returned) {
		return OK;
	}
	// The last wrapper may delete metadata only after its exact complete
	// directory group has observed every owned native root return.
	if (!hold.surface || !hold.retirement_directory_returned || !hold.directory_frozen || !hold.surface->immutable_retired || hold.surface->immutable_holds != 1) {
		return ERR_BUSY;
	}
	const Error thaw = _native_hold_thaw_directory(hold);
	if (thaw != OK) {
		return thaw;
	}
	auto *surface = hold.surface;
	hold.surface = nullptr;
	--surface->immutable_holds;
	if (surface->versions) {
		memfree(surface->versions);
	}
	if (surface->lod_count) {
		memdelete_arr(surface->lods);
	}
	memdelete(surface);
	hold.metadata_returned = true;
	return OK;
}

Error MeshStorage::_native_hold_finish_return(NativeSurfaceHold &hold) {
	if (!hold.device || !hold.device->native_immutable_is_render_thread()) {
		return ERR_UNAUTHORIZED;
	}
	if (!hold.physical_transferred || !hold.metadata_returned || hold.metadata_return_active || hold.physical.is_active() || hold.directory_frozen || !hold.retirement_group.is_empty()) {
		return ERR_BUSY;
	}
	// Caller first consumes the exact original Core group completion. Emptying
	// the wrapper alone never proves physical disposal, source or code return.
	hold.device = nullptr;
	hold.physical_transferred = hold.metadata_returned = false;
	hold.retirement_directory_returned = false;
	hold.live_snapshot_transferred = hold.live_snapshot_external = false;
	hold.tuple_directory_prepared = hold.tuple_directory_return_ready = false;
	hold.tuple_directory_roots.clear();
	return OK;
}

Error MeshStorage::mesh_surface_hold_release(NativeSurfaceHold &hold) {
	if (hold.physical_transferred) {
		return ERR_BUSY; // The original finite Core group owns physical custody.
	}

	if (!hold.device || !hold.device->native_immutable_is_render_thread()) {
		return ERR_UNAUTHORIZED;
	}
	if (hold.device->draw_list.active || hold.device->compute_list.active || hold.device->raytracing_list.active) {
		return ERR_BUSY;
	}
	const Error thaw = _native_hold_thaw_directory(hold);
	if (thaw != OK) {
		return thaw;
	}
	if (hold.surface) {
		auto *surface = hold.surface;
		CRASH_COND(!surface->immutable_holds);
		--surface->immutable_holds;
		hold.surface = nullptr;
		if (!surface->immutable_holds && surface->immutable_retired) {
			// Request normal owner frees while this final physical hold still pins
			// the exact VA/IA/backings. RD records their original deferred retire.
			_mesh_surface_dispose(surface);
		}
	}
	const Error error = hold.device->native_immutable_hold_release(hold.physical);
	if (error != OK) {
		return error;
	}
	hold.device = nullptr;
	return OK;
}

void MeshStorage::_mesh_surface_clear(Mesh *p_mesh, int p_surface) {
	auto *surface = p_mesh->surfaces[p_surface];
	if (surface->immutable_holds) {
		// Detach from the live mesh now; the original surface and all actual
		// selected physical owners stay retained by the accepted holds.
		surface->immutable_retired = true;
		return;
	}
	_mesh_surface_dispose(surface);
}

void MeshStorage::_mesh_surface_dispose(Mesh::Surface *p_surface) {
	Mesh::Surface &s = *p_surface;
	RD *rd = RD::get_singleton();
	RenderingServer *rs = RenderingServer::get_singleton();
	const bool on_render_thread = !rs || rs->is_on_render_thread();
	auto free_rd_rid = [&](RID p_rid) {
		if (!rd || !p_rid.is_valid()) {
			return;
		}
		if (on_render_thread) {
			rd->free_rid(p_rid);
		} else {
			rs->call_on_render_thread(callable_mp(rd, &RD::free_rid).bind(p_rid));
		}
	};

	if (s.vertex_buffer.is_valid() && !s.external) {
		free_rd_rid(s.vertex_buffer); // Clears arrays as dependency automatically, including all versions.
	}
	if (s.attribute_buffer.is_valid()) {
		free_rd_rid(s.attribute_buffer);
	}
	if (s.skin_buffer.is_valid()) {
		free_rd_rid(s.skin_buffer);
	}
	if (s.versions) {
		if (s.external) {
			for (uint32_t j = 0; j < s.version_count; j++) {
				if (s.versions[j].vertex_array.is_valid()) {
					free_rd_rid(s.versions[j].vertex_array);
				}
			}
		}
		memfree(s.versions); // reallocs, so free with memfree.
	}

	if (s.index_buffer.is_valid() && !s.external) {
		free_rd_rid(s.index_buffer);
	}

	if (s.lod_count) {
		for (uint32_t j = 0; j < s.lod_count; j++) {
			if (s.lods[j].index_buffer.is_valid()) {
				free_rd_rid(s.lods[j].index_buffer);
			}
		}
		memdelete_arr(s.lods);
	}

	if (s.blend_shape_buffer.is_valid()) {
		free_rd_rid(s.blend_shape_buffer);
	}

	memdelete(p_surface);
}

int MeshStorage::mesh_get_blend_shape_count(RID p_mesh) const {
	const Mesh *mesh = mesh_owner.get_or_null(p_mesh);
	ERR_FAIL_NULL_V(mesh, -1);
	return mesh->blend_shape_count;
}

void MeshStorage::mesh_set_blend_shape_mode(RID p_mesh, RSE::BlendShapeMode p_mode) {
	Mesh *mesh = mesh_owner.get_or_null(p_mesh);
	ERR_FAIL_NULL(mesh);
	ERR_FAIL_COND_MSG(mesh->selection_holds, "Mesh selection must return before mutation.");
	ERR_FAIL_INDEX((int)p_mode, 2);

	if (mesh->blend_shape_mode != p_mode) {
		RendererUtilities::bump_static_shadow_mutation_epoch();
	}
	mesh->blend_shape_mode = p_mode;
	_mesh_revision_advance(mesh);
}

RSE::BlendShapeMode MeshStorage::mesh_get_blend_shape_mode(RID p_mesh) const {
	Mesh *mesh = mesh_owner.get_or_null(p_mesh);
	ERR_FAIL_NULL_V(mesh, RSE::BLEND_SHAPE_MODE_NORMALIZED);
	return mesh->blend_shape_mode;
}

bool MeshStorage::mesh_surface_get_blas_input(void *p_surface, RD::AccelerationStructureGeometry &r_geometry, uint64_t &r_revision) const {
	const Mesh::Surface *s = static_cast<const Mesh::Surface *>(p_surface);
	if (s->primitive != RSE::PRIMITIVE_TRIANGLES || !s->vertex_buffer.is_valid() || s->vertex_count < 3 ||
			(s->format & (RSE::ARRAY_FLAG_USE_2D_VERTICES | RSE::ARRAY_FLAG_USE_DYNAMIC_UPDATE | RSE::ARRAY_FORMAT_BONES | RSE::ARRAY_FORMAT_WEIGHTS)) ||
			s->blend_shape_buffer.is_valid()) {
		return false;
	}
	const uint32_t count = s->index_buffer.is_valid() ? s->index_count : s->vertex_count;
	if (count < 3 || count % 3 != 0) {
		return false;
	}
	const bool compressed = s->format & RSE::ARRAY_FLAG_COMPRESS_ATTRIBUTES;
	r_geometry.vertex_buffer = s->vertex_buffer;
	r_geometry.vertex_count = s->vertex_count;
	r_geometry.vertex_format = compressed ? RD::DATA_FORMAT_R16G16B16A16_UNORM : RD::DATA_FORMAT_R32G32B32_SFLOAT;
	r_geometry.vertex_stride = compressed ? 4 * sizeof(uint16_t) : 3 * sizeof(float);
	r_geometry.index_buffer = s->index_buffer;
	r_geometry.index_count = s->index_count;
	r_geometry.flags = RD::ACCELERATION_STRUCTURE_GEOMETRY_OPAQUE_BIT;
	r_revision = s->position_revision;
	return true;
}

void MeshStorage::mesh_surface_update_vertex_region(RID p_mesh, int p_surface, int p_offset, const Vector<uint8_t> &p_data) {
	ERR_FAIL_COND(p_data.is_empty());
	Mesh *mesh = mesh_owner.get_or_null(p_mesh);
	ERR_FAIL_NULL(mesh);
	ERR_FAIL_COND_MSG(mesh->selection_holds, "Mesh selection must return before mutation.");
	ERR_FAIL_UNSIGNED_INDEX((uint32_t)p_surface, mesh->surface_count);
	ERR_FAIL_COND_MSG(mesh->surfaces[p_surface]->immutable_holds, "Immutable native surface holds must return before an in-place mutation.");
	ERR_FAIL_COND_MSG(mesh->surfaces[p_surface]->external, "Indexed144 external buffers must be updated through their original owner.");
	ERR_FAIL_COND(mesh->surfaces[p_surface]->vertex_buffer.is_null());
	// Until E25 COW source mirroring is installed, a region write invalidates
	// new static captures rather than exposing stale bytes as current.
	_mesh_revision_advance(mesh);
	mesh->surfaces[p_surface]->static_capture_supported = false;
	mesh->surfaces[p_surface]->static_capture_invalidated = true;

	uint64_t data_size = p_data.size();
	const uint8_t *r = p_data.ptr();

	RD::get_singleton()->buffer_update(mesh->surfaces[p_surface]->vertex_buffer, p_offset, data_size, r);
	mesh->surfaces[p_surface]->position_revision++;
	RendererUtilities::bump_gi_scene_mutation_epoch();
	RendererUtilities::bump_static_shadow_mutation_epoch();
	RendererUtilities::bump_mesh_mutation_epoch();
}

void MeshStorage::mesh_surface_update_attribute_region(RID p_mesh, int p_surface, int p_offset, const Vector<uint8_t> &p_data) {
	ERR_FAIL_COND(p_data.is_empty());
	Mesh *mesh = mesh_owner.get_or_null(p_mesh);
	ERR_FAIL_NULL(mesh);
	ERR_FAIL_COND_MSG(mesh->selection_holds, "Mesh selection must return before mutation.");
	ERR_FAIL_UNSIGNED_INDEX((uint32_t)p_surface, mesh->surface_count);
	ERR_FAIL_COND_MSG(mesh->surfaces[p_surface]->immutable_holds, "Immutable native surface holds must return before an in-place mutation.");
	ERR_FAIL_COND_MSG(mesh->surfaces[p_surface]->external, "Indexed144 external buffers must be updated through their original owner.");
	ERR_FAIL_COND(mesh->surfaces[p_surface]->attribute_buffer.is_null());
	// Until E25 COW source mirroring is installed, a region write invalidates
	// new static captures rather than exposing stale bytes as current.
	_mesh_revision_advance(mesh);
	mesh->surfaces[p_surface]->static_capture_supported = false;
	mesh->surfaces[p_surface]->static_capture_invalidated = true;

	uint64_t data_size = p_data.size();
	const uint8_t *r = p_data.ptr();

	RD::get_singleton()->buffer_update(mesh->surfaces[p_surface]->attribute_buffer, p_offset, data_size, r);
	RendererUtilities::bump_gi_scene_mutation_epoch();
	RendererUtilities::bump_static_shadow_mutation_epoch();
	RendererUtilities::bump_mesh_mutation_epoch();
}

void MeshStorage::mesh_surface_update_skin_region(RID p_mesh, int p_surface, int p_offset, const Vector<uint8_t> &p_data) {
	ERR_FAIL_COND(p_data.is_empty());
	Mesh *mesh = mesh_owner.get_or_null(p_mesh);
	ERR_FAIL_NULL(mesh);
	ERR_FAIL_COND_MSG(mesh->selection_holds, "Mesh selection must return before mutation.");
	ERR_FAIL_UNSIGNED_INDEX((uint32_t)p_surface, mesh->surface_count);
	ERR_FAIL_COND_MSG(mesh->surfaces[p_surface]->immutable_holds, "Immutable native surface holds must return before an in-place mutation.");
	ERR_FAIL_COND_MSG(mesh->surfaces[p_surface]->external, "Indexed144 external buffers must be updated through their original owner.");
	ERR_FAIL_COND(mesh->surfaces[p_surface]->skin_buffer.is_null());
	// Skin writes revoke static capture classification. The mesh owner state
	// revision advances even if a later RD update reports a partial failure.
	_mesh_revision_advance(mesh);
	mesh->surfaces[p_surface]->static_capture_supported = false;
	mesh->surfaces[p_surface]->static_capture_invalidated = true;

	uint64_t data_size = p_data.size();
	const uint8_t *r = p_data.ptr();

	RD::get_singleton()->buffer_update(mesh->surfaces[p_surface]->skin_buffer, p_offset, data_size, r);
	RendererUtilities::bump_gi_scene_mutation_epoch();
	RendererUtilities::bump_static_shadow_mutation_epoch();
	RendererUtilities::bump_mesh_mutation_epoch();
}

void RendererRD::MeshStorage::mesh_surface_update_index_region(RID p_mesh, int p_surface, int p_offset, const Vector<uint8_t> &p_data) {
	ERR_FAIL_COND(p_data.is_empty());
	Mesh *mesh = mesh_owner.get_or_null(p_mesh);
	ERR_FAIL_NULL(mesh);
	ERR_FAIL_COND_MSG(mesh->selection_holds, "Mesh selection must return before mutation.");
	ERR_FAIL_UNSIGNED_INDEX((uint32_t)p_surface, mesh->surface_count);
	ERR_FAIL_COND_MSG(mesh->surfaces[p_surface]->immutable_holds, "Immutable native surface holds must return before an in-place mutation.");
	ERR_FAIL_COND_MSG(mesh->surfaces[p_surface]->external, "Indexed144 external buffers must be updated through their original owner.");
	ERR_FAIL_COND(mesh->surfaces[p_surface]->index_buffer.is_null());
	// Until E25 COW source mirroring is installed, a region write invalidates
	// new static captures rather than exposing stale bytes as current.
	_mesh_revision_advance(mesh);
	mesh->surfaces[p_surface]->static_capture_supported = false;
	mesh->surfaces[p_surface]->static_capture_invalidated = true;

	uint64_t data_size = p_data.size();
	const uint8_t *r = p_data.ptr();

	RendererUtilities::bump_static_shadow_mutation_epoch();
	RD::get_singleton()->buffer_update(mesh->surfaces[p_surface]->index_buffer, p_offset, data_size, r);
	RendererUtilities::bump_gi_scene_mutation_epoch();
}

RID MeshStorage::mesh_surface_get_vertex_buffer_rd_rid(RID p_mesh, int p_surface) const {
	Mesh *mesh = mesh_owner.get_or_null(p_mesh);
	ERR_FAIL_NULL_V(mesh, RID());
	ERR_FAIL_UNSIGNED_INDEX_V((uint32_t)p_surface, mesh->surface_count, RID());
	mesh->surfaces[p_surface]->buffer_exposed = true;
	return mesh->surfaces[p_surface]->vertex_buffer;
}

RID MeshStorage::mesh_surface_get_attribute_buffer_rd_rid(RID p_mesh, int p_surface) const {
	Mesh *mesh = mesh_owner.get_or_null(p_mesh);
	ERR_FAIL_NULL_V(mesh, RID());
	ERR_FAIL_UNSIGNED_INDEX_V((uint32_t)p_surface, mesh->surface_count, RID());
	mesh->surfaces[p_surface]->buffer_exposed = true;
	return mesh->surfaces[p_surface]->attribute_buffer;
}

RID MeshStorage::mesh_surface_get_skin_buffer_rd_rid(RID p_mesh, int p_surface) const {
	Mesh *mesh = mesh_owner.get_or_null(p_mesh);
	ERR_FAIL_NULL_V(mesh, RID());
	ERR_FAIL_UNSIGNED_INDEX_V((uint32_t)p_surface, mesh->surface_count, RID());
	mesh->surfaces[p_surface]->buffer_exposed = true;
	return mesh->surfaces[p_surface]->skin_buffer;
}

RID MeshStorage::mesh_surface_get_index_buffer_rd_rid(RID p_mesh, int p_surface) const {
	Mesh *mesh = mesh_owner.get_or_null(p_mesh);
	ERR_FAIL_NULL_V(mesh, RID());
	ERR_FAIL_UNSIGNED_INDEX_V((uint32_t)p_surface, mesh->surface_count, RID());
	mesh->surfaces[p_surface]->buffer_exposed = true;
	return mesh->surfaces[p_surface]->index_buffer;
}

void MeshStorage::mesh_surface_set_material(RID p_mesh, int p_surface, RID p_material) {
	Mesh *mesh = mesh_owner.get_or_null(p_mesh);
	ERR_FAIL_NULL(mesh);
	ERR_FAIL_COND_MSG(mesh->selection_holds, "Mesh selection must return before mutation.");
	ERR_FAIL_UNSIGNED_INDEX((uint32_t)p_surface, mesh->surface_count);
	ERR_FAIL_COND_MSG(mesh->surfaces[p_surface]->immutable_holds, "Immutable native surface holds must return before an in-place mutation.");
	if (mesh->surfaces[p_surface]->material != p_material) {
		RendererUtilities::bump_gi_scene_mutation_epoch();
		RendererUtilities::bump_static_shadow_mutation_epoch();
		RendererUtilities::bump_mesh_mutation_epoch();
	}
	mesh->surfaces[p_surface]->material = p_material;
	_mesh_revision_advance(mesh);

	mesh->dependency.changed_notify(Dependency::DEPENDENCY_CHANGED_MATERIAL);
	mesh->material_cache.clear();
}

RID MeshStorage::mesh_surface_get_material(RID p_mesh, int p_surface) const {
	Mesh *mesh = mesh_owner.get_or_null(p_mesh);
	ERR_FAIL_NULL_V(mesh, RID());
	ERR_FAIL_UNSIGNED_INDEX_V((uint32_t)p_surface, mesh->surface_count, RID());

	return mesh->surfaces[p_surface]->material;
}

RenderingServerTypes::SurfaceData MeshStorage::mesh_get_surface(RID p_mesh, int p_surface) const {
	Mesh *mesh = mesh_owner.get_or_null(p_mesh);
	ERR_FAIL_NULL_V(mesh, RenderingServerTypes::SurfaceData());
	ERR_FAIL_UNSIGNED_INDEX_V((uint32_t)p_surface, mesh->surface_count, RenderingServerTypes::SurfaceData());

	Mesh::Surface &s = *mesh->surfaces[p_surface];

	RenderingServerTypes::SurfaceData sd;
	sd.format = s.format;
	if (s.vertex_buffer.is_valid()) {
		sd.vertex_data = RD::get_singleton()->buffer_get_data(s.vertex_buffer);
		// When using an uncompressed buffer with normals, but without tangents, we have to trim the padding.
		if (!(s.format & RSE::ARRAY_FLAG_COMPRESS_ATTRIBUTES) && (s.format & RSE::ARRAY_FORMAT_NORMAL) && !(s.format & RSE::ARRAY_FORMAT_TANGENT) && sd.vertex_data.size() >= int(sizeof(uint16_t) * 2)) {
			sd.vertex_data.resize(sd.vertex_data.size() - sizeof(uint16_t) * 2);
		}
	}
	if (s.attribute_buffer.is_valid()) {
		sd.attribute_data = RD::get_singleton()->buffer_get_data(s.attribute_buffer);
	}
	if (s.skin_buffer.is_valid()) {
		sd.skin_data = RD::get_singleton()->buffer_get_data(s.skin_buffer);
	}
	sd.vertex_count = s.vertex_count;
	sd.index_count = s.index_count;
	sd.primitive = s.primitive;

	if (sd.index_count && s.index_buffer.is_valid()) {
		sd.index_data = RD::get_singleton()->buffer_get_data(s.index_buffer);
	}
	sd.aabb = s.aabb;
	sd.uv_scale = s.uv_scale;
	for (uint32_t i = 0; i < s.lod_count; i++) {
		RenderingServerTypes::SurfaceData::LOD lod;
		lod.edge_length = s.lods[i].edge_length;
		if (s.lods[i].index_buffer.is_valid()) {
			lod.index_data = RD::get_singleton()->buffer_get_data(s.lods[i].index_buffer);
		}
		sd.lods.push_back(lod);
	}

	sd.bone_aabbs = s.bone_aabbs;
	sd.mesh_to_skeleton_xform = s.mesh_to_skeleton_xform;

	if (s.blend_shape_buffer.is_valid()) {
		sd.blend_shape_data = RD::get_singleton()->buffer_get_data(s.blend_shape_buffer);
	}

	return sd;
}

int MeshStorage::mesh_get_surface_count(RID p_mesh) const {
	Mesh *mesh = mesh_owner.get_or_null(p_mesh);
	ERR_FAIL_NULL_V(mesh, 0);
	return mesh->surface_count;
}

void MeshStorage::mesh_set_custom_aabb(RID p_mesh, const AABB &p_aabb) {
	Mesh *mesh = mesh_owner.get_or_null(p_mesh);
	ERR_FAIL_NULL(mesh);
	ERR_FAIL_COND_MSG(mesh->selection_holds, "Mesh selection must return before mutation.");
	if (mesh->custom_aabb != p_aabb) {
		RendererUtilities::bump_static_shadow_mutation_epoch();
	}
	mesh->custom_aabb = p_aabb;
	_mesh_revision_advance(mesh);

	mesh->dependency.changed_notify(Dependency::DEPENDENCY_CHANGED_AABB);
}

AABB MeshStorage::mesh_get_custom_aabb(RID p_mesh) const {
	Mesh *mesh = mesh_owner.get_or_null(p_mesh);
	ERR_FAIL_NULL_V(mesh, AABB());
	return mesh->custom_aabb;
}

AABB MeshStorage::mesh_get_aabb(RID p_mesh, RID p_skeleton) {
	Mesh *mesh = mesh_owner.get_or_null(p_mesh);
	ERR_FAIL_NULL_V(mesh, AABB());

	if (mesh->custom_aabb != AABB()) {
		return mesh->custom_aabb;
	}

	Skeleton *skeleton = skeleton_owner.get_or_null(p_skeleton);

	// A mesh can be shared by multiple skeletons and we need to avoid using the AABB from a different skeleton.
	if (!skeleton || skeleton->size == 0 || (mesh->skeleton_aabb_version == skeleton->version && mesh->skeleton_aabb_rid == p_skeleton)) {
		return mesh->aabb;
	}

	AABB aabb;

	for (uint32_t i = 0; i < mesh->surface_count; i++) {
		AABB laabb;
		const Mesh::Surface &surface = *mesh->surfaces[i];
		if ((surface.format & RSE::ARRAY_FORMAT_BONES) && surface.bone_aabbs.size()) {
			int bs = surface.bone_aabbs.size();
			const AABB *skbones = surface.bone_aabbs.ptr();

			int sbs = skeleton->size;
			ERR_CONTINUE(bs > sbs);
			const float *baseptr = skeleton->data.ptr();

			bool found_bone_aabb = false;

			if (skeleton->use_2d) {
				for (int j = 0; j < bs; j++) {
					if (skbones[j].size == Vector3(-1, -1, -1)) {
						continue; //bone is unused
					}

					const float *dataptr = baseptr + j * 8;

					Transform3D mtx;

					mtx.basis.rows[0][0] = dataptr[0];
					mtx.basis.rows[0][1] = dataptr[1];
					mtx.origin.x = dataptr[3];

					mtx.basis.rows[1][0] = dataptr[4];
					mtx.basis.rows[1][1] = dataptr[5];
					mtx.origin.y = dataptr[7];

					// Transform bounds to skeleton's space before applying animation data.
					AABB baabb = surface.mesh_to_skeleton_xform.xform(skbones[j]);
					baabb = mtx.xform(baabb);

					if (!found_bone_aabb) {
						laabb = baabb;
						found_bone_aabb = true;
					} else {
						laabb.merge_with(baabb);
					}
				}
			} else {
				for (int j = 0; j < bs; j++) {
					if (skbones[j].size == Vector3(-1, -1, -1)) {
						continue; //bone is unused
					}

					const float *dataptr = baseptr + j * 12;

					Transform3D mtx;

					mtx.basis.rows[0][0] = dataptr[0];
					mtx.basis.rows[0][1] = dataptr[1];
					mtx.basis.rows[0][2] = dataptr[2];
					mtx.origin.x = dataptr[3];
					mtx.basis.rows[1][0] = dataptr[4];
					mtx.basis.rows[1][1] = dataptr[5];
					mtx.basis.rows[1][2] = dataptr[6];
					mtx.origin.y = dataptr[7];
					mtx.basis.rows[2][0] = dataptr[8];
					mtx.basis.rows[2][1] = dataptr[9];
					mtx.basis.rows[2][2] = dataptr[10];
					mtx.origin.z = dataptr[11];

					// Transform bounds to skeleton's space before applying animation data.
					AABB baabb = surface.mesh_to_skeleton_xform.xform(skbones[j]);
					baabb = mtx.xform(baabb);

					if (!found_bone_aabb) {
						laabb = baabb;
						found_bone_aabb = true;
					} else {
						laabb.merge_with(baabb);
					}
				}
			}

			if (found_bone_aabb) {
				// Transform skeleton bounds back to mesh's space if any animated AABB applied.
				laabb = surface.mesh_to_skeleton_xform.affine_inverse().xform(laabb);
			}

			if (laabb.size == Vector3()) {
				laabb = surface.aabb;
			}
		} else {
			laabb = surface.aabb;
		}

		if (i == 0) {
			aabb = laabb;
		} else {
			aabb.merge_with(laabb);
		}
	}

	// Bounds queries can refresh the skeleton cache, but must not mutate an
	// original selected mesh. Return the computed value without caching then.
	if (!mesh->selection_holds) {
		if (mesh->aabb != aabb) {
			_mesh_revision_advance(mesh);
		}
		mesh->aabb = aabb;
		mesh->skeleton_aabb_version = skeleton->version;
		mesh->skeleton_aabb_rid = p_skeleton;
	}
	return aabb;
}

void MeshStorage::mesh_set_path(RID p_mesh, const String &p_path) {
	Mesh *mesh = mesh_owner.get_or_null(p_mesh);
	ERR_FAIL_NULL(mesh);

	ERR_FAIL_COND_MSG(mesh->selection_holds, "Mesh selection must return before mutation.");
	mesh->path = p_path;
	_mesh_revision_advance(mesh);
}

String MeshStorage::mesh_get_path(RID p_mesh) const {
	Mesh *mesh = mesh_owner.get_or_null(p_mesh);
	ERR_FAIL_NULL_V(mesh, String());

	return mesh->path;
}

void MeshStorage::mesh_set_shadow_mesh(RID p_mesh, RID p_shadow_mesh) {
	ERR_FAIL_COND_MSG(p_mesh == p_shadow_mesh, "Cannot set a mesh as its own shadow mesh.");
	Mesh *mesh = mesh_owner.get_or_null(p_mesh);
	ERR_FAIL_NULL(mesh);
	ERR_FAIL_COND_MSG(mesh->selection_holds, "Mesh selection must return before mutation.");

	Mesh *shadow_mesh = mesh_owner.get_or_null(mesh->shadow_mesh);
	if (shadow_mesh) {
		shadow_mesh->shadow_owners.erase(mesh);
	}
	if (mesh->shadow_mesh != p_shadow_mesh) {
		RendererUtilities::bump_static_shadow_mutation_epoch();
	}
	mesh->shadow_mesh = p_shadow_mesh;
	_mesh_revision_advance(mesh);

	shadow_mesh = mesh_owner.get_or_null(mesh->shadow_mesh);

	if (shadow_mesh) {
		shadow_mesh->shadow_owners.insert(mesh);
	}

	mesh->dependency.changed_notify(Dependency::DEPENDENCY_CHANGED_MESH);
}

void MeshStorage::mesh_clear(RID p_mesh) {
	Mesh *mesh = mesh_owner.get_or_null(p_mesh);
	ERR_FAIL_NULL(mesh);
	ERR_FAIL_COND_MSG(mesh->selection_holds, "Mesh selection must return before mutation.");

	// Clear instance data before mesh data.
	for (MeshInstance *mi : mesh->instances) {
		_mesh_instance_clear(mi);
	}

	for (uint32_t i = 0; i < mesh->surface_count; i++) {
		_mesh_surface_clear(mesh, i);
	}
	if (mesh->surface_count > 0) {
		RendererUtilities::bump_gi_scene_mutation_epoch();
		RendererUtilities::bump_static_shadow_mutation_epoch();
		RendererUtilities::bump_mesh_mutation_epoch();
	}
	if (mesh->surfaces) {
		memfree(mesh->surfaces);
	}

	mesh->surfaces = nullptr;
	mesh->surface_count = 0;
	_mesh_revision_advance(mesh);
	mesh->material_cache.clear();
	mesh->has_bone_weights = false;
	mesh->aabb = AABB();
	_multimesh_mesh_changed(mesh);
	mesh->dependency.changed_notify(Dependency::DEPENDENCY_CHANGED_MESH);

	_mesh_invalidate_shadow_owners(mesh);
}

void MeshStorage::mesh_surface_remove(RID p_mesh, int p_surface) {
	Mesh *mesh = mesh_owner.get_or_null(p_mesh);
	ERR_FAIL_NULL(mesh);
	ERR_FAIL_COND_MSG(mesh->selection_holds, "Mesh selection must return before mutation.");
	ERR_FAIL_UNSIGNED_INDEX((uint32_t)p_surface, mesh->surface_count);

	// Clear instance data before mesh data.
	for (MeshInstance *mi : mesh->instances) {
		_mesh_instance_remove_surface(mi, p_surface);
	}

	RendererUtilities::bump_static_shadow_mutation_epoch();
	_mesh_surface_clear(mesh, p_surface);

	if ((uint32_t)p_surface < mesh->surface_count - 1) {
		memmove(mesh->surfaces + p_surface, mesh->surfaces + p_surface + 1, sizeof(Mesh::Surface *) * (mesh->surface_count - (p_surface + 1)));
	}
	mesh->surfaces = (Mesh::Surface **)memrealloc(mesh->surfaces, sizeof(Mesh::Surface *) * (mesh->surface_count - 1));
	--mesh->surface_count;
	_mesh_revision_advance(mesh);

	mesh->material_cache.clear();

	mesh->skeleton_aabb_version = 0;

	if (mesh->has_bone_weights) {
		mesh->has_bone_weights = false;
		for (uint32_t i = 0; i < mesh->surface_count; i++) {
			if (mesh->surfaces[i]->format & RSE::ARRAY_FORMAT_BONES) {
				mesh->has_bone_weights = true;
				break;
			}
		}
	}

	if (mesh->surface_count == 0) {
		mesh->aabb = AABB();
	} else {
		mesh->aabb = mesh->surfaces[0]->aabb;
		for (uint32_t i = 1; i < mesh->surface_count; i++) {
			mesh->aabb.merge_with(mesh->surfaces[i]->aabb);
		}
	}

	_multimesh_mesh_changed(mesh);
	mesh->dependency.changed_notify(Dependency::DEPENDENCY_CHANGED_MESH);

	_mesh_invalidate_shadow_owners(mesh);
}

void MeshStorage::mesh_debug_usage(List<RenderingServerTypes::MeshInfo> *r_info) {
	for (const RID &mesh_rid : mesh_owner.get_owned_list()) {
		Mesh *mesh = mesh_owner.get_or_null(mesh_rid);
		if (!mesh) {
			continue;
		}
		RenderingServerTypes::MeshInfo mesh_info;
		mesh_info.mesh = mesh_rid;
		mesh_info.path = mesh->path;

		for (uint32_t surface_index = 0; surface_index < mesh->surface_count; surface_index++) {
			MeshStorage::Mesh::Surface *surface = mesh->surfaces[surface_index];

			mesh_info.vertex_buffer_size += surface->vertex_buffer_size;
			mesh_info.attribute_buffer_size += surface->attribute_buffer_size;
			mesh_info.skin_buffer_size += surface->skin_buffer_size;
			mesh_info.index_buffer_size += surface->index_buffer_size;
			mesh_info.blend_shape_buffer_size += surface->blend_shape_buffer_size;
			mesh_info.vertex_count += surface->vertex_count;

			for (uint32_t lod_index = 0; lod_index < surface->lod_count; lod_index++) {
				mesh_info.lod_index_buffers_size += surface->lods[lod_index].index_buffer_size;
			}
		}

		r_info->push_back(mesh_info);
	}
}

bool MeshStorage::mesh_needs_instance(RID p_mesh, bool p_has_skeleton) {
	Mesh *mesh = mesh_owner.get_or_null(p_mesh);
	ERR_FAIL_NULL_V(mesh, false);

	return mesh->blend_shape_count > 0 || (mesh->has_bone_weights && p_has_skeleton);
}

Dependency *MeshStorage::mesh_get_dependency(RID p_mesh) const {
	Mesh *mesh = mesh_owner.get_or_null(p_mesh);
	ERR_FAIL_NULL_V(mesh, nullptr);

	return &mesh->dependency;
}

/* MESH INSTANCE */

RID MeshStorage::mesh_instance_create(RID p_base) {
	Mesh *mesh = mesh_owner.get_or_null(p_base);
	ERR_FAIL_NULL_V(mesh, RID());
	ERR_FAIL_COND_V_MSG(mesh->selection_holds, RID(), "Mesh selection must return before instance creation.");
	for (uint32_t i = 0; i < mesh->surface_count; i++) {
		ERR_FAIL_COND_V_MSG(mesh->surfaces[i]->external, RID(), "Indexed144 external surfaces do not support deformation instances.");
	}

	RID rid = mesh_instance_owner.make_rid();
	MeshInstance *mi = mesh_instance_owner.get_or_null(rid);

	mi->mesh = mesh;

	for (uint32_t i = 0; i < mesh->surface_count; i++) {
		_mesh_instance_add_surface(mi, mesh, i);
	}

	mi->I = mesh->instances.push_back(mi);
	_mesh_revision_advance(mesh);

	mi->dirty = true;

	return rid;
}

void MeshStorage::mesh_instance_free(RID p_rid) {
	MeshInstance *mi = mesh_instance_owner.get_or_null(p_rid);
	_mesh_instance_clear(mi);
	mi->mesh->instances.erase(mi->I);
	_mesh_revision_advance(mi->mesh);
	mi->I = nullptr;

	mesh_instance_owner.free(p_rid);
}

void MeshStorage::mesh_instance_set_skeleton(RID p_mesh_instance, RID p_skeleton) {
	MeshInstance *mi = mesh_instance_owner.get_or_null(p_mesh_instance);
	if (mi->skeleton == p_skeleton) {
		return;
	}
	RendererUtilities::bump_shadow_mutation_epoch();
	mi->skeleton = p_skeleton;
	mi->skeleton_version = 0;
	mi->dirty = true;
}

void MeshStorage::mesh_instance_set_blend_shape_weight(RID p_mesh_instance, int p_shape, float p_weight) {
	MeshInstance *mi = mesh_instance_owner.get_or_null(p_mesh_instance);
	ERR_FAIL_NULL(mi);
	ERR_FAIL_INDEX(p_shape, (int)mi->blend_weights.size());
	if (mi->blend_weights[p_shape] != p_weight) {
		RendererUtilities::bump_shadow_mutation_epoch();
	}
	mi->blend_weights[p_shape] = p_weight;
	mi->weights_dirty = true;
	//will be eventually updated
}

void MeshStorage::_mesh_instance_clear(MeshInstance *mi) {
	while (mi->surfaces.size()) {
		_mesh_instance_remove_surface(mi, mi->surfaces.size() - 1);
	}
	mi->dirty = false;
}

void MeshStorage::_mesh_instance_add_surface(MeshInstance *mi, Mesh *mesh, uint32_t p_surface) {
	if (mesh->blend_shape_count > 0 && mi->blend_weights_buffer.is_null()) {
		mi->blend_weights.resize(mesh->blend_shape_count);
		for (float &weight : mi->blend_weights) {
			weight = 0;
		}
		mi->blend_weights_buffer = RD::get_singleton()->storage_buffer_create(sizeof(float) * mi->blend_weights.size(), mi->blend_weights.span().reinterpret<uint8_t>());
		mi->weights_dirty = true;
	}

	MeshInstance::Surface s;
	if ((mesh->blend_shape_count > 0 || (mesh->surfaces[p_surface]->format & RSE::ARRAY_FORMAT_BONES)) && mesh->surfaces[p_surface]->vertex_buffer_size > 0) {
		_mesh_instance_add_surface_buffer(mi, mesh, &s, p_surface, 0);
	}

	mi->surfaces.push_back(s);
	mi->dirty = true;
}

void MeshStorage::_mesh_instance_add_surface_buffer(MeshInstance *mi, Mesh *mesh, MeshInstance::Surface *s, uint32_t p_surface, uint32_t p_buffer_index) {
	s->vertex_buffer[p_buffer_index] = RD::get_singleton()->vertex_buffer_create(mesh->surfaces[p_surface]->vertex_buffer_size, Vector<uint8_t>(), RD::BUFFER_CREATION_AS_STORAGE_BIT);

	Vector<RD::Uniform> uniforms;
	{
		RD::Uniform u;
		u.binding = 1;
		u.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
		u.append_id(s->vertex_buffer[p_buffer_index]);
		uniforms.push_back(u);
	}
	{
		RD::Uniform u;
		u.binding = 2;
		u.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
		if (mi->blend_weights_buffer.is_valid()) {
			u.append_id(mi->blend_weights_buffer);
		} else {
			u.append_id(default_rd_storage_buffer);
		}
		uniforms.push_back(u);
	}
	s->uniform_set[p_buffer_index] = RD::get_singleton()->uniform_set_create(uniforms, skeleton_shader.version_shader[0], SkeletonShader::UNIFORM_SET_INSTANCE);
}

void MeshStorage::_mesh_instance_remove_surface(MeshInstance *mi, int p_surface) {
	MeshInstance::Surface &surface = mi->surfaces[p_surface];

	if (surface.versions) {
		for (uint32_t j = 0; j < surface.version_count; j++) {
			RD::get_singleton()->free_rid(surface.versions[j].vertex_array);
		}
		memfree(surface.versions);
	}
	for (uint32_t i = 0; i < 2; i++) {
		if (surface.vertex_buffer[i].is_valid()) {
			RD::get_singleton()->free_rid(surface.vertex_buffer[i]);
		}
	}

	mi->surfaces.remove_at(p_surface);

	if (mi->surfaces.is_empty()) {
		if (mi->blend_weights_buffer.is_valid()) {
			RD::get_singleton()->free_rid(mi->blend_weights_buffer);
			mi->blend_weights_buffer = RID();
		}

		mi->blend_weights.clear();
		mi->weights_dirty = false;
		mi->skeleton_version = 0;
	}
	mi->dirty = true;
}

void MeshStorage::mesh_instance_check_for_update(RID p_mesh_instance) {
	MeshInstance *mi = mesh_instance_owner.get_or_null(p_mesh_instance);

	bool needs_update = mi->dirty;

	if (mi->weights_dirty && !mi->weight_update_list.in_list()) {
		dirty_mesh_instance_weights.add(&mi->weight_update_list);
		needs_update = true;
	}

	if (mi->array_update_list.in_list()) {
		return;
	}

	if (!needs_update && mi->skeleton.is_valid()) {
		Skeleton *sk = skeleton_owner.get_or_null(mi->skeleton);
		if (sk && sk->version != mi->skeleton_version) {
			needs_update = true;
		}
	}

	if (needs_update) {
		dirty_mesh_instance_arrays.add(&mi->array_update_list);
	}
}

void MeshStorage::mesh_instance_set_canvas_item_transform(RID p_mesh_instance, const Transform2D &p_transform) {
	MeshInstance *mi = mesh_instance_owner.get_or_null(p_mesh_instance);
	mi->canvas_item_transform_2d = p_transform;
}

void MeshStorage::update_mesh_instances() {
	while (dirty_mesh_instance_weights.first()) {
		MeshInstance *mi = dirty_mesh_instance_weights.first()->self();

		if (mi->blend_weights_buffer.is_valid()) {
			RD::get_singleton()->buffer_update(mi->blend_weights_buffer, 0, mi->blend_weights.size() * sizeof(float), mi->blend_weights.ptr());
		}
		dirty_mesh_instance_weights.remove(&mi->weight_update_list);
		mi->weights_dirty = false;
	}
	if (dirty_mesh_instance_arrays.first() == nullptr) {
		return; //nothing to do
	}

	//process skeletons and blend shapes
	uint64_t frame = RSG::rasterizer->get_frame_number();
	bool uses_motion_vectors = (RSG::viewport->get_num_viewports_with_motion_vectors() > 0) || (RendererCompositorStorage::get_singleton()->get_num_compositor_effects_with_motion_vectors() > 0);
	RD::ComputeListID compute_list = RD::get_singleton()->compute_list_begin();

	while (dirty_mesh_instance_arrays.first()) {
		MeshInstance *mi = dirty_mesh_instance_arrays.first()->self();

		Skeleton *sk = skeleton_owner.get_or_null(mi->skeleton);

		for (uint32_t i = 0; i < mi->surfaces.size(); i++) {
			if (mi->surfaces[i].uniform_set[0].is_null() || mi->mesh->surfaces[i]->uniform_set.is_null()) {
				// Skip over mesh instances that don't require their own uniform buffers.
				continue;
			}

			mi->surfaces[i].previous_buffer = mi->surfaces[i].current_buffer;

			if (uses_motion_vectors && mi->surfaces[i].last_change && (frame - mi->surfaces[i].last_change) <= 2) {
				// Use a 2-frame tolerance so that stepped skeletal animations have correct motion vectors
				// (stepped animation is common for distant NPCs).
				uint32_t new_buffer_index = mi->surfaces[i].current_buffer ^ 1;

				if (mi->surfaces[i].uniform_set[new_buffer_index].is_null()) {
					// Create the new vertex buffer on demand where the result for the current frame will be stored.
					_mesh_instance_add_surface_buffer(mi, mi->mesh, &mi->surfaces[i], i, new_buffer_index);
				}

				mi->surfaces[i].current_buffer = new_buffer_index;
			}

			mi->surfaces[i].last_change = frame;

			RID mi_surface_uniform_set = mi->surfaces[i].uniform_set[mi->surfaces[i].current_buffer];
			if (mi_surface_uniform_set.is_null()) {
				continue;
			}

			bool array_is_2d = mi->mesh->surfaces[i]->format & RSE::ARRAY_FLAG_USE_2D_VERTICES;

			RD::get_singleton()->compute_list_bind_compute_pipeline(compute_list, skeleton_shader.pipeline[array_is_2d ? SkeletonShader::SHADER_MODE_2D : SkeletonShader::SHADER_MODE_3D]);

			RD::get_singleton()->compute_list_bind_uniform_set(compute_list, mi_surface_uniform_set, SkeletonShader::UNIFORM_SET_INSTANCE);
			RD::get_singleton()->compute_list_bind_uniform_set(compute_list, mi->mesh->surfaces[i]->uniform_set, SkeletonShader::UNIFORM_SET_SURFACE);
			if (sk && sk->uniform_set_mi.is_valid()) {
				RD::get_singleton()->compute_list_bind_uniform_set(compute_list, sk->uniform_set_mi, SkeletonShader::UNIFORM_SET_SKELETON);
			} else {
				RD::get_singleton()->compute_list_bind_uniform_set(compute_list, skeleton_shader.default_skeleton_uniform_set, SkeletonShader::UNIFORM_SET_SKELETON);
			}

			SkeletonShader::PushConstant push_constant;

			push_constant.has_normal = mi->mesh->surfaces[i]->format & RSE::ARRAY_FORMAT_NORMAL;
			push_constant.has_tangent = mi->mesh->surfaces[i]->format & RSE::ARRAY_FORMAT_TANGENT;
			push_constant.has_skeleton = sk != nullptr && sk->use_2d == array_is_2d && (mi->mesh->surfaces[i]->format & RSE::ARRAY_FORMAT_BONES);
			push_constant.has_blend_shape = mi->mesh->blend_shape_count > 0;

			push_constant.normal_tangent_stride = (push_constant.has_normal ? 1 : 0) + (push_constant.has_tangent ? 1 : 0);

			push_constant.vertex_count = mi->mesh->surfaces[i]->vertex_count;
			push_constant.vertex_stride = ((mi->mesh->surfaces[i]->vertex_buffer_size / mi->mesh->surfaces[i]->vertex_count) / 4) - push_constant.normal_tangent_stride;
			push_constant.skin_stride = (mi->mesh->surfaces[i]->skin_buffer_size / mi->mesh->surfaces[i]->vertex_count) / 4;
			push_constant.skin_weight_offset = (mi->mesh->surfaces[i]->format & RSE::ARRAY_FLAG_USE_8_BONE_WEIGHTS) ? 4 : 2;

			Transform2D transform = Transform2D();
			if (sk && sk->use_2d) {
				transform = mi->canvas_item_transform_2d.affine_inverse() * sk->base_transform_2d;
			}
			push_constant.skeleton_transform_x[0] = transform.columns[0][0];
			push_constant.skeleton_transform_x[1] = transform.columns[0][1];
			push_constant.skeleton_transform_y[0] = transform.columns[1][0];
			push_constant.skeleton_transform_y[1] = transform.columns[1][1];
			push_constant.skeleton_transform_offset[0] = transform.columns[2][0];
			push_constant.skeleton_transform_offset[1] = transform.columns[2][1];

			Transform2D inverse_transform = transform.affine_inverse();
			push_constant.inverse_transform_x[0] = inverse_transform.columns[0][0];
			push_constant.inverse_transform_x[1] = inverse_transform.columns[0][1];
			push_constant.inverse_transform_y[0] = inverse_transform.columns[1][0];
			push_constant.inverse_transform_y[1] = inverse_transform.columns[1][1];
			push_constant.inverse_transform_offset[0] = inverse_transform.columns[2][0];
			push_constant.inverse_transform_offset[1] = inverse_transform.columns[2][1];

			push_constant.blend_shape_count = mi->mesh->blend_shape_count;
			push_constant.normalized_blend_shapes = mi->mesh->blend_shape_mode == RSE::BLEND_SHAPE_MODE_NORMALIZED;
			push_constant.pad1 = 0;

			RD::get_singleton()->compute_list_set_push_constant(compute_list, &push_constant, sizeof(SkeletonShader::PushConstant));

			//dispatch without barrier, so all is done at the same time
			RD::get_singleton()->compute_list_dispatch_threads(compute_list, push_constant.vertex_count, 1, 1);
#if defined(TESTS_ENABLED) && defined(MODULE_SKINNED_MESH_CAPTURE_TESTS_ENABLED)
			uint64_t &count = mi->surfaces[i].capture_test_dispatch_count[mi->surfaces[i].current_buffer];
			if (count != UINT64_MAX) {
				++count;
			}
#endif
		}

		mi->dirty = false;
		if (sk) {
			mi->skeleton_version = sk->version;
		}
		dirty_mesh_instance_arrays.remove(&mi->array_update_list);
	}

	RD::get_singleton()->compute_list_end();
}

Vector<RD::VertexAttribute> MeshStorage::_mesh_surface_vertex_attributes(uint64_t p_surface_format, uint64_t p_input_mask, bool p_instanced_surface, bool p_input_motion_vectors, bool p_point_size_emulated, uint32_t &r_position_stride) {
	Vector<RD::VertexAttribute> attributes;
	uint32_t normal_tangent_stride = 0;
	uint32_t attribute_stride = 0;
	uint32_t skin_stride = 0;

	r_position_stride = 0;

	for (int i = 0; i < RSE::ARRAY_INDEX; i++) {
		RD::VertexAttribute vd;
		vd.location = i;

		if (!(p_surface_format & (1ULL << i))) {
			vd.stride = 0;
			switch (i) {
				case RSE::ARRAY_VERTEX:
				case RSE::ARRAY_NORMAL:
					vd.format = RD::DATA_FORMAT_R32G32B32_SFLOAT;
					break;
				case RSE::ARRAY_TEX_UV:
				case RSE::ARRAY_TEX_UV2:
					vd.format = RD::DATA_FORMAT_R32G32_SFLOAT;
					break;
				case RSE::ARRAY_BONES:
					vd.format = RD::DATA_FORMAT_R32G32B32A32_UINT;
					break;
				case RSE::ARRAY_TANGENT:
				case RSE::ARRAY_COLOR:
				case RSE::ARRAY_CUSTOM0:
				case RSE::ARRAY_CUSTOM1:
				case RSE::ARRAY_CUSTOM2:
				case RSE::ARRAY_CUSTOM3:
				case RSE::ARRAY_WEIGHTS:
					vd.format = RD::DATA_FORMAT_R32G32B32A32_SFLOAT;
					break;
				default:
					DEV_ASSERT(false && "Unknown vertex format element.");
					break;
			}
		} else {
			// Mark that it needs a stride set (default uses 0).
			vd.stride = 1;

			switch (i) {
				case RSE::ARRAY_VERTEX: {
					vd.offset = r_position_stride;

					if (p_surface_format & RSE::ARRAY_FLAG_USE_2D_VERTICES) {
						vd.format = RD::DATA_FORMAT_R32G32_SFLOAT;
						r_position_stride = sizeof(float) * 2;
					} else {
						if (!p_instanced_surface && (p_surface_format & RSE::ARRAY_FLAG_COMPRESS_ATTRIBUTES)) {
							vd.format = RD::DATA_FORMAT_R16G16B16A16_UNORM;
							r_position_stride = sizeof(uint16_t) * 4;
						} else {
							vd.format = RD::DATA_FORMAT_R32G32B32_SFLOAT;
							r_position_stride = sizeof(float) * 3;
						}
					}

				} break;
				case RSE::ARRAY_NORMAL: {
					vd.offset = 0;

					if (!p_instanced_surface && (p_surface_format & RSE::ARRAY_FLAG_COMPRESS_ATTRIBUTES)) {
						vd.format = RD::DATA_FORMAT_R16G16_UNORM;
						normal_tangent_stride += sizeof(uint16_t) * 2;
					} else {
						vd.format = RD::DATA_FORMAT_R16G16B16A16_UNORM;
						// A small trick here: if we are uncompressed and we have normals, but no tangents. We need
						// the shader to think there are 4 components to "axis_tangent_attrib". So we give a size of 4,
						// but a stride based on only having 2 elements.
						if (!(p_surface_format & RSE::ARRAY_FORMAT_TANGENT)) {
							normal_tangent_stride += sizeof(uint16_t) * 2;
						} else {
							normal_tangent_stride += sizeof(uint16_t) * 4;
						}
					}
				} break;
				case RSE::ARRAY_TANGENT: {
					vd.stride = 0;
					vd.format = RD::DATA_FORMAT_R32G32B32A32_SFLOAT;
				} break;
				case RSE::ARRAY_COLOR: {
					vd.offset = attribute_stride;

					vd.format = RD::DATA_FORMAT_R8G8B8A8_UNORM;
					attribute_stride += sizeof(int8_t) * 4;
				} break;
				case RSE::ARRAY_TEX_UV: {
					vd.offset = attribute_stride;
					if (p_surface_format & RSE::ARRAY_FLAG_COMPRESS_ATTRIBUTES) {
						vd.format = RD::DATA_FORMAT_R16G16_UNORM;
						attribute_stride += sizeof(uint16_t) * 2;
					} else {
						vd.format = RD::DATA_FORMAT_R32G32_SFLOAT;
						attribute_stride += sizeof(float) * 2;
					}

				} break;
				case RSE::ARRAY_TEX_UV2: {
					vd.offset = attribute_stride;
					if (p_surface_format & RSE::ARRAY_FLAG_COMPRESS_ATTRIBUTES) {
						vd.format = RD::DATA_FORMAT_R16G16_UNORM;
						attribute_stride += sizeof(uint16_t) * 2;
					} else {
						vd.format = RD::DATA_FORMAT_R32G32_SFLOAT;
						attribute_stride += sizeof(float) * 2;
					}
				} break;
				case RSE::ARRAY_CUSTOM0:
				case RSE::ARRAY_CUSTOM1:
				case RSE::ARRAY_CUSTOM2:
				case RSE::ARRAY_CUSTOM3: {
					vd.offset = attribute_stride;

					int idx = i - RSE::ARRAY_CUSTOM0;
					const uint32_t fmt_shift[RSE::ARRAY_CUSTOM_COUNT] = { RSE::ARRAY_FORMAT_CUSTOM0_SHIFT, RSE::ARRAY_FORMAT_CUSTOM1_SHIFT, RSE::ARRAY_FORMAT_CUSTOM2_SHIFT, RSE::ARRAY_FORMAT_CUSTOM3_SHIFT };
					uint32_t fmt = (p_surface_format >> fmt_shift[idx]) & RSE::ARRAY_FORMAT_CUSTOM_MASK;
					const uint32_t fmtsize[RSE::ARRAY_CUSTOM_MAX] = { 4, 4, 4, 8, 4, 8, 12, 16 };
					const RD::DataFormat fmtrd[RSE::ARRAY_CUSTOM_MAX] = { RD::DATA_FORMAT_R8G8B8A8_UNORM, RD::DATA_FORMAT_R8G8B8A8_SNORM, RD::DATA_FORMAT_R16G16_SFLOAT, RD::DATA_FORMAT_R16G16B16A16_SFLOAT, RD::DATA_FORMAT_R32_SFLOAT, RD::DATA_FORMAT_R32G32_SFLOAT, RD::DATA_FORMAT_R32G32B32_SFLOAT, RD::DATA_FORMAT_R32G32B32A32_SFLOAT };
					vd.format = fmtrd[fmt];
					attribute_stride += fmtsize[fmt];
				} break;
				case RSE::ARRAY_BONES: {
					vd.offset = skin_stride;

					vd.format = RD::DATA_FORMAT_R16G16B16A16_UINT;
					skin_stride += sizeof(int16_t) * 4;
				} break;
				case RSE::ARRAY_WEIGHTS: {
					vd.offset = skin_stride;

					vd.format = RD::DATA_FORMAT_R16G16B16A16_UNORM;
					skin_stride += sizeof(int16_t) * 4;
				} break;
			}

			if (p_point_size_emulated) {
				vd.frequency = RD::VERTEX_FREQUENCY_INSTANCE;
			}
		}

		if (!(p_input_mask & (1ULL << i))) {
			continue; // Shader does not need this, skip it (but computing stride was important anyway)
		}

		attributes.push_back(vd);

		if (p_input_motion_vectors) {
			// Since the previous vertex, normal and tangent can't be part of the vertex format but they are required when
			// motion vectors are enabled, we opt to push a copy of the vertex attribute with a different location.
			switch (i) {
				case RSE::ARRAY_VERTEX: {
					vd.location = ATTRIBUTE_LOCATION_PREV_VERTEX;
				} break;
				case RSE::ARRAY_NORMAL: {
					vd.location = ATTRIBUTE_LOCATION_PREV_NORMAL;
				} break;
				case RSE::ARRAY_TANGENT: {
					vd.location = ATTRIBUTE_LOCATION_PREV_TANGENT;
				} break;
			}

			if (int(vd.location) != i) {
				attributes.push_back(vd);
			}
		}
	}

	// Update final stride.
	for (int i = 0; i < attributes.size(); i++) {
		if (attributes[i].stride == 0) {
			// Default location.
			continue;
		}

		int loc = attributes[i].location;
		if (loc == RSE::ARRAY_VERTEX || loc == ATTRIBUTE_LOCATION_PREV_VERTEX) {
			attributes.write[i].stride = r_position_stride;
		} else if ((loc < RSE::ARRAY_COLOR) || ((loc >= ATTRIBUTE_LOCATION_PREV_NORMAL) && (loc <= ATTRIBUTE_LOCATION_PREV_TANGENT))) {
			attributes.write[i].stride = normal_tangent_stride;
		} else if (loc < RSE::ARRAY_BONES) {
			attributes.write[i].stride = attribute_stride;
		} else {
			attributes.write[i].stride = skin_stride;
		}
	}

	return attributes;
}

RD::VertexFormatID MeshStorage::_mesh_surface_generate_vertex_format(uint64_t p_surface_format, uint64_t p_input_mask, bool p_instanced_surface, bool p_input_motion_vectors, bool p_point_size_emulated, uint32_t &r_position_stride) {
	return RD::get_singleton()->vertex_format_create(_mesh_surface_vertex_attributes(p_surface_format, p_input_mask, p_instanced_surface, p_input_motion_vectors, p_point_size_emulated, r_position_stride));
}

void MeshStorage::_mesh_surface_vertex_bindings(Mesh::Surface *s, uint64_t p_input_mask, bool p_input_motion_vectors, uint32_t p_position_stride, Vector<RID> &r_buffers, Vector<uint64_t> &r_offsets, MeshInstance::Surface *mis, uint32_t p_current_buffer, uint32_t p_previous_buffer) {
	r_buffers.clear();
	r_offsets.clear();
	RID buffer;
	uint64_t offset = 0;
	for (int i = 0; i < RSE::ARRAY_INDEX; i++) {
		offset = 0;

		if (!(s->format & (1ULL << i))) {
			// Not supplied by surface, use default buffers.
			buffer = mesh_default_rd_buffers[i];
		} else {
			// Supplied by surface, use buffer.
			switch (i) {
				case RSE::ARRAY_VERTEX:
				case RSE::ARRAY_NORMAL:
					offset = i == RSE::ARRAY_NORMAL ? p_position_stride * s->vertex_count : 0;
					buffer = mis != nullptr ? mis->vertex_buffer[p_current_buffer] : s->vertex_buffer;
					break;
				case RSE::ARRAY_TANGENT:
					buffer = mesh_default_rd_buffers[i];
					break;
				case RSE::ARRAY_COLOR:
				case RSE::ARRAY_TEX_UV:
				case RSE::ARRAY_TEX_UV2:
				case RSE::ARRAY_CUSTOM0:
				case RSE::ARRAY_CUSTOM1:
				case RSE::ARRAY_CUSTOM2:
				case RSE::ARRAY_CUSTOM3:
					buffer = s->attribute_buffer;
					break;
				case RSE::ARRAY_BONES:
				case RSE::ARRAY_WEIGHTS:
					buffer = s->skin_buffer;
					break;
			}
		}

		if (!(p_input_mask & (1ULL << i))) {
			continue; // Shader does not need this, skip it (but computing stride was important anyway)
		}

		r_buffers.push_back(buffer);
		r_offsets.push_back(offset);

		if (p_input_motion_vectors) {
			// Push the buffer for motion vector inputs.
			if (i == RSE::ARRAY_VERTEX || i == RSE::ARRAY_NORMAL || i == RSE::ARRAY_TANGENT) {
				if (mis && buffer != mesh_default_rd_buffers[i]) {
					r_buffers.push_back(mis->vertex_buffer[p_previous_buffer]);
				} else {
					r_buffers.push_back(buffer);
				}

				r_offsets.push_back(offset);
			}
		}
	}
}

void MeshStorage::_mesh_surface_generate_version_for_input_mask(Mesh::Surface::Version &v, Mesh::Surface *s, uint64_t p_input_mask, bool p_input_motion_vectors, bool p_point_size_emulated, MeshInstance::Surface *mis, uint32_t p_current_buffer, uint32_t p_previous_buffer) {
	uint32_t position_stride = 0;
	v.vertex_format = _mesh_surface_generate_vertex_format(s->format, p_input_mask, mis != nullptr, p_input_motion_vectors, p_point_size_emulated, position_stride);

	Vector<RID> buffers;
	Vector<uint64_t> offsets;
	_mesh_surface_vertex_bindings(s, p_input_mask, p_input_motion_vectors, position_stride, buffers, offsets, mis, p_current_buffer, p_previous_buffer);

	v.input_mask = p_input_mask;
	v.current_buffer = p_current_buffer;
	v.previous_buffer = p_previous_buffer;
	v.input_motion_vectors = p_input_motion_vectors;
	v.point_size_emulated = p_point_size_emulated;
	v.vertex_array = RD::get_singleton()->vertex_array_create(p_point_size_emulated ? 0 : s->vertex_count, v.vertex_format, buffers, offsets);
}

////////////////// MULTIMESH

RID MeshStorage::_multimesh_allocate() {
	return multimesh_owner.allocate_rid();
}
void MeshStorage::_multimesh_initialize(RID p_rid) {
	MultiMesh multimesh;
	multimesh.self = p_rid;
	multimesh_owner.initialize_rid(p_rid, multimesh);
}

void MeshStorage::_multimesh_free(RID p_rid) {
	// Remove from interpolator.
	_interpolation_data.notify_free_multimesh(p_rid);
	_update_dirty_multimeshes();
	multimesh_allocate_data(p_rid, 0, RSE::MULTIMESH_TRANSFORM_2D);
	MultiMesh *multimesh = multimesh_owner.get_or_null(p_rid);
	if (Mesh *mesh = mesh_owner.get_or_null(multimesh->mesh)) {
		mesh->multimeshes.erase(multimesh);
	}
	multimesh->dependency.deleted_notify(p_rid);
	multimesh_owner.free(p_rid);
}

void MeshStorage::_multimesh_allocate_data(RID p_multimesh, int p_instances, RSE::MultimeshTransformFormat p_transform_format, bool p_use_colors, bool p_use_custom_data, bool p_use_indirect) {
	MultiMesh *multimesh = multimesh_owner.get_or_null(p_multimesh);
	ERR_FAIL_NULL(multimesh);
	uint32_t buffer_size;
	ERR_FAIL_COND(_multimesh_buffer_size(p_instances, p_transform_format, p_use_colors, p_use_custom_data, false, buffer_size) != OK);

	if (multimesh->instances == p_instances && multimesh->xform_format == p_transform_format && multimesh->uses_colors == p_use_colors && multimesh->uses_custom_data == p_use_custom_data && multimesh->indirect == p_use_indirect && (!p_instances || multimesh->buffer.is_valid())) {
		_multimesh_restore_command_buffer(multimesh);
		return;
	}
	multimesh->data_version++;
	if (p_transform_format == RSE::MULTIMESH_TRANSFORM_3D || multimesh->xform_format == RSE::MULTIMESH_TRANSFORM_3D) {
		RendererUtilities::bump_gi_scene_mutation_epoch();
		if (multimesh->shadow_static_cached) {
			multimesh->shadow_static_cached = false;
			RendererUtilities::bump_static_shadow_mutation_epoch();
		} else {
			RendererUtilities::bump_shadow_mutation_epoch();
		}
	}

	if (multimesh->buffer.is_valid()) {
		RD::get_singleton()->free_rid(multimesh->buffer);
		multimesh->buffer = RID();
		multimesh->uniform_set_2d = RID(); //cleared by dependency
		multimesh->uniform_set_3d = RID(); //cleared by dependency
	}

	if (multimesh->command_buffer.is_valid()) {
		RD::get_singleton()->free_rid(multimesh->command_buffer);
		multimesh->command_buffer = RID();
	}

	if (multimesh->data_cache_dirty_regions) {
		memdelete_arr(multimesh->data_cache_dirty_regions);
		multimesh->data_cache_dirty_regions = nullptr;
		multimesh->data_cache_dirty_region_count = 0;
	}

	if (multimesh->previous_data_cache_dirty_regions) {
		memdelete_arr(multimesh->previous_data_cache_dirty_regions);
		multimesh->previous_data_cache_dirty_regions = nullptr;
		multimesh->previous_data_cache_dirty_region_count = 0;
	}

	multimesh->instances = p_instances;
	multimesh->xform_format = p_transform_format;
	multimesh->uses_colors = p_use_colors;
	multimesh->color_offset_cache = p_transform_format == RSE::MULTIMESH_TRANSFORM_2D ? 8 : 12;
	multimesh->uses_custom_data = p_use_custom_data;
	multimesh->custom_data_offset_cache = multimesh->color_offset_cache + (p_use_colors ? 4 : 0);
	multimesh->stride_cache = multimesh->custom_data_offset_cache + (p_use_custom_data ? 4 : 0);
	multimesh->buffer_set = false;

	_multimesh_invalidate_command_buffer(multimesh);
	multimesh->indirect = p_use_indirect;

	//print_line("allocate, elements: " + itos(p_instances) + " 2D: " + itos(p_transform_format == RSE::MULTIMESH_TRANSFORM_2D) + " colors " + itos(multimesh->uses_colors) + " data " + itos(multimesh->uses_custom_data) + " stride " + itos(multimesh->stride_cache) + " total size " + itos(multimesh->stride_cache * multimesh->instances));
	multimesh->data_cache = Vector<float>();
	multimesh->aabb = AABB();
	multimesh->aabb_dirty = false;
	multimesh->visible_instances = MIN(multimesh->visible_instances, multimesh->instances);
	multimesh->motion_vectors_current_offset = 0;
	multimesh->motion_vectors_previous_offset = 0;
	multimesh->motion_vectors_last_change = -1;
	multimesh->motion_vectors_enabled = false;

	if (multimesh->instances) {
		multimesh->buffer = _multimesh_storage_buffer_create(buffer_size);
		if (multimesh->buffer.is_null()) {
			multimesh->dependency.changed_notify(Dependency::DEPENDENCY_CHANGED_MULTIMESH);
			ERR_FAIL_MSG("MultiMesh instance buffer allocation failed; drawing is disabled.");
		}
	}

	_multimesh_rebuild_command_buffer(multimesh);
	multimesh->dependency.changed_notify(Dependency::DEPENDENCY_CHANGED_MULTIMESH);
}

bool MeshStorage::_multimesh_scene_uses_motion_vectors() const {
	bool uses_motion_vectors = (RSG::viewport && RSG::viewport->get_num_viewports_with_motion_vectors() > 0) || (RendererCompositorStorage::get_singleton() && RendererCompositorStorage::get_singleton()->get_num_compositor_effects_with_motion_vectors() > 0);
#ifdef TESTS_ENABLED
	uses_motion_vectors = uses_motion_vectors || multimesh_test_faults.force_motion_vectors;
#endif
	return uses_motion_vectors;
}

uint32_t MeshStorage::_multimesh_current_frame_number() const {
#ifdef TESTS_ENABLED
	if (multimesh_test_faults.override_frame_number) {
		return multimesh_test_faults.frame_number;
	}
#endif
	return RSG::rasterizer ? RSG::rasterizer->get_frame_number() : 0;
}

bool MeshStorage::_multimesh_enable_motion_vectors(MultiMesh *multimesh) {
	if (multimesh->motion_vectors_enabled || multimesh->instances == 0) {
		return true;
	}
	uint32_t new_buffer_size;
	ERR_FAIL_COND_V(_multimesh_buffer_size(multimesh->instances, multimesh->xform_format, multimesh->uses_colors, multimesh->uses_custom_data, true, new_buffer_size) != OK, false);
	const uint32_t buffer_size = new_buffer_size / 2;
	ERR_FAIL_COND_V(!multimesh->buffer.is_valid(), false);

	Vector<float> doubled_cache;
	if (!multimesh->data_cache.is_empty()) {
		ERR_FAIL_COND_V(multimesh->data_cache.size() * sizeof(float) != buffer_size, false);
		ERR_FAIL_COND_V(doubled_cache.resize(new_buffer_size / sizeof(float)) != OK, false);
		memcpy(doubled_cache.ptrw(), multimesh->data_cache.ptr(), buffer_size);
		memcpy(reinterpret_cast<uint8_t *>(doubled_cache.ptrw()) + buffer_size, multimesh->data_cache.ptr(), buffer_size);
	}

	RID new_buffer = _multimesh_storage_buffer_create(new_buffer_size);
	Error error = new_buffer.is_valid() ? OK : ERR_CANT_CREATE;
	if (error == OK && multimesh->buffer_set && multimesh->data_cache.is_empty()) {
		// Retain the original two GPU copies when there is no CPU cache.
		error = _multimesh_buffer_copy(multimesh->buffer, new_buffer, 0, 0, buffer_size);
		if (error == OK) {
			error = _multimesh_buffer_copy(multimesh->buffer, new_buffer, 0, buffer_size, buffer_size);
		}
	} else if (error == OK && !doubled_cache.is_empty()) {
		error = _multimesh_buffer_update(new_buffer, 0, new_buffer_size, doubled_cache.ptr());
	}
	if (error != OK) {
		if (new_buffer.is_valid()) {
			RD::get_singleton()->free_rid(new_buffer);
		}
		_multimesh_invalidate_gpu_resources(multimesh);
		multimesh->dependency.changed_notify(Dependency::DEPENDENCY_CHANGED_MULTIMESH);
		ERR_PRINT("MultiMesh motion-buffer replacement failed; drawing is disabled.");
		return false;
	}

	RD::get_singleton()->free_rid(multimesh->buffer);
	multimesh->buffer = new_buffer;
	if (!doubled_cache.is_empty()) {
		multimesh->data_cache = doubled_cache;
	}
	multimesh->motion_vectors_enabled = true;
	multimesh->motion_vectors_current_offset = 0;
	multimesh->motion_vectors_previous_offset = 0;
	multimesh->motion_vectors_last_change = -1;
	multimesh->uniform_set_2d = RID();
	multimesh->uniform_set_3d = RID();
	_multimesh_rebuild_command_buffer(multimesh);
	multimesh->dependency.changed_notify(Dependency::DEPENDENCY_CHANGED_MULTIMESH);
	return true;
}

void MeshStorage::_multimesh_get_motion_vectors_offsets(RID p_multimesh, uint32_t &r_current_offset, uint32_t &r_prev_offset) {
	MultiMesh *multimesh = multimesh_owner.get_or_null(p_multimesh);
	ERR_FAIL_NULL(multimesh);
	r_current_offset = multimesh->motion_vectors_current_offset;
	if (!_multimesh_uses_motion_vectors(multimesh)) {
		multimesh->motion_vectors_previous_offset = multimesh->motion_vectors_current_offset;
	}
	r_prev_offset = multimesh->motion_vectors_previous_offset;
}

bool MeshStorage::_multimesh_uses_motion_vectors_offsets(RID p_multimesh) {
	MultiMesh *multimesh = multimesh_owner.get_or_null(p_multimesh);
	ERR_FAIL_NULL_V(multimesh, false);
	return _multimesh_uses_motion_vectors(multimesh);
}

int MeshStorage::_multimesh_get_instance_count(RID p_multimesh) const {
	MultiMesh *multimesh = multimesh_owner.get_or_null(p_multimesh);
	ERR_FAIL_NULL_V(multimesh, 0);
	return multimesh->instances;
}

void MeshStorage::_multimesh_invalidate_gpu_resources(MultiMesh *multimesh) {
	if (multimesh->buffer.is_valid()) {
		RD::get_singleton()->free_rid(multimesh->buffer);
		multimesh->buffer = RID();
	}
	multimesh->uniform_set_2d = RID();
	multimesh->uniform_set_3d = RID();
	multimesh->buffer_set = false;
	_multimesh_invalidate_command_buffer(multimesh);
}

void MeshStorage::_multimesh_invalidate_command_buffer(MultiMesh *multimesh) {
	if (multimesh->command_buffer.is_valid()) {
		RD::get_singleton()->free_rid(multimesh->command_buffer);
		multimesh->command_buffer = RID();
	}
	multimesh->command_buffer_bytes = 0;
}

void MeshStorage::_multimesh_rebuild_command_buffer(MultiMesh *multimesh) {
	_multimesh_invalidate_command_buffer(multimesh);
	if (!multimesh->indirect || !multimesh->instances || !multimesh->buffer.is_valid()) {
		return;
	}
	Mesh *mesh = mesh_owner.get_or_null(multimesh->mesh);
	if (!mesh || mesh->surface_count == 0) {
		return;
	}
	const uint64_t byte_count = uint64_t(mesh->surface_count) * sizeof(uint32_t) * INDIRECT_MULTIMESH_COMMAND_STRIDE;
	ERR_FAIL_COND(byte_count > UINT32_MAX);
	Vector<uint8_t> bytes;
	bytes.resize_initialized(byte_count);
	const uint32_t visible = multimesh->visible_instances < 0 ? uint32_t(multimesh->instances) : uint32_t(multimesh->visible_instances);
	for (uint32_t i = 0; i < mesh->surface_count; i++) {
		uint32_t offset = i * sizeof(uint32_t) * INDIRECT_MULTIMESH_COMMAND_STRIDE;
		encode_uint32(mesh_surface_get_vertices_drawn_count(mesh->surfaces[i]), bytes.ptrw() + offset);
		encode_uint32(visible, bytes.ptrw() + offset + sizeof(uint32_t));
	}
	multimesh->command_buffer = _multimesh_storage_buffer_create(bytes.size(), bytes, RD::STORAGE_BUFFER_USAGE_DISPATCH_INDIRECT, true);
	if (multimesh->command_buffer.is_valid()) {
		multimesh->command_buffer_bytes = bytes.size();
	} else {
		ERR_PRINT("MultiMesh indirect command buffer allocation failed; drawing is disabled.");
	}
}

void MeshStorage::_multimesh_restore_command_buffer(MultiMesh *multimesh) {
	if (!multimesh->indirect || !multimesh->instances || !multimesh->buffer.is_valid()) {
		return;
	}
	Mesh *mesh = mesh_owner.get_or_null(multimesh->mesh);
	if (!mesh || !mesh->surface_count) {
		return;
	}
	const uint64_t bytes = uint64_t(mesh->surface_count) * sizeof(uint32_t) * INDIRECT_MULTIMESH_COMMAND_STRIDE;
	if (!multimesh->command_buffer.is_valid() || bytes != multimesh->command_buffer_bytes) {
		_multimesh_rebuild_command_buffer(multimesh);
		multimesh->dependency.changed_notify(Dependency::DEPENDENCY_CHANGED_MULTIMESH);
	}
}

void MeshStorage::_multimesh_mesh_changed(Mesh *p_mesh) {
	// Dependency notifications can remove or replace a MultiMesh. Resolve each
	// original native RID again rather than retaining pointers across callbacks.
	LocalVector<RID> affected;
	for (MultiMesh *multimesh : p_mesh->multimeshes) {
		affected.push_back(multimesh->self);
	}
	for (RID rid : affected) {
		MultiMesh *multimesh = multimesh_owner.get_or_null(rid);
		if (multimesh && mesh_owner.get_or_null(multimesh->mesh) == p_mesh) {
			_multimesh_refresh_mesh(multimesh);
		}
	}
}

void MeshStorage::_multimesh_set_mesh(RID p_multimesh, RID p_mesh) {
	MultiMesh *multimesh = multimesh_owner.get_or_null(p_multimesh);
	ERR_FAIL_NULL(multimesh);
	if (multimesh->mesh == p_mesh) {
		_multimesh_restore_command_buffer(multimesh);
		return;
	}
	if (multimesh->xform_format == RSE::MULTIMESH_TRANSFORM_3D) {
		if (multimesh->shadow_static_cached) {
			multimesh->shadow_static_cached = false;
			RendererUtilities::bump_static_shadow_mutation_epoch();
		} else {
			RendererUtilities::bump_shadow_mutation_epoch();
		}
	}
	multimesh->data_version++;
	if (Mesh *old_mesh = mesh_owner.get_or_null(multimesh->mesh)) {
		old_mesh->multimeshes.erase(multimesh);
	}
	multimesh->mesh = p_mesh;
	if (Mesh *mesh = mesh_owner.get_or_null(p_mesh)) {
		mesh->multimeshes.insert(multimesh);
	}
	_multimesh_refresh_mesh(multimesh);
}

void MeshStorage::_multimesh_refresh_mesh(MultiMesh *multimesh) {
	_multimesh_rebuild_command_buffer(multimesh);

	if (multimesh->instances == 0) {
		multimesh->aabb = AABB();
		multimesh->aabb_dirty = false;
		multimesh->dependency.changed_notify(Dependency::DEPENDENCY_CHANGED_MESH);
		return;
	}

	if (multimesh->mesh.is_null()) {
		multimesh->aabb = AABB();
		multimesh->aabb_dirty = false;
	} else if (multimesh->data_cache.size()) {
		//we have a data cache, just mark it dirt
		_multimesh_mark_all_dirty(multimesh, false, true);
	} else if (multimesh->instances && multimesh->custom_aabb == AABB()) {
		//need to re-create AABB unfortunately, calling this has a penalty
		// A custom AABB replaces automatic bounds, so never read the instance buffer back for it.
		if (multimesh->buffer_set) {
#ifdef DEBUG_ENABLED
			// Test evidence for the zero-readback contract; debug templates only.
			print_line("MM_AUTO_AABB_READBACK multimesh=" + itos(multimesh->self.get_id()) + " instances=" + itos(multimesh->instances));
#endif
			Vector<uint8_t> buffer = _multimesh_buffer_get_data(multimesh->buffer);
			const uint64_t required = uint64_t(multimesh->motion_vectors_current_offset + multimesh->instances) * multimesh->stride_cache * sizeof(float);
			if (uint64_t(buffer.size()) < required) {
				_multimesh_invalidate_gpu_resources(multimesh);
				multimesh->dependency.changed_notify(Dependency::DEPENDENCY_CHANGED_MULTIMESH);
				ERR_FAIL_MSG("MultiMesh instance readback failed during mesh dependency refresh.");
			}
			const uint8_t *r = buffer.ptr() + multimesh->motion_vectors_current_offset * multimesh->stride_cache * sizeof(float);
			const float *data = reinterpret_cast<const float *>(r);
			_multimesh_re_create_aabb(multimesh, data, multimesh->instances);
		}
	}

	multimesh->dependency.changed_notify(Dependency::DEPENDENCY_CHANGED_MESH);
}

#define MULTIMESH_DIRTY_REGION_SIZE 512

bool MeshStorage::_multimesh_make_local(MultiMesh *multimesh) const {
	if (multimesh->data_cache.size() > 0) {
		return true; //already local
	}
	if (multimesh->instances == 0) {
		return true;
	}
	ERR_FAIL_COND_V(!multimesh->buffer.is_valid(), false);

	// this means that the user wants to load/save individual elements,
	// for this, the data must reside on CPU, so just copy it there.
	uint32_t buffer_size = multimesh->instances * multimesh->stride_cache;
	if (multimesh->motion_vectors_enabled) {
		buffer_size *= 2;
	}
	const uint64_t expected_bytes = uint64_t(buffer_size) * sizeof(float);
	Vector<uint8_t> gpu_buffer;
	if (multimesh->buffer_set) {
		gpu_buffer = _multimesh_buffer_get_data(multimesh->buffer);
		if (uint64_t(gpu_buffer.size()) < expected_bytes) {
			const_cast<MeshStorage *>(this)->_multimesh_invalidate_gpu_resources(multimesh);
			multimesh->dependency.changed_notify(Dependency::DEPENDENCY_CHANGED_MULTIMESH);
			ERR_FAIL_V_MSG(false, "MultiMesh instance readback failed; drawing is disabled.");
		}
	}

	ERR_FAIL_COND_V(multimesh->data_cache.resize(buffer_size) != OK, false);
	{
		float *w = multimesh->data_cache.ptrw();

		if (multimesh->buffer_set) {
			const uint8_t *r = gpu_buffer.ptr();
			memcpy(w, r, expected_bytes);
		} else {
			memset(w, 0, expected_bytes);
		}
	}
	uint32_t data_cache_dirty_region_count = Math::division_round_up(multimesh->instances, MULTIMESH_DIRTY_REGION_SIZE);
	multimesh->data_cache_dirty_regions = memnew_arr(bool, data_cache_dirty_region_count);
	memset(multimesh->data_cache_dirty_regions, 0, data_cache_dirty_region_count * sizeof(bool));
	multimesh->data_cache_dirty_region_count = 0;

	multimesh->previous_data_cache_dirty_regions = memnew_arr(bool, data_cache_dirty_region_count);
	memset(multimesh->previous_data_cache_dirty_regions, 0, data_cache_dirty_region_count * sizeof(bool));
	multimesh->previous_data_cache_dirty_region_count = 0;
	return true;
}

void MeshStorage::_multimesh_update_motion_vectors_data_cache(MultiMesh *multimesh) {
	ERR_FAIL_COND(multimesh->data_cache.is_empty());

	if (!multimesh->motion_vectors_enabled) {
		return;
	}

	uint32_t frame = _multimesh_current_frame_number();
	if (multimesh->motion_vectors_last_change != frame) {
		multimesh->motion_vectors_previous_offset = multimesh->motion_vectors_current_offset;
		multimesh->motion_vectors_current_offset = multimesh->instances - multimesh->motion_vectors_current_offset;
		multimesh->motion_vectors_last_change = frame;

		if (multimesh->previous_data_cache_dirty_region_count > 0) {
			uint8_t *data = (uint8_t *)multimesh->data_cache.ptrw();
			uint32_t current_ofs = multimesh->motion_vectors_current_offset * multimesh->stride_cache * sizeof(float);
			uint32_t previous_ofs = multimesh->motion_vectors_previous_offset * multimesh->stride_cache * sizeof(float);
			uint32_t visible_instances = multimesh->visible_instances >= 0 ? multimesh->visible_instances : multimesh->instances;
			uint32_t visible_region_count = visible_instances == 0 ? 0 : Math::division_round_up(visible_instances, (uint32_t)MULTIMESH_DIRTY_REGION_SIZE);
			uint32_t region_size = multimesh->stride_cache * MULTIMESH_DIRTY_REGION_SIZE * sizeof(float);
			uint32_t size = multimesh->stride_cache * (uint32_t)multimesh->instances * (uint32_t)sizeof(float);
			for (uint32_t i = 0; i < visible_region_count; i++) {
				if (multimesh->previous_data_cache_dirty_regions[i]) {
					uint32_t offset = i * region_size;
					memcpy(data + current_ofs + offset, data + previous_ofs + offset, MIN(region_size, size - offset));
				}
			}
		}
	}
}

bool MeshStorage::_multimesh_uses_motion_vectors(MultiMesh *multimesh) {
	return (_multimesh_current_frame_number() - multimesh->motion_vectors_last_change) < 2;
}

void MeshStorage::_multimesh_mark_dirty(MultiMesh *multimesh, int p_index, bool p_aabb) {
	uint32_t region_index = p_index / MULTIMESH_DIRTY_REGION_SIZE;
#ifdef DEBUG_ENABLED
	uint32_t data_cache_dirty_region_count = Math::division_round_up(multimesh->instances, MULTIMESH_DIRTY_REGION_SIZE);
	ERR_FAIL_UNSIGNED_INDEX(region_index, data_cache_dirty_region_count); //bug
#endif
	if (!multimesh->data_cache_dirty_regions[region_index]) {
		multimesh->data_cache_dirty_regions[region_index] = true;
		multimesh->data_cache_dirty_region_count++;
	}

	if (p_aabb) {
		multimesh->aabb_dirty = true;
	}

	if (!multimesh->dirty) {
		multimesh->dirty_list = multimesh_dirty_list;
		multimesh_dirty_list = multimesh;
		multimesh->dirty = true;
	}
}

void MeshStorage::_multimesh_mark_all_dirty(MultiMesh *multimesh, bool p_data, bool p_aabb) {
	if (p_data) {
		uint32_t data_cache_dirty_region_count = Math::division_round_up(multimesh->instances, MULTIMESH_DIRTY_REGION_SIZE);

		for (uint32_t i = 0; i < data_cache_dirty_region_count; i++) {
			if (!multimesh->data_cache_dirty_regions[i]) {
				multimesh->data_cache_dirty_regions[i] = true;
				multimesh->data_cache_dirty_region_count++;
			}
		}
	}

	if (p_aabb) {
		multimesh->aabb_dirty = true;
	}

	if (!multimesh->dirty) {
		multimesh->dirty_list = multimesh_dirty_list;
		multimesh_dirty_list = multimesh;
		multimesh->dirty = true;
	}
}

void MeshStorage::_multimesh_re_create_aabb(MultiMesh *multimesh, const float *p_data, int p_instances) {
	if (multimesh->mesh.is_null()) {
		multimesh->aabb = AABB();
		return;
	}
	if (multimesh->custom_aabb != AABB()) {
		return;
	}
	AABB aabb;
	AABB mesh_aabb = mesh_get_aabb(multimesh->mesh);
	for (int i = 0; i < p_instances; i++) {
		const float *data = p_data + multimesh->stride_cache * i;
		Transform3D t;

		if (multimesh->xform_format == RSE::MULTIMESH_TRANSFORM_3D) {
			t.basis.rows[0][0] = data[0];
			t.basis.rows[0][1] = data[1];
			t.basis.rows[0][2] = data[2];
			t.origin.x = data[3];
			t.basis.rows[1][0] = data[4];
			t.basis.rows[1][1] = data[5];
			t.basis.rows[1][2] = data[6];
			t.origin.y = data[7];
			t.basis.rows[2][0] = data[8];
			t.basis.rows[2][1] = data[9];
			t.basis.rows[2][2] = data[10];
			t.origin.z = data[11];

		} else {
			t.basis.rows[0][0] = data[0];
			t.basis.rows[0][1] = data[1];
			t.origin.x = data[3];

			t.basis.rows[1][0] = data[4];
			t.basis.rows[1][1] = data[5];
			t.origin.y = data[7];
		}

		if (i == 0) {
			aabb = t.xform(mesh_aabb);
		} else {
			aabb.merge_with(t.xform(mesh_aabb));
		}
	}

	multimesh->aabb = aabb;
}

void MeshStorage::_multimesh_create_indirect_command_buffer(MultiMesh *multimesh) {
	ERR_FAIL_COND(!multimesh->indirect);
	ERR_FAIL_COND(multimesh->command_buffer.is_valid());
	Mesh *mesh = mesh_owner.get_or_null(multimesh->mesh);
	ERR_FAIL_NULL(mesh);
	if (mesh->surface_count == 0) {
		return;
	}
	Vector<uint8_t> new_vector;
	new_vector.resize_initialized(sizeof(uint32_t) * INDIRECT_MULTIMESH_COMMAND_STRIDE * mesh->surface_count);

	for (uint32_t i = 0; i < mesh->surface_count; i++) {
		uint32_t count = mesh_surface_get_vertices_drawn_count(mesh->surfaces[i]);
		new_vector.set(i * sizeof(uint32_t) * INDIRECT_MULTIMESH_COMMAND_STRIDE, static_cast<uint8_t>(count));
		new_vector.set(i * sizeof(uint32_t) * INDIRECT_MULTIMESH_COMMAND_STRIDE + 1, static_cast<uint8_t>(count >> 8));
		new_vector.set(i * sizeof(uint32_t) * INDIRECT_MULTIMESH_COMMAND_STRIDE + 2, static_cast<uint8_t>(count >> 16));
		new_vector.set(i * sizeof(uint32_t) * INDIRECT_MULTIMESH_COMMAND_STRIDE + 3, static_cast<uint8_t>(count >> 24));
	}

	RID new_buffer = RD::get_singleton()->storage_buffer_create(sizeof(uint32_t) * INDIRECT_MULTIMESH_COMMAND_STRIDE * mesh->surface_count, new_vector, RD::STORAGE_BUFFER_USAGE_DISPATCH_INDIRECT);
	multimesh->command_buffer = new_buffer;
}

void MeshStorage::_multimesh_instance_set_transform(RID p_multimesh, int p_index, const Transform3D &p_transform) {
	MultiMesh *multimesh = multimesh_owner.get_or_null(p_multimesh);
	ERR_FAIL_NULL(multimesh);
	ERR_FAIL_INDEX(p_index, multimesh->instances);
	ERR_FAIL_COND(multimesh->xform_format != RSE::MULTIMESH_TRANSFORM_3D);

	ERR_FAIL_COND(!_multimesh_make_local(multimesh));
	if (multimesh->xform_format == RSE::MULTIMESH_TRANSFORM_3D) {
		RendererUtilities::bump_gi_scene_mutation_epoch();
		if (multimesh->shadow_static_cached) {
			multimesh->shadow_static_cached = false;
			RendererUtilities::bump_static_shadow_mutation_epoch();
		} else {
			RendererUtilities::bump_shadow_mutation_epoch();
		}
	}
	multimesh->data_version++;

	bool uses_motion_vectors = _multimesh_scene_uses_motion_vectors();
	if (uses_motion_vectors) {
		ERR_FAIL_COND(!_multimesh_enable_motion_vectors(multimesh));
	}

	_multimesh_update_motion_vectors_data_cache(multimesh);

	{
		float *w = multimesh->data_cache.ptrw();

		float *dataptr = w + (multimesh->motion_vectors_current_offset + p_index) * multimesh->stride_cache;

		dataptr[0] = p_transform.basis.rows[0][0];
		dataptr[1] = p_transform.basis.rows[0][1];
		dataptr[2] = p_transform.basis.rows[0][2];
		dataptr[3] = p_transform.origin.x;
		dataptr[4] = p_transform.basis.rows[1][0];
		dataptr[5] = p_transform.basis.rows[1][1];
		dataptr[6] = p_transform.basis.rows[1][2];
		dataptr[7] = p_transform.origin.y;
		dataptr[8] = p_transform.basis.rows[2][0];
		dataptr[9] = p_transform.basis.rows[2][1];
		dataptr[10] = p_transform.basis.rows[2][2];
		dataptr[11] = p_transform.origin.z;
	}

	_multimesh_mark_dirty(multimesh, p_index, true);
}

void MeshStorage::_multimesh_instance_set_transform_2d(RID p_multimesh, int p_index, const Transform2D &p_transform) {
	MultiMesh *multimesh = multimesh_owner.get_or_null(p_multimesh);
	ERR_FAIL_NULL(multimesh);
	ERR_FAIL_INDEX(p_index, multimesh->instances);
	ERR_FAIL_COND(multimesh->xform_format != RSE::MULTIMESH_TRANSFORM_2D);

	ERR_FAIL_COND(!_multimesh_make_local(multimesh));
	multimesh->data_version++;
	_multimesh_update_motion_vectors_data_cache(multimesh);

	{
		float *w = multimesh->data_cache.ptrw();

		float *dataptr = w + (multimesh->motion_vectors_current_offset + p_index) * multimesh->stride_cache;

		dataptr[0] = p_transform.columns[0][0];
		dataptr[1] = p_transform.columns[1][0];
		dataptr[2] = 0;
		dataptr[3] = p_transform.columns[2][0];
		dataptr[4] = p_transform.columns[0][1];
		dataptr[5] = p_transform.columns[1][1];
		dataptr[6] = 0;
		dataptr[7] = p_transform.columns[2][1];
	}

	_multimesh_mark_dirty(multimesh, p_index, true);
}

void MeshStorage::_multimesh_instance_set_color(RID p_multimesh, int p_index, const Color &p_color) {
	MultiMesh *multimesh = multimesh_owner.get_or_null(p_multimesh);
	ERR_FAIL_NULL(multimesh);
	ERR_FAIL_INDEX(p_index, multimesh->instances);
	ERR_FAIL_COND(!multimesh->uses_colors);

	ERR_FAIL_COND(!_multimesh_make_local(multimesh));
	multimesh->data_version++;
	_multimesh_update_motion_vectors_data_cache(multimesh);

	{
		float *w = multimesh->data_cache.ptrw();

		float *dataptr = w + (multimesh->motion_vectors_current_offset + p_index) * multimesh->stride_cache + multimesh->color_offset_cache;

		dataptr[0] = p_color.r;
		dataptr[1] = p_color.g;
		dataptr[2] = p_color.b;
		dataptr[3] = p_color.a;
	}

	_multimesh_mark_dirty(multimesh, p_index, false);
	if (multimesh->xform_format == RSE::MULTIMESH_TRANSFORM_3D) {
		RendererUtilities::bump_gi_scene_mutation_epoch();
		if (multimesh->shadow_static_cached) {
			multimesh->shadow_static_cached = false;
			RendererUtilities::bump_static_shadow_mutation_epoch();
		} else {
			RendererUtilities::bump_shadow_mutation_epoch();
		}
	}
}

void MeshStorage::_multimesh_instance_set_custom_data(RID p_multimesh, int p_index, const Color &p_color) {
	MultiMesh *multimesh = multimesh_owner.get_or_null(p_multimesh);
	ERR_FAIL_NULL(multimesh);
	ERR_FAIL_INDEX(p_index, multimesh->instances);
	ERR_FAIL_COND(!multimesh->uses_custom_data);

	ERR_FAIL_COND(!_multimesh_make_local(multimesh));
	multimesh->data_version++;
	_multimesh_update_motion_vectors_data_cache(multimesh);

	{
		float *w = multimesh->data_cache.ptrw();

		float *dataptr = w + (multimesh->motion_vectors_current_offset + p_index) * multimesh->stride_cache + multimesh->custom_data_offset_cache;

		dataptr[0] = p_color.r;
		dataptr[1] = p_color.g;
		dataptr[2] = p_color.b;
		dataptr[3] = p_color.a;
	}

	_multimesh_mark_dirty(multimesh, p_index, false);
	if (multimesh->xform_format == RSE::MULTIMESH_TRANSFORM_3D) {
		if (multimesh->shadow_static_cached) {
			multimesh->shadow_static_cached = false;
			RendererUtilities::bump_static_shadow_mutation_epoch();
		} else {
			RendererUtilities::bump_shadow_mutation_epoch();
		}
	}
}

RID MeshStorage::_multimesh_get_mesh(RID p_multimesh) const {
	MultiMesh *multimesh = multimesh_owner.get_or_null(p_multimesh);
	ERR_FAIL_NULL_V(multimesh, RID());

	return multimesh->mesh;
}

Dependency *MeshStorage::multimesh_get_dependency(RID p_multimesh) const {
	MultiMesh *multimesh = multimesh_owner.get_or_null(p_multimesh);
	ERR_FAIL_NULL_V(multimesh, nullptr);

	return &multimesh->dependency;
}

Transform3D MeshStorage::_multimesh_instance_get_transform(RID p_multimesh, int p_index) const {
	MultiMesh *multimesh = multimesh_owner.get_or_null(p_multimesh);
	ERR_FAIL_NULL_V(multimesh, Transform3D());
	ERR_FAIL_INDEX_V(p_index, multimesh->instances, Transform3D());
	ERR_FAIL_COND_V(multimesh->xform_format != RSE::MULTIMESH_TRANSFORM_3D, Transform3D());

	ERR_FAIL_COND_V(!_multimesh_make_local(multimesh), Transform3D());

	Transform3D t;
	{
		const float *r = multimesh->data_cache.ptr();

		const float *dataptr = r + (multimesh->motion_vectors_current_offset + p_index) * multimesh->stride_cache;

		t.basis.rows[0][0] = dataptr[0];
		t.basis.rows[0][1] = dataptr[1];
		t.basis.rows[0][2] = dataptr[2];
		t.origin.x = dataptr[3];
		t.basis.rows[1][0] = dataptr[4];
		t.basis.rows[1][1] = dataptr[5];
		t.basis.rows[1][2] = dataptr[6];
		t.origin.y = dataptr[7];
		t.basis.rows[2][0] = dataptr[8];
		t.basis.rows[2][1] = dataptr[9];
		t.basis.rows[2][2] = dataptr[10];
		t.origin.z = dataptr[11];
	}

	return t;
}

Transform2D MeshStorage::_multimesh_instance_get_transform_2d(RID p_multimesh, int p_index) const {
	MultiMesh *multimesh = multimesh_owner.get_or_null(p_multimesh);
	ERR_FAIL_NULL_V(multimesh, Transform2D());
	ERR_FAIL_INDEX_V(p_index, multimesh->instances, Transform2D());
	ERR_FAIL_COND_V(multimesh->xform_format != RSE::MULTIMESH_TRANSFORM_2D, Transform2D());

	ERR_FAIL_COND_V(!_multimesh_make_local(multimesh), Transform2D());

	Transform2D t;
	{
		const float *r = multimesh->data_cache.ptr();

		const float *dataptr = r + (multimesh->motion_vectors_current_offset + p_index) * multimesh->stride_cache;

		t.columns[0][0] = dataptr[0];
		t.columns[1][0] = dataptr[1];
		t.columns[2][0] = dataptr[3];
		t.columns[0][1] = dataptr[4];
		t.columns[1][1] = dataptr[5];
		t.columns[2][1] = dataptr[7];
	}

	return t;
}

Color MeshStorage::_multimesh_instance_get_color(RID p_multimesh, int p_index) const {
	MultiMesh *multimesh = multimesh_owner.get_or_null(p_multimesh);
	ERR_FAIL_NULL_V(multimesh, Color());
	ERR_FAIL_INDEX_V(p_index, multimesh->instances, Color());
	ERR_FAIL_COND_V(!multimesh->uses_colors, Color());

	ERR_FAIL_COND_V(!_multimesh_make_local(multimesh), Color());

	Color c;
	{
		const float *r = multimesh->data_cache.ptr();

		const float *dataptr = r + (multimesh->motion_vectors_current_offset + p_index) * multimesh->stride_cache + multimesh->color_offset_cache;

		c.r = dataptr[0];
		c.g = dataptr[1];
		c.b = dataptr[2];
		c.a = dataptr[3];
	}

	return c;
}

Color MeshStorage::_multimesh_instance_get_custom_data(RID p_multimesh, int p_index) const {
	MultiMesh *multimesh = multimesh_owner.get_or_null(p_multimesh);
	ERR_FAIL_NULL_V(multimesh, Color());
	ERR_FAIL_INDEX_V(p_index, multimesh->instances, Color());
	ERR_FAIL_COND_V(!multimesh->uses_custom_data, Color());

	ERR_FAIL_COND_V(!_multimesh_make_local(multimesh), Color());

	Color c;
	{
		const float *r = multimesh->data_cache.ptr();

		const float *dataptr = r + (multimesh->motion_vectors_current_offset + p_index) * multimesh->stride_cache + multimesh->custom_data_offset_cache;

		c.r = dataptr[0];
		c.g = dataptr[1];
		c.b = dataptr[2];
		c.a = dataptr[3];
	}

	return c;
}

void MeshStorage::_multimesh_set_buffer(RID p_multimesh, const Vector<float> &p_buffer) {
	MultiMesh *multimesh = multimesh_owner.get_or_null(p_multimesh);
	ERR_FAIL_NULL(multimesh);
	ERR_FAIL_COND(p_buffer.size() != (multimesh->instances * (int)multimesh->stride_cache));
	if (multimesh->instances == 0) {
		return;
	}
	ERR_FAIL_COND(!multimesh->buffer.is_valid());
	multimesh->data_version++;
	if (multimesh->xform_format == RSE::MULTIMESH_TRANSFORM_3D) {
		RendererUtilities::bump_gi_scene_mutation_epoch();
		if (multimesh->shadow_static_cached) {
			multimesh->shadow_static_cached = false;
			RendererUtilities::bump_static_shadow_mutation_epoch();
		} else {
			RendererUtilities::bump_shadow_mutation_epoch();
		}
	}

	bool used_motion_vectors = multimesh->motion_vectors_enabled;
	bool uses_motion_vectors = _multimesh_scene_uses_motion_vectors();
	if (uses_motion_vectors) {
		ERR_FAIL_COND(!_multimesh_enable_motion_vectors(multimesh));
	}

	if (multimesh->motion_vectors_enabled) {
		uint32_t frame = _multimesh_current_frame_number();

		if (multimesh->motion_vectors_last_change != frame) {
			multimesh->motion_vectors_previous_offset = multimesh->motion_vectors_current_offset;
			multimesh->motion_vectors_current_offset = multimesh->instances - multimesh->motion_vectors_current_offset;
			multimesh->motion_vectors_last_change = frame;
		}
	}

	{
		const float *r = p_buffer.ptr();
		Error error = _multimesh_buffer_update(multimesh->buffer, multimesh->motion_vectors_current_offset * multimesh->stride_cache * sizeof(float), p_buffer.size() * sizeof(float), r);
		if (error == OK && multimesh->motion_vectors_enabled && !used_motion_vectors) {
			// Motion vectors were just enabled, and the other half of the buffer will be empty.
			// Need to ensure that both halves are filled for correct operation.
			error = _multimesh_buffer_update(multimesh->buffer, multimesh->motion_vectors_previous_offset * multimesh->stride_cache * sizeof(float), p_buffer.size() * sizeof(float), r);
		}
		if (error != OK) {
			_multimesh_invalidate_gpu_resources(multimesh);
			multimesh->dependency.changed_notify(Dependency::DEPENDENCY_CHANGED_MULTIMESH);
			ERR_FAIL_MSG("MultiMesh instance buffer update failed; drawing is disabled.");
		}
		multimesh->buffer_set = true;
	}

	if (multimesh->data_cache.size()) {
		float *cache_data = multimesh->data_cache.ptrw();
		memcpy(cache_data + (multimesh->motion_vectors_current_offset * multimesh->stride_cache), p_buffer.ptr(), p_buffer.size() * sizeof(float));
		_multimesh_mark_all_dirty(multimesh, true, true); //update AABB
	} else if (multimesh->mesh.is_valid()) {
		//if we have a mesh set, we need to re-generate the AABB from the new data
		const float *data = p_buffer.ptr();

		if (multimesh->custom_aabb == AABB()) {
			_multimesh_re_create_aabb(multimesh, data, multimesh->instances);
			multimesh->dependency.changed_notify(Dependency::DEPENDENCY_CHANGED_AABB);
		}
	}
}

uint64_t MeshStorage::multimesh_get_data_version(RID p_multimesh) const {
	const MultiMesh *multimesh = multimesh_owner.get_or_null(p_multimesh);
	ERR_FAIL_NULL_V(multimesh, 0);
	return multimesh->data_version;
}

bool MeshStorage::multimesh_is_shadow_cacheable(RID p_multimesh) const {
	const MultiMesh *multimesh = multimesh_owner.get_or_null(p_multimesh);
	ERR_FAIL_NULL_V(multimesh, false);
	return !multimesh->external_buffer_exposed && !multimesh->interpolator.interpolated &&
			multimesh->xform_format == RSE::MULTIMESH_TRANSFORM_3D && multimesh->instances > 0;
}

// Public access allows GPU writes to the instance count. Renderer draws use
// the internal _multimesh_get_command_buffer_rd_rid() read-only path below.
RID MeshStorage::multimesh_get_command_buffer_rd_rid(RID p_multimesh) const {
	MultiMesh *multimesh = multimesh_owner.get_or_null(p_multimesh);
	ERR_FAIL_NULL_V(multimesh, RID());
	multimesh->external_buffer_exposed = true;
	return multimesh->command_buffer;
}

RID MeshStorage::_multimesh_get_command_buffer_rd_rid(RID p_multimesh) const {
	MultiMesh *multimesh = multimesh_owner.get_or_null(p_multimesh);
	ERR_FAIL_NULL_V(multimesh, RID());
	return multimesh->command_buffer;
}

RID MeshStorage::_multimesh_get_buffer_rd_rid(RID p_multimesh) const {
	MultiMesh *multimesh = multimesh_owner.get_or_null(p_multimesh);
	ERR_FAIL_NULL_V(multimesh, RID());
	multimesh->buffer_exposed = true;
	multimesh->external_buffer_exposed = true;
	return multimesh->buffer;
}

Vector<float> MeshStorage::_multimesh_get_buffer(RID p_multimesh) const {
	MultiMesh *multimesh = multimesh_owner.get_or_null(p_multimesh);
	ERR_FAIL_NULL_V(multimesh, Vector<float>());
	if (multimesh->buffer.is_null()) {
		return Vector<float>();
	} else {
		Vector<float> ret;
		ret.resize(multimesh->instances * multimesh->stride_cache);
		float *w = ret.ptrw();
		const uint64_t offset_bytes = uint64_t(multimesh->motion_vectors_current_offset) * multimesh->stride_cache * sizeof(float);
		const uint64_t copy_bytes = uint64_t(ret.size()) * sizeof(float);

		if (multimesh->data_cache.size()) {
			const uint8_t *r = (uint8_t *)multimesh->data_cache.ptr() + offset_bytes;
			memcpy(w, r, copy_bytes);
		} else {
			Vector<uint8_t> buffer = _multimesh_buffer_get_data(multimesh->buffer);
			if (uint64_t(buffer.size()) < offset_bytes + copy_bytes) {
				const_cast<MeshStorage *>(this)->_multimesh_invalidate_gpu_resources(multimesh);
				multimesh->dependency.changed_notify(Dependency::DEPENDENCY_CHANGED_MULTIMESH);
				ERR_FAIL_V_MSG(Vector<float>(), "MultiMesh instance readback failed; drawing is disabled.");
			}
			const uint8_t *r = buffer.ptr() + offset_bytes;
			memcpy(w, r, copy_bytes);
		}
		return ret;
	}
}

void MeshStorage::_multimesh_set_visible_instances(RID p_multimesh, int p_visible) {
	MultiMesh *multimesh = multimesh_owner.get_or_null(p_multimesh);
	ERR_FAIL_NULL(multimesh);
	ERR_FAIL_COND(p_visible < -1 || p_visible > multimesh->instances);
	if (multimesh->visible_instances == p_visible) {
		_multimesh_restore_command_buffer(multimesh);
		return;
	}

	multimesh->data_version++;
	if (multimesh->data_cache.size()) {
		// There is a data cache, but we may need to update some sections.
		_multimesh_mark_all_dirty(multimesh, false, true);
		int start = multimesh->visible_instances >= 0 ? multimesh->visible_instances : multimesh->instances;
		int end = p_visible >= 0 ? p_visible : multimesh->instances;
		for (int i = start; i < end; i++) {
			_multimesh_mark_dirty(multimesh, i, true);
		}
	}

	if (multimesh->xform_format == RSE::MULTIMESH_TRANSFORM_3D) {
		if (multimesh->shadow_static_cached) {
			multimesh->shadow_static_cached = false;
			RendererUtilities::bump_static_shadow_mutation_epoch();
		} else {
			RendererUtilities::bump_shadow_mutation_epoch();
		}
	}
	multimesh->visible_instances = p_visible;

	if (multimesh->indirect) {
		Mesh *mesh = mesh_owner.get_or_null(multimesh->mesh);
		const uint64_t expected_bytes = mesh ? uint64_t(mesh->surface_count) * sizeof(uint32_t) * INDIRECT_MULTIMESH_COMMAND_STRIDE : 0;
		if (!multimesh->command_buffer.is_valid() || !expected_bytes || expected_bytes != multimesh->command_buffer_bytes) {
			_multimesh_rebuild_command_buffer(multimesh);
		} else {
			const uint32_t visible = p_visible < 0 ? uint32_t(multimesh->instances) : uint32_t(p_visible);
			for (uint32_t i = 0; i < mesh->surface_count; i++) {
				const uint32_t offset = i * sizeof(uint32_t) * INDIRECT_MULTIMESH_COMMAND_STRIDE + sizeof(uint32_t);
				if (_multimesh_buffer_update(multimesh->command_buffer, offset, sizeof(visible), &visible) != OK) {
					_multimesh_invalidate_command_buffer(multimesh);
					multimesh->dependency.changed_notify(Dependency::DEPENDENCY_CHANGED_MULTIMESH);
					ERR_PRINT("MultiMesh indirect command update failed; drawing is disabled.");
					break;
				}
			}
		}
	}

	multimesh->dependency.changed_notify(Dependency::DEPENDENCY_CHANGED_MULTIMESH_VISIBLE_INSTANCES);
}

int MeshStorage::_multimesh_get_visible_instances(RID p_multimesh) const {
	MultiMesh *multimesh = multimesh_owner.get_or_null(p_multimesh);
	ERR_FAIL_NULL_V(multimesh, 0);
	return multimesh->visible_instances;
}

void MeshStorage::_multimesh_set_custom_aabb(RID p_multimesh, const AABB &p_aabb) {
	MultiMesh *multimesh = multimesh_owner.get_or_null(p_multimesh);
	ERR_FAIL_NULL(multimesh);
	if (multimesh->custom_aabb != p_aabb) {
		if (multimesh->shadow_static_cached) {
			multimesh->shadow_static_cached = false;
			RendererUtilities::bump_static_shadow_mutation_epoch();
		} else {
			RendererUtilities::bump_shadow_mutation_epoch();
		}
	}
	multimesh->data_version++;
	multimesh->custom_aabb = p_aabb;
	multimesh->dependency.changed_notify(Dependency::DEPENDENCY_CHANGED_AABB);
}

AABB MeshStorage::_multimesh_get_custom_aabb(RID p_multimesh) const {
	MultiMesh *multimesh = multimesh_owner.get_or_null(p_multimesh);
	ERR_FAIL_NULL_V(multimesh, AABB());
	return multimesh->custom_aabb;
}

AABB MeshStorage::_multimesh_get_aabb(RID p_multimesh) {
	MultiMesh *multimesh = multimesh_owner.get_or_null(p_multimesh);
	ERR_FAIL_NULL_V(multimesh, AABB());
	if (multimesh->custom_aabb != AABB()) {
		return multimesh->custom_aabb;
	}

	if (multimesh->aabb_dirty) {
		_update_dirty_multimeshes();
	}
	return multimesh->aabb;
}

MeshStorage::MultiMeshInterpolator *MeshStorage::_multimesh_get_interpolator(RID p_multimesh) const {
	MultiMesh *multimesh = multimesh_owner.get_or_null(p_multimesh);
	ERR_FAIL_NULL_V_MSG(multimesh, nullptr, "Multimesh not found: " + itos(p_multimesh.get_id()));

	// RendererMeshStorage takes this mutable pointer for interpolation setters,
	// resets and ticks. Those can bypass the RD setters until the next upload.
	multimesh->data_version++;
	return &multimesh->interpolator;
}

uint32_t MeshStorage::_multimesh_dirty_upload_size(uint32_t p_regions, uint32_t p_region_bytes, uint32_t p_buffer_bytes) {
	return uint32_t(MIN(uint64_t(p_regions) * p_region_bytes, uint64_t(p_buffer_bytes)));
}

void MeshStorage::_update_dirty_multimeshes() {
	while (multimesh_dirty_list) {
		MultiMesh *multimesh = multimesh_dirty_list;
		multimesh_dirty_list = multimesh->dirty_list;
		multimesh->dirty_list = nullptr;
		multimesh->dirty = false;

		if (!multimesh->buffer.is_valid()) {
			multimesh->aabb_dirty = false;
			continue;
		}

		if (multimesh->data_cache.size()) { //may have been cleared, so only process if it exists

			uint32_t visible_instances = multimesh->visible_instances >= 0 ? multimesh->visible_instances : multimesh->instances;
			uint32_t buffer_offset = multimesh->motion_vectors_current_offset * multimesh->stride_cache;
			const float *data = multimesh->data_cache.ptr() + buffer_offset;

			uint32_t total_dirty_regions = multimesh->data_cache_dirty_region_count + multimesh->previous_data_cache_dirty_region_count;
			if (total_dirty_regions != 0) {
				multimesh->data_version++;
				Error upload_error = OK;
				uint32_t data_cache_dirty_region_count = Math::division_round_up(multimesh->instances, (int)MULTIMESH_DIRTY_REGION_SIZE);
				uint32_t visible_region_count = visible_instances == 0 ? 0 : Math::division_round_up(visible_instances, (uint32_t)MULTIMESH_DIRTY_REGION_SIZE);

				uint32_t region_size = multimesh->stride_cache * MULTIMESH_DIRTY_REGION_SIZE * sizeof(float);
				if (visible_region_count > 0) {
					if (total_dirty_regions > 32 || total_dirty_regions > visible_region_count / 2) {
						//if there too many dirty regions, or represent the majority of regions, just copy all, else transfer cost piles up too much
						upload_error = _multimesh_buffer_update(multimesh->buffer, buffer_offset * sizeof(float), _multimesh_dirty_upload_size(visible_region_count, region_size, multimesh->instances * (uint32_t)multimesh->stride_cache * (uint32_t)sizeof(float)), data);
					} else {
						//not that many regions? update them all
						for (uint32_t i = 0; i < visible_region_count; i++) {
							if (multimesh->data_cache_dirty_regions[i] || multimesh->previous_data_cache_dirty_regions[i]) {
								uint32_t offset = i * region_size;
								uint32_t size = multimesh->stride_cache * (uint32_t)multimesh->instances * (uint32_t)sizeof(float);
								uint32_t region_start_index = multimesh->stride_cache * MULTIMESH_DIRTY_REGION_SIZE * i;
								upload_error = _multimesh_buffer_update(multimesh->buffer, buffer_offset * sizeof(float) + offset, MIN(region_size, size - offset), &data[region_start_index]);
								if (upload_error != OK) {
									break;
								}
							}
						}
					}
				}

				if (upload_error != OK) {
					multimesh->aabb_dirty = false;
					_multimesh_invalidate_gpu_resources(multimesh);
					multimesh->dependency.changed_notify(Dependency::DEPENDENCY_CHANGED_MULTIMESH);
					ERR_PRINT("MultiMesh dirty-region upload failed; drawing is disabled.");
					continue;
				} else {
					memcpy(multimesh->previous_data_cache_dirty_regions, multimesh->data_cache_dirty_regions, data_cache_dirty_region_count * sizeof(bool));
					memset(multimesh->data_cache_dirty_regions, 0, data_cache_dirty_region_count * sizeof(bool));

					multimesh->previous_data_cache_dirty_region_count = multimesh->data_cache_dirty_region_count;
					multimesh->data_cache_dirty_region_count = 0;
				}
			}

			if (multimesh->aabb_dirty) {
				//aabb is dirty..
				multimesh->aabb_dirty = false;
				if (multimesh->custom_aabb == AABB()) {
					_multimesh_re_create_aabb(multimesh, data, visible_instances);
					multimesh->dependency.changed_notify(Dependency::DEPENDENCY_CHANGED_AABB);
				}
			}
		}
	}
}

/* SKELETON API */

RID MeshStorage::skeleton_allocate() {
	return skeleton_owner.allocate_rid();
}
void MeshStorage::skeleton_initialize(RID p_rid) {
#if defined(TESTS_ENABLED) && defined(MODULE_SKINNED_MESH_CAPTURE_TESTS_ENABLED)
	Skeleton skeleton;
	skeleton.capture_test_owner = p_rid;
	skeleton_owner.initialize_rid(p_rid, skeleton);
#else
	skeleton_owner.initialize_rid(p_rid, Skeleton());
#endif
}

void MeshStorage::skeleton_free(RID p_rid) {
	_update_dirty_skeletons();
	skeleton_allocate_data(p_rid, 0);
	Skeleton *skeleton = skeleton_owner.get_or_null(p_rid);
	skeleton->dependency.deleted_notify(p_rid);
	skeleton_owner.free(p_rid);
}

void MeshStorage::_skeleton_make_dirty(Skeleton *skeleton) {
	if (!skeleton->dirty) {
		if (!skeleton->use_2d) {
			RendererUtilities::bump_shadow_mutation_epoch();
		}
		skeleton->dirty = true;
		skeleton->dirty_list = skeleton_dirty_list;
		skeleton_dirty_list = skeleton;
	}
}

void MeshStorage::skeleton_allocate_data(RID p_skeleton, int p_bones, bool p_2d_skeleton) {
	Skeleton *skeleton = skeleton_owner.get_or_null(p_skeleton);
	ERR_FAIL_NULL(skeleton);
	ERR_FAIL_COND(p_bones < 0);

	if (skeleton->size == p_bones && skeleton->use_2d == p_2d_skeleton) {
		return;
	}

	if (!skeleton->use_2d || !p_2d_skeleton) {
		RendererUtilities::bump_shadow_mutation_epoch();
	}
	skeleton->size = p_bones;
	skeleton->use_2d = p_2d_skeleton;
	skeleton->uniform_set_3d = RID();

	if (skeleton->buffer.is_valid()) {
		RD::get_singleton()->free_rid(skeleton->buffer);
		skeleton->buffer = RID();
		skeleton->data.clear();
		skeleton->uniform_set_mi = RID();
	}

	if (skeleton->size) {
		skeleton->data.resize(skeleton->size * (skeleton->use_2d ? 8 : 12));
		skeleton->buffer = RD::get_singleton()->storage_buffer_create(skeleton->data.size() * sizeof(float));
		memset(skeleton->data.ptr(), 0, skeleton->data.size() * sizeof(float));

		_skeleton_make_dirty(skeleton);

		{
			Vector<RD::Uniform> uniforms;
			{
				RD::Uniform u;
				u.binding = 0;
				u.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
				u.append_id(skeleton->buffer);
				uniforms.push_back(u);
			}
			skeleton->uniform_set_mi = RD::get_singleton()->uniform_set_create(uniforms, skeleton_shader.version_shader[0], SkeletonShader::UNIFORM_SET_SKELETON);
		}
	}

	skeleton->dependency.changed_notify(Dependency::DEPENDENCY_CHANGED_SKELETON_DATA);
}

int MeshStorage::skeleton_get_bone_count(RID p_skeleton) const {
	Skeleton *skeleton = skeleton_owner.get_or_null(p_skeleton);
	ERR_FAIL_NULL_V(skeleton, 0);

	return skeleton->size;
}

void MeshStorage::skeleton_bone_set_transform(RID p_skeleton, int p_bone, const Transform3D &p_transform) {
	Skeleton *skeleton = skeleton_owner.get_or_null(p_skeleton);

	ERR_FAIL_NULL(skeleton);
	ERR_FAIL_INDEX(p_bone, skeleton->size);
	ERR_FAIL_COND(skeleton->use_2d);

	float *dataptr = skeleton->data.ptr() + p_bone * 12;

	dataptr[0] = p_transform.basis.rows[0][0];
	dataptr[1] = p_transform.basis.rows[0][1];
	dataptr[2] = p_transform.basis.rows[0][2];
	dataptr[3] = p_transform.origin.x;
	dataptr[4] = p_transform.basis.rows[1][0];
	dataptr[5] = p_transform.basis.rows[1][1];
	dataptr[6] = p_transform.basis.rows[1][2];
	dataptr[7] = p_transform.origin.y;
	dataptr[8] = p_transform.basis.rows[2][0];
	dataptr[9] = p_transform.basis.rows[2][1];
	dataptr[10] = p_transform.basis.rows[2][2];
	dataptr[11] = p_transform.origin.z;

	_skeleton_make_dirty(skeleton);
#if defined(TESTS_ENABLED) && defined(MODULE_SKINNED_MESH_CAPTURE_TESTS_ENABLED)
	RenderCaptureTestHooks::observe_skeleton_setter(p_skeleton.get_id(), skeleton->version);
#endif
}

Transform3D MeshStorage::skeleton_bone_get_transform(RID p_skeleton, int p_bone) const {
	Skeleton *skeleton = skeleton_owner.get_or_null(p_skeleton);

	ERR_FAIL_NULL_V(skeleton, Transform3D());
	ERR_FAIL_INDEX_V(p_bone, skeleton->size, Transform3D());
	ERR_FAIL_COND_V(skeleton->use_2d, Transform3D());

	const float *dataptr = skeleton->data.ptr() + p_bone * 12;

	Transform3D t;

	t.basis.rows[0][0] = dataptr[0];
	t.basis.rows[0][1] = dataptr[1];
	t.basis.rows[0][2] = dataptr[2];
	t.origin.x = dataptr[3];
	t.basis.rows[1][0] = dataptr[4];
	t.basis.rows[1][1] = dataptr[5];
	t.basis.rows[1][2] = dataptr[6];
	t.origin.y = dataptr[7];
	t.basis.rows[2][0] = dataptr[8];
	t.basis.rows[2][1] = dataptr[9];
	t.basis.rows[2][2] = dataptr[10];
	t.origin.z = dataptr[11];

	return t;
}

void MeshStorage::skeleton_bone_set_transform_2d(RID p_skeleton, int p_bone, const Transform2D &p_transform) {
	Skeleton *skeleton = skeleton_owner.get_or_null(p_skeleton);

	ERR_FAIL_NULL(skeleton);
	ERR_FAIL_INDEX(p_bone, skeleton->size);
	ERR_FAIL_COND(!skeleton->use_2d);
	float *dataptr = skeleton->data.ptr() + p_bone * 8;

	dataptr[0] = p_transform.columns[0][0];
	dataptr[1] = p_transform.columns[1][0];
	dataptr[2] = 0;
	dataptr[3] = p_transform.columns[2][0];
	dataptr[4] = p_transform.columns[0][1];
	dataptr[5] = p_transform.columns[1][1];
	dataptr[6] = 0;
	dataptr[7] = p_transform.columns[2][1];

	_skeleton_make_dirty(skeleton);
}

Transform2D MeshStorage::skeleton_bone_get_transform_2d(RID p_skeleton, int p_bone) const {
	Skeleton *skeleton = skeleton_owner.get_or_null(p_skeleton);

	ERR_FAIL_NULL_V(skeleton, Transform2D());
	ERR_FAIL_INDEX_V(p_bone, skeleton->size, Transform2D());
	ERR_FAIL_COND_V(!skeleton->use_2d, Transform2D());

	const float *dataptr = skeleton->data.ptr() + p_bone * 8;

	Transform2D t;
	t.columns[0][0] = dataptr[0];
	t.columns[1][0] = dataptr[1];
	t.columns[2][0] = dataptr[3];
	t.columns[0][1] = dataptr[4];
	t.columns[1][1] = dataptr[5];
	t.columns[2][1] = dataptr[7];

	return t;
}

void MeshStorage::skeleton_set_base_transform_2d(RID p_skeleton, const Transform2D &p_base_transform) {
	Skeleton *skeleton = skeleton_owner.get_or_null(p_skeleton);

	ERR_FAIL_NULL(skeleton);
	ERR_FAIL_COND(!skeleton->use_2d);

	skeleton->base_transform_2d = p_base_transform;
}

void MeshStorage::_update_dirty_skeletons() {
	while (skeleton_dirty_list) {
		Skeleton *skeleton = skeleton_dirty_list;

		if (skeleton->size) {
#if defined(TESTS_ENABLED) && defined(MODULE_SKINNED_MESH_CAPTURE_TESTS_ENABLED)
			const Error upload_error = RD::get_singleton()->buffer_update(skeleton->buffer, 0, skeleton->data.size() * sizeof(float), skeleton->data.ptr());
			RenderCaptureTestHooks::observe_skeleton_upload(skeleton->capture_test_owner.get_id(), skeleton->buffer.get_id(), skeleton->data.size() * sizeof(float), upload_error);
#else
			RD::get_singleton()->buffer_update(skeleton->buffer, 0, skeleton->data.size() * sizeof(float), skeleton->data.ptr());
#endif
		}

		skeleton_dirty_list = skeleton->dirty_list;

		skeleton->dependency.changed_notify(Dependency::DEPENDENCY_CHANGED_SKELETON_BONES);

		skeleton->version++;
#if defined(TESTS_ENABLED) && defined(MODULE_SKINNED_MESH_CAPTURE_TESTS_ENABLED)
		RenderCaptureTestHooks::observe_skeleton_version(skeleton->capture_test_owner.get_id(), skeleton->version);
#endif

		skeleton->dirty = false;
		skeleton->dirty_list = nullptr;
	}

	skeleton_dirty_list = nullptr;
}

void MeshStorage::skeleton_update_dependency(RID p_skeleton, DependencyTracker *p_instance) {
	Skeleton *skeleton = skeleton_owner.get_or_null(p_skeleton);
	ERR_FAIL_NULL(skeleton);

	p_instance->update_dependency(&skeleton->dependency);
}

Error MeshStorage::mesh_selection_source_hold_acquire(const NativeSelectionLease &selection, uint32_t surface, NativeSurfaceHold &out) {
	auto *rd = RD::get_singleton();
	if (!rd || !rd->native_immutable_is_render_thread() || selection.owner != this || selection.device != rd) {
		return ERR_UNAUTHORIZED;
	}
	const auto *mesh = mesh_owner.get_or_null(selection.rid);
	if (!mesh || !selection.generation || mesh->revision != selection.generation || !mesh->selection_holds) {
		return ERR_INVALID_DATA;
	}
	return mesh_surface_source_hold_acquire(selection.rid, surface, out);
}
