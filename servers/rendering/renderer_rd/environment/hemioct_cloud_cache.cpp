#include "hemioct_cloud_cache.h"

#include "physical_sky_view.h"

#include "core/os/os.h"
#include "servers/rendering/renderer_rd/shaders/environment/hemioct_cloud_march.glsl.gen.h"
#include "servers/rendering/renderer_rd/storage_rd/texture_storage.h"
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"
#include "servers/rendering/storage/environment_storage.h"

namespace HemioctCloudCache {
namespace {
struct Cache {
	RID octmap[2], params, weather;
	bool atmospheric = false;
	Vector2 wind;
	unsigned front = 0;
	uint32_t size = 0;
	Vector4 shape;
	double time = 0;
	Vector3 eye, sun, forward;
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
	PROGRAM_COUNT
};
struct Programs {
	HemioctCloudMarchShaderRD shader;
	RID version, pipelines[PROGRAM_COUNT], base_shape, erosion, weather, repeat, clamp;
};
Programs *programs = nullptr;

RID make_texture(uint32_t size, bool volume, RD::DataFormat format) {
	RD::TextureFormat f;
	f.width = f.height = size;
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
	p.shader.initialize(Vector<String>({ "#define CLOUD_NOISE\n", "#define CLOUD_WEATHER\n", "", "#define CLOUD_NOISE\n#define CLOUD_EROSION\n", "#define CLOUD_CARRY\n" }));
	p.version = p.shader.version_create();
	for (int i = 0; i < PROGRAM_COUNT; ++i) {
		p.pipelines[i] = rd->compute_pipeline_create(p.shader.version_get_shader(p.version, i));
	}
	p.base_shape = make_texture(128, true, RD::DATA_FORMAT_R8G8B8A8_UNORM);
	p.erosion = make_texture(32, true, RD::DATA_FORMAT_R8G8B8A8_UNORM);
	p.weather = make_texture(512, false, RD::DATA_FORMAT_R8G8B8A8_UNORM);
	RD::SamplerState s;
	s.mag_filter = s.min_filter = RD::SAMPLER_FILTER_LINEAR;
	p.clamp = rd->sampler_create(s);
	s.repeat_u = s.repeat_v = s.repeat_w = RD::SAMPLER_REPEAT_MODE_REPEAT;
	p.repeat = rd->sampler_create(s);
	// The three outputs are independent. Build all sets before recording a
	// single list, without barriers between the initialization dispatches.
	auto output_set = [&](Program program, RID texture) {
		return UniformSetCacheRD::get_singleton()->get_cache(p.shader.version_get_shader(p.version, program), 0,
				RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 0, texture));
	};
	const RID shape_set = output_set(BASE_SHAPE, p.base_shape);
	const RID erosion_set = output_set(EROSION, p.erosion);
	const RID weather_set = output_set(WEATHER, p.weather);
	const bool profile = OS::get_singleton()->get_environment("ANGE_GPU_PASS_PROFILE") == "1";
	if (profile) {
		rd->capture_timestamp("CloudNoise/begin");
	}
	auto cl = rd->compute_list_begin();
	auto fill = [&](Program program, RID set, uint32_t size) {
		rd->compute_list_bind_compute_pipeline(cl, p.pipelines[program]);
		rd->compute_list_bind_uniform_set(cl, set, 0);
		rd->compute_list_dispatch_threads(cl, size, size, program == WEATHER ? 1 : size);
	};
	fill(BASE_SHAPE, shape_set, 128);
	fill(EROSION, erosion_set, 32);
	fill(WEATHER, weather_set, 512);
	rd->compute_list_end();
	if (profile) {
		rd->capture_timestamp("CloudNoise/end");
	}
}

void free_cache(const Cache &c) {
	for (RID id : { c.octmap[0], c.octmap[1], c.params }) {
		if (id.is_valid()) {
			RD::get_singleton()->free_rid(id);
		}
	}
}
} // namespace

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
	const bool high = cfg.wind.w == 2;
	const uint32_t size = high ? 1024 : 512;
	const Vector3 &eye = camera.origin;
	const Vector3 forward = -camera.basis.get_column(2);
	const double dt = time - c.time;
	const bool warm = c.size != size || c.eye.distance_squared_to(eye) > 10000 || c.sun.dot(sun) < .985 ||
			(c.shape - cfg.shape).length_squared() > 0.04 || c.weather != cfg.texture || c.atmospheric != atmospheric || dt < 0 || dt > 1;
	struct alignas(16) Params {
		float eye[4], shell[4], wind[4], sun[4], moon[4], gain[4], extinction[4], history[4];
		float zenith[4], horizon[4], azimuth[4];
		int32_t sweep[4];
	} pc{};
	if (c.size != size) {
		free_cache(c);
		for (RID &map : c.octmap) {
			map = make_texture(size, false, RD::DATA_FORMAT_R16G16B16A16_SFLOAT);
		}
		c.params = rd->uniform_buffer_create(sizeof(pc));
		c.size = size;
	}
	// Increase the update rate on rapid translations, pans or solar motion.
	const bool fast = c.eye.distance_squared_to(eye) > 1.0 || c.forward.dot(forward) < 0.9994 || c.sun.dot(sun) < 0.999998;
	const int period = high && fast ? 2 : 4;
	static const uint8_t bayer2[4] = { 0, 3, 1, 2 };
	static const uint8_t bayer4[16] = { 0, 10, 2, 8, 5, 15, 7, 13, 1, 11, 3, 9, 4, 14, 6, 12 };
	const unsigned index = period == 2 ? bayer2[c.phase % 4] : bayer4[c.phase % 16];
	const auto art = storage->environment_get_sky_art(env);
	const Vector3 extinction = physical->cloud_air_extinction(sky, MAX(0.f, (eye.y + cfg.shape.x) * .0005f));
	for (int i = 0; i < 3; ++i) {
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
	pc.eye[3] = cfg.wind.z > 0 ? cfg.wind.z : 6360.f;
	pc.sun[3] = atmospheric ? source.sun.w : energy;
	pc.moon[3] = source.moon.w;
	pc.gain[3] = atmospheric ? source.atmosphere_height : 0.f;
	pc.extinction[3] = source.altitude;
	pc.horizon[3] = art.horizon_power;
	pc.shell[0] = cfg.shape.x * .001f;
	pc.shell[1] = thickness(cfg.shape.x) * .001f;
	pc.shell[2] = cfg.shape.y;
	pc.shell[3] = cfg.shape.z;
	for (int i = 0; i < 2; ++i) {
		// Integrate velocity, including changing headings, in the same
		// world-space coordinates used to reproject the previous frame.
		const float shift = MAX(dt, 0.0) * cfg.wind[i] * .001;
		c.wind[i] = Math::fmod(c.wind[i] + shift, 128.f);
		pc.wind[i] = c.wind[i];
		pc.wind[2 + i] = cfg.wind[i] * .06f;
		pc.history[2 * i] += shift;
	}
	pc.history[3] = 1.0 - Math::exp(-MAX(dt, .001) * period * period * 4.0);
	pc.sweep[0] = warm ? 1 : period;
	pc.sweep[1] = warm ? 0 : index % period;
	pc.sweep[2] = warm ? 0 : index / period;
	pc.sweep[3] = c.generation % 256;
	c.eye = eye;
	c.forward = forward;
	c.sun = sun;
	c.frame = frame;
	c.time = time;
	c.weather = cfg.texture;
	c.atmospheric = atmospheric;
	c.shape = cfg.shape;
	c.front ^= 1;
	rd->buffer_update(c.params, 0, sizeof(pc), &pc);

	auto &p = *programs;
	auto *textures = RendererRD::TextureStorage::get_singleton();
	const RID envelope = cfg.texture.is_valid() ? textures->texture_get_rd_texture(cfg.texture, false) : p.weather;
	const RID sky_view = atmospheric ? source.view : textures->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_BLACK);
	const RID trans = atmospheric ? source.transmittance : textures->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_WHITE);
	auto sampled = [](int binding, RID sampler, RID texture) {
		return RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, binding, Vector<RID>({ sampler, texture }));
	};
	RID set = UniformSetCacheRD::get_singleton()->get_cache(p.shader.version_get_shader(p.version, MARCH), 0,
			RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 0, c.octmap[c.front]),
			sampled(1, p.repeat, p.base_shape), sampled(2, p.repeat, p.erosion), sampled(3, p.repeat, envelope),
			sampled(4, p.clamp, sky_view), sampled(5, p.clamp, trans), sampled(6, p.clamp, c.octmap[c.front ^ 1]),
			RD::Uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 7, c.params));
	static const bool profile = OS::get_singleton()->get_environment("ANGE_GPU_PASS_PROFILE") == "1";
	if (profile) {
		rd->capture_timestamp("HemioctCloud/begin");
	}
	// Keep carry-over threads out of the ray marcher. The two kernels
	// own disjoint texels, and both read only the previous octmap.
	if (!warm) {
		auto reproject = rd->compute_list_begin();
		rd->compute_list_bind_compute_pipeline(reproject, p.pipelines[CARRY]);
		rd->compute_list_bind_uniform_set(reproject, set, 0);
		rd->compute_list_dispatch(reproject, size / 8, size / 8, 1);
		rd->compute_list_end();
		if (profile) {
			rd->capture_timestamp("HemioctCloud/reprojected");
		}
	}
	auto cl = rd->compute_list_begin();
	rd->compute_list_bind_compute_pipeline(cl, p.pipelines[MARCH]);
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
	for (RID id : { p.clamp, p.repeat, p.weather, p.base_shape, p.erosion }) {
		if (id.is_valid()) {
			rd->free_rid(id);
		}
	}
	memdelete(programs);
	programs = nullptr;
}
} // namespace HemioctCloudCache
