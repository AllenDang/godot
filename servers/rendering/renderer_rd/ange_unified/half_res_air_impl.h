/**************************************************************************/
/*  half_res_air_impl.h                                                   */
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

#pragma once

#include "servers/rendering/renderer_rd/ange_unified/half_res_air.h"
#include "servers/rendering/renderer_rd/environment/hemioct_cloud_cache.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/screen_volumetric_cloud_upsample.glsl.gen.h"
#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/render_data_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_buffers_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_data_rd.h"
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"

namespace HalfRes {
struct AirView {
	float inv_projection[16], camera[16], prev_view_proj[16];
	float drift[4], spectral[4], settings[4], previous_eye[4];
};
inline RD::Uniform sampled(int binding, RID sampler, RID texture) {
	return RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, binding, Vector<RID>({ sampler, texture }));
}

inline RID compute_variant(ShaderRD &shader, RID &version, int variant, RID &pipeline) {
	if (pipeline.is_null()) {
		// Enable the first group before creating its (still dirty) version.
		shader.enable_group(variant);
		if (version.is_null()) {
			version = shader.version_create();
		}
		pipeline = RD::get_singleton()->compute_pipeline_create(shader.version_get_shader(version, variant));
	}
	return shader.version_get_shader(version, variant);
}

// Clouds, shafts and local fog share depth reconstruction, independent histories and
// the same attachment blend. Only the march resources and motion model differ.
template <typename March, typename Temporal, bool Clouds = false, int Scale = 2, int MarchVariants = 1>
struct HalfResAir {
	March march;
	Temporal temporal;
	ScreenVolumetricCloudUpsampleShaderRD composite;
	RID march_version, temporal_version, composite_version;
	RID march_pipes[MarchVariants], temporal_pipe, params, nearest;
	HashMap<RD::FramebufferFormatID, RID> blend_pipes;

	explicit HalfResAir(const Vector<String> &p_extra_march_defines = Vector<String>()) {
		RD *rd = RD::get_singleton();
		const String fp16 = rd->has_feature(RD::SUPPORTS_HALF_FLOAT) ? "#define EXPLICIT_FP16\n" : "";
		// ShaderRD compiles every enabled group on the first version lookup.
		// Isolate the variants so unused combinations also skip shader compilation.
		Vector<ShaderRD::VariantDefine> march_modes;
		for (int i = 0; i < MarchVariants; ++i) {
			String mode = fp16;
			if (i < p_extra_march_defines.size()) {
				mode += p_extra_march_defines[i];
			}
			march_modes.push_back(ShaderRD::VariantDefine(i, mode, false));
		}
		march.initialize(march_modes);
		temporal.initialize(Vector<String>({ fp16 + (Scale == 4 ? "#define WORLD_SHAFTS\n" : "") }));
		composite.initialize(Vector<String>({ Clouds ? "#define NATIVE_CLOUD\n" : (Scale == 4 ? "#define WORLD_SHAFTS\n" : "") }));
		temporal_version = temporal.version_create();
		composite_version = composite.version_create();
		temporal_pipe = rd->compute_pipeline_create(temporal.version_get_shader(temporal_version, 0));
		params = rd->uniform_buffer_create(sizeof(AirView));
		nearest = rd->sampler_create(RD::SamplerState());
	}
	RID blend_pipeline(RD::FramebufferFormatID format) {
		RID &pipe = blend_pipes[format];
		if (pipe.is_valid()) {
			return pipe;
		}
		RD *rd = RD::get_singleton();
		RD::PipelineMultisampleState msaa;
		msaa.sample_count = rd->framebuffer_format_get_texture_samples(format, 0);
		RD::PipelineColorBlendState blend;
		RD::PipelineColorBlendState::Attachment a;
		a.enable_blend = true;
		a.src_color_blend_factor = RD::BLEND_FACTOR_ONE;
		a.dst_color_blend_factor = RD::BLEND_FACTOR_SRC_ALPHA;
		a.write_a = false;
		blend.attachments.push_back(a);
		pipe = rd->render_pipeline_create(composite.version_get_shader(composite_version, 0), format, RD::INVALID_ID,
				RD::RENDER_PRIMITIVE_TRIANGLES, RD::PipelineRasterizationState(), msaa, RD::PipelineDepthStencilState(), blend);
		return pipe;
	}
	~HalfResAir() {
		if (march_version.is_valid()) {
			march.version_free(march_version);
		}
		temporal.version_free(temporal_version);
		composite.version_free(composite_version);
		RD::get_singleton()->free_rid(params);
		RD::get_singleton()->free_rid(nearest);
	}

	template <typename Bind>
	HalfResAirJob prepare(const RenderDataRD *data, HalfResAirHistory &history, RID depth, RID framebuffer,
			float multiplier, uint64_t frame, StringName scope, const char *begin_label, const char *end_label,
			Vector2 wind, Vector4 spectral, float ap_ready, int quality, const void *push, uint32_t push_bytes, Bind bind, int march_variant = 0, Rect2i fog_rect = Rect2i()) {
		HalfResAirJob job;
		ERR_FAIL_COND_V(push_bytes > sizeof(job.march.push), job);
		if (push_bytes) {
			memcpy(job.march.push, push, push_bytes);
			job.march.push_bytes = push_bytes;
		}
		auto &p = *this;
		RD *rd = RD::get_singleton();
		auto *cache = UniformSetCacheRD::get_singleton();
		const auto &rb = data->render_buffers;
		const Size2i size = (rb->get_internal_size() + Size2i(Scale - 1, Scale - 1)) / Scale;
		const Size2i history_size = Clouds ? rb->get_internal_size() : size;
		auto target = [&](StringName name, RD::DataFormat format, Size2i extent) {
			return rb->create_texture(scope, name, format, RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT, RD::TEXTURE_SAMPLES_1, extent);
		};
		const auto color = RD::DATA_FORMAT_R16G16B16A16_SFLOAT;
		// Only shafts need both an independent optical distance and an explicit UV.
		constexpr bool local_fog = !Clouds && Scale == 2;
		const auto meta = Scale == 4 ? RD::DATA_FORMAT_R32G32B32A32_SFLOAT : RD::DATA_FORMAT_R32G32_SFLOAT;
		const RID current = target(SNAME("current"), color, size);
		const RID filtered[] = { target(SNAME("even"), color, history_size), target(SNAME("odd"), color, history_size) };
		const RID distances[] = { target(SNAME("depth_even"), meta, history_size), target(SNAME("depth_odd"), meta, history_size) };
		const unsigned front = frame & 1;
		const RID samples = Clouds ? target(SNAME("samples"), RD::DATA_FORMAT_R32G32B32A32_SFLOAT, size) : distances[front];
		const Transform3D camera = data->scene_data->cam_transform;
		const Projection projection = data->scene_data->get_cam_projection();
		using M = RendererRD::MaterialStorage;
		AirView view{};
		M::store_camera(projection.inverse(), view.inv_projection);
		M::store_transform(camera, view.camera);
		M::store_camera(history.view_projection, view.prev_view_proj);
		for (int i = 0; i < 4; ++i) {
			view.spectral[i] = spectral[i];
		}
		for (int i = 0; i < 3; ++i) {
			view.previous_eye[i] = history.eye[i];
		}
		for (int i = 0; i < 2; ++i) {
			float delta = wind[i] - history.wind[i];
			view.drift[i * 2] = (delta - 128.f * Math::round(delta / 128.f)) * 1000.f;
		}
		view.drift[1] = projection.is_orthogonal() ? 1.0f : 0.0f;
		view.drift[3] = history.environment == data->environment && history.frame + 1 == frame;
		Rect2i dispatch_rect(Vector2i(), size);
		if constexpr (local_fog) {
			const Size2i full = rb->get_internal_size();
			if (history.full_size != full || history.current != current || history.even != filtered[0] ||
					history.odd != filtered[1] || history.depth_even != distances[0] || history.depth_odd != distances[1]) {
				view.drift[3] = 0.0f;
			}
			// Current is shared, but front contains frame N-2. Initialize each parity
			// with a full dispatch before narrowing either one. Keep whole Z-bin tiles.
			if (view.drift[3] && history.older_fog_rect.has_area()) {
				const Rect2i dirty = fog_rect.merge(history.fog_rect).merge(history.older_fog_rect).grow(2).intersection(Rect2i(Vector2i(), full));
				const Vector2i start = (dirty.position / 16) * 8;
				dispatch_rect = Rect2i(start, (dirty.get_end() + Vector2i(1, 1)) / 2 - start);
			}
			view.spectral[0] = full.x;
			view.spectral[1] = full.y;
			view.spectral[2] = dispatch_rect.position.x;
			view.spectral[3] = dispatch_rect.position.y;
		}
		if (Clouds) {
			const Vector3 forward = -camera.basis.get_column(2);
			const Vector4 prev = history.view_projection.xform(Vector4(forward.x, forward.y, forward.z, 0));
			if (camera.origin.distance_squared_to(history.eye) > 100.0f || (!projection.is_orthogonal() && prev.w < 0.92f)) {
				view.drift[3] = 0.0f;
			}
			view.previous_eye[3] = view.drift[3] ? history.phases : 0;
		}
		view.settings[0] = multiplier;
		view.settings[1] = ap_ready;
		view.settings[2] = quality;
		view.settings[3] = frame % 256;
		rd->buffer_update(p.params, 0, sizeof(view), &view);
		const int mvar = CLAMP(march_variant, 0, MarchVariants - 1);
		const RID march_shader = compute_variant(p.march, p.march_version, mvar, p.march_pipes[mvar]);
		const RD::Uniform params_uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 8, p.params);
		RID march_set = bind(march_shader, current, samples, params_uniform, p.nearest);
		auto reconstruct = [&](const auto &...extra) {
			return cache->get_cache(p.temporal.version_get_shader(p.temporal_version, 0), 0,
					RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 0, filtered[front]), sampled(1, p.nearest, current),
					sampled(2, p.nearest, samples), sampled(3, p.nearest, filtered[front ^ 1]),
					sampled(4, p.nearest, distances[front ^ 1]), params_uniform, extra...);
		};
		auto compose = [&](const auto &...extra) {
			return cache->get_cache(p.composite.version_get_shader(p.composite_version, 0), 0,
					sampled(0, p.nearest, filtered[front]), sampled(2, p.nearest, depth), params_uniform, extra...);
		};
		RID composite_set, temporal_set;
		if constexpr (Clouds) {
			const auto &field = HemioctCloudCache::field(data->environment);
			temporal_set = reconstruct(sampled(5, p.nearest, depth), RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 6, distances[front]));
			const RID shadow = HemioctCloudCache::shadow(data->environment);
			composite_set = compose(sampled(3, p.nearest, field.probe),
					sampled(4, field.clamp, HemioctCloudCache::rainbow_lut()), sampled(5, field.repeat, field.weather),
					sampled(6, field.clamp, shadow.is_valid() ? shadow : field.weather), RD::Uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 7, field.params));
		} else {
			temporal_set = reconstruct();
			composite_set = compose(sampled(1, p.nearest, distances[front]));
		}
		job.march.pipeline = p.march_pipes[mvar];
		job.march.uniform_set = march_set;
		job.march.extent = dispatch_rect.size;
		job.temporal_pipeline = p.temporal_pipe;
		job.temporal_set = temporal_set;
		job.temporal_extent = local_fog ? dispatch_rect.size : history_size;
		job.begin_label = begin_label;
		job.end_label = end_label;
		job.ts_tag = Clouds ? "Unified Cloud" : (Scale == 4 ? "Unified Shaft" : "Unified LocalFog");
		if (!job.valid()) {
			return job;
		}
		job.composite = { p.blend_pipeline(rd->framebuffer_get_format(framebuffer)), composite_set, Rect2i() };
		if constexpr (local_fog) {
			history.older_fog_rect = view.drift[3] ? history.fog_rect : Rect2i();
			history.fog_rect = fog_rect;
			history.full_size = rb->get_internal_size();
			history.current = current;
			history.even = filtered[0];
			history.odd = filtered[1];
			history.depth_even = distances[0];
			history.depth_odd = distances[1];
		}
		history.view_projection = projection * Projection(camera.affine_inverse());
		history.eye = camera.origin;
		history.wind = wind;
		history.environment = data->environment;
		history.frame = frame;
		history.phases = MIN(4, int(view.previous_eye[3]) + 1);
		return job;
	}
};
} // namespace HalfRes
