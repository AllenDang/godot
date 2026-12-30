/**************************************************************************/
/*  mesh_storage.h                                                        */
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

#include "core/templates/local_vector.h"
#include "core/templates/rid_owner.h"
#include "core/templates/self_list.h"
#include "servers/rendering/renderer_compositor.h"
#include "servers/rendering/renderer_rd/shaders/skeleton.glsl.gen.h"
#include "servers/rendering/rendering_server_globals.h"
#include "servers/rendering/storage/mesh_storage.h"
#include "servers/rendering/storage/utilities.h"

#include "modules/modules_enabled.gen.h" // IWYU pragma: keep

#if defined(TESTS_ENABLED) && defined(MODULE_SKINNED_MESH_CAPTURE_TESTS_ENABLED)
class RenderCaptureTestAccess;
#endif

namespace GDExtensionDeviceExit {
class Registry;
}

namespace RendererRD {
class NativeMaterialRecipeRoster;

class ParticlesStorage;
class ExternalPipelinePreparation;

class MeshStorage : public RendererMeshStorage {
	friend class ParticlesStorage;
	friend class ExternalOutputOwner;
	friend class NativeMaterialRecipeRoster;
	friend class ExternalPipelinePreparation;
	friend class ::GDExtensionDeviceExit::Registry;
#if defined(TESTS_ENABLED) && defined(MODULE_SKINNED_MESH_CAPTURE_TESTS_ENABLED)
	friend class ::RenderCaptureTestAccess;
#endif
public:
	enum DefaultRDBuffer {
		DEFAULT_RD_BUFFER_VERTEX,
		DEFAULT_RD_BUFFER_NORMAL,
		DEFAULT_RD_BUFFER_TANGENT,
		DEFAULT_RD_BUFFER_COLOR,
		DEFAULT_RD_BUFFER_TEX_UV,
		DEFAULT_RD_BUFFER_TEX_UV2,
		DEFAULT_RD_BUFFER_CUSTOM0,
		DEFAULT_RD_BUFFER_CUSTOM1,
		DEFAULT_RD_BUFFER_CUSTOM2,
		DEFAULT_RD_BUFFER_CUSTOM3,
		DEFAULT_RD_BUFFER_BONES,
		DEFAULT_RD_BUFFER_WEIGHTS,
		DEFAULT_RD_BUFFER_MAX,
	};

	enum IndirectMultiMesh : uint32_t {
		INDIRECT_MULTIMESH_COMMAND_STRIDE = 5
	};

private:
#ifdef TESTS_ENABLED
	friend class TestMultimeshRebuildAccess;
	friend class TestMeshStorageExternalAccess;
	friend struct ::TestProductionRequest::Access;
#endif
	static MeshStorage *singleton;
#ifdef TESTS_ENABLED
	bool native_hold_test_minimal = false;
#endif

	RID default_rd_storage_buffer;

	/* Mesh */

	RID mesh_default_rd_buffers[DEFAULT_RD_BUFFER_MAX];

	struct MeshInstance;
	struct MultiMesh;

	struct Mesh {
		// Original mesh owner state revision. Zero is permanently unselectable
		// after exhaustion; RID remains the allocation/lifetime identity.
		uint64_t revision = 1;
		uint32_t selection_holds = 0;
		struct Surface {
			// An exported buffer can be modified without a MeshStorage setter.
			bool buffer_exposed = false;
			RSE::PrimitiveType primitive = RSE::PRIMITIVE_POINTS;
			bool external = false;
			uint32_t immutable_holds = 0;
			uint32_t output_directory_holds = 0;
			bool immutable_retired = false;
			uint64_t external_generation = 0;
			uint64_t current_allocation_generation = 0;
			uint64_t previous_allocation_generation = 0;
			RID previous_vertex_buffer;
			uint64_t format = 0;

			uint32_t vertex_count = 0;
			RID vertex_buffer;
			uint64_t position_revision = 0;
			uint32_t vertex_buffer_size = 0;

			RID attribute_buffer;
			uint32_t attribute_buffer_size = 0;

			RID skin_buffer;
			uint32_t skin_buffer_size = 0;

			// A different pipeline needs to be allocated
			// depending on the inputs available in the
			// material.
			// There are never that many geometry/material
			// combinations, so a simple array is the most
			// cache-efficient structure.

			struct Version {
				uint64_t input_mask = 0;
				uint64_t current_allocation_generation = 0;
				uint64_t previous_allocation_generation = 0;
				uint32_t current_buffer = 0;
				uint32_t previous_buffer = 0;
				bool input_motion_vectors = false;
				bool point_size_emulated = false;
				RD::VertexFormatID vertex_format = 0;
				RID vertex_array;
			};

			SpinLock version_lock; //needed to access versions
			Version *versions = nullptr; //allocated on demand
			uint32_t version_count = 0;

			RID index_buffer;
			uint32_t index_buffer_size = 0;
			RID index_array;
			uint32_t index_count = 0;

			// E25 owner-local classification state. No source bytes or authority
			// token is created by this field.
			uint64_t source_generation = 0;
			uint64_t source_revision = 0;
			bool static_capture_supported = false;
			bool static_capture_invalidated = false;

			struct LOD {
				float edge_length = 0.0;
				uint32_t index_count = 0;
				RID index_buffer;
				uint32_t index_buffer_size = 0;
				RID index_array;
			};

			LOD *lods = nullptr;
			uint32_t lod_count = 0;

			AABB aabb;

			Vector<AABB> bone_aabbs;

			// Transform used in runtime bone AABBs compute.
			// As bone AABBs are saved in Mesh space, but bones animation is in Skeleton space.
			Transform3D mesh_to_skeleton_xform;

			Vector4 uv_scale;

			RID blend_shape_buffer;
			uint32_t blend_shape_buffer_size = 0;

			RID material;

			uint32_t render_index = 0;
			uint64_t render_pass = 0;

			uint32_t multimesh_render_index = 0;
			uint64_t multimesh_render_pass = 0;

			uint32_t particles_render_index = 0;
			uint64_t particles_render_pass = 0;

			RID uniform_set;
		};

		uint32_t blend_shape_count = 0;
		RSE::BlendShapeMode blend_shape_mode = RSE::BLEND_SHAPE_MODE_NORMALIZED;

		Surface **surfaces = nullptr;
		uint32_t surface_count = 0;

		bool has_bone_weights = false;

		AABB aabb;
		AABB custom_aabb;
		uint64_t skeleton_aabb_version = 0;
		RID skeleton_aabb_rid;

		Vector<RID> material_cache;

		List<MeshInstance *> instances;
		HashSet<MultiMesh *> multimeshes;

		RID shadow_mesh;
		HashSet<Mesh *> shadow_owners;

		String path;

		Dependency dependency;
	};

	mutable RID_Owner<Mesh, true> mesh_owner;

	/* Mesh Instance API */

	struct MeshInstance {
		Mesh *mesh = nullptr;
		RID skeleton;
		struct Surface {
			RID vertex_buffer[2];
			RID uniform_set[2];
			uint32_t current_buffer = 0;
			uint32_t previous_buffer = 0;
			uint64_t last_change = 0;
#if defined(TESTS_ENABLED) && defined(MODULE_SKINNED_MESH_CAPTURE_TESTS_ENABLED)
			uint64_t capture_test_dispatch_count[2] = {};
#endif

			Mesh::Surface::Version *versions = nullptr; //allocated on demand
			uint32_t version_count = 0;

			struct VertexArrayCache {
				uint64_t input_mask = 0;
				uint32_t current_buffer = 0;
				uint32_t previous_buffer = 0;
				uint8_t flags = 0; // bit 0 = valid, bit 1 = motion_vectors, bit 2 = emulate_point_size
				RID vertex_array;
				RD::VertexFormatID vertex_format = -1;
			};
			mutable VertexArrayCache va_cache[2];
		};
		LocalVector<Surface> surfaces;
		LocalVector<float> blend_weights;

		RID blend_weights_buffer;
		List<MeshInstance *>::Element *I = nullptr; //used to erase itself
		uint64_t skeleton_version = 0;
		bool dirty = false;
		bool weights_dirty = false;
		SelfList<MeshInstance> weight_update_list;
		SelfList<MeshInstance> array_update_list;
		Transform2D canvas_item_transform_2d;
		MeshInstance() :
				weight_update_list(this), array_update_list(this) {}
	};

	// Pure value construction shared by ordinary factories and native admission.
	static Vector<RD::VertexAttribute> _mesh_surface_vertex_attributes(uint64_t p_surface_format, uint64_t p_input_mask, bool p_instanced_surface, bool p_input_motion_vectors, bool p_point_size_emulated, uint32_t &r_position_stride);
	void _mesh_surface_vertex_bindings(Mesh::Surface *s, uint64_t p_input_mask, bool p_input_motion_vectors, uint32_t p_position_stride, Vector<RID> &r_buffers, Vector<uint64_t> &r_offsets, MeshInstance::Surface *mis = nullptr, uint32_t p_current_buffer = 0, uint32_t p_previous_buffer = 0);
	static Error _mesh_surface_external_vertex_attributes(uint64_t p_input_mask, bool p_input_motion_vectors, Vector<RD::VertexAttribute> &r_attributes);
	static void _mesh_surface_external_vertex_bindings(Mesh::Surface *s, bool p_input_motion_vectors, Vector<RID> &r_buffers);
	RD::VertexFormatID _mesh_surface_generate_vertex_format(uint64_t p_surface_format, uint64_t p_input_mask, bool p_instanced_surface, bool p_input_motion_vectors, bool p_point_size_emulated, uint32_t &r_position_stride);
	void _mesh_surface_generate_version_for_input_mask(Mesh::Surface::Version &v, Mesh::Surface *s, uint64_t p_input_mask, bool p_input_motion_vectors, bool p_point_size_emulated, MeshInstance::Surface *mis = nullptr, uint32_t p_current_buffer = 0, uint32_t p_previous_buffer = 0);
	static RD::VertexFormatID _mesh_surface_generate_external_vertex_format(uint64_t p_input_mask, bool p_input_motion_vectors);
	static void _mesh_surface_generate_external_version(Mesh::Surface::Version &v, Mesh::Surface *s, uint64_t p_input_mask, bool p_input_motion_vectors, bool p_point_size_emulated);
	static void _mesh_surface_get_external_arrays(Mesh::Surface *s, uint64_t p_input_mask, bool p_input_motion_vectors, bool p_point_size_emulated, RID &r_vertex_array_rd, RD::VertexFormatID &r_vertex_format);
	static void _mesh_revision_advance(Mesh *p_mesh);
	static void _mesh_invalidate_shadow_owners(Mesh *p_mesh);
	static void _mesh_surface_clear(Mesh *p_mesh, int p_surface);
	static void _mesh_surface_dispose(Mesh::Surface *p_surface);

	void _mesh_instance_clear(MeshInstance *mi);
	void _mesh_instance_add_surface(MeshInstance *mi, Mesh *mesh, uint32_t p_surface);
	void _mesh_instance_add_surface_buffer(MeshInstance *mi, Mesh *mesh, MeshInstance::Surface *s, uint32_t p_surface, uint32_t p_buffer_index);
	void _mesh_instance_remove_surface(MeshInstance *mi, int p_surface);

	mutable RID_Owner<MeshInstance> mesh_instance_owner;

	SelfList<MeshInstance>::List dirty_mesh_instance_weights;
	SelfList<MeshInstance>::List dirty_mesh_instance_arrays;

	/* MultiMesh */

	struct MultiMesh {
		RID self;
		RID mesh;
		uint64_t data_version = 1;
		bool external_buffer_exposed = false;
		int instances = 0;
		RSE::MultimeshTransformFormat xform_format = RSE::MULTIMESH_TRANSFORM_3D;
		bool uses_colors = false;
		bool uses_custom_data = false;
		int visible_instances = -1;
		AABB aabb;
		AABB custom_aabb;
		bool aabb_dirty = false;
		bool buffer_set = false;
		bool indirect = false;
		bool buffer_exposed = false;
		bool shadow_static_cached = false;
		bool motion_vectors_enabled = false;
		uint32_t motion_vectors_current_offset = 0;
		uint32_t motion_vectors_previous_offset = 0;
		uint64_t motion_vectors_last_change = -1;
		uint32_t stride_cache = 0;
		uint32_t color_offset_cache = 0;
		uint32_t custom_data_offset_cache = 0;

		Vector<float> data_cache; //used if individual setting is used
		bool *data_cache_dirty_regions = nullptr;
		uint32_t data_cache_dirty_region_count = 0;
		bool *previous_data_cache_dirty_regions = nullptr;
		uint32_t previous_data_cache_dirty_region_count = 0;

		RID buffer; //storage buffer
		RID uniform_set_3d;
		RID uniform_set_2d;
		RID command_buffer; //used if indirect setting is used
		uint32_t command_buffer_bytes = 0;

		bool dirty = false;
		MultiMesh *dirty_list = nullptr;

		RendererMeshStorage::MultiMeshInterpolator interpolator;

		Dependency dependency;
	};

	mutable RID_Owner<MultiMesh, true> multimesh_owner;

	MultiMesh *multimesh_dirty_list = nullptr;

	void _multimesh_rebuild_command_buffer(MultiMesh *p_multimesh);
	void _multimesh_refresh_mesh(MultiMesh *p_multimesh);
	void _multimesh_mesh_changed(Mesh *p_mesh);
	void _multimesh_invalidate_command_buffer(MultiMesh *p_multimesh);
	void _multimesh_invalidate_gpu_resources(MultiMesh *p_multimesh);
	void _multimesh_restore_command_buffer(MultiMesh *p_multimesh);
	static uint32_t _multimesh_dirty_upload_size(uint32_t p_regions, uint32_t p_region_bytes, uint32_t p_buffer_bytes);
	_FORCE_INLINE_ bool _multimesh_make_local(MultiMesh *multimesh) const;
	_FORCE_INLINE_ bool _multimesh_enable_motion_vectors(MultiMesh *multimesh);
	_FORCE_INLINE_ void _multimesh_update_motion_vectors_data_cache(MultiMesh *multimesh);
	_FORCE_INLINE_ bool _multimesh_uses_motion_vectors(MultiMesh *multimesh);
	_FORCE_INLINE_ void _multimesh_mark_dirty(MultiMesh *multimesh, int p_index, bool p_aabb);
	_FORCE_INLINE_ void _multimesh_mark_all_dirty(MultiMesh *multimesh, bool p_data, bool p_aabb);
	_FORCE_INLINE_ void _multimesh_re_create_aabb(MultiMesh *multimesh, const float *p_data, int p_instances);
	_FORCE_INLINE_ void _multimesh_create_indirect_command_buffer(MultiMesh *multimesh);
	_FORCE_INLINE_ bool _multimesh_scene_uses_motion_vectors() const;
	_FORCE_INLINE_ uint32_t _multimesh_current_frame_number() const;

#ifdef TESTS_ENABLED
	struct MultiMeshTestFaultState {
		uint32_t fail_instance_buffer_create_after = 0;
		uint32_t fail_command_buffer_create_after = 0;
		uint32_t fail_buffer_update_after = 0;
		uint32_t fail_buffer_copy_after = 0;
		uint32_t fail_buffer_readback_after = 0;
		int64_t readback_truncate_bytes = -1;
		uint32_t fail_uniform_set_create_after = 0;
		bool force_motion_vectors = false;
		bool override_frame_number = false;
		uint32_t frame_number = 0;
	};
	mutable MultiMeshTestFaultState multimesh_test_faults;
	static bool _consume_test_fault(uint32_t &r_counter) {
		if (r_counter == 0) {
			return false;
		}
		r_counter--;
		return r_counter == 0;
	}
#endif

	_FORCE_INLINE_ RID _multimesh_storage_buffer_create(uint32_t p_size, const Vector<uint8_t> &p_data = Vector<uint8_t>(), BitField<RD::StorageBufferUsage> p_usage = 0, bool p_is_command = false) const {
#ifdef TESTS_ENABLED
		if (_consume_test_fault(p_is_command ? multimesh_test_faults.fail_command_buffer_create_after : multimesh_test_faults.fail_instance_buffer_create_after)) {
			return RID();
		}
#endif
		return RD::get_singleton()->storage_buffer_create(p_size, p_data, p_usage);
	}

	_FORCE_INLINE_ Error _multimesh_buffer_update(RID p_buffer, uint32_t p_offset, uint32_t p_size, const void *p_data) const {
#ifdef TESTS_ENABLED
		if (_consume_test_fault(multimesh_test_faults.fail_buffer_update_after)) {
			return ERR_CANT_CREATE;
		}
#endif
		return RD::get_singleton()->buffer_update(p_buffer, p_offset, p_size, p_data);
	}

	_FORCE_INLINE_ Error _multimesh_buffer_copy(RID p_src_buffer, RID p_dst_buffer, uint32_t p_src_offset, uint32_t p_dst_offset, uint32_t p_size) const {
#ifdef TESTS_ENABLED
		if (_consume_test_fault(multimesh_test_faults.fail_buffer_copy_after)) {
			return ERR_CANT_CREATE;
		}
#endif
		return RD::get_singleton()->buffer_copy(p_src_buffer, p_dst_buffer, p_src_offset, p_dst_offset, p_size);
	}

	_FORCE_INLINE_ Vector<uint8_t> _multimesh_buffer_get_data(RID p_buffer) const {
#ifdef TESTS_ENABLED
		if (_consume_test_fault(multimesh_test_faults.fail_buffer_readback_after)) {
			if (multimesh_test_faults.readback_truncate_bytes >= 0) {
				Vector<uint8_t> data = RD::get_singleton()->buffer_get_data(p_buffer);
				if (multimesh_test_faults.readback_truncate_bytes < data.size()) {
					data.resize(multimesh_test_faults.readback_truncate_bytes);
				}
				return data;
			}
			return Vector<uint8_t>();
		}
#endif
		return RD::get_singleton()->buffer_get_data(p_buffer);
	}

	_FORCE_INLINE_ RID _multimesh_uniform_set_create(const Vector<RD::Uniform> &p_uniforms, RID p_shader, uint32_t p_set) const {
#ifdef TESTS_ENABLED
		if (_consume_test_fault(multimesh_test_faults.fail_uniform_set_create_after)) {
			return RID();
		}
#endif
		return RD::get_singleton()->uniform_set_create(p_uniforms, p_shader, p_set);
	}

	/* Skeleton */

	struct SkeletonShader {
		struct PushConstant {
			uint32_t has_normal;
			uint32_t has_tangent;
			uint32_t has_skeleton;
			uint32_t has_blend_shape;

			uint32_t vertex_count;
			uint32_t vertex_stride;
			uint32_t skin_stride;
			uint32_t skin_weight_offset;

			uint32_t blend_shape_count;
			uint32_t normalized_blend_shapes;
			uint32_t normal_tangent_stride;
			uint32_t pad1;
			float skeleton_transform_x[2];
			float skeleton_transform_y[2];

			float skeleton_transform_offset[2];
			float inverse_transform_x[2];

			float inverse_transform_y[2];
			float inverse_transform_offset[2];
		};

		enum {
			UNIFORM_SET_INSTANCE = 0,
			UNIFORM_SET_SURFACE = 1,
			UNIFORM_SET_SKELETON = 2,
		};
		enum {
			SHADER_MODE_2D,
			SHADER_MODE_3D,
			SHADER_MODE_MAX
		};

		SkeletonShaderRD shader;
		RID version;
		RID version_shader[SHADER_MODE_MAX];
		RID pipeline[SHADER_MODE_MAX];

		RID default_skeleton_uniform_set;
	} skeleton_shader;

	struct Skeleton {
#if defined(TESTS_ENABLED) && defined(MODULE_SKINNED_MESH_CAPTURE_TESTS_ENABLED)
		RID capture_test_owner;
#endif
		bool use_2d = false;
		int size = 0;
		LocalVector<float> data;
		RID buffer;

		bool dirty = false;
		Skeleton *dirty_list = nullptr;
		Transform2D base_transform_2d;

		RID uniform_set_3d;
		RID uniform_set_mi;

		uint64_t version = 1;

		Dependency dependency;
	};

	mutable RID_Owner<Skeleton, true> skeleton_owner;

	_FORCE_INLINE_ void _skeleton_make_dirty(Skeleton *skeleton);

	Skeleton *skeleton_dirty_list = nullptr;

	enum AttributeLocation {
		ATTRIBUTE_LOCATION_PREV_VERTEX = 12,
		ATTRIBUTE_LOCATION_PREV_NORMAL = 13,
		ATTRIBUTE_LOCATION_PREV_TANGENT = 14
	};

public:
	static MeshStorage *get_singleton();

	MeshStorage();
#ifdef TESTS_ENABLED
	struct NativeHoldTestTag {};
	explicit MeshStorage(NativeHoldTestTag);
#endif
	virtual ~MeshStorage();

	bool free(RID p_rid);

	RID get_default_rd_storage_buffer() const { return default_rd_storage_buffer; }

	/* MESH API */

	bool owns_mesh(RID p_rid) { return mesh_owner.owns(p_rid); }

	virtual RID mesh_allocate() override;
	virtual void mesh_initialize(RID p_mesh) override;
	virtual void mesh_free(RID p_rid) override;

	virtual void mesh_set_blend_shape_count(RID p_mesh, int p_blend_shape_count) override;

	/// Return stride
	virtual void mesh_add_surface(RID p_mesh, const RenderingServerTypes::SurfaceData &p_surface) override;

	// Private K05 admission seam. The caller retains all buffers; MeshStorage
	// stores only a borrowed surface and publishes it after every resource is valid.
	struct ExternalSurfaceDescriptor {
		RSE::PrimitiveType primitive = RSE::PRIMITIVE_TRIANGLES;
		uint32_t vertex_count = 0;
		uint32_t index_count = 0;
		RID current_vertex_buffer;
		RID previous_vertex_buffer;
		uint32_t vertex_buffer_size = 0;
		uint32_t previous_vertex_buffer_size = 0;
		RID index_buffer;
		RID index_array;
		uint32_t index_buffer_size = 0;
		RID material;
		AABB aabb;
		uint64_t generation = 0;
		uint64_t current_allocation_generation = 0;
		uint64_t previous_allocation_generation = 0;
	};

	// A strong original native geometry owner, not an output or material grant.
	// Return explicitly only after the packet's original accepted uses close.
	// CPU selection only: no VA, descriptor, shader version or pipeline custody.
	class NativeSelectionLease {
		friend class MeshStorage;
		friend class ::GDExtensionDeviceExit::Registry;
		MeshStorage *owner = nullptr;
		RenderingDevice *device = nullptr;
		RID rid;
		uint64_t generation = 0;

	public:
		NativeSelectionLease() = default;
		NativeSelectionLease(const NativeSelectionLease &) = delete;
		NativeSelectionLease &operator=(const NativeSelectionLease &) = delete;
		~NativeSelectionLease() { CRASH_COND(owner); }
		bool is_active() const { return owner != nullptr; }
		// A source revision only while this exact original mesh remains selected.
		uint64_t get_revision() const { return owner ? generation : 0; }
	};
	Error mesh_selection_acquire(RID p_rid, NativeSelectionLease &r_lease);
	Error mesh_selection_release(NativeSelectionLease &r_lease);
	struct NativeSelectionSurfaceObservation {
		RID mesh;
		uint64_t mesh_revision = 0;
		uint32_t native_surface = UINT32_MAX;
		AABB bounds;
		uint32_t vertex_count = 0, index_count = 0;
		uint64_t format = 0;
		RSE::PrimitiveType primitive = RSE::PRIMITIVE_MAX;
	};
	// CPU metadata only under the exact retained selection; no raster backing,
	// native immutable physical hold, version or GPU qualification is granted.
	Error mesh_selection_get_surface_observation(const NativeSelectionLease &, uint32_t, NativeSelectionSurfaceObservation &) const;

	class NativeSurfaceHold {
		bool physical_transferred = false, metadata_returned = false, metadata_return_active = false;
		bool directory_frozen = false;
		// Actual selected physical hold transferred to the original Core group
		// while MeshStorage still owned the live Surface. Its cached values no
		// longer reference Surface metadata; group retirement owns the use.
		bool live_snapshot_transferred = false, live_snapshot_external = false;
		RD::NativeOutputGroupBinding retirement_group;
		uint32_t retirement_root_count = 0, retirement_mark_cursor = 0;
		bool retirement_directory_returned = false;
		// Whole detached directory retained in the same prepaid tuple geometry G.
		bool tuple_directory_prepared = false, tuple_directory_return_ready = false;
		Vector<RID> tuple_directory_roots;
		friend class MeshStorage;
		friend class ::GDExtensionDeviceExit::Registry;
		Mesh::Surface *surface = nullptr;
		RenderingDevice *device = nullptr;
		RD::NativeImmutableHold physical;
		RID vertex_array, index_array;
		RD::VertexFormatID vertex_format = 0;
		RSE::PrimitiveType primitive = RSE::PRIMITIVE_TRIANGLES;
		uint32_t vertex_count = 0, index_count = 0;
		uint64_t surface_format = 0;
		AABB surface_aabb;
		Vector4 surface_uv_scale;
		RID material; // Selection only; requires the independent native material hold.
		uint64_t current_generation = 0, previous_generation = 0;

	public:
		NativeSurfaceHold() = default;
		NativeSurfaceHold(const NativeSurfaceHold &) = delete;
		NativeSurfaceHold &operator=(const NativeSurfaceHold &) = delete;
		NativeSurfaceHold(NativeSurfaceHold &&other) { *this = static_cast<NativeSurfaceHold &&>(other); }
		NativeSurfaceHold &operator=(NativeSurfaceHold &&other) {
			if (this == &other) {
				return *this;
			}
			CRASH_COND(device);
			surface = other.surface;
			device = other.device;
			physical = static_cast<RD::NativeImmutableHold &&>(other.physical);
			vertex_array = other.vertex_array;
			index_array = other.index_array;
			vertex_format = other.vertex_format;
			primitive = other.primitive;
			vertex_count = other.vertex_count;
			index_count = other.index_count;
			surface_format = other.surface_format;
			surface_aabb = other.surface_aabb;
			surface_uv_scale = other.surface_uv_scale;
			material = other.material;
			current_generation = other.current_generation;
			physical_transferred = other.physical_transferred;
			metadata_returned = other.metadata_returned;
			metadata_return_active = other.metadata_return_active;
			live_snapshot_transferred = other.live_snapshot_transferred;
			live_snapshot_external = other.live_snapshot_external;
			other.live_snapshot_transferred = other.live_snapshot_external = false;
			directory_frozen = other.directory_frozen;
			other.directory_frozen = false;
			retirement_group = static_cast<RD::NativeOutputGroupBinding &&>(other.retirement_group);
			retirement_root_count = other.retirement_root_count;
			retirement_mark_cursor = other.retirement_mark_cursor;
			other.retirement_root_count = other.retirement_mark_cursor = 0;
			tuple_directory_prepared = other.tuple_directory_prepared;
			tuple_directory_return_ready = other.tuple_directory_return_ready;
			tuple_directory_roots = std::move(other.tuple_directory_roots);
			other.tuple_directory_prepared = other.tuple_directory_return_ready = false;
			retirement_directory_returned = other.retirement_directory_returned;
			other.retirement_directory_returned = false;
			other.physical_transferred = other.metadata_returned = other.metadata_return_active = false;
			previous_generation = other.previous_generation;
			other.surface = nullptr;
			other.device = nullptr;
			return *this;
		}
		~NativeSurfaceHold() { CRASH_COND(device); }
		bool is_active() const { return device != nullptr; }
		bool has_retirement_directory() const { return !retirement_group.is_empty(); }
		bool is_valid() const { return (surface && physical.is_valid()) || (device && live_snapshot_transferred && physical_transferred && metadata_returned && !metadata_return_active); }
		bool is_external() const { return is_valid() && (surface ? surface->external : live_snapshot_external); }
		bool is_transferred_live_snapshot() const { return live_snapshot_transferred; }
		// After transfer the original output group owns the physical counters.
		// These frozen values are borrowed only under that group's original pin;
		// they cannot acquire another native surface version or physical hold.
		bool has_retained_snapshot() const { return device && physical_transferred && !metadata_return_active; }
		// Borrow only while the original source hold still owns this metadata.
		void *get_retained_surface() const { return surface && is_valid() && !metadata_return_active ? surface : nullptr; }
		RID get_retained_vertex_array() const { return has_retained_snapshot() ? vertex_array : RID(); }
		RID get_retained_index_array() const { return has_retained_snapshot() ? index_array : RID(); }
		RD::VertexFormatID get_retained_vertex_format() const { return has_retained_snapshot() ? vertex_format : 0; }
		RID get_vertex_array() const { return is_valid() ? vertex_array : RID(); }
		RID get_index_array() const { return is_valid() ? index_array : RID(); }
		RD::VertexFormatID get_vertex_format() const { return is_valid() ? vertex_format : 0; }
		RSE::PrimitiveType get_primitive() const { return primitive; }
		uint32_t get_vertex_count() const { return is_valid() ? vertex_count : 0; }
		uint32_t get_index_count() const { return is_valid() ? index_count : 0; }
		RID get_material_selection() const { return is_valid() ? material : RID(); }
		uint64_t get_format() const { return is_valid() ? surface_format : 0; }
		AABB get_aabb() const { return is_valid() ? surface_aabb : AABB(); }
		Vector4 get_uv_scale() const { return is_valid() ? surface_uv_scale : Vector4(); }
		bool metadata_matches(RSE::PrimitiveType p_primitive, uint64_t p_format, const AABB &p_aabb, const Vector4 &p_uv_scale) const {
			return is_valid() && primitive == p_primitive && surface_format == p_format && surface_aabb == p_aabb && surface_uv_scale == p_uv_scale;
		}
	};

private:
	// Only synchronous original Core group capture may borrow this address.
	// Core must move the actual hold, never save a wrapper pointer or clone RIDs.
	static RD::NativeImmutableHold *_native_hold_transfer_source(NativeSurfaceHold &);
	static RD::NativeImmutableHold *_native_hold_transfer_live_source(NativeSurfaceHold &);
	// Prepare outside Registry/RD locks; capture only after actual batch adoption.
	static Error _native_hold_prepare_tuple_directory(NativeSurfaceHold &, uint32_t);
	static RD::NativeImmutableHold *_native_hold_tuple_transfer_source(NativeSurfaceHold &);
	static Error _native_hold_capture_tuple_directory(GDExtensionDeviceExit::ProductionOutputPin &, uint64_t, NativeSurfaceHold &);
	static Error _native_hold_prepare_tuple_directory_return(GDExtensionDeviceExit::ProductionOutputPin &, NativeSurfaceHold &, const GDExtensionProductionServiceBudgetV1 &, GDExtensionDeviceExit::ProductionServiceUsage &);
	static Error _native_hold_mark_transferred(NativeSurfaceHold &);
	static Error _native_hold_begin_return(NativeSurfaceHold &);
	// Freeze only a detached old Surface, outside Registry/RD locks. Live
	// Native consumers must still prepare new input-mask Versions.
	static Error _native_hold_freeze_directory(NativeSurfaceHold &);
	static Error _native_hold_capture_directory(GDExtensionProductionPhysicalContextRefV1, GDExtensionDeviceExit::ProductionOutputPin &, NativeSurfaceHold &, uint32_t);
	static Error _native_hold_mark_next_retirement_root(GDExtensionDeviceExit::ProductionOutputPin &, NativeSurfaceHold &, const GDExtensionProductionServiceBudgetV1 &, GDExtensionDeviceExit::ProductionServiceUsage &, bool &);
	static Error _native_hold_return_directory(GDExtensionDeviceExit::ProductionOutputPin &, NativeSurfaceHold &, const GDExtensionProductionServiceBudgetV1 &, GDExtensionDeviceExit::ProductionServiceUsage &);
	static Error _native_hold_thaw_directory(NativeSurfaceHold &);
	static Error _native_hold_finish_return(NativeSurfaceHold &);
	// Finite original Surface directory, not a grant or a captured physical hold.
	// Caller must reserve and capture the complete set before metadata disposal.
	static Error _native_hold_retirement_root_count(const NativeSurfaceHold &, uint32_t &);
	static Error _native_hold_retirement_root_at(const NativeSurfaceHold &, uint32_t, RID &);

public:
	// Retain existing source backings only. No VA/version or pipeline factory runs.
	Error mesh_surface_source_hold_acquire(RID p_mesh, uint32_t p_surface, NativeSurfaceHold &r_hold);
	// Exact selected mesh source; no copied revision can select a replacement.
	Error mesh_selection_source_hold_acquire(const NativeSelectionLease &, uint32_t p_surface, NativeSurfaceHold &r_hold);
	Error mesh_surface_hold_acquire(RID p_mesh, uint32_t p_surface, uint64_t p_input_mask, bool p_motion, bool p_point_size_emulated, uint32_t p_lod, NativeSurfaceHold &r_hold);
	static Error mesh_surface_hold_release(NativeSurfaceHold &r_hold);
	// Before the pure plan, retire only completed associations on selected
	// ordinary defaults. The plan still decides whether every buffer is eligible.
	static void mesh_surface_settle_completed_fallback_uploads(const NativeSurfaceHold &p_source, uint64_t p_input_mask);
	// Prepare only before transfer/seal, from the exact retained Surface, including
	// one detached by COW. Never resolve the current mesh RID to replace it.
	// Scratch values only: neither a hold nor authority. Vectors may allocate.
	// Existing Versions return their exact VA/format; missing Versions leave both null.
	struct NativeVertexArrayPlan {
		Vector<RD::VertexAttribute> attributes;
		Vector<RID> buffers;
		Vector<uint64_t> offsets;
		uint32_t vertex_count = 0;
		RID existing_vertex_array;
		RD::VertexFormatID existing_vertex_format = 0;
	};
	// Call outside Registry/RD locks; includes direct-VB RD preflight, not
	// existing VA/IA or full closure validation. Retain p_source until execution
	// and recompute/revalidate immediately before factories.
	static Error mesh_surface_hold_plan_vertex_array(const NativeSurfaceHold &p_source, uint64_t p_input_mask, bool p_motion, bool p_point_size_emulated, uint32_t p_lod, NativeVertexArrayPlan &r_plan);
	static Error mesh_surface_hold_derive(const NativeSurfaceHold &p_source, uint64_t p_input_mask, bool p_motion, bool p_point_size_emulated, uint32_t p_lod, NativeSurfaceHold &r_hold);

private:
	// Observation only; the original retained Surface remains the authority.
	struct NativeProspectiveGeometryPlan {
		RD::NativeProspectiveHoldRoots initial;
		RD::NativeProspectiveHoldRoots directory;
		RD::NativeProspectiveSymbol vertex_array;
		Mesh::Surface *surface = nullptr;
		Mesh::Surface::Version version_key;
		Vector<RD::VertexAttribute> raw_vertex_description;
		bool detached = false;
		bool future_vertex_array = false;
	};
	static Error _native_hold_prospective_geometry(const NativeSurfaceHold &, uint64_t, const NativeVertexArrayPlan &, uint32_t, NativeProspectiveGeometryPlan &);

	static Error _mesh_surface_hold_acquire(Mesh::Surface *p_surface, uint64_t p_input_mask, bool p_motion, bool p_point_size_emulated, uint32_t p_lod, NativeSurfaceHold &r_hold, bool p_retained_surface = false);

	Error _mesh_add_external_surface(RID, const ExternalSurfaceDescriptor &, uint32_t &, uint64_t &, bool p_no_motion);
	Error _mesh_add_generated_indexed144_surface(RID, ExternalSurfaceDescriptor, const NativeDisposalWitness &, const NativeDisposalWitness &, uint32_t &);
	Error _mesh_surface_source_hold_acquire(RID, uint32_t, NativeSurfaceHold &, bool p_no_motion);
	bool _mesh_generated_source_matches(RID, uint32_t, const NativeSurfaceHold &) const;

public:
	Error mesh_add_external_surface(RID p_mesh, const ExternalSurfaceDescriptor &p_surface, uint32_t &r_surface_index, uint64_t &r_generation);

	virtual int mesh_get_blend_shape_count(RID p_mesh) const override;

	virtual void mesh_set_blend_shape_mode(RID p_mesh, RSE::BlendShapeMode p_mode) override;
	virtual RSE::BlendShapeMode mesh_get_blend_shape_mode(RID p_mesh) const override;

	virtual void mesh_surface_update_vertex_region(RID p_mesh, int p_surface, int p_offset, const Vector<uint8_t> &p_data) override;
	virtual void mesh_surface_update_attribute_region(RID p_mesh, int p_surface, int p_offset, const Vector<uint8_t> &p_data) override;
	virtual void mesh_surface_update_skin_region(RID p_mesh, int p_surface, int p_offset, const Vector<uint8_t> &p_data) override;
	virtual void mesh_surface_update_index_region(RID p_mesh, int p_surface, int p_offset, const Vector<uint8_t> &p_data) override;

	virtual void mesh_surface_set_material(RID p_mesh, int p_surface, RID p_material) override;
	virtual RID mesh_surface_get_material(RID p_mesh, int p_surface) const override;

	virtual RenderingServerTypes::SurfaceData mesh_get_surface(RID p_mesh, int p_surface) const override;

	virtual RID mesh_surface_get_vertex_buffer_rd_rid(RID p_mesh, int p_surface) const override;
	virtual RID mesh_surface_get_attribute_buffer_rd_rid(RID p_mesh, int p_surface) const override;
	virtual RID mesh_surface_get_skin_buffer_rd_rid(RID p_mesh, int p_surface) const override;
	virtual RID mesh_surface_get_index_buffer_rd_rid(RID p_mesh, int p_surface) const override;

	virtual int mesh_get_surface_count(RID p_mesh) const override;

	virtual void mesh_set_custom_aabb(RID p_mesh, const AABB &p_aabb) override;
	virtual AABB mesh_get_custom_aabb(RID p_mesh) const override;

	virtual AABB mesh_get_aabb(RID p_mesh, RID p_skeleton = RID()) override;
	virtual void mesh_set_shadow_mesh(RID p_mesh, RID p_shadow_mesh) override;

	virtual void mesh_set_path(RID p_mesh, const String &p_path) override;
	virtual String mesh_get_path(RID p_mesh) const override;

	virtual void mesh_clear(RID p_mesh) override;
	virtual void mesh_surface_remove(RID p_mesh, int p_surface) override;

	virtual void mesh_debug_usage(List<RenderingServerTypes::MeshInfo> *r_info) override;

	virtual bool mesh_needs_instance(RID p_mesh, bool p_has_skeleton) override;

	_FORCE_INLINE_ const RID *mesh_get_surface_count_and_materials(RID p_mesh, uint32_t &r_surface_count) {
		Mesh *mesh = mesh_owner.get_or_null(p_mesh);
		ERR_FAIL_NULL_V(mesh, nullptr);
		r_surface_count = mesh->surface_count;
		if (r_surface_count == 0) {
			return nullptr;
		}
		if (mesh->material_cache.is_empty()) {
			mesh->material_cache.resize(mesh->surface_count);
			for (uint32_t i = 0; i < r_surface_count; i++) {
				mesh->material_cache.write[i] = mesh->surfaces[i]->material;
			}
		}

		return mesh->material_cache.ptr();
	}

	_FORCE_INLINE_ void *mesh_get_surface(RID p_mesh, uint32_t p_surface_index) {
		Mesh *mesh = mesh_owner.get_or_null(p_mesh);
		ERR_FAIL_NULL_V(mesh, nullptr);
		ERR_FAIL_UNSIGNED_INDEX_V(p_surface_index, mesh->surface_count, nullptr);

		return mesh->surfaces[p_surface_index];
	}

	_FORCE_INLINE_ RID mesh_get_shadow_mesh(RID p_mesh) {
		Mesh *mesh = mesh_owner.get_or_null(p_mesh);
		ERR_FAIL_NULL_V(mesh, RID());

		return mesh->shadow_mesh;
	}

	// Positions precede a separate block of normals/tangents in the same buffer.
	// A surface replacement gets a fresh vertex RID. In-place writes advance its revision.
	bool mesh_surface_get_blas_input(void *p_surface, RD::AccelerationStructureGeometry &r_geometry, uint64_t &r_revision) const;

	_FORCE_INLINE_ RSE::PrimitiveType mesh_surface_get_primitive(void *p_surface) {
		Mesh::Surface *surface = reinterpret_cast<Mesh::Surface *>(p_surface);
		return surface->primitive;
	}

	_FORCE_INLINE_ RID mesh_surface_get_vertex_buffer(void *p_surface) const {
		return static_cast<Mesh::Surface *>(p_surface)->vertex_buffer;
	}

	_FORCE_INLINE_ uint32_t mesh_surface_get_vertex_count(void *p_surface) {
		Mesh::Surface *surface = reinterpret_cast<Mesh::Surface *>(p_surface);
		return surface->vertex_count;
	}

	_FORCE_INLINE_ bool mesh_surface_has_lod(void *p_surface) const {
		Mesh::Surface *s = reinterpret_cast<Mesh::Surface *>(p_surface);
		return s->lod_count > 0;
	}

	_FORCE_INLINE_ uint32_t mesh_surface_get_vertices_drawn_count(void *p_surface) const {
		Mesh::Surface *s = reinterpret_cast<Mesh::Surface *>(p_surface);
		return s->index_count ? s->index_count : s->vertex_count;
	}

	_FORCE_INLINE_ AABB mesh_surface_get_aabb(void *p_surface) {
		Mesh::Surface *s = reinterpret_cast<Mesh::Surface *>(p_surface);
		return s->aabb;
	}

	_FORCE_INLINE_ bool mesh_surface_is_dynamic(void *p_surface) const {
		const Mesh::Surface *surface = static_cast<const Mesh::Surface *>(p_surface);
		return surface->buffer_exposed || (surface->format & RSE::ARRAY_FLAG_USE_DYNAMIC_UPDATE);
	}

	_FORCE_INLINE_ uint64_t mesh_surface_get_format(void *p_surface) {
		Mesh::Surface *s = reinterpret_cast<Mesh::Surface *>(p_surface);
		return s->format;
	}

	_FORCE_INLINE_ Vector4 mesh_surface_get_uv_scale(void *p_surface) {
		Mesh::Surface *s = reinterpret_cast<Mesh::Surface *>(p_surface);
		return s->uv_scale;
	}

	_FORCE_INLINE_ uint32_t mesh_surface_get_lod(void *p_surface, float p_model_scale, float p_distance_threshold, float p_mesh_lod_threshold, uint32_t &r_index_count) const {
		Mesh::Surface *s = reinterpret_cast<Mesh::Surface *>(p_surface);

		int32_t current_lod = -1;
		r_index_count = s->index_count;
		for (uint32_t i = 0; i < s->lod_count; i++) {
			float screen_size = s->lods[i].edge_length * p_model_scale / p_distance_threshold;
			if (screen_size > p_mesh_lod_threshold) {
				break;
			}
			current_lod = i;
		}
		if (current_lod == -1) {
			return 0;
		} else {
			r_index_count = s->lods[current_lod].index_count;
			return current_lod + 1;
		}
	}

	_FORCE_INLINE_ bool mesh_surface_is_external(void *p_surface) const {
		return static_cast<Mesh::Surface *>(p_surface)->external;
	}

	_FORCE_INLINE_ RID mesh_surface_get_index_array(void *p_surface, uint32_t p_lod) const {
		Mesh::Surface *s = reinterpret_cast<Mesh::Surface *>(p_surface);

		if (p_lod == 0) {
			return s->index_array;
		} else {
			return s->lods[p_lod - 1].index_array;
		}
	}

	_FORCE_INLINE_ void mesh_surface_get_vertex_arrays_and_format(void *p_surface, uint64_t p_input_mask, bool p_input_motion_vectors, bool p_point_size_emulated, RID &r_vertex_array_rd, RD::VertexFormatID &r_vertex_format) {
		Mesh::Surface *s = reinterpret_cast<Mesh::Surface *>(p_surface);

		if (s->external) {
			_mesh_surface_get_external_arrays(s, p_input_mask, p_input_motion_vectors, p_point_size_emulated, r_vertex_array_rd, r_vertex_format);
			return;
		}

		s->version_lock.lock();

		//there will never be more than, at much, 3 or 4 versions, so iterating is the fastest way

		for (uint32_t i = 0; i < s->version_count; i++) {
			if (s->versions[i].input_mask != p_input_mask || s->versions[i].input_motion_vectors != p_input_motion_vectors || s->versions[i].point_size_emulated != p_point_size_emulated) {
				// Find the version that matches the inputs required.
				continue;
			}

			//we have this version, hooray
			r_vertex_format = s->versions[i].vertex_format;
			r_vertex_array_rd = s->versions[i].vertex_array;
			s->version_lock.unlock();
			return;
		}

		if (s->output_directory_holds) {
			r_vertex_array_rd = RID();
			r_vertex_format = 0;
			s->version_lock.unlock();
			return;
		}

		uint32_t version = s->version_count;
		s->version_count++;
		s->versions = (Mesh::Surface::Version *)memrealloc(s->versions, sizeof(Mesh::Surface::Version) * s->version_count);

		_mesh_surface_generate_version_for_input_mask(s->versions[version], s, p_input_mask, p_input_motion_vectors, p_point_size_emulated);

		r_vertex_format = s->versions[version].vertex_format;
		r_vertex_array_rd = s->versions[version].vertex_array;

		s->version_lock.unlock();
	}

	_FORCE_INLINE_ void mesh_instance_surface_get_vertex_arrays_and_format(RID p_mesh_instance, uint64_t p_surface_index, uint64_t p_input_mask, bool p_input_motion_vectors, bool p_point_size_emulated, RID &r_vertex_array_rd, RD::VertexFormatID &r_vertex_format) {
		MeshInstance *mi = mesh_instance_owner.get_or_null(p_mesh_instance);
		ERR_FAIL_NULL(mi);
		Mesh *mesh = mi->mesh;
		ERR_FAIL_UNSIGNED_INDEX(p_surface_index, mesh->surface_count);

		MeshInstance::Surface *mis = &mi->surfaces[p_surface_index];
		Mesh::Surface *s = mesh->surfaces[p_surface_index];
		uint32_t current_buffer = mis->current_buffer;

		// Using the previous buffer is only allowed if the surface was updated this frame and motion vectors are required.
		uint32_t previous_buffer = p_input_motion_vectors && (RSG::rasterizer->get_frame_number() == mis->last_change) ? mis->previous_buffer : current_buffer;

		const uint8_t va_flags = 1u | (p_input_motion_vectors ? 2u : 0u) | (p_point_size_emulated ? 4u : 0u);
		for (uint32_t c = 0; c < 2; c++) {
			const MeshInstance::Surface::VertexArrayCache &vac = mis->va_cache[c];
			if (likely(vac.flags == va_flags && vac.input_mask == p_input_mask && vac.current_buffer == current_buffer && vac.previous_buffer == previous_buffer)) {
				r_vertex_format = vac.vertex_format;
				r_vertex_array_rd = vac.vertex_array;
				return;
			}
		}

		s->version_lock.lock();

		//there will never be more than, at much, 3 or 4 versions, so iterating is the fastest way

		for (uint32_t i = 0; i < mis->version_count; i++) {
			if (mis->versions[i].input_mask != p_input_mask || mis->versions[i].input_motion_vectors != p_input_motion_vectors) {
				// Find the version that matches the inputs required.
				continue;
			}

			if (mis->versions[i].current_buffer != current_buffer || mis->versions[i].previous_buffer != previous_buffer) {
				// Find the version that corresponds to the correct buffers that should be used.
				continue;
			}

			//we have this version, hooray
			r_vertex_format = mis->versions[i].vertex_format;
			r_vertex_array_rd = mis->versions[i].vertex_array;
			mis->va_cache[1] = mis->va_cache[0];
			mis->va_cache[0] = { p_input_mask, current_buffer, previous_buffer, va_flags, r_vertex_array_rd, r_vertex_format };
			s->version_lock.unlock();
			return;
		}

		uint32_t version = mis->version_count;
		mis->version_count++;
		mis->versions = (Mesh::Surface::Version *)memrealloc(mis->versions, sizeof(Mesh::Surface::Version) * mis->version_count);

		_mesh_surface_generate_version_for_input_mask(mis->versions[version], s, p_input_mask, p_input_motion_vectors, p_point_size_emulated, mis, current_buffer, previous_buffer);

		r_vertex_format = mis->versions[version].vertex_format;
		r_vertex_array_rd = mis->versions[version].vertex_array;
		mis->va_cache[1] = mis->va_cache[0];
		mis->va_cache[0] = { p_input_mask, current_buffer, previous_buffer, va_flags, r_vertex_array_rd, r_vertex_format };

		s->version_lock.unlock();
	}

	_FORCE_INLINE_ RID mesh_get_default_rd_buffer(DefaultRDBuffer p_buffer) {
		ERR_FAIL_INDEX_V(p_buffer, DEFAULT_RD_BUFFER_MAX, RID());
		return mesh_default_rd_buffers[p_buffer];
	}

	_FORCE_INLINE_ uint32_t mesh_surface_get_render_pass_index(RID p_mesh, uint32_t p_surface_index, uint64_t p_render_pass, uint32_t *r_index) {
		Mesh *mesh = mesh_owner.get_or_null(p_mesh);
		Mesh::Surface *s = mesh->surfaces[p_surface_index];

		if (s->render_pass != p_render_pass) {
			(*r_index)++;
			s->render_pass = p_render_pass;
			s->render_index = *r_index;
		}

		return s->render_index;
	}

	_FORCE_INLINE_ uint32_t mesh_surface_get_multimesh_render_pass_index(RID p_mesh, uint32_t p_surface_index, uint64_t p_render_pass, uint32_t *r_index) {
		Mesh *mesh = mesh_owner.get_or_null(p_mesh);
		Mesh::Surface *s = mesh->surfaces[p_surface_index];

		if (s->multimesh_render_pass != p_render_pass) {
			(*r_index)++;
			s->multimesh_render_pass = p_render_pass;
			s->multimesh_render_index = *r_index;
		}

		return s->multimesh_render_index;
	}

	_FORCE_INLINE_ uint32_t mesh_surface_get_particles_render_pass_index(RID p_mesh, uint32_t p_surface_index, uint64_t p_render_pass, uint32_t *r_index) {
		Mesh *mesh = mesh_owner.get_or_null(p_mesh);
		Mesh::Surface *s = mesh->surfaces[p_surface_index];

		if (s->particles_render_pass != p_render_pass) {
			(*r_index)++;
			s->particles_render_pass = p_render_pass;
			s->particles_render_index = *r_index;
		}

		return s->particles_render_index;
	}

	_FORCE_INLINE_ RD::VertexFormatID mesh_surface_get_vertex_format(void *p_surface, uint64_t p_input_mask, bool p_instanced_surface, bool p_input_motion_vectors, bool p_point_size_emulated) {
		Mesh::Surface *s = reinterpret_cast<Mesh::Surface *>(p_surface);
		if (s->external) {
			ERR_FAIL_COND_V(p_instanced_surface, 0);
			return _mesh_surface_generate_external_vertex_format(p_input_mask, p_input_motion_vectors);
		}
		uint32_t position_stride = 0;
		return _mesh_surface_generate_vertex_format(s->format, p_input_mask, p_instanced_surface, p_input_motion_vectors, p_point_size_emulated, position_stride);
	}

	_FORCE_INLINE_ static RD::VertexFormatID mesh_surface_get_external_vertex_format(uint64_t p_input_mask, bool p_input_motion_vectors = false) {
		return _mesh_surface_generate_external_vertex_format(p_input_mask, p_input_motion_vectors);
	}

	Dependency *mesh_get_dependency(RID p_mesh) const;

	/* MESH INSTANCE API */

	bool owns_mesh_instance(RID p_rid) const { return mesh_instance_owner.owns(p_rid); }

	virtual RID mesh_instance_create(RID p_base) override;
	virtual void mesh_instance_free(RID p_rid) override;
	virtual void mesh_instance_set_skeleton(RID p_mesh_instance, RID p_skeleton) override;
	virtual void mesh_instance_set_blend_shape_weight(RID p_mesh_instance, int p_shape, float p_weight) override;
	virtual void mesh_instance_check_for_update(RID p_mesh_instance) override;
	virtual void mesh_instance_set_canvas_item_transform(RID p_mesh_instance, const Transform2D &p_transform) override;
	virtual void update_mesh_instances() override;

	/* MULTIMESH API */

	bool owns_multimesh(RID p_rid) { return multimesh_owner.owns(p_rid); }

	virtual RID _multimesh_allocate() override;
	virtual void _multimesh_initialize(RID p_multimesh) override;
	virtual void _multimesh_free(RID p_rid) override;

	virtual void _multimesh_allocate_data(RID p_multimesh, int p_instances, RSE::MultimeshTransformFormat p_transform_format, bool p_use_colors = false, bool p_use_custom_data = false, bool p_use_indirect = false) override;
	virtual int _multimesh_get_instance_count(RID p_multimesh) const override;

	virtual void _multimesh_set_mesh(RID p_multimesh, RID p_mesh) override;
	virtual void _multimesh_instance_set_transform(RID p_multimesh, int p_index, const Transform3D &p_transform) override;
	virtual void _multimesh_instance_set_transform_2d(RID p_multimesh, int p_index, const Transform2D &p_transform) override;
	virtual void _multimesh_instance_set_color(RID p_multimesh, int p_index, const Color &p_color) override;
	virtual void _multimesh_instance_set_custom_data(RID p_multimesh, int p_index, const Color &p_color) override;

	virtual RID _multimesh_get_mesh(RID p_multimesh) const override;

	virtual Transform3D _multimesh_instance_get_transform(RID p_multimesh, int p_index) const override;
	virtual Transform2D _multimesh_instance_get_transform_2d(RID p_multimesh, int p_index) const override;
	virtual Color _multimesh_instance_get_color(RID p_multimesh, int p_index) const override;
	virtual Color _multimesh_instance_get_custom_data(RID p_multimesh, int p_index) const override;

	virtual void _multimesh_set_buffer(RID p_multimesh, const Vector<float> &p_buffer) override;
	virtual RID multimesh_get_command_buffer_rd_rid(RID p_multimesh) const override;
	virtual RID _multimesh_get_command_buffer_rd_rid(RID p_multimesh) const override;
	virtual RID _multimesh_get_buffer_rd_rid(RID p_multimesh) const override;
	virtual Vector<float> _multimesh_get_buffer(RID p_multimesh) const override;

	virtual void _multimesh_set_visible_instances(RID p_multimesh, int p_visible) override;
	virtual int _multimesh_get_visible_instances(RID p_multimesh) const override;

	virtual void _multimesh_set_custom_aabb(RID p_multimesh, const AABB &p_aabb) override;
	virtual AABB _multimesh_get_custom_aabb(RID p_multimesh) const override;

	virtual AABB _multimesh_get_aabb(RID p_multimesh) override;

	virtual MultiMeshInterpolator *_multimesh_get_interpolator(RID p_multimesh) const override;

	void _update_dirty_multimeshes();
	void _multimesh_get_motion_vectors_offsets(RID p_multimesh, uint32_t &r_current_offset, uint32_t &r_prev_offset);
	bool _multimesh_uses_motion_vectors_offsets(RID p_multimesh);
	bool multimesh_has_dynamic_shadow_data(RID p_multimesh) const {
		const MultiMesh *mm = multimesh_owner.get_or_null(p_multimesh);
		return !mm || mm->indirect || mm->buffer_exposed || mm->motion_vectors_enabled || mm->xform_format != RSE::MULTIMESH_TRANSFORM_3D;
	}
	bool _multimesh_uses_motion_vectors(RID p_multimesh);

	uint64_t multimesh_get_data_version(RID p_multimesh) const;
	bool multimesh_is_shadow_cacheable(RID p_multimesh) const;

	_FORCE_INLINE_ void multimesh_mark_shadow_static_cached(RID p_multimesh) {
		if (MultiMesh *multimesh = multimesh_owner.get_or_null(p_multimesh)) {
			multimesh->shadow_static_cached = true;
		}
	}

	_FORCE_INLINE_ bool multimesh_uses_indirect(RID p_multimesh) const {
		MultiMesh *multimesh = multimesh_owner.get_or_null(p_multimesh);
		ERR_FAIL_NULL_V(multimesh, false);
		return multimesh->indirect;
	}

	_FORCE_INLINE_ RSE::MultimeshTransformFormat multimesh_get_transform_format(RID p_multimesh) const {
		MultiMesh *multimesh = multimesh_owner.get_or_null(p_multimesh);
		ERR_FAIL_NULL_V(multimesh, RSE::MULTIMESH_TRANSFORM_3D);
		return multimesh->xform_format;
	}

	_FORCE_INLINE_ bool multimesh_uses_colors(RID p_multimesh) const {
		MultiMesh *multimesh = multimesh_owner.get_or_null(p_multimesh);
		ERR_FAIL_NULL_V(multimesh, false);
		return multimesh->uses_colors;
	}

	_FORCE_INLINE_ bool multimesh_uses_custom_data(RID p_multimesh) const {
		MultiMesh *multimesh = multimesh_owner.get_or_null(p_multimesh);
		ERR_FAIL_NULL_V(multimesh, false);
		return multimesh->uses_custom_data;
	}

	_FORCE_INLINE_ uint32_t multimesh_get_instances_to_draw(RID p_multimesh) const {
		MultiMesh *multimesh = multimesh_owner.get_or_null(p_multimesh);
		ERR_FAIL_NULL_V(multimesh, 0);
		if (multimesh->visible_instances >= 0) {
			return multimesh->visible_instances;
		}
		return multimesh->instances;
	}

	_FORCE_INLINE_ RID multimesh_get_3d_uniform_set(RID p_multimesh, RID p_shader, uint32_t p_set) const {
		MultiMesh *multimesh = multimesh_owner.get_or_null(p_multimesh);
		if (multimesh == nullptr) {
			return RID();
		}
		if (!multimesh->uniform_set_3d.is_valid() || !RD::get_singleton()->uniform_set_is_valid(multimesh->uniform_set_3d)) {
			if (!multimesh->buffer.is_valid()) {
				multimesh->uniform_set_3d = RID();
				return RID();
			}
			Vector<RD::Uniform> uniforms;
			RD::Uniform u;
			u.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
			u.binding = 0;
			u.append_id(multimesh->buffer);
			uniforms.push_back(u);
			multimesh->uniform_set_3d = _multimesh_uniform_set_create(uniforms, p_shader, p_set);
		}

		return multimesh->uniform_set_3d;
	}

	_FORCE_INLINE_ RID multimesh_get_2d_uniform_set(RID p_multimesh, RID p_shader, uint32_t p_set) const {
		MultiMesh *multimesh = multimesh_owner.get_or_null(p_multimesh);
		if (multimesh == nullptr) {
			return RID();
		}
		if (!multimesh->uniform_set_2d.is_valid() || !RD::get_singleton()->uniform_set_is_valid(multimesh->uniform_set_2d)) {
			if (!multimesh->buffer.is_valid()) {
				multimesh->uniform_set_2d = RID();
				return RID();
			}
			Vector<RD::Uniform> uniforms;
			RD::Uniform u;
			u.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
			u.binding = 0;
			u.append_id(multimesh->buffer);
			uniforms.push_back(u);
			multimesh->uniform_set_2d = _multimesh_uniform_set_create(uniforms, p_shader, p_set);
		}

		return multimesh->uniform_set_2d;
	}

	Dependency *multimesh_get_dependency(RID p_multimesh) const;

	/* SKELETON API */

	bool owns_skeleton(RID p_rid) const { return skeleton_owner.owns(p_rid); }

	virtual RID skeleton_allocate() override;
	virtual void skeleton_initialize(RID p_skeleton) override;
	virtual void skeleton_free(RID p_rid) override;

	virtual void skeleton_allocate_data(RID p_skeleton, int p_bones, bool p_2d_skeleton = false) override;
	virtual void skeleton_set_base_transform_2d(RID p_skeleton, const Transform2D &p_base_transform) override;
	virtual int skeleton_get_bone_count(RID p_skeleton) const override;
	virtual void skeleton_bone_set_transform(RID p_skeleton, int p_bone, const Transform3D &p_transform) override;
	virtual Transform3D skeleton_bone_get_transform(RID p_skeleton, int p_bone) const override;
	virtual void skeleton_bone_set_transform_2d(RID p_skeleton, int p_bone, const Transform2D &p_transform) override;
	virtual Transform2D skeleton_bone_get_transform_2d(RID p_skeleton, int p_bone) const override;

	virtual void skeleton_update_dependency(RID p_skeleton, DependencyTracker *p_instance) override;

	void _update_dirty_skeletons();

	_FORCE_INLINE_ bool skeleton_is_valid(RID p_skeleton) {
		return skeleton_owner.get_or_null(p_skeleton) != nullptr;
	}

	_FORCE_INLINE_ RID skeleton_get_3d_uniform_set(RID p_skeleton, RID p_shader, uint32_t p_set) const {
		Skeleton *skeleton = skeleton_owner.get_or_null(p_skeleton);
		ERR_FAIL_NULL_V(skeleton, RID());
		if (skeleton->size == 0) {
			return RID();
		}
		if (skeleton->use_2d) {
			return RID();
		}
		if (!skeleton->uniform_set_3d.is_valid()) {
			Vector<RD::Uniform> uniforms;
			RD::Uniform u;
			u.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
			u.binding = 0;
			u.append_id(skeleton->buffer);
			uniforms.push_back(u);
			skeleton->uniform_set_3d = RD::get_singleton()->uniform_set_create(uniforms, p_shader, p_set);
		}

		return skeleton->uniform_set_3d;
	}
};

} // namespace RendererRD
