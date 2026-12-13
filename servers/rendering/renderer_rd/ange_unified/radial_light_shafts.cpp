#include "radial_light_shafts.h"

#include "core/os/os.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/radial_light_shafts.glsl.gen.h"
#include "servers/rendering/renderer_rd/storage_rd/light_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_buffers_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_data_rd.h"
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"

struct RadialLightShafts::Programs {
	RadialLightShaftsShaderRD shader;
	RID version, pipelines[2];
	Programs() {
		shader.initialize(Vector<String>({ "", "#define SHAFT_COMBINE\n" }));
		version = shader.version_create();
		for (int i = 0; i < 2; ++i) {
			pipelines[i] = RD::get_singleton()->compute_pipeline_create(shader.version_get_shader(version, i));
		}
	}
	~Programs() { shader.version_free(version); }
};

RadialLightShafts::~RadialLightShafts() {
	if (programs) memdelete(programs);
}

RadialLightShafts::Light RadialLightShafts::project(const RenderDataRD *data) {
	Light result;
	if (!data->directional_light_count || data->scene_data->cam_orthogonal) return result;
	auto *lights = RendererRD::LightStorage::get_singleton();
	float energy = 0;
	Vector3 dir;
	Color color;
	for (uint32_t i = 0; i < data->lights->size(); ++i) {
		const RID instance = (*data->lights)[i];
		const RID base = lights->light_instance_get_base_light(instance);
		if (lights->light_get_type(base) != RSE::LIGHT_DIRECTIONAL) continue;
		const float intensity = lights->light_get_param(base, RSE::LIGHT_PARAM_ENERGY);
		if (intensity <= energy) continue;
		energy = intensity;
		color = lights->light_get_color(base).srgb_to_linear();
		dir = lights->light_instance_get_base_transform(instance).basis.get_column(2).normalized();
	}
	const Basis &basis = data->scene_data->cam_transform.basis;
	const Vector3 local = basis.xform_inv(dir);
	if (energy <= 0 || -local.z <= 0.15f) return result;
	Vector4 clip = data->scene_data->get_cam_projection().xform(Vector4(local.x, local.y, local.z, 0));
	const Size2i size = data->render_buffers->get_internal_size();
	const float storage = 1.f / data->render_buffers->get_luminance_multiplier();
	result.center[0] = 0.5f + 0.5f * clip.x / clip.w;
	result.center[1] = 0.5f + 0.5f * clip.y / clip.w;
	result.center[2] = float(size.x) / size.y;
	result.center[3] = storage;
	for (int i = 0; i < 3; ++i) result.radiance[i] = color[i] * MIN(4.f, energy) * storage;
	result.radiance[3] = 0.045f * Math::smoothstep(0.15f, 0.8f, float(-local.z));
	return result;
}

RID RadialLightShafts::render(const RenderDataRD *data, const Light &light, RID depth, RID clouds, bool taau) {
	if (!programs) programs = memnew(Programs);
	auto &p = *programs;
	auto *rd = RD::get_singleton();
	auto *cache = UniformSetCacheRD::get_singleton();
	auto *materials = RendererRD::MaterialStorage::get_singleton();
	const auto &rb = data->render_buffers;
	const RID color = taau ? rb->get_taau_output_texture(0) : rb->get_internal_texture(0);
	const Size2i size = taau ? rb->get_target_size() : rb->get_internal_size();
	const Size2i half = (size + Size2i(1, 1)) / 2;
	const auto usage = RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT;
	const RID narrow = rb->create_texture(SNAME("radial_shafts"), SNAME("narrow"), RD::DATA_FORMAT_R16G16B16A16_SFLOAT, usage, RD::TEXTURE_SAMPLES_1, half);
	const RID result = rb->create_texture(SNAME("radial_shafts"), SNAME("hdr"), RD::DATA_FORMAT_R16G16B16A16_SFLOAT, usage | RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT, RD::TEXTURE_SAMPLES_1, size);
	const RID linear = materials->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
	const RID nearest = materials->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
	auto sampled = [](int binding, RID sampler, RID tex) {
		return RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, binding, Vector<RID>({ sampler, tex }));
	};
	RID sets[2] = {
		cache->get_cache(p.shader.version_get_shader(p.version, 0), 0, sampled(0, linear, color), sampled(1, nearest, depth),
				RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 2, narrow), sampled(3, linear, clouds)),
		cache->get_cache(p.shader.version_get_shader(p.version, 1), 0, sampled(0, linear, color), sampled(1, linear, narrow),
				RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 2, result))
	};
	static const bool profile = OS::get_singleton()->get_environment("ANGE_GPU_PASS_PROFILE") == "1";
	if (profile) rd->capture_timestamp("RadialLightShafts/begin");
	for (int i = 0; i < 2; ++i) {
		auto list = rd->compute_list_begin();
		rd->compute_list_bind_compute_pipeline(list, p.pipelines[i]);
		rd->compute_list_bind_uniform_set(list, sets[i], 0);
		rd->compute_list_set_push_constant(list, &light, sizeof(light));
		rd->compute_list_dispatch_threads(list, half.x, half.y, 1);
		rd->compute_list_end();
	}
	if (profile) rd->capture_timestamp("RadialLightShafts/end");
	return result;
}
