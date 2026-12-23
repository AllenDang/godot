/**************************************************************************/
/*  screen_volumetric_cloud.cpp                                           */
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

#include "screen_volumetric_cloud.h"

#include "servers/rendering/renderer_rd/ange_unified/half_res_air_impl.h"
#include "servers/rendering/renderer_rd/environment/aerial_perspective.h"
#include "servers/rendering/renderer_rd/environment/hemioct_cloud_cache.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/lightning_ribbon.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/screen_volumetric_cloud.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/screen_volumetric_cloud_classify.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/screen_volumetric_cloud_reproject.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/screen_volumetric_cloud_virga.glsl.gen.h"
#include "servers/rendering/storage/environment_storage.h"

struct ScreenVolumetricCloud::Programs : HalfRes::HalfResAir<ScreenVolumetricCloudShaderRD, ScreenVolumetricCloudReprojectShaderRD, true, 2, 64> {
	ScreenVolumetricCloudClassifyShaderRD classify;
	ScreenVolumetricCloudVirgaShaderRD virga;
	RID classify_version, classify_pipes[2];
	RID virga_version, virga_pipes[8];
	RID indirect_buf, tile_list_buf;
	uint32_t tile_capacity = 0;

	LightningRibbonShaderRD ribbon;
	RID ribbon_version;
	HashMap<RD::FramebufferFormatID, RID> additive;

	enum MarchFlags {
		STORM = 1,
		DEFER_POST = 2,
		PROC_DEEP = 4,
		NO_TERRAIN = 8,
		INDIRECT = 16,
		INLINE_VIRGA = 32,
	};

	static Vector<String> march_defines() {
		Vector<String> modes;
		for (int i = 0; i < 64; ++i) {
			String mode;
			if (i & STORM) {
				mode += "#define CLOUD_HAS_STORM\n";
			}
			if (i & DEFER_POST) {
				mode += "#define CLOUD_DEFER_POST\n";
			} else if (i & INLINE_VIRGA) {
				mode += "#define CLOUD_HAS_VIRGA\n";
			}
			if (i & PROC_DEEP) {
				mode += "#define CLOUD_PROC_DEEP\n";
			}
			if (i & NO_TERRAIN) {
				mode += "#define CLOUD_NO_TERRAIN\n";
			}
			if (i & INDIRECT) {
				mode += "#define CLOUD_INDIRECT\n";
			}
			modes.push_back(mode);
		}
		return modes;
	}

	Programs() : HalfResAir(march_defines()) {
		Vector<ShaderRD::VariantDefine> modes;
		modes.push_back(ShaderRD::VariantDefine(0, "", false));
		modes.push_back(ShaderRD::VariantDefine(1, "#define CLOUD_HAS_VIRGA\n", false));
		classify.initialize(modes);
		modes.clear();
		for (int i = 0; i < 8; ++i) {
			String mode;
			if (i & 1) {
				mode += "#define CLOUD_HAS_STORM\n";
			}
			if (i & 2) {
				mode += "#define CLOUD_PROC_DEEP\n";
			}
			if (i & 4) {
				mode += "#define CLOUD_INDIRECT\n";
			}
			modes.push_back(ShaderRD::VariantDefine(i, mode, false));
		}
		virga.initialize(modes);
	}

	~Programs() {
		if (classify_version.is_valid()) {
			classify.version_free(classify_version);
		}
		if (virga_version.is_valid()) {
			virga.version_free(virga_version);
		}
		if (indirect_buf.is_valid()) {
			RD::get_singleton()->free_rid(indirect_buf);
		}
		if (tile_list_buf.is_valid()) {
			RD::get_singleton()->free_rid(tile_list_buf);
		}
		if (ribbon_version.is_valid()) {
			ribbon.version_free(ribbon_version);
		}
	}

	bool prepare_tiles(uint32_t count) {
		// Each compacted list dispatches along X only. Larger grids stay 2D.
		if (count == 0 || count > 65535) {
			return false;
		}
		RD *rd = RD::get_singleton();
		// The two dispatch commands occupy 16-byte slots. Only X is appended on the GPU.
		const uint32_t commands[8] = { 0, 1, 1, 0, 0, 1, 1, 0 };
		if (indirect_buf.is_null()) {
			indirect_buf = rd->storage_buffer_create(sizeof(commands), {}, RD::STORAGE_BUFFER_USAGE_DISPATCH_INDIRECT);
		}
		if (count > tile_capacity) {
			if (tile_list_buf.is_valid()) {
				rd->free_rid(tile_list_buf);
			}
			tile_list_buf = rd->storage_buffer_create(2 * count * sizeof(uint32_t));
			tile_capacity = tile_list_buf.is_valid() ? count : 0;
		}
		return indirect_buf.is_valid() && tile_list_buf.is_valid() &&
				rd->buffer_update(indirect_buf, 0, sizeof(commands), commands) == OK;
	}

	void draw_bolt_into(RD::DrawListID draw, const RenderDataRD *data, RID depth, RID target, float gain, uint64_t frame, RID probe) {
		if (ribbon_version.is_null()) {
			ribbon.initialize(Vector<String>({ "" }));
			ribbon_version = ribbon.version_create();
		}
		RD *rd = RD::get_singleton();
		const RID shader = ribbon.version_get_shader(ribbon_version, 0);
		const auto format = rd->framebuffer_get_format(target);
		RID &pipeline = additive[format];
		if (pipeline.is_null()) {
			RD::PipelineMultisampleState msaa;
			msaa.sample_count = rd->framebuffer_format_get_texture_samples(format, 0);
			RD::PipelineColorBlendState blend;
			RD::PipelineColorBlendState::Attachment a;
			a.enable_blend = true;
			a.src_color_blend_factor = a.dst_color_blend_factor = RD::BLEND_FACTOR_ONE;
			a.write_a = false;
			blend.attachments.push_back(a);
			RD::PipelineRasterizationState raster;
			raster.cull_mode = RD::POLYGON_CULL_DISABLED;
			pipeline = rd->render_pipeline_create(shader, format, RD::INVALID_ID, RD::RENDER_PRIMITIVE_TRIANGLES,
					raster, msaa, RD::PipelineDepthStencilState(), blend);
		}
		const auto &rb = data->render_buffers;
		const RID color = rb->get_texture(SNAME("screen_cloud"), (frame & 1) ? SNAME("odd") : SNAME("even"));
		const RID distances = rb->get_texture(SNAME("screen_cloud"), (frame & 1) ? SNAME("depth_odd") : SNAME("depth_even"));
		using HalfRes::sampled;
		const RID set = UniformSetCacheRD::get_singleton()->get_cache(shader, 0,
				sampled(0, nearest, probe), sampled(1, nearest, depth), sampled(2, nearest, color), sampled(3, nearest, distances));
		struct {
			float view_projection[16], eye_gain[4];
		} push;
		const Transform3D camera = data->scene_data->cam_transform;
		RendererRD::MaterialStorage::store_camera(data->scene_data->get_cam_projection() * Projection(camera.affine_inverse()), push.view_projection);
		for (int i = 0; i < 3; ++i) {
			push.eye_gain[i] = camera.origin[i];
		}
		push.eye_gain[3] = gain;
		rd->draw_list_bind_render_pipeline(draw, pipeline);
		rd->draw_list_bind_uniform_set(draw, set, 0);
		rd->draw_list_set_push_constant(draw, &push, sizeof(push));
		rd->draw_list_draw(draw, false, 1, 128 * 6);
	}
};

ScreenVolumetricCloud::~ScreenVolumetricCloud() {
	if (programs) {
		memdelete(programs);
	}
}

HalfResAirJob ScreenVolumetricCloud::prepare(const RenderDataRD *data, History &history, RID depth, RID framebuffer, float multiplier, uint64_t frame) {
	if (!programs) {
		programs = memnew(Programs);
	}
	const auto &field = HemioctCloudCache::field(data->environment);
	const auto cfg = RendererEnvironmentStorage::get_singleton()->environment_get_cloud_plate(data->environment);
	const auto weather = RendererEnvironmentStorage::get_singleton()->environment_get_weather(data->environment);
	const bool has_storm = field.flashing || weather.effects.x > 0.0f;
	const bool has_virga = weather.effects.z > 0.0f;
	auto *ap = RendererRD::AerialPerspective::get_singleton();
	const Vector4 spectral = ap->get_extinction_and_start(data->environment);
	const auto &maps = ap->get_height_maps();
	const auto &relief = maps.relief;
	const float max_possible_ridge = MAX(relief.rect[2] > 0.0f ? relief.heights[0] + relief.heights[1] : 0.0f, relief.heights[3]);
	const bool no_terrain = max_possible_ridge <= 1000.0f * field.shell_km.x - 550.0f;
	const bool proc_deep = cfg.texture.is_null() && field.shell_km.y >= 0.75f;
	// Dense storm decks with virga fill almost every tile and regress on the
	// deferred 2-pass + indirect + weather_max path; run inline 2D dispatch.
	const bool dense_storm = has_storm && has_virga;
	const bool defer_virga = has_virga && !dense_storm;
	const bool inline_virga = dense_storm;
	const bool use_weather_skip = proc_deep && !dense_storm;
	const Size2i size = (data->render_buffers->get_internal_size() + Size2i(1, 1)) / 2;
	const uint32_t tile_count = ((size.x + 7) / 8) * ((size.y + 7) / 8);
	const bool indirect = !dense_storm && programs->prepare_tiles(tile_count);
	const int march_variant = (has_storm ? Programs::STORM : 0) | (defer_virga ? Programs::DEFER_POST : 0) |
			(inline_virga ? Programs::INLINE_VIRGA : 0) |
			(proc_deep ? Programs::PROC_DEEP : 0) | (no_terrain ? Programs::NO_TERRAIN : 0) | (indirect ? Programs::INDIRECT : 0);
	HalfResAirJob::Dispatch<4> pre, post;
	auto bind = [&](RID shader, RID current, RID meta, const RD::Uniform &params, RID nearest) {
		using HalfRes::sampled;
		auto *cache = UniformSetCacheRD::get_singleton();
		const RD::Uniform radiance(RD::UNIFORM_TYPE_IMAGE, 0, current);
		const RD::Uniform scene_depth = sampled(6, nearest, depth);
		const RD::Uniform field_params(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 7, field.params);
		const RD::Uniform distances(RD::UNIFORM_TYPE_IMAGE, 10, meta);
		LocalVector<RD::Uniform> uniforms = {
			radiance,
			sampled(1, field.repeat, field.base),
			sampled(2, field.repeat, field.erosion),
			sampled(3, field.repeat, field.weather),
			sampled(4, field.clamp, field.sky),
			sampled(5, field.clamp, field.transmittance),
			field_params,
			params,
			distances,
		};
		if (has_storm) {
			uniforms.push_back(sampled(11, nearest, field.probe));
		}
		if (use_weather_skip) {
			uniforms.push_back(sampled(14, field.nearest_repeat, field.weather_max));
		}
		if (indirect) {
			const RD::Uniform tiles(RD::UNIFORM_TYPE_STORAGE_BUFFER, 15, programs->tile_list_buf);
			const RID classify_shader = HalfRes::compute_variant(programs->classify, programs->classify_version,
					defer_virga, programs->classify_pipes[defer_virga]);
			pre.pipeline = programs->classify_pipes[defer_virga];
			pre.uniform_set = cache->get_cache(classify_shader, 0, radiance, scene_depth, field_params, params, distances,
					RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 14, programs->indirect_buf), tiles);
			pre.extent = size;
			uniforms.push_back(tiles);
			if (defer_virga) {
				pre.push[0] = post.push[0] = tile_count;
				pre.push_bytes = post.push_bytes = sizeof(uint32_t);
				post.indirect_buf = programs->indirect_buf;
				post.indirect_offset = 16;
			}
		}
		const RD::Uniform air = sampled(9, field.clamp, ap->get_texture(0));
		if (defer_virga) {
			// Keep L and T in FP32 until Virga applies the original AP, gain and final FP16 conversion.
			const RID cloud = data->render_buffers->create_texture(SNAME("screen_cloud"), SNAME("deferred"),
					RD::DATA_FORMAT_R32G32B32A32_SFLOAT, RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT, RD::TEXTURE_SAMPLES_1, size);
			uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 16, cloud));
			uniforms.push_back(air);
			const int variant = (has_storm ? 1 : 0) | (proc_deep ? 2 : 0) | (indirect ? 4 : 0);
			const RID virga_shader = HalfRes::compute_variant(programs->virga, programs->virga_version, variant, programs->virga_pipes[variant]);
			post.pipeline = programs->virga_pipes[variant];
			post.uniform_set = cache->get_cache_vec(virga_shader, 0, uniforms);
			post.extent = size;
			uniforms.remove_at(uniforms.size() - 1); // AP belongs only to the final pass.
		} else {
			uniforms.push_back(air);
		}
		uniforms.push_back(scene_depth);
		if (!no_terrain) {
			uniforms.push_back(sampled(12, field.clamp, maps.terrain.is_valid() ? maps.terrain : field.weather));
			uniforms.push_back(sampled(13, field.clamp, maps.horizon.is_valid() ? maps.horizon : field.weather));
		}
		return cache->get_cache_vec(shader, 0, uniforms);
	};
	if (field.reset_history) {
		history.environment = RID();
	}
	HalfResAirJob job = programs->prepare(data, history, depth, framebuffer, multiplier, frame, SNAME("screen_cloud"),
			"ScreenVolumetricCloud/begin", "ScreenVolumetricCloud/end", Vector2(field.drift.x, field.drift.y),
			spectral, ap->get_parameters().x, int(cfg.wind.w), no_terrain ? nullptr : &relief, no_terrain ? 0 : sizeof(relief), bind, march_variant);
	// Never consume an unclassified list or reproject a deferred sample if pipeline setup failed.
	if ((indirect && (pre.pipeline.is_null() || pre.uniform_set.is_null())) ||
			(defer_virga && (post.pipeline.is_null() || post.uniform_set.is_null())) || job.march.uniform_set.is_null()) {
		history.environment = RID();
		return HalfResAirJob();
	}
	job.pre = pre;
	job.post = post;
	if (indirect) {
		job.march.indirect_buf = programs->indirect_buf;
	}
	return job;
}

void ScreenVolumetricCloud::draw_bolt_into(RD::DrawListID draw, const RenderDataRD *data, RID depth, RID target, float gain, uint64_t frame) {
	const auto &field = HemioctCloudCache::field(data->environment);
	if (field.flashing && programs) {
		programs->draw_bolt_into(draw, data, depth, target, gain, frame, field.probe);
	}
}
