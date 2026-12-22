/**************************************************************************/
/*  world_volumetric_shafts.cpp                                           */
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

#include "world_volumetric_shafts.h"

#include "servers/rendering/renderer_rd/ange_unified/half_res_air_impl.h"
#include "servers/rendering/renderer_rd/environment/aerial_perspective.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/local_fog_upsample.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/world_volumetric_shafts.glsl.gen.h"
#include "servers/rendering/renderer_rd/storage_rd/light_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/texture_storage.h"
#include "servers/rendering/storage/environment_storage.h"

RID WorldVolumetricShafts::create_blue_noise() {
	// Progressive blue-noise ranks on a torus. Fill the largest void
	// under a Gaussian kernel, once, independently of view resolution.
	constexpr int size = 32;
	Vector<uint8_t> ranks;
	ranks.resize(size * size);
	float energy[size * size] = {};
	float kernel[size * size];
	for (int i = 0; i < size * size; ++i) {
		int x = MIN(i % size, size - i % size);
		int y = MIN(i / size, size - i / size);
		kernel[i] = Math::exp(-float(x * x + y * y) / 4.5f);
		energy[i] = float((i * 2654435761u) >> 24) * 1e-7f;
	}
	int site = 0;
	for (int rank = 0; rank < size * size; ++rank) {
		ranks.set(site, rank / 4);
		energy[site] = 1e9f;
		int next = 0;
		for (int i = 0; i < size * size; ++i) {
			int x = (i - site) & (size - 1);
			int y = (i / size - site / size) & (size - 1);
			energy[i] += kernel[y * size + x];
			if (energy[i] < energy[next]) {
				next = i;
			}
		}
		site = next;
	}
	RD::TextureFormat format;
	format.width = format.height = size;
	format.format = RD::DATA_FORMAT_R8_UNORM;
	format.usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT;
	return RD::get_singleton()->texture_create(format, RD::TextureView(), Vector<Vector<uint8_t>>({ ranks }));
}

namespace {
constexpr int CLOUD_MODES = 3;

Vector<String> shaft_modes() {
	Vector<String> modes;
	for (int cascade = 0; cascade < 2; ++cascade) {
		const String prefix = cascade ? "#define LFV_C0_ONLY\n" : "";
		modes.push_back(prefix + "#define LFV_NO_CLOUD\n");
		modes.push_back(prefix + "#define LFV_CLOUD_MODE_1\n");
		modes.push_back(prefix + "#define LFV_CLOUD_MODE_2\n");
	}
	return modes;
}
} // namespace

struct WorldVolumetricShafts::Programs : HalfRes::HalfResAir<WorldVolumetricShaftsShaderRD, LocalFogUpsampleShaderRD, false, 4, 2 * CLOUD_MODES> {
	RID blue_noise;

	Programs() : HalfResAir(shaft_modes()) {
		blue_noise = create_blue_noise();
	}

	~Programs() {
		RD::get_singleton()->free_rid(blue_noise);
	}
};

WorldVolumetricShafts::~WorldVolumetricShafts() {
	if (programs) {
		memdelete(programs);
	}
}

HalfResAirJob WorldVolumetricShafts::prepare(const RenderDataRD *data, HalfResAirHistory &history, RID depth, RID framebuffer, float multiplier, uint64_t frame) {
	if (!programs) {
		programs = memnew(Programs);
	}
	auto *lights = RendererRD::LightStorage::get_singleton();
	auto *materials = RendererRD::MaterialStorage::get_singleton();
	const auto &maps = RendererRD::AerialPerspective::get_singleton()->get_height_maps();
	const auto settings = RendererEnvironmentStorage::get_singleton()->environment_get_volumetric_light(data->environment);
	struct {
		decltype(maps.relief) relief;
		float cloud[4], origin[4], medium[4];
	} push{};
	static_assert(sizeof(push) == 96 && offsetof(decltype(push), medium) == 80);
	push.relief = maps.relief;
	push.medium[0] = settings.intensity;
	push.medium[1] = settings.extinction_scale;
	const RID plate = RenderSceneDataRD::cloud_plate_resources(data->environment, push.cloud, push.origin);
	const int cloud_mode = push.cloud[2] > 0.0f ? int(push.cloud[0]) : 0;
	if (cloud_mode == 2) {
		const RD::TextureFormat format = RD::get_singleton()->texture_get_format(plate);
		push.medium[2] = 1.0f / float(format.width);
		push.medium[3] = 1.0f / float(format.height);
	}
	// A perspective ray starts at the eye and marches at most 7200 m.
	// Leave headroom for rounding in the repeated logarithmic step.
	const bool first_split = data->directional_light_count && !data->scene_data->get_cam_projection().is_orthogonal() &&
			lights->get_first_directional_split() > 7201.0f;
	const int variant = cloud_mode + (first_split ? CLOUD_MODES : 0);
	const RID csm = lights->directional_shadow_get_texture();
	using Textures = RendererRD::TextureStorage;
	auto *textures = Textures::get_singleton();
	const RID empty = textures->texture_rd_get_default(Textures::DEFAULT_RD_TEXTURE_BLACK);
	const RID mip = materials->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR_WITH_MIPMAPS, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
	const RID linear = materials->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR, RSE::CANVAS_ITEM_TEXTURE_REPEAT_ENABLED);
	auto bind = [&](RID shader, RID current, RID meta, const RD::Uniform &params, RID nearest) {
		using HalfRes::sampled;
		auto make_set = [&](const auto &...cloud_binding) {
			return UniformSetCacheRD::get_singleton()->get_cache(shader, 0,
					RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 0, current),
					RD::Uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 1, lights->get_directional_light_buffer()),
					sampled(2, nearest, csm.is_valid() ? csm : textures->texture_rd_get_default(Textures::DEFAULT_RD_TEXTURE_DEPTH)),
					cloud_binding..., sampled(4, mip, maps.terrain.is_valid() ? maps.terrain : empty),
					sampled(5, mip, maps.horizon.is_valid() ? maps.horizon : empty), sampled(6, nearest, depth),
					sampled(7, nearest, programs->blue_noise), params, RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 10, meta));
		};
		return cloud_mode ? make_set(sampled(3, linear, plate)) : make_set();
	};
	return programs->prepare(data, history, depth, framebuffer, multiplier, frame, SNAME("world_shafts"),
			"WorldVolumetricShafts/begin", "WorldVolumetricShafts/end", Vector2(), Vector4(), 0, settings.quality, &push, sizeof(push), bind, variant);
}
