#include "world_voxel_gi.h"

#include "core/config/project_settings.h"

#include "servers/rendering/renderer_rd/storage_rd/light_storage.h"
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"
#include "servers/rendering/storage/camera_attributes_storage.h"

namespace RendererSceneRenderImplementation {

namespace {
struct alignas(16) VoxelParams {
	float origin_scale[4];
	float sun_direction[4];
	float sun_power[4];
	uint32_t counts[4];
};
struct alignas(16) VoxelLight {
	float position_range[4];
	float direction_cosine[4];
	float power_attenuation[4];
	uint32_t mask[4];
	float shape[4];
};
static_assert(sizeof(VoxelParams) == 64 && sizeof(VoxelLight) == 80);
} // namespace

void WorldVoxelGI::initialize(bool p_array_sky) {
	default_reflections = GLOBAL_GET("rendering/reflections/world_space/enabled");
	RD *rd = RD::get_singleton();
	geometry = rd->storage_buffer_create(GEOMETRY_BYTES);
	params = rd->uniform_buffer_create(sizeof(VoxelParams));
	RD::TextureFormat tf;
	tf.texture_type = RD::TEXTURE_TYPE_3D;
	tf.format = RD::DATA_FORMAT_R16G16B16A16_SFLOAT;
	tf.width = 64 * 3;
	tf.height = 32 * 2;
	tf.depth = 64;
	tf.usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_STORAGE_BIT;
	lit_faces = rd->texture_create(tf, RD::TextureView());
	tf.width = 32;
	tf.height = 16;
	tf.depth = 32 * 6;
	incident = rd->texture_create(tf, RD::TextureView());
	const int requested_rays = GLOBAL_GET("rendering/global_illumination/ange_unified/world_probe_ray_count");
	default_rays = requested_rays <= 32 ? 32 : 64;
	tf.width *= 2; // Surface radiance and escaped environment, side by side.
	probes = rd->texture_create(tf, RD::TextureView());
	tf = RD::TextureFormat();
	tf.width = 128;
	tf.height = 128;
	tf.format = RD::DATA_FORMAT_R8_UNORM;
	tf.usage_bits = RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_TRANSIENT_BIT;
	raster_target = rd->texture_create(tf, RD::TextureView());
	framebuffer = rd->framebuffer_create({ raster_target });
	RD::SamplerState linear;
	linear.min_filter = RD::SAMPLER_FILTER_LINEAR;
	linear.mag_filter = RD::SAMPLER_FILTER_LINEAR;
	sampler = rd->sampler_create(linear);
	Vector<String> variants = { "" };
	const Vector<String> ray_variants = { "#define ANGE_WORLD_PROBE_RAYS 32\n", "#define ANGE_WORLD_PROBE_RAYS 64\n" };
	String boundary_defines;
	if (p_array_sky) {
		boundary_defines += "#define USE_RADIANCE_OCTMAP_ARRAY\n";
	}
#ifdef REAL_T_IS_DOUBLE
	boundary_defines += "#define USE_DOUBLE_PRECISION\n";
#endif
	boundary_shader.initialize(ray_variants, boundary_defines, {}, { ShaderRD::DynamicBuffer::encode(0, 0) });
	boundary_version = boundary_shader.version_create();
	light_shader.initialize(variants);
	light_version = light_shader.version_create();
	light_pipeline = rd->compute_pipeline_create(light_shader.version_get_shader(light_version, 0));
	bounce_shader.initialize(variants);
	bounce_version = bounce_shader.version_create();
	bounce_pipeline = rd->compute_pipeline_create(bounce_shader.version_get_shader(bounce_version, 0));
	probe_shader.initialize(ray_variants);
	probe_version = probe_shader.version_create();
	set_probe_rays(default_rays);
}

void WorldVoxelGI::set_probe_rays(uint32_t p_rays) {
	if (active_rays == p_rays) {
		return;
	}
	RD *rd = RD::get_singleton();
	if (active_rays != 0) {
		for (RID resource : { boundary_pipeline, probe_pipeline, boundary_radiance, ray_hits }) {
			rd->free_rid(resource);
		}
	}
	active_rays = p_rays;
	ray_variant = p_rays == 64 ? 1 : 0;
	boundary_pipeline = rd->compute_pipeline_create(boundary_shader.version_get_shader(boundary_version, ray_variant));
	probe_pipeline = rd->compute_pipeline_create(probe_shader.version_get_shader(probe_version, ray_variant));
	boundary_radiance = rd->storage_buffer_create(8 * p_rays * 8 * sizeof(float));
	ray_hits = rd->storage_buffer_create(32 * 16 * 32 * p_rays * sizeof(uint32_t));
	valid = false;
}

void WorldVoxelGI::free() {
	RD *rd = RD::get_singleton();
	for (RID id : { framebuffer, raster_target, geometry, params, lights, lit_faces, incident, ray_hits, boundary_radiance, boundary_pipeline, probes, sampler, light_pipeline, bounce_pipeline, probe_pipeline }) {
		if (id.is_valid()) {
			rd->free_rid(id);
		}
	}
	boundary_shader.version_free(boundary_version);
	bounce_shader.version_free(bounce_version);
	light_shader.version_free(light_version);
	probe_shader.version_free(probe_version);
}

AABB WorldVoxelGI::request_region(ObjectID p_owner, RID p_scenario, uint32_t p_layers, const Vector3 &p_camera, uint64_t p_frame, int p_rays, uint32_t p_refresh_frames, bool p_reflections) {
	set_probe_rays(p_rays == 0 ? default_rays : uint32_t(p_rays));
	if (reflections_enabled != p_reflections) {
		reflections_enabled = p_reflections;
		valid = false;
	}
	const Vector3 size(32, 16, 32);
	const AABB next((p_camera + Vector3(0.5, 0.5, 0.5)).floor() - size * 0.5, size);
	if (valid && owner == p_owner && scenario == p_scenario && layers == p_layers && next == bounds && p_frame - last_refresh < p_refresh_frames) {
		return AABB();
	}
	bounds = next;
	owner = p_owner;
	scenario = p_scenario;
	layers = p_layers;
	last_refresh = p_frame;
	valid = false;
	return bounds;
}

void WorldVoxelGI::begin_capture(const RenderDataRD *p_data, const Vector3 &p_sun_direction, const Color &p_sun_power, uint32_t p_sun_mask, bool p_physical_units) {
	RD *rd = RD::get_singleton();
	rd->buffer_clear(geometry, 0, GEOMETRY_BYTES);
	VoxelParams gpu = {};
	for (int k = 0; k < 3; k++) {
		gpu.origin_scale[k] = bounds.position[k];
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
	const uint32_t needed = MAX(1u, local.size());
	if (needed > light_capacity) {
		if (lights.is_valid()) {
			rd->free_rid(lights);
		}
		light_capacity = Math::next_power_of_2(needed);
		lights = rd->storage_buffer_create(light_capacity * sizeof(VoxelLight));
	}
	if (!local.is_empty()) {
		rd->buffer_update(lights, 0, local.size() * sizeof(VoxelLight), local.ptr());
	}
	rd->buffer_update(params, 0, sizeof(gpu), &gpu);
}

void WorldVoxelGI::update_boundary(RID p_camera, RID p_sky, RID p_next_sky) {
	RD *rd = RD::get_singleton();
	RID set = UniformSetCacheRD::get_singleton()->get_cache(boundary_shader.version_get_shader(boundary_version, ray_variant), 0,
			RD::Uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER_DYNAMIC, 0, p_camera), RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 1, p_sky),
			RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 2, p_next_sky), RD::Uniform(RD::UNIFORM_TYPE_SAMPLER, 3, sampler),
			RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 4, boundary_radiance));
	RD::ComputeListID cl = rd->compute_list_begin();
	rd->compute_list_bind_compute_pipeline(cl, boundary_pipeline);
	rd->compute_list_bind_uniform_set(cl, set, 0);
	rd->compute_list_dispatch(cl, 8, 1, 1);
	rd->compute_list_end();
}

void WorldVoxelGI::integrate() {
	RD *rd = RD::get_singleton();
	auto *cache = UniformSetCacheRD::get_singleton();
	const RD::Uniform cells(RD::UNIFORM_TYPE_STORAGE_BUFFER, 0, geometry);
	const RD::Uniform grid(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 1, params);
	auto dispatch = [&](RID p_pipeline, RID p_set, int p_size, bool p_first = false, bool p_last = false) {
		RD::ComputeListID cl = rd->compute_list_begin();
		rd->compute_list_bind_compute_pipeline(cl, p_pipeline);
		rd->compute_list_bind_uniform_set(cl, p_set, 0);
		if (p_pipeline == probe_pipeline) {
			const int32_t push[4] = { int32_t(p_first), int32_t(p_last), 0, 0 };
			rd->compute_list_set_push_constant(cl, push, sizeof(push));
		}
		rd->compute_list_dispatch_threads(cl, p_size, p_size / 2, p_size);
		rd->compute_list_end();
	};
	dispatch(light_pipeline, cache->get_cache(light_shader.version_get_shader(light_version, 0), 0, cells, grid, RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 2, lights), RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 3, lit_faces)), 64);
	RID gather = cache->get_cache(probe_shader.version_get_shader(probe_version, ray_variant), 0, cells, grid,
			RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 2, Vector<RID>({ sampler, lit_faces })), RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 3, probes),
			RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 4, boundary_radiance), RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 5, ray_hits),
			RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 6, incident));
	RID reflect = cache->get_cache(bounce_shader.version_get_shader(bounce_version, 0), 0, cells, grid,
			RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 2, Vector<RID>({ sampler, incident })), RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 3, lit_faces));
	// Accumulate four distinct diffuse path lengths. Each step scatters only the
	// preceding increment. Visibility and energy never feed back between frames.
	dispatch(probe_pipeline, gather, 32, true);
	for (int bounce = 1; bounce < 4; bounce++) {
		dispatch(bounce_pipeline, reflect, 64);
		dispatch(probe_pipeline, gather, 32, false, bounce == 3);
	}
	valid = true;
}
} // namespace RendererSceneRenderImplementation
