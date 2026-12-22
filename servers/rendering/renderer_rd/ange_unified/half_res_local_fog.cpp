/**************************************************************************/
/*  half_res_local_fog.cpp                                                */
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

#include "half_res_local_fog.h"

#include "servers/rendering/renderer_rd/ange_unified/half_res_air_impl.h"
#include "servers/rendering/renderer_rd/environment/hemioct_cloud_cache.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/local_fog_march.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/local_fog_upsample.glsl.gen.h"
#include "servers/rendering/renderer_rd/storage_rd/light_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/texture_storage.h"
#include "servers/rendering/storage/environment_storage.h"

namespace {
// Four light layouts, three independent geometry bits and three cloud modes.
// HalfResAir puts each combination in a separate, initially disabled group.
enum FogMode {
	NO_TERRAIN = 4,
	BOX_ONLY = 8,
	C0_ONLY = 16,
	NO_CLOUD = 32,
	CLOUD_MODE_2 = 64,
	MODE_COUNT = 96,
};

Vector<String> fog_modes() {
	Vector<String> modes;
	for (int i = 0; i < MODE_COUNT; ++i) {
		String mode;
		switch (i & 3) {
			case 0:
				mode = "#define LFV_NO_LIGHTS\n";
				break;
			case 1:
				mode = "#define LFV_NO_OVERFLOW\n#define LFV_OMNI_ONLY\n";
				break;
			case 2:
				mode = "#define LFV_NO_OVERFLOW\n";
				break;
		}
		if (i & NO_TERRAIN) {
			mode += "#define LFV_NO_TERRAIN\n";
		}
		if (i & BOX_ONLY) {
			mode += "#define LFV_BOX_ONLY\n";
		}
		if (i & C0_ONLY) {
			mode += "#define LFV_C0_ONLY\n";
		}
		if (i & NO_CLOUD) {
			mode += "#define LFV_NO_CLOUD\n";
		}
		if (i & CLOUD_MODE_2) {
			mode += "#define LFV_CLOUD_MODE_2\n";
		}
		modes.push_back(mode);
	}
	return modes;
}
} // namespace

struct HalfResLocalFog::Programs : HalfRes::HalfResAir<LocalFogMarchShaderRD, LocalFogUpsampleShaderRD, false, 2, MODE_COUNT> {
	RID shadow_linear, shadow_nearest;
	Programs() : HalfResAir(fog_modes()) {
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
	if (programs) {
		memdelete(programs);
	}
}

HalfResAirJob HalfResLocalFog::prepare(const RenderDataRD *data, HalfResAirHistory &history, RID depth, RID framebuffer, float multiplier,
		uint64_t frame, const RendererSceneRenderImplementation::ZBinLightGrid &grid, RID terrain, const RendererSceneRenderImplementation::AngeUnifiedParamsUBO &lighting, const Rect2i &scissor) {
	if (!programs) {
		programs = memnew(Programs);
	}
	struct {
		uint32_t counts[4];
		float zbin[4], rect[4], heights[4], cloud[4], origin[4], wind[4];
		uint32_t light_mask[4];
	} fog{};
	static_assert(sizeof(fog) == 128);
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
	uint32_t vol_omni_count = 0, vol_spot_count = 0;
	for (uint32_t slot = 0; slot < grid.get_lights().size(); ++slot) {
		const auto &light = grid.get_lights()[slot];
		if (!light.overlaps_fog) {
			continue;
		}
		fog.light_mask[slot >> 5] |= 1u << (slot & 31);
		if ((light.packed_type_and_index >> 30u) == 0u) {
			++vol_omni_count;
		} else {
			++vol_spot_count;
		}
	}
	const uint32_t count = vol_omni_count + vol_spot_count;
	const int light_layout = count == 0 ? 0 : (count > 16 ? 3 : (vol_spot_count == 0 ? 1 : 2));
	int march_variant = light_layout;
	if (!grid.has_fog_terrain()) {
		march_variant |= NO_TERRAIN;
	}
	if (grid.has_only_fog_boxes()) {
		march_variant |= BOX_ONLY;
	}
	if (data->directional_light_count && grid.get_fog_far_z() * (1.0f + CMP_EPSILON) < lights->get_first_directional_split()) {
		march_variant |= C0_ONLY;
	}
	if (!data->directional_light_count || fog.cloud[0] == 0 || fog.cloud[2] <= 0) {
		march_variant |= NO_CLOUD;
	} else if (fog.cloud[0] == 2) {
		march_variant |= CLOUD_MODE_2;
	}
	auto bind = [&](RID shader, RID current, RID meta, const RD::Uniform &params, RID nearest) {
		using HalfRes::sampled;
		auto make_set = [&](const auto &...local_lights) {
			return UniformSetCacheRD::get_singleton()->get_cache(shader, 0,
					RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 0, current),
					RD::Uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 1, lights->get_directional_light_buffer()),
					sampled(2, shadow_samp, csm.is_valid() ? csm : empty), sampled(3, fog.cloud[0] == 2 ? linear : repeat, plate),
					sampled(4, linear, terrain), sampled(5, repeat, HemioctCloudCache::fog_noise_texture()),
					sampled(6, nearest, depth), RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 7, grid.get_buffer()), params,
					RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 9, grid.get_fog_ubo()), RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 10, meta),
					local_lights...,
					sampled(14, nearest, HemioctCloudCache::weather_probe(data->environment)),
					sampled(15, repeat, HemioctCloudCache::erosion_curl_texture()));
		};
		if (light_layout == 0) {
			return make_set();
		}
		const RD::Uniform omni(RD::UNIFORM_TYPE_STORAGE_BUFFER, 11, lights->get_omni_light_buffer());
		const RD::Uniform shadows = sampled(13, shadow_samp, atlas.is_valid() ? atlas : empty);
		if (light_layout == 1) {
			return make_set(omni, shadows);
		}
		return make_set(omni, RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 12, lights->get_spot_light_buffer()), shadows);
	};
	HalfResAirJob out = programs->prepare(data, history, depth, framebuffer, multiplier, frame, SNAME("half_res_local_fog"),
			"HalfResLocalFog/begin", "HalfResLocalFog/end", Vector2(), Vector4(), 0, vol_quality, &fog, sizeof(fog), bind, march_variant, grid.get_fog_pixel_rect());
	out.composite.scissor = scissor;
	return out;
}
