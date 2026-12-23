/**************************************************************************/
/*  hemioct_cloud_cache.cpp                                               */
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

#include "hemioct_cloud_cache.h"

#include "core/os/os.h"
#include "servers/rendering/renderer_rd/environment/physical_sky_view.h"
#include "servers/rendering/renderer_rd/shaders/environment/cloud_shadow_map.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/environment/cloud_weather_probe.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/environment/hemioct_cloud_march.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/environment/rainbow_lut.glsl.gen.h"
#include "servers/rendering/renderer_rd/storage_rd/texture_storage.h"
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"
#include "servers/rendering/storage/environment_storage.h"

namespace HemioctCloudCache {
namespace {
constexpr uint32_t WEATHER_LEVELS = 5;
struct Cache {
	RID octmap[2], params, weather, generated, weather_max, shadow, probe;
	RID weather_levels[WEATHER_LEVELS];
	Vector3 strike;
	float pulse = 0.0f;
	Vector2 weather_controls;
	Field field;
	Vector4 control, origin;
	Vector2 deck;
	uint32_t shadow_size = 0;
	bool atmospheric = false;
	Vector2 wind, shadow_wind;
	uint64_t shadow_frame = 0;
	unsigned front = 0;
	uint32_t size = 0;
	Vector4 shape;
	double time = 0;
	Vector3 eye, sun;
	uint64_t frame = UINT64_MAX, generation = 0;
	unsigned phase = 0;
};
HashMap<RID, Cache> caches;
enum Program {
	BASE_SHAPE,
	WEATHER,
	MARCH,
	EROSION,
	CARRY,
	EROSION_CURL,
	WEATHER_MAX,
	WEATHER_MAX_MIP,
	MARCH_DEEP,
	PROGRAM_COUNT
};
struct Programs {
	HemioctCloudMarchShaderRD shader;
	CloudShadowMapShaderRD shadow;
	CloudWeatherProbeShaderRD probe;
	RID probe_version, probe_pipeline;
	RID shadow_version, shadow_pipelines[2];
	RID version, pipelines[PROGRAM_COUNT], base_shape, erosion, fog_noise, erosion_curl, repeat, clamp, nearest_repeat;
};
Programs *programs = nullptr;
RID spectrum;

RID make_texture(uint32_t size, bool volume, RD::DataFormat format, uint32_t mipmaps = 1) {
	RD::TextureFormat f;
	f.width = f.height = size;
	f.mipmaps = mipmaps;
	f.depth = volume ? size : 1;
	f.texture_type = volume ? RD::TEXTURE_TYPE_3D : RD::TEXTURE_TYPE_2D;
	f.format = format;
	f.usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_CAN_COPY_FROM_BIT;
	return RD::get_singleton()->texture_create(f, RD::TextureView());
}

void initialize() {
	programs = memnew(Programs);
	auto &p = *programs;
	RD *rd = RD::get_singleton();
	p.shader.initialize(Vector<String>({
			"#define CLOUD_NOISE\n",
			"#define CLOUD_WEATHER\n",
			"",
			"#define CLOUD_NOISE\n#define CLOUD_EROSION\n",
			"#define CLOUD_CARRY\n",
			"#define CLOUD_EROSION_CURL\n",
			"#define WEATHER_MAX\n",
			"#define WEATHER_MAX_MIP\n",
			"#define CLOUD_PROC_DEEP\n",
	}));
	p.version = p.shader.version_create();
	for (int i = 0; i < PROGRAM_COUNT; ++i) {
		p.pipelines[i] = rd->compute_pipeline_create(p.shader.version_get_shader(p.version, i));
	}
	p.base_shape = make_texture(128, true, RD::DATA_FORMAT_R8G8_UNORM);
	p.erosion = make_texture(32, true, RD::DATA_FORMAT_R8G8B8A8_UNORM);
	p.fog_noise = make_texture(32, true, RD::DATA_FORMAT_R8G8_UNORM);
	p.erosion_curl = make_texture(32, true, RD::DATA_FORMAT_R8G8B8A8_UNORM);
	p.probe.initialize(Vector<String>({ "" }));
	p.probe_version = p.probe.version_create();
	p.probe_pipeline = rd->compute_pipeline_create(p.probe.version_get_shader(p.probe_version, 0));
	p.shadow.initialize(Vector<String>({ "", "#define CLOUD_PROC_DEEP\n" }));
	p.shadow_version = p.shadow.version_create();
	for (int i = 0; i < 2; ++i) {
		p.shadow_pipelines[i] = rd->compute_pipeline_create(p.shadow.version_get_shader(p.shadow_version, i));
	}
	RD::SamplerState s;
	s.mag_filter = s.min_filter = RD::SAMPLER_FILTER_LINEAR;
	p.clamp = rd->sampler_create(s);
	s.repeat_u = s.repeat_v = s.repeat_w = RD::SAMPLER_REPEAT_MODE_REPEAT;
	p.repeat = rd->sampler_create(s);
	s.mag_filter = s.min_filter = RD::SAMPLER_FILTER_NEAREST;
	s.mip_filter = RD::SAMPLER_FILTER_NEAREST;
	s.max_lod = 1000.0f;
	p.nearest_repeat = rd->sampler_create(s);
	// The two outputs are independent. Build all sets before recording a
	// single list, without barriers between the initialization dispatches.
	auto output_set = [&](Program program, RID texture) {
		return UniformSetCacheRD::get_singleton()->get_cache(p.shader.version_get_shader(p.version, program), 0,
				RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 0, texture));
	};
	const RID shape_set = output_set(BASE_SHAPE, p.base_shape);
	const RID erosion_set = output_set(EROSION, p.erosion);
	const RID curl_set = UniformSetCacheRD::get_singleton()->get_cache(p.shader.version_get_shader(p.version, EROSION_CURL), 0,
			RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 0, p.erosion_curl),
			RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 1, Vector<RID>({ p.repeat, p.erosion })),
			RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 2, p.fog_noise));
	const bool profile = OS::get_singleton()->get_environment("ANGE_GPU_PASS_PROFILE") == "1";
	if (profile) {
		rd->capture_timestamp("CloudNoise/begin");
	}
	auto cl = rd->compute_list_begin();
	auto fill = [&](Program program, RID set, uint32_t size) {
		rd->compute_list_bind_compute_pipeline(cl, p.pipelines[program]);
		rd->compute_list_bind_uniform_set(cl, set, 0);
		rd->compute_list_dispatch_threads(cl, size, size, size);
	};
	fill(BASE_SHAPE, shape_set, 128);
	fill(EROSION, erosion_set, 32);
	rd->compute_list_add_barrier(cl);
	fill(EROSION_CURL, curl_set, 32);
	rd->compute_list_end();
	if (profile) {
		rd->capture_timestamp("CloudNoise/end");
	}
}

void free_cache(const Cache &c) {
	for (RID id : { c.octmap[0], c.octmap[1], c.params, c.shadow, c.generated, c.weather_max, c.probe }) {
		if (id.is_valid()) {
			RD::get_singleton()->free_rid(id);
		}
	}
}

struct alignas(16) ShadowTaps {
	float hi[6][4], lo[3][4];
};

void build_shadow_taps(ShadowTaps &taps, const float *body, float depth) {
	const Vector3 light(body[0], body[1], body[2]);
	const Vector3 axis = light.cross(Math::abs(light.y) > 0.95f ? Vector3(1, 0, 0) : Vector3(0, 1, 0)).normalized();
	const Vector3 side = light.cross(axis);
	auto store = [](float *dst, const Vector3 &v) {
		for (int i = 0; i < 3; ++i) {
			dst[i] = v[i];
		}
	};
	auto cone = [&](float (*offset)[4], float stride, bool high) {
		const Vector3 d = light * stride;
		const Vector3 a = axis * (0.18f * stride);
		const Vector3 b = side * (0.18f * stride);
		store(offset[0], d * 0.5f);
		store(offset[1], (d - a * 0.74f + b * 0.68f) * 2.0f);
		store(offset[2], (d + a * 0.09f - b) * 5.0f);
		if (high) {
			store(offset[3], (d + a * 0.61f + b * 0.79f) * 11.0f);
			store(offset[4], (d - a * 0.98f - b * 0.17f) * 23.0f);
			store(offset[5], light * (2.5f * depth));
		}
	};
	cone(taps.hi, depth * 0.032f, true);
	cone(taps.lo, depth * 0.12f, false);
}
} // namespace

void init_rainbow() {
	RD *rd = RD::get_singleton();
	RD::TextureFormat format;
	format.width = 256;
	format.height = 1;
	format.format = RD::DATA_FORMAT_R16G16B16A16_SFLOAT;
	format.usage_bits = RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT;
	spectrum = rd->texture_create(format, RD::TextureView());
	RainbowLutShaderRD shader;
	shader.initialize(Vector<String>({ "" }));
	RID version = shader.version_create();
	RID program = shader.version_get_shader(version, 0);
	RID pipeline = rd->compute_pipeline_create(program);
	RID output = UniformSetCacheRD::get_singleton()->get_cache(program, 0, RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 0, spectrum));
	auto list = rd->compute_list_begin();
	rd->compute_list_bind_compute_pipeline(list, pipeline);
	rd->compute_list_bind_uniform_set(list, output, 0);
	rd->compute_list_dispatch(list, 4, 1, 1);
	rd->compute_list_end();
	shader.version_free(version);
}

RID rainbow_lut() {
	return spectrum;
}

float thickness(float base_m) {
	return CLAMP(base_m * 1.75f, 1600.f, 2800.f);
}

void update(RID env, const Transform3D &camera, const Vector3 &sun, const Color &light, float energy, double time, uint64_t frame) {
	auto *storage = RendererEnvironmentStorage::get_singleton();
	const auto cfg = storage->environment_get_cloud_plate(env);
	if (cfg.mode != 2) {
		return;
	}
	if (!programs) {
		initialize();
	}
	Cache &c = caches[env];
	if (c.frame == frame) {
		return;
	}
	RD *rd = RD::get_singleton();
	const RID sky = storage->environment_get_sky(env);
	auto *physical = RendererRD::PhysicalSkyView::get_singleton();
	const auto source = physical->cloud_lighting(sky);
	const bool atmospheric = source.view.is_valid();
	const bool high = cfg.wind.w >= 2;
	constexpr uint32_t size = 512;
	auto &p = *programs;
	const auto weather = storage->environment_get_weather(env);
	const Vector4 &fx = weather.effects;
	const Vector2 controls(fx.x, fx.z);
	const bool update_weather = cfg.texture.is_null() && (!c.generated.is_valid() || c.weather_controls != controls || c.shape.y != cfg.shape.y || c.deck.y != cfg.deck.y || c.weather.is_valid());
	const Vector3 &eye = camera.origin;
	const double dt = time - c.time;
	// A held flash overrides the periodic leader and secondary discharge.
	const double interval = 3.0 / MAX(0.01f, fx.x);
	const float phase = Math::fmod(time, interval);
	float pulse = fx.y;
	if (pulse == 0 && fx.x > 0 && phase < 0.35f) {
		pulse = fx.x * MAX(Math::exp(-phase * 24.f), .62f * Math::exp(-Math::abs(phase - .12f) * 40.f));
		if (pulse < .01f) {
			pulse = 0;
		}
	}
	const bool flash_changed = ((c.pulse == 0.0f) != (pulse == 0.0f)) || Math::abs(pulse - c.pulse) > 0.5f;
	const bool warm = flash_changed || c.size != size || c.deck != cfg.deck || c.eye.distance_squared_to(eye) > 10000 || c.sun.dot(sun) < .985 ||
			(c.shape - cfg.shape).length_squared() > 0.04 || c.weather != cfg.texture || c.atmospheric != atmospheric || dt < 0 || dt > 1;
	struct alignas(16) Params {
		float eye[4], shell[4], wind[4], sun[4], moon[4], gain[4], extinction[4], history[4];
		float zenith[4], horizon[4], azimuth[4];
		int32_t sweep[4];
		float ground[4], shadow_t[4], shadow_b[4];
		float lightning_pos_radius[4], lightning_color_intensity[4], rain_virga_params[4];
		ShadowTaps shadow_taps[2];
		float shadow_meta[4];
	} pc{};
	static_assert(sizeof(Params) == 37 * 16);
	if (c.size != size) {
		free_cache(c);
		for (RID &map : c.octmap) {
			map = make_texture(size, false, RD::DATA_FORMAT_R16G16B16A16_SFLOAT);
		}
		c.params = rd->uniform_buffer_create(sizeof(pc));
		c.size = size;
	}
	constexpr int period = 8;
	static_assert((period & (period - 1)) == 0 && size % (8 * period) == 0);
	static const uint8_t bayer4[16] = { 0, 10, 2, 8, 5, 15, 7, 13, 1, 11, 3, 9, 4, 14, 6, 12 };
	// Interleave the four subpixels of the 8x8 sweep for each 4x4 phase.
	static const uint8_t quadrant[] = { 0, 1, 9, 8 };
	const unsigned cell = bayer4[c.phase / 4];
	const unsigned index = (cell % 4) * 2 + (cell / 4) * 16 + quadrant[c.phase % 4];
	const auto art = storage->environment_get_sky_art(env);
	const Vector3 extinction = physical->cloud_air_extinction(sky, MAX(0.f, (eye.y + cfg.shape.x) * .0005f));
	for (int i = 0; i < 3; ++i) {
		pc.ground[i] = cfg.ground_albedo[i];
		pc.eye[i] = eye[i] * .001f;
		pc.sun[i] = atmospheric ? source.sun[i] : sun[i];
		pc.moon[i] = source.moon[i];
		pc.gain[i] = atmospheric ? source.gain[i] : light[i];
		pc.extinction[i] = extinction[i];
		pc.history[i] = (eye[i] - c.eye[i]) * .001f;
		pc.zenith[i] = art.zenith[i];
		pc.horizon[i] = art.horizon[i];
		pc.azimuth[i] = art.azimuth[i];
	}
	pc.ground[3] = cfg.texture.is_valid() ? 1.f + (cfg.deck.y - .45f) : 0.f;
	pc.eye[3] = cfg.wind.z > 0 ? cfg.wind.z : 6360.f;
	pc.sun[3] = atmospheric ? source.sun.w : energy;
	pc.moon[3] = source.moon.w;
	pc.gain[3] = atmospheric ? source.atmosphere_height : 0.f;
	pc.extinction[3] = source.altitude;
	pc.horizon[3] = art.horizon_power;
	pc.shell[0] = cfg.shape.x * .001f;
	pc.shell[1] = (cfg.deck.x > 0 ? cfg.deck.x : thickness(cfg.shape.x)) * .001f;
	pc.shell[2] = cfg.shape.y;
	pc.shell[3] = cfg.shape.z;
	if (pulse > 0) {
		if (c.pulse == 0 || (fx.y > 0 && warm)) {
			Vector3 forward = -camera.basis.get_column(2);
			forward.y = 0;
			const float angle = fx.y > 0 ? 0 : .48f * Math::sin(Math::floor(time / interval) * 2.4);
			c.strike = eye * .001f + forward.normalized().rotated(Vector3(0, 1, 0), angle) * MAX(2.f, pc.shell[0] * 1.8f);
		}
		pc.lightning_pos_radius[0] = c.strike.x;
		pc.lightning_pos_radius[1] = pc.shell[0] + .4f * pc.shell[1];
		pc.lightning_pos_radius[2] = c.strike.z;
		pc.lightning_pos_radius[3] = CLAMP(.20f * pc.shell[1], .32f, .64f);
		pc.lightning_color_intensity[0] = .53f;
		pc.lightning_color_intensity[1] = .88f;
		pc.lightning_color_intensity[2] = 1.f;
		pc.lightning_color_intensity[3] = 16.f * pulse;
	}
	// Preserve the screen pass's per-pulse history rejection during decay.
	const bool reset_history = warm || c.pulse != pulse;
	c.pulse = pulse;
	c.weather_controls = controls;
	pc.rain_virga_params[0] = fx.z;
	pc.rain_virga_params[1] = fx.x;
	pc.rain_virga_params[2] = time;
	pc.rain_virga_params[3] = fx.w;
	for (int i = 0; i < 2; ++i) {
		// Integrate velocity, including changing headings, in the same
		// world-space coordinates used to reproject the previous frame.
		const float velocity = weather.wind.w > 0 ? weather.wind[i] : cfg.wind[i];
		const float shift = MAX(dt, 0.0) * velocity * .001;
		c.wind[i] = Math::fmod(float(c.wind[i]) + shift, 128.f);
		pc.wind[i] = c.wind[i];
		pc.wind[2 + i] = velocity * .06f;
		pc.history[2 * i] -= shift;
	}
	// The atmospheric LUT decides which body wins at twilight on the GPU.
	build_shadow_taps(pc.shadow_taps[0], pc.sun, pc.shell[1]);
	build_shadow_taps(pc.shadow_taps[1], pc.moon, pc.shell[1]);
	pc.shadow_meta[0] = 0.5f / pc.eye[3];
	pc.shadow_meta[1] = 1.0f / pc.shell[1];
	pc.shadow_meta[2] = pc.eye[0] - pc.wind[0];
	pc.shadow_meta[3] = pc.eye[2] - pc.wind[1];
	pc.history[3] = 1.0 - Math::exp(-MAX(dt, .001) * period * period * 4.0);
	pc.sweep[0] = warm ? 1 : period;
	pc.sweep[1] = warm ? 0 : index % period;
	pc.sweep[2] = warm ? 0 : index / period;
	pc.sweep[3] = c.generation % 256;
	// Never reuse an optical map under a different light projection.
	bool refresh_shadow = update_weather || c.deck != cfg.deck || c.shape != cfg.shape ||
			c.weather != cfg.texture || c.sun != sun || dt < 0 || dt > 1;
	c.eye = eye;
	c.deck = cfg.deck;
	c.sun = sun;
	c.frame = frame;
	c.time = time;
	c.weather = cfg.texture;
	c.atmospheric = atmospheric;
	c.shape = cfg.shape;
	c.front ^= 1;
	const uint32_t shadow_size = cfg.wind.w > 0 && cfg.shape.w > 0 && cfg.shape.z > 0 && sun.y > .02f ? (high ? 512 : 256) : 0;
	if (c.shadow_size != shadow_size) {
		refresh_shadow = true;
		if (c.shadow.is_valid()) {
			rd->free_rid(c.shadow);
		}
		c.shadow = shadow_size ? make_texture(shadow_size, false, RD::DATA_FORMAT_R16G16_SFLOAT) : RID();
		c.shadow_size = shadow_size;
	}
	if (shadow_size) {
		Vector3 t(sun.z, 0, -sun.x);
		t = t.length_squared() > 0 ? t.normalized() : Vector3(1, 0, 0);
		const Vector3 b = sun.cross(t);
		const float pitch = 10000.f / shadow_size;
		const Vector3 center(eye.x, 0, eye.z);
		for (int i = 0; i < 3; ++i) {
			pc.shadow_t[i] = t[i];
			pc.shadow_b[i] = b[i];
		}
		pc.shadow_t[3] = Math::round(center.dot(t) / pitch) * pitch * .001f;
		pc.shadow_b[3] = Math::round(center.dot(b) / pitch) * pitch * .001f;
		const Vector4 origin(sun.y, b.y, .5f - pc.shadow_t[3] * .1f, .5f - pc.shadow_b[3] * .1f);
		refresh_shadow |= c.origin != origin || (frame - c.shadow_frame >= 2 && (c.wind != c.shadow_wind || fx.x > 0));
		c.control = Vector4(2, t.x, cfg.shape.w, t.z);
		c.origin = origin;
	}
	rd->buffer_update(c.params, 0, sizeof(pc), &pc);
	if (update_weather) {
		if (c.generated.is_null()) {
			c.generated = make_texture(512, false, RD::DATA_FORMAT_R8G8B8A8_UNORM);
		}
		if (c.weather_max.is_null()) {
			c.weather_max = make_texture(64, false, RD::DATA_FORMAT_R8G8_UNORM, WEATHER_LEVELS);
			// RD releases these views with their parent in free_cache().
			for (uint32_t i = 0; i < WEATHER_LEVELS; ++i) {
				c.weather_levels[i] = rd->texture_create_shared_from_slice(RD::TextureView(), c.weather_max, 0, i);
			}
		}
		const RID output = UniformSetCacheRD::get_singleton()->get_cache(p.shader.version_get_shader(p.version, WEATHER), 0,
				RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 0, c.generated));
		RID maxima[WEATHER_LEVELS];
		for (uint32_t i = 0; i < WEATHER_LEVELS; ++i) {
			const RID src = i == 0 ? c.generated : c.weather_levels[i - 1];
			const RID shader = p.shader.version_get_shader(p.version, i == 0 ? WEATHER_MAX : WEATHER_MAX_MIP);
			maxima[i] = UniformSetCacheRD::get_singleton()->get_cache(shader, 0,
					RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 0, c.weather_levels[i]),
					RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 1, Vector<RID>({ p.nearest_repeat, src })));
		}
		const float weather_controls[4] = { float(cfg.shape.y), float(cfg.deck.y), float(fx.x), float(fx.z) };
		auto list = rd->compute_list_begin();
		rd->compute_list_bind_compute_pipeline(list, p.pipelines[WEATHER]);
		rd->compute_list_bind_uniform_set(list, output, 0);
		rd->compute_list_set_push_constant(list, weather_controls, sizeof(weather_controls));
		rd->compute_list_dispatch(list, 64, 64, 1);
		for (uint32_t i = 0; i < WEATHER_LEVELS; ++i) {
			rd->compute_list_add_barrier(list);
			rd->compute_list_bind_compute_pipeline(list, p.pipelines[i == 0 ? WEATHER_MAX : WEATHER_MAX_MIP]);
			rd->compute_list_bind_uniform_set(list, maxima[i], 0);
			rd->compute_list_dispatch_threads(list, 64u >> i, 64u >> i, 1);
		}
		rd->compute_list_end();
	}
	auto *textures = RendererRD::TextureStorage::get_singleton();
	const RID envelope = cfg.texture.is_valid() ? textures->texture_get_rd_texture(cfg.texture, false) : c.generated;
	const RID sky_view = atmospheric ? source.view : textures->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_BLACK);
	const RID trans = atmospheric ? source.transmittance : textures->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_WHITE);
	auto sampled = [](int binding, RID sampler, RID texture) {
		return RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, binding, Vector<RID>({ sampler, texture }));
	};
	RID probe = textures->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_BLACK);
	if (pulse > 0 || fx.w > 0) {
		if (c.probe.is_null()) {
			RD::TextureFormat format;
			format.width = 4;
			format.height = 1;
			format.format = RD::DATA_FORMAT_R32G32B32A32_SFLOAT;
			format.usage_bits = RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT;
			c.probe = rd->texture_create(format, RD::TextureView());
		}
		probe = c.probe;
		const RID output = UniformSetCacheRD::get_singleton()->get_cache(p.probe.version_get_shader(p.probe_version, 0), 0,
				RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 0, probe),
				sampled(1, p.repeat, p.base_shape), sampled(2, p.repeat, p.erosion), sampled(3, p.repeat, envelope),
				sampled(4, p.clamp, sky_view), sampled(5, p.clamp, trans),
				RD::Uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 7, c.params));
		auto list = rd->compute_list_begin();
		rd->compute_list_bind_compute_pipeline(list, p.probe_pipeline);
		rd->compute_list_bind_uniform_set(list, output, 0);
		rd->compute_list_dispatch(list, 1, 1, 1);
		rd->compute_list_end();
	}
	const RID maxima = cfg.texture.is_valid() ? textures->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_WHITE) : c.weather_max;
	c.field = { c.params, p.base_shape, p.erosion, envelope, sky_view, trans, p.repeat, p.clamp,
		Vector4(c.wind.x, c.wind.y, cfg.shape.y, cfg.shape.z), probe, reset_history, pulse > 0, maxima, p.nearest_repeat, Vector2(pc.shell[0], pc.shell[1]) };
	static const bool profile = OS::get_singleton()->get_environment("ANGE_GPU_PASS_PROFILE") == "1";
	// Keep the probe in its own list: binding 11 below consumes its writes.
	const bool deep = pc.ground[3] <= 0.0f && pc.shell[1] >= 0.75f;
	const Program march = deep ? MARCH_DEEP : MARCH;
	RID shadow_set;
	if (shadow_size && refresh_shadow) {
		c.shadow_frame = frame;
		c.shadow_wind = c.wind;
		shadow_set = UniformSetCacheRD::get_singleton()->get_cache(p.shadow.version_get_shader(p.shadow_version, deep), 0,
				RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 0, c.shadow),
				sampled(1, p.repeat, p.base_shape), sampled(2, p.repeat, p.erosion), sampled(3, p.repeat, envelope),
				sampled(4, p.clamp, sky_view), sampled(5, p.clamp, trans),
				RD::Uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 7, c.params));
	}
	RID set = UniformSetCacheRD::get_singleton()->get_cache(p.shader.version_get_shader(p.version, march), 0,
			RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 0, c.octmap[c.front]),
			sampled(1, p.repeat, p.base_shape), sampled(2, p.repeat, p.erosion), sampled(3, p.repeat, envelope),
			sampled(4, p.clamp, sky_view), sampled(5, p.clamp, trans), sampled(6, p.clamp, c.octmap[c.front ^ 1]),
			sampled(11, p.clamp, probe),
			RD::Uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 7, c.params));
	if (profile) {
		rd->capture_timestamp("HemioctCloud/begin");
	}
	// Shadow writes a separate image. CARRY skips exactly the lattice owned by
	// MARCH and both sample only the opposite parity. RDG tracks storage usage
	// for the entire list, with no intervening layout transition or dependency.
	auto cl = rd->compute_list_begin();
	if (shadow_set.is_valid()) {
		rd->compute_list_bind_compute_pipeline(cl, p.shadow_pipelines[deep]);
		rd->compute_list_bind_uniform_set(cl, shadow_set, 0);
		rd->compute_list_dispatch(cl, shadow_size / 8, shadow_size / 8, 1);
	}
	if (!warm) {
		rd->compute_list_bind_compute_pipeline(cl, p.pipelines[CARRY]);
		rd->compute_list_bind_uniform_set(cl, set, 0);
		rd->compute_list_dispatch(cl, size / 8, size / 8, 1);
	}
	rd->compute_list_bind_compute_pipeline(cl, p.pipelines[march]);
	rd->compute_list_bind_uniform_set(cl, set, 0);
	const uint32_t groups = size / (8 * pc.sweep[0]);
	rd->compute_list_dispatch(cl, groups, groups, 1);
	rd->compute_list_end();
	if (profile) {
		rd->capture_timestamp("HemioctCloud/end");
	}
	c.phase = warm ? 0 : (c.phase + 1) % (period * period);
	if (c.phase == 0) {
		++c.generation;
	}
}

const Field &field(RID env) {
	return caches[env].field;
}

Vector2 wind_offset(RID env, const Vector4 &wind, float time) {
	const Cache *c = caches.getptr(env);
	return c ? c->wind * 1000.f : Vector2(wind.x, wind.y) * time;
}

RID weather_probe(RID env) {
	const Cache *c = caches.getptr(env);
	return c && c->field.probe.is_valid() ? c->field.probe : RendererRD::TextureStorage::get_singleton()->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_BLACK);
}

RID shadow(RID env, float *control, float *origin) {
	const Cache *c = caches.getptr(env);
	if (!c || !c->shadow.is_valid()) {
		return RID();
	}
	if (control) {
		for (int i = 0; i < 4; ++i) {
			control[i] = c->control[i];
			origin[i] = c->origin[i];
		}
	}
	return c->shadow;
}

RID texture(RID env) {
	const Cache *c = caches.getptr(env);
	return c ? c->octmap[c->front] : RID();
}
RID erosion_texture() {
	if (!programs) {
		initialize();
	}
	return programs->erosion;
}
RID fog_noise_texture() {
	if (!programs) {
		initialize();
	}
	return programs->fog_noise;
}

RID erosion_curl_texture() {
	if (!programs) {
		initialize();
	}
	return programs->erosion_curl;
}
Vector3 origin(RID env) {
	const Cache *c = caches.getptr(env);
	return c ? c->eye : Vector3();
}
uint64_t generation(RID env) {
	const Cache *c = caches.getptr(env);
	return c ? c->generation : 0;
}

void release(RID env) {
	const Cache *c = caches.getptr(env);
	if (!c) {
		return;
	}
	free_cache(*c);
	caches.erase(env);
}

void shutdown() {
	if (spectrum.is_valid()) {
		RD::get_singleton()->free_rid(spectrum);
		spectrum = RID();
	}
	if (!programs) {
		return;
	}
	RD *rd = RD::get_singleton();
	for (const auto &entry : caches) {
		free_cache(entry.value);
	}
	caches.clear();
	auto &p = *programs;
	for (RID pipe : p.pipelines) {
		rd->free_rid(pipe);
	}
	p.shader.version_free(p.version);
	p.probe.version_free(p.probe_version);
	p.shadow.version_free(p.shadow_version);
	for (RID id : { p.clamp, p.repeat, p.nearest_repeat, p.base_shape, p.erosion, p.fog_noise, p.erosion_curl }) {
		if (id.is_valid()) {
			rd->free_rid(id);
		}
	}
	memdelete(programs);
	programs = nullptr;
}
} // namespace HemioctCloudCache
