#include "motion_blur.h"

#include "servers/rendering/renderer_compositor.h"
#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_data_rd.h"
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"
#include "servers/rendering/rendering_server_globals.h"

using namespace RendererRD;

namespace {
#define RB_SCOPE_MOTION_BLUR SNAME("motion_blur")

struct alignas(16) FlattenUniforms {
	float reprojection[16], inverse_projection[16];
	float target_size[2], internal_size[2], jitter_px[2];
	float shutter_scale, max_radius_px, near_z, far_z;
	uint32_t orthogonal, multiview, static_motion;
};

class BlurView : public RenderBufferCustomDataRD {
public:
	Vector<RID> uniforms;
	RID camera;
	uint64_t cut = 0, last_frame = 0;
	uint32_t parity = 0;
	bool has_prev_flat = false;
	Size2i size;

	void configure(RenderSceneBuffersRD *) override { free_data(); }
	void free_data() override {
		for (RID buffer : uniforms) {
			RD::get_singleton()->free_rid(buffer);
		}
		uniforms.clear();
		size = Size2i();
		parity = 0;
		has_prev_flat = false;
	}
	~BlurView() { free_data(); }
};
} //namespace

MotionBlur::MotionBlur() {
	for (int i = 0; i < PASS_COUNT; ++i) {
		Vector<String> variants{ "" };
		if (i == FLATTEN && !RD::get_singleton()->has_feature(RD::SUPPORTS_FRAMEBUFFER_DEPTH_RESOLVE)) {
			variants.push_back("#define MSAA_INPUT");
		}
		shaders[i]->initialize(variants);
		versions[i] = shaders[i]->version_create();
		kernels[i] = shaders[i]->version_get_shader(versions[i], 0);
		pipelines[i] = RD::get_singleton()->compute_pipeline_create(kernels[i]);
		if (variants.size() > 1) {
			msaa_kernel = flatten.version_get_shader(versions[FLATTEN], 1);
			msaa_pipeline = RD::get_singleton()->compute_pipeline_create(msaa_kernel);
		}
	}
}

MotionBlur::~MotionBlur() {
	if (msaa_pipeline.is_valid()) {
		RD::get_singleton()->free_rid(msaa_pipeline);
	}
	for (int i = 0; i < PASS_COUNT; ++i) {
		RD::get_singleton()->free_rid(pipelines[i]);
		shaders[i]->version_free(versions[i]);
	}
}

void MotionBlur::dispatch(Pass pass, RID set, Size2i size, const GatherPush *gather_push, bool msaa) {
	// Individual lists expose the image write -> sampled read transitions to RD.
	RD *rd = RD::get_singleton();
	auto list = rd->compute_list_begin();
	rd->compute_list_bind_compute_pipeline(list, msaa ? msaa_pipeline : pipelines[pass]);
	rd->compute_list_bind_uniform_set(list, set, 0);
	if (pass == GATHER && gather_push) {
		rd->compute_list_set_push_constant(list, gather_push, sizeof(GatherPush));
	}
	rd->compute_list_dispatch_threads(list, size.x, size.y, 1);
	rd->compute_list_end();
}

RID MotionBlur::output_slice(const Ref<RenderSceneBuffersRD> &rb, uint32_t eye) {
	return rb->get_texture_slice(RB_SCOPE_MOTION_BLUR, SNAME("output"), eye, 0);
}

RID MotionBlur::process(const Ref<RenderSceneBuffersRD> &rb, const RenderSceneDataRD &scene, const RendererEnvironmentStorage::MotionBlurSettings &settings, Size2i size, double dt, RID p_color_override, bool p_curved) {
	RD *rd = RD::get_singleton();
	const Size2i src = rb->get_internal_size();
	const Size2i tiles = (size + Size2i(15, 15)) / 16;
	const uint32_t views = rb->get_view_count();
	if (!rb->has_custom_data(RB_SCOPE_MOTION_BLUR)) {
		Ref<BlurView> data;
		data.instantiate();
		rb->set_custom_data(RB_SCOPE_MOTION_BLUR, data);
	}
	auto *view = static_cast<BlurView *>(rb->get_custom_data(RB_SCOPE_MOTION_BLUR).ptr());
	const uint64_t frame = RSG::rasterizer->get_frame_number();
	const bool reset = view->size != size || view->camera != scene.camera || view->cut != scene.cut_revision || view->last_frame + 1 != frame;
	if (view->size != size) {
		view->free_data();
		rb->clear_context(RB_SCOPE_MOTION_BLUR);
		auto allocate = [&](const StringName &name, Size2i extent) {
			rb->create_texture(RB_SCOPE_MOTION_BLUR, name, RD::DATA_FORMAT_R16G16B16A16_SFLOAT,
					RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_CAN_COPY_TO_BIT, RD::TEXTURE_SAMPLES_1, extent, views);
		};
		allocate(SNAME("velocity_flat_0"), size);
		allocate(SNAME("velocity_flat_1"), size);
		rd->texture_clear(rb->get_texture(RB_SCOPE_MOTION_BLUR, SNAME("velocity_flat_0")), Color(0, 0, 0, 0), 0, 1, 0, views);
		rd->texture_clear(rb->get_texture(RB_SCOPE_MOTION_BLUR, SNAME("velocity_flat_1")), Color(0, 0, 0, 0), 0, 1, 0, views);
		allocate(SNAME("tile_max"), tiles);
		allocate(SNAME("neighbor_max"), tiles);
		allocate(SNAME("output"), size);
		for (uint32_t eye = 0; eye < views; ++eye) {
			view->uniforms.push_back(rd->uniform_buffer_create(sizeof(FlattenUniforms)));
		}
		view->size = size;
	}
	const bool prev_flat_valid = !reset && view->has_prev_flat;
	view->camera = scene.camera;
	view->cut = scene.cut_revision;
	view->last_frame = frame;
	const uint32_t write_slot = view->parity;
	const StringName flat_name = write_slot ? SNAME("velocity_flat_1") : SNAME("velocity_flat_0");
	const StringName prev_flat_name = write_slot ? SNAME("velocity_flat_0") : SNAME("velocity_flat_1");

	const float ratio = dt > 0.0 ? CLAMP((1.0 / 60.0) / MAX(dt, 1e-4), 0.35, 2.0) : 1.0;
	const bool msaa = rb->uses_multisample_motion();
	const bool back_depth = !msaa && rb->get_msaa_3d() != RSE::VIEWPORT_MSAA_DISABLED && !rd->has_feature(RD::SUPPORTS_FRAMEBUFFER_DEPTH_RESOLVE);
	Projection correction;
	correction.set_depth_correction(scene.flip_y);
	auto *sets = UniformSetCacheRD::get_singleton();
	RID sampler = MaterialStorage::get_singleton()->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
	auto sample = [&](int binding, RID texture) { return RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, binding, { sampler, texture }); };
	auto image = [](int binding, RID texture) { return RD::Uniform(RD::UNIFORM_TYPE_IMAGE, binding, texture); };

	rd->draw_command_begin_label("Motion Blur");
	for (uint32_t eye = 0; eye < views; ++eye) {
		FlattenUniforms u{};
		const Projection inv = (correction * scene.view_projection[eye]).inverse();
		MaterialStorage::store_camera(inv, u.inverse_projection);
		const Projection previous = correction * scene.prev_view_projection[eye];
		MaterialStorage::store_camera(reset ? Projection() : previous * scene.prev_cam_transform.affine_inverse() * scene.cam_transform * inv, u.reprojection);
		for (int axis = 0; axis < 2; ++axis) {
			u.target_size[axis] = size[axis];
			u.internal_size[axis] = src[axis];
			u.jitter_px[axis] = -scene.taa_jitter[axis] * src[axis] * 0.5f;
		}
		u.shutter_scale = reset ? 0.0f : settings.shutter_angle / 360.0f * ratio;
		u.max_radius_px = settings.max_radius_px;
		u.near_z = scene.view_projection[eye].get_z_near();
		u.far_z = scene.view_projection[eye].get_z_far();
		u.orthogonal = scene.cam_orthogonal;
		u.multiview = views > 1;
		u.static_motion = reset;
		rd->buffer_update(view->uniforms[eye], 0, sizeof(u), &u);

		auto slice = [&](const StringName &name) { return rb->get_texture_slice(RB_SCOPE_MOTION_BLUR, name, eye, 0); };
		RID flat = slice(flat_name);
		RID prev_flat = slice(prev_flat_name);
		RID tile = slice(SNAME("tile_max"));
		RID neighbor = slice(SNAME("neighbor_max"));
		RID depth = msaa ? rb->get_depth_msaa(eye) : rb->get_depth_texture(eye);
		if (back_depth) {
			depth = rb->get_texture_slice(RB_SCOPE_BUFFERS, RB_TEX_BACK_DEPTH, eye, 0);
		}
		RID color = (p_color_override.is_valid() && views == 1) ? p_color_override : (p_color_override.is_valid() ? rb->get_texture_slice(SNAME("separate_translucency"), SNAME("composited"), eye, 0) : (rb->has_taau_output() ? rb->get_taau_output_texture(eye) : rb->get_internal_texture(eye)));
		RD::Uniform params(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 0, view->uniforms[eye]);
		dispatch(FLATTEN, sets->get_cache(msaa ? msaa_kernel : kernels[FLATTEN], 0, params,
								  sample(1, rb->get_velocity_buffer(msaa, eye)), sample(2, depth), image(3, flat)), size, nullptr, msaa);
		dispatch(TILE_MAX, sets->get_cache(kernels[TILE_MAX], 0, sample(0, flat), image(1, tile)), size);
		dispatch(NEIGHBOR_MAX, sets->get_cache(kernels[NEIGHBOR_MAX], 0, sample(0, tile), image(1, neighbor)), tiles);
		const GatherPush gather_push{
			uint32_t(frame),
			(p_curved && prev_flat_valid) ? 1u : 0u,
			u.shutter_scale > 1e-4f ? (1.0f / u.shutter_scale) : 0.0f,
			0u
		};
		dispatch(GATHER, sets->get_cache(kernels[GATHER], 0, sample(0, color), sample(1, flat), sample(2, neighbor), image(3, output_slice(rb, eye)), sample(4, prev_flat)), size, &gather_push);
	}
	view->parity ^= 1u;
	view->has_prev_flat = !reset;
	rd->draw_command_end_label();
	return rb->get_texture(RB_SCOPE_MOTION_BLUR, SNAME("output"));
}
