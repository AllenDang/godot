#include "half_res_local_fog.h"

#include "half_res_air_impl.h"
#include "servers/rendering/storage/environment_storage.h"
#include "servers/rendering/renderer_rd/environment/hemioct_cloud_cache.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/local_fog_march.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/local_fog_upsample.glsl.gen.h"
#include "servers/rendering/renderer_rd/storage_rd/light_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/texture_storage.h"

struct HalfResLocalFog::Programs : HalfRes::HalfResAir<LocalFogMarchShaderRD, LocalFogUpsampleShaderRD, false, 2, 3> {
	RID shadow_linear, shadow_nearest;
	Programs() : HalfResAir(Vector<String>({ "#define LFV_NO_LIGHTS\n", "#define LFV_NO_OVERFLOW\n", "" })) {
		RD *rd = RD::get_singleton();
		RD::SamplerState sh;
		sh.enable_compare = true;
		sh.compare_op = RD::COMPARE_OP_GREATER;
		shadow_nearest = rd->sampler_create(sh);
		sh.min_filter = sh.mag_filter = RD::SAMPLER_FILTER_LINEAR;
		shadow_linear = rd->sampler_create(sh);
	}
	~Programs() {
		RD *rd = RD::get_singleton();
		rd->free_rid(shadow_linear);
		rd->free_rid(shadow_nearest);
	}
};

HalfResLocalFog::~HalfResLocalFog() {
	if (programs) memdelete(programs);
}

HalfResAirComposite HalfResLocalFog::compute(const RenderDataRD *data, HalfResAirHistory &history, RID depth, RID framebuffer, float multiplier,
		uint64_t frame, RID grid, RID volumes, RID terrain, const RendererSceneRenderImplementation::AngeUnifiedParamsUBO &lighting, const Rect2i &scissor) {
	if (!programs) programs = memnew(Programs);
	struct {
		uint32_t counts[4];
		float zbin[4], rect[4], heights[4], cloud[4], origin[4], wind[4];
	} fog{};
	memcpy(fog.counts, lighting.capsule_and_zbin_counts, sizeof(fog.counts));
	fog.counts[0] = data->directional_light_count;
	memcpy(fog.zbin, lighting.zbin_depth_params, sizeof(fog.zbin));
	memcpy(fog.rect, lighting.fog_terrain_rect, sizeof(fog.rect));
	memcpy(fog.heights, lighting.fog_terrain_heights, sizeof(fog.heights));
	const Vector4 wind = RendererEnvironmentStorage::get_singleton()->environment_get_weather(data->environment).wind;
	if (wind.w > 0) {
		const Vector2 drift = HemioctCloudCache::wind_offset(data->environment, wind, fog.heights[3]);
		fog.wind[0] = drift.x;
		fog.wind[1] = drift.y;
		fog.wind[3] = 1.f;
	}
	const int quality = int(fog.heights[2]);
	fog.heights[2] = quality >= 2 ? 16 : (quality == 1 ? 8 : 2);
	const int vol_quality = RendererEnvironmentStorage::get_singleton()->environment_get_volumetric_light(data->environment).quality;
	const RID plate = RenderSceneDataRD::cloud_plate_resources(data->environment, fog.cloud, fog.origin);
	auto *lights = RendererRD::LightStorage::get_singleton();
	auto *materials = RendererRD::MaterialStorage::get_singleton();
	const RID linear = materials->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
	const RID repeat = materials->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR, RSE::CANVAS_ITEM_TEXTURE_REPEAT_ENABLED);
	using Textures = RendererRD::TextureStorage;
	const RID empty = Textures::get_singleton()->texture_rd_get_default(Textures::DEFAULT_RD_TEXTURE_DEPTH);
	const RID csm = data->directional_light_count ? lights->directional_shadow_get_texture() : RID();
	const RID atlas = data->shadow_atlas.is_valid() ? lights->shadow_atlas_get_texture(data->shadow_atlas) : RID();
	const RID shadow_samp = vol_quality >= 3 ? programs->shadow_linear : programs->shadow_nearest;
	// Count active volumetric local lights so scenes with 0 lights skip LDS completely and
	// scenes with <=16 lights drop the dead >16-light overflow march loop for lower VGPR pressure.
	uint32_t vol_light_count = 0u;
	if (fog.counts[3] > 0u && data->lights) {
		for (uint32_t i = 0; i < data->lights->size(); ++i) {
			const RID li = (*data->lights)[i];
			const RID base = lights->light_instance_get_base_light(li);
			const RSE::LightType ltype = lights->light_get_type(base);
			if ((ltype == RSE::LIGHT_OMNI || ltype == RSE::LIGHT_SPOT) &&
					lights->light_get_param(base, RSE::LIGHT_PARAM_VOLUMETRIC_FOG_ENERGY) > 0.0f &&
					lights->light_get_param(base, RSE::LIGHT_PARAM_RANGE) > 0.0f) {
				++vol_light_count;
				if (vol_light_count > 16u) {
					break;
				}
			}
		}
	}
	const int march_variant = (vol_light_count == 0u) ? 0 : (vol_light_count <= 16u ? 1 : 2);
	auto bind = [&](RID shader, RID current, RID meta, const RD::Uniform &params, RID nearest) {
		using HalfRes::sampled;
		if (march_variant == 0) {
			return UniformSetCacheRD::get_singleton()->get_cache(shader, 0,
					RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 0, current),
					RD::Uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 1, lights->get_directional_light_buffer()),
					sampled(2, shadow_samp, csm.is_valid() ? csm : empty), sampled(3, repeat, plate),
					sampled(4, linear, terrain), sampled(5, repeat, HemioctCloudCache::erosion_texture()),
					sampled(6, nearest, depth), RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 7, grid), params,
					RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 9, volumes), RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 10, meta),
					sampled(14, nearest, HemioctCloudCache::weather_probe(data->environment)),
					sampled(15, repeat, HemioctCloudCache::erosion_curl_texture()));
		}
		return UniformSetCacheRD::get_singleton()->get_cache(shader, 0,
				RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 0, current),
				RD::Uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 1, lights->get_directional_light_buffer()),
				sampled(2, shadow_samp, csm.is_valid() ? csm : empty), sampled(3, repeat, plate),
				sampled(4, linear, terrain), sampled(5, repeat, HemioctCloudCache::erosion_texture()),
				sampled(6, nearest, depth), RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 7, grid), params,
				RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 9, volumes), RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 10, meta),
				RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 11, lights->get_omni_light_buffer()),
				RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 12, lights->get_spot_light_buffer()),
				sampled(13, shadow_samp, atlas.is_valid() ? atlas : empty),
				sampled(14, nearest, HemioctCloudCache::weather_probe(data->environment)),
				sampled(15, repeat, HemioctCloudCache::erosion_curl_texture()));
	};
	HalfResAirComposite out = programs->compute(data, history, depth, framebuffer, multiplier, frame, SNAME("half_res_local_fog"),
			"HalfResLocalFog/begin", "HalfResLocalFog/end", Vector2(), Vector4(), 0, vol_quality, &fog, sizeof(fog), bind, march_variant);
	out.scissor = scissor;
	return out;
}
