/**************************************************************************/
/*  renderer_scene_cull.cpp                                               */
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

#include "renderer_scene_cull.h"

#include "core/config/engine.h"
#include "core/config/project_settings.h"
#include "core/io/native_drain_diagnostic.h"
#include "core/math/geometry_3d.h"
#include "core/object/callable_mp.h"
#include "core/object/worker_thread_pool.h"
#include "core/os/os.h"
#include "servers/rendering/renderer_rd/storage_rd/particles_storage.h"
#include "servers/rendering/renderer_viewport.h"
#include "servers/rendering/rendering_device.h"
#include "servers/rendering/rendering_light_culler.h"
#include "servers/rendering/rendering_server.h"
#include "servers/rendering/rendering_server_default.h"
#include "servers/rendering/storage/camera_attributes_storage.h"
#include "servers/rendering/storage/environment_storage.h"

#include <cstdlib>
#include <cstring>

#ifndef XR_DISABLED
#include "servers/xr/xr_interface.h"
#include "servers/xr/xr_server.h"
#endif

//#define DEBUG_CULL_TIME

// A lexical owner of the actual selected-view call, not a source/RECORD grant.
// Instance membership is intrusive and disappears if the instance is freed.
RendererSceneCull::NativeOutputCullScope::NativeOutputCullScope(RendererSceneCull &p_scene, const Ref<RendererViewport::Viewport::CameraCapture> &p_capture) : scene(p_scene), capture(p_capture) {
	if (capture.is_null() || !RSG::viewport) {
		return;
	}
	previous = scene.native_output_cull_scope;
	scene.native_output_cull_scope = this;
	active = preparing = true;
	RSG::viewport->viewport_prepare_native_output_cull(capture);
	preparing = false;
}

RendererSceneCull::NativeOutputCullScope::~NativeOutputCullScope() {
	if (!active) {
		return;
	}
	while (instances.first()) {
		Instance *instance = instances.first()->self();
		instances.remove(&instance->native_output_cull_item);
		instance->native_output_cull_window = nullptr;
		instance->native_output_cull_generation = instance->native_output_cull_version = 0;
	}
	CRASH_COND(scene.native_output_cull_scope != this);
	scene.native_output_cull_scope = previous;
}

/* HALTON SEQUENCE */

#ifndef _3D_DISABLED
static float get_halton_value(int p_index, int p_base) {
	float f = 1;
	float r = 0;
	while (p_index > 0) {
		f = f / static_cast<float>(p_base);
		r = r + f * (p_index % p_base);
		p_index = p_index / p_base;
	}
	return r * 2.0f - 1.0f;
}
#endif // _3D_DISABLED

/* EVENT QUEUING */

void RendererSceneCull::tick() {
	if (_interpolation_data.interpolation_enabled) {
		update_interpolation_tick(true);
	}
}

void RendererSceneCull::pre_draw(bool p_will_draw) {
	if (_interpolation_data.interpolation_enabled) {
		update_interpolation_frame(p_will_draw);
	}
}

/* CAMERA API */

RID RendererSceneCull::camera_allocate() {
	return camera_owner.allocate_rid();
}
void RendererSceneCull::camera_initialize(RID p_rid) {
	camera_owner.initialize_rid(p_rid);
}

void RendererSceneCull::camera_set_perspective(RID p_camera, float p_fovy_degrees, float p_z_near, float p_z_far) {
	Camera *camera = camera_owner.get_or_null(p_camera);
	ERR_FAIL_NULL(camera);
	camera->type = Camera::PERSPECTIVE;
	camera->fov = p_fovy_degrees;
	camera->znear = p_z_near;
	camera->zfar = p_z_far;
}

void RendererSceneCull::camera_set_orthogonal(RID p_camera, float p_size, float p_z_near, float p_z_far) {
	Camera *camera = camera_owner.get_or_null(p_camera);
	ERR_FAIL_NULL(camera);
	camera->type = Camera::ORTHOGONAL;
	camera->size = p_size;
	camera->znear = p_z_near;
	camera->zfar = p_z_far;
}

void RendererSceneCull::camera_set_frustum(RID p_camera, float p_size, Vector2 p_offset, float p_z_near, float p_z_far) {
	Camera *camera = camera_owner.get_or_null(p_camera);
	ERR_FAIL_NULL(camera);
	camera->type = Camera::FRUSTUM;
	camera->size = p_size;
	camera->offset = p_offset;
	camera->znear = p_z_near;
	camera->zfar = p_z_far;
}

void RendererSceneCull::camera_set_transform(RID p_camera, const Transform3D &p_transform) {
	Camera *camera = camera_owner.get_or_null(p_camera);
	ERR_FAIL_NULL(camera);

	camera->transform = p_transform.orthonormalized();
}

void RendererSceneCull::camera_notify_cut(RID p_camera) {
	Camera *camera = camera_owner.get_or_null(p_camera);
	ERR_FAIL_NULL(camera);
	++camera->cut_revision;
}

void RendererSceneCull::camera_set_cull_mask(RID p_camera, uint32_t p_layers) {
	Camera *camera = camera_owner.get_or_null(p_camera);
	ERR_FAIL_NULL(camera);

	camera->visible_layers = p_layers;
}

void RendererSceneCull::camera_set_environment(RID p_camera, RID p_env) {
	Camera *camera = camera_owner.get_or_null(p_camera);
	ERR_FAIL_NULL(camera);
	camera->env = p_env;
}

void RendererSceneCull::camera_set_camera_attributes(RID p_camera, RID p_attributes) {
	Camera *camera = camera_owner.get_or_null(p_camera);
	ERR_FAIL_NULL(camera);
	camera->attributes = p_attributes;
}

void RendererSceneCull::camera_set_compositor(RID p_camera, RID p_compositor) {
	Camera *camera = camera_owner.get_or_null(p_camera);
	ERR_FAIL_NULL(camera);
	camera->compositor = p_compositor;
}

void RendererSceneCull::camera_set_use_vertical_aspect(RID p_camera, bool p_enable) {
	Camera *camera = camera_owner.get_or_null(p_camera);
	ERR_FAIL_NULL(camera);
	camera->vaspect = p_enable;
}

bool RendererSceneCull::camera_uses_motion_blur(RID p_camera, RID p_scenario) {
	return RendererEnvironmentStorage::get_singleton()->environment_get_motion_blur_settings(_render_get_environment(p_camera, p_scenario)).enabled;
}

bool RendererSceneCull::camera_uses_physical_dof(RID p_camera, RID p_scenario) const {
	const Camera *camera = camera_owner.get_or_null(p_camera);
	const Scenario *scenario = scenario_owner.get_or_null(p_scenario);
	RID attributes = camera && camera->attributes.is_valid() ? camera->attributes : (scenario ? scenario->camera_attributes : RID());
	const auto *settings = RSG::camera_attributes->get_camera_attributes(attributes);
	return settings && settings->diaphragm.dof_physical_mode;
}

bool RendererSceneCull::is_camera(RID p_camera) const {
	return camera_owner.owns(p_camera);
}

/* OCCLUDER API */

RID RendererSceneCull::occluder_allocate() {
	return RendererSceneOcclusionCull::get_singleton()->occluder_allocate();
}

void RendererSceneCull::occluder_initialize(RID p_rid) {
	RendererSceneOcclusionCull::get_singleton()->occluder_initialize(p_rid);
}

void RendererSceneCull::occluder_set_mesh(RID p_occluder, const PackedVector3Array &p_vertices, const PackedInt32Array &p_indices) {
	RendererSceneOcclusionCull::get_singleton()->occluder_set_mesh(p_occluder, p_vertices, p_indices);
}

/* SCENARIO API */

Error RendererSceneCull::instance_get_committed_particle_scene_facts(RID p_instance, RID p_expected_particles, NativeParticleSceneFacts &r_facts) const {
	r_facts = NativeParticleSceneFacts();
	auto *server = RenderingServer::get_singleton();
	if (!server || !server->is_on_render_thread()) {
		return ERR_UNAVAILABLE;
	}
	const Instance *instance = instance_owner.get_or_null(p_instance);
	if (!p_instance.is_valid() || !p_expected_particles.is_valid() || !instance || instance->self != p_instance ||
			instance->base_type != RSE::INSTANCE_PARTICLES || instance->base != p_expected_particles) {
		return ERR_INVALID_PARAMETER;
	}
	if (!instance->native_scene_committed || instance->update_item.in_list() || instance->update_aabb || instance->update_dependencies) {
		return ERR_BUSY;
	}
	if (!instance->scenario || !RSG::particles_storage) {
		return ERR_UNAVAILABLE;
	}
	if (!instance->scenario->self.is_valid() || scenario_owner.get_or_null(instance->scenario->self) != instance->scenario ||
			!RSG::particles_storage->particles_is_external(p_expected_particles) || !instance->base_data) {
		return ERR_INVALID_DATA;
	}
	const InstanceGeometryData *geometry = static_cast<const InstanceGeometryData *>(instance->base_data);
	if (!geometry->geometry_instance || geometry->geometry_instance->get_native_scene_instance() != p_instance ||
			geometry->geometry_instance->get_transform() != instance->transform || geometry->geometry_instance->get_aabb() != instance->aabb) {
		return ERR_INVALID_DATA;
	}
	auto finite_bounds = [](const AABB &bounds) {
		const Vector3 end = bounds.get_end();
		return bounds.is_finite() && end.is_finite() && bounds.has_volume() &&
				end.x > bounds.position.x && end.y > bounds.position.y && end.z > bounds.position.z;
	};
	if (!instance->transform.is_finite() ||
			!finite_bounds(instance->aabb) || !finite_bounds(instance->transformed_aabb)) {
		return ERR_INVALID_DATA;
	}
	// Copy only the committed fields used by native cull. Never reconstruct the
	// world envelope from declarations or retain Instance/geometry pointers.
	r_facts.instance = instance->self;
	r_facts.particles = instance->base;
	r_facts.scenario = instance->scenario->self;
	r_facts.version = instance->version;
	r_facts.transform = instance->transform;
	r_facts.local_aabb = instance->aabb;
	r_facts.world_aabb = instance->transformed_aabb;
	if (instance->scene_query_base == instance->base && instance->scene_query_generation) {
		r_facts.query_committed = instance->scene_query_committed;
		r_facts.query_generation = instance->scene_query_generation;
		r_facts.query_world = instance->scene_query_world;
	}
	return OK;
}

bool RendererSceneCull::instance_is_visible(RID p_instance) const {
	const Instance *instance = instance_owner.get_or_null(p_instance);
	return instance != nullptr && instance->visible;
}

bool RendererSceneCull::instance_particle_output_cull_window_matches(RID p_instance, RID p_viewport, uint64_t p_view_id,
		uint64_t p_view_epoch, uint64_t p_capture_ordinal) const {
	const Instance *instance = instance_owner.get_or_null(p_instance);
	const auto *scope = native_output_cull_scope;
	if (!instance || !scope || !scope->active || scope->capture.is_null() || !instance->native_output_cull_window ||
			!instance->native_scene_committed || instance->update_item.in_list() || instance->update_aabb || instance->update_dependencies ||
			instance->version != instance->native_output_cull_version || !RSG::viewport) {
		return false;
	}
	const auto &capture = scope->capture;
	const auto &token = capture->get_token();
	if (capture->get_viewport() != p_viewport || token.view_id != p_view_id || token.view_epoch != p_view_epoch || token.capture_ordinal != p_capture_ordinal) {
		return false;
	}
	Ref<RendererViewport::Viewport::CameraCapture> current;
	if (!RSG::viewport->viewport_get_camera_capture_ref(p_viewport, token, current) || current != capture) {
		return false;
	}
	for (; scope; scope = scope->previous) {
		if (scope == instance->native_output_cull_window) {
			return true;
		}
	}
	return false;
}

Error RendererSceneCull::instance_rebind_frame_start_particle_output_cull(RID p_instance, RID p_particles, RID p_scenario, uint64_t p_generation,
		uint64_t p_expected_version, const Transform3D &p_expected_host, const AABB &p_expected_local, const AABB &p_expected_world) {
	auto *scope = native_output_cull_scope;
	if (!scope || !scope->active || !scope->preparing || scope->capture.is_null() ||
			!RenderingServer::get_singleton() || !RenderingServer::get_singleton()->is_on_render_thread()) {
		return ERR_UNAUTHORIZED;
	}
	if (!p_generation || !p_expected_version || !p_scenario.is_valid() || !p_expected_host.is_finite()) {
		return ERR_INVALID_PARAMETER;
	}
	NativeParticleSceneFacts actual;
	const Error observed = instance_get_committed_particle_scene_facts(p_instance, p_particles, actual);
	if (observed != OK) {
		return observed;
	}
	if (actual.scenario != p_scenario || actual.version != p_expected_version ||
			actual.transform != p_expected_host || actual.local_aabb != p_expected_local || actual.world_aabb != p_expected_world) {
		return ERR_INVALID_DATA;
	}
	Instance *instance = instance_owner.get_or_null(p_instance);
	if (!instance) {
		return ERR_DOES_NOT_EXIST;
	}
	if (instance->native_output_cull_window) {
		for (auto *ancestor = scope; ancestor; ancestor = ancestor->previous) {
			if (ancestor == instance->native_output_cull_window &&
					instance->native_output_cull_generation == p_generation &&
					instance->native_output_cull_version == actual.version) {
				return OK;
			}
		}
		return ERR_BUSY;
	}
	instance->native_output_cull_window = scope;
	instance->native_output_cull_generation = p_generation;
	instance->native_output_cull_version = actual.version;
	scope->instances.add(&instance->native_output_cull_item);
	return OK;
}

Error RendererSceneCull::instance_commit_particle_output_cull(RID p_instance, RID p_particles, RID p_scenario, uint64_t p_generation,
		const Transform3D &p_host, const AABB &p_native_local, const AABB &p_required_world, NativeParticleSceneFacts &r_facts) {
	r_facts = NativeParticleSceneFacts();
	auto *scope = native_output_cull_scope;
	if (!scope || !scope->active || !scope->preparing || scope->capture.is_null() ||
			!RenderingServer::get_singleton() || !RenderingServer::get_singleton()->is_on_render_thread()) {
		return ERR_UNAUTHORIZED;
	}
	auto finite_volume = [](const AABB &box) {
		const Vector3 end = box.get_end();
		return box.is_finite() && end.is_finite() && box.has_volume() &&
				end.x > box.position.x && end.y > box.position.y && end.z > box.position.z;
	};
	if (!p_generation || !p_scenario.is_valid() || !p_host.is_finite() || !finite_volume(p_native_local) || !finite_volume(p_required_world)) {
		return ERR_INVALID_PARAMETER;
	}
	auto *storage = RendererRD::ParticlesStorage::get_singleton();
	if (!storage) {
		return ERR_UNAVAILABLE;
	}
	const Error generation = storage->particles_external_validate_scene_generation(p_particles, p_generation, RenderingDevice::get_singleton());
	if (generation != OK) {
		return generation;
	}
	NativeParticleSceneFacts before;
	const Error observed = instance_get_committed_particle_scene_facts(p_instance, p_particles, before);
	if (observed != OK) {
		return observed;
	}
	if (before.scenario != p_scenario) {
		return ERR_INVALID_DATA;
	}
	Instance *instance = instance_owner.get_or_null(p_instance);
	if (instance->native_output_cull_window) {
		bool live_ancestor = false;
		for (auto *ancestor = scope; ancestor; ancestor = ancestor->previous) {
			live_ancestor |= ancestor == instance->native_output_cull_window;
		}
		// Reuse only the unchanged actual commit. The caller independently
		// authenticates its own source, history, query, mesh and material.
		if (!live_ancestor || instance->native_output_cull_generation != p_generation ||
				instance->native_output_cull_version != before.version || before.transform != p_host || !before.world_aabb.encloses(p_required_world)) {
			return ERR_BUSY;
		}
		r_facts = before;
		return OK;
	}
	// A genuine already committed covering envelope is legal. Adopting it
	// avoids needless version/query invalidation when the original owner has
	// already committed this Host and a conservative superset before cull.
	if (before.transform == p_host && before.world_aabb.encloses(p_required_world)) {
		if (!before.version) {
			return ERR_PARAMETER_RANGE_ERROR;
		}
		instance->native_output_cull_window = scope;
		instance->native_output_cull_generation = p_generation;
		instance->native_output_cull_version = before.version;
		scope->instances.add(&instance->native_output_cull_item);
		r_facts = before;
		return OK;
	}
	if (instance->version == UINT64_MAX) {
		return ERR_PARAMETER_RANGE_ERROR;
	}
	AABB effective_local = p_native_local;
	if (instance->extra_margin != 0) {
		effective_local.grow_by(instance->extra_margin);
	}
	const AABB effective_world = p_host.xform(effective_local);
	if (!finite_volume(effective_local) || !finite_volume(effective_world) || !effective_world.encloses(p_required_world)) {
		return ERR_INVALID_DATA;
	}
	AABB *custom = instance->custom_aabb;
	if (!custom) {
		custom = memnew(AABB);
		if (!custom) {
			return ERR_OUT_OF_MEMORY;
		}
	}
	// All input/math/allocation preflight precedes the original instance's
	// single transform/custom-AABB mutation. Never flush another scene owner.
	// A cull-only envelope change preserves the original World query domain
	// and pose only when their actual association is unchanged and covered.
	// The ordinary dirty update below still updates genuine pair revisions.
	// A changed Host never inherits an old query pose revision.
	const bool preserve_query = instance->scene_query_committed && instance->scene_query_base == p_particles &&
			instance->scene_query_generation == p_generation && instance->transform == p_host &&
			finite_volume(instance->scene_query_world) && effective_world.encloses(instance->scene_query_world) &&
			storage->particles_scene_validate_receiver(p_particles, p_generation, RenderingDevice::get_singleton()) == OK;
	if (!preserve_query && (instance->transform != p_host || !instance->custom_aabb || *instance->custom_aabb != p_native_local)) {
		instance->scene_query_committed = false;
	}
	*custom = p_native_local;
	instance->custom_aabb = custom;
	instance->transform = p_host;
	_instance_queue_update(instance, true, false);
	_update_dirty_instance(instance);
	NativeParticleSceneFacts committed;
	const Error actual = instance_get_committed_particle_scene_facts(p_instance, p_particles, committed);
	if (actual != OK) {
		return actual;
	}
	if (committed.scenario != p_scenario || committed.transform != p_host ||
			committed.local_aabb != effective_local || committed.world_aabb != effective_world) {
		return ERR_INVALID_DATA;
	}
	instance = instance_owner.get_or_null(p_instance);
	instance->native_output_cull_window = scope;
	instance->native_output_cull_generation = p_generation;
	instance->native_output_cull_version = committed.version;
	scope->instances.add(&instance->native_output_cull_item);
	r_facts = committed;
	return OK;
}

Error RendererSceneCull::scene_receiver_commit_query(RID p_receiver, uint64_t p_generation, const RenderingDevice *p_device,
		const Transform3D &p_transform, const AABB &p_local_envelope, const AABB &p_world_query, uint64_t p_bounds_revision) {
	if (!RenderingServer::get_singleton()->is_on_render_thread()) {
		return ERR_UNAVAILABLE;
	}
	Instance *receiver = instance_owner.get_or_null(p_receiver);
	if (!receiver || receiver->base_type != RSE::INSTANCE_PARTICLES || !receiver->scenario) {
		return ERR_INVALID_PARAMETER;
	}
	auto *storage = RendererRD::ParticlesStorage::get_singleton();
	if (!storage) {
		return ERR_UNAVAILABLE;
	}
	const Error validated = storage->particles_scene_validate_receiver(receiver->base, p_generation, p_device);
	if (validated != OK) {
		return validated;
	}
	const bool same_generation = receiver->scene_query_base == receiver->base && receiver->scene_query_generation == p_generation;
	const AABB transformed_envelope = p_transform.xform(p_local_envelope);
	const real_t determinant = p_transform.basis.determinant();
	if (!p_bounds_revision || (same_generation && p_bounds_revision <= receiver->scene_bounds_revision) || !p_transform.is_finite() ||
			!Math::is_finite(determinant) || determinant == 0 || !transformed_envelope.is_finite() || !transformed_envelope.get_end().is_finite() ||
			!p_local_envelope.is_finite() || !p_local_envelope.get_end().is_finite() || !p_local_envelope.has_volume() ||
			!p_world_query.is_finite() || !p_world_query.get_end().is_finite() || !p_world_query.has_volume() ||
			!transformed_envelope.encloses(p_world_query)) {
		return ERR_INVALID_PARAMETER;
	}
	if (receiver->scene_pose_revision == UINT64_MAX || receiver->scene_pair_exhausted ||
			(receiver->scene_query_world != p_world_query && receiver->scene_pair_revision == UINT64_MAX)) {
		return ERR_PARAMETER_RANGE_ERROR;
	}
	// All validation precedes mutation. Only this actual scene instance changes;
	// the original base's render/query configuration remains immutable.
	if (!receiver->custom_aabb) {
		receiver->custom_aabb = memnew(AABB);
	}
	*receiver->custom_aabb = p_local_envelope;
	receiver->transform = p_transform;
	receiver->scene_query_base = receiver->base;
	receiver->scene_query_generation = p_generation;
	if (receiver->scene_query_world != p_world_query) {
		++receiver->scene_pair_revision;
	}
	receiver->scene_query_world = p_world_query;
	receiver->scene_bounds_revision = p_bounds_revision;
	++receiver->scene_pose_revision;
	receiver->scene_query_committed = true;
	_instance_queue_update(receiver, true, false);
	return OK;
}

Error RendererSceneCull::scene_sphere_snapshot(RID p_receiver, uint64_t p_generation, const RenderingDevice *p_device,
		uint32_t p_max_sources, SceneSphereSnapshot &r_snapshot) const {
	r_snapshot = SceneSphereSnapshot();
	if (!RenderingServer::get_singleton()->is_on_render_thread()) {
		return ERR_UNAVAILABLE;
	}
	const Instance *receiver = instance_owner.get_or_null(p_receiver);
	if (!receiver || receiver->base_type != RSE::INSTANCE_PARTICLES || !receiver->scenario) {
		return ERR_INVALID_PARAMETER;
	}
	auto *storage = RendererRD::ParticlesStorage::get_singleton();
	if (!storage) {
		return ERR_UNAVAILABLE;
	}
	const Error validated = storage->particles_scene_validate_receiver(receiver->base, p_generation, p_device);
	if (validated != OK) {
		return validated;
	}
	if (_instance_update_list.first() != nullptr || !receiver->scene_query_committed || receiver->scene_query_base != receiver->base ||
			receiver->scene_query_generation != p_generation || receiver->update_item.in_list()) {
		return ERR_UNAVAILABLE;
	}
	if (!p_max_sources || p_max_sources > 1024 || receiver->scene_pair_exhausted) {
		return ERR_PARAMETER_RANGE_ERROR;
	}
	SceneSphereSnapshot value;
	if (!scene_sphere_snapshot_pairs(p_receiver, p_max_sources, value.sources)) {
		return ERR_PARAMETER_RANGE_ERROR;
	}
	value.receiver_transform = receiver->transform;
	value.query_bounds = receiver->scene_query_world;
	value.pose_revision = receiver->scene_pose_revision;
	value.bounds_revision = receiver->scene_bounds_revision;
	value.pair_revision = receiver->scene_pair_revision;
	r_snapshot = value;
	return OK;
}

bool RendererSceneCull::scene_sphere_snapshot_pairs(RID p_receiver, uint32_t p_max_sources, Vector<SceneSphereSource> &r_sources) const {
	r_sources.clear();
	const Instance *receiver = instance_owner.get_or_null(p_receiver);
	if (!receiver || receiver->base_type != RSE::INSTANCE_PARTICLES || !receiver->scenario || p_max_sources == 0) {
		return false;
	}
	if (!receiver->visible) {
		return true;
	}
	RendererRD::ParticlesStorage *storage = RendererRD::ParticlesStorage::get_singleton();
	if (!storage) {
		return false;
	}
	for (const SelfList<InstancePair> *link = receiver->pairs.first(); link; link = link->next()) {
		const InstancePair *pair = link->self();
		const Instance *source = pair->a == receiver ? pair->b : pair->a;
		if (source->base_type != RSE::INSTANCE_PARTICLES_COLLISION || !source->visible || source->scenario != receiver->scenario) {
			continue;
		}
		if (receiver->scene_query_committed && !receiver->scene_query_world.intersects_inclusive(source->transformed_aabb)) {
			continue;
		}
		const InstanceParticlesCollisionData *collision = static_cast<const InstanceParticlesCollisionData *>(source->base_data);
		if (!(collision->cull_mask & receiver->layer_mask)) {
			continue;
		}
		SceneSphereSource value;
		if (!storage->particles_collision_instance_get_scene_sphere(collision->instance, value.source_key, value.shape_revision, value.transform, value.radius)) {
			continue;
		}
		if (r_sources.size() >= p_max_sources) {
			r_sources.clear();
			return false;
		}
		r_sources.push_back(value);
	}
	struct SourceKeyLess {
		bool operator()(const SceneSphereSource &a, const SceneSphereSource &b) const { return a.source_key < b.source_key; }
	};
	r_sources.sort_custom<SourceKeyLess>();
	return true;
}

Error RendererSceneCull::scene_heightfield_snapshot(RID p_receiver, uint64_t p_generation, const RenderingDevice *p_device,
		SceneHeightfieldSnapshot &r_snapshot) const {
	r_snapshot = SceneHeightfieldSnapshot();
	if (!RenderingServer::get_singleton()->is_on_render_thread()) {
		return ERR_UNAVAILABLE;
	}
	const Instance *receiver = instance_owner.get_or_null(p_receiver);
	if (!receiver || receiver->base_type != RSE::INSTANCE_PARTICLES || !receiver->scenario) {
		return ERR_INVALID_PARAMETER;
	}
	auto *storage = RendererRD::ParticlesStorage::get_singleton();
	if (!storage) {
		return ERR_UNAVAILABLE;
	}
	const Error validated = storage->particles_scene_validate_receiver(receiver->base, p_generation, p_device);
	if (validated != OK) {
		return validated;
	}
	if (_instance_update_list.first() != nullptr || !receiver->scene_query_committed || receiver->scene_query_base != receiver->base ||
			receiver->scene_query_generation != p_generation || receiver->update_item.in_list()) {
		return ERR_UNAVAILABLE;
	}
	if (receiver->scene_pair_exhausted) {
		return ERR_PARAMETER_RANGE_ERROR;
	}
	SceneHeightfieldSnapshot value;
	if (!scene_heightfield_snapshot_pair(p_receiver, value.source, value.present)) {
		return ERR_PARAMETER_RANGE_ERROR;
	}
	value.receiver_transform = receiver->transform;
	value.query_bounds = receiver->scene_query_world;
	value.pose_revision = receiver->scene_pose_revision;
	value.bounds_revision = receiver->scene_bounds_revision;
	value.pair_revision = receiver->scene_pair_revision;
	r_snapshot = value;
	return OK;
}

bool RendererSceneCull::scene_heightfield_snapshot_pair(RID p_receiver, SceneHeightfieldSource &r_source, bool &r_present) const {
	r_present = false;
	const Instance *receiver = instance_owner.get_or_null(p_receiver);
	if (!receiver || receiver->base_type != RSE::INSTANCE_PARTICLES || !receiver->scenario) {
		return false;
	}
	if (!receiver->visible) {
		return true;
	}
	RendererRD::ParticlesStorage *storage = RendererRD::ParticlesStorage::get_singleton();
	if (!storage) {
		return false;
	}
	for (const SelfList<InstancePair> *link = receiver->pairs.first(); link; link = link->next()) {
		const InstancePair *pair = link->self();
		const Instance *source = pair->a == receiver ? pair->b : pair->a;
		if (source->base_type != RSE::INSTANCE_PARTICLES_COLLISION || !source->visible || source->scenario != receiver->scenario) {
			continue;
		}
		if (receiver->scene_query_committed && !receiver->scene_query_world.intersects_inclusive(source->transformed_aabb)) {
			continue;
		}
		const InstanceParticlesCollisionData *collision = static_cast<const InstanceParticlesCollisionData *>(source->base_data);
		if (!(collision->cull_mask & receiver->layer_mask)) {
			continue;
		}
		SceneHeightfieldSource value;
		if (!storage->particles_collision_instance_get_scene_heightfield(collision->instance, value.source_key, value.shape_revision, value.transform, value.extents, value.resolution)) {
			continue;
		}
		if (r_present) {
			r_present = false;
			return false;
		}
		r_source = value;
		r_present = true;
	}
	return true;
}

void RendererSceneCull::_instance_pair(Instance *p_A, Instance *p_B) {
	RendererSceneCull *self = (RendererSceneCull *)singleton;
	Instance *A = p_A;
	Instance *B = p_B;

	//instance indices are designed so greater always contains lesser
	if (A->base_type > B->base_type) {
		SWAP(A, B); //lesser always first
	}

	if (B->base_type == RSE::INSTANCE_LIGHT && ((1 << A->base_type) & RSE::INSTANCE_GEOMETRY_MASK)) {
		InstanceLightData *light = static_cast<InstanceLightData *>(B->base_data);
		InstanceGeometryData *geom = static_cast<InstanceGeometryData *>(A->base_data);

		if (!(light->cull_mask & A->layer_mask)) {
			// Early return if the object's layer mask doesn't match the light's cull mask.
			return;
		}

		geom->lights.insert(B);
		light->geometries.insert(A);

		if (geom->can_cast_shadows) {
			light->make_shadow_dirty();
		}

		if (A->scenario && A->array_index >= 0) {
			InstanceData &idata = A->scenario->instance_data[A->array_index];
			idata.flags |= InstanceData::FLAG_GEOM_LIGHTING_DIRTY;
		}

		if (light->uses_projector) {
			geom->projector_count++;
			if (geom->projector_count == 1) {
				InstanceData &idata = A->scenario->instance_data[A->array_index];
				idata.flags |= InstanceData::FLAG_GEOM_PROJECTOR_SOFTSHADOW_DIRTY;
			}
		}

		if (light->uses_softshadow) {
			geom->softshadow_count++;
			if (geom->softshadow_count == 1) {
				InstanceData &idata = A->scenario->instance_data[A->array_index];
				idata.flags |= InstanceData::FLAG_GEOM_PROJECTOR_SOFTSHADOW_DIRTY;
			}
		}

	} else if (self->geometry_instance_pair_mask & (1 << RSE::INSTANCE_REFLECTION_PROBE) && B->base_type == RSE::INSTANCE_REFLECTION_PROBE && ((1 << A->base_type) & RSE::INSTANCE_GEOMETRY_MASK)) {
		if (!(A->layer_mask & RSG::light_storage->reflection_probe_get_reflection_mask(B->base))) {
			// Early return if the object's layer mask doesn't match the reflection mask.
			return;
		}

		InstanceReflectionProbeData *reflection_probe = static_cast<InstanceReflectionProbeData *>(B->base_data);
		InstanceGeometryData *geom = static_cast<InstanceGeometryData *>(A->base_data);

		geom->reflection_probes.insert(B);
		reflection_probe->geometries.insert(A);

		if (A->scenario && A->array_index >= 0) {
			InstanceData &idata = A->scenario->instance_data[A->array_index];
			idata.flags |= InstanceData::FLAG_GEOM_REFLECTION_DIRTY;
		}

	} else if (self->geometry_instance_pair_mask & (1 << RSE::INSTANCE_DECAL) && B->base_type == RSE::INSTANCE_DECAL && ((1 << A->base_type) & RSE::INSTANCE_GEOMETRY_MASK)) {
		InstanceDecalData *decal = static_cast<InstanceDecalData *>(B->base_data);
		InstanceGeometryData *geom = static_cast<InstanceGeometryData *>(A->base_data);

		if (!(decal->cull_mask & A->layer_mask)) {
			// Early return if the object's layer mask doesn't match the decal's cull mask.
			return;
		}

		geom->decals.insert(B);
		decal->geometries.insert(A);

		if (A->scenario && A->array_index >= 0) {
			InstanceData &idata = A->scenario->instance_data[A->array_index];
			idata.flags |= InstanceData::FLAG_GEOM_DECAL_DIRTY;
		}

	} else if (B->base_type == RSE::INSTANCE_LIGHTMAP && ((1 << A->base_type) & RSE::INSTANCE_GEOMETRY_MASK)) {
		InstanceLightmapData *lightmap_data = static_cast<InstanceLightmapData *>(B->base_data);
		InstanceGeometryData *geom = static_cast<InstanceGeometryData *>(A->base_data);

		if (A->dynamic_gi) {
			geom->lightmap_captures.insert(B);
			lightmap_data->geometries.insert(A);

			if (A->scenario && A->array_index >= 0) {
				InstanceData &idata = A->scenario->instance_data[A->array_index];
				idata.flags |= InstanceData::FLAG_LIGHTMAP_CAPTURE;
			}
			((RendererSceneCull *)self)->_instance_queue_update(A, false, false); //need to update capture
		}

	} else if (self->geometry_instance_pair_mask & (1 << RSE::INSTANCE_VOXEL_GI) && B->base_type == RSE::INSTANCE_VOXEL_GI && ((1 << A->base_type) & RSE::INSTANCE_GEOMETRY_MASK)) {
		InstanceVoxelGIData *voxel_gi = static_cast<InstanceVoxelGIData *>(B->base_data);
		InstanceGeometryData *geom = static_cast<InstanceGeometryData *>(A->base_data);

		geom->voxel_gi_instances.insert(B);

		if (A->dynamic_gi) {
			voxel_gi->dynamic_geometries.insert(A);
		} else {
			voxel_gi->geometries.insert(A);
		}

		if (A->scenario && A->array_index >= 0) {
			InstanceData &idata = A->scenario->instance_data[A->array_index];
			idata.flags |= InstanceData::FLAG_GEOM_VOXEL_GI_DIRTY;
		}

	} else if (B->base_type == RSE::INSTANCE_VOXEL_GI && A->base_type == RSE::INSTANCE_LIGHT) {
		InstanceVoxelGIData *voxel_gi = static_cast<InstanceVoxelGIData *>(B->base_data);
		voxel_gi->lights.insert(A);
	} else if (B->base_type == RSE::INSTANCE_PARTICLES_COLLISION && A->base_type == RSE::INSTANCE_PARTICLES) {
		InstanceParticlesCollisionData *collision = static_cast<InstanceParticlesCollisionData *>(B->base_data);
		if (A->scene_pair_revision == UINT64_MAX) {
			A->scene_pair_exhausted = true;
		} else {
			++A->scene_pair_revision;
		}

		if ((collision->cull_mask & A->layer_mask) && !RSG::particles_storage->particles_is_external(A->base)) {
			RSG::particles_storage->particles_add_collision(A->base, collision->instance);
		}
	}
}

void RendererSceneCull::_instance_unpair(Instance *p_A, Instance *p_B) {
	RendererSceneCull *self = singleton;
	Instance *A = p_A;
	Instance *B = p_B;

	//instance indices are designed so greater always contains lesser
	if (A->base_type > B->base_type) {
		SWAP(A, B); //lesser always first
	}

	if (B->base_type == RSE::INSTANCE_LIGHT && ((1 << A->base_type) & RSE::INSTANCE_GEOMETRY_MASK)) {
		InstanceLightData *light = static_cast<InstanceLightData *>(B->base_data);
		InstanceGeometryData *geom = static_cast<InstanceGeometryData *>(A->base_data);

		if (!(light->cull_mask & A->layer_mask)) {
			// Early return if the object's layer mask doesn't match the light's cull mask.
			return;
		}

		geom->lights.erase(B);
		light->geometries.erase(A);

		if (geom->can_cast_shadows) {
			light->make_shadow_dirty();
		}

		if (A->scenario && A->array_index >= 0) {
			InstanceData &idata = A->scenario->instance_data[A->array_index];
			idata.flags |= InstanceData::FLAG_GEOM_LIGHTING_DIRTY;
		}

		if (light->uses_projector) {
#ifdef DEBUG_ENABLED
			if (geom->projector_count == 0) {
				ERR_PRINT("geom->projector_count==0 - BUG!");
			}
#endif
			geom->projector_count--;
			if (geom->projector_count == 0) {
				InstanceData &idata = A->scenario->instance_data[A->array_index];
				idata.flags |= InstanceData::FLAG_GEOM_PROJECTOR_SOFTSHADOW_DIRTY;
			}
		}

		if (light->uses_softshadow) {
#ifdef DEBUG_ENABLED
			if (geom->softshadow_count == 0) {
				ERR_PRINT("geom->softshadow_count==0 - BUG!");
			}
#endif
			geom->softshadow_count--;
			if (geom->softshadow_count == 0) {
				InstanceData &idata = A->scenario->instance_data[A->array_index];
				idata.flags |= InstanceData::FLAG_GEOM_PROJECTOR_SOFTSHADOW_DIRTY;
			}
		}

	} else if (self->geometry_instance_pair_mask & (1 << RSE::INSTANCE_REFLECTION_PROBE) && B->base_type == RSE::INSTANCE_REFLECTION_PROBE && ((1 << A->base_type) & RSE::INSTANCE_GEOMETRY_MASK)) {
		InstanceReflectionProbeData *reflection_probe = static_cast<InstanceReflectionProbeData *>(B->base_data);
		InstanceGeometryData *geom = static_cast<InstanceGeometryData *>(A->base_data);

		geom->reflection_probes.erase(B);
		reflection_probe->geometries.erase(A);

		if (A->scenario && A->array_index >= 0) {
			InstanceData &idata = A->scenario->instance_data[A->array_index];
			idata.flags |= InstanceData::FLAG_GEOM_REFLECTION_DIRTY;
		}

	} else if (self->geometry_instance_pair_mask & (1 << RSE::INSTANCE_DECAL) && B->base_type == RSE::INSTANCE_DECAL && ((1 << A->base_type) & RSE::INSTANCE_GEOMETRY_MASK)) {
		InstanceDecalData *decal = static_cast<InstanceDecalData *>(B->base_data);
		InstanceGeometryData *geom = static_cast<InstanceGeometryData *>(A->base_data);

		if (!(decal->cull_mask & A->layer_mask)) {
			// Early return if the object's layer mask doesn't match the decal's cull mask.
			return;
		}

		geom->decals.erase(B);
		decal->geometries.erase(A);

		if (A->scenario && A->array_index >= 0) {
			InstanceData &idata = A->scenario->instance_data[A->array_index];
			idata.flags |= InstanceData::FLAG_GEOM_DECAL_DIRTY;
		}

	} else if (B->base_type == RSE::INSTANCE_LIGHTMAP && ((1 << A->base_type) & RSE::INSTANCE_GEOMETRY_MASK)) {
		InstanceLightmapData *lightmap_data = static_cast<InstanceLightmapData *>(B->base_data);
		InstanceGeometryData *geom = static_cast<InstanceGeometryData *>(A->base_data);
		if (A->dynamic_gi) {
			geom->lightmap_captures.erase(B);

			if (geom->lightmap_captures.is_empty() && A->scenario && A->array_index >= 0) {
				InstanceData &idata = A->scenario->instance_data[A->array_index];
				idata.flags &= ~InstanceData::FLAG_LIGHTMAP_CAPTURE;
			}

			lightmap_data->geometries.erase(A);
			self->_instance_queue_update(A, false, false); //need to update capture
		}

	} else if (self->geometry_instance_pair_mask & (1 << RSE::INSTANCE_VOXEL_GI) && B->base_type == RSE::INSTANCE_VOXEL_GI && ((1 << A->base_type) & RSE::INSTANCE_GEOMETRY_MASK)) {
		InstanceVoxelGIData *voxel_gi = static_cast<InstanceVoxelGIData *>(B->base_data);
		InstanceGeometryData *geom = static_cast<InstanceGeometryData *>(A->base_data);

		geom->voxel_gi_instances.erase(B);
		if (A->dynamic_gi) {
			voxel_gi->dynamic_geometries.erase(A);
		} else {
			voxel_gi->geometries.erase(A);
		}

		if (A->scenario && A->array_index >= 0) {
			InstanceData &idata = A->scenario->instance_data[A->array_index];
			idata.flags |= InstanceData::FLAG_GEOM_VOXEL_GI_DIRTY;
		}

	} else if (B->base_type == RSE::INSTANCE_VOXEL_GI && A->base_type == RSE::INSTANCE_LIGHT) {
		InstanceVoxelGIData *voxel_gi = static_cast<InstanceVoxelGIData *>(B->base_data);
		voxel_gi->lights.erase(A);
	} else if (B->base_type == RSE::INSTANCE_PARTICLES_COLLISION && A->base_type == RSE::INSTANCE_PARTICLES) {
		InstanceParticlesCollisionData *collision = static_cast<InstanceParticlesCollisionData *>(B->base_data);
		if (A->scene_pair_revision == UINT64_MAX) {
			A->scene_pair_exhausted = true;
		} else {
			++A->scene_pair_revision;
		}

		if ((collision->cull_mask & A->layer_mask) && !RSG::particles_storage->particles_is_external(A->base)) {
			RSG::particles_storage->particles_remove_collision(A->base, collision->instance);
		}
	}
}

RID RendererSceneCull::scenario_allocate() {
	return scenario_owner.allocate_rid();
}
void RendererSceneCull::scenario_initialize(RID p_rid) {
	scenario_owner.initialize_rid(p_rid);

	Scenario *scenario = scenario_owner.get_or_null(p_rid);
	scenario->self = p_rid;

	scenario->reflection_probe_shadow_atlas = RSG::light_storage->shadow_atlas_create();
	RSG::light_storage->shadow_atlas_set_size(scenario->reflection_probe_shadow_atlas, 1024); //make enough shadows for close distance, don't bother with rest
	RSG::light_storage->shadow_atlas_set_quadrant_subdivision(scenario->reflection_probe_shadow_atlas, 0, 4);
	RSG::light_storage->shadow_atlas_set_quadrant_subdivision(scenario->reflection_probe_shadow_atlas, 1, 4);
	RSG::light_storage->shadow_atlas_set_quadrant_subdivision(scenario->reflection_probe_shadow_atlas, 2, 4);
	RSG::light_storage->shadow_atlas_set_quadrant_subdivision(scenario->reflection_probe_shadow_atlas, 3, 8);

	scenario->reflection_atlas = RSG::light_storage->reflection_atlas_create();

	scenario->instance_aabbs.set_page_pool(&instance_aabb_page_pool);
	scenario->instance_data.set_page_pool(&instance_data_page_pool);
	scenario->instance_visibility.set_page_pool(&instance_visibility_data_page_pool);

	RendererSceneOcclusionCull::get_singleton()->add_scenario(p_rid);
}

void RendererSceneCull::scenario_set_environment(RID p_scenario, RID p_environment) {
	Scenario *scenario = scenario_owner.get_or_null(p_scenario);
	ERR_FAIL_NULL(scenario);
	if (scenario->environment != p_environment) {
		RendererUtilities::bump_static_shadow_mutation_epoch();
	}
	scenario->environment = p_environment;
}

void RendererSceneCull::scenario_set_camera_attributes(RID p_scenario, RID p_camera_attributes) {
	Scenario *scenario = scenario_owner.get_or_null(p_scenario);
	ERR_FAIL_NULL(scenario);
	scenario->camera_attributes = p_camera_attributes;
}

void RendererSceneCull::scenario_set_compositor(RID p_scenario, RID p_compositor) {
	Scenario *scenario = scenario_owner.get_or_null(p_scenario);
	ERR_FAIL_NULL(scenario);
	scenario->compositor = p_compositor;
}

void RendererSceneCull::scenario_set_fallback_environment(RID p_scenario, RID p_environment) {
	Scenario *scenario = scenario_owner.get_or_null(p_scenario);
	ERR_FAIL_NULL(scenario);
	if (scenario->fallback_environment != p_environment) {
		RendererUtilities::bump_static_shadow_mutation_epoch();
	}
	scenario->fallback_environment = p_environment;
}

void RendererSceneCull::scenario_set_reflection_atlas_size(RID p_scenario, int p_reflection_size, int p_reflection_count) {
	Scenario *scenario = scenario_owner.get_or_null(p_scenario);
	ERR_FAIL_NULL(scenario);
	RSG::light_storage->reflection_atlas_set_size(scenario->reflection_atlas, p_reflection_size, p_reflection_count);
}

bool RendererSceneCull::is_scenario(RID p_scenario) const {
	return scenario_owner.owns(p_scenario);
}

RID RendererSceneCull::scenario_get_environment(RID p_scenario) {
	Scenario *scenario = scenario_owner.get_or_null(p_scenario);
	ERR_FAIL_NULL_V(scenario, RID());
	return scenario->environment;
}

void RendererSceneCull::scenario_remove_viewport_visibility_mask(RID p_scenario, RID p_viewport) {
	Scenario *scenario = scenario_owner.get_or_null(p_scenario);
	ERR_FAIL_NULL(scenario);
	if (!scenario->viewport_visibility_masks.has(p_viewport)) {
		return;
	}

	uint64_t mask = scenario->viewport_visibility_masks[p_viewport];
	scenario->used_viewport_visibility_bits &= ~mask;
	scenario->viewport_visibility_masks.erase(p_viewport);
}

void RendererSceneCull::scenario_add_viewport_visibility_mask(RID p_scenario, RID p_viewport) {
	Scenario *scenario = scenario_owner.get_or_null(p_scenario);
	ERR_FAIL_NULL(scenario);
	ERR_FAIL_COND(scenario->viewport_visibility_masks.has(p_viewport));

	uint64_t new_mask = 1;
	while (new_mask & scenario->used_viewport_visibility_bits) {
		new_mask <<= 1;
	}

	if (new_mask == 0) {
		ERR_PRINT("Only 64 viewports per scenario allowed when using visibility ranges.");
		new_mask = ((uint64_t)1) << 63;
	}

	scenario->viewport_visibility_masks[p_viewport] = new_mask;
	scenario->used_viewport_visibility_bits |= new_mask;
}

/* INSTANCING API */

void RendererSceneCull::_instance_queue_update(Instance *p_instance, bool p_update_aabb, bool p_update_dependencies) const {
	p_instance->native_scene_committed = false;
	if (p_update_aabb) {
		p_instance->update_aabb = true;
	}
	if (p_update_dependencies) {
		p_instance->update_dependencies = true;
	}

	if (p_instance->update_item.in_list()) {
		return;
	}

	_instance_update_list.add(&p_instance->update_item);
}

RID RendererSceneCull::instance_allocate() {
	return instance_owner.allocate_rid();
}
void RendererSceneCull::instance_initialize(RID p_rid) {
	instance_owner.initialize_rid(p_rid);
	Instance *instance = instance_owner.get_or_null(p_rid);
	instance->self = p_rid;
}

void RendererSceneCull::_instance_update_mesh_instance(Instance *p_instance) const {
	bool needs_instance = RSG::mesh_storage->mesh_needs_instance(p_instance->base, p_instance->skeleton.is_valid());
	if (needs_instance != p_instance->mesh_instance.is_valid()) {
		if (needs_instance) {
			p_instance->mesh_instance = RSG::mesh_storage->mesh_instance_create(p_instance->base);

		} else {
			RSG::mesh_storage->mesh_instance_free(p_instance->mesh_instance);
			p_instance->mesh_instance = RID();
		}

		InstanceGeometryData *geom = static_cast<InstanceGeometryData *>(p_instance->base_data);
		geom->geometry_instance->set_mesh_instance(p_instance->mesh_instance);

		if (p_instance->scenario && p_instance->array_index >= 0) {
			InstanceData &idata = p_instance->scenario->instance_data[p_instance->array_index];
			if (p_instance->mesh_instance.is_valid()) {
				idata.flags |= InstanceData::FLAG_USES_MESH_INSTANCE;
			} else {
				idata.flags &= ~InstanceData::FLAG_USES_MESH_INSTANCE;
			}
		}
	}

	if (p_instance->mesh_instance.is_valid()) {
		RSG::mesh_storage->mesh_instance_set_skeleton(p_instance->mesh_instance, p_instance->skeleton);
	}
}

enum class InstanceGIChange {
	SURFACE,
	VISIBILITY,
	SCENARIO,
	TRANSFORM,
	PARAMETERS,
};

// Changes to culling or surface membership can affect clean bricks even if
// the OR of all layer masks in the region stays the same.
static void invalidate_voxel_region(const RendererSceneCull::Instance *p_instance) {
	if (p_instance->scenario && p_instance->scenario->self == RendererUtilities::voxel_scenario) {
		RendererUtilities::bump_voxel_mutation_epoch();
	}
}

static void invalidate_instance_gi(const RendererSceneCull::Instance *p_instance, InstanceGIChange p_change, RID p_new_scenario = RID()) {
	if (!p_instance->visible && p_change != InstanceGIChange::VISIBILITY) {
		return;
	}
	const bool geometry = (1u << p_instance->base_type) & RSE::INSTANCE_GEOMETRY_MASK;
	bool affects_rsm = !geometry || (p_instance->skeleton.is_null() && p_instance->cast_shadows != RSE::SHADOW_CASTING_SETTING_OFF);
	bool affects_voxel = true;
	if (geometry && p_change != InstanceGIChange::SURFACE && p_instance->base_data) {
		const auto *geom = static_cast<const RendererSceneCull::InstanceGeometryData *>(p_instance->base_data);
		affects_rsm = affects_rsm && geom->geometry_instance && geom->geometry_instance->may_contribute_to_rsm();
		affects_voxel = p_instance->cast_shadows != RSE::SHADOW_CASTING_SETTING_SHADOWS_ONLY && geom->geometry_instance && geom->geometry_instance->may_contribute_to_voxel();

		const RID scenario = RendererUtilities::voxel_scenario;
		const AABB &bounds = RendererUtilities::voxel_bounds;
		const AABB &old = p_instance->transformed_aabb;
		if (affects_voxel && scenario.is_valid() && bounds.has_volume() && bounds.is_finite() &&
				!p_instance->update_aabb && p_instance->aabb.has_surface() && old.has_surface() && old.is_finite()) {
			// Scenario changes can remove a contributor or add it to the active grid.
			affects_voxel = (p_instance->scenario && p_instance->scenario->self == scenario) || p_new_scenario == scenario;
			if (affects_voxel) {
				// The setter has assigned the new transform, but culling still holds the last flushed AABB.
				const AABB next = p_instance->transform.xform(p_instance->aabb);
				affects_voxel = !next.is_finite() || bounds.intersects_inclusive(old) || bounds.intersects_inclusive(next);
				if (affects_voxel && p_change == InstanceGIChange::TRANSFORM && next.is_finite() && next.has_surface() &&
						bounds.size == Vector3(32, 16, 32) && p_instance->visibility_dependencies.is_empty() &&
						!RendererUtilities::voxel_all_dirty.load(std::memory_order_acquire)) {
					// A merged in-flight grid has a different extent and must invalidate the whole capture.
					RendererUtilities::bump_voxel_dirty_aabb(old, next);
					affects_voxel = false;
				}
			}
		}
	}
	// A visibility parent can hide children even when it is outside the volume.
	if (!affects_voxel && !p_instance->visibility_dependencies.is_empty()) {
		invalidate_voxel_region(p_instance);
	}
	RendererUtilities::bump_gi_scene_mutation_epoch(affects_rsm, affects_voxel);
}

void RendererSceneCull::instance_set_base(RID p_instance, RID p_base) {
	Instance *instance = instance_owner.get_or_null(p_instance);
	ERR_FAIL_NULL(instance);
	instance->native_scene_committed = false;
	instance->scene_query_committed = false;

	Scenario *scenario = instance->scenario;
	if (scenario != nullptr && instance->base != p_base) {
		invalidate_instance_gi(instance, InstanceGIChange::SURFACE);
		if (instance->cast_shadows != RSE::SHADOW_CASTING_SETTING_OFF) {
			instance->invalidate_shadow_caster();
		}
	}

	if (instance->base_type != RSE::INSTANCE_NONE) {
		//free anything related to that base

		if (scenario && instance->indexer_id.is_valid()) {
			_unpair_instance(instance);
		}

		if (instance->mesh_instance.is_valid()) {
			RSG::mesh_storage->mesh_instance_free(instance->mesh_instance);
			instance->mesh_instance = RID();
			// no need to set instance data flag here, as it was freed above
		}

		switch (instance->base_type) {
			case RSE::INSTANCE_MESH:
			case RSE::INSTANCE_MULTIMESH:
			case RSE::INSTANCE_PARTICLES: {
				InstanceGeometryData *geom = static_cast<InstanceGeometryData *>(instance->base_data);
				scene_render->geometry_instance_free(geom->geometry_instance);
			} break;
			case RSE::INSTANCE_LIGHT: {
				InstanceLightData *light = static_cast<InstanceLightData *>(instance->base_data);

				if (scenario && instance->visible && RSG::light_storage->light_get_type(instance->base) != RSE::LIGHT_DIRECTIONAL && light->bake_mode == RSE::LIGHT_BAKE_DYNAMIC) {
					scenario->dynamic_lights.erase(light->instance);
				}

#ifdef DEBUG_ENABLED
				if (light->geometries.size()) {
					ERR_PRINT("BUG, indexing did not unpair geometries from light.");
				}
#endif
				if (scenario && light->D) {
					scenario->directional_lights.erase(light->D);
					light->D = nullptr;
				}
				RSG::light_storage->light_instance_free(light->instance);
			} break;
			case RSE::INSTANCE_PARTICLES_COLLISION: {
				InstanceParticlesCollisionData *collision = static_cast<InstanceParticlesCollisionData *>(instance->base_data);
				RSG::utilities->free(collision->instance);
			} break;
			case RSE::INSTANCE_FOG_VOLUME: {
				InstanceFogVolumeData *volume = static_cast<InstanceFogVolumeData *>(instance->base_data);
				scene_render->free(volume->instance);
			} break;
			case RSE::INSTANCE_VISIBLITY_NOTIFIER: {
				//none
			} break;
			case RSE::INSTANCE_REFLECTION_PROBE: {
				InstanceReflectionProbeData *reflection_probe = static_cast<InstanceReflectionProbeData *>(instance->base_data);
				RSG::light_storage->reflection_probe_instance_free(reflection_probe->instance);
				if (reflection_probe->update_list.in_list()) {
					reflection_probe_render_list.remove(&reflection_probe->update_list);
				}
			} break;
			case RSE::INSTANCE_DECAL: {
				InstanceDecalData *decal = static_cast<InstanceDecalData *>(instance->base_data);
				RSG::texture_storage->decal_instance_free(decal->instance);

			} break;
			case RSE::INSTANCE_LIGHTMAP: {
				InstanceLightmapData *lightmap_data = static_cast<InstanceLightmapData *>(instance->base_data);
				//erase dependencies, since no longer a lightmap
				while (lightmap_data->users.begin()) {
					instance_geometry_set_lightmap((*lightmap_data->users.begin())->self, RID(), Rect2(), 0);
				}
				RSG::light_storage->lightmap_instance_free(lightmap_data->instance);
			} break;
			case RSE::INSTANCE_VOXEL_GI: {
				InstanceVoxelGIData *voxel_gi = static_cast<InstanceVoxelGIData *>(instance->base_data);
#ifdef DEBUG_ENABLED
				if (voxel_gi->geometries.size()) {
					ERR_PRINT("BUG, indexing did not unpair geometries from VoxelGI.");
				}
#endif
#ifdef DEBUG_ENABLED
				if (voxel_gi->lights.size()) {
					ERR_PRINT("BUG, indexing did not unpair lights from VoxelGI.");
				}
#endif
				if (voxel_gi->update_element.in_list()) {
					voxel_gi_update_list.remove(&voxel_gi->update_element);
				}

				scene_render->free(voxel_gi->probe_instance);

			} break;
			case RSE::INSTANCE_OCCLUDER: {
				if (scenario && instance->visible) {
					RendererSceneOcclusionCull::get_singleton()->scenario_remove_instance(instance->scenario->self, p_instance);
				}
			} break;
			default: {
			}
		}

		if (instance->base_data) {
			memdelete(instance->base_data);
			instance->base_data = nullptr;
		}

		instance->materials.clear();
	}

	instance->base_type = RSE::INSTANCE_NONE;
	instance->base = RID();

	if (p_base.is_valid()) {
		instance->base_type = RSG::utilities->get_base_type(p_base);

		// fix up a specific malfunctioning case before the switch, so it can be handled
		if (instance->base_type == RSE::INSTANCE_NONE && RendererSceneOcclusionCull::get_singleton()->is_occluder(p_base)) {
			instance->base_type = RSE::INSTANCE_OCCLUDER;
		}

		switch (instance->base_type) {
			case RSE::INSTANCE_NONE: {
				ERR_PRINT_ONCE("unimplemented base type encountered in renderer scene cull");
				return;
			}
			case RSE::INSTANCE_LIGHT: {
				InstanceLightData *light = memnew(InstanceLightData);

				if (scenario && RSG::light_storage->light_get_type(p_base) == RSE::LIGHT_DIRECTIONAL) {
					light->D = scenario->directional_lights.push_back(instance);
				}

				light->instance = RSG::light_storage->light_instance_create(p_base);

				instance->base_data = light;
			} break;
			case RSE::INSTANCE_MESH:
			case RSE::INSTANCE_MULTIMESH:
			case RSE::INSTANCE_PARTICLES: {
				InstanceGeometryData *geom = memnew(InstanceGeometryData);
				instance->base_data = geom;
				geom->geometry_instance = scene_render->geometry_instance_create(p_base);

				ERR_FAIL_NULL(geom->geometry_instance);

				geom->geometry_instance->set_native_scene_instance(instance->self);
				geom->geometry_instance->set_skeleton(instance->skeleton);
				geom->geometry_instance->set_material_override(instance->material_override);
				geom->geometry_instance->set_material_overlay(instance->material_overlay);
				geom->geometry_instance->set_surface_materials(instance->materials);
				geom->geometry_instance->set_transform(instance->transform, instance->aabb, instance->transformed_aabb);
				geom->geometry_instance->set_layer_mask(instance->layer_mask);
				geom->geometry_instance->set_pivot_data(instance->sorting_offset, instance->use_aabb_center);
				geom->geometry_instance->set_lod_bias(instance->lod_bias);
				geom->geometry_instance->set_transparency(instance->transparency);
				geom->geometry_instance->set_use_baked_light(instance->baked_light);
				geom->geometry_instance->set_use_dynamic_gi(instance->dynamic_gi);
				geom->geometry_instance->set_use_lightmap(RID(), instance->lightmap_uv_scale, instance->lightmap_slice_index);
				geom->geometry_instance->set_instance_shader_uniforms_offset(instance->instance_uniforms.location());
				geom->geometry_instance->set_cast_double_sided_shadows(instance->cast_shadows == RSE::SHADOW_CASTING_SETTING_DOUBLE_SIDED);
				if (instance->lightmap_sh.size() == 9) {
					geom->geometry_instance->set_lightmap_capture(instance->lightmap_sh.ptr());
				}

				for (Instance *E : instance->visibility_dependencies) {
					Instance *dep_instance = E;
					ERR_CONTINUE(dep_instance->array_index == -1);
					ERR_CONTINUE(dep_instance->scenario->instance_data[dep_instance->array_index].parent_array_index != -1);
					dep_instance->scenario->instance_data[dep_instance->array_index].parent_array_index = instance->array_index;
				}
			} break;
			case RSE::INSTANCE_PARTICLES_COLLISION: {
				InstanceParticlesCollisionData *collision = memnew(InstanceParticlesCollisionData);
				collision->instance = RSG::particles_storage->particles_collision_instance_create(p_base);
				RSG::particles_storage->particles_collision_instance_set_active(collision->instance, instance->visible);
				instance->base_data = collision;
			} break;
			case RSE::INSTANCE_FOG_VOLUME: {
				InstanceFogVolumeData *volume = memnew(InstanceFogVolumeData);
				volume->instance = scene_render->fog_volume_instance_create(p_base);
				scene_render->fog_volume_instance_set_active(volume->instance, instance->visible);
				instance->base_data = volume;
			} break;
			case RSE::INSTANCE_VISIBLITY_NOTIFIER: {
				InstanceVisibilityNotifierData *vnd = memnew(InstanceVisibilityNotifierData);
				vnd->base = p_base;
				instance->base_data = vnd;
			} break;
			case RSE::INSTANCE_REFLECTION_PROBE: {
				InstanceReflectionProbeData *reflection_probe = memnew(InstanceReflectionProbeData);
				reflection_probe->owner = instance;
				instance->base_data = reflection_probe;

				reflection_probe->instance = RSG::light_storage->reflection_probe_instance_create(p_base);
			} break;
			case RSE::INSTANCE_DECAL: {
				InstanceDecalData *decal = memnew(InstanceDecalData);
				decal->owner = instance;
				instance->base_data = decal;

				decal->instance = RSG::texture_storage->decal_instance_create(p_base);
				RSG::texture_storage->decal_instance_set_sorting_offset(decal->instance, instance->sorting_offset);
			} break;
			case RSE::INSTANCE_LIGHTMAP: {
				InstanceLightmapData *lightmap_data = memnew(InstanceLightmapData);
				instance->base_data = lightmap_data;
				lightmap_data->instance = RSG::light_storage->lightmap_instance_create(p_base);
			} break;
			case RSE::INSTANCE_VOXEL_GI: {
				InstanceVoxelGIData *voxel_gi = memnew(InstanceVoxelGIData);
				instance->base_data = voxel_gi;
				voxel_gi->owner = instance;

				if (scenario && !voxel_gi->update_element.in_list()) {
					voxel_gi_update_list.add(&voxel_gi->update_element);
				}

				voxel_gi->probe_instance = scene_render->voxel_gi_instance_create(p_base);

			} break;
			case RSE::INSTANCE_OCCLUDER: {
				if (scenario) {
					RendererSceneOcclusionCull::get_singleton()->scenario_set_instance(scenario->self, p_instance, p_base, instance->transform, instance->visible);
				}
			} break;
			default: {
			}
		}

		instance->base = p_base;

		if (instance->base_type == RSE::INSTANCE_MESH) {
			_instance_update_mesh_instance(instance);
		}

		//forcefully update the dependency now, so if for some reason it gets removed, we can immediately clear it
		RSG::utilities->base_update_dependency(p_base, &instance->dependency_tracker);
	}

	_instance_queue_update(instance, true, true);
}

void RendererSceneCull::instance_set_scenario(RID p_instance, RID p_scenario) {
	Instance *instance = instance_owner.get_or_null(p_instance);
	ERR_FAIL_NULL(instance);
	instance->native_scene_committed = false;
	instance->scene_query_committed = false;

	if ((instance->scenario != nullptr || p_scenario.is_valid()) &&
			((1u << instance->base_type) & (RSE::INSTANCE_GEOMETRY_MASK | (1u << RSE::INSTANCE_LIGHT)))) {
		invalidate_instance_gi(instance, InstanceGIChange::SCENARIO, p_scenario);
		instance->invalidate_shadow_caster();
	}

	if (instance->scenario) {
		instance->scenario->instances.remove(&instance->scenario_item);

		if (instance->indexer_id.is_valid()) {
			_unpair_instance(instance);
		}

		switch (instance->base_type) {
			case RSE::INSTANCE_LIGHT: {
				InstanceLightData *light = static_cast<InstanceLightData *>(instance->base_data);
				if (instance->visible && RSG::light_storage->light_get_type(instance->base) != RSE::LIGHT_DIRECTIONAL && light->bake_mode == RSE::LIGHT_BAKE_DYNAMIC) {
					instance->scenario->dynamic_lights.erase(light->instance);
				}

#ifdef DEBUG_ENABLED
				if (light->geometries.size()) {
					ERR_PRINT("BUG, indexing did not unpair geometries from light.");
				}
#endif
				if (light->D) {
					instance->scenario->directional_lights.erase(light->D);
					light->D = nullptr;
				}
			} break;
			case RSE::INSTANCE_REFLECTION_PROBE: {
				InstanceReflectionProbeData *reflection_probe = static_cast<InstanceReflectionProbeData *>(instance->base_data);
				RSG::light_storage->reflection_probe_release_atlas_index(reflection_probe->instance);

			} break;
			case RSE::INSTANCE_PARTICLES_COLLISION: {
				heightfield_particle_colliders_update_list.erase(instance);
			} break;
			case RSE::INSTANCE_VOXEL_GI: {
				InstanceVoxelGIData *voxel_gi = static_cast<InstanceVoxelGIData *>(instance->base_data);

#ifdef DEBUG_ENABLED
				if (voxel_gi->geometries.size()) {
					ERR_PRINT("BUG, indexing did not unpair geometries from VoxelGI.");
				}
#endif
#ifdef DEBUG_ENABLED
				if (voxel_gi->lights.size()) {
					ERR_PRINT("BUG, indexing did not unpair lights from VoxelGI.");
				}
#endif

				if (voxel_gi->update_element.in_list()) {
					voxel_gi_update_list.remove(&voxel_gi->update_element);
				}
			} break;
			case RSE::INSTANCE_OCCLUDER: {
				if (instance->visible) {
					RendererSceneOcclusionCull::get_singleton()->scenario_remove_instance(instance->scenario->self, p_instance);
				}
			} break;
			default: {
			}
		}

		instance->scenario = nullptr;
	}

	if (p_scenario.is_valid()) {
		Scenario *scenario = scenario_owner.get_or_null(p_scenario);
		ERR_FAIL_NULL(scenario);

		instance->scenario = scenario;

		scenario->instances.add(&instance->scenario_item);

		switch (instance->base_type) {
			case RSE::INSTANCE_LIGHT: {
				InstanceLightData *light = static_cast<InstanceLightData *>(instance->base_data);

				if (RSG::light_storage->light_get_type(instance->base) == RSE::LIGHT_DIRECTIONAL) {
					light->D = scenario->directional_lights.push_back(instance);
				}
			} break;
			case RSE::INSTANCE_VOXEL_GI: {
				InstanceVoxelGIData *voxel_gi = static_cast<InstanceVoxelGIData *>(instance->base_data);
				if (!voxel_gi->update_element.in_list()) {
					voxel_gi_update_list.add(&voxel_gi->update_element);
				}
			} break;
			case RSE::INSTANCE_OCCLUDER: {
				RendererSceneOcclusionCull::get_singleton()->scenario_set_instance(scenario->self, p_instance, instance->base, instance->transform, instance->visible);
			} break;
			default: {
			}
		}

		_instance_queue_update(instance, true, true);
	}
}

void RendererSceneCull::instance_set_layer_mask(RID p_instance, uint32_t p_mask) {
	Instance *instance = instance_owner.get_or_null(p_instance);
	ERR_FAIL_NULL(instance);

	if (instance->layer_mask == p_mask) {
		return;
	}

	// Particles and geometries need to be unpaired.
	// Needs to happen before layer mask changes so we can avoid attempting to unpair something that was never paired.
	if (instance->base_type == RSE::INSTANCE_PARTICLES || ((1 << instance->base_type) & RSE::INSTANCE_GEOMETRY_MASK)) {
		_unpair_instance(instance);
		singleton->_instance_queue_update(instance, false, false);
	}

	instance->layer_mask = p_mask;
	if (instance->scenario != nullptr && ((1u << instance->base_type) & (RSE::INSTANCE_GEOMETRY_MASK | (1u << RSE::INSTANCE_LIGHT)))) {
		invalidate_instance_gi(instance, InstanceGIChange::PARAMETERS);
		instance->invalidate_shadow_caster();
	}
	if (instance->scenario && instance->array_index >= 0) {
		instance->scenario->instance_data[instance->array_index].layer_mask = p_mask;
	}

	if ((1 << instance->base_type) & RSE::INSTANCE_GEOMETRY_MASK && instance->base_data) {
		InstanceGeometryData *geom = static_cast<InstanceGeometryData *>(instance->base_data);
		ERR_FAIL_NULL(geom->geometry_instance);
		geom->geometry_instance->set_layer_mask(p_mask);

		if (geom->can_cast_shadows) {
			for (HashSet<RendererSceneCull::Instance *>::Iterator I = geom->lights.begin(); I != geom->lights.end(); ++I) {
				InstanceLightData *light = static_cast<InstanceLightData *>((*I)->base_data);
				light->make_shadow_dirty();
			}
		}
	}
}

void RendererSceneCull::instance_set_pivot_data(RID p_instance, float p_sorting_offset, bool p_use_aabb_center) {
	Instance *instance = instance_owner.get_or_null(p_instance);
	ERR_FAIL_NULL(instance);

	if (instance->sorting_offset != p_sorting_offset || instance->use_aabb_center != p_use_aabb_center) {
		instance->invalidate_shadow_caster();
	}
	instance->sorting_offset = p_sorting_offset;
	instance->use_aabb_center = p_use_aabb_center;

	if ((1 << instance->base_type) & RSE::INSTANCE_GEOMETRY_MASK && instance->base_data) {
		InstanceGeometryData *geom = static_cast<InstanceGeometryData *>(instance->base_data);
		ERR_FAIL_NULL(geom->geometry_instance);
		geom->geometry_instance->set_pivot_data(p_sorting_offset, p_use_aabb_center);
	} else if (instance->base_type == RSE::INSTANCE_DECAL && instance->base_data) {
		InstanceDecalData *decal = static_cast<InstanceDecalData *>(instance->base_data);
		RSG::texture_storage->decal_instance_set_sorting_offset(decal->instance, instance->sorting_offset);
	}
}

void RendererSceneCull::instance_geometry_set_transparency(RID p_instance, float p_transparency) {
	Instance *instance = instance_owner.get_or_null(p_instance);
	ERR_FAIL_NULL(instance);

	if (instance->transparency != p_transparency) {
		instance->invalidate_shadow_caster();
	}
	instance->transparency = p_transparency;

	if ((1 << instance->base_type) & RSE::INSTANCE_GEOMETRY_MASK && instance->base_data) {
		InstanceGeometryData *geom = static_cast<InstanceGeometryData *>(instance->base_data);
		ERR_FAIL_NULL(geom->geometry_instance);
		geom->geometry_instance->set_transparency(p_transparency);
	}
}

static bool _instance_affects_gi(const RendererSceneCull::Instance *p_instance, bool p_visibility_change = false) {
	if (!p_instance->scenario || (!p_instance->visible && !p_visibility_change)) {
		return false;
	}
	const RSE::InstanceType type = p_instance->base_type;
	if (!((1u << type) & RSE::INSTANCE_GEOMETRY_MASK)) {
		return type == RSE::INSTANCE_LIGHT || type == RSE::INSTANCE_REFLECTION_PROBE || type == RSE::INSTANCE_VOXEL_GI;
	}
	if (type == RSE::INSTANCE_PARTICLES && RSG::particles_storage->particles_is_external(p_instance->base)) {
		return false;
	}

	if (p_instance->material_overlay.is_valid() && RSG::material_storage->material_affects_gi(p_instance->material_overlay)) {
		return true;
	}
	if (p_instance->material_override.is_valid()) {
		return RSG::material_storage->material_affects_gi(p_instance->material_override);
	}

	// Match the surface selection in _geometry_instance_update, including opaque particle draw passes.
	auto mesh_affects_gi = [&](RID p_mesh) {
		if (p_mesh.is_null()) {
			return true;
		}
		const int count = RSG::mesh_storage->mesh_get_surface_count(p_mesh);
		for (int i = 0; i < count; i++) {
			RID material = type == RSE::INSTANCE_MESH && i < p_instance->materials.size() ? p_instance->materials[i] : RID();
			if (material.is_null()) {
				material = RSG::mesh_storage->mesh_surface_get_material(p_mesh, i);
			}
			if (material.is_null() || RSG::material_storage->material_affects_gi(material)) {
				return true;
			}
		}
		return count <= 0;
	};
	if (type == RSE::INSTANCE_PARTICLES) {
		const int passes = RSG::particles_storage->particles_get_draw_passes(p_instance->base);
		for (int i = 0; i < passes; i++) {
			RID mesh = RSG::particles_storage->particles_get_draw_pass_mesh(p_instance->base, i);
			if (mesh.is_valid() && mesh_affects_gi(mesh)) {
				return true;
			}
		}
		return false;
	}
	return mesh_affects_gi(type == RSE::INSTANCE_MULTIMESH ? RSG::mesh_storage->multimesh_get_mesh(p_instance->base) : p_instance->base);
}

void RendererSceneCull::instance_set_transform(RID p_instance, const Transform3D &p_transform) {
	Instance *instance = instance_owner.get_or_null(p_instance);
	ERR_FAIL_NULL(instance);

	if (instance->transform == p_transform) {
		return; // Must be checked to avoid worst evil.
	}

#ifdef DEBUG_ENABLED

	for (int i = 0; i < 4; i++) {
		const Vector3 &v = i < 3 ? p_transform.basis.rows[i] : p_transform.origin;
		ERR_FAIL_COND(!v.is_finite());
	}

#endif
	instance->scene_query_committed = false;
	instance->transform = p_transform;
	if (_instance_affects_gi(instance)) {
		invalidate_instance_gi(instance, InstanceGIChange::TRANSFORM);
	}
	instance->scene_source_changed();
	if (instance->scenario != nullptr && ((1u << instance->base_type) & (RSE::INSTANCE_GEOMETRY_MASK | (1u << RSE::INSTANCE_LIGHT)))) {
		if (instance->visible) {
			instance->invalidate_shadow_caster();
		}
	}
	_instance_queue_update(instance, true);
}

void RendererSceneCull::instance_attach_object_instance_id(RID p_instance, ObjectID p_id) {
	Instance *instance = instance_owner.get_or_null(p_instance);
	ERR_FAIL_NULL(instance);

	instance->object_id = p_id;
}

void RendererSceneCull::instance_set_blend_shape_weight(RID p_instance, int p_shape, float p_weight) {
	Instance *instance = instance_owner.get_or_null(p_instance);
	ERR_FAIL_NULL(instance);

	if (instance->update_item.in_list()) {
		_update_dirty_instance(instance);
	}

	if (instance->mesh_instance.is_valid()) {
		RSG::mesh_storage->mesh_instance_set_blend_shape_weight(instance->mesh_instance, p_shape, p_weight);
	}

	_instance_queue_update(instance, false, false);
}

void RendererSceneCull::instance_set_surface_override_material(RID p_instance, int p_surface, RID p_material) {
	Instance *instance = instance_owner.get_or_null(p_instance);
	ERR_FAIL_NULL(instance);

	if (instance->base_type == RSE::INSTANCE_MESH) {
		//may not have been updated yet, may also have not been set yet. When updated will be correcte, worst case
		instance->materials.resize(MAX(p_surface + 1, RSG::mesh_storage->mesh_get_surface_count(instance->base)));
	}

	ERR_FAIL_INDEX(p_surface, instance->materials.size());

	if (instance->materials[p_surface] != p_material) {
		invalidate_instance_gi(instance, InstanceGIChange::SURFACE);
		instance->invalidate_shadow_caster();
	}
	instance->materials.write[p_surface] = p_material;

	_instance_queue_update(instance, false, true);
}

void RendererSceneCull::instance_set_visible(RID p_instance, bool p_visible) {
	Instance *instance = instance_owner.get_or_null(p_instance);
	ERR_FAIL_NULL(instance);

	if (instance->visible == p_visible) {
		return;
	}

	instance->visible = p_visible;
	// Both hiding and revealing a contributor invalidate the captured scene.
	if (_instance_affects_gi(instance, true)) {
		invalidate_instance_gi(instance, InstanceGIChange::VISIBILITY);
	}
	if (instance->scenario != nullptr && ((1u << instance->base_type) & (RSE::INSTANCE_GEOMETRY_MASK | (1u << RSE::INSTANCE_LIGHT)))) {
		instance->invalidate_shadow_caster();
	}

	if (p_visible) {
		if (instance->scenario != nullptr) {
			_instance_queue_update(instance, true, false);
		}
	} else if (instance->indexer_id.is_valid()) {
		_unpair_instance(instance);
	}

	if (instance->base_type == RSE::INSTANCE_LIGHT) {
		InstanceLightData *light = static_cast<InstanceLightData *>(instance->base_data);
		if (instance->scenario && RSG::light_storage->light_get_type(instance->base) != RSE::LIGHT_DIRECTIONAL && light->bake_mode == RSE::LIGHT_BAKE_DYNAMIC) {
			if (p_visible) {
				instance->scenario->dynamic_lights.push_back(light->instance);
			} else {
				instance->scenario->dynamic_lights.erase(light->instance);
			}
		}
	}

	if (instance->base_type == RSE::INSTANCE_PARTICLES_COLLISION) {
		InstanceParticlesCollisionData *collision = static_cast<InstanceParticlesCollisionData *>(instance->base_data);
		RSG::particles_storage->particles_collision_instance_set_active(collision->instance, p_visible);
	}

	if (instance->base_type == RSE::INSTANCE_FOG_VOLUME) {
		InstanceFogVolumeData *volume = static_cast<InstanceFogVolumeData *>(instance->base_data);
		scene_render->fog_volume_instance_set_active(volume->instance, p_visible);
	}

	if (instance->base_type == RSE::INSTANCE_OCCLUDER) {
		if (instance->scenario) {
			RendererSceneOcclusionCull::get_singleton()->scenario_set_instance(instance->scenario->self, p_instance, instance->base, instance->transform, p_visible);
		}
	}
}

void RendererSceneCull::instance_teleport(RID p_instance) {
	Instance *instance = instance_owner.get_or_null(p_instance);
	ERR_FAIL_NULL(instance);
	instance->teleported = true;
}

void RendererSceneCull::instance_set_custom_aabb(RID p_instance, AABB p_aabb) {
	Instance *instance = instance_owner.get_or_null(p_instance);
	ERR_FAIL_NULL(instance);
	instance->scene_query_committed = false;

	if ((instance->custom_aabb ? *instance->custom_aabb : AABB()) != p_aabb) {
		invalidate_voxel_region(instance);
		instance->invalidate_shadow_caster();
	}
	if (p_aabb != AABB()) {
		// Set custom AABB
		if (instance->custom_aabb == nullptr) {
			instance->custom_aabb = memnew(AABB);
		}
		*instance->custom_aabb = p_aabb;

	} else {
		// Clear custom AABB
		if (instance->custom_aabb != nullptr) {
			memdelete(instance->custom_aabb);
			instance->custom_aabb = nullptr;
		}
	}

	if (instance->scenario) {
		_instance_queue_update(instance, true, false);
	}
}

void RendererSceneCull::instance_attach_skeleton(RID p_instance, RID p_skeleton) {
	Instance *instance = instance_owner.get_or_null(p_instance);
	ERR_FAIL_NULL(instance);

	if (instance->skeleton == p_skeleton) {
		return;
	}

	invalidate_voxel_region(instance);
	instance->invalidate_shadow_caster();
	instance->skeleton = p_skeleton;

	if (p_skeleton.is_valid()) {
		//update the dependency now, so if cleared, we remove it
		RSG::mesh_storage->skeleton_update_dependency(p_skeleton, &instance->dependency_tracker);
	}

	_instance_queue_update(instance, true, true);

	if ((1 << instance->base_type) & RSE::INSTANCE_GEOMETRY_MASK && instance->base_data) {
		_instance_update_mesh_instance(instance);

		InstanceGeometryData *geom = static_cast<InstanceGeometryData *>(instance->base_data);
		ERR_FAIL_NULL(geom->geometry_instance);
		geom->geometry_instance->set_skeleton(p_skeleton);
	}
}

void RendererSceneCull::instance_set_extra_visibility_margin(RID p_instance, real_t p_margin) {
	Instance *instance = instance_owner.get_or_null(p_instance);
	ERR_FAIL_NULL(instance);

	if (instance->extra_margin != p_margin) {
		invalidate_voxel_region(instance);
		instance->invalidate_shadow_caster();
	}
	instance->extra_margin = p_margin;
	_instance_queue_update(instance, true, false);
}

void RendererSceneCull::instance_set_ignore_culling(RID p_instance, bool p_enabled) {
	Instance *instance = instance_owner.get_or_null(p_instance);
	ERR_FAIL_NULL(instance);
	if (instance->ignore_all_culling != p_enabled) {
		instance->invalidate_shadow_caster();
	}
	instance->ignore_all_culling = p_enabled;

	if (instance->scenario && instance->array_index >= 0) {
		InstanceData &idata = instance->scenario->instance_data[instance->array_index];
		if (instance->ignore_all_culling) {
			idata.flags |= InstanceData::FLAG_IGNORE_ALL_CULLING;
		} else {
			idata.flags &= ~InstanceData::FLAG_IGNORE_ALL_CULLING;
		}
	}
}

// Called synchronously after scene culling. Include off-camera reflectors in this view's scenario.
void RendererSceneCull::cull_reflection_meshes(RID p_scenario, const AABB &p_bounds, uint32_t p_layers, LocalVector<RenderGeometryInstance *> &r_instances) const {
	Scenario *scenario = scenario_owner.get_or_null(p_scenario);
	auto collect = [&](void *p_data) {
		const Instance *instance = static_cast<Instance *>(p_data);
		if (instance->base_type == RSE::INSTANCE_MESH && instance->visible && (instance->layer_mask & p_layers) &&
				instance->cast_shadows != RSE::SHADOW_CASTING_SETTING_SHADOWS_ONLY) {
			r_instances.push_back(static_cast<InstanceGeometryData *>(instance->base_data)->geometry_instance);
		}
		return false;
	};
	scenario->indexers[Scenario::INDEXER_GEOMETRY].aabb_query(p_bounds, collect);
}

Vector<ObjectID> RendererSceneCull::instances_cull_aabb(const AABB &p_aabb, RID p_scenario) const {
	Vector<ObjectID> instances;
	Scenario *scenario = scenario_owner.get_or_null(p_scenario);
	ERR_FAIL_NULL_V(scenario, instances);

	update_dirty_instances(); // check dirty instances before culling

	struct CullAABB {
		Vector<ObjectID> instances;
		_FORCE_INLINE_ bool operator()(void *p_data) {
			Instance *p_instance = (Instance *)p_data;
			if (!p_instance->object_id.is_null()) {
				instances.push_back(p_instance->object_id);
			}
			return false;
		}
	};

	CullAABB cull_aabb;
	scenario->indexers[Scenario::INDEXER_GEOMETRY].aabb_query(p_aabb, cull_aabb);
	scenario->indexers[Scenario::INDEXER_VOLUMES].aabb_query(p_aabb, cull_aabb);
	scenario->local_fog.aabb_query(p_aabb, cull_aabb);
	return cull_aabb.instances;
}

Vector<ObjectID> RendererSceneCull::instances_cull_ray(const Vector3 &p_from, const Vector3 &p_to, RID p_scenario) const {
	Vector<ObjectID> instances;
	Scenario *scenario = scenario_owner.get_or_null(p_scenario);
	ERR_FAIL_NULL_V(scenario, instances);
	update_dirty_instances(); // check dirty instances before culling

	struct CullRay {
		Vector<ObjectID> instances;
		_FORCE_INLINE_ bool operator()(void *p_data) {
			Instance *p_instance = (Instance *)p_data;
			if (!p_instance->object_id.is_null()) {
				instances.push_back(p_instance->object_id);
			}
			return false;
		}
	};

	CullRay cull_ray;
	scenario->indexers[Scenario::INDEXER_GEOMETRY].ray_query(p_from, p_to, cull_ray);
	scenario->indexers[Scenario::INDEXER_VOLUMES].ray_query(p_from, p_to, cull_ray);
	scenario->local_fog.ray_query(p_from, p_to, cull_ray);
	return cull_ray.instances;
}

Vector<ObjectID> RendererSceneCull::instances_cull_convex(const Vector<Plane> &p_convex, RID p_scenario) const {
	Vector<ObjectID> instances;
	Scenario *scenario = scenario_owner.get_or_null(p_scenario);
	ERR_FAIL_NULL_V(scenario, instances);
	update_dirty_instances(); // check dirty instances before culling

	Vector<Vector3> points = Geometry3D::compute_convex_mesh_points(&p_convex[0], p_convex.size());

	struct CullConvex {
		Vector<ObjectID> instances;
		_FORCE_INLINE_ bool operator()(void *p_data) {
			Instance *p_instance = (Instance *)p_data;
			if (!p_instance->object_id.is_null()) {
				instances.push_back(p_instance->object_id);
			}
			return false;
		}
	};

	CullConvex cull_convex;
	scenario->indexers[Scenario::INDEXER_GEOMETRY].convex_query(p_convex.ptr(), p_convex.size(), points.ptr(), points.size(), cull_convex);
	scenario->indexers[Scenario::INDEXER_VOLUMES].convex_query(p_convex.ptr(), p_convex.size(), points.ptr(), points.size(), cull_convex);
	scenario->local_fog.convex_query(p_convex.ptr(), p_convex.size(), points.ptr(), points.size(), cull_convex);
	return cull_convex.instances;
}

void RendererSceneCull::instance_geometry_set_flag(RID p_instance, RSE::InstanceFlags p_flags, bool p_enabled) {
	Instance *instance = instance_owner.get_or_null(p_instance);
	ERR_FAIL_NULL(instance);

	//ERR_FAIL_COND(((1 << instance->base_type) & RSE::INSTANCE_GEOMETRY_MASK));

	switch (p_flags) {
		case RSE::INSTANCE_FLAG_USE_BAKED_LIGHT: {
			instance->baked_light = p_enabled;

			if (instance->scenario && instance->array_index >= 0) {
				InstanceData &idata = instance->scenario->instance_data[instance->array_index];
				if (instance->baked_light) {
					idata.flags |= InstanceData::FLAG_USES_BAKED_LIGHT;
				} else {
					idata.flags &= ~InstanceData::FLAG_USES_BAKED_LIGHT;
				}
			}

			if ((1 << instance->base_type) & RSE::INSTANCE_GEOMETRY_MASK && instance->base_data) {
				InstanceGeometryData *geom = static_cast<InstanceGeometryData *>(instance->base_data);
				ERR_FAIL_NULL(geom->geometry_instance);
				geom->geometry_instance->set_use_baked_light(p_enabled);
			}

		} break;
		case RSE::INSTANCE_FLAG_USE_DYNAMIC_GI: {
			if (p_enabled == instance->dynamic_gi) {
				//bye, redundant
				return;
			}

			if (instance->indexer_id.is_valid()) {
				_unpair_instance(instance);
				_instance_queue_update(instance, true, true);
			}

			//once out of octree, can be changed
			instance->dynamic_gi = p_enabled;

			if ((1 << instance->base_type) & RSE::INSTANCE_GEOMETRY_MASK && instance->base_data) {
				InstanceGeometryData *geom = static_cast<InstanceGeometryData *>(instance->base_data);
				ERR_FAIL_NULL(geom->geometry_instance);
				geom->geometry_instance->set_use_dynamic_gi(p_enabled);
			}

		} break;
		case RSE::INSTANCE_FLAG_DRAW_NEXT_FRAME_IF_VISIBLE: {
			instance->redraw_if_visible = p_enabled;

			if (instance->scenario && instance->array_index >= 0) {
				InstanceData &idata = instance->scenario->instance_data[instance->array_index];
				if (instance->redraw_if_visible) {
					idata.flags |= InstanceData::FLAG_REDRAW_IF_VISIBLE;
				} else {
					idata.flags &= ~InstanceData::FLAG_REDRAW_IF_VISIBLE;
				}
			}

		} break;
		case RSE::INSTANCE_FLAG_IGNORE_OCCLUSION_CULLING: {
			if (instance->ignore_occlusion_culling != p_enabled) {
				instance->invalidate_shadow_caster();
			}
			instance->ignore_occlusion_culling = p_enabled;

			if (instance->scenario && instance->array_index >= 0) {
				InstanceData &idata = instance->scenario->instance_data[instance->array_index];
				if (instance->ignore_occlusion_culling) {
					idata.flags |= InstanceData::FLAG_IGNORE_OCCLUSION_CULLING;
				} else {
					idata.flags &= ~InstanceData::FLAG_IGNORE_OCCLUSION_CULLING;
				}
			}
		} break;
		default: {
		}
	}
}

void RendererSceneCull::instance_geometry_set_cast_shadows_setting(RID p_instance, RSE::ShadowCastingSetting p_shadow_casting_setting) {
	Instance *instance = instance_owner.get_or_null(p_instance);
	ERR_FAIL_NULL(instance);

	if (instance->cast_shadows != p_shadow_casting_setting) {
		if (instance->cast_shadows == RSE::SHADOW_CASTING_SETTING_SHADOWS_ONLY || p_shadow_casting_setting == RSE::SHADOW_CASTING_SETTING_SHADOWS_ONLY) {
			invalidate_voxel_region(instance);
		}
		if (instance->base_type != RSE::INSTANCE_PARTICLES && instance->skeleton.is_null() && instance->mesh_instance.is_null()) {
			const InstanceGeometryData *geom = ((1u << instance->base_type) & RSE::INSTANCE_GEOMETRY_MASK) ? static_cast<const InstanceGeometryData *>(instance->base_data) : nullptr;
			if (!geom || !geom->geometry_instance || geom->geometry_instance->on_static_shadow_invalidated()) {
				RendererUtilities::bump_static_shadow_mutation_epoch();
			} else {
				RendererUtilities::bump_shadow_mutation_epoch();
			}
		} else {
			RendererUtilities::bump_shadow_mutation_epoch();
		}
	}
	instance->cast_shadows = p_shadow_casting_setting;

	if (instance->scenario && instance->array_index >= 0) {
		InstanceData &idata = instance->scenario->instance_data[instance->array_index];

		if (instance->cast_shadows != RSE::SHADOW_CASTING_SETTING_OFF) {
			idata.flags |= InstanceData::FLAG_CAST_SHADOWS;
		} else {
			idata.flags &= ~InstanceData::FLAG_CAST_SHADOWS;
		}

		if (instance->cast_shadows == RSE::SHADOW_CASTING_SETTING_SHADOWS_ONLY) {
			idata.flags |= InstanceData::FLAG_CAST_SHADOWS_ONLY;
		} else {
			idata.flags &= ~InstanceData::FLAG_CAST_SHADOWS_ONLY;
		}
	}

	if ((1 << instance->base_type) & RSE::INSTANCE_GEOMETRY_MASK && instance->base_data) {
		InstanceGeometryData *geom = static_cast<InstanceGeometryData *>(instance->base_data);
		ERR_FAIL_NULL(geom->geometry_instance);

		geom->geometry_instance->set_cast_double_sided_shadows(instance->cast_shadows == RSE::SHADOW_CASTING_SETTING_DOUBLE_SIDED);
	}

	_instance_queue_update(instance, false, true);
}

void RendererSceneCull::instance_geometry_set_material_override(RID p_instance, RID p_material) {
	Instance *instance = instance_owner.get_or_null(p_instance);
	ERR_FAIL_NULL(instance);

	if (instance->material_override != p_material) {
		invalidate_instance_gi(instance, InstanceGIChange::SURFACE);
		instance->invalidate_shadow_caster();
	}
	instance->material_override = p_material;
	_instance_queue_update(instance, false, true);

	if ((1 << instance->base_type) & RSE::INSTANCE_GEOMETRY_MASK && instance->base_data) {
		InstanceGeometryData *geom = static_cast<InstanceGeometryData *>(instance->base_data);
		ERR_FAIL_NULL(geom->geometry_instance);
		geom->geometry_instance->set_material_override(p_material);
	}
}

void RendererSceneCull::instance_geometry_set_material_overlay(RID p_instance, RID p_material) {
	Instance *instance = instance_owner.get_or_null(p_instance);
	ERR_FAIL_NULL(instance);

	if (instance->scenario && instance->visible && instance->material_overlay != p_material &&
			((instance->material_overlay.is_valid() && RSG::material_storage->material_affects_gi(instance->material_overlay)) ||
					(p_material.is_valid() && RSG::material_storage->material_affects_gi(p_material)))) {
		RendererUtilities::bump_gi_scene_mutation_epoch();
	}
	if (instance->material_overlay != p_material) {
		instance->invalidate_shadow_caster();
	}
	instance->material_overlay = p_material;
	_instance_queue_update(instance, false, true);

	if ((1 << instance->base_type) & RSE::INSTANCE_GEOMETRY_MASK && instance->base_data) {
		InstanceGeometryData *geom = static_cast<InstanceGeometryData *>(instance->base_data);
		ERR_FAIL_NULL(geom->geometry_instance);
		geom->geometry_instance->set_material_overlay(p_material);
	}
}

void RendererSceneCull::instance_geometry_set_visibility_range(RID p_instance, float p_min, float p_max, float p_min_margin, float p_max_margin, RSE::VisibilityRangeFadeMode p_fade_mode) {
	Instance *instance = instance_owner.get_or_null(p_instance);
	ERR_FAIL_NULL(instance);

	if (instance->visibility_range_begin != p_min || instance->visibility_range_end != p_max || instance->visibility_range_begin_margin != p_min_margin || instance->visibility_range_end_margin != p_max_margin || instance->visibility_range_fade_mode != p_fade_mode) {
		invalidate_voxel_region(instance);
		instance->invalidate_shadow_caster();
	}
	instance->visibility_range_begin = p_min;
	instance->visibility_range_end = p_max;
	instance->visibility_range_begin_margin = p_min_margin;
	instance->visibility_range_end_margin = p_max_margin;
	instance->visibility_range_fade_mode = p_fade_mode;

	_update_instance_visibility_dependencies(instance);

	if (instance->scenario && instance->visibility_index != -1) {
		InstanceVisibilityData &vd = instance->scenario->instance_visibility[instance->visibility_index];
		vd.range_begin = instance->visibility_range_begin;
		vd.range_end = instance->visibility_range_end;
		vd.range_begin_margin = instance->visibility_range_begin_margin;
		vd.range_end_margin = instance->visibility_range_end_margin;
		vd.fade_mode = p_fade_mode;
	}
}

void RendererSceneCull::instance_set_visibility_parent(RID p_instance, RID p_parent_instance) {
	Instance *instance = instance_owner.get_or_null(p_instance);
	ERR_FAIL_NULL(instance);

	if ((instance->visibility_parent ? instance->visibility_parent->self : RID()) != p_parent_instance) {
		invalidate_voxel_region(instance);
		instance->invalidate_shadow_caster();
	}
	Instance *old_parent = instance->visibility_parent;
	if (old_parent) {
		old_parent->visibility_dependencies.erase(instance);
		instance->visibility_parent = nullptr;
		_update_instance_visibility_depth(old_parent);
	}

	Instance *parent = instance_owner.get_or_null(p_parent_instance);
	ERR_FAIL_COND(p_parent_instance.is_valid() && !parent);

	if (parent) {
		parent->visibility_dependencies.insert(instance);
		instance->visibility_parent = parent;

		bool cycle_detected = _update_instance_visibility_depth(parent);
		if (cycle_detected) {
			ERR_PRINT("Cycle detected in the visibility dependencies tree. The latest change to visibility_parent will have no effect.");
			parent->visibility_dependencies.erase(instance);
			instance->visibility_parent = nullptr;
		}
	}

	_update_instance_visibility_dependencies(instance);
}

bool RendererSceneCull::_update_instance_visibility_depth(Instance *p_instance) {
	bool cycle_detected = false;
	HashSet<Instance *> traversed_nodes;

	{
		Instance *instance = p_instance;
		while (instance) {
			if (!instance->visibility_dependencies.is_empty()) {
				uint32_t depth = 0;
				for (const Instance *E : instance->visibility_dependencies) {
					depth = MAX(depth, E->visibility_dependencies_depth);
				}
				instance->visibility_dependencies_depth = depth + 1;
			} else {
				instance->visibility_dependencies_depth = 0;
			}

			if (instance->scenario && instance->visibility_index != -1) {
				instance->scenario->instance_visibility.move(instance->visibility_index, instance->visibility_dependencies_depth);
			}

			traversed_nodes.insert(instance);

			instance = instance->visibility_parent;
			if (traversed_nodes.has(instance)) {
				cycle_detected = true;
				break;
			}
		}
	}

	return cycle_detected;
}

void RendererSceneCull::_update_instance_visibility_dependencies(Instance *p_instance) const {
	bool is_geometry_instance = ((1 << p_instance->base_type) & RSE::INSTANCE_GEOMETRY_MASK) && p_instance->base_data;
	bool has_visibility_range = p_instance->visibility_range_begin > 0.0 || p_instance->visibility_range_end > 0.0;
	bool needs_visibility_cull = has_visibility_range && is_geometry_instance && p_instance->array_index != -1;

	if (!needs_visibility_cull && p_instance->visibility_index != -1) {
		p_instance->scenario->instance_visibility.remove_at(p_instance->visibility_index);
		p_instance->visibility_index = -1;
	} else if (needs_visibility_cull && p_instance->visibility_index == -1) {
		InstanceVisibilityData vd;
		vd.instance = p_instance;
		vd.range_begin = p_instance->visibility_range_begin;
		vd.range_end = p_instance->visibility_range_end;
		vd.range_begin_margin = p_instance->visibility_range_begin_margin;
		vd.range_end_margin = p_instance->visibility_range_end_margin;
		vd.position = p_instance->transformed_aabb.get_center();
		vd.array_index = p_instance->array_index;
		vd.fade_mode = p_instance->visibility_range_fade_mode;

		p_instance->scenario->instance_visibility.insert(vd, p_instance->visibility_dependencies_depth);
	}

	if (p_instance->scenario && p_instance->array_index != -1) {
		InstanceData &idata = p_instance->scenario->instance_data[p_instance->array_index];
		idata.visibility_index = p_instance->visibility_index;

		if (is_geometry_instance) {
			if (has_visibility_range && p_instance->visibility_range_fade_mode == RSE::VISIBILITY_RANGE_FADE_SELF) {
				bool begin_enabled = p_instance->visibility_range_begin > 0.0f;
				float begin_min = p_instance->visibility_range_begin - p_instance->visibility_range_begin_margin;
				float begin_max = p_instance->visibility_range_begin + p_instance->visibility_range_begin_margin;
				bool end_enabled = p_instance->visibility_range_end > 0.0f;
				float end_min = p_instance->visibility_range_end - p_instance->visibility_range_end_margin;
				float end_max = p_instance->visibility_range_end + p_instance->visibility_range_end_margin;
				idata.instance_geometry->set_fade_range(begin_enabled, begin_min, begin_max, end_enabled, end_min, end_max);
			} else {
				idata.instance_geometry->set_fade_range(false, 0.0f, 0.0f, false, 0.0f, 0.0f);
			}
		}

		if ((has_visibility_range || p_instance->visibility_parent) && (p_instance->visibility_index == -1 || p_instance->visibility_dependencies_depth == 0)) {
			idata.flags |= InstanceData::FLAG_VISIBILITY_DEPENDENCY_NEEDS_CHECK;
		} else {
			idata.flags &= ~InstanceData::FLAG_VISIBILITY_DEPENDENCY_NEEDS_CHECK;
		}

		if (p_instance->visibility_parent) {
			idata.parent_array_index = p_instance->visibility_parent->array_index;
		} else {
			idata.parent_array_index = -1;
			if (is_geometry_instance) {
				idata.instance_geometry->set_parent_fade_alpha(1.0f);
			}
		}
	}
}

void RendererSceneCull::instance_geometry_set_lightmap(RID p_instance, RID p_lightmap, const Rect2 &p_lightmap_uv_scale, int p_slice_index) {
	Instance *instance = instance_owner.get_or_null(p_instance);
	ERR_FAIL_NULL(instance);

	if (instance->lightmap) {
		InstanceLightmapData *lightmap_data = static_cast<InstanceLightmapData *>(((Instance *)instance->lightmap)->base_data);
		lightmap_data->users.erase(instance);
		instance->lightmap = nullptr;
	}

	Instance *lightmap_instance = instance_owner.get_or_null(p_lightmap);

	instance->lightmap = lightmap_instance;
	instance->lightmap_uv_scale = p_lightmap_uv_scale;
	instance->lightmap_slice_index = p_slice_index;

	RID lightmap_instance_rid;

	if (lightmap_instance) {
		InstanceLightmapData *lightmap_data = static_cast<InstanceLightmapData *>(lightmap_instance->base_data);
		lightmap_data->users.insert(instance);
		lightmap_instance_rid = lightmap_data->instance;
	}

	if ((1 << instance->base_type) & RSE::INSTANCE_GEOMETRY_MASK && instance->base_data) {
		InstanceGeometryData *geom = static_cast<InstanceGeometryData *>(instance->base_data);
		ERR_FAIL_NULL(geom->geometry_instance);
		geom->geometry_instance->set_use_lightmap(lightmap_instance_rid, p_lightmap_uv_scale, p_slice_index);
	}
}

void RendererSceneCull::instance_geometry_set_lod_bias(RID p_instance, float p_lod_bias) {
	Instance *instance = instance_owner.get_or_null(p_instance);
	ERR_FAIL_NULL(instance);

	if (instance->lod_bias != p_lod_bias) {
		instance->invalidate_shadow_caster();
	}
	instance->lod_bias = p_lod_bias;

	if ((1 << instance->base_type) & RSE::INSTANCE_GEOMETRY_MASK && instance->base_data) {
		InstanceGeometryData *geom = static_cast<InstanceGeometryData *>(instance->base_data);
		ERR_FAIL_NULL(geom->geometry_instance);
		geom->geometry_instance->set_lod_bias(p_lod_bias);
	}
}

void RendererSceneCull::instance_geometry_set_shader_parameter(RID p_instance, const StringName &p_parameter, const Variant &p_value) {
	Instance *instance = instance_owner.get_or_null(p_instance);
	ERR_FAIL_NULL(instance);

	if (instance->instance_uniforms.get(p_parameter) != p_value) {
		if (_instance_affects_gi(instance)) {
			invalidate_instance_gi(instance, InstanceGIChange::PARAMETERS);
		}
		instance->invalidate_shadow_caster();
	}
	instance->instance_uniforms.set(instance->self, p_parameter, p_value);
}

Variant RendererSceneCull::instance_geometry_get_shader_parameter(RID p_instance, const StringName &p_parameter) const {
	const Instance *instance = instance_owner.get_or_null(p_instance);
	ERR_FAIL_NULL_V(instance, Variant());

	return instance->instance_uniforms.get(p_parameter);
}

Variant RendererSceneCull::instance_geometry_get_shader_parameter_default_value(RID p_instance, const StringName &p_parameter) const {
	const Instance *instance = instance_owner.get_or_null(p_instance);
	ERR_FAIL_NULL_V(instance, Variant());

	return instance->instance_uniforms.get_default(p_parameter);
}

void RendererSceneCull::mesh_generate_pipelines(RID p_mesh, bool p_background_compilation) {
	scene_render->mesh_generate_pipelines(p_mesh, p_background_compilation);
}

uint32_t RendererSceneCull::get_pipeline_compilations(RSE::PipelineSource p_source) {
	return scene_render->get_pipeline_compilations(p_source);
}

void RendererSceneCull::instance_geometry_get_shader_parameter_list(RID p_instance, List<PropertyInfo> *p_parameters) const {
	ERR_FAIL_NULL(p_parameters);
	const Instance *instance = instance_owner.get_or_null(p_instance);
	ERR_FAIL_NULL(instance);

	update_dirty_instances();

	instance->instance_uniforms.get_property_list(*p_parameters);
}

void RendererSceneCull::_update_instance(Instance *p_instance) const {
	p_instance->version++;

	// When not using interpolation the transform is used straight.
	const Transform3D *instance_xform = &p_instance->transform;

	// Can possibly use the most up to date current transform here when using physics interpolation ...
	// uncomment the next line for this..
	//if (_interpolation_data.interpolation_enabled && p_instance->interpolated) {
	//    instance_xform = &p_instance->transform_curr;
	//}
	// However it does seem that using the interpolated transform (transform) works for keeping AABBs
	// up to date to avoid culling errors.

	if (p_instance->base_type == RSE::INSTANCE_LIGHT) {
		InstanceLightData *light = static_cast<InstanceLightData *>(p_instance->base_data);

		RSG::light_storage->light_instance_set_transform(light->instance, *instance_xform);
		RSG::light_storage->light_instance_set_aabb(light->instance, instance_xform->xform(p_instance->aabb));
		light->make_shadow_dirty();

		RSE::LightBakeMode bake_mode = RSG::light_storage->light_get_bake_mode(p_instance->base);
		if (RSG::light_storage->light_get_type(p_instance->base) != RSE::LIGHT_DIRECTIONAL && bake_mode != light->bake_mode) {
			if (p_instance->visible && p_instance->scenario && light->bake_mode == RSE::LIGHT_BAKE_DYNAMIC) {
				p_instance->scenario->dynamic_lights.erase(light->instance);
			}

			light->bake_mode = bake_mode;

			if (p_instance->visible && p_instance->scenario && light->bake_mode == RSE::LIGHT_BAKE_DYNAMIC) {
				p_instance->scenario->dynamic_lights.push_back(light->instance);
			}
		}

		uint32_t max_sdfgi_cascade = RSG::light_storage->light_get_max_sdfgi_cascade(p_instance->base);
		if (light->max_sdfgi_cascade != max_sdfgi_cascade) {
			light->max_sdfgi_cascade = max_sdfgi_cascade; //should most likely make sdfgi dirty in scenario
		}
		light->cull_mask = RSG::light_storage->light_get_cull_mask(p_instance->base);
	} else if (p_instance->base_type == RSE::INSTANCE_REFLECTION_PROBE) {
		InstanceReflectionProbeData *reflection_probe = static_cast<InstanceReflectionProbeData *>(p_instance->base_data);

		RSG::light_storage->reflection_probe_instance_set_transform(reflection_probe->instance, *instance_xform);

		if (p_instance->scenario && p_instance->array_index >= 0) {
			InstanceData &idata = p_instance->scenario->instance_data[p_instance->array_index];
			idata.flags |= InstanceData::FLAG_REFLECTION_PROBE_DIRTY;
		}
	} else if (p_instance->base_type == RSE::INSTANCE_DECAL) {
		InstanceDecalData *decal = static_cast<InstanceDecalData *>(p_instance->base_data);

		RSG::texture_storage->decal_instance_set_transform(decal->instance, *instance_xform);
		decal->cull_mask = RSG::texture_storage->decal_get_cull_mask(p_instance->base);
	} else if (p_instance->base_type == RSE::INSTANCE_LIGHTMAP) {
		InstanceLightmapData *lightmap = static_cast<InstanceLightmapData *>(p_instance->base_data);

		RSG::light_storage->lightmap_instance_set_transform(lightmap->instance, *instance_xform);
	} else if (p_instance->base_type == RSE::INSTANCE_VOXEL_GI) {
		InstanceVoxelGIData *voxel_gi = static_cast<InstanceVoxelGIData *>(p_instance->base_data);

		scene_render->voxel_gi_instance_set_transform_to_data(voxel_gi->probe_instance, *instance_xform);
	} else if (p_instance->base_type == RSE::INSTANCE_PARTICLES) {
		if (!RSG::particles_storage->particles_is_external(p_instance->base)) {
			RSG::particles_storage->particles_set_emission_transform(p_instance->base, *instance_xform);
		}
	} else if (p_instance->base_type == RSE::INSTANCE_PARTICLES_COLLISION) {
		InstanceParticlesCollisionData *collision = static_cast<InstanceParticlesCollisionData *>(p_instance->base_data);

		//remove materials no longer used and un-own them
		if (RSG::particles_storage->particles_collision_is_heightfield(p_instance->base)) {
			heightfield_particle_colliders_update_list.insert(p_instance);
		}
		RSG::particles_storage->particles_collision_instance_set_transform(collision->instance, *instance_xform);
		collision->cull_mask = RSG::particles_storage->particles_collision_get_cull_mask(p_instance->base);
	} else if (p_instance->base_type == RSE::INSTANCE_FOG_VOLUME) {
		InstanceFogVolumeData *volume = static_cast<InstanceFogVolumeData *>(p_instance->base_data);
		scene_render->fog_volume_instance_set_transform(volume->instance, *instance_xform);
	} else if (p_instance->base_type == RSE::INSTANCE_OCCLUDER) {
		if (p_instance->scenario) {
			RendererSceneOcclusionCull::get_singleton()->scenario_set_instance(p_instance->scenario->self, p_instance->self, p_instance->base, *instance_xform, p_instance->visible);
		}
	} else if (p_instance->base_type == RSE::INSTANCE_NONE) {
		return;
	}

	if (!p_instance->aabb.has_surface()) {
		return;
	}

	if (p_instance->base_type == RSE::INSTANCE_LIGHTMAP) {
		//if this moved, update the captured objects
		InstanceLightmapData *lightmap_data = static_cast<InstanceLightmapData *>(p_instance->base_data);
		//erase dependencies, since no longer a lightmap

		for (Instance *E : lightmap_data->geometries) {
			Instance *geom = E;
			_instance_queue_update(geom, true, false);
		}
	}

	AABB new_aabb;
	new_aabb = instance_xform->xform(p_instance->aabb);
	p_instance->transformed_aabb = new_aabb;

	if ((1 << p_instance->base_type) & RSE::INSTANCE_GEOMETRY_MASK) {
		InstanceGeometryData *geom = static_cast<InstanceGeometryData *>(p_instance->base_data);
		//make sure lights are updated if it casts shadow

		if (geom->can_cast_shadows) {
			for (const Instance *E : geom->lights) {
				InstanceLightData *light = static_cast<InstanceLightData *>(E->base_data);
				light->make_shadow_dirty();
			}
		}

		if (!p_instance->lightmap && geom->lightmap_captures.size()) {
			//affected by lightmap captures, must update capture info!
			_update_instance_lightmap_captures(p_instance);
		} else {
			if (!p_instance->lightmap_sh.is_empty()) {
				p_instance->lightmap_sh.clear(); //don't need SH
				p_instance->lightmap_target_sh.clear(); //don't need SH
				ERR_FAIL_NULL(geom->geometry_instance);
				geom->geometry_instance->set_lightmap_capture(nullptr);
			}
		}

		ERR_FAIL_NULL(geom->geometry_instance);

		geom->geometry_instance->set_transform(*instance_xform, p_instance->aabb, p_instance->transformed_aabb);
		if (p_instance->teleported) {
			geom->geometry_instance->reset_motion_vectors();
		}
	}

	// note: we had to remove is equal approx check here, it meant that det == 0.000004 won't work, which is the case for some of our scenes.
	if (p_instance->scenario == nullptr || !p_instance->visible || instance_xform->basis.determinant() == 0) {
		p_instance->prev_transformed_aabb = p_instance->transformed_aabb;
		return;
	}

	//quantize to improve moving object performance
	AABB bvh_aabb = p_instance->transformed_aabb;

	if (p_instance->indexer_id.is_valid() && bvh_aabb != p_instance->prev_transformed_aabb) {
		//assume motion, see if bounds need to be quantized
		AABB motion_aabb = bvh_aabb.merge(p_instance->prev_transformed_aabb);
		float motion_longest_axis = motion_aabb.get_longest_axis_size();
		float longest_axis = p_instance->transformed_aabb.get_longest_axis_size();

		if (motion_longest_axis < longest_axis * 2) {
			//moved but not a lot, use motion aabb quantizing
			float quantize_size = Math::pow(2.0, Math::ceil(Math::log(motion_longest_axis) / Math::log(2.0))) * 0.5; //one fifth
			bvh_aabb.quantize(quantize_size);
		}
	}

	if (p_instance->base_type == RSE::INSTANCE_FOG_VOLUME && RSG::fog->fog_volume_is_local(p_instance->base)) {
		auto &tree = p_instance->scenario->local_fog;
		if (p_instance->indexer_id.is_valid()) {
			tree.update(p_instance->indexer_id, bvh_aabb);
		} else {
			p_instance->indexer_id = tree.insert(bvh_aabb, p_instance);
		}
		p_instance->prev_transformed_aabb = p_instance->transformed_aabb;
		return;
	}

	if (!p_instance->indexer_id.is_valid()) {
		if ((1 << p_instance->base_type) & RSE::INSTANCE_GEOMETRY_MASK) {
			p_instance->indexer_id = p_instance->scenario->indexers[Scenario::INDEXER_GEOMETRY].insert(bvh_aabb, p_instance);
		} else {
			p_instance->indexer_id = p_instance->scenario->indexers[Scenario::INDEXER_VOLUMES].insert(bvh_aabb, p_instance);
		}

		p_instance->array_index = p_instance->scenario->instance_data.size();
		InstanceData idata;
		idata.instance = p_instance;
		idata.layer_mask = p_instance->layer_mask;
		idata.flags = p_instance->base_type; //changing it means de-indexing, so this never needs to be changed later
		idata.base_rid = p_instance->base;
		idata.parent_array_index = p_instance->visibility_parent ? p_instance->visibility_parent->array_index : -1;
		idata.visibility_index = p_instance->visibility_index;
		idata.occlusion_timeout = 0;

		for (Instance *E : p_instance->visibility_dependencies) {
			Instance *dep_instance = E;
			if (dep_instance->array_index != -1) {
				dep_instance->scenario->instance_data[dep_instance->array_index].parent_array_index = p_instance->array_index;
			}
		}

		switch (p_instance->base_type) {
			case RSE::INSTANCE_MESH:
			case RSE::INSTANCE_MULTIMESH:
			case RSE::INSTANCE_PARTICLES: {
				InstanceGeometryData *geom = static_cast<InstanceGeometryData *>(p_instance->base_data);
				idata.instance_geometry = geom->geometry_instance;
			} break;
			case RSE::INSTANCE_LIGHT: {
				InstanceLightData *light_data = static_cast<InstanceLightData *>(p_instance->base_data);
				idata.instance_data_rid = light_data->instance.get_id();
				light_data->uses_projector = RSG::light_storage->light_has_projector(p_instance->base);
				light_data->uses_softshadow = RSG::light_storage->light_get_type(p_instance->base) == RSE::LIGHT_AREA || RSG::light_storage->light_get_param(p_instance->base, RSE::LIGHT_PARAM_SIZE) > CMP_EPSILON;
			} break;
			case RSE::INSTANCE_REFLECTION_PROBE: {
				idata.instance_data_rid = static_cast<InstanceReflectionProbeData *>(p_instance->base_data)->instance.get_id();
			} break;
			case RSE::INSTANCE_DECAL: {
				idata.instance_data_rid = static_cast<InstanceDecalData *>(p_instance->base_data)->instance.get_id();
			} break;
			case RSE::INSTANCE_LIGHTMAP: {
				idata.instance_data_rid = static_cast<InstanceLightmapData *>(p_instance->base_data)->instance.get_id();
			} break;
			case RSE::INSTANCE_VOXEL_GI: {
				idata.instance_data_rid = static_cast<InstanceVoxelGIData *>(p_instance->base_data)->probe_instance.get_id();
			} break;
			case RSE::INSTANCE_FOG_VOLUME: {
				idata.instance_data_rid = static_cast<InstanceFogVolumeData *>(p_instance->base_data)->instance.get_id();
			} break;
			case RSE::INSTANCE_VISIBLITY_NOTIFIER: {
				idata.visibility_notifier = static_cast<InstanceVisibilityNotifierData *>(p_instance->base_data);
			} break;
			default: {
			}
		}

		if (p_instance->base_type == RSE::INSTANCE_REFLECTION_PROBE) {
			//always dirty when added
			idata.flags |= InstanceData::FLAG_REFLECTION_PROBE_DIRTY;
		}
		if (p_instance->cast_shadows != RSE::SHADOW_CASTING_SETTING_OFF) {
			idata.flags |= InstanceData::FLAG_CAST_SHADOWS;
		}
		if (p_instance->cast_shadows == RSE::SHADOW_CASTING_SETTING_SHADOWS_ONLY) {
			idata.flags |= InstanceData::FLAG_CAST_SHADOWS_ONLY;
		}
		if (p_instance->redraw_if_visible) {
			idata.flags |= InstanceData::FLAG_REDRAW_IF_VISIBLE;
		}
		// dirty flags should not be set here, since no pairing has happened
		if (p_instance->baked_light) {
			idata.flags |= InstanceData::FLAG_USES_BAKED_LIGHT;
		}
		if (p_instance->mesh_instance.is_valid()) {
			idata.flags |= InstanceData::FLAG_USES_MESH_INSTANCE;
		}
		if (p_instance->ignore_occlusion_culling) {
			idata.flags |= InstanceData::FLAG_IGNORE_OCCLUSION_CULLING;
		}
		if (p_instance->ignore_all_culling) {
			idata.flags |= InstanceData::FLAG_IGNORE_ALL_CULLING;
		}

		p_instance->scenario->instance_data.push_back(idata);
		p_instance->scenario->instance_aabbs.push_back(InstanceBounds(p_instance->transformed_aabb));
		_update_instance_visibility_dependencies(p_instance);
	} else {
		if ((1 << p_instance->base_type) & RSE::INSTANCE_GEOMETRY_MASK) {
			p_instance->scenario->indexers[Scenario::INDEXER_GEOMETRY].update(p_instance->indexer_id, bvh_aabb);
		} else {
			p_instance->scenario->indexers[Scenario::INDEXER_VOLUMES].update(p_instance->indexer_id, bvh_aabb);
		}
		p_instance->scenario->instance_aabbs[p_instance->array_index] = InstanceBounds(p_instance->transformed_aabb);
	}

	if (p_instance->visibility_index != -1) {
		p_instance->scenario->instance_visibility[p_instance->visibility_index].position = p_instance->transformed_aabb.get_center();
	}

	//move instance and repair
	pair_pass++;

	PairInstances pair;

	pair.instance = p_instance;
	pair.pair_allocator = &pair_allocator;
	pair.pair_pass = pair_pass;
	pair.pair_mask = 0;

	if ((1 << p_instance->base_type) & RSE::INSTANCE_GEOMETRY_MASK) {
		pair.pair_mask |= 1 << RSE::INSTANCE_LIGHT;
		pair.pair_mask |= 1 << RSE::INSTANCE_VOXEL_GI;
		pair.pair_mask |= 1 << RSE::INSTANCE_LIGHTMAP;
		if (p_instance->base_type == RSE::INSTANCE_PARTICLES) {
			pair.pair_mask |= 1 << RSE::INSTANCE_PARTICLES_COLLISION;
		}

		pair.pair_mask |= geometry_instance_pair_mask;

		pair.bvh2 = &p_instance->scenario->indexers[Scenario::INDEXER_VOLUMES];
	} else if (p_instance->base_type == RSE::INSTANCE_LIGHT) {
		pair.pair_mask |= RSE::INSTANCE_GEOMETRY_MASK;
		pair.bvh = &p_instance->scenario->indexers[Scenario::INDEXER_GEOMETRY];

		RSE::LightBakeMode bake_mode = RSG::light_storage->light_get_bake_mode(p_instance->base);
		if (bake_mode == RSE::LIGHT_BAKE_STATIC || bake_mode == RSE::LIGHT_BAKE_DYNAMIC) {
			pair.pair_mask |= (1 << RSE::INSTANCE_VOXEL_GI);
			pair.bvh2 = &p_instance->scenario->indexers[Scenario::INDEXER_VOLUMES];
		}
	} else if (p_instance->base_type == RSE::INSTANCE_LIGHTMAP) {
		pair.pair_mask = RSE::INSTANCE_GEOMETRY_MASK;
		pair.bvh = &p_instance->scenario->indexers[Scenario::INDEXER_GEOMETRY];
	} else if (geometry_instance_pair_mask & (1 << RSE::INSTANCE_REFLECTION_PROBE) && (p_instance->base_type == RSE::INSTANCE_REFLECTION_PROBE)) {
		pair.pair_mask = RSE::INSTANCE_GEOMETRY_MASK;
		pair.bvh = &p_instance->scenario->indexers[Scenario::INDEXER_GEOMETRY];
	} else if (geometry_instance_pair_mask & (1 << RSE::INSTANCE_DECAL) && (p_instance->base_type == RSE::INSTANCE_DECAL)) {
		pair.pair_mask = RSE::INSTANCE_GEOMETRY_MASK;
		pair.bvh = &p_instance->scenario->indexers[Scenario::INDEXER_GEOMETRY];
	} else if (p_instance->base_type == RSE::INSTANCE_PARTICLES_COLLISION) {
		pair.pair_mask = (1 << RSE::INSTANCE_PARTICLES);
		pair.bvh = &p_instance->scenario->indexers[Scenario::INDEXER_GEOMETRY];
	} else if (p_instance->base_type == RSE::INSTANCE_VOXEL_GI) {
		//lights and geometries
		pair.pair_mask = RSE::INSTANCE_GEOMETRY_MASK | (1 << RSE::INSTANCE_LIGHT);
		pair.bvh = &p_instance->scenario->indexers[Scenario::INDEXER_GEOMETRY];
		pair.bvh2 = &p_instance->scenario->indexers[Scenario::INDEXER_VOLUMES];
	}

	pair.pair();

	p_instance->prev_transformed_aabb = p_instance->transformed_aabb;
}

void RendererSceneCull::_unpair_instance(Instance *p_instance) {
	if (!p_instance->indexer_id.is_valid()) {
		return; //nothing to do
	}

	if (p_instance->array_index == -1 && p_instance->base_type == RSE::INSTANCE_FOG_VOLUME) {
		p_instance->scenario->local_fog.remove(p_instance->indexer_id);
		p_instance->indexer_id = DynamicBVH::ID();
		return;
	}

	while (p_instance->pairs.first()) {
		InstancePair *pair = p_instance->pairs.first()->self();
		Instance *other_instance = p_instance == pair->a ? pair->b : pair->a;
		_instance_unpair(p_instance, other_instance);
		pair_allocator.free(pair);
	}

	if ((1 << p_instance->base_type) & RSE::INSTANCE_GEOMETRY_MASK) {
		p_instance->scenario->indexers[Scenario::INDEXER_GEOMETRY].remove(p_instance->indexer_id);
	} else {
		p_instance->scenario->indexers[Scenario::INDEXER_VOLUMES].remove(p_instance->indexer_id);
	}

	p_instance->indexer_id = DynamicBVH::ID();

	//replace this by last
	int32_t swap_with_index = p_instance->scenario->instance_data.size() - 1;
	if (swap_with_index != p_instance->array_index) {
		Instance *swapped_instance = p_instance->scenario->instance_data[swap_with_index].instance;
		swapped_instance->array_index = p_instance->array_index; //swap
		p_instance->scenario->instance_data[p_instance->array_index] = p_instance->scenario->instance_data[swap_with_index];
		p_instance->scenario->instance_aabbs[p_instance->array_index] = p_instance->scenario->instance_aabbs[swap_with_index];

		if (swapped_instance->visibility_index != -1) {
			swapped_instance->scenario->instance_visibility[swapped_instance->visibility_index].array_index = swapped_instance->array_index;
		}

		for (Instance *E : swapped_instance->visibility_dependencies) {
			Instance *dep_instance = E;
			if (dep_instance != p_instance && dep_instance->array_index != -1) {
				dep_instance->scenario->instance_data[dep_instance->array_index].parent_array_index = swapped_instance->array_index;
			}
		}
	}

	// pop last
	p_instance->scenario->instance_data.pop_back();
	p_instance->scenario->instance_aabbs.pop_back();

	//uninitialize
	p_instance->array_index = -1;
	if ((1 << p_instance->base_type) & RSE::INSTANCE_GEOMETRY_MASK) {
		// Clear these now because the InstanceData containing the dirty flags is gone
		InstanceGeometryData *geom = static_cast<InstanceGeometryData *>(p_instance->base_data);
		ERR_FAIL_NULL(geom->geometry_instance);

		geom->geometry_instance->clear_light_instances();
		geom->geometry_instance->pair_reflection_probe_instances(nullptr, 0);
		geom->geometry_instance->pair_decal_instances(nullptr, 0);
		geom->geometry_instance->pair_voxel_gi_instances(nullptr, 0);
	}

	for (Instance *E : p_instance->visibility_dependencies) {
		Instance *dep_instance = E;
		if (dep_instance->array_index != -1) {
			dep_instance->scenario->instance_data[dep_instance->array_index].parent_array_index = -1;
			if ((1 << dep_instance->base_type) & RSE::INSTANCE_GEOMETRY_MASK) {
				dep_instance->scenario->instance_data[dep_instance->array_index].instance_geometry->set_parent_fade_alpha(1.0f);
			}
		}
	}

	_update_instance_visibility_dependencies(p_instance);
}

void RendererSceneCull::_update_instance_aabb(Instance *p_instance) const {
	AABB new_aabb;

	ERR_FAIL_COND(p_instance->base_type != RSE::INSTANCE_NONE && !p_instance->base.is_valid());

	switch (p_instance->base_type) {
		case RSE::INSTANCE_NONE: {
			// do nothing
		} break;
		case RSE::INSTANCE_MESH: {
			if (p_instance->custom_aabb) {
				new_aabb = *p_instance->custom_aabb;
			} else {
				new_aabb = RSG::mesh_storage->mesh_get_aabb(p_instance->base, p_instance->skeleton);
			}

		} break;

		case RSE::INSTANCE_MULTIMESH: {
			if (p_instance->custom_aabb) {
				new_aabb = *p_instance->custom_aabb;
			} else {
				new_aabb = RSG::mesh_storage->multimesh_get_aabb(p_instance->base);
			}

		} break;
		case RSE::INSTANCE_PARTICLES: {
			if (p_instance->custom_aabb) {
				new_aabb = *p_instance->custom_aabb;
			} else {
				new_aabb = RSG::particles_storage->particles_get_aabb(p_instance->base);
			}

		} break;
		case RSE::INSTANCE_PARTICLES_COLLISION: {
			new_aabb = RSG::particles_storage->particles_collision_get_aabb(p_instance->base);

		} break;
		case RSE::INSTANCE_FOG_VOLUME: {
			new_aabb = RSG::fog->fog_volume_get_aabb(p_instance->base);
		} break;
		case RSE::INSTANCE_VISIBLITY_NOTIFIER: {
			new_aabb = RSG::utilities->visibility_notifier_get_aabb(p_instance->base);
		} break;
		case RSE::INSTANCE_LIGHT: {
			new_aabb = RSG::light_storage->light_get_aabb(p_instance->base);

		} break;
		case RSE::INSTANCE_REFLECTION_PROBE: {
			new_aabb = RSG::light_storage->reflection_probe_get_aabb(p_instance->base);

		} break;
		case RSE::INSTANCE_DECAL: {
			new_aabb = RSG::texture_storage->decal_get_aabb(p_instance->base);

		} break;
		case RSE::INSTANCE_VOXEL_GI: {
			new_aabb = RSG::gi->voxel_gi_get_bounds(p_instance->base);

		} break;
		case RSE::INSTANCE_LIGHTMAP: {
			new_aabb = RSG::light_storage->lightmap_get_aabb(p_instance->base);

		} break;
		default: {
		}
	}

	if (p_instance->extra_margin) {
		new_aabb.grow_by(p_instance->extra_margin);
	}

	p_instance->aabb = new_aabb;
}

void RendererSceneCull::_update_instance_lightmap_captures(Instance *p_instance) const {
	bool first_set = p_instance->lightmap_sh.is_empty();
	p_instance->lightmap_sh.resize(9); //using SH
	p_instance->lightmap_target_sh.resize(9); //using SH
	Color *instance_sh = p_instance->lightmap_target_sh.ptrw();
	bool inside = false;
	Color accum_sh[9];
	float accum_blend = 0.0;

	InstanceGeometryData *geom = static_cast<InstanceGeometryData *>(p_instance->base_data);
	// Don't blend if only one lightmap affects the dynamic object.
	// This prevents ambient light from being pure black until the object has fully entered the LightmapGI's AABB.
	const bool use_blending = geom->lightmap_captures.size() >= 2;

	for (Instance *E : geom->lightmap_captures) {
		Instance *lightmap = E;

		bool interior = RSG::light_storage->lightmap_is_interior(lightmap->base);

		if (inside && !interior) {
			continue; //we are inside, ignore exteriors
		}

		Transform3D to_bounds = lightmap->transform.affine_inverse();
		Vector3 center = p_instance->transform.xform(p_instance->aabb.get_center()); //use aabb center

		Vector3 lm_pos = to_bounds.xform(center);

		AABB bounds = RSG::light_storage->lightmap_get_aabb(lightmap->base);

		Color sh[9];
		RSG::light_storage->lightmap_tap_sh_light(lightmap->base, lm_pos, sh);

		//rotate it
		Basis rot = lightmap->transform.basis.orthonormalized();
		for (int i = 0; i < 3; i++) {
			real_t csh[9];
			for (int j = 0; j < 9; j++) {
				csh[j] = sh[j][i];
			}
			rot.rotate_sh(csh);
			for (int j = 0; j < 9; j++) {
				sh[j][i] = csh[j];
			}
		}

		Vector3 inner_pos = ((lm_pos - bounds.position) / bounds.size) * 2.0 - Vector3(1.0, 1.0, 1.0);

		real_t blend = 1.0;
		if (use_blending) {
			blend = MAX(Math::abs(inner_pos.x), MAX(Math::abs(inner_pos.y), Math::abs(inner_pos.z)));
			// Make blend more rounded.
			blend = Math::lerp(inner_pos.length(), blend, blend);
			blend *= blend;
			blend = MAX(0.0, 1.0 - blend);
		}

		if (interior && !inside) {
			//do not blend, just replace
			for (int j = 0; j < 9; j++) {
				accum_sh[j] = sh[j] * blend;
			}
			accum_blend = blend;
			inside = true;
		} else {
			for (int j = 0; j < 9; j++) {
				accum_sh[j] += sh[j] * blend;
			}
			accum_blend += blend;
		}
	}

	if (accum_blend > 0.0) {
		for (int j = 0; j < 9; j++) {
			instance_sh[j] = accum_sh[j] / accum_blend;
			if (first_set) {
				p_instance->lightmap_sh.write[j] = instance_sh[j];
			}
		}
	}

	ERR_FAIL_NULL(geom->geometry_instance);
	geom->geometry_instance->set_lightmap_capture(p_instance->lightmap_sh.ptr());
}

void RendererSceneCull::_light_instance_setup_directional_shadow(int p_shadow_index, Instance *p_instance, const Transform3D p_cam_transform, const Projection &p_cam_projection, bool p_cam_orthogonal, bool p_cam_vaspect, bool p_near_first, const Vector2 *p_receiver_depths) {
	// For later tight culling, the light culler needs to know the details of the directional light.
	light_culler->prepare_directional_light_begin(p_instance, p_shadow_index);
	InstanceLightData *light = static_cast<InstanceLightData *>(p_instance->base_data);

	Transform3D light_transform = p_instance->transform;
	light_transform.orthonormalize(); //scale does not count on lights

	real_t max_distance = p_cam_projection.get_z_far();
	real_t shadow_max = RSG::light_storage->light_get_param(p_instance->base, RSE::LIGHT_PARAM_SHADOW_MAX_DISTANCE);
	if (shadow_max > 0 && !p_cam_orthogonal) { //its impractical (and leads to unwanted behaviors) to set max distance in orthogonal camera
		max_distance = MIN(shadow_max, max_distance);
	}
	max_distance = MAX(max_distance, p_cam_projection.get_z_near() + 0.001);
	real_t min_distance = MIN(p_cam_projection.get_z_near(), max_distance);

	real_t pancake_size = RSG::light_storage->light_get_param(p_instance->base, RSE::LIGHT_PARAM_SHADOW_PANCAKE_SIZE);

	real_t range = max_distance - min_distance;

	int splits = 0;
	switch (RSG::light_storage->light_directional_get_shadow_mode(p_instance->base)) {
		case RSE::LIGHT_DIRECTIONAL_SHADOW_ORTHOGONAL:
			splits = 1;
			break;
		case RSE::LIGHT_DIRECTIONAL_SHADOW_PARALLEL_2_SPLITS:
			splits = 2;
			break;
		case RSE::LIGHT_DIRECTIONAL_SHADOW_PARALLEL_4_SPLITS:
			splits = 4;
			break;
	}

	// Only interior partitions follow the sample distribution. Newly exposed receivers
	// and thin geometry missed by the depth reduction still have full shadow coverage.
	const bool request_distribution = splits == 4 && p_receiver_depths;
	const real_t receiver_near = request_distribution ? MAX(min_distance, p_receiver_depths->x) : min_distance;
	const real_t receiver_far = request_distribution ? MIN(max_distance, p_receiver_depths->y) : max_distance;
	const bool use_distribution = request_distribution && p_receiver_depths->x > 0.0 && receiver_far > receiver_near;
	real_t distances[5];

	distances[0] = min_distance;
	for (int i = 1; i < splits; i++) {
		if (use_distribution) {
			distances[i] = receiver_near * Math::pow(receiver_far / receiver_near, real_t(i) / splits);
		} else if (p_near_first && !p_cam_orthogonal && min_distance > 0.0) {
			// Practical PSSM split: distribute resolution between near detail and far coverage.
			const real_t u = real_t(i) / splits;
			const real_t linear_split = min_distance + range * u;
			const real_t log_split = min_distance * Math::pow(max_distance / min_distance, u);
			distances[i] = Math::lerp(linear_split, log_split, real_t(0.5));
		} else {
			distances[i] = min_distance + RSG::light_storage->light_get_param(p_instance->base, RSE::LightParam(RSE::LIGHT_PARAM_SHADOW_SPLIT_1_OFFSET + i - 1)) * range;
		}
	}

	distances[splits] = max_distance;
	const bool near_first_pair = p_near_first && !p_cam_orthogonal && splits == 2;
	const bool overlap = near_first_pair || RSG::light_storage->light_directional_get_blend_splits(p_instance->base);
	real_t slice_starts[4] = { min_distance };
	for (int i = 1; i < splits; i++) {
		slice_starts[i] = overlap ? distances[i - 1] : distances[i];
		if (overlap && (near_first_pair || use_distribution)) {
			// Unified samples the next map only in the last 10% before the split.
			slice_starts[i] = MAX(slice_starts[i], real_t(0.9) * distances[i]);
		}
	}
	// Project and cull the same receivers, including the transition strip.
	RSG::light_storage->light_instance_set_directional_blend_override(light->instance, near_first_pair);

	const Size2i tile_extent = use_distribution ? RSG::light_storage->get_directional_light_shadow_extent(light->instance) : Size2i();
	const real_t texture_size = use_distribution ? MIN(tile_extent.x, tile_extent.y) : RSG::light_storage->get_directional_light_shadow_size(light->instance);

	cull.shadow_count = p_shadow_index + 1;
	Cull::Shadow &cull_shadow = cull.shadows[p_shadow_index];
	cull_shadow.cascade_count = splits;
	cull_shadow.light_instance = light->instance;
	cull_shadow.caster_mask = RSG::light_storage->light_get_shadow_caster_mask(p_instance->base);
	cull_shadow.ortho_fast_valid = false;
	const Vector3 light_x_vec = light_transform.basis.get_column(Vector3::AXIS_X).normalized();
	const Vector3 light_y_vec = light_transform.basis.get_column(Vector3::AXIS_Y).normalized();
	const Vector3 light_z_vec = light_transform.basis.get_column(Vector3::AXIS_Z).normalized();
	cull_shadow.axis_normals[0] = light_x_vec;
	cull_shadow.axis_normals[1] = -light_x_vec;
	cull_shadow.axis_normals[2] = light_y_vec;
	cull_shadow.axis_normals[3] = -light_y_vec;
	cull_shadow.axis_normals[4] = light_z_vec;
	cull_shadow.axis_normals[5] = -light_z_vec;
	for (int p = 0; p < 6; p++) {
		cull_shadow.axis_signs[p] = PlaneSign(Plane(cull_shadow.axis_normals[p], 0));
	}
	int valid_cascades = 0;

	for (int i = 0; i < splits; i++) {
		RENDER_TIMESTAMP("Cull DirectionalLight3D, Split " + itos(i));

		// setup a camera matrix for that range!
		Projection camera_matrix;

		real_t aspect = p_cam_projection.get_aspect();

		const real_t slice_near = slice_starts[i];
		if (p_cam_orthogonal) {
			Vector2 vp_he = p_cam_projection.get_viewport_half_extents();

			camera_matrix.set_orthogonal(vp_he.y * 2.0, aspect, slice_near, distances[i + 1], false);
		} else {
			real_t fov = p_cam_projection.get_fov(); //this is actually yfov, because set aspect tries to keep it
			camera_matrix.set_perspective(fov, aspect, slice_near, distances[i + 1], true);
		}

		Vector<Plane> receiver_frustum_planes = camera_matrix.get_projection_planes(p_cam_transform);

		//obtain the frustum endpoints
		Vector3 endpoints[8]; // frustum plane endpoints
		bool res = camera_matrix.get_endpoints(p_cam_transform, endpoints);
		ERR_CONTINUE(!res);

		// RenderAngeUnified caches and scrolls the full cascade orthographic volume across frames
		// (and samples cascades omnidirectionally in GI), so casters inside the cascade ortho box
		// must not be culled against a single frame's perspective receiver cone.
		if (!unified_lighting) {
			light_culler->prepare_directional_light_cascade(p_shadow_index, i, receiver_frustum_planes, endpoints);
		}

		// obtain the light frustum ranges (given endpoints)

		Transform3D transform = light_transform; //discard scale and stabilize light

		Vector3 x_vec = transform.basis.get_column(Vector3::AXIS_X).normalized();
		Vector3 y_vec = transform.basis.get_column(Vector3::AXIS_Y).normalized();
		Vector3 z_vec = transform.basis.get_column(Vector3::AXIS_Z).normalized();
		//z_vec points against the camera, like in default opengl

		real_t x_min = 0.f, x_max = 0.f;
		real_t y_min = 0.f, y_max = 0.f;
		real_t z_min = 0.f, z_max = 0.f;

		// FIXME: z_max_cam is defined, computed, but not used below when setting up
		// ortho_camera. Commented out for now to fix warnings but should be investigated.
		real_t x_min_cam = 0.f, x_max_cam = 0.f;
		real_t y_min_cam = 0.f, y_max_cam = 0.f;
		real_t z_min_cam = 0.f;
		//real_t z_max_cam = 0.f;

		//real_t bias_scale = 1.0;
		//real_t aspect_bias_scale = 1.0;

		//used for culling

		for (int j = 0; j < 8; j++) {
			real_t d_x = x_vec.dot(endpoints[j]);
			real_t d_y = y_vec.dot(endpoints[j]);
			real_t d_z = z_vec.dot(endpoints[j]);

			if (j == 0 || d_x < x_min) {
				x_min = d_x;
			}
			if (j == 0 || d_x > x_max) {
				x_max = d_x;
			}

			if (j == 0 || d_y < y_min) {
				y_min = d_y;
			}
			if (j == 0 || d_y > y_max) {
				y_max = d_y;
			}

			if (j == 0 || d_z < z_min) {
				z_min = d_z;
			}
			if (j == 0 || d_z > z_max) {
				z_max = d_z;
			}
		}

		real_t radius = 0;
		real_t soft_shadow_expand = 0;
		real_t fixed_half_span = 0;
		real_t fixed_mid_x = 0;
		real_t fixed_mid_y = 0;
		Vector3 center;

		{
			//camera viewport stuff

			for (int j = 0; j < 8; j++) {
				center += endpoints[j];
			}
			center /= 8.0;

			// Compute bounding-sphere radius in local camera space (rigid camera transform preserves
			// Euclidean distance identically) to avoid world-origin float rounding jitter that
			// breaks bit-exact directional shadow projection equality during camera motion.
			Vector3 local_endpoints[8];
			if (camera_matrix.get_endpoints(Transform3D(), local_endpoints)) {
				Vector3 local_center;
				for (int j = 0; j < 8; j++) {
					local_center += local_endpoints[j];
				}
				local_center /= 8.0;
				for (int j = 0; j < 8; j++) {
					real_t d = local_center.distance_to(local_endpoints[j]);
					if (d > radius) {
						radius = d;
					}
				}
			} else {
				for (int j = 0; j < 8; j++) {
					real_t d = center.distance_to(endpoints[j]);
					if (d > radius) {
						radius = d;
					}
				}
			}

			radius *= texture_size / (texture_size - 2.0); //add a texel by each side

			z_min_cam = z_vec.dot(center) - radius;

			{
				float soft_shadow_angle = RSG::light_storage->light_get_param(p_instance->base, RSE::LIGHT_PARAM_SIZE);

				if (soft_shadow_angle > 0.0) {
					float z_range = 2.0f * float(radius) + float(pancake_size);
					soft_shadow_expand = Math::tan(Math::deg_to_rad(soft_shadow_angle)) * z_range;

					x_max += soft_shadow_expand;
					y_max += soft_shadow_expand;

					x_min -= soft_shadow_expand;
					y_min -= soft_shadow_expand;
				}
			}

			// This trick here is what stabilizes the shadow (make potential jaggies to not move)
			// at the cost of some wasted resolution. Still, the quality increase is very well worth it.
			if (use_distribution) {
				// Keep complete receiver coverage even between asynchronous observations.
				// Quantize the two light-space spans relative to the rotation-invariant
				// sphere, then snap the center to the resulting world texel grid.
				const real_t diameter = (radius + soft_shadow_expand) * 2.0;
				const real_t quantum = diameter / 8.0;
				auto fit_axis = [&](real_t lo, real_t hi, real_t resolution, real_t &r_lo, real_t &r_hi) {
					const real_t span = MIN(diameter, Math::ceil((hi - lo) * resolution / (resolution - 2.0) / quantum) * quantum);
					const real_t mid = Math::snapped((lo + hi) * 0.5, span / resolution);
					r_lo = mid - span * 0.5;
					r_hi = mid + span * 0.5;
				};
				fit_axis(x_min, x_max, tile_extent.x, x_min_cam, x_max_cam);
				fit_axis(y_min, y_max, tile_extent.y, y_min_cam, y_max_cam);
			} else {
				fixed_half_span = radius + soft_shadow_expand;
				const real_t unit = fixed_half_span * 4.0 / texture_size;
				fixed_mid_x = Math::snapped(x_vec.dot(center), unit);
				fixed_mid_y = Math::snapped(y_vec.dot(center), unit);
				x_max_cam = fixed_mid_x + fixed_half_span;
				x_min_cam = fixed_mid_x - fixed_half_span;
				y_max_cam = fixed_mid_y + fixed_half_span;
				y_min_cam = fixed_mid_y - fixed_half_span;
			}
		}

		// Quantize light-space Z bounds to a coarse grid before constructing culling planes so
		// camera translation keeps the ortho depth plane invariant for scrolling shadow caches
		// and octree culling covers the entire rendered cascade volume (including scrolled strips).
		z_max = z_vec.dot(center) + radius + pancake_size;
		{
			const real_t z_quantum = MAX(radius * 0.5, real_t(4.0));
			z_max = Math::ceil(z_max / z_quantum) * z_quantum;
			z_min_cam = Math::floor(z_min_cam / z_quantum) * z_quantum;
		}

		//now that we know all ranges, we can proceed to make the light frustum planes, for culling octree

		// When using fixed texel-snapped ortho cascades (!use_distribution), cull against the exact
		// snapped ortho XY planes so sub-texel camera movement keeps the octree caster set invariant.
		const real_t cull_x_max = use_distribution ? MAX(x_max, x_max_cam) : x_max_cam;
		const real_t cull_x_min = use_distribution ? MIN(x_min, x_min_cam) : x_min_cam;
		const real_t cull_y_max = use_distribution ? MAX(y_max, y_max_cam) : y_max_cam;
		const real_t cull_y_min = use_distribution ? MIN(y_min, y_min_cam) : y_min_cam;
		const real_t cull_z_min = use_distribution ? MIN(z_min, z_min_cam) : z_min_cam;

		Plane light_frustum_planes[6] = {
			//right/left
			Plane(x_vec, cull_x_max),
			Plane(-x_vec, -cull_x_min),
			//top/bottom
			Plane(y_vec, cull_y_max),
			Plane(-y_vec, -cull_y_min),
			//near/far
			Plane(z_vec, z_max + 1e6),
			Plane(-z_vec, -cull_z_min),
		};
		for (int p = 0; p < 6; p++) {
			const real_t pd = light_frustum_planes[p].d;
			cull_shadow.cascade_d[i][p] = pd;
			if (valid_cascades == 0 || pd > cull_shadow.union_d[p]) {
				cull_shadow.union_d[p] = pd;
			}
		}
		valid_cascades++;

		// a pre pass will need to be needed to determine the actual z-near to be used

		{
			Projection ortho_camera;
			real_t half_x = use_distribution ? (x_max_cam - x_min_cam) * 0.5 : fixed_half_span;
			real_t half_y = use_distribution ? (y_max_cam - y_min_cam) * 0.5 : fixed_half_span;
			real_t origin_x = use_distribution ? (x_min_cam + half_x) : fixed_mid_x;
			real_t origin_y = use_distribution ? (y_min_cam + half_y) : fixed_mid_y;

			ortho_camera.set_orthogonal(-half_x, half_x, -half_y, half_y, 0, (z_max - z_min_cam));

			Vector2 uv_scale(1.0 / (2.0 * half_x), 1.0 / (2.0 * half_y));

			Transform3D ortho_transform;
			ortho_transform.basis = transform.basis;
			ortho_transform.origin = x_vec * origin_x + y_vec * origin_y + z_vec * z_max;

			cull_shadow.cascades[i].frustum = Frustum(light_frustum_planes, 6);
			cull_shadow.cascades[i].projection = ortho_camera;
			cull_shadow.cascades[i].transform = ortho_transform;
			cull_shadow.cascades[i].zfar = z_max - z_min_cam;
			cull_shadow.cascades[i].split = distances[i + 1];
			cull_shadow.cascades[i].shadow_texel_size = (use_distribution ? MAX(half_x, half_y) - soft_shadow_expand : radius) * 2.0 / texture_size;
			cull_shadow.cascades[i].bias_scale = (z_max - z_min_cam);
			cull_shadow.cascades[i].range_begin = z_max - z_vec.dot(p_cam_transform.origin);
			cull_shadow.cascades[i].uv_scale = uv_scale;
		}
	}
	cull_shadow.ortho_fast_valid = (valid_cascades == splits && splits > 0);
}

bool RendererSceneCull::_light_instance_update_shadow(Instance *p_instance, const Transform3D p_cam_transform, const Projection &p_cam_projection, bool p_cam_orthogonal, bool p_cam_vaspect, RID p_shadow_atlas, Scenario *p_scenario, float p_screen_mesh_lod_threshold, uint32_t p_visible_layers, bool *r_animated_only) {
	InstanceLightData *light = static_cast<InstanceLightData *>(p_instance->base_data);

	Transform3D light_transform = p_instance->transform;
	light_transform.orthonormalize(); //scale does not count on lights

	bool animated_material_found = false;
	bool any_dynamic_found = false;
	if (r_animated_only) {
		*r_animated_only = false;
	}
	const uint32_t start_shadow_idx = max_shadows_used;
	const bool is_full_update = light->is_shadow_update_full();
	LocalVector<RenderGeometryInstance *> dynamic_scratch;

	auto append_shadow_casters = [&](RendererSceneRender::RenderShadowData &r_shadow_data) {
		dynamic_scratch.clear();
		for (int j = 0; j < (int)instance_shadow_cull_result.size(); j++) {
			Instance *instance = instance_shadow_cull_result[j];
			if (!instance->visible || !((1 << instance->base_type) & RSE::INSTANCE_GEOMETRY_MASK) || !static_cast<InstanceGeometryData *>(instance->base_data)->can_cast_shadows || !(p_visible_layers & instance->layer_mask & RSG::light_storage->light_get_shadow_caster_mask(p_instance->base))) {
				continue;
			}
			InstanceGeometryData *geom = static_cast<InstanceGeometryData *>(instance->base_data);
			bool is_dynamic = geom->material_is_animated;
			if (geom->material_is_animated) {
				animated_material_found = true;
			}
			if (instance->mesh_instance.is_valid()) {
				RSG::mesh_storage->mesh_instance_check_for_update(instance->mesh_instance);
				is_dynamic = true;
			}
			if (is_dynamic) {
				any_dynamic_found = true;
				dynamic_scratch.push_back(geom->geometry_instance);
			} else {
				r_shadow_data.instances.push_back(geom->geometry_instance);
			}
		}
		r_shadow_data.static_instance_count = uint32_t(r_shadow_data.instances.size());
		for (uint32_t dj = 0; dj < dynamic_scratch.size(); dj++) {
			r_shadow_data.instances.push_back(dynamic_scratch[dj]);
		}
	};

	switch (RSG::light_storage->light_get_type(p_instance->base)) {
		case RSE::LIGHT_DIRECTIONAL: {
		} break;
		case RSE::LIGHT_OMNI: {
			RSE::LightOmniShadowMode shadow_mode = RSG::light_storage->light_omni_get_shadow_mode(p_instance->base);

			if (shadow_mode == RSE::LIGHT_OMNI_SHADOW_DUAL_PARABOLOID || !RSG::light_storage->light_instances_can_render_shadow_cube()) {
				if (max_shadows_used + 2 > MAX_UPDATE_SHADOWS) {
					return true;
				}
				for (int i = 0; i < 2; i++) {
					//using this one ensures that raster deferred will have it
					RENDER_TIMESTAMP("Cull OmniLight3D Shadow Paraboloid, Half " + itos(i));

					real_t radius = RSG::light_storage->light_get_param(p_instance->base, RSE::LIGHT_PARAM_RANGE);

					real_t z = i == 0 ? -1 : 1;
					Vector<Plane> planes;
					planes.resize(6);
					planes.write[0] = light_transform.xform(Plane(Vector3(0, 0, z), radius));
					planes.write[1] = light_transform.xform(Plane(Vector3(1, 0, z).normalized(), radius));
					planes.write[2] = light_transform.xform(Plane(Vector3(-1, 0, z).normalized(), radius));
					planes.write[3] = light_transform.xform(Plane(Vector3(0, 1, z).normalized(), radius));
					planes.write[4] = light_transform.xform(Plane(Vector3(0, -1, z).normalized(), radius));
					planes.write[5] = light_transform.xform(Plane(Vector3(0, 0, -z), 0));

					instance_shadow_cull_result.clear();

					Vector<Vector3> points = Geometry3D::compute_convex_mesh_points(&planes[0], planes.size());

					struct CullConvex {
						PagedArray<Instance *> *result;
						_FORCE_INLINE_ bool operator()(void *p_data) {
							Instance *p_instance = (Instance *)p_data;
							result->push_back(p_instance);
							return false;
						}
					};

					CullConvex cull_convex;
					cull_convex.result = &instance_shadow_cull_result;

					p_scenario->indexers[Scenario::INDEXER_GEOMETRY].convex_query(planes.ptr(), planes.size(), points.ptr(), points.size(), cull_convex);

					RendererSceneRender::RenderShadowData &shadow_data = render_shadow_data[max_shadows_used++];

					if (!light->is_shadow_update_full()) {
						light_culler->cull_regular_light(instance_shadow_cull_result);
					}

					append_shadow_casters(shadow_data);

					RSG::mesh_storage->update_mesh_instances();

					RSG::light_storage->light_instance_set_shadow_transform(light->instance, Projection(), light_transform, radius, 0, i, 0);
					shadow_data.light = light->instance;
					shadow_data.pass = i;
				}
			} else { //shadow cube

				if (max_shadows_used + 6 > MAX_UPDATE_SHADOWS) {
					return true;
				}

				real_t radius = RSG::light_storage->light_get_param(p_instance->base, RSE::LIGHT_PARAM_RANGE);
				real_t z_near = MIN(0.025f, radius);
				Projection cm;
				cm.set_perspective(90, 1, z_near, radius);

				for (int i = 0; i < 6; i++) {
					RENDER_TIMESTAMP("Cull OmniLight3D Shadow Cube, Side " + itos(i));
					//using this one ensures that raster deferred will have it

					static const Vector3 view_normals[6] = {
						Vector3(+1, 0, 0),
						Vector3(-1, 0, 0),
						Vector3(0, -1, 0),
						Vector3(0, +1, 0),
						Vector3(0, 0, +1),
						Vector3(0, 0, -1)
					};
					static const Vector3 view_up[6] = {
						Vector3(0, -1, 0),
						Vector3(0, -1, 0),
						Vector3(0, 0, -1),
						Vector3(0, 0, +1),
						Vector3(0, -1, 0),
						Vector3(0, -1, 0)
					};

					Transform3D xform = light_transform * Transform3D().looking_at(view_normals[i], view_up[i]);

					Vector<Plane> planes = cm.get_projection_planes(xform);

					instance_shadow_cull_result.clear();

					Vector<Vector3> points = Geometry3D::compute_convex_mesh_points(&planes[0], planes.size());

					struct CullConvex {
						PagedArray<Instance *> *result;
						_FORCE_INLINE_ bool operator()(void *p_data) {
							Instance *p_instance = (Instance *)p_data;
							result->push_back(p_instance);
							return false;
						}
					};

					CullConvex cull_convex;
					cull_convex.result = &instance_shadow_cull_result;

					p_scenario->indexers[Scenario::INDEXER_GEOMETRY].convex_query(planes.ptr(), planes.size(), points.ptr(), points.size(), cull_convex);

					RendererSceneRender::RenderShadowData &shadow_data = render_shadow_data[max_shadows_used++];

					if (!light->is_shadow_update_full()) {
						light_culler->cull_regular_light(instance_shadow_cull_result);
					}

					append_shadow_casters(shadow_data);

					RSG::mesh_storage->update_mesh_instances();
					RSG::light_storage->light_instance_set_shadow_transform(light->instance, cm, xform, radius, 0, i, 0);

					shadow_data.light = light->instance;
					shadow_data.pass = i;
				}

				//restore the regular DP matrix
				//RSG::light_storage->light_instance_set_shadow_transform(light->instance, Projection(), light_transform, radius, 0, 0, 0);
			}

		} break;
		case RSE::LIGHT_SPOT: {
			RENDER_TIMESTAMP("Cull SpotLight3D Shadow");

			if (max_shadows_used + 1 > MAX_UPDATE_SHADOWS) {
				return true;
			}

			real_t radius = RSG::light_storage->light_get_param(p_instance->base, RSE::LIGHT_PARAM_RANGE);
			real_t angle = RSG::light_storage->light_get_param(p_instance->base, RSE::LIGHT_PARAM_SPOT_ANGLE);
			real_t z_near = MIN(0.025f, radius);

			Projection cm;
			cm.set_perspective(angle * 2.0, 1.0, z_near, radius);

			Vector<Plane> planes = cm.get_projection_planes(light_transform);

			instance_shadow_cull_result.clear();

			Vector<Vector3> points = Geometry3D::compute_convex_mesh_points(&planes[0], planes.size());

			struct CullConvex {
				PagedArray<Instance *> *result;
				_FORCE_INLINE_ bool operator()(void *p_data) {
					Instance *p_instance = (Instance *)p_data;
					result->push_back(p_instance);
					return false;
				}
			};

			CullConvex cull_convex;
			cull_convex.result = &instance_shadow_cull_result;

			p_scenario->indexers[Scenario::INDEXER_GEOMETRY].convex_query(planes.ptr(), planes.size(), points.ptr(), points.size(), cull_convex);

			RendererSceneRender::RenderShadowData &shadow_data = render_shadow_data[max_shadows_used++];

			if (!light->is_shadow_update_full()) {
				light_culler->cull_regular_light(instance_shadow_cull_result);
			}

			append_shadow_casters(shadow_data);

			RSG::mesh_storage->update_mesh_instances();

			RSG::light_storage->light_instance_set_shadow_transform(light->instance, cm, light_transform, radius, 0, 0, 0);
			shadow_data.light = light->instance;
			shadow_data.pass = 0;

		} break;
		case RSE::LIGHT_AREA: {
			if (max_shadows_used + 1 > MAX_UPDATE_SHADOWS) {
				return true;
			}
			RENDER_TIMESTAMP("Cull AreaLight3D Shadow Paraboloid");

			real_t radius = RSG::light_storage->light_get_param(p_instance->base, RSE::LIGHT_PARAM_RANGE);
			Vector2 half_size = RSG::light_storage->light_area_get_size(p_instance->base) / 2.0;

			real_t z = -1;
			Vector<Plane> planes;
			planes.resize(6);
			planes.write[0] = light_transform.xform(Plane(Vector3(0, 0, z), radius));
			planes.write[1] = light_transform.xform(Plane(Vector3(1, 0, 0).normalized(), radius + half_size.x));
			planes.write[2] = light_transform.xform(Plane(Vector3(-1, 0, 0).normalized(), radius + half_size.x));
			planes.write[3] = light_transform.xform(Plane(Vector3(0, 1, 0).normalized(), radius + half_size.y));
			planes.write[4] = light_transform.xform(Plane(Vector3(0, -1, 0).normalized(), radius + half_size.y));
			planes.write[5] = light_transform.xform(Plane(Vector3(0, 0, -z), 0));

			instance_shadow_cull_result.clear();

			Vector<Vector3> points = Geometry3D::compute_convex_mesh_points(&planes[0], planes.size());

			struct CullConvex {
				PagedArray<Instance *> *result;
				_FORCE_INLINE_ bool operator()(void *p_data) {
					Instance *p_instance = (Instance *)p_data;
					result->push_back(p_instance);
					return false;
				}
			};

			CullConvex cull_convex;
			cull_convex.result = &instance_shadow_cull_result;

			p_scenario->indexers[Scenario::INDEXER_GEOMETRY].convex_query(planes.ptr(), planes.size(), points.ptr(), points.size(), cull_convex);

			RendererSceneRender::RenderShadowData &shadow_data = render_shadow_data[max_shadows_used++];

			if (!light->is_shadow_update_full()) {
				light_culler->cull_regular_light(instance_shadow_cull_result);
			}

			append_shadow_casters(shadow_data);

			RSG::mesh_storage->update_mesh_instances();

			RSG::light_storage->light_instance_set_shadow_transform(light->instance, Projection(), light_transform, radius, 0, 0, 0);
			shadow_data.light = light->instance;
			shadow_data.pass = 0;
		}
	}

	uint64_t cache_version = 0;
	if (is_full_update && any_dynamic_found) {
		cache_version = (light->get_static_shadow_version() * 0x9E3779B97F4A7C15ULL) ^ uint64_t(p_visible_layers);
		if (cache_version == 0) {
			cache_version = 1;
		}
	}
	for (uint32_t si = start_shadow_idx; si < max_shadows_used; si++) {
		render_shadow_data[si].static_version = cache_version;
		render_shadow_data[si].has_dynamic_casters = any_dynamic_found;
	}
	if (r_animated_only) {
		*r_animated_only = animated_material_found;
	}

	return animated_material_found;
}

#ifndef _3D_DISABLED
static bool _is_frame_start_camera_disabled_by_env() {
	const NativeDrainDiagnostic::EnvironmentValue env_val("ANGE_DISABLE_FRAME_START_CAMERA");
	const char *env = env_val.get();
	return env != nullptr && env[0] != '\0' && std::strcmp(env, "0") != 0 &&
			std::strcmp(env, "false") != 0 && std::strcmp(env, "FALSE") != 0;
}
#endif

bool RendererSceneCull::build_viewport_camera_data(const Ref<RenderSceneBuffers> &p_render_buffers, RID p_camera, Size2 p_viewport_size, uint32_t p_jitter_phase_count, RendererSceneRender::CameraData &r_camera_data, uint64_t p_frame_number, RID p_scenario) const {
#ifndef _3D_DISABLED
	const Camera *camera = camera_owner.get_or_null(p_camera);
	if (!camera || p_viewport_size.width <= 0.0f || p_viewport_size.height <= 0.0f) {
		return false;
	}

	const uint64_t frame_number = (p_frame_number == UINT64_MAX)
			? (RSG::rasterizer ? RSG::rasterizer->get_frame_number() : 0)
			: p_frame_number;

	Vector2 jitter;
	float taa_frame_count = 0.0f;
	if (p_jitter_phase_count > 0) {
		uint32_t current_jitter_count = camera_jitter_array.size();
		if (p_jitter_phase_count != current_jitter_count) {
			// Resize the jitter array and fill it with the pre-computed Halton sequence.
			camera_jitter_array.resize(p_jitter_phase_count);

			for (uint32_t i = current_jitter_count; i < p_jitter_phase_count; i++) {
				camera_jitter_array[i].x = get_halton_value(i, 2);
				camera_jitter_array[i].y = get_halton_value(i, 3);
			}
		}

		jitter = camera_jitter_array[frame_number % p_jitter_phase_count] / p_viewport_size;
		taa_frame_count = float(frame_number % p_jitter_phase_count);
	}

	Transform3D transform = camera->transform;
	Projection projection;
	bool vaspect = camera->vaspect;
	bool is_orthogonal = false;

	switch (camera->type) {
		case Camera::ORTHOGONAL: {
			projection.set_orthogonal(
					camera->size,
					p_viewport_size.width / (float)p_viewport_size.height,
					camera->znear,
					camera->zfar,
					camera->vaspect);
			is_orthogonal = true;
		} break;
		case Camera::PERSPECTIVE: {
			projection.set_perspective(
					camera->fov,
					p_viewport_size.width / (float)p_viewport_size.height,
					camera->znear,
					camera->zfar,
					camera->vaspect);
			const Scenario *scenario = p_scenario.is_valid() ? scenario_owner.get_or_null(p_scenario) : nullptr;
			RID attr_rid = camera->attributes.is_valid() ? camera->attributes : (scenario ? scenario->camera_attributes : RID());
			const auto *ca = RSG::camera_attributes ? RSG::camera_attributes->get_camera_attributes(attr_rid) : nullptr;
			if (ca && ca->diaphragm.dof_physical_mode && ca->diaphragm.focus_breathing > 1e-4f) {
				const float f_m = ca->diaphragm.focal_length_mm * 0.001f;
				const float s1 = MAX(ca->diaphragm.effective_focus_distance_m, 0.1f);
				const float m_breath = CLAMP(1.0f + ca->diaphragm.focus_breathing * f_m / MAX(s1 - f_m, 0.05f), 1.0f, 1.5f);
				projection.columns[0][0] *= m_breath;
				projection.columns[1][1] *= m_breath;
			}
		} break;
		case Camera::FRUSTUM: {
			projection.set_frustum(
					camera->size,
					p_viewport_size.width / (float)p_viewport_size.height,
					camera->offset,
					camera->znear,
					camera->zfar,
					camera->vaspect);
		} break;
	}

	r_camera_data.set_camera(transform, projection, is_orthogonal, vaspect, jitter, taa_frame_count, camera->visible_layers);

	if (p_render_buffers.is_null() || !transform.is_finite()) {
		return false;
	}
	const Vector3 forward_col = transform.basis.get_column(2);
	const real_t forward_len_sq = forward_col.length_squared();
	if (!forward_col.is_finite() || !Math::is_finite(forward_len_sq) || forward_len_sq <= 0) {
		return false;
	}
	for (int col = 0; col < 4; ++col) {
		for (int row = 0; row < 4; ++row) {
			if (!Math::is_finite(projection.columns[col][row])) {
				return false;
			}
		}
	}
	return true;
#else
	return false;
#endif
}

Error RendererSceneCull::publish_and_invoke_frame_start_camera(RID p_viewport, RID p_camera) {
#ifndef _3D_DISABLED
	if (_is_frame_start_camera_disabled_by_env()) {
		return ERR_UNAVAILABLE;
	}
	RenderingDevice *rd = RenderingDevice::get_singleton();
	if (!rd || !rd->native_immutable_is_render_thread() || !rd->native_renderer_recording_window_available(false)) {
		return ERR_UNAVAILABLE;
	}
	if (native_output_cull_scope != nullptr || !RSG::viewport || !RSG::viewport->is_frame_pre_draw_active()) {
		return ERR_UNAVAILABLE;
	}
	if (!p_viewport.is_valid() || !p_camera.is_valid() || !is_camera(p_camera)) {
		return ERR_UNAVAILABLE;
	}
	Ref<RenderSceneBuffers> render_buffers;
	Size2 internal_size;
	uint32_t jitter_phase_count = 0;
	if (!RSG::viewport->viewport_prepare_frame_start_camera_target(p_viewport, p_camera, render_buffers, internal_size, jitter_phase_count)) {
		return ERR_UNAVAILABLE;
	}
	RendererSceneRender::CameraData camera_data;
	const uint64_t next_frame_number = RSG::rasterizer ? (RSG::rasterizer->get_frame_number() + 1) : 0;
	if (!build_viewport_camera_data(render_buffers, p_camera, internal_size, jitter_phase_count, camera_data, next_frame_number)) {
		return ERR_UNAVAILABLE;
	}
	// Commit any newly-created or transform-updated particle instances and dirty
	// resources so pre-cull observes up-to-date native scene facts on Frame 0.
	update_dirty_instances();
	Ref<RendererViewport::Viewport::CameraCapture> capture;
	if (!RSG::viewport->viewport_ensure_frame_start_camera_capture(p_viewport, p_camera, camera_data, capture) || capture.is_null()) {
		return ERR_UNAVAILABLE;
	}
	{
		NativeOutputCullScope native_cull_window(*this, capture);
		RSG::viewport->viewport_invoke_native_camera_subscribers(capture);
	}
	RSG::viewport->viewport_notify_camera_source_retained(p_viewport, capture);
	RSG::viewport->drain_camera_source_observers();
	return OK;
#else
	return ERR_UNAVAILABLE;
#endif
}

void RendererSceneCull::render_camera(const Ref<RenderSceneBuffers> &p_render_buffers, RID p_camera, RID p_scenario, RID p_viewport, Size2 p_viewport_size, uint32_t p_jitter_phase_count, float p_screen_mesh_lod_threshold, RID p_shadow_atlas, Ref<XRInterface> &p_xr_interface, float p_window_output_max_value, RenderingServerTypes::RenderInfo *r_render_info) {
#ifndef _3D_DISABLED

	Camera *camera = camera_owner.get_or_null(p_camera);
	ERR_FAIL_NULL(camera);

	RendererSceneRender::CameraData camera_data;
	camera_data.camera = p_camera;
	camera_data.cut_revision = camera->cut_revision;

	// Setup Camera(s)
	if (p_xr_interface.is_null()) {
		// Normal camera
		(void)build_viewport_camera_data(p_render_buffers, p_camera, p_viewport_size, p_jitter_phase_count, camera_data, UINT64_MAX, p_scenario);
#ifndef XR_DISABLED
	} else {
		Vector2 jitter;
		if (p_jitter_phase_count > 0) {
			uint32_t current_jitter_count = camera_jitter_array.size();
			if (p_jitter_phase_count != current_jitter_count) {
				// Resize the jitter array and fill it with the pre-computed Halton sequence.
				camera_jitter_array.resize(p_jitter_phase_count);

				for (uint32_t i = current_jitter_count; i < p_jitter_phase_count; i++) {
					camera_jitter_array[i].x = get_halton_value(i, 2);
					camera_jitter_array[i].y = get_halton_value(i, 3);
				}
			}

			jitter = camera_jitter_array[RSG::rasterizer->get_frame_number() % p_jitter_phase_count] / p_viewport_size;
		}
		XRServer *xr_server = XRServer::get_singleton();

		// Setup our camera for our XR interface.
		// We can support multiple views here each with their own camera
		Transform3D transforms[RendererSceneRender::MAX_RENDER_VIEWS];
		Projection projections[RendererSceneRender::MAX_RENDER_VIEWS];

		uint32_t view_count = p_xr_interface->get_view_count();
		ERR_FAIL_COND_MSG(view_count == 0 || view_count > RendererSceneRender::MAX_RENDER_VIEWS, "Requested view count is not supported");

		float aspect = p_viewport_size.width / (float)p_viewport_size.height;

		Transform3D world_origin = xr_server->get_world_origin();

		// We ignore our camera position, it will have been positioned with a slightly old tracking position.
		// Instead we take our origin point and have our XR interface add fresh tracking data! Whoohoo!
		for (uint32_t v = 0; v < view_count; v++) {
			transforms[v] = p_xr_interface->get_transform_for_view(v, world_origin);
			projections[v] = p_xr_interface->get_projection_for_view(v, aspect, camera->znear, camera->zfar);
		}

		// If requested, we move the views to be rendered as if the HMD is at the XROrigin.
		if (unlikely(xr_server->is_camera_locked_to_origin())) {
			Transform3D camera_reset = p_xr_interface->get_camera_transform().affine_inverse() * xr_server->get_reference_frame().affine_inverse();
			for (uint32_t v = 0; v < view_count; v++) {
				transforms[v] *= camera_reset;
			}
		}

		if (view_count == 1) {
			camera_data.set_camera(transforms[0], projections[0], false, camera->vaspect, jitter, p_jitter_phase_count, camera->visible_layers);
		} else if (view_count == 2) {
			camera_data.set_multiview_camera(view_count, transforms, projections, false, camera->vaspect, camera->visible_layers);
		} else {
			// this won't be called (see fail check above) but keeping this comment to indicate we may support more then 2 views in the future...
		}
#endif // XR_DISABLED
	}
	Ref<RendererViewport::Viewport::CameraCapture> native_cull_capture;
	// Freeze the token only after CameraData is fully constructed. This keeps
	// failed/unsupported camera setup from consuming a source ordinal.
	if (p_viewport.is_valid() && RSG::viewport) {
		const bool reused = p_xr_interface.is_null() &&
				RSG::viewport->viewport_try_reuse_frame_start_camera_capture(p_viewport, p_camera, p_render_buffers, camera_data, native_cull_capture);
		if (!reused) {
			camera_data.source_viewport = p_viewport;
			const auto token = RSG::viewport->viewport_begin_camera_capture(p_viewport, camera_data, p_camera, p_render_buffers);
			if (!token.is_valid()) {
				camera_data.source_viewport = RID();
			} else {
				RSG::viewport->viewport_get_camera_capture_ref(p_viewport, token, native_cull_capture);
			}
		}
	}

	NativeOutputCullScope native_cull_window(*this, native_cull_capture);

	RID environment = _render_get_environment(p_camera, p_scenario);
	RID compositor = _render_get_compositor(p_camera, p_scenario);

	RENDER_TIMESTAMP("Update Occlusion Buffer")
	// For now just cull on the first camera
	RendererSceneOcclusionCull::get_singleton()->buffer_update(p_viewport, camera_data.main_transform, camera_data.main_projection, camera_data.is_orthogonal);

	_render_scene(&camera_data, p_render_buffers, environment, camera->attributes, compositor, camera->visible_layers, p_scenario, p_viewport, p_shadow_atlas, RID(), -1, p_screen_mesh_lod_threshold, p_window_output_max_value, true, r_render_info);
#endif
}

void RendererSceneCull::_visibility_cull_threaded(uint32_t p_thread, VisibilityCullData *cull_data) {
	uint32_t total_threads = cull_thread_count;
	uint32_t bin_from = p_thread * cull_data->cull_count / total_threads;
	uint32_t bin_to = (p_thread + 1 == total_threads) ? cull_data->cull_count : ((p_thread + 1) * cull_data->cull_count / total_threads);

	_visibility_cull(*cull_data, cull_data->cull_offset + bin_from, cull_data->cull_offset + bin_to);
}

void RendererSceneCull::_visibility_cull(const VisibilityCullData &cull_data, uint64_t p_from, uint64_t p_to) {
	Scenario *scenario = cull_data.scenario;
	for (unsigned int i = p_from; i < p_to; i++) {
		InstanceVisibilityData &vd = scenario->instance_visibility[i];
		InstanceData &idata = scenario->instance_data[vd.array_index];

		if (idata.parent_array_index >= 0) {
			uint32_t parent_flags = scenario->instance_data[idata.parent_array_index].flags;

			if ((parent_flags & InstanceData::FLAG_VISIBILITY_DEPENDENCY_HIDDEN) || !(parent_flags & (InstanceData::FLAG_VISIBILITY_DEPENDENCY_HIDDEN_CLOSE_RANGE | InstanceData::FLAG_VISIBILITY_DEPENDENCY_FADE_CHILDREN))) {
				idata.flags |= InstanceData::FLAG_VISIBILITY_DEPENDENCY_HIDDEN;
				idata.flags &= ~InstanceData::FLAG_VISIBILITY_DEPENDENCY_HIDDEN_CLOSE_RANGE;
				idata.flags &= ~InstanceData::FLAG_VISIBILITY_DEPENDENCY_FADE_CHILDREN;
				continue;
			}
		}

		int range_check = _visibility_range_check<true>(vd, cull_data.camera_position, cull_data.viewport_mask);

		if (range_check == -1) {
			idata.flags |= InstanceData::FLAG_VISIBILITY_DEPENDENCY_HIDDEN;
			idata.flags &= ~InstanceData::FLAG_VISIBILITY_DEPENDENCY_HIDDEN_CLOSE_RANGE;
			idata.flags &= ~InstanceData::FLAG_VISIBILITY_DEPENDENCY_FADE_CHILDREN;
		} else if (range_check == 1) {
			idata.flags &= ~InstanceData::FLAG_VISIBILITY_DEPENDENCY_HIDDEN;
			idata.flags |= InstanceData::FLAG_VISIBILITY_DEPENDENCY_HIDDEN_CLOSE_RANGE;
			idata.flags &= ~InstanceData::FLAG_VISIBILITY_DEPENDENCY_FADE_CHILDREN;
		} else {
			idata.flags &= ~InstanceData::FLAG_VISIBILITY_DEPENDENCY_HIDDEN;
			idata.flags &= ~InstanceData::FLAG_VISIBILITY_DEPENDENCY_HIDDEN_CLOSE_RANGE;
			if (range_check == 2) {
				idata.flags |= InstanceData::FLAG_VISIBILITY_DEPENDENCY_FADE_CHILDREN;
			} else {
				idata.flags &= ~InstanceData::FLAG_VISIBILITY_DEPENDENCY_FADE_CHILDREN;
			}
		}
	}
}

template <bool p_fade_check>
int RendererSceneCull::_visibility_range_check(InstanceVisibilityData &r_vis_data, const Vector3 &p_camera_pos, uint64_t p_viewport_mask) {
	float dist = p_camera_pos.distance_to(r_vis_data.position);
	const RSE::VisibilityRangeFadeMode &fade_mode = r_vis_data.fade_mode;

	float begin_offset = -r_vis_data.range_begin_margin;
	float end_offset = r_vis_data.range_end_margin;

	if (fade_mode == RSE::VISIBILITY_RANGE_FADE_DISABLED && !(p_viewport_mask & r_vis_data.viewport_state)) {
		begin_offset = -begin_offset;
		end_offset = -end_offset;
	}

	if (r_vis_data.range_end > 0.0f && dist > r_vis_data.range_end + end_offset) {
		r_vis_data.viewport_state &= ~p_viewport_mask;
		return -1;
	} else if (r_vis_data.range_begin > 0.0f && dist < r_vis_data.range_begin + begin_offset) {
		r_vis_data.viewport_state &= ~p_viewport_mask;
		return 1;
	} else {
		r_vis_data.viewport_state |= p_viewport_mask;
		if (p_fade_check) {
			if (fade_mode != RSE::VISIBILITY_RANGE_FADE_DISABLED) {
				r_vis_data.children_fade_alpha = 1.0f;
				if (r_vis_data.range_end > 0.0f && dist > r_vis_data.range_end - end_offset) {
					if (fade_mode == RSE::VISIBILITY_RANGE_FADE_DEPENDENCIES) {
						r_vis_data.children_fade_alpha = MIN(1.0f, (dist - (r_vis_data.range_end - end_offset)) / (2.0f * r_vis_data.range_end_margin));
					}
					return 2;
				} else if (r_vis_data.range_begin > 0.0f && dist < r_vis_data.range_begin - begin_offset) {
					if (fade_mode == RSE::VISIBILITY_RANGE_FADE_DEPENDENCIES) {
						r_vis_data.children_fade_alpha = MIN(1.0f, 1.0 - (dist - (r_vis_data.range_begin + begin_offset)) / (2.0f * r_vis_data.range_begin_margin));
					}
					return 2;
				}
			}
		}
		return 0;
	}
}

bool RendererSceneCull::_visibility_parent_check(const CullData &p_cull_data, const InstanceData &p_instance_data) {
	if (p_instance_data.parent_array_index == -1) {
		return true;
	}
	const uint32_t &parent_flags = p_cull_data.scenario->instance_data[p_instance_data.parent_array_index].flags;
	return ((parent_flags & InstanceData::FLAG_VISIBILITY_DEPENDENCY_NEEDS_CHECK) == InstanceData::FLAG_VISIBILITY_DEPENDENCY_HIDDEN_CLOSE_RANGE) || (parent_flags & InstanceData::FLAG_VISIBILITY_DEPENDENCY_FADE_CHILDREN);
}

void RendererSceneCull::_scene_cull_threaded(uint32_t p_thread, CullData *cull_data) {
	uint32_t cull_total = cull_data->scenario->instance_data.size();
	uint32_t total_threads = cull_thread_count;
	uint32_t cull_from = p_thread * cull_total / total_threads;
	uint32_t cull_to = (p_thread + 1 == total_threads) ? cull_total : ((p_thread + 1) * cull_total / total_threads);

	_scene_cull(*cull_data, scene_cull_result_threads[p_thread], cull_from, cull_to);
}

void RendererSceneCull::_scene_cull(CullData &cull_data, InstanceCullResult &cull_result, uint64_t p_from, uint64_t p_to) {
	uint64_t frame_number = RSG::rasterizer->get_frame_number();
	float lightmap_probe_update_speed = RSG::light_storage->lightmap_get_probe_capture_update_speed() * RSG::rasterizer->get_frame_delta_time();

	uint32_t sdfgi_last_light_index = 0xFFFFFFFF;
	uint32_t sdfgi_last_light_cascade = 0xFFFFFFFF;

	RID instance_pair_buffer[MAX_INSTANCE_PAIRS];

	// Minimize allocations when picking the most relevant lights per mesh.
	// We need to track the score and current index of the best N lights.
	thread_local LocalVector<Pair<float, uint32_t>> omni_score_idx, spot_score_idx, area_score_idx;
	omni_score_idx.clear();
	spot_score_idx.clear();
	area_score_idx.clear();
	uint32_t max_lights_per_mesh = scene_render->get_max_lights_per_mesh();
	uint32_t max_lights_total = scene_render->get_max_lights_total();

	Transform3D inv_cam_transform = cull_data.cam_transform.inverse();
	float z_near = cull_data.camera_matrix->get_z_near();
	bool is_orthogonal = cull_data.camera_matrix->is_orthogonal();

	for (uint64_t i = p_from; i < p_to; i++) {
		bool mesh_visible = false;

		InstanceData &idata = cull_data.scenario->instance_data[i];
		const bool external_particles = (idata.flags & InstanceData::FLAG_BASE_TYPE_MASK) == RSE::INSTANCE_PARTICLES &&
				RSG::particles_storage->particles_is_external(idata.base_rid);
		const bool scene_only_particles = external_particles &&
				RSG::particles_storage->particles_is_external_scene_only(idata.base_rid);
		uint32_t visibility_flags = idata.flags & (InstanceData::FLAG_VISIBILITY_DEPENDENCY_HIDDEN_CLOSE_RANGE | InstanceData::FLAG_VISIBILITY_DEPENDENCY_HIDDEN | InstanceData::FLAG_VISIBILITY_DEPENDENCY_FADE_CHILDREN);
		int32_t visibility_check = -1;

#define HIDDEN_BY_VISIBILITY_CHECKS (visibility_flags == InstanceData::FLAG_VISIBILITY_DEPENDENCY_HIDDEN_CLOSE_RANGE || visibility_flags == InstanceData::FLAG_VISIBILITY_DEPENDENCY_HIDDEN)
#define LAYER_CHECK (cull_data.visible_layers & idata.layer_mask)
#define IN_FRUSTUM(f) (cull_data.scenario->instance_aabbs[i].in_frustum(f))
#define VIS_RANGE_CHECK ((idata.visibility_index == -1) || _visibility_range_check<false>(cull_data.scenario->instance_visibility[idata.visibility_index], cull_data.cam_transform.origin, cull_data.visibility_viewport_mask) == 0)
#define VIS_PARENT_CHECK (_visibility_parent_check(cull_data, idata))
#define VIS_CHECK (visibility_check < 0 ? (visibility_check = (visibility_flags != InstanceData::FLAG_VISIBILITY_DEPENDENCY_NEEDS_CHECK || (VIS_RANGE_CHECK && VIS_PARENT_CHECK))) : visibility_check)
#define OCCLUSION_CULLED (cull_data.occlusion_buffer != nullptr && (cull_data.scenario->instance_data[i].flags & InstanceData::FLAG_IGNORE_OCCLUSION_CULLING) == 0 && cull_data.occlusion_buffer->is_occluded(cull_data.scenario->instance_aabbs[i].bounds, cull_data.cam_transform.origin, inv_cam_transform, *cull_data.camera_matrix, z_near, is_orthogonal, cull_data.scenario->instance_data[i].occlusion_timeout))

		if (!HIDDEN_BY_VISIBILITY_CHECKS) {
			bool in_camera_frustum = false;
			if ((LAYER_CHECK && (in_camera_frustum = IN_FRUSTUM(cull_data.cull->frustum)) && VIS_CHECK && !OCCLUSION_CULLED) || (cull_data.scenario->instance_data[i].flags & InstanceData::FLAG_IGNORE_ALL_CULLING)) {
				uint32_t base_type = idata.flags & InstanceData::FLAG_BASE_TYPE_MASK;
				if (base_type == RSE::INSTANCE_LIGHT) {
					cull_result.lights.push_back(idata.instance);
					cull_result.light_instances.push_back(RID::from_uint64(idata.instance_data_rid));
					if (cull_data.shadow_atlas.is_valid() && RSG::light_storage->light_has_shadow(idata.base_rid)) {
						RSG::light_storage->light_instance_mark_visible(RID::from_uint64(idata.instance_data_rid)); //mark it visible for shadow allocation later
					}

				} else if (base_type == RSE::INSTANCE_REFLECTION_PROBE) {
					if (cull_data.local_reflections && cull_data.render_reflection_probe != idata.instance) {
						//avoid entering The Matrix

						if ((idata.flags & InstanceData::FLAG_REFLECTION_PROBE_DIRTY) || RSG::light_storage->reflection_probe_instance_needs_redraw(RID::from_uint64(idata.instance_data_rid))) {
							InstanceReflectionProbeData *reflection_probe = static_cast<InstanceReflectionProbeData *>(idata.instance->base_data);
							cull_data.cull->lock.lock();
							if (!reflection_probe->update_list.in_list()) {
								reflection_probe->render_step = 0;
								reflection_probe_render_list.add_last(&reflection_probe->update_list);
							}
							cull_data.cull->lock.unlock();

							idata.flags &= ~InstanceData::FLAG_REFLECTION_PROBE_DIRTY;
						}

						if (RSG::light_storage->reflection_probe_instance_has_reflection(RID::from_uint64(idata.instance_data_rid))) {
							cull_result.reflections.push_back(RID::from_uint64(idata.instance_data_rid));
						}
					}
				} else if (base_type == RSE::INSTANCE_DECAL) {
					cull_result.decals.push_back(RID::from_uint64(idata.instance_data_rid));

				} else if (base_type == RSE::INSTANCE_VOXEL_GI) {
					InstanceVoxelGIData *voxel_gi = static_cast<InstanceVoxelGIData *>(idata.instance->base_data);
					cull_data.cull->lock.lock();
					if (!voxel_gi->update_element.in_list()) {
						voxel_gi_update_list.add(&voxel_gi->update_element);
					}
					cull_data.cull->lock.unlock();
					cull_result.voxel_gi_instances.push_back(RID::from_uint64(idata.instance_data_rid));

				} else if (base_type == RSE::INSTANCE_LIGHTMAP) {
					cull_result.lightmaps.push_back(RID::from_uint64(idata.instance_data_rid));
				} else if (base_type == RSE::INSTANCE_FOG_VOLUME) {
					cull_result.fog_volumes.push_back(RID::from_uint64(idata.instance_data_rid));
				} else if (base_type == RSE::INSTANCE_VISIBLITY_NOTIFIER) {
					InstanceVisibilityNotifierData *vnd = idata.visibility_notifier;
					if (!vnd->list_element.in_list()) {
						visible_notifier_list_lock.lock();
						visible_notifier_list.add(&vnd->list_element);
						visible_notifier_list_lock.unlock();
						vnd->just_visible = true;
					}
					vnd->visible_in_frame = RSG::rasterizer->get_frame_number();
				} else if (((1 << base_type) & RSE::INSTANCE_GEOMETRY_MASK) && !(idata.flags & InstanceData::FLAG_CAST_SHADOWS_ONLY)) {
					bool keep = true;

					if (idata.flags & InstanceData::FLAG_REDRAW_IF_VISIBLE) {
						RenderingServerDefault::redraw_request();
					}

					if (base_type == RSE::INSTANCE_MESH) {
						mesh_visible = true;
					} else if (base_type == RSE::INSTANCE_PARTICLES) {
						//particles visible? process them
						if (scene_only_particles) {
							keep = false;
						} else if (external_particles) {
							// Native External geometry is consumed by its immutable output
							// owner. Visibility never drives the ordinary particle simulator.
						} else if (RSG::particles_storage->particles_is_inactive(idata.base_rid)) {
							//but if nothing is going on, don't do it.
							keep = false;
						} else {
							cull_data.cull->lock.lock();
							RSG::particles_storage->particles_request_process(idata.base_rid);
							cull_data.cull->lock.unlock();

							RS::get_singleton()->call_on_render_thread(callable_mp_static(&RendererSceneCull::_scene_particles_set_view_axis).bind(idata.base_rid, -cull_data.cam_transform.basis.get_column(2).normalized(), cull_data.cam_transform.basis.get_column(1).normalized()));
							//particles visible? request redraw
							RenderingServerDefault::redraw_request();
						}
					}

					if (idata.parent_array_index != -1) {
						float fade = 1.0f;
						const uint32_t &parent_flags = cull_data.scenario->instance_data[idata.parent_array_index].flags;
						if (parent_flags & InstanceData::FLAG_VISIBILITY_DEPENDENCY_FADE_CHILDREN) {
							const int32_t &parent_idx = cull_data.scenario->instance_data[idata.parent_array_index].visibility_index;
							fade = cull_data.scenario->instance_visibility[parent_idx].children_fade_alpha;
						}
						idata.instance_geometry->set_parent_fade_alpha(fade);
					}

					if (geometry_instance_pair_mask & (1 << RSE::INSTANCE_LIGHT) && (idata.flags & InstanceData::FLAG_GEOM_LIGHTING_DIRTY)) {
						InstanceGeometryData *geom = static_cast<InstanceGeometryData *>(idata.instance->base_data);
						ERR_FAIL_NULL(geom->geometry_instance);
						// Clear any existing light instances for this mesh and find the max count per-mesh, and total (per-scene).
						geom->geometry_instance->clear_light_instances();
						if ((max_lights_per_mesh > 0) && (max_lights_total > 0)) {
							// For the top N lights, track the score and the index into the internal light storage array.
							uint32_t total_omni_count = 0, total_spot_count = 0, total_area_count = 0;
							bool omni_needs_heap = true, spot_needs_heap = true, area_needs_heap = true;
							uint32_t omni_count = 0, spot_count = 0, area_count = 0;
							omni_score_idx.clear();
							spot_score_idx.clear();
							area_score_idx.clear();
							SortArray<Pair<float, uint32_t>> heapify; // SortArray has heap functions, but no local storage.
							// Iterate over the lights (possibly > max_renderable_lights), keeping the closest to the mesh center.
							Vector3 mesh_center = idata.instance->transformed_aabb.get_center();
							for (const Instance *E : geom->lights) {
								RSE::LightType light_type = RSG::light_storage->light_get_type(E->base);
								if (((RSE::LIGHT_OMNI == light_type) && (total_omni_count++ < max_lights_total)) ||
										((RSE::LIGHT_SPOT == light_type) && (total_spot_count++ < max_lights_total)) ||
										((RSE::LIGHT_AREA == light_type) && (total_area_count++ < max_lights_total))) {
									// Perform culling.
									if (!(RSG::light_storage->light_get_cull_mask(E->base) & idata.layer_mask)) {
										continue;
									}
									if ((RSG::light_storage->light_get_bake_mode(E->base) == RSE::LIGHT_BAKE_STATIC) && idata.instance->lightmap) {
										continue;
									}

									InstanceLightData *light = static_cast<InstanceLightData *>(E->base_data);
									// Large scores are worse, so linear with distance, inverse with energy and range.
									Vector3 light_center = E->transformed_aabb.get_center();
									float light_range_energy =
											RSG::light_storage->light_get_param(E->base, RSE::LightParam::LIGHT_PARAM_RANGE) *
											RSG::light_storage->light_get_param(E->base, RSE::LightParam::LIGHT_PARAM_ENERGY);
									float light_inst_score = mesh_center.distance_to(light_center) / MAX(0.01f, light_range_energy);
									// Of the N lights (on a per-light-type basis, Omni or Spot) keep only the M "best" lights.
									// If N <= M, we can simply store the lights, but once we exceed M, we need check each new
									// light and see if it's score is better than the worst light stored to date.  If the new
									// light is better, we can replace the current worst light with the new one.  In order to
									// efficiently track our currently worst light we use a "max heap".  This loosely orders
									// the elements in an array as a binary-tree structure, and has the properties that finding
									// the worst score element is O(1) (it will always be stored in element [0]), and removing
									// the old max and inserting a new value is O(log M).
#define VERIFY_RELEVANT_LIGHT_HEAP 0
#if VERIFY_RELEVANT_LIGHT_HEAP
									WARN_PRINT_ONCE("VERIFY_RELEVANT_LIGHT_HEAP is True");
#endif
									switch (light_type) {
										case RSE::LIGHT_OMNI: {
											if (omni_count < max_lights_per_mesh) {
												// We have room to just add it, and track the score and where it goes.
												omni_score_idx.push_back(Pair(light_inst_score, omni_count));
												geom->geometry_instance->pair_light_instance(light->instance, light_type, omni_count++);
											} else {
												if (omni_needs_heap) {
													// We need to make this a heap one time.
													heapify.make_heap(0, omni_count, &omni_score_idx[0]);
													omni_needs_heap = false;
												}
												if (light_inst_score < omni_score_idx[0].first) {
#if VERIFY_RELEVANT_LIGHT_HEAP
													// The [0] element should have the max score.
													for (uint32_t vi = 1; vi < max_lights_per_mesh; ++vi) {
														if (omni_score_idx[vi].first > omni_score_idx[0].first) {
															ERR_PRINT_ONCE("Relevant Omni Light Heap Error");
														}
													}
#endif
													uint32_t replace_index = omni_score_idx[0].second;
													geom->geometry_instance->pair_light_instance(light->instance, light_type, replace_index);
													heapify.adjust_heap(0, 0, omni_count, Pair(light_inst_score, replace_index), &omni_score_idx[0]);
												}
											}
										} break;
										case RSE::LIGHT_SPOT: {
											if (spot_count < max_lights_per_mesh) {
												// We have room to just add it, and track the score and where it goes.
												spot_score_idx.push_back(Pair(light_inst_score, spot_count));
												geom->geometry_instance->pair_light_instance(light->instance, light_type, spot_count++);
											} else {
												if (spot_needs_heap) {
													// We need to make this a heap one time.
													heapify.make_heap(0, spot_count, &spot_score_idx[0]);
													spot_needs_heap = false;
												}
												if (light_inst_score < spot_score_idx[0].first) {
#if VERIFY_RELEVANT_LIGHT_HEAP
													// The [0] element should have the max score.
													for (uint32_t vi = 1; vi < max_lights_per_mesh; ++vi) {
														if (spot_score_idx[vi].first > spot_score_idx[0].first) {
															ERR_PRINT_ONCE("Relevant Spot Light Heap Error");
														}
													}
#endif
													uint32_t replace_index = spot_score_idx[0].second;
													geom->geometry_instance->pair_light_instance(light->instance, light_type, replace_index);
													heapify.adjust_heap(0, 0, spot_count, Pair(light_inst_score, replace_index), &spot_score_idx[0]);
												}
											}
										} break;
										case RSE::LIGHT_AREA: {
											if (area_count < max_lights_per_mesh) {
												// We have room to just add it, and track the score and where it goes.
												area_score_idx.push_back(Pair(light_inst_score, area_count));
												geom->geometry_instance->pair_light_instance(light->instance, light_type, area_count++);
											} else {
												if (area_needs_heap) {
													// We need to make this a heap one time.
													heapify.make_heap(0, area_count, &area_score_idx[0]);
													area_needs_heap = false;
												}
												if (light_inst_score < area_score_idx[0].first) {
#if VERIFY_RELEVANT_LIGHT_HEAP
													// The [0] element should have the max score.
													for (uint32_t vi = 1; vi < max_lights_per_mesh; ++vi) {
														if (area_score_idx[vi].first > area_score_idx[0].first) {
															ERR_PRINT_ONCE("Relevant Area Light Heap Error");
														}
													}
#endif
													uint32_t replace_index = area_score_idx[0].second;
													geom->geometry_instance->pair_light_instance(light->instance, light_type, replace_index);
													heapify.adjust_heap(0, 0, area_count, Pair(light_inst_score, replace_index), &area_score_idx[0]);
												}
											}
										} break;
										default:
											break;
									}
								}
							}
						}
						idata.flags &= ~InstanceData::FLAG_GEOM_LIGHTING_DIRTY;
					}

					if (idata.flags & InstanceData::FLAG_GEOM_PROJECTOR_SOFTSHADOW_DIRTY) {
						InstanceGeometryData *geom = static_cast<InstanceGeometryData *>(idata.instance->base_data);

						ERR_FAIL_NULL(geom->geometry_instance);
						cull_data.cull->lock.lock();
						geom->geometry_instance->set_softshadow_projector_pairing(geom->softshadow_count > 0, geom->projector_count > 0);
						cull_data.cull->lock.unlock();
						idata.flags &= ~InstanceData::FLAG_GEOM_PROJECTOR_SOFTSHADOW_DIRTY;
					}

					if (geometry_instance_pair_mask & (1 << RSE::INSTANCE_REFLECTION_PROBE) && (idata.flags & InstanceData::FLAG_GEOM_REFLECTION_DIRTY)) {
						InstanceGeometryData *geom = static_cast<InstanceGeometryData *>(idata.instance->base_data);
						uint32_t idx = 0;

						for (const Instance *E : geom->reflection_probes) {
							InstanceReflectionProbeData *reflection_probe = static_cast<InstanceReflectionProbeData *>(E->base_data);

							instance_pair_buffer[idx++] = reflection_probe->instance;
							if (idx == MAX_INSTANCE_PAIRS) {
								break;
							}
						}

						ERR_FAIL_NULL(geom->geometry_instance);
						geom->geometry_instance->pair_reflection_probe_instances(instance_pair_buffer, idx);
						idata.flags &= ~InstanceData::FLAG_GEOM_REFLECTION_DIRTY;
					}

					if (geometry_instance_pair_mask & (1 << RSE::INSTANCE_DECAL) && (idata.flags & InstanceData::FLAG_GEOM_DECAL_DIRTY)) {
						InstanceGeometryData *geom = static_cast<InstanceGeometryData *>(idata.instance->base_data);
						uint32_t idx = 0;

						for (const Instance *E : geom->decals) {
							InstanceDecalData *decal = static_cast<InstanceDecalData *>(E->base_data);

							instance_pair_buffer[idx++] = decal->instance;
							if (idx == MAX_INSTANCE_PAIRS) {
								break;
							}
						}

						ERR_FAIL_NULL(geom->geometry_instance);
						geom->geometry_instance->pair_decal_instances(instance_pair_buffer, idx);

						idata.flags &= ~InstanceData::FLAG_GEOM_DECAL_DIRTY;
					}

					if (idata.flags & InstanceData::FLAG_GEOM_VOXEL_GI_DIRTY) {
						InstanceGeometryData *geom = static_cast<InstanceGeometryData *>(idata.instance->base_data);
						uint32_t idx = 0;
						for (const Instance *E : geom->voxel_gi_instances) {
							InstanceVoxelGIData *voxel_gi = static_cast<InstanceVoxelGIData *>(E->base_data);

							instance_pair_buffer[idx++] = voxel_gi->probe_instance;
							if (idx == MAX_INSTANCE_PAIRS) {
								break;
							}
						}

						ERR_FAIL_NULL(geom->geometry_instance);
						geom->geometry_instance->pair_voxel_gi_instances(instance_pair_buffer, idx);

						idata.flags &= ~InstanceData::FLAG_GEOM_VOXEL_GI_DIRTY;
					}

					if ((idata.flags & InstanceData::FLAG_LIGHTMAP_CAPTURE) && idata.instance->last_frame_pass != frame_number && !idata.instance->lightmap_target_sh.is_empty() && !idata.instance->lightmap_sh.is_empty()) {
						InstanceGeometryData *geom = static_cast<InstanceGeometryData *>(idata.instance->base_data);
						Color *sh = idata.instance->lightmap_sh.ptrw();
						const Color *target_sh = idata.instance->lightmap_target_sh.ptr();
						for (uint32_t j = 0; j < 9; j++) {
							sh[j] = sh[j].lerp(target_sh[j], MIN(1.0, lightmap_probe_update_speed));
						}
						ERR_FAIL_NULL(geom->geometry_instance);
						cull_data.cull->lock.lock();
						geom->geometry_instance->set_lightmap_capture(sh);
						cull_data.cull->lock.unlock();
						idata.instance->last_frame_pass = frame_number;
					}

					if (keep) {
						cull_result.geometry_instances.push_back(idata.instance_geometry);
					}
				}
			}

			if (cull_data.cull->shadow_count > 0) {
				const uint32_t base_type = idata.flags & InstanceData::FLAG_BASE_TYPE_MASK;
				if (!scene_only_particles && ((1u << base_type) & RSE::INSTANCE_GEOMETRY_MASK) && (idata.flags & InstanceData::FLAG_CAST_SHADOWS) &&
						(!external_particles || static_cast<InstanceGeometryData *>(idata.instance->base_data)->can_cast_shadows)) {
					for (uint32_t j = 0; j < cull_data.cull->shadow_count; j++) {
						const Cull::Shadow &shadow = cull_data.cull->shadows[j];
						if ((LAYER_CHECK & shadow.caster_mask) == 0) {
							continue;
						}
						if (likely(shadow.ortho_fast_valid)) {
							const real_t *b = cull_data.scenario->instance_aabbs[i].bounds;
							real_t proj[6];
							bool in_union = true;
							for (int p = 0; p < 6; p++) {
								const uint32_t *s = shadow.axis_signs[p].signs;
								proj[p] = shadow.axis_normals[p].x * b[s[0]] + shadow.axis_normals[p].y * b[s[1]] + shadow.axis_normals[p].z * b[s[2]];
								if (proj[p] - shadow.union_d[p] >= 0.0) {
									in_union = false;
									break;
								}
							}
							if (!in_union) {
								continue;
							}
							for (uint32_t k = 0; k < shadow.cascade_count; k++) {
								const real_t *cd = shadow.cascade_d[k];
								if (proj[0] - cd[0] >= 0.0 || proj[1] - cd[1] >= 0.0 || proj[2] - cd[2] >= 0.0 ||
										proj[3] - cd[3] >= 0.0 || proj[4] - cd[4] >= 0.0 || proj[5] - cd[5] >= 0.0) {
									continue;
								}
								if (!unified_lighting && !light_culler->cull_directional_light(cull_data.scenario->instance_aabbs[i], j, k, in_camera_frustum)) { // pass the cascade index
									continue;
								}
								if (VIS_CHECK) {
									cull_result.directional_shadows[j].cascade_geometry_instances[k].push_back(idata.instance_geometry);
									mesh_visible = true;
								}
							}
						} else {
							for (uint32_t k = 0; k < shadow.cascade_count; k++) {
								if (!unified_lighting && !light_culler->cull_directional_light(cull_data.scenario->instance_aabbs[i], j, k, in_camera_frustum)) { // pass the cascade index
									continue;
								}
								if (IN_FRUSTUM(shadow.cascades[k].frustum) && VIS_CHECK) {
									cull_result.directional_shadows[j].cascade_geometry_instances[k].push_back(idata.instance_geometry);
									mesh_visible = true;
								}
							}
						}
					}
				}
			}
		}

		for (uint32_t j = 0; j < cull_data.cull->sdfgi.region_count; j++) {
			if (cull_data.scenario->instance_aabbs[i].in_aabb(cull_data.cull->sdfgi.region_aabb[j]) &&
					(!cull_data.cull->sdfgi.world_probe_region || (!HIDDEN_BY_VISIBILITY_CHECKS && VIS_CHECK))) {
				uint32_t base_type = idata.flags & InstanceData::FLAG_BASE_TYPE_MASK;

				if (cull_data.cull->sdfgi.world_probe_region && ((1u << base_type) & (RSE::INSTANCE_GEOMETRY_MASK | (1u << RSE::INSTANCE_LIGHT)))) {
					cull_result.world_region_layers |= idata.layer_mask;
				}
				if (base_type == RSE::INSTANCE_LIGHT) {
					InstanceLightData *instance_light = (InstanceLightData *)idata.instance->base_data;
					const bool collect_light = cull_data.cull->sdfgi.world_probe_region ? (cull_data.visible_layers & idata.layer_mask) != 0 : (instance_light->bake_mode == RSE::LIGHT_BAKE_STATIC && cull_data.cull->sdfgi.region_cascade[j] <= instance_light->max_sdfgi_cascade);
					if (collect_light) {
						if (sdfgi_last_light_index != i || sdfgi_last_light_cascade != cull_data.cull->sdfgi.region_cascade[j]) {
							sdfgi_last_light_index = i;
							sdfgi_last_light_cascade = cull_data.cull->sdfgi.region_cascade[j];
							cull_result.sdfgi_cascade_lights[sdfgi_last_light_cascade].push_back(instance_light->instance);
						}
					}
				} else if (!scene_only_particles && ((1 << base_type) & RSE::INSTANCE_GEOMETRY_MASK)) {
					const bool collect_surface = cull_data.cull->sdfgi.world_probe_region ? !(idata.flags & InstanceData::FLAG_CAST_SHADOWS_ONLY) : (idata.flags & InstanceData::FLAG_USES_BAKED_LIGHT) != 0;
					if (collect_surface && (cull_data.visible_layers & idata.layer_mask)) {
						cull_result.sdfgi_region_geometry_instances[j].push_back(idata.instance_geometry);
						mesh_visible = true;
					}
				}
			}
		}

#undef HIDDEN_BY_VISIBILITY_CHECKS
#undef LAYER_CHECK
#undef IN_FRUSTUM
#undef VIS_RANGE_CHECK
#undef VIS_PARENT_CHECK
#undef VIS_CHECK
#undef OCCLUSION_CULLED

		if (mesh_visible && cull_data.scenario->instance_data[i].flags & InstanceData::FLAG_USES_MESH_INSTANCE) {
			cull_result.mesh_instances.push_back(cull_data.scenario->instance_data[i].instance->mesh_instance);
		}
	}
}

void RendererSceneCull::_scene_particles_set_view_axis(RID p_particles, const Vector3 &p_axis, const Vector3 &p_up_axis) {
	if (!RSG::particles_storage->particles_is_external(p_particles)) {
		RSG::particles_storage->particles_set_view_axis(p_particles, p_axis, p_up_axis);
	}
}

void RendererSceneCull::_render_scene(const RendererSceneRender::CameraData *p_camera_data, const Ref<RenderSceneBuffers> &p_render_buffers, RID p_environment, RID p_force_camera_attributes, RID p_compositor, uint32_t p_visible_layers, RID p_scenario, RID p_viewport, RID p_shadow_atlas, RID p_reflection_probe, int p_reflection_probe_pass, float p_screen_mesh_lod_threshold, float p_window_output_max_value, bool p_using_shadows, RenderingServerTypes::RenderInfo *r_render_info) {
	const auto quality = unified_lighting ? RendererEnvironmentStorage::get_singleton()->environment_get_unified_lighting(p_environment) : RendererEnvironmentStorage::UnifiedLighting();

	Instance *render_reflection_probe = instance_owner.get_or_null(p_reflection_probe); //if null, not rendering to it

	// Prepare the light - camera volume culling system.
	light_culler->prepare_camera(p_camera_data->main_transform, p_camera_data->main_projection);

	Scenario *scenario = scenario_owner.get_or_null(p_scenario);
	Vector3 camera_position = p_camera_data->main_transform.origin;

	ERR_FAIL_COND(p_render_buffers.is_null());

	render_pass++;

	scene_render->set_scene_pass(render_pass);

	if (p_reflection_probe.is_null()) {
		//no rendering code here, this is only to set up what needs to be done, request regions, etc.
		scene_render->sdfgi_update(p_render_buffers, p_environment, camera_position); //update conditions for SDFGI (whether its used or not)
	}

	RENDER_TIMESTAMP("Update Visibility Dependencies");

	if (scenario->instance_visibility.get_bin_count() > 0) {
		if (!scenario->viewport_visibility_masks.has(p_viewport)) {
			scenario_add_viewport_visibility_mask(scenario->self, p_viewport);
		}

		VisibilityCullData visibility_cull_data;
		visibility_cull_data.scenario = scenario;
		visibility_cull_data.viewport_mask = scenario->viewport_visibility_masks[p_viewport];
		visibility_cull_data.camera_position = camera_position;

		for (int i = scenario->instance_visibility.get_bin_count() - 1; i > 0; i--) { // We skip bin 0
			visibility_cull_data.cull_offset = scenario->instance_visibility.get_bin_start(i);
			visibility_cull_data.cull_count = scenario->instance_visibility.get_bin_size(i);

			if (visibility_cull_data.cull_count == 0) {
				continue;
			}

			if (visibility_cull_data.cull_count > thread_cull_threshold) {
				WorkerThreadPool::GroupID group_task = WorkerThreadPool::get_singleton()->add_template_group_task(this, &RendererSceneCull::_visibility_cull_threaded, &visibility_cull_data, cull_thread_count, -1, true, SNAME("VisibilityCullInstances"));
				WorkerThreadPool::get_singleton()->wait_for_group_task_completion(group_task);
			} else {
				_visibility_cull(visibility_cull_data, visibility_cull_data.cull_offset, visibility_cull_data.cull_offset + visibility_cull_data.cull_count);
			}
		}
	}

	RENDER_TIMESTAMP("Cull 3D Scene");

	//rasterizer->set_camera(p_camera_data->main_transform, p_camera_data.main_projection, p_camera_data.is_orthogonal);

	/* STEP 2 - CULL */

	Vector<Plane> planes = p_camera_data->main_projection.get_projection_planes(p_camera_data->main_transform);
	cull.frustum = Frustum(planes);

	Vector<RID> directional_lights;
	// directional lights
	{
		cull.shadow_count = 0;

		Vector<Instance *> lights_with_shadow;

		for (Instance *E : scenario->directional_lights) {
			if (!E->visible || !(E->layer_mask & p_visible_layers)) {
				continue;
			}

			if (directional_lights.size() >= RendererSceneRender::MAX_DIRECTIONAL_LIGHTS) {
				break;
			}

			InstanceLightData *light = static_cast<InstanceLightData *>(E->base_data);

			//check shadow..

			if (light) {
				if (p_using_shadows && quality.directional_shadows && p_shadow_atlas.is_valid() && RSG::light_storage->light_has_shadow(E->base) && !(RSG::light_storage->light_get_type(E->base) == RSE::LIGHT_DIRECTIONAL && RSG::light_storage->light_directional_get_sky_mode(E->base) == RSE::LIGHT_DIRECTIONAL_SKY_MODE_SKY_ONLY)) {
					lights_with_shadow.push_back(E);
				}
				//add to list
				directional_lights.push_back(light->instance);
			}
		}

		RSG::light_storage->set_directional_shadow_count(lights_with_shadow.size());

		const int distribution = quality.cascade_distribution;
		const bool near_first = distribution < 0 ? directional_shadow_near_first : distribution != 0;
		const bool sdsm = distribution < 0 ? directional_shadow_sdsm : distribution == 2;
		Vector2 receiver_depths;
		const Vector2 *receiver_distribution = nullptr;
		if (sdsm && p_reflection_probe.is_null() && !p_camera_data->is_orthogonal && p_camera_data->view_count == 1 &&
				p_camera_data->main_projection[2].x == 0.0 && p_camera_data->main_projection[2].y == 0.0) {
			for (Instance *light : lights_with_shadow) {
				if (RSG::light_storage->light_directional_get_shadow_mode(light->base) == RSE::LIGHT_DIRECTIONAL_SHADOW_PARALLEL_4_SPLITS) {
					receiver_depths = scene_render->get_shadow_receiver_depths(p_render_buffers, p_scenario, p_visible_layers, *p_camera_data);
					receiver_distribution = &receiver_depths;
					break;
				}
			}
		}
		for (int i = 0; i < lights_with_shadow.size(); i++) {
			_light_instance_setup_directional_shadow(i, lights_with_shadow[i], p_camera_data->main_transform, p_camera_data->main_projection, p_camera_data->is_orthogonal, p_camera_data->vaspect, near_first, receiver_distribution);
		}
	}

	{ //sdfgi
		cull.sdfgi.region_count = 0;
		cull.sdfgi.world_probe_region = false;

		if (p_reflection_probe.is_null()) {
			cull.sdfgi.cascade_light_count = 0;

			uint32_t prev_cascade = 0xFFFFFFFF;
			uint32_t pending_region_count = scene_render->sdfgi_get_pending_region_count(p_render_buffers);

			for (uint32_t i = 0; i < pending_region_count; i++) {
				cull.sdfgi.region_aabb[i] = scene_render->sdfgi_get_pending_region_bounds(p_render_buffers, i);
				uint32_t region_cascade = scene_render->sdfgi_get_pending_region_cascade(p_render_buffers, i);
				cull.sdfgi.region_cascade[i] = region_cascade;

				if (region_cascade != prev_cascade) {
					cull.sdfgi.cascade_light_index[cull.sdfgi.cascade_light_count] = region_cascade;
					cull.sdfgi.cascade_light_count++;
					prev_cascade = region_cascade;
				}
			}

			cull.sdfgi.region_count = pending_region_count;
			const AABB probe_region = scene_render->get_world_probe_region(p_render_buffers, p_scenario, p_environment, p_visible_layers, camera_position);
			if (probe_region.has_volume()) {
				DEV_ASSERT(pending_region_count == 0);
				cull.sdfgi.world_probe_region = true;
				cull.sdfgi.region_count = 1;
				cull.sdfgi.region_aabb[0] = probe_region;
				cull.sdfgi.region_cascade[0] = 0;
				cull.sdfgi.cascade_light_index[0] = 0;
				cull.sdfgi.cascade_light_count = 1;
			}
		}
	}

	scene_cull_result.clear();

	if (unified_lighting && !scenario->local_fog.is_empty()) {
		Vector3 corners[8];
		p_camera_data->main_projection.get_endpoints(p_camera_data->main_transform, corners);
		auto collect = [&](void *p_leaf) {
			const Instance *instance = static_cast<const Instance *>(p_leaf);
			if ((instance->layer_mask & p_visible_layers) && InstanceBounds(instance->transformed_aabb).in_frustum(cull.frustum)) {
				auto *fog = static_cast<const InstanceFogVolumeData *>(instance->base_data);
				scene_cull_result.fog_volumes.push_back(fog->instance);
				return scene_cull_result.fog_volumes.size() == 64;
			}
			return false;
		};
		scenario->local_fog.convex_query(planes.ptr(), planes.size(), corners, 8, collect);
	}

	{
		uint64_t cull_from = 0;
		uint64_t cull_to = scenario->instance_data.size();

		CullData cull_data;

		//prepare for eventual thread usage
		cull_data.cull = &cull;
		cull_data.scenario = scenario;
		cull_data.shadow_atlas = quality.local_shadows ? p_shadow_atlas : RID();
		cull_data.local_reflections = quality.local_reflections;
		cull_data.cam_transform = p_camera_data->main_transform;
		cull_data.visible_layers = p_visible_layers;
		cull_data.render_reflection_probe = render_reflection_probe;
		cull_data.occlusion_buffer = RendererSceneOcclusionCull::get_singleton()->buffer_get_ptr(p_viewport);
		cull_data.camera_matrix = &p_camera_data->main_projection;
		cull_data.visibility_viewport_mask = scenario->viewport_visibility_masks.has(p_viewport) ? scenario->viewport_visibility_masks[p_viewport] : 0;
#ifdef DEBUG_CULL_TIME
		uint64_t time_from = OS::get_singleton()->get_ticks_usec();
#endif

		if (cull_to > thread_cull_threshold) {
			//multiple threads
			for (InstanceCullResult &thread : scene_cull_result_threads) {
				thread.clear();
			}

			WorkerThreadPool::GroupID group_task = WorkerThreadPool::get_singleton()->add_template_group_task(this, &RendererSceneCull::_scene_cull_threaded, &cull_data, scene_cull_result_threads.size(), -1, true, SNAME("RenderCullInstances"));
			WorkerThreadPool::get_singleton()->wait_for_group_task_completion(group_task);

			for (InstanceCullResult &thread : scene_cull_result_threads) {
				scene_cull_result.append_from(thread);
			}

		} else {
			//single threaded
			_scene_cull(cull_data, scene_cull_result, cull_from, cull_to);
		}

#ifdef DEBUG_CULL_TIME
		static float time_avg = 0;
		static uint32_t time_count = 0;
		time_avg += double(OS::get_singleton()->get_ticks_usec() - time_from) / 1000.0;
		time_count++;
		print_line("time taken: " + rtos(time_avg / time_count));
#endif

		if (scene_cull_result.mesh_instances.size()) {
			for (uint64_t i = 0; i < scene_cull_result.mesh_instances.size(); i++) {
				RSG::mesh_storage->mesh_instance_check_for_update(scene_cull_result.mesh_instances[i]);
			}
			RSG::mesh_storage->update_mesh_instances();
		}
	}

	//render shadows

	max_shadows_used = 0;

	if (p_using_shadows) { //setup shadow maps

		// Directional Shadows

		for (uint32_t i = 0; i < cull.shadow_count; i++) {
			for (uint32_t j = 0; j < cull.shadows[i].cascade_count; j++) {
				const Cull::Shadow::Cascade &c = cull.shadows[i].cascades[j];
				//			print_line("shadow " + itos(i) + " cascade " + itos(j) + " elements: " + itos(c.cull_result.size()));
				RSG::light_storage->light_instance_set_shadow_transform(cull.shadows[i].light_instance, c.projection, c.transform, c.zfar, c.split, j, c.shadow_texel_size, c.bias_scale, c.range_begin, c.uv_scale);
				if (max_shadows_used == MAX_UPDATE_SHADOWS) {
					continue;
				}
				render_shadow_data[max_shadows_used].light = cull.shadows[i].light_instance;
				render_shadow_data[max_shadows_used].scenario = p_scenario;
				render_shadow_data[max_shadows_used].pass = j;
				render_shadow_data[max_shadows_used].static_version = 0;
				render_shadow_data[max_shadows_used].static_instance_count = UINT32_MAX;
				render_shadow_data[max_shadows_used].has_dynamic_casters = false;
				render_shadow_data[max_shadows_used].instances.merge_unordered(scene_cull_result.directional_shadows[i].cascade_geometry_instances[j]);
				max_shadows_used++;
			}
		}

		// Positional Shadows
		for (uint32_t i = 0; i < (uint32_t)scene_cull_result.lights.size(); i++) {
			Instance *ins = scene_cull_result.lights[i];

			if (!quality.local_shadows || (!quality.area_shadows && RSG::light_storage->light_get_type(ins->base) == RSE::LIGHT_AREA) || !p_shadow_atlas.is_valid()) {
				continue;
			}

			InstanceLightData *light = static_cast<InstanceLightData *>(ins->base_data);

			if (!RSG::light_storage->light_instance_is_shadow_visible_at_position(light->instance, camera_position)) {
				continue;
			}

			// Only use camera-independent zeros here. Keep the pairings and leave a
			// full update pending even if the atlas still owns a clean shadow.
			if (unified_lighting && RSG::light_storage->light_has_zero_emission(ins->base)) {
				bool skip = true;
				for (const Instance *receiver : light->geometries) {
					const InstanceGeometryData *geom = static_cast<const InstanceGeometryData *>(receiver->base_data);
					if (!geom->geometry_instance->can_ignore_zero_emission_lights()) {
						skip = false;
						break;
					}
				}
				if (skip) {
					light->request_full_shadow_update();
					continue;
				}
			}

			float coverage = 0.f;

			{ //compute coverage

				Transform3D cam_xf = p_camera_data->main_transform;
				float zn = p_camera_data->main_projection.get_z_near();
				Plane p(-cam_xf.basis.get_column(2), cam_xf.origin + cam_xf.basis.get_column(2) * -zn); //camera near plane

				// near plane half width and height
				Vector2 vp_half_extents = p_camera_data->main_projection.get_viewport_half_extents();

				switch (RSG::light_storage->light_get_type(ins->base)) {
					case RSE::LIGHT_OMNI: {
						float radius = RSG::light_storage->light_get_param(ins->base, RSE::LIGHT_PARAM_RANGE);

						//get two points parallel to near plane
						Vector3 points[2] = {
							ins->transform.origin,
							ins->transform.origin + cam_xf.basis.get_column(0) * radius
						};

						if (!p_camera_data->is_orthogonal) {
							//if using perspetive, map them to near plane
							for (int j = 0; j < 2; j++) {
								if (p.distance_to(points[j]) < 0) {
									points[j].z = -zn; //small hack to keep size constant when hitting the screen
								}

								p.intersects_segment(cam_xf.origin, points[j], &points[j]); //map to plane
							}
						}

						float screen_diameter = points[0].distance_to(points[1]) * 2;
						coverage = screen_diameter / (vp_half_extents.x + vp_half_extents.y);
					} break;
					case RSE::LIGHT_SPOT: {
						float radius = RSG::light_storage->light_get_param(ins->base, RSE::LIGHT_PARAM_RANGE);
						float angle = RSG::light_storage->light_get_param(ins->base, RSE::LIGHT_PARAM_SPOT_ANGLE);

						float w = radius * Math::sin(Math::deg_to_rad(angle));
						float d = radius * Math::cos(Math::deg_to_rad(angle));

						Vector3 base = ins->transform.origin - ins->transform.basis.get_column(2).normalized() * d;

						Vector3 points[2] = {
							base,
							base + cam_xf.basis.get_column(0) * w
						};

						if (!p_camera_data->is_orthogonal) {
							//if using perspetive, map them to near plane
							for (int j = 0; j < 2; j++) {
								if (p.distance_to(points[j]) < 0) {
									points[j].z = -zn; //small hack to keep size constant when hitting the screen
								}

								p.intersects_segment(cam_xf.origin, points[j], &points[j]); //map to plane
							}
						}

						float screen_diameter = points[0].distance_to(points[1]) * 2;
						coverage = screen_diameter / (vp_half_extents.x + vp_half_extents.y);

					} break;
					case RSE::LIGHT_AREA: {
						float diagonal = RSG::light_storage->light_area_get_size(ins->base).length();
						float radius = RSG::light_storage->light_get_param(ins->base, RSE::LIGHT_PARAM_RANGE) + diagonal;

						//get two points parallel to near plane
						Vector3 points[2] = {
							ins->transform.origin,
							ins->transform.origin + cam_xf.basis.get_column(0) * radius
						};

						if (!p_camera_data->is_orthogonal) {
							//if using perspetive, map them to near plane
							for (int j = 0; j < 2; j++) {
								if (p.distance_to(points[j]) < 0) {
									points[j].z = -zn; //small hack to keep size constant when hitting the screen
								}

								p.intersects_segment(cam_xf.origin, points[j], &points[j]); //map to plane
							}
						}

						float screen_diameter = points[0].distance_to(points[1]) * 2;
						coverage = screen_diameter / (vp_half_extents.x + vp_half_extents.y);
					} break;
					default: {
						ERR_PRINT("Invalid Light Type");
					}
				}
			}

			// We can detect whether multiple cameras are hitting this light, whether or not the shadow is dirty,
			// so that we can turn off tighter caster culling.
			light->detect_light_intersects_multiple_cameras(Engine::get_singleton()->get_frames_drawn());

			if (light->is_shadow_dirty()) {
				// Dirty shadows have no need to be drawn if
				// the light volume doesn't intersect the camera frustum.

				// Returns false if the entire light can be culled.
				bool allow_redraw = light_culler->prepare_regular_light(*ins);

				// Directional lights aren't handled here, _light_instance_update_shadow is called from elsewhere.
				// Checking for this in case this changes, as this is assumed.
				DEV_CHECK_ONCE(RSG::light_storage->light_get_type(ins->base) != RSE::LIGHT_DIRECTIONAL);

				// Tighter caster culling to the camera frustum should work correctly with multiple viewports + cameras.
				// The first camera will cull tightly, but if the light is present on more than 1 camera, the second will
				// do a full render, and mark the light as non-dirty.
				// There is however a cost to tighter shadow culling in this situation (2 shadow updates in 1 frame),
				// so we should detect this and switch off tighter caster culling automatically.
				// This is done in the logic for `decrement_shadow_dirty()`.
				if (allow_redraw) {
					light->last_version++;
					light->decrement_shadow_dirty();
				}
			}

			bool redraw = RSG::light_storage->shadow_atlas_update_light(p_shadow_atlas, light->instance, coverage, light->last_version);

			if (redraw && max_shadows_used < MAX_UPDATE_SHADOWS) {
				//must redraw!
				RENDER_TIMESTAMP("> Render Light3D " + itos(i));
				bool animated_only = false;
				if (_light_instance_update_shadow(ins, p_camera_data->main_transform, p_camera_data->main_projection, p_camera_data->is_orthogonal, p_camera_data->vaspect, p_shadow_atlas, scenario, p_screen_mesh_lod_threshold, p_visible_layers, &animated_only)) {
					if (animated_only) {
						light->request_full_shadow_update();
					} else {
						light->make_shadow_dirty();
					}
				}
				RENDER_TIMESTAMP("< Render Light3D " + itos(i));
			} else {
				if (redraw) {
					light->make_shadow_dirty();
				}
			}
		}
	}

	//render SDFGI

	{
		// Q: Should this whole block be skipped if we're rendering our reflection probe?

		sdfgi_update_data.update_static = false;
		sdfgi_update_data.scenario = p_scenario;

		if (cull.sdfgi.region_count > 0) {
			//update regions
			for (uint32_t i = 0; i < cull.sdfgi.region_count; i++) {
				render_sdfgi_data[i].instances.merge_unordered(scene_cull_result.sdfgi_region_geometry_instances[i]);
				render_sdfgi_data[i].region = i;
				render_sdfgi_data[i].world_region_layers = scene_cull_result.world_region_layers;
			}
			//check if static lights were culled
			bool static_lights_culled = false;
			for (uint32_t i = 0; i < cull.sdfgi.cascade_light_count; i++) {
				if (scene_cull_result.sdfgi_cascade_lights[i].size()) {
					static_lights_culled = true;
					break;
				}
			}

			if (static_lights_culled) {
				sdfgi_update_data.static_cascade_count = cull.sdfgi.cascade_light_count;
				sdfgi_update_data.static_cascade_indices = cull.sdfgi.cascade_light_index;
				sdfgi_update_data.static_positional_lights = scene_cull_result.sdfgi_cascade_lights;
				sdfgi_update_data.update_static = true;
			}
		}

		if (p_reflection_probe.is_null()) {
			sdfgi_update_data.directional_lights = &directional_lights;
			sdfgi_update_data.positional_light_instances = scenario->dynamic_lights.ptr();
			sdfgi_update_data.positional_light_count = scenario->dynamic_lights.size();
		}
	}

	//append the directional lights to the lights culled
	for (int i = 0; i < directional_lights.size(); i++) {
		scene_cull_result.light_instances.push_back(directional_lights[i]);
	}

	RID camera_attributes;
	if (p_force_camera_attributes.is_valid()) {
		camera_attributes = p_force_camera_attributes;
	} else {
		camera_attributes = scenario->camera_attributes;
	}

	/* PROCESS GEOMETRY AND DRAW SCENE */

	RID occluders_tex;
	const RendererSceneRender::CameraData *prev_camera_data = p_camera_data;
	if (p_viewport.is_valid()) {
		occluders_tex = RSG::viewport->viewport_get_occluder_debug_texture(p_viewport);
		prev_camera_data = RSG::viewport->viewport_get_prev_camera_data(p_viewport);
	}

	RENDER_TIMESTAMP("Render 3D Scene");
	scene_render->render_scene(p_render_buffers, p_camera_data, prev_camera_data, scene_cull_result.geometry_instances, scene_cull_result.light_instances, scene_cull_result.reflections, scene_cull_result.voxel_gi_instances, scene_cull_result.decals, scene_cull_result.lightmaps, scene_cull_result.fog_volumes, p_environment, camera_attributes, p_compositor, p_shadow_atlas, occluders_tex, p_reflection_probe.is_valid() ? RID() : scenario->reflection_atlas, p_reflection_probe, p_reflection_probe_pass, p_screen_mesh_lod_threshold, render_shadow_data, max_shadows_used, render_sdfgi_data, cull.sdfgi.region_count, p_window_output_max_value, &sdfgi_update_data, r_render_info);

	if (p_viewport.is_valid()) {
		RendererViewport::Viewport::CameraSourceToken source_token;
		source_token.view_id = p_camera_data->source_view_id;
		source_token.view_epoch = p_camera_data->source_view_epoch;
		source_token.capture_ordinal = p_camera_data->source_capture_ordinal;
		if (RSG::viewport->viewport_get_presentation_key(p_viewport).view_id != 0) {
			RSG::viewport->viewport_stage_camera_data(p_viewport, p_camera_data, source_token);
		} else {
			RSG::viewport->viewport_set_prev_camera_data(p_viewport, p_camera_data);
		}
	}

	for (uint32_t i = 0; i < max_shadows_used; i++) {
		render_shadow_data[i].instances.clear();
	}
	max_shadows_used = 0;

	for (uint32_t i = 0; i < cull.sdfgi.region_count; i++) {
		render_sdfgi_data[i].instances.clear();
	}
}

RID RendererSceneCull::_render_get_environment(RID p_camera, RID p_scenario) {
	Camera *camera = camera_owner.get_or_null(p_camera);
	if (camera && scene_render->is_environment(camera->env)) {
		return camera->env;
	}

	Scenario *scenario = scenario_owner.get_or_null(p_scenario);
	if (!scenario) {
		return RID();
	}
	if (scene_render->is_environment(scenario->environment)) {
		return scenario->environment;
	}

	if (scene_render->is_environment(scenario->fallback_environment)) {
		return scenario->fallback_environment;
	}

	return RID();
}

RID RendererSceneCull::_render_get_compositor(RID p_camera, RID p_scenario) {
	Camera *camera = camera_owner.get_or_null(p_camera);
	if (camera && scene_render->is_compositor(camera->compositor)) {
		return camera->compositor;
	}

	Scenario *scenario = scenario_owner.get_or_null(p_scenario);
	if (scenario && scene_render->is_compositor(scenario->compositor)) {
		return scenario->compositor;
	}

	return RID();
}

void RendererSceneCull::render_empty_scene(const Ref<RenderSceneBuffers> &p_render_buffers, RID p_scenario, RID p_shadow_atlas, float p_window_output_max_value) {
#ifndef _3D_DISABLED
	Scenario *scenario = scenario_owner.get_or_null(p_scenario);

	RID environment;
	if (scenario->environment.is_valid()) {
		environment = scenario->environment;
	} else {
		environment = scenario->fallback_environment;
	}
	RID compositor = scenario->compositor;
	RENDER_TIMESTAMP("Render Empty 3D Scene");

	RendererSceneRender::CameraData camera_data;
	camera_data.set_camera(Transform3D(), Projection(), true, false);

	scene_render->render_scene(p_render_buffers, &camera_data, &camera_data, PagedArray<RenderGeometryInstance *>(), PagedArray<RID>(), PagedArray<RID>(), PagedArray<RID>(), PagedArray<RID>(), PagedArray<RID>(), PagedArray<RID>(), environment, RID(), compositor, p_shadow_atlas, RID(), scenario->reflection_atlas, RID(), 0, 0, nullptr, 0, nullptr, 0, p_window_output_max_value, nullptr);
#endif
}

bool RendererSceneCull::_render_reflection_probe_step(Instance *p_instance, int p_step) {
	InstanceReflectionProbeData *reflection_probe = static_cast<InstanceReflectionProbeData *>(p_instance->base_data);
	Scenario *scenario = p_instance->scenario;
	ERR_FAIL_NULL_V(scenario, true);

	RenderingServerDefault::redraw_request(); //update, so it updates in editor

	if (p_step == 0) {
		RID environment = scenario->environment.is_valid() ? scenario->environment : scenario->fallback_environment;
		Vector3 capture_origin = p_instance->transform.xform(RSG::light_storage->reflection_probe_get_origin_offset(p_instance->base));
		if (!scene_render->prepare_reflection_probe_sky(environment, reflection_probe->instance, capture_origin)) {
			return true; // Explicit provider failure: keep the previous complete atlas pixels.
		}
		if (!RSG::light_storage->reflection_probe_instance_begin_render(reflection_probe->instance, scenario->reflection_atlas)) {
			scene_render->finish_reflection_probe_sky();
			return true; // All full, no atlas entry to render to.
		}
	} else if (!RSG::light_storage->reflection_probe_has_atlas_index(reflection_probe->instance)) {
		// We don't have an atlas to render to, just round off.
		// This is likely due to the atlas being reset.
		// If so the probe will be marked as dirty and start over.
		return true;
	}

	if (p_step == 0) {
		static const Vector3 view_normals[6] = {
			Vector3(+1, 0, 0),
			Vector3(-1, 0, 0),
			Vector3(0, +1, 0),
			Vector3(0, -1, 0),
			Vector3(0, 0, +1),
			Vector3(0, 0, -1)
		};
		static const Vector3 view_up[6] = {
			Vector3(0, -1, 0),
			Vector3(0, -1, 0),
			Vector3(0, 0, +1),
			Vector3(0, 0, -1),
			Vector3(0, -1, 0),
			Vector3(0, -1, 0)
		};

		Vector3 probe_size = RSG::light_storage->reflection_probe_get_size(p_instance->base);
		Vector3 origin_offset = RSG::light_storage->reflection_probe_get_origin_offset(p_instance->base);
		float max_distance = RSG::light_storage->reflection_probe_get_origin_max_distance(p_instance->base);
		float atlas_size = RSG::light_storage->reflection_atlas_get_size(scenario->reflection_atlas);
		float mesh_lod_threshold = RSG::light_storage->reflection_probe_get_mesh_lod_threshold(p_instance->base) / atlas_size;
		bool use_shadows = RSG::light_storage->reflection_probe_renders_shadows(p_instance->base);
		RID shadow_atlas = use_shadows ? scenario->reflection_probe_shadow_atlas : RID();
		RID environment = scenario->environment.is_valid() ? scenario->environment : scenario->fallback_environment;
		Ref<RenderSceneBuffers> render_buffers = RSG::light_storage->reflection_probe_atlas_get_render_buffers(scenario->reflection_atlas);
		for (uint32_t face = 0; face < 6; face++) {
			// Compute distance from origin offset to the actual view distance limit.
			Vector3 edge = view_normals[face] * probe_size / 2;
			float distance = Math::abs(view_normals[face].dot(edge) - view_normals[face].dot(origin_offset));
			max_distance = MAX(max_distance, distance);

			// Render cubemap side.
			Projection cm;
			cm.set_perspective(90, 1, 0.01, max_distance);

			Transform3D local_view;
			local_view.set_look_at(origin_offset, origin_offset + view_normals[face], view_up[face]);

			RendererSceneRender::CameraData camera_data;
			Transform3D xform = p_instance->transform * local_view;
			camera_data.set_camera(xform, cm, false, false);

			RENDER_TIMESTAMP("Render ReflectionProbe, Face " + itos(face));
			_render_scene(&camera_data, render_buffers, environment, RID(), RID(), RSG::light_storage->reflection_probe_get_cull_mask(p_instance->base), p_instance->scenario->self, RID(), shadow_atlas, reflection_probe->instance, face, mesh_lod_threshold, use_shadows);
		}

		RSG::light_storage->reflection_probe_instance_end_render(reflection_probe->instance, scenario->reflection_atlas);
		scene_render->finish_reflection_probe_sky(true);
	} else {
		// Do roughness postprocess step until it believes it's done.
		RENDER_TIMESTAMP("Post-Process ReflectionProbe, Step " + itos(p_step));
		return RSG::light_storage->reflection_probe_instance_postprocess_step(reflection_probe->instance);
	}

	return false;
}

void RendererSceneCull::render_probes() {
	/* REFLECTION PROBES */

	SelfList<InstanceReflectionProbeData> *ref_probe = reflection_probe_render_list.first();
	Vector<SelfList<InstanceReflectionProbeData> *> done_list;

	bool busy = false;

	if (ref_probe) {
		RENDER_TIMESTAMP("Render ReflectionProbes");

		while (ref_probe) {
			SelfList<InstanceReflectionProbeData> *next = ref_probe->next();
			RID base = ref_probe->self()->owner->base;

			switch (RSG::light_storage->reflection_probe_get_update_mode(base)) {
				case RSE::REFLECTION_PROBE_UPDATE_ONCE: {
					if (busy) { // Already rendering something.
						break;
					}

					bool done = _render_reflection_probe_step(ref_probe->self()->owner, ref_probe->self()->render_step);
					if (done) {
						done_list.push_back(ref_probe);
					} else {
						ref_probe->self()->render_step++;
					}

					busy = true; // Do not render another one of this kind.
				} break;
				case RSE::REFLECTION_PROBE_UPDATE_ALWAYS: {
					int step = 0;
					bool done = false;
					while (!done) {
						done = _render_reflection_probe_step(ref_probe->self()->owner, step);
						step++;
					}

					done_list.push_back(ref_probe);
				} break;
			}

			ref_probe = next;
		}

		// Now remove from our list
		for (SelfList<InstanceReflectionProbeData> *rp : done_list) {
			reflection_probe_render_list.remove(rp);
		}
	}

	/* VOXEL GIS */

	SelfList<InstanceVoxelGIData> *voxel_gi = voxel_gi_update_list.first();

	if (voxel_gi) {
		RENDER_TIMESTAMP("Render VoxelGI");
	}

	while (voxel_gi) {
		SelfList<InstanceVoxelGIData> *next = voxel_gi->next();

		InstanceVoxelGIData *probe = voxel_gi->self();
		//Instance *instance_probe = probe->owner;

		//check if probe must be setup, but don't do if on the lighting thread

		bool cache_dirty = false;
		int cache_count = 0;
		{
			int light_cache_size = probe->light_cache.size();
			const InstanceVoxelGIData::LightCache *caches = probe->light_cache.ptr();
			const RID *instance_caches = probe->light_instances.ptr();

			int idx = 0; //must count visible lights
			for (Instance *E : probe->lights) {
				Instance *instance = E;
				InstanceLightData *instance_light = (InstanceLightData *)instance->base_data;
				if (!instance->visible) {
					continue;
				}
				if (cache_dirty) {
					//do nothing, since idx must count all visible lights anyway
				} else if (idx >= light_cache_size) {
					cache_dirty = true;
				} else {
					const InstanceVoxelGIData::LightCache *cache = &caches[idx];

					if (
							instance_caches[idx] != instance_light->instance ||
							cache->has_shadow != RSG::light_storage->light_has_shadow(instance->base) ||
							cache->type != RSG::light_storage->light_get_type(instance->base) ||
							cache->transform != instance->transform ||
							cache->color != RSG::light_storage->light_get_color(instance->base) ||
							cache->energy != RSG::light_storage->light_get_param(instance->base, RSE::LIGHT_PARAM_ENERGY) ||
							cache->intensity != RSG::light_storage->light_get_param(instance->base, RSE::LIGHT_PARAM_INTENSITY) ||
							cache->bake_energy != RSG::light_storage->light_get_param(instance->base, RSE::LIGHT_PARAM_INDIRECT_ENERGY) ||
							cache->radius != RSG::light_storage->light_get_param(instance->base, RSE::LIGHT_PARAM_RANGE) ||
							cache->attenuation != RSG::light_storage->light_get_param(instance->base, RSE::LIGHT_PARAM_ATTENUATION) ||
							cache->spot_angle != RSG::light_storage->light_get_param(instance->base, RSE::LIGHT_PARAM_SPOT_ANGLE) ||
							cache->spot_attenuation != RSG::light_storage->light_get_param(instance->base, RSE::LIGHT_PARAM_SPOT_ATTENUATION) ||
							cache->area_size != RSG::light_storage->light_area_get_size(instance->base) ||
							cache->area_normalize_energy != RSG::light_storage->light_area_get_normalize_energy(instance->base) ||
							cache->area_texture != RSG::light_storage->light_area_get_texture(instance->base)) {
						cache_dirty = true;
					}
				}

				idx++;
			}

			for (const Instance *instance : probe->owner->scenario->directional_lights) {
				InstanceLightData *instance_light = (InstanceLightData *)instance->base_data;
				if (!instance->visible) {
					continue;
				}
				if (cache_dirty) {
					//do nothing, since idx must count all visible lights anyway
				} else if (idx >= light_cache_size) {
					cache_dirty = true;
				} else {
					const InstanceVoxelGIData::LightCache *cache = &caches[idx];

					if (
							instance_caches[idx] != instance_light->instance ||
							cache->has_shadow != RSG::light_storage->light_has_shadow(instance->base) ||
							cache->type != RSG::light_storage->light_get_type(instance->base) ||
							cache->transform != instance->transform ||
							cache->color != RSG::light_storage->light_get_color(instance->base) ||
							cache->energy != RSG::light_storage->light_get_param(instance->base, RSE::LIGHT_PARAM_ENERGY) ||
							cache->intensity != RSG::light_storage->light_get_param(instance->base, RSE::LIGHT_PARAM_INTENSITY) ||
							cache->bake_energy != RSG::light_storage->light_get_param(instance->base, RSE::LIGHT_PARAM_INDIRECT_ENERGY) ||
							cache->radius != RSG::light_storage->light_get_param(instance->base, RSE::LIGHT_PARAM_RANGE) ||
							cache->attenuation != RSG::light_storage->light_get_param(instance->base, RSE::LIGHT_PARAM_ATTENUATION) ||
							cache->spot_angle != RSG::light_storage->light_get_param(instance->base, RSE::LIGHT_PARAM_SPOT_ANGLE) ||
							cache->spot_attenuation != RSG::light_storage->light_get_param(instance->base, RSE::LIGHT_PARAM_SPOT_ATTENUATION) ||
							cache->sky_mode != RSG::light_storage->light_directional_get_sky_mode(instance->base)) {
						cache_dirty = true;
					}
				}

				idx++;
			}

			if (idx != light_cache_size) {
				cache_dirty = true;
			}

			cache_count = idx;
		}

		bool update_lights = scene_render->voxel_gi_needs_update(probe->probe_instance);

		if (cache_dirty) {
			probe->light_cache.resize(cache_count);
			probe->light_instances.resize(cache_count);

			if (cache_count) {
				InstanceVoxelGIData::LightCache *caches = probe->light_cache.ptrw();
				RID *instance_caches = probe->light_instances.ptrw();

				int idx = 0; //must count visible lights
				for (Instance *E : probe->lights) {
					Instance *instance = E;
					InstanceLightData *instance_light = (InstanceLightData *)instance->base_data;
					if (!instance->visible) {
						continue;
					}

					InstanceVoxelGIData::LightCache *cache = &caches[idx];

					instance_caches[idx] = instance_light->instance;
					cache->has_shadow = RSG::light_storage->light_has_shadow(instance->base);
					cache->type = RSG::light_storage->light_get_type(instance->base);
					cache->transform = instance->transform;
					cache->color = RSG::light_storage->light_get_color(instance->base);
					cache->energy = RSG::light_storage->light_get_param(instance->base, RSE::LIGHT_PARAM_ENERGY);
					cache->intensity = RSG::light_storage->light_get_param(instance->base, RSE::LIGHT_PARAM_INTENSITY);
					cache->bake_energy = RSG::light_storage->light_get_param(instance->base, RSE::LIGHT_PARAM_INDIRECT_ENERGY);
					cache->radius = RSG::light_storage->light_get_param(instance->base, RSE::LIGHT_PARAM_RANGE);
					cache->attenuation = RSG::light_storage->light_get_param(instance->base, RSE::LIGHT_PARAM_ATTENUATION);
					cache->spot_angle = RSG::light_storage->light_get_param(instance->base, RSE::LIGHT_PARAM_SPOT_ANGLE);
					cache->spot_attenuation = RSG::light_storage->light_get_param(instance->base, RSE::LIGHT_PARAM_SPOT_ATTENUATION);
					cache->area_size = RSG::light_storage->light_area_get_size(instance->base);
					cache->area_normalize_energy = RSG::light_storage->light_area_get_normalize_energy(instance->base);
					cache->area_texture = RSG::light_storage->light_area_get_texture(instance->base);
					idx++;
				}
				for (const Instance *instance : probe->owner->scenario->directional_lights) {
					InstanceLightData *instance_light = (InstanceLightData *)instance->base_data;
					if (!instance->visible) {
						continue;
					}

					InstanceVoxelGIData::LightCache *cache = &caches[idx];

					instance_caches[idx] = instance_light->instance;
					cache->has_shadow = RSG::light_storage->light_has_shadow(instance->base);
					cache->type = RSG::light_storage->light_get_type(instance->base);
					cache->transform = instance->transform;
					cache->color = RSG::light_storage->light_get_color(instance->base);
					cache->energy = RSG::light_storage->light_get_param(instance->base, RSE::LIGHT_PARAM_ENERGY);
					cache->intensity = RSG::light_storage->light_get_param(instance->base, RSE::LIGHT_PARAM_INTENSITY);
					cache->bake_energy = RSG::light_storage->light_get_param(instance->base, RSE::LIGHT_PARAM_INDIRECT_ENERGY);
					cache->radius = RSG::light_storage->light_get_param(instance->base, RSE::LIGHT_PARAM_RANGE);
					cache->attenuation = RSG::light_storage->light_get_param(instance->base, RSE::LIGHT_PARAM_ATTENUATION);
					cache->spot_angle = RSG::light_storage->light_get_param(instance->base, RSE::LIGHT_PARAM_SPOT_ANGLE);
					cache->spot_attenuation = RSG::light_storage->light_get_param(instance->base, RSE::LIGHT_PARAM_SPOT_ATTENUATION);
					cache->sky_mode = RSG::light_storage->light_directional_get_sky_mode(instance->base);

					idx++;
				}
			}

			update_lights = true;
		}

		scene_cull_result.geometry_instances.clear();

		RID instance_pair_buffer[MAX_INSTANCE_PAIRS];

		for (Instance *E : probe->dynamic_geometries) {
			Instance *ins = E;
			if (!ins->visible) {
				continue;
			}
			InstanceGeometryData *geom = (InstanceGeometryData *)ins->base_data;

			if (ins->scenario && ins->array_index >= 0 && (ins->scenario->instance_data[ins->array_index].flags & InstanceData::FLAG_GEOM_VOXEL_GI_DIRTY)) {
				uint32_t idx = 0;
				for (const Instance *F : geom->voxel_gi_instances) {
					InstanceVoxelGIData *voxel_gi2 = static_cast<InstanceVoxelGIData *>(F->base_data);

					instance_pair_buffer[idx++] = voxel_gi2->probe_instance;
					if (idx == MAX_INSTANCE_PAIRS) {
						break;
					}
				}

				ERR_FAIL_NULL(geom->geometry_instance);
				geom->geometry_instance->pair_voxel_gi_instances(instance_pair_buffer, idx);

				ins->scenario->instance_data[ins->array_index].flags &= ~InstanceData::FLAG_GEOM_VOXEL_GI_DIRTY;
			}

			ERR_FAIL_NULL(geom->geometry_instance);
			if (ins->base_type != RSE::INSTANCE_PARTICLES || !RSG::particles_storage->particles_is_external_scene_only(ins->base)) {
				scene_cull_result.geometry_instances.push_back(geom->geometry_instance);
			}
		}

		scene_render->voxel_gi_update(probe->probe_instance, update_lights, probe->light_instances, scene_cull_result.geometry_instances);

		voxel_gi_update_list.remove(voxel_gi);

		voxel_gi = next;
	}
}

void RendererSceneCull::render_particle_colliders() {
	while (heightfield_particle_colliders_update_list.begin()) {
		Instance *hfpc = *heightfield_particle_colliders_update_list.begin();

		if (hfpc->scenario && hfpc->base_type == RSE::INSTANCE_PARTICLES_COLLISION && RSG::particles_storage->particles_collision_is_heightfield(hfpc->base)) {
			//update heightfield
			instance_cull_result.clear();
			scene_cull_result.geometry_instances.clear();

			struct CullAABB {
				PagedArray<Instance *> *result;
				uint32_t heightfield_mask;
				_FORCE_INLINE_ bool operator()(void *p_data) {
					Instance *p_instance = (Instance *)p_data;
					if (p_instance->layer_mask & heightfield_mask) {
						result->push_back(p_instance);
					}
					return false;
				}
			};

			CullAABB cull_aabb;
			cull_aabb.result = &instance_cull_result;
			cull_aabb.heightfield_mask = RSG::particles_storage->particles_collision_get_height_field_mask(hfpc->base);
			hfpc->scenario->indexers[Scenario::INDEXER_GEOMETRY].aabb_query(hfpc->transformed_aabb, cull_aabb);
			hfpc->scenario->indexers[Scenario::INDEXER_VOLUMES].aabb_query(hfpc->transformed_aabb, cull_aabb);

			for (int i = 0; i < (int)instance_cull_result.size(); i++) {
				Instance *instance = instance_cull_result[i];
				if (!instance || !((1 << instance->base_type) & (RSE::INSTANCE_GEOMETRY_MASK & (~(1 << RSE::INSTANCE_PARTICLES))))) { //all but particles to avoid self collision
					continue;
				}
				InstanceGeometryData *geom = static_cast<InstanceGeometryData *>(instance->base_data);
				ERR_FAIL_NULL(geom->geometry_instance);
				scene_cull_result.geometry_instances.push_back(geom->geometry_instance);
			}

			const InstanceParticlesCollisionData *collision = static_cast<const InstanceParticlesCollisionData *>(hfpc->base_data);
			scene_render->render_particle_collider_heightfield(collision->instance, hfpc->transform, scene_cull_result.geometry_instances);
		}
		heightfield_particle_colliders_update_list.remove(heightfield_particle_colliders_update_list.begin());
	}
}

void RendererSceneCull::_update_dirty_instance(Instance *p_instance) const {
	// The update item is removed before _update_instance; keep reentrant fact
	// reads unavailable until all native transform/bounds propagation completes.
	p_instance->native_scene_committed = false;
	if (p_instance->update_aabb) {
		_update_instance_aabb(p_instance);
	}

	if (p_instance->update_dependencies) {
		const bool external_particles = p_instance->base_type == RSE::INSTANCE_PARTICLES &&
				RSG::particles_storage->particles_is_external(p_instance->base);
		p_instance->dependency_tracker.update_begin();

		if (p_instance->base.is_valid()) {
			RSG::utilities->base_update_dependency(p_instance->base, &p_instance->dependency_tracker);
		}

		if (!external_particles && p_instance->material_override.is_valid()) {
			RSG::material_storage->material_update_dependency(p_instance->material_override, &p_instance->dependency_tracker);
		}

		if (!external_particles && p_instance->material_overlay.is_valid()) {
			RSG::material_storage->material_update_dependency(p_instance->material_overlay, &p_instance->dependency_tracker);
		}

		if (p_instance->base_type == RSE::INSTANCE_MESH) {
			//remove materials no longer used and un-own them

			int new_mat_count = RSG::mesh_storage->mesh_get_surface_count(p_instance->base);
			p_instance->materials.resize(new_mat_count);

			_instance_update_mesh_instance(p_instance);
		}

		if (p_instance->base_type == RSE::INSTANCE_PARTICLES && !external_particles) {
			// update the process material dependency

			RID particle_material = RSG::particles_storage->particles_get_process_material(p_instance->base);
			if (particle_material.is_valid()) {
				RSG::material_storage->material_update_dependency(particle_material, &p_instance->dependency_tracker);
			}
		}

		if ((1 << p_instance->base_type) & RSE::INSTANCE_GEOMETRY_MASK) {
			InstanceGeometryData *geom = static_cast<InstanceGeometryData *>(p_instance->base_data);

			const bool scene_only_particles = p_instance->base_type == RSE::INSTANCE_PARTICLES &&
					RSG::particles_storage->particles_is_external_scene_only(p_instance->base);
			bool can_cast_shadows = !scene_only_particles;
			bool is_animated = false;

			p_instance->instance_uniforms.materials_start();

			if (p_instance->cast_shadows == RSE::SHADOW_CASTING_SETTING_OFF) {
				can_cast_shadows = false;
			}

			if (external_particles) {
				RendererRD::ParticlesStorage::ExternalSceneMaterialFacts facts;
				auto *storage = RendererRD::ParticlesStorage::get_singleton();
				const Error observed = storage && storage == RSG::particles_storage ? storage->particles_external_scene_material_facts(p_instance->base, facts, +[](void *p_context, RID p_mesh, RID p_material) {
							Instance *instance = static_cast<Instance *>(p_context);
							RSG::utilities->base_update_dependency(p_mesh, &instance->dependency_tracker);
							RSG::material_storage->material_update_dependency(p_material, &instance->dependency_tracker);
							instance->instance_uniforms.materials_append(p_material); }, p_instance) : ERR_UNAVAILABLE;
				can_cast_shadows = can_cast_shadows && observed == OK && facts.casts_shadows;
				is_animated = observed == OK && facts.animated;
			} else if (p_instance->material_override.is_valid()) {
				if (!RSG::material_storage->material_casts_shadows(p_instance->material_override)) {
					can_cast_shadows = false;
				}
				is_animated = RSG::material_storage->material_is_animated(p_instance->material_override);
				p_instance->instance_uniforms.materials_append(p_instance->material_override);

				// Keep deletion notifications for hidden surface overrides. The instance
				// can outlive their materials when the whole-mesh override is cleared.
				for (const RID &surface_material : p_instance->materials.span()) {
					if (surface_material.is_valid()) {
						RSG::material_storage->material_update_dependency(surface_material, &p_instance->dependency_tracker);
					}
				}
			} else {
				if (p_instance->base_type == RSE::INSTANCE_MESH) {
					RID mesh = p_instance->base;

					if (mesh.is_valid()) {
						bool cast_shadows = false;

						for (int i = 0; i < p_instance->materials.size(); i++) {
							RID mat = p_instance->materials[i].is_valid() ? p_instance->materials[i] : RSG::mesh_storage->mesh_surface_get_material(mesh, i);

							if (!mat.is_valid() || !RSG::material_storage->material_exists(mat)) {
								cast_shadows = true;
							} else {
								if (RSG::material_storage->material_casts_shadows(mat)) {
									cast_shadows = true;
								}

								if (RSG::material_storage->material_is_animated(mat)) {
									is_animated = true;
								}

								p_instance->instance_uniforms.materials_append(mat);

								RSG::material_storage->material_update_dependency(mat, &p_instance->dependency_tracker);
							}
						}

						if (!cast_shadows) {
							can_cast_shadows = false;
						}
					}

				} else if (p_instance->base_type == RSE::INSTANCE_MULTIMESH) {
					RID mesh = RSG::mesh_storage->multimesh_get_mesh(p_instance->base);
					if (mesh.is_valid()) {
						bool cast_shadows = false;

						int sc = RSG::mesh_storage->mesh_get_surface_count(mesh);
						for (int i = 0; i < sc; i++) {
							RID mat = RSG::mesh_storage->mesh_surface_get_material(mesh, i);

							if (!mat.is_valid() || !RSG::material_storage->material_exists(mat)) {
								cast_shadows = true;

							} else {
								if (RSG::material_storage->material_casts_shadows(mat)) {
									cast_shadows = true;
								}
								if (RSG::material_storage->material_is_animated(mat)) {
									is_animated = true;
								}

								p_instance->instance_uniforms.materials_append(mat);

								RSG::material_storage->material_update_dependency(mat, &p_instance->dependency_tracker);
							}
						}

						if (!cast_shadows) {
							can_cast_shadows = false;
						}

						RSG::utilities->base_update_dependency(mesh, &p_instance->dependency_tracker);
					}
				} else if (p_instance->base_type == RSE::INSTANCE_PARTICLES) {
					bool cast_shadows = false;

					int dp = scene_only_particles ? 0 : RSG::particles_storage->particles_get_draw_passes(p_instance->base);

					for (int i = 0; i < dp; i++) {
						RID mesh = RSG::particles_storage->particles_get_draw_pass_mesh(p_instance->base, i);
						if (!mesh.is_valid()) {
							continue;
						}

						int sc = RSG::mesh_storage->mesh_get_surface_count(mesh);
						for (int j = 0; j < sc; j++) {
							RID mat = RSG::mesh_storage->mesh_surface_get_material(mesh, j);

							if (!mat.is_valid() || !RSG::material_storage->material_exists(mat)) {
								cast_shadows = true;
							} else {
								if (RSG::material_storage->material_casts_shadows(mat)) {
									cast_shadows = true;
								}

								if (RSG::material_storage->material_is_animated(mat)) {
									is_animated = true;
								}

								p_instance->instance_uniforms.materials_append(mat);

								RSG::material_storage->material_update_dependency(mat, &p_instance->dependency_tracker);
							}
						}
					}

					if (!cast_shadows) {
						can_cast_shadows = false;
					}
				}
			}

			if (!external_particles && p_instance->material_overlay.is_valid()) {
				can_cast_shadows = can_cast_shadows && RSG::material_storage->material_casts_shadows(p_instance->material_overlay);
				is_animated = is_animated || RSG::material_storage->material_is_animated(p_instance->material_overlay);
				p_instance->instance_uniforms.materials_append(p_instance->material_overlay);
			}

			if (can_cast_shadows != geom->can_cast_shadows) {
				//ability to cast shadows change, let lights now
				for (const Instance *E : geom->lights) {
					InstanceLightData *light = static_cast<InstanceLightData *>(E->base_data);
					light->make_shadow_dirty();
				}

				geom->can_cast_shadows = can_cast_shadows;
			}

			geom->material_is_animated = is_animated;

			if (p_instance->instance_uniforms.materials_finish(p_instance->self)) {
				geom->geometry_instance->set_instance_shader_uniforms_offset(p_instance->instance_uniforms.location());
			}
		}

		if (p_instance->skeleton.is_valid()) {
			RSG::mesh_storage->skeleton_update_dependency(p_instance->skeleton, &p_instance->dependency_tracker);
		}

		p_instance->dependency_tracker.update_end();

		if ((1 << p_instance->base_type) & RSE::INSTANCE_GEOMETRY_MASK) {
			InstanceGeometryData *geom = static_cast<InstanceGeometryData *>(p_instance->base_data);
			ERR_FAIL_NULL(geom->geometry_instance);
			geom->geometry_instance->set_surface_materials(p_instance->materials);
		}
	}

	_instance_update_list.remove(&p_instance->update_item);

	_update_instance(p_instance);

	p_instance->teleported = false;
	p_instance->update_aabb = false;
	p_instance->update_dependencies = false;
	p_instance->native_scene_committed = !p_instance->update_item.in_list();
}

void RendererSceneCull::update_dirty_instances() const {
	while (_instance_update_list.first()) {
		_update_dirty_instance(_instance_update_list.first()->self());
	}

	// Update dirty resources after dirty instances as instance updates may affect resources.
	RSG::utilities->update_dirty_resources();
}

void RendererSceneCull::update() {
	//optimize bvhs

	uint32_t rid_count = scenario_owner.get_rid_count();
	RID *rids = (RID *)alloca(sizeof(RID) * rid_count);
	scenario_owner.fill_owned_buffer(rids);
	for (uint32_t i = 0; i < rid_count; i++) {
		Scenario *s = scenario_owner.get_or_null(rids[i]);
		s->indexers[Scenario::INDEXER_GEOMETRY].optimize_incremental(indexer_update_iterations);
		s->indexers[Scenario::INDEXER_VOLUMES].optimize_incremental(indexer_update_iterations);
		if (!s->local_fog.is_empty()) {
			s->local_fog.optimize_incremental(indexer_update_iterations);
		}
	}
	scene_render->update();
	update_dirty_instances();
	// Snapshot material parameter sets are uploaded by update_dirty_instances().
	// Capture only after that resource flush, so a fresh immutable material is
	// not mistaken for a failed binding or captured before its values exist.
	scene_render->update_sky_captures();
	render_particle_colliders();
}

bool RendererSceneCull::free(RID p_rid) {
	if (p_rid.is_null()) {
		return true;
	}

	if (scene_render->free(p_rid)) {
		return true;
	}

	if (camera_owner.owns(p_rid)) {
		camera_owner.free(p_rid);

	} else if (scenario_owner.owns(p_rid)) {
		Scenario *scenario = scenario_owner.get_or_null(p_rid);

		while (scenario->instances.first()) {
			instance_set_scenario(scenario->instances.first()->self()->self, RID());
		}
		scenario->instance_aabbs.reset();
		scenario->instance_data.reset();
		scenario->instance_visibility.reset();

		RSG::light_storage->shadow_atlas_free(scenario->reflection_probe_shadow_atlas);
		RSG::light_storage->reflection_atlas_free(scenario->reflection_atlas);
		scenario_owner.free(p_rid);
		RendererSceneOcclusionCull::get_singleton()->remove_scenario(p_rid);

	} else if (RendererSceneOcclusionCull::get_singleton() && RendererSceneOcclusionCull::get_singleton()->is_occluder(p_rid)) {
		RendererSceneOcclusionCull::get_singleton()->free_occluder(p_rid);
	} else if (instance_owner.owns(p_rid)) {
		// delete the instance

		update_dirty_instances();

		Instance *instance = instance_owner.get_or_null(p_rid);

		instance_geometry_set_lightmap(p_rid, RID(), Rect2(), 0);
		// Detaching from the scenario also invalidates any cached caster.
		instance_set_scenario(p_rid, RID());
		instance_set_base(p_rid, RID());
		instance_geometry_set_material_override(p_rid, RID());
		instance_geometry_set_material_overlay(p_rid, RID());
		instance_attach_skeleton(p_rid, RID());

		instance->instance_uniforms.free(instance->self);
		update_dirty_instances(); //in case something changed this

		instance_owner.free(p_rid);
	} else {
		return false;
	}

	return true;
}

TypedArray<Image> RendererSceneCull::bake_render_uv2(RID p_base, const TypedArray<RID> &p_material_overrides, const Size2i &p_image_size) {
	return scene_render->bake_render_uv2(p_base, p_material_overrides, p_image_size);
}

PackedByteArray RendererSceneCull::bake_render_area_light_atlas(const TypedArray<RID> &p_area_light_textures, const TypedArray<Rect2> &p_area_light_atlas_texture_rects, const Size2i &p_size, int p_mipmaps) {
	return scene_render->bake_render_area_light_atlas(p_area_light_textures, p_area_light_atlas_texture_rects, p_size, p_mipmaps);
}

void RendererSceneCull::update_visibility_notifiers() {
	SelfList<InstanceVisibilityNotifierData> *E = visible_notifier_list.first();
	while (E) {
		SelfList<InstanceVisibilityNotifierData> *N = E->next();

		InstanceVisibilityNotifierData *visibility_notifier = E->self();
		if (visibility_notifier->just_visible) {
			visibility_notifier->just_visible = false;

			RSG::utilities->visibility_notifier_call(visibility_notifier->base, true, RSG::threaded);
		} else {
			if (visibility_notifier->visible_in_frame != RSG::rasterizer->get_frame_number()) {
				visible_notifier_list.remove(E);

				RSG::utilities->visibility_notifier_call(visibility_notifier->base, false, RSG::threaded);
			}
		}

		E = N;
	}
}

/*******************************/
/* Passthrough to Scene Render */
/*******************************/

/* ENVIRONMENT API */

RendererSceneCull *RendererSceneCull::singleton = nullptr;

void RendererSceneCull::set_scene_render(RendererSceneRender *p_scene_render) {
	scene_render = p_scene_render;
	unified_lighting = OS::get_singleton()->get_current_rendering_method() == "ange_unified";
	directional_shadow_near_first = unified_lighting && bool(GLOBAL_GET("rendering/lights_and_shadows/directional_shadow/ange_unified_near_first"));
	directional_shadow_sdsm = directional_shadow_near_first && bool(GLOBAL_GET("rendering/lights_and_shadows/directional_shadow/ange_unified_sdsm"));
	geometry_instance_pair_mask = scene_render->geometry_instance_get_pair_mask();
}

/* INTERPOLATION API */

void RendererSceneCull::update_interpolation_tick(bool p_process) {
	// MultiMesh: Update interpolation in storage.
	RSG::mesh_storage->update_interpolation_tick(p_process);
}

void RendererSceneCull::update_interpolation_frame(bool p_process) {
	// MultiMesh: Update interpolation in storage.
	RSG::mesh_storage->update_interpolation_frame(p_process);
}

void RendererSceneCull::set_physics_interpolation_enabled(bool p_enabled) {
	_interpolation_data.interpolation_enabled = p_enabled;
}

RendererSceneCull::RendererSceneCull() {
	render_pass = 1;
	singleton = this;

	instance_cull_result.set_page_pool(&instance_cull_page_pool);
	instance_shadow_cull_result.set_page_pool(&instance_cull_page_pool);

	for (uint32_t i = 0; i < MAX_UPDATE_SHADOWS; i++) {
		render_shadow_data[i].instances.set_page_pool(&geometry_instance_cull_page_pool);
	}
	for (uint32_t i = 0; i < SDFGI_MAX_CASCADES * SDFGI_MAX_REGIONS_PER_CASCADE; i++) {
		render_sdfgi_data[i].instances.set_page_pool(&geometry_instance_cull_page_pool);
	}

	uint32_t total_threads = (uint32_t)WorkerThreadPool::get_singleton()->get_thread_count();
	const bool is_mobile = OS::get_singleton()->has_feature("mobile");
	cull_thread_count = MAX(is_mobile ? MIN(total_threads, 4u) : total_threads, 1u);

	scene_cull_result.init(&rid_cull_page_pool, &geometry_instance_cull_page_pool, &instance_cull_page_pool);
	scene_cull_result_threads.resize(cull_thread_count);
	for (InstanceCullResult &thread : scene_cull_result_threads) {
		thread.init(&rid_cull_page_pool, &geometry_instance_cull_page_pool, &instance_cull_page_pool);
	}

	indexer_update_iterations = GLOBAL_GET("rendering/limits/spatial_indexer/update_iterations_per_frame");
	thread_cull_threshold = GLOBAL_GET("rendering/limits/spatial_indexer/threaded_cull_minimum_instances");
	if (is_mobile) {
		thread_cull_threshold = MAX(thread_cull_threshold, 4096u);
	}
	thread_cull_threshold = MAX(thread_cull_threshold, cull_thread_count); //make sure there is at least one thread per CPU
	RendererSceneOcclusionCull::HZBuffer::occlusion_jitter_enabled = GLOBAL_GET("rendering/occlusion_culling/jitter_projection");

	dummy_occlusion_culling = memnew(RendererSceneOcclusionCull);

	light_culler = memnew(RenderingLightCuller);

	bool tighter_caster_culling = GLOBAL_DEF("rendering/lights_and_shadows/tighter_shadow_caster_culling", true);
	light_culler->set_caster_culling_active(tighter_caster_culling);
	light_culler->set_light_culling_active(tighter_caster_culling);
}

RendererSceneCull::~RendererSceneCull() {
	instance_cull_result.reset();
	instance_shadow_cull_result.reset();

	for (uint32_t i = 0; i < MAX_UPDATE_SHADOWS; i++) {
		render_shadow_data[i].instances.reset();
	}
	for (uint32_t i = 0; i < SDFGI_MAX_CASCADES * SDFGI_MAX_REGIONS_PER_CASCADE; i++) {
		render_sdfgi_data[i].instances.reset();
	}

	scene_cull_result.reset();
	for (InstanceCullResult &thread : scene_cull_result_threads) {
		thread.reset();
	}
	scene_cull_result_threads.clear();

	if (dummy_occlusion_culling) {
		memdelete(dummy_occlusion_culling);
	}

	if (light_culler) {
		memdelete(light_culler);
		light_culler = nullptr;
	}
}
