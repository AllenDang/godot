/**************************************************************************/
/*  mobile_taau.cpp                                                       */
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

#include "mobile_taau.h"

#include "exposure_histogram.h"

#include "core/os/os.h"
#include "servers/rendering/renderer_compositor.h"
#include "servers/rendering/renderer_rd/framebuffer_cache_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"
#include "servers/rendering/rendering_server_globals.h"

using namespace RendererRD;

namespace {
constexpr uint32_t raster_usage = RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT;
#define RB_SCOPE_TEMPORAL SNAME("taau")

class TemporalView : public RenderBufferCustomDataRD {
public:
	RID camera, depth_source[2];
	Vector<RID> depth_layers[2];
	uint64_t cut = 0, last_frame = 0;
#ifdef METAL_MFXTEMPORAL_ENABLED
	Vector<MFXTemporalContext *> scalers;
#endif
	bool initialized = false;
	bool native = false;
	void configure(RenderSceneBuffersRD *) override { free_data(); }
	void free_data() override {
#ifdef METAL_MFXTEMPORAL_ENABLED
		for (auto *scaler : scalers) {
			if (scaler) {
				memdelete(scaler);
			}
		}
		scalers.clear();
#endif
		for (int i = 0; i < 2; ++i) {
			for (RID layer : depth_layers[i]) {
				if (RD::get_singleton()->texture_is_valid(layer)) {
					RD::get_singleton()->free_rid(layer);
				}
			}
			depth_layers[i].clear();
			depth_source[i] = RID();
		}
		initialized = false;
		native = false;
	}
	RID layer(RID base, uint32_t eye, uint32_t views) {
		if (views == 1) {
			return base;
		}
		int slot = depth_source[0] == base || depth_source[0].is_null() ? 0 : 1;
		if (depth_source[slot] != base) {
			for (RID layer : depth_layers[slot]) {
				if (RD::get_singleton()->texture_is_valid(layer)) RD::get_singleton()->free_rid(layer);
			}
			depth_source[slot] = base;
			depth_layers[slot].clear();
			for (uint32_t i = 0; i < views; ++i) {
				depth_layers[slot].push_back(RD::get_singleton()->texture_create_shared_from_slice(RD::TextureView(), base, i, 0));
			}
		}
		return depth_layers[slot][eye];
	}
	~TemporalView() { free_data(); }
};

RID attachment(const Ref<RenderSceneBuffersRD> &rb, const StringName &name, RD::DataFormat format, Size2i size) {
	if (!rb->has_texture(RB_SCOPE_TEMPORAL, name)) {
		rb->create_texture(RB_SCOPE_TEMPORAL, name, format, raster_usage, RD::TEXTURE_SAMPLES_1, size);
	}
	return rb->get_texture(RB_SCOPE_TEMPORAL, name);
}
struct TemporalPush {
	float reprojection[16];
	float target[2], inverse_target[2], jitter[2], near_z, far_z;
	uint32_t reset, ortho;
	float previous_jitter[2];
	uint32_t multiview, static_motion;
};
} //namespace

MobileTAAU::MobileTAAU() {
	force_fragment = OS::get_singleton()->get_environment("ANGE_POSTFX_FORCE_FS") == "1";
	shader.initialize({ "#define CONVERT", "#define CONVERT\n#define SAVE_DEPTH", "#define CONVERT\n#define MOTION_ONLY", "" });
	version = shader.version_create();
	const int attachments[] = { 3, 4, 1, 1 };
	for (int i = 0; i < PASS_COUNT; ++i) {
		pipelines[i].setup(shader.version_get_shader(version, i), RD::RENDER_PRIMITIVE_TRIANGLES, {}, {}, {}, RD::PipelineColorBlendState::create_disabled(attachments[i]), 0);
	}
}
MobileTAAU::~MobileTAAU() {
	for (auto &pipe : pipelines) {
		pipe.clear();
	}
	shader.version_free(version);
}
RID MobileTAAU::reactive_mask(const Ref<RenderSceneBuffersRD> &rb) {
	return attachment(rb, SNAME("reactive"), RD::DATA_FORMAT_R8_UNORM, rb->get_internal_size());
}
RID MobileTAAU::reactive_framebuffer(const Ref<RenderSceneBuffersRD> &rb, bool resolve_depth) {
	RID mask = reactive_mask(rb);
	RD::FramebufferPass pass;
	pass.color_attachments = { 0, 1 };
	pass.depth_attachment = 2;
	Vector<RID> targets;
	if (rb->get_msaa_3d() == RSE::VIEWPORT_MSAA_DISABLED) {
		targets = { rb->get_internal_texture(), mask, rb->get_depth_texture() };
	} else {
		if (!rb->has_texture(RB_SCOPE_TEMPORAL, SNAME("coverage_msaa"))) {
			rb->create_texture(RB_SCOPE_TEMPORAL, SNAME("coverage_msaa"), RD::DATA_FORMAT_R8_UNORM, RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT, rb->get_texture_samples());
		}
		targets = { rb->get_color_msaa(), rb->get_texture(RB_SCOPE_TEMPORAL, SNAME("coverage_msaa")), rb->get_depth_msaa(), rb->get_internal_texture(), mask };
		pass.resolve_attachments = { 3, 4 };
		if (resolve_depth) {
			pass.depth_resolve_attachment = targets.size();
			targets.push_back(rb->get_depth_texture());
		}
	}
	RID fb = FramebufferCacheRD::get_singleton()->get_cache_multipass(targets, { pass }, rb->get_view_count());
	rb->set_meta(SNAME("_ange_reactive_fb_format"), int64_t(RD::get_singleton()->framebuffer_get_format(fb)));
	return fb;
}
void MobileTAAU::process(const Ref<RenderSceneBuffersRD> &rb, const RenderSceneDataRD &scene, RID current_depth, RID previous_depth) {
	const Size2i src = rb->get_internal_size(), dst = rb->get_target_size();
	const uint32_t views = rb->get_view_count();
	RD *rd = RD::get_singleton();
	TemporalView *view;
	if (rb->has_custom_data(RB_SCOPE_TEMPORAL)) {
		view = static_cast<TemporalView *>(rb->get_custom_data(RB_SCOPE_TEMPORAL).ptr());
	} else {
		Ref<TemporalView> data;
		data.instantiate();
		rb->set_custom_data(RB_SCOPE_TEMPORAL, data);
		view = data.ptr();
	}
	if (!view->initialized) {
		view->initialized = true;
#ifdef METAL_MFXTEMPORAL_ENABLED
		const bool native_device = !force_fragment && rd->has_feature(RD::SUPPORTS_METALFX_TEMPORAL);
		const double min_scale = native_device ? double(rd->limit_get(RD::LIMIT_METALFX_TEMPORAL_SCALER_MIN_SCALE)) / 1000000.0 : 0;
		const double max_scale = native_device ? double(rd->limit_get(RD::LIMIT_METALFX_TEMPORAL_SCALER_MAX_SCALE)) / 1000000.0 : 0;
		const double sx = double(src.x) / dst.x, sy = double(src.y) / dst.y;
		if (native_device && MIN(sx, sy) >= min_scale && MAX(sx, sy) <= max_scale) {
			MFXTemporalEffect::CreateParams cp;
			cp.input_size = src;
			cp.output_size = dst;
			cp.input_format = rb->get_base_data_format();
			cp.depth_format = rd->texture_get_format(current_depth.is_valid() ? current_depth : rb->get_depth_texture(0)).format;
			cp.motion_format = RD::DATA_FORMAT_R16G16_SFLOAT;
			cp.output_format = RD::DATA_FORMAT_R16G16B16A16_SFLOAT;
			cp.reactive_format = RD::DATA_FORMAT_R8_UNORM;
			cp.motion_vector_scale = src;
			for (uint32_t eye = 0; eye < views; ++eye) {
				auto *scaler = metal_fx.create_context(cp);
				if (!scaler) {
					break;
				}
				view->scalers.push_back(scaler);
			}
			view->native = uint32_t(view->scalers.size()) == views;
			if (view->native) {
				rb->create_texture(RB_SCOPE_TEMPORAL, SNAME("native_result"), cp.output_format, RD::TEXTURE_USAGE_STORAGE_BIT | raster_usage, RD::TEXTURE_SAMPLES_1, dst);
			}
		}
#endif
	}
	uint64_t frame = RSG::rasterizer->get_frame_number();
	static const bool trace = OS::get_singleton()->get_environment("ANGE_POSTFX_TRACE") == "1";
	if (trace) {
		print_line(vformat("PostFX resolve frame=%d backend=%s views=%d", frame, view->native ? "MetalFX" : "FS", views));
	}
	bool reset = !rb->has_taau_output() || view->camera != scene.camera || view->cut != scene.cut_revision || view->last_frame + 1 != frame;
	view->last_frame = frame;
	view->camera = scene.camera;
	view->cut = scene.cut_revision;
	uint32_t write = rb->get_taau_write_index() == 0 ? 1 : 0;
	const StringName history[] = { SNAME("history_0"), SNAME("history_1") };
	const StringName depth[] = { SNAME("depth_0"), SNAME("depth_1") };
	const Pass convert = view->native ? MOTION_ONLY : previous_depth.is_valid() ? CONVERT
																				: CONVERT_SAVE_DEPTH;
	attachment(rb, SNAME("motion"), view->native ? RD::DATA_FORMAT_R16G16_SFLOAT : RD::DATA_FORMAT_R16G16B16A16_SFLOAT, src);
	if (!view->native) {
		for (auto name : history) {
			attachment(rb, name, rb->get_base_data_format(), dst);
		}
		for (auto name : { SNAME("mean"), SNAME("sigma") }) {
			attachment(rb, name, RD::DATA_FORMAT_R16G16B16A16_SFLOAT, src);
		}
		if (convert == CONVERT_SAVE_DEPTH) {
			for (auto name : depth) {
				attachment(rb, name, RD::DATA_FORMAT_R32_SFLOAT, src);
			}
		}
	}
	auto *ms = MaterialStorage::get_singleton();
	RID nearest = ms->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
	RID linear = ms->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
	auto tex = [](int binding, RID sampler, RID image) { return RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, binding, { sampler, image }); };
	auto *sets = UniformSetCacheRD::get_singleton();
	auto *fbs = FramebufferCacheRD::get_singleton();
	Projection correction;
	correction.set_depth_correction(scene.flip_y);
	for (uint32_t eye = 0; eye < views; ++eye) {
		auto slice = [&](const StringName &name) { return rb->get_texture_slice(RB_SCOPE_TEMPORAL, name, eye, 0); };
		TemporalPush push{};
		Projection prev = correction * scene.prev_view_projection[eye], curr = correction * scene.view_projection[eye];
		MaterialStorage::store_camera(prev * scene.prev_cam_transform.affine_inverse() * scene.cam_transform * curr.inverse(), push.reprojection);
		push.target[0] = dst.x;
		push.target[1] = dst.y;
		push.inverse_target[0] = 1.f / dst.x;
		push.inverse_target[1] = 1.f / dst.y;
		push.jitter[0] = scene.taa_jitter.x * .5f * src.x;
		push.jitter[1] = scene.taa_jitter.y * .5f * src.y;
		push.near_z = scene.prev_cam_projection.get_z_near();
		push.far_z = scene.prev_cam_projection.get_z_far();
		push.reset = reset;
		push.ortho = scene.cam_orthogonal;
		push.previous_jitter[0] = .5f * scene.prev_taa_jitter.x;
		push.previous_jitter[1] = .5f * scene.prev_taa_jitter.y;
		push.multiview = views > 1;
		push.static_motion = rb->get_msaa_3d() != RSE::VIEWPORT_MSAA_DISABLED && !rd->has_feature(RD::SUPPORTS_FRAMEBUFFER_DEPTH_RESOLVE);
		auto draw = [&](Pass mode, RID fb, RID set, Span<char> label) {
			rd->draw_command_begin_label(label);
			auto list = rd->draw_list_begin(fb, RD::DRAW_IGNORE_COLOR_ALL);
			rd->draw_list_bind_render_pipeline(list, pipelines[mode].get_render_pipeline(RD::INVALID_ID, rd->framebuffer_get_format(fb)));
			rd->draw_list_bind_uniform_set(list, set, 0);
			rd->draw_list_set_push_constant(list, &push, sizeof(push));
			rd->draw_list_draw(list, false, 1, 3);
			rd->draw_list_end();
			rd->draw_command_end_label();
		};
		RID color = rb->get_internal_texture(eye), motion = slice(SNAME("motion"));
		RID z = current_depth.is_valid() ? view->layer(current_depth, eye, views) : rb->get_depth_texture(eye);
		auto udepth = tex(1, nearest, z), velocity = tex(2, nearest, rb->get_velocity_buffer(false, eye));
		RID kernel = shader.version_get_shader(version, convert);
#ifdef METAL_MFXTEMPORAL_ENABLED
		if (view->native) {
			draw(convert, fbs->get_cache(motion), sets->get_cache(kernel, 0, udepth, velocity), "MetalFX Motion Convert");
			MFXTemporalEffect::Params args;
			args.src = color;
			args.motion = motion;
			args.depth = z;
			args.exposure = ExposureHistogram::native_exposure(rb, eye);
			args.reactive = slice(SNAME("reactive"));
			args.dst = slice(SNAME("native_result"));
			args.jitter_offset = Vector2(push.jitter[0], -push.jitter[1]);
			args.reset = reset;
			rd->draw_command_begin_label("MetalFX Temporal Encode");
			metal_fx.process(view->scalers[eye], args);
			rd->draw_command_end_label();
			continue;
		}
#endif
		RID old_z = previous_depth.is_valid() ? view->layer(previous_depth, eye, views) : slice(depth[write ^ 1]);
		RID mean = slice(SNAME("mean")), sigma = slice(SNAME("sigma"));
		RID fb = convert == CONVERT_SAVE_DEPTH ? fbs->get_cache(motion, mean, sigma, slice(depth[write])) : fbs->get_cache(motion, mean, sigma);
		draw(convert, fb, sets->get_cache(kernel, 0, tex(0, nearest, color), udepth, velocity, tex(3, nearest, old_z)), "TAAU FS Convert");
		kernel = shader.version_get_shader(version, UPSCALE);
		draw(UPSCALE, fbs->get_cache(slice(history[write])), sets->get_cache(kernel, 0, tex(0, linear, color), tex(1, nearest, motion), tex(2, nearest, mean), tex(3, nearest, sigma), tex(4, linear, slice(history[write ^ 1])), tex(5, nearest, ExposureHistogram::previous_eye(rb, eye)), tex(6, linear, slice(SNAME("reactive")))), "TAAU FS Upscale");
	}
	rb->set_taau_output_state(view->native ? 2 : write, true);
}
