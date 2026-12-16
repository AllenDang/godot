#include "water_fft.h"

#include "servers/rendering/renderer_rd/environment/aerial_perspective.h"
#include "servers/rendering/renderer_rd/environment/hemioct_cloud_cache.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/planar_reflection.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/water_fft_butterfly.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/water_fft_init.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/water_fft_pack.glsl.gen.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_buffers_rd.h"
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"
#include "servers/rendering/rendering_server_globals.h"
#include "servers/rendering/storage/environment_storage.h"

#include <cfloat>

struct WaterFFT::Programs {
	template <typename T>
	struct Kernel {
		T shader;
		RID version, code, pipeline;
		Kernel() {
			shader.initialize(Vector<String>({ "" }));
			version = shader.version_create();
			code = shader.version_get_shader(version, 0);
			pipeline = RD::get_singleton()->compute_pipeline_create(code);
		}
		~Kernel() { shader.version_free(version); }
	};
	Kernel<WaterFftInitShaderRD> init;
	Kernel<WaterFftButterflyShaderRD> transform;
	Kernel<WaterFftPackShaderRD> pack;
	Kernel<PlanarReflectionShaderRD> planar;
};

// Bound the positive half-plane in texture space. Use the uploaded floats,
// including projection jitter and Y correction. A positive normalized ray.y
// requires a positive numerator, independently of the length of the ray.
static Rect2i reflection_dispatch_rect(Size2i size, double start, double du, double dv) {
	// Cover FP32 UV division, two products and two adds, including cancellation.
	const double margin = 8.0 * FLT_EPSILON * (Math::abs(start) + Math::abs(du) + Math::abs(dv)) + 8.0 * FLT_MIN;
	const double peak = start + MAX(du, 0.0) + MAX(dv, 0.0) + margin;
	if (peak <= 0.0) {
		return Rect2i();
	}
	Rect2i rect(Point2i(), size);
	for (int axis = 0; axis < 2; ++axis) {
		const double slope = axis == 0 ? du : dv;
		// Maximize over the other axis. Keep one extra pixel at the crossing.
		if (peak < Math::abs(slope)) {
			rect.size[axis] = MIN(size[axis], int(Math::ceil(size[axis] * (peak / Math::abs(slope)))) + 1);
			if (slope > 0.0) {
				rect.position[axis] = size[axis] - rect.size[axis];
			}
		}
	}
	return rect;
}

WaterFFT::~WaterFFT() {
	if (programs) memdelete(programs);
}

WaterFFT::Textures WaterFFT::render(const RenderDataRD *data, const AABB &bounds, double time) {
	if (!programs) programs = memnew(Programs);
	auto &p = *programs;
	auto *rd = RD::get_singleton();
	auto *cache = UniformSetCacheRD::get_singleton();
	const Ref<RenderSceneBuffersRD> rb = data->render_buffers;
	const Size2i half = (rb->get_internal_size() + Size2i(1, 1)) / 2;
	auto texture = [&](const StringName &name, RD::DataFormat format, Size2i size) {
		return rb->create_texture(SNAME("ultra_water"), name, format,
				RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT, RD::TEXTURE_SAMPLES_1, size);
	};
	const Size2i grid(256, 256);
	const RID a = texture(SNAME("spectrum"), RD::DATA_FORMAT_R32G32B32A32_SFLOAT, grid);
	const RID b = texture(SNAME("rows"), RD::DATA_FORMAT_R32G32B32A32_SFLOAT, grid);
	Textures out;
	out.displacement = texture(SNAME("displacement"), RD::DATA_FORMAT_R16G16B16A16_SFLOAT, grid);
	out.normal = texture(SNAME("normal"), RD::DATA_FORMAT_R16G16B16A16_SFLOAT, grid);
	auto image = [](int i, RID tex) { return RD::Uniform(RD::UNIFORM_TYPE_IMAGE, i, tex); };
	const auto weather = RendererEnvironmentStorage::get_singleton()->environment_get_weather(data->environment);
	const float forcing[] = { float(weather.wind.x), float(weather.wind.y), float(weather.effects.x), float(time) };
	const RID clouds = HemioctCloudCache::texture(data->environment);
	const Transform3D &camera = data->scene_data->cam_transform;
	const float level = bounds.get_center().y;
	const bool mirror = bounds.size.y < 0.001f && clouds.is_valid() && camera.origin.y > level && !data->scene_data->cam_orthogonal;
	if (mirror) {
		out.planar = rb->create_texture(SNAME("ultra_water"), SNAME("planar"), RD::DATA_FORMAT_R16G16B16A16_SFLOAT,
				RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_CAN_COPY_TO_BIT, RD::TEXTURE_SAMPLES_1, half);
	}
	rd->draw_command_begin_label("Ultra lake");
	auto list = rd->compute_list_begin();
	auto dispatch = [&](RID pipeline, RID set, int x, int y, const void *push, uint32_t bytes) {
		rd->compute_list_bind_compute_pipeline(list, pipeline);
		rd->compute_list_bind_uniform_set(list, set, 0);
		if (bytes) rd->compute_list_set_push_constant(list, push, bytes);
		rd->compute_list_dispatch(list, x, y, 1);
	};
	RENDER_TIMESTAMP("Unified WaterFFT");
	dispatch(p.init.pipeline, cache->get_cache(p.init.code, 0, image(0, a)), 32, 32, forcing, sizeof(forcing));
	for (uint32_t axis = 0; axis < 2; ++axis) {
		rd->compute_list_add_barrier(list);
		dispatch(p.transform.pipeline, cache->get_cache(p.transform.code, 0,
				image(0, axis ? b : a), image(1, axis ? a : b)), 256, 1, &axis, sizeof(axis));
	}
	rd->compute_list_add_barrier(list);
	dispatch(p.pack.pipeline, cache->get_cache(p.pack.code, 0, image(0, a), image(1, out.displacement), image(2, out.normal)), 32, 32, nullptr, 0);
	rd->compute_list_end();
	if (mirror) {
		RENDER_TIMESTAMP("Unified PlanarReflection");
		const auto &maps = RendererRD::AerialPerspective::get_singleton()->get_height_maps();
		const auto &field = HemioctCloudCache::field(data->environment);
		const Projection inv = data->scene_data->get_cam_projection().inverse();
		auto direction = [&](float x, float y) {
			const Vector4 v = inv.xform(Vector4(x, y, 1, 1));
			Vector3 ray = camera.basis.xform(Vector3(v.x, v.y, v.z));
			ray.y = -ray.y;
			return ray;
		};
		struct {
			decltype(maps.relief) relief;
			float eye[4], start[4], du[4], dv[4];
			int32_t dispatch_rect[4];
		} push{};
		static_assert(sizeof(push) == 128);
		push.relief = maps.relief;
		const Vector3 start = direction(-1, -1);
		const Vector3 du = direction(1, -1) - start;
		const Vector3 dv = direction(-1, 1) - start;
		for (int i = 0; i < 3; ++i) {
			push.eye[i] = camera.origin[i];
			push.start[i] = start[i];
			push.du[i] = du[i];
			push.dv[i] = dv[i];
		}
		push.eye[1] = 2.0f * level - push.eye[1];
		push.eye[3] = level;
		const Rect2i rect = reflection_dispatch_rect(half, push.start[1], push.du[1], push.dv[1]);
		if (rect.size != half && (out.planar != previous_planar || !rect.encloses(previous_rect))) {
			// Materials can sample any UV, including across the horizon. Preserve
			// the shader's transparent black even when no invocation survives.
			rd->texture_clear(out.planar, Color(0, 0, 0, 0), 0, 1, 0, 1);
		}
		previous_planar = out.planar;
		previous_rect = rect;
		if (!rect.has_area()) {
			rd->draw_command_end_label();
			return out;
		}
		push.dispatch_rect[0] = rect.position.x;
		push.dispatch_rect[1] = rect.position.y;
		push.dispatch_rect[2] = rect.size.x;
		push.dispatch_rect[3] = rect.size.y;
		list = rd->compute_list_begin();
		auto sampled = [&](int i, RID tex) {
			return RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, i, Vector<RID>({ field.clamp, tex }));
		};
		dispatch(p.planar.pipeline, cache->get_cache(p.planar.code, 0, image(0, out.planar),
				sampled(1, maps.terrain.is_valid() ? maps.terrain : field.sky),
				sampled(2, maps.horizon.is_valid() ? maps.horizon : field.sky), sampled(3, clouds), sampled(4, field.sky),
				RD::Uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 7, field.params)), (rect.size.x + 7) / 8, (rect.size.y + 7) / 8, &push, sizeof(push));
		rd->compute_list_end();
	}
	rd->draw_command_end_label();
	return out;
}
