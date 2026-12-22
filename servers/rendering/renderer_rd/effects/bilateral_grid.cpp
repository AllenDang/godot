/**************************************************************************/
/*  bilateral_grid.cpp                                                    */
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

#include "bilateral_grid.h"

#include "servers/rendering/renderer_compositor.h"
#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"
#include "servers/rendering/rendering_server_globals.h"

using namespace RendererRD;

namespace {
class BilateralHistory : public RenderBufferCustomDataRD {
public:
	RID camera, environment;
	uint64_t cut_revision = 0, last_frame = UINT64_MAX;
	Size2i size;
	uint32_t write_idx = 0;
	bool valid[2] = {};
	RID grid[2][2], hist[2][2];

	void free_data() override {
		for (int eye = 0; eye < 2; ++eye) {
			valid[eye] = false;
			for (int i = 0; i < 2; ++i) {
				if (grid[eye][i].is_valid()) {
					RD::get_singleton()->free_rid(grid[eye][i]);
					RD::get_singleton()->free_rid(hist[eye][i]);
					grid[eye][i] = hist[eye][i] = RID();
				}
			}
		}
		last_frame = UINT64_MAX;
	}
	void configure(RenderSceneBuffersRD *) override { free_data(); }
	~BilateralHistory() { free_data(); }
};
} //namespace

BilateralGrid::BilateralGrid() {
	const String fp16_def = RD::get_singleton()->has_feature(RD::SUPPORTS_HALF_FLOAT) ? "#define EXPLICIT_FP16\n" : "";
	shader.initialize({ fp16_def, fp16_def + "#define BLUR", fp16_def + "#define BLUR\n#define TEMPORAL" });
	version = shader.version_create();
}
BilateralGrid::~BilateralGrid() {
	for (RID p : pipelines) {
		if (p.is_valid()) {
			RD::get_singleton()->free_rid(p);
		}
	}
	shader.version_free(version);
}
RID BilateralGrid::build(const Ref<RenderSceneBuffersRD> &rb, RID analysis, uint32_t eye, RID env, RID camera, uint64_t cut_revision, float dt, float temporal_speed) {
	ERR_FAIL_UNSIGNED_INDEX_V(eye, 2u, RID());
	RD *rd = RD::get_singleton();
	const StringName scope = SNAME("bilateral_temporal");
	if (!rb->has_custom_data(scope)) {
		Ref<BilateralHistory> data;
		data.instantiate();
		rb->set_custom_data(scope, data);
	}
	auto *history = static_cast<BilateralHistory *>(rb->get_custom_data(scope).ptr());
	const uint64_t frame = RSG::rasterizer->get_frame_number();
	const Size2i size = rb->get_texture_slice_size(SNAME("postfx_analysis"), SNAME("luminance"), 0);
	if (history->size != size || history->camera != camera || history->environment != env || history->cut_revision != cut_revision ||
			(history->last_frame != frame && history->last_frame + 1 != frame)) {
		history->valid[0] = history->valid[1] = false;
		history->size = size;
		history->camera = camera;
		history->environment = env;
		history->cut_revision = cut_revision;
	}
	if (history->last_frame != frame) {
		history->write_idx ^= 1u;
		history->last_frame = frame;
	}
	RID *grid = history->grid[eye];
	RID *hist = history->hist[eye];
	const uint32_t write = history->write_idx;
	if (grid[0].is_null()) {
		RD::TextureFormat tf;
		tf.width = 16;
		tf.height = 12;
		tf.depth = 32;
		tf.texture_type = RD::TEXTURE_TYPE_3D;
		tf.format = RD::DATA_FORMAT_R16G16_SFLOAT;
		tf.usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_STORAGE_BIT;
		for (int i = 0; i < 2; ++i) {
			const String suffix = itos(eye) + "_" + itos(i);
			grid[i] = rd->texture_create(tf, RD::TextureView());
			hist[i] = rd->texture_create(tf, RD::TextureView());
			rd->set_resource_name(grid[i], "grid_" + suffix);
			rd->set_resource_name(hist[i], "hist_" + suffix);
		}
	}
	struct Settings {
		int32_t axis;
		float alpha;
	} settings = { 0, history->valid[eye] ? CLAMP(1.0f - Math::exp(-MAX(dt, 0.0f) * temporal_speed), 0.0f, 1.0f) : 1.0f };
	RID sampler = MaterialStorage::get_singleton()->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
	rd->draw_command_begin_label("Local Exposure Bilateral Grid");
	for (int pass = 0; pass <= 3; ++pass) {
		const bool temporal = pass == 3;
		const int mode = temporal ? 2 : (pass != 0);
		RID kernel = shader.version_get_shader(version, mode);
		if (pipelines[mode].is_null()) {
			pipelines[mode] = rd->compute_pipeline_create(kernel);
		}
		RD::Uniform input(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0, { sampler, pass ? grid[(pass - 1) & 1] : analysis });
		RD::Uniform output(RD::UNIFORM_TYPE_IMAGE, 1, temporal ? hist[write] : grid[pass & 1]);
		auto *cache = UniformSetCacheRD::get_singleton();
		RID set;
		if (temporal) {
			RD::Uniform previous(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 2, { sampler, hist[write ^ 1u] });
			set = cache->get_cache(kernel, 0, input, output, previous);
		} else {
			set = cache->get_cache(kernel, 0, input, output);
		}
		auto list = rd->compute_list_begin();
		rd->compute_list_bind_compute_pipeline(list, pipelines[mode]);
		rd->compute_list_bind_uniform_set(list, set, 0);
		settings.axis = pass - 1;
		rd->compute_list_set_push_constant(list, &settings, sizeof(settings));
		rd->compute_list_dispatch(list, pass ? 4 : 16, pass ? 3 : 12, pass ? 8 : 1);
		rd->compute_list_end();
	}
	rd->draw_command_end_label();
	history->valid[eye] = true;
	return hist[write];
}
