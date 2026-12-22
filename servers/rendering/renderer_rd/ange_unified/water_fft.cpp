/**************************************************************************/
/*  water_fft.cpp                                                         */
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

#include "water_fft.h"

#include "servers/rendering/renderer_rd/environment/aerial_perspective.h"
#include "servers/rendering/renderer_rd/environment/hemioct_cloud_cache.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/planar_reflection.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/water_fft_butterfly.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/water_fft_init.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/water_fft_pack.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/water_occlude.glsl.gen.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_buffers_rd.h"
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"
#include "servers/rendering/rendering_server_globals.h" // IWYU pragma: keep. RENDER_TIMESTAMP macro uses RSG.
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
	Kernel<WaterOccludeShaderRD> occlude;
	RID indirect_buf, nearest;

	Programs() {
		auto *rd = RD::get_singleton();
		indirect_buf = rd->storage_buffer_create(64, {}, RD::STORAGE_BUFFER_USAGE_DISPATCH_INDIRECT);
		nearest = rd->sampler_create(RD::SamplerState());
	}
	~Programs() {
		auto *rd = RD::get_singleton();
		if (indirect_buf.is_valid()) {
			rd->free_rid(indirect_buf);
		}
		if (nearest.is_valid()) {
			rd->free_rid(nearest);
		}
	}
};

// False means use the original direct dispatch. A valid but empty rect is off-screen.
static bool lake_occlusion_rect(const Projection &projection, const Transform3D &camera, const AABB &bounds, Size2i size, Rect2i &r_rect, float &r_max_rev_z) {
	const Vector3 margin(1.0f, 2.0f, 1.0f);
	const AABB expanded(bounds.position - margin, bounds.size + margin * 2.0f);
	if (projection.is_orthogonal() || expanded.has_point(camera.origin)) {
		return false;
	}

	const Transform3D view = camera.affine_inverse();
	Vector2 lo = Vector2(size) + Vector2(2, 2);
	Vector2 hi(-2, -2);
	r_max_rev_z = 0.0f;
	for (int i = 0; i < 8; ++i) {
		const Vector3 v = view.xform(expanded.get_endpoint(i));
		const Vector4 clip = projection.xform(Vector4(v.x, v.y, v.z, 1));
		if (!clip.is_finite() || clip.w <= 1e-4f) {
			return false;
		}
		// get_cam_projection() already includes jitter, framebuffer Y and [1, 0] depth.
		const Vector2 pixel = (Vector2(clip.x, clip.y) / clip.w + Vector2(1, 1)) * 0.5f * Vector2(size);
		lo = lo.min(pixel);
		hi = hi.max(pixel);
		r_max_rev_z = MAX(r_max_rev_z, float(clip.z / clip.w));
	}
	// Bias outwards for float roundoff and fixed-point depth quantization.
	r_max_rev_z += 8.0f * FLT_EPSILON;
	if (r_max_rev_z >= 0.9999f) {
		return false;
	}
	const Vector2i start = Vector2i((lo - Vector2(2, 2)).floor().clamp(Vector2(), Vector2(size)));
	const Vector2i end = Vector2i((hi + Vector2(2, 2)).ceil().clamp(Vector2(), Vector2(size)));
	r_rect = Rect2i(start, end - start);
	return true;
}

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
	if (programs) {
		memdelete(programs);
	}
}

WaterFFT::Textures WaterFFT::render(const RenderDataRD *data, const AABB &bounds, const AABB &lake_cull_aabb, RID opaque_depth, double time) {
	if (!programs) {
		programs = memnew(Programs);
	}
	auto &p = *programs;
	auto *rd = RD::get_singleton();
	auto *cache = UniformSetCacheRD::get_singleton();
	const Ref<RenderSceneBuffersRD> rb = data->render_buffers;
	const Size2i half = (rb->get_internal_size() + Size2i(1, 1)) / 2;
	auto texture = [&](const StringName &name, RD::DataFormat format, Size2i size, uint32_t extra_usage = 0) {
		return rb->create_texture(SNAME("ultra_water"), name, format,
				RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT | extra_usage, RD::TEXTURE_SAMPLES_1, size);
	};
	const Size2i grid(256, 256);
	const RID a = texture(SNAME("spectrum"), RD::DATA_FORMAT_R32G32B32A32_SFLOAT, grid);
	const RID b = texture(SNAME("rows"), RD::DATA_FORMAT_R32G32B32A32_SFLOAT, grid);
	const bool new_maps = !rb->has_texture(SNAME("ultra_water"), SNAME("displacement"));
	Textures out;
	out.displacement = texture(SNAME("displacement"), RD::DATA_FORMAT_R16G16B16A16_SFLOAT, grid, RD::TEXTURE_USAGE_CAN_COPY_TO_BIT);
	out.normal = texture(SNAME("normal"), RD::DATA_FORMAT_R16G16B16A16_SFLOAT, grid, RD::TEXTURE_USAGE_CAN_COPY_TO_BIT);
	auto image = [](int i, RID tex) { return RD::Uniform(RD::UNIFORM_TYPE_IMAGE, i, tex); };
	const auto weather = RendererEnvironmentStorage::get_singleton()->environment_get_weather(data->environment);
	const float forcing[] = { float(weather.wind.x), float(weather.wind.y), float(weather.effects.x), float(time) };
	const RID clouds = HemioctCloudCache::texture(data->environment);
	const Transform3D &camera = data->scene_data->cam_transform;
	const float level = bounds.get_center().y;
	const bool mirror = bounds.size.y < 0.001f && clouds.is_valid() && camera.origin.y > level && !data->scene_data->cam_orthogonal;
	const Projection projection = data->scene_data->get_cam_projection();
	Rect2i lake_rect;
	float max_rev_z = 0.0f;
	const bool cull = opaque_depth.is_valid() && !data->render_region.has_area() &&
			lake_occlusion_rect(projection, camera, lake_cull_aabb, rb->get_internal_size(), lake_rect, max_rev_z);
	const bool offscreen = cull && !lake_rect.has_area();
	if (cull && new_maps) {
		// Vertex sampling precedes depth testing, even on a zero-dispatch frame.
		rd->texture_clear(out.displacement, Color(0, 0, 0, 1), 0, 1, 0, 1);
		rd->texture_clear(out.normal, Color(0, 1, 0, 0), 0, 1, 0, 1);
	}

	struct {
		decltype(RendererRD::AerialPerspective::HeightMaps::relief) relief;
		float eye[4], start[4], du[4], dv[4];
		int32_t dispatch_rect[4];
	} push{};
	static_assert(sizeof(push) == 128);
	Rect2i rect;
	if (mirror) {
		out.planar = texture(SNAME("planar"), RD::DATA_FORMAT_R16G16B16A16_SFLOAT, half, RD::TEXTURE_USAGE_CAN_COPY_TO_BIT);
		const Projection inv = projection.inverse();
		auto direction = [&](float x, float y) {
			const Vector4 v = inv.xform(Vector4(x, y, 1, 1));
			Vector3 ray = camera.basis.xform(Vector3(v.x, v.y, v.z));
			ray.y = -ray.y;
			return ray;
		};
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
		rect = offscreen ? Rect2i() : reflection_dispatch_rect(half, push.start[1], push.du[1], push.dv[1]);
		if ((out.planar != previous_planar && (cull || rect.size != half)) ||
				(rect.size != half && !rect.encloses(previous_rect))) {
			// Materials can sample any UV, including across the horizon. Preserve
			// the shader's transparent black even when no invocation survives.
			rd->texture_clear(out.planar, Color(0, 0, 0, 0), 0, 1, 0, 1);
		}
		previous_planar = out.planar;
		previous_rect = rect;
	}
	if (offscreen) {
		return out;
	}

	rd->draw_command_begin_label("Ultra lake");
	RENDER_TIMESTAMP("Unified WaterFFT");
	const uint32_t planar_gx = (rect.size.x + 7) / 8;
	const uint32_t planar_gy = (rect.size.y + 7) / 8;
	RID occlusion_set;
	if (cull && p.occlude.pipeline.is_valid() && p.indirect_buf.is_valid() && p.nearest.is_valid()) {
		occlusion_set = cache->get_cache(p.occlude.code, 0,
				RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0, Vector<RID>({ p.nearest, opaque_depth })),
				RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1, p.indirect_buf));
	}
	const bool indirect = occlusion_set.is_valid() && rd->buffer_clear(p.indirect_buf, 0, 64) == OK;
	auto list = rd->compute_list_begin();
	if (indirect) {
		struct {
			int32_t rect[4];
			uint32_t counts[4];
			float depth_params[4];
		} pc = {
			{ lake_rect.position.x, lake_rect.position.y, lake_rect.get_end().x, lake_rect.get_end().y },
			{ planar_gx, planar_gy, 0, 0 },
			{ max_rev_z, 0, 0, 0 },
		};
		static_assert(sizeof(pc) == 48);
		rd->compute_list_bind_compute_pipeline(list, p.occlude.pipeline);
		rd->compute_list_bind_uniform_set(list, occlusion_set, 0);
		rd->compute_list_set_push_constant(list, &pc, sizeof(pc));
		rd->compute_list_dispatch(list, (lake_rect.size.x + 31) / 32, (lake_rect.size.y + 31) / 32, 1);
		rd->compute_list_add_barrier(list);
	}

	// Three 16-byte slots for the grid, butterfly and full reflection dispatches.
	auto dispatch = [&](RID pipeline, RID set, uint32_t offset, uint32_t x, uint32_t y, const void *constants, uint32_t bytes) {
		rd->compute_list_bind_compute_pipeline(list, pipeline);
		rd->compute_list_bind_uniform_set(list, set, 0);
		if (bytes) {
			rd->compute_list_set_push_constant(list, constants, bytes);
		}
		if (indirect) {
			rd->compute_list_dispatch_indirect(list, p.indirect_buf, offset);
		} else {
			rd->compute_list_dispatch(list, x, y, 1);
		}
	};
	dispatch(p.init.pipeline, cache->get_cache(p.init.code, 0, image(0, a)), 0, 32, 32, forcing, sizeof(forcing));
	for (uint32_t axis = 0; axis < 2; ++axis) {
		rd->compute_list_add_barrier(list);
		dispatch(p.transform.pipeline, cache->get_cache(p.transform.code, 0, image(0, axis ? b : a), image(1, axis ? a : b)), 16, 256, 1, &axis, sizeof(axis));
	}
	rd->compute_list_add_barrier(list);
	dispatch(p.pack.pipeline, cache->get_cache(p.pack.code, 0, image(0, a), image(1, out.displacement), image(2, out.normal)), 0, 32, 32, nullptr, 0);
	rd->compute_list_end();
	if (mirror) {
		RENDER_TIMESTAMP("Unified PlanarReflection");
	}
	if (rect.has_area()) {
		const auto &maps = RendererRD::AerialPerspective::get_singleton()->get_height_maps();
		const auto &field = HemioctCloudCache::field(data->environment);
		push.relief = maps.relief;
		push.dispatch_rect[0] = rect.position.x;
		push.dispatch_rect[1] = rect.position.y;
		push.dispatch_rect[2] = rect.size.x;
		push.dispatch_rect[3] = rect.size.y;
		list = rd->compute_list_begin();
		auto sampled = [&](int i, RID tex) {
			return RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, i, Vector<RID>({ field.clamp, tex }));
		};
		dispatch(p.planar.pipeline, cache->get_cache(p.planar.code, 0, image(0, out.planar), sampled(1, maps.terrain.is_valid() ? maps.terrain : field.sky), sampled(2, maps.horizon.is_valid() ? maps.horizon : field.sky), sampled(3, clouds), sampled(4, field.sky), RD::Uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 7, field.params)), 32, planar_gx, planar_gy, &push, sizeof(push));
		rd->compute_list_end();
	}
	rd->draw_command_end_label();
	return out;
}
