/**************************************************************************/
/*  exposure_histogram.cpp                                                */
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

#include "exposure_histogram.h"

#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/texture_storage.h"
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"
#include "servers/rendering/storage/environment_storage.h"

using namespace RendererRD;
namespace {
class Meter : public RenderBufferCustomDataRD {
public:
	RID camera, environment, exposure[2], scalar[2], bins;
	Vector<RID> layers[2], scalar_layers[2];
	uint32_t write = 0;
	bool snap = true;
	Transform3D transform;
	uint64_t cut_revision = 0;
	Vector3 last_motion;
	Projection projection;
	void free_data() override {
		for (RID &r : exposure) {
			if (r.is_valid()) {
				RD::get_singleton()->free_rid(r);
			}
			r = RID();
		}
		if (bins.is_valid()) {
			RD::get_singleton()->free_rid(bins);
		}
		bins = RID();
		for (int i = 0; i < 2; ++i) {
			if (scalar[i].is_valid()) {
				RD::get_singleton()->free_rid(scalar[i]);
			}
			scalar[i] = RID();
			scalar_layers[i].clear();
		}
		layers[0].clear();
		layers[1].clear();
	}
	void configure(RenderSceneBuffersRD *) override { free_data(); }
	~Meter() { free_data(); }
};
Meter *meter(const Ref<RenderSceneBuffersRD> &rb) {
	return rb.is_valid() && rb->has_custom_data(SNAME("metering")) ? static_cast<Meter *>(rb->get_custom_data(SNAME("metering")).ptr()) : nullptr;
}
} //namespace
ExposureHistogram::ExposureHistogram() {
	shader.initialize({ "", "#define RESOLVE" });
	version = shader.version_create();
}
ExposureHistogram::~ExposureHistogram() {
	for (RID pipe : pipelines) {
		if (pipe.is_valid()) {
			RD::get_singleton()->free_rid(pipe);
		}
	}
	shader.version_free(version);
}
void ExposureHistogram::begin_frame(const Ref<RenderSceneBuffersRD> &rb, RID env, RID camera, uint64_t cut_revision,
		const Transform3D &transform, const Projection &projection, bool enabled) {
	Meter *m = meter(rb);
	if (!enabled) {
		if (m) {
			rb->set_taau_output(StringName());
			rb->remove_meta(SNAME("_ange_pre_exposure"));
			rb->set_custom_data(SNAME("metering"), {});
		}
		return;
	}
	if (!m) {
		Ref<Meter> data;
		data.instantiate();
		rb->set_custom_data(SNAME("metering"), data);
		m = data.ptr();
	}
	const Vector3 motion = transform.origin - m->transform.origin;
	m->snap = m->exposure[0].is_null() || m->environment != env || m->camera != camera ||
			m->cut_revision != cut_revision || (motion.length_squared() > 100.0f && motion.distance_squared_to(m->last_motion) > 100.0f) ||
			m->projection != projection;
	m->environment = env;
	m->camera = camera;
	m->transform = transform;
	m->last_motion = motion;
	m->cut_revision = cut_revision;
	m->projection = projection;
	if (m->snap) {
		rb->set_taau_output(StringName());
		// The old display exposure can already clip the first image after a cut.
		// Seed this frame's shading with unity before the new measurement snaps.
		if (m->exposure[0].is_valid()) {
			RD::get_singleton()->texture_clear(m->scalar[m->write], Color(1, 1, 1, 1), 0, 1, 0, rb->get_view_count());
			RD::get_singleton()->texture_clear(m->exposure[m->write], Color(1, 1, 0, 1), 0, 1, 0, rb->get_view_count());
		}
	}
	if (m->exposure[0].is_null()) {
		RD *rd = RD::get_singleton();
		RD::TextureFormat tf;
		tf.texture_type = RD::TEXTURE_TYPE_2D_ARRAY;
		tf.width = tf.height = 1;
		tf.format = RD::DATA_FORMAT_R32G32B32A32_SFLOAT;
		tf.array_layers = rb->get_view_count();
		tf.usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_CAN_COPY_TO_BIT | RD::TEXTURE_USAGE_CAN_COPY_FROM_BIT;
		for (int i = 0; i < 2; i++) {
			auto scalar_format = tf;
			scalar_format.format = RD::DATA_FORMAT_R16_SFLOAT;
			m->scalar[i] = rd->texture_create(scalar_format, RD::TextureView());
			rd->texture_clear(m->scalar[i], Color(1, 1, 1, 1), 0, 1, 0, tf.array_layers);
			m->exposure[i] = rd->texture_create(tf, RD::TextureView());
			rd->set_resource_name(m->exposure[i], i ? "Exposure ring B" : "Exposure ring A");
			rd->texture_clear(m->exposure[i], Color(1, 1, 0, 1), 0, 1, 0, tf.array_layers);
			for (uint32_t eye = 0; eye < tf.array_layers; eye++) {
				m->scalar_layers[i].push_back(rd->texture_create_shared_from_slice(RD::TextureView(), m->scalar[i], eye, 0));
				m->layers[i].push_back(rd->texture_create_shared_from_slice(RD::TextureView(), m->exposure[i], eye, 0));
			}
		}
		m->bins = rd->storage_buffer_create(128 * sizeof(uint32_t));
	}
	m->write ^= 1u;
	// External Flora tile/compute callbacks receive this render buffer on the render thread.
	rb->set_meta(SNAME("_ange_pre_exposure"), m->layers[m->write ^ 1][0]);
}
RID ExposureHistogram::shading_texture(const Ref<RenderSceneBuffersRD> &rb) {
	Meter *m = meter(rb);
	return m ? m->exposure[m->write ^ 1] : TextureStorage::get_singleton()->texture_rd_get_default(TextureStorage::DEFAULT_RD_TEXTURE_2D_ARRAY_WHITE);
}
RID ExposureHistogram::display_texture(const Ref<RenderSceneBuffersRD> &rb) {
	Meter *m = meter(rb);
	return m ? m->exposure[m->write] : RID();
}
RID ExposureHistogram::native_exposure(const Ref<RenderSceneBuffersRD> &rb, uint32_t eye) {
	Meter *m = meter(rb);
	if (m) {
		return m->scalar_layers[m->write ^ 1][eye];
	}
	if (!rb->has_texture(SNAME("taau"), SNAME("unity"))) {
		RID tex = rb->create_texture(SNAME("taau"), SNAME("unity"), RD::DATA_FORMAT_R16_SFLOAT, RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_CAN_COPY_TO_BIT, RD::TEXTURE_SAMPLES_1, Size2i(1, 1), 1);
		RD::get_singleton()->texture_clear(tex, Color(1, 1, 1, 1), 0, 1, 0, 1);
	}
	return rb->get_texture(SNAME("taau"), SNAME("unity"));
}
RID ExposureHistogram::previous_eye(const Ref<RenderSceneBuffersRD> &rb, uint32_t eye) {
	Meter *m = meter(rb);
	return m ? m->layers[m->write ^ 1][eye] : TextureStorage::get_singleton()->texture_rd_get_default(TextureStorage::DEFAULT_RD_TEXTURE_WHITE);
}
RID ExposureHistogram::analysis(const Ref<RenderSceneBuffersRD> &rb, Size2i size, uint32_t eye) {
	const StringName scope = SNAME("postfx_analysis"), name = SNAME("luminance");
	if (rb->has_texture(scope, name) && rb->get_texture_slice_size(scope, name, 0) != size) {
		rb->clear_context(scope);
	}
	if (!rb->has_texture(scope, name)) {
		rb->create_texture(scope, name, RD::DATA_FORMAT_R16G16B16A16_SFLOAT, RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT, RD::TEXTURE_SAMPLES_1, size);
	}
	return rb->get_texture_slice(scope, name, eye, 0);
}
void ExposureHistogram::measure(const Ref<RenderSceneBuffersRD> &rb, RID env, RID input, uint32_t eye, float dt) {
	Meter *m = meter(rb);
	ERR_FAIL_NULL(m);
	auto *storage = RendererEnvironmentStorage::get_singleton();
	const Dictionary &state = storage->environment_get_postfx_state(env);
	const Variant mode = state.get("metering_mode", 0);
	const uint32_t metering_mode = mode.get_type() == Variant::STRING ? (String(mode) == "spot" ? 1u : String(mode) == "matrix" ? 2u
																																: 0u)
																	  : uint32_t(mode);
	float shutter_mult = 1.0f;
	if (bool(state.get("motion_blur_shutter_exposure_link", false))) {
		const auto mb = storage->environment_get_motion_blur_settings(env);
		if (mb.enabled) {
			shutter_mult = MAX(mb.shutter_angle, 1.0f) / 180.0f;
		}
	}
	struct Settings {
		float min_ev, max_ev, speed, dt;
		float compensation;
		uint32_t snap;
		uint32_t metering_mode;
		float highlight_headroom_ev, deadband_ev;
		float _pad0, _pad1, _pad2;
	} settings = {
		float(state.get("min_ev", -10)), float(state.get("max_ev", 20)), float(state.get("speed", 1)), dt,
		storage->environment_get_exposure(env) * shutter_mult, uint32_t(m->snap), metering_mode,
		CLAMP(float(state.get("highlight_headroom_ev", 4.0f)), 1.0f, 8.0f),
		CLAMP(float(state.get("deadband_ev", 0.08f)), 0.0f, 0.5f), 0, 0, 0
	};
	static_assert(sizeof(Settings) == 48);
	RD *rd = RD::get_singleton();
	rd->buffer_clear(m->bins, 0, 128 * sizeof(uint32_t));
	RID sampler = MaterialStorage::get_singleton()->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
	RD::Uniform bins(RD::UNIFORM_TYPE_STORAGE_BUFFER, 0, m->bins);
	RD::Uniform tex(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 1, { sampler, input });
	RD::Uniform prev(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 2, { sampler, m->layers[m->write ^ 1][eye] });
	RD::Uniform out(RD::UNIFORM_TYPE_IMAGE, 3, m->layers[m->write][eye]);
	const Size2i size = rb->get_texture_slice_size(SNAME("postfx_analysis"), SNAME("luminance"), 0);
	rd->draw_command_begin_label("Exposure Histogram");
	for (int pass = 0; pass < 2; pass++) {
		RID kernel = shader.version_get_shader(version, pass);
		if (pipelines[pass].is_null()) {
			pipelines[pass] = rd->compute_pipeline_create(kernel);
		}
		RD::Uniform scalar(RD::UNIFORM_TYPE_IMAGE, 4, m->scalar_layers[m->write][eye]);
		RID set = pass ? UniformSetCacheRD::get_singleton()->get_cache(kernel, 0, bins, tex, prev, out, scalar) : UniformSetCacheRD::get_singleton()->get_cache(kernel, 0, bins, tex, prev, out);
		auto list = rd->compute_list_begin();
		rd->compute_list_bind_compute_pipeline(list, pipelines[pass]);
		rd->compute_list_bind_uniform_set(list, set, 0);
		rd->compute_list_set_push_constant(list, &settings, sizeof(settings));
		rd->compute_list_dispatch(list, pass ? 1 : (size.x + 15) / 16, pass ? 1 : (size.y + 15) / 16, 1);
		rd->compute_list_end();
	}
	rd->draw_command_end_label();
}
