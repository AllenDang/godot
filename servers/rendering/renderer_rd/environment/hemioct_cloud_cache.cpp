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
	RID octmap;
	Vector3 eye, forward, sun;
	uint64_t frame = UINT64_MAX, generation = 0;
	unsigned phase = 0;
};
HashMap<RID, Cache> caches;
struct Programs {
	HemioctCloudMarchShaderRD shader;
	RID version, pipelines[3], noise, weather, sampler;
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

void fill_source(int i, RID texture) {
	auto &p = *programs;
	RD *rd = RD::get_singleton();
	RID set = UniformSetCacheRD::get_singleton()->get_cache(p.shader.version_get_shader(p.version, i), 0,
			RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 0, texture));
	auto cl = rd->compute_list_begin();
	rd->compute_list_bind_compute_pipeline(cl, p.pipelines[i]);
	rd->compute_list_bind_uniform_set(cl, set, 0);
	rd->compute_list_dispatch(cl, i == 0 ? 8 : 32, i == 0 ? 8 : 32, i == 0 ? 8 : 1);
	rd->compute_list_end();
}

void initialize() {
	programs = memnew(Programs);
	auto &p = *programs;
	RD *rd = RD::get_singleton();
	p.shader.initialize(Vector<String>({ "#define CLOUD_NOISE\n", "#define CLOUD_WEATHER\n", "" }));
	p.version = p.shader.version_create();
	for (int i = 0; i < 3; ++i) {
		p.pipelines[i] = rd->compute_pipeline_create(p.shader.version_get_shader(p.version, i));
	}
	p.noise = make_texture(32, true, RD::DATA_FORMAT_R8_UNORM);
	RD::SamplerState s;
	s.mag_filter = s.min_filter = RD::SAMPLER_FILTER_LINEAR;
	s.repeat_u = s.repeat_v = s.repeat_w = RD::SAMPLER_REPEAT_MODE_REPEAT;
	p.sampler = rd->sampler_create(s);
	fill_source(0, p.noise);
}
} // namespace

void update(RID env, const Vector3 &eye, const Vector3 &forward, const Vector3 &sun, const Color &light, float energy, double time, uint64_t frame) {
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
	const bool warm = c.octmap.is_null() || c.eye.distance_squared_to(eye) > 10000 || c.sun.dot(sun) < .985 || c.forward.dot(forward) < .8;
	if (c.octmap.is_null()) {
		c.octmap = make_texture(512, false, RD::DATA_FORMAT_R16G16B16A16_SFLOAT);
	}
	c.eye = eye;
	c.forward = forward;
	c.sun = sun;
	c.frame = frame;
	const int period = warm ? 1 : (cfg.wind.w == 2 ? 2 : 4);
	// Bayer rank -> subpixel offset, including the four checkerboard quadrants.
	static const uint8_t bayer[16] = { 0, 10, 2, 8, 5, 15, 7, 13, 1, 11, 3, 9, 4, 14, 6, 12 };
	unsigned index = bayer[c.phase % (period * period)];
	if (period == 2) {
		index = (index & 3u) / 2u + (index / 4u) / 2u * 2u;
	}
	if (warm) {
		index = 0;
	}
	struct alignas(16) Push {
		float eye[4], shell[4], wind[4], sun[4], direct[4], horizon[4], extinction[4];
		int32_t sweep[4];
	} pc{};
	const auto art = storage->environment_get_sky_art(env);
	const RID sky = storage->environment_get_sky(env);
	auto *physical = RendererRD::PhysicalSkyView::get_singleton();
	RID haze = physical->get_distant_irradiance(sky);
	pc.extinction[3] = haze.is_valid() ? 1.f : 0.f;
	const Vector3 extinction = physical->cloud_air_extinction(sky, MAX(0.f, (eye.y + cfg.shape.x) * .0005f));
	if (haze.is_null()) {
		haze = RendererRD::TextureStorage::get_singleton()->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_BLACK);
	}
	const float daylight = CLAMP(sun.y * 3.f + .18f, .025f, 1.f);
	for (int i = 0; i < 3; ++i) {
		pc.extinction[i] = extinction[i];
		pc.eye[i] = eye[i] * .001f;
		pc.sun[i] = sun[i];
		pc.direct[i] = light[i] * art.azimuth[i];
		pc.horizon[i] = (i == 0 ? .49f : (i == 1 ? .64f : .88f)) * art.horizon[i] * daylight;
	}
	pc.eye[3] = cfg.wind.z > 0 ? cfg.wind.z : 6360.f;
	pc.sun[3] = energy;
	pc.shell[0] = cfg.shape.x * .001f;
	pc.shell[1] = MAX(.4f, pc.shell[0] * .55f);
	pc.shell[2] = cfg.shape.y;
	pc.shell[3] = cfg.shape.z;
	pc.wind[0] = Math::fmod(time * cfg.wind.x * .001, 64.0);
	pc.wind[1] = Math::fmod(time * cfg.wind.y * .001, 64.0);
	pc.sweep[0] = period;
	pc.sweep[1] = index % period;
	pc.sweep[2] = index / period;
	pc.sweep[3] = warm ? 4 : (period == 4 ? 8 : 12);
	auto &p = *programs;
	if (cfg.texture.is_null() && p.weather.is_null()) {
		p.weather = make_texture(256, false, RD::DATA_FORMAT_R8G8B8A8_UNORM);
		fill_source(1, p.weather);
	}
	RID envelope = cfg.texture.is_valid() ? RendererRD::TextureStorage::get_singleton()->texture_get_rd_texture(cfg.texture, false) : p.weather;
	RID set = UniformSetCacheRD::get_singleton()->get_cache(p.shader.version_get_shader(p.version, 2), 0,
			RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 0, c.octmap),
			RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 1, Vector<RID>({ p.sampler, p.noise })),
			RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 2, Vector<RID>({ p.sampler, envelope })),
			RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 3, Vector<RID>({ p.sampler, haze })));
	RD *rd = RD::get_singleton();
	static const bool profile = OS::get_singleton()->get_environment("ANGE_GPU_PASS_PROFILE") == "1";
	if (profile) {
		rd->capture_timestamp("HemioctCloud/begin");
	}
	auto cl = rd->compute_list_begin();
	rd->compute_list_bind_compute_pipeline(cl, p.pipelines[2]);
	rd->compute_list_bind_uniform_set(cl, set, 0);
	rd->compute_list_set_push_constant(cl, &pc, sizeof(pc));
	rd->compute_list_dispatch(cl, 64 / period, 64 / period, 1);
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
	return c ? c->octmap : RID();
}
RID erosion_texture() {
	if (!programs) initialize();
	return programs->noise;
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
	RD *rd = RD::get_singleton();
	rd->free_rid(c->octmap);
	caches.erase(env);
}

void shutdown() {
	if (!programs) {
		return;
	}
	RD *rd = RD::get_singleton();
	for (const auto &entry : caches) {
		rd->free_rid(entry.value.octmap);
	}
	caches.clear();
	auto &p = *programs;
	for (RID pipe : p.pipelines) {
		rd->free_rid(pipe);
	}
	p.shader.version_free(p.version);
	for (RID id : { p.sampler, p.weather, p.noise }) {
		if (id.is_valid()) rd->free_rid(id);
	}
	memdelete(programs);
	programs = nullptr;
}
} // namespace HemioctCloudCache
