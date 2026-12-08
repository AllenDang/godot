#include "bilateral_grid.h"

#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"

using namespace RendererRD;

BilateralGrid::BilateralGrid() {
	shader.initialize({ "", "#define BLUR" });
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
RID BilateralGrid::build(const Ref<RenderSceneBuffersRD> &rb, RID analysis, uint32_t eye) {
	RD *rd = RD::get_singleton();
	RD::TextureFormat tf;
	tf.width = 16;
	tf.height = 12;
	tf.depth = 16;
	tf.texture_type = RD::TEXTURE_TYPE_3D;
	tf.format = RD::DATA_FORMAT_R16G16_SFLOAT;
	tf.usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_STORAGE_BIT;
	RID grid[2];
	for (int i = 0; i < 2; ++i) {
		StringName name = String("grid_") + itos(eye * 2 + i);
		grid[i] = rb->has_texture(SNAME("bilateral"), name) ? rb->get_texture(SNAME("bilateral"), name) : rb->create_texture_from_format(SNAME("bilateral"), name, tf);
	}
	RID sampler = MaterialStorage::get_singleton()->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
	rd->draw_command_begin_label("Local Exposure Bilateral Grid");
	for (int pass = 0; pass <= 3; ++pass) {
		int mode = pass != 0;
		RID kernel = shader.version_get_shader(version, mode);
		if (pipelines[mode].is_null()) {
			pipelines[mode] = rd->compute_pipeline_create(kernel);
		}
		RD::Uniform input(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0, { sampler, pass ? grid[(pass - 1) & 1] : analysis });
		RD::Uniform output(RD::UNIFORM_TYPE_IMAGE, 1, grid[pass & 1]);
		auto list = rd->compute_list_begin();
		rd->compute_list_bind_compute_pipeline(list, pipelines[mode]);
		rd->compute_list_bind_uniform_set(list, UniformSetCacheRD::get_singleton()->get_cache(kernel, 0, input, output), 0);
		int32_t axis = pass - 1;
		rd->compute_list_set_push_constant(list, &axis, sizeof(axis));
		rd->compute_list_dispatch(list, pass ? 4 : 16, pass ? 3 : 12, pass ? 4 : 1);
		rd->compute_list_end();
	}
	rd->draw_command_end_label();
	return grid[1];
}
