#include "screen_volumetric_cloud.h"

#include "half_res_air_impl.h"
#include "servers/rendering/renderer_rd/environment/aerial_perspective.h"
#include "servers/rendering/renderer_rd/environment/hemioct_cloud_cache.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/screen_volumetric_cloud.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/screen_volumetric_cloud_reproject.glsl.gen.h"
#include "servers/rendering/storage/environment_storage.h"

struct ScreenVolumetricCloud::Programs : HalfRes::HalfResAir<ScreenVolumetricCloudShaderRD, ScreenVolumetricCloudReprojectShaderRD, true> {};

ScreenVolumetricCloud::~ScreenVolumetricCloud() {
	if (programs) memdelete(programs);
}

void ScreenVolumetricCloud::render(const RenderDataRD *data, History &history, RID depth, RID framebuffer, float multiplier, uint64_t frame) {
	if (!programs) programs = memnew(Programs);
	const auto &field = HemioctCloudCache::field(data->environment);
	const auto cfg = RendererEnvironmentStorage::get_singleton()->environment_get_cloud_plate(data->environment);
	auto *ap = RendererRD::AerialPerspective::get_singleton();
	const Vector4 spectral = ap->get_extinction_and_start(data->environment);
	const auto &maps = ap->get_height_maps();
	auto bind = [&](RID shader, RID current, RID meta, const RD::Uniform &params, RID nearest) {
		using HalfRes::sampled;
		return UniformSetCacheRD::get_singleton()->get_cache(shader, 0,
			RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 0, current),
			sampled(1, field.repeat, field.base), sampled(2, field.repeat, field.erosion),
			sampled(3, field.repeat, field.weather), sampled(4, field.clamp, field.sky),
			sampled(5, field.clamp, field.transmittance), sampled(6, nearest, depth),
			RD::Uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 7, field.params), params,
			sampled(9, field.clamp, ap->get_texture(0)), RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 10, meta),
			sampled(11, nearest, field.probe),
			sampled(12, field.clamp, maps.terrain.is_valid() ? maps.terrain : field.weather),
			sampled(13, field.clamp, maps.horizon.is_valid() ? maps.horizon : field.weather));
	};
	if (field.reset_history) history.environment = RID();
	programs->render(data, history, depth, framebuffer, multiplier, frame, SNAME("screen_cloud"),
			"ScreenVolumetricCloud/begin", "ScreenVolumetricCloud/end", Vector2(field.drift.x, field.drift.y),
			spectral, ap->get_parameters().x, int(cfg.wind.w), &maps.relief, sizeof(maps.relief), bind);
}
