/**************************************************************************/
/*  motion_blur.cpp                                                       */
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

#include "motion_blur.h"

#include "servers/rendering/renderer_compositor.h"
#include "servers/rendering/renderer_rd/framebuffer_cache_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_data_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/texture_storage.h"
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"
#include "servers/rendering/rendering_server_globals.h"

using namespace RendererRD;

namespace {
#define RB_SCOPE_MOTION_BLUR SNAME("motion_blur")

struct alignas(16) FlattenUniforms {
	float reprojection[16], inverse_projection[16];
	float target_size[2], internal_size[2], flat_size[2], jitter_px[2];
	float shutter_scale, max_radius_px, near_z, far_z;
	uint32_t orthogonal, multiview, static_velocity, flags;
	float inv_depth_size[2];
	uint32_t scan_radius, pad;
};

class BlurView : public RenderBufferCustomDataRD {
public:
	struct SparseBuffers {
		RID sparse_indirect, sparse_tiles;
	};
	Vector<SparseBuffers> sparse_buffers;
	Vector<RID> uniforms;
	RID camera;
	uint64_t cut = 0, last_frame = 0;
	uint32_t parity = 0;
	bool has_prev_flat = false;
	uint32_t prev_sparse_views = 0;
	Size2i size;
	Size2i flat_size;
	RD::DataFormat output_format = RD::DATA_FORMAT_MAX;

	void configure(RenderSceneBuffersRD *) override { free_data(); }
	void free_data() override {
		for (RID buffer : uniforms) {
			RD::get_singleton()->free_rid(buffer);
		}
		uniforms.clear();
		for (const SparseBuffers &b : sparse_buffers) {
			for (RID id : { b.sparse_indirect, b.sparse_tiles }) {
				RD::get_singleton()->free_rid(id);
			}
		}
		sparse_buffers.clear();
		size = Size2i();
		flat_size = Size2i();
		output_format = RD::DATA_FORMAT_MAX;
		parity = 0;
		has_prev_flat = false;
		prev_sparse_views = 0;
	}
	~BlurView() { free_data(); }
};
} //namespace

MotionBlur::MotionBlur() {
	RD *rd = RD::get_singleton();
	const String fp16_def = rd->has_feature(RD::SUPPORTS_HALF_FLOAT) ? "#define EXPLICIT_FP16\n" : "";
	const bool use_subgroups = (rd->limit_get(RD::LIMIT_SUBGROUP_IN_SHADERS) & RD::SHADER_STAGE_COMPUTE_BIT) != 0 &&
			(rd->limit_get(RD::LIMIT_SUBGROUP_OPERATIONS) & (RD::SUBGROUP_BASIC_BIT | RD::SUBGROUP_ARITHMETIC_BIT | RD::SUBGROUP_BALLOT_BIT)) ==
					(RD::SUBGROUP_BASIC_BIT | RD::SUBGROUP_ARITHMETIC_BIT | RD::SUBGROUP_BALLOT_BIT);
	const String sg_def = use_subgroups ? "#define USE_SUBGROUP_REDUCE\n" : "";
	// Raster COLOR_ATTACHMENT_BIT (no STORAGE_BIT) enables 32-bpp B10G11R11 + AFBC/UBWC on Mali & Adreno.
	supports_packed_output = rd->texture_is_format_supported_for_usage(RD::DATA_FORMAT_B10G11R11_UFLOAT_PACK32,
			RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_CAN_COPY_TO_BIT);
	for (int i = 0; i < PASS_COUNT; ++i) {
		if (i == GATHER) {
			Vector<String> variants;
			variants.push_back(fp16_def);
			variants.push_back(fp16_def + "#define FUSE_SEP_TRANS\n");
			variants.push_back(fp16_def + "#define RESOLVE_ONLY\n");
			variants.push_back(fp16_def + "#define RESOLVE_ONLY\n#define FUSE_SEP_TRANS\n");
			gather.initialize(variants);
			versions[i] = gather.version_create();
			auto blend = RD::PipelineColorBlendState::create_disabled(1);
			for (int v = 0; v < GATHER_VARIANT_COUNT; ++v) {
				gather_kernels[v] = gather.version_get_shader(versions[i], v);
				gather_pipelines[v].setup(gather_kernels[v], RD::RENDER_PRIMITIVE_TRIANGLES, {}, {}, {}, blend, 0);
			}
			kernels[i] = gather_kernels[0];
			continue;
		}
		const String base_def = (i == FLATTEN) ? (fp16_def + sg_def) : fp16_def;
		Vector<String> variants{ base_def };
		if (i == FLATTEN && !rd->has_feature(RD::SUPPORTS_FRAMEBUFFER_DEPTH_RESOLVE)) {
			variants.push_back(base_def + "#define MSAA_INPUT\n");
		}
		const int scan_variant = variants.size();
		if (i == FLATTEN && rd->texture_is_format_supported_for_usage(RD::DATA_FORMAT_R8_UINT, RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT)) {
			const String vote = use_subgroups && (rd->limit_get(RD::LIMIT_SUBGROUP_OPERATIONS) & RD::SUBGROUP_VOTE_BIT) ? "#define USE_SUBGROUP_VOTE\n" : "";
			variants.push_back(vote + "#define TILE_SCAN\n");
			variants.push_back("#define TILE_NEED\n");
			variants.push_back(base_def + "#define USE_ACTIVE_TILE\n");
		}
		shaders[i]->initialize(variants);
		versions[i] = shaders[i]->version_create();
		kernels[i] = shaders[i]->version_get_shader(versions[i], 0);
		pipelines[i] = rd->compute_pipeline_create(kernels[i]);
		if (variants.size() > scan_variant) {
			scan_kernel = flatten.version_get_shader(versions[i], scan_variant);
			need_kernel = flatten.version_get_shader(versions[i], scan_variant + 1);
			sparse_kernel = flatten.version_get_shader(versions[i], scan_variant + 2);
			need_pipeline = rd->compute_pipeline_create(need_kernel);
			scan_pipeline = rd->compute_pipeline_create(scan_kernel);
			sparse_pipeline = rd->compute_pipeline_create(sparse_kernel);
		}
		if (scan_variant > 1) {
			msaa_kernel = flatten.version_get_shader(versions[FLATTEN], 1);
			msaa_pipeline = rd->compute_pipeline_create(msaa_kernel);
		}
	}
}

MotionBlur::~MotionBlur() {
	for (RID pipeline : { scan_pipeline, need_pipeline, sparse_pipeline }) {
		if (pipeline.is_valid()) {
			RD::get_singleton()->free_rid(pipeline);
		}
	}
	if (msaa_pipeline.is_valid()) {
		RD::get_singleton()->free_rid(msaa_pipeline);
	}
	for (int v = 0; v < GATHER_VARIANT_COUNT; ++v) {
		gather_pipelines[v].clear();
	}
	for (int i = 0; i < PASS_COUNT; ++i) {
		if (i != GATHER && pipelines[i].is_valid()) {
			RD::get_singleton()->free_rid(pipelines[i]);
		}
		shaders[i]->version_free(versions[i]);
	}
}

void MotionBlur::dispatch(RID pipeline, RID set, Size2i size) {
	// Individual lists expose the image write -> sampled read transitions to RD.
	RD *rd = RD::get_singleton();
	auto list = rd->compute_list_begin();
	rd->compute_list_bind_compute_pipeline(list, pipeline);
	rd->compute_list_bind_uniform_set(list, set, 0);
	rd->compute_list_dispatch_threads(list, size.x, size.y, 1);
	rd->compute_list_end();
}

void MotionBlur::draw_gather(RID fb, RID set, const GatherPush &gather_push, int gather_variant) {
	RD *rd = RD::get_singleton();
	auto list = rd->draw_list_begin(fb, RD::DRAW_IGNORE_COLOR_ALL);
	rd->draw_list_bind_render_pipeline(list, gather_pipelines[gather_variant].get_render_pipeline(RD::INVALID_ID, rd->framebuffer_get_format(fb)));
	rd->draw_list_bind_uniform_set(list, set, 0);
	rd->draw_list_set_push_constant(list, &gather_push, sizeof(GatherPush));
	rd->draw_list_draw(list, false, 1, 3);
	rd->draw_list_end();
}

RID MotionBlur::output_slice(const Ref<RenderSceneBuffersRD> &rb, uint32_t eye) {
	return rb->get_texture_slice(RB_SCOPE_MOTION_BLUR, SNAME("output"), eye, 0);
}

bool MotionBlur::prepare_zero_motion(const Ref<RenderSceneBuffersRD> &rb, const RenderSceneDataRD &scene, const RendererEnvironmentStorage::MotionBlurSettings &settings, Size2i size, bool p_half_res_velocity) {
	const Size2i max_src = rb->get_internal_size();
	// Size velocity_flat from fixed max_src so DRS changes cause zero reallocations.
	Size2i flat_size(MIN(max_src.x, size.x), MIN(max_src.y, size.y));
	if (p_half_res_velocity) {
		flat_size = Size2i(MIN(flat_size.x, MAX(size.x / 2, 1)), MIN(flat_size.y, MAX(size.y / 2, 1)));
	}
	const bool transparent_bg = rb->get_render_target().is_valid() && TextureStorage::get_singleton()->render_target_get_transparent(rb->get_render_target());
	const bool use_packed_output = supports_packed_output && !transparent_bg;
	const RD::DataFormat output_format = use_packed_output ? RD::DATA_FORMAT_B10G11R11_UFLOAT_PACK32 : RD::DATA_FORMAT_R16G16B16A16_SFLOAT;
	if (!rb->has_custom_data(RB_SCOPE_MOTION_BLUR)) {
		Ref<BlurView> data;
		data.instantiate();
		rb->set_custom_data(RB_SCOPE_MOTION_BLUR, data);
	}
	auto *view = static_cast<BlurView *>(rb->get_custom_data(RB_SCOPE_MOTION_BLUR).ptr());
	const uint64_t frame = RSG::rasterizer->get_frame_number();
	// Track the logical layout independently of GPU allocation. The first moving
	// frame after a bypass must use its real shutter even if it allocates here.
	const bool layout_changed = view->size != size || view->flat_size != flat_size || view->output_format != output_format;
	if (layout_changed) {
		view->free_data();
		rb->clear_context(RB_SCOPE_MOTION_BLUR);
		view->size = size;
		view->flat_size = flat_size;
		view->output_format = output_format;
	}
	const bool reset = layout_changed || view->camera != scene.camera || view->cut != scene.cut_revision || view->last_frame + 1 != frame;
	view->camera = scene.camera;
	view->cut = scene.cut_revision;
	view->last_frame = frame;

	// Reset and a closed shutter both force every speed to zero, even with dynamic vectors.
	if (!reset && settings.shutter_angle != 0.0f) {
		if (!rb->is_velocity_static_cleared() || scene.cam_transform != scene.prev_cam_transform) {
			return false;
		}
		for (uint32_t eye = 0; eye < rb->get_view_count(); ++eye) {
			if (scene.view_projection[eye] != scene.prev_view_projection[eye]) {
				return false;
			}
		}
	}
	// Neighbor speed zero exits gather before the curved path. On wake-up a
	// zero-speed previous flat fails vp.w > 0.5, exactly like invalid history.
	view->has_prev_flat = false;
	view->prev_sparse_views = 0;
	return true;
}

RID MotionBlur::process(const Ref<RenderSceneBuffersRD> &rb, const RenderSceneDataRD &scene, const RendererEnvironmentStorage::MotionBlurSettings &settings, double dt, bool p_curved, bool p_fuse_sep_trans, bool p_force_opaque_alpha, bool p_resolve_only) {
	RD *rd = RD::get_singleton();
	auto *view = static_cast<BlurView *>(rb->get_custom_data(RB_SCOPE_MOTION_BLUR).ptr());
	const Size2i size = view->size;
	const Size2i flat_size = view->flat_size;
	const Size2i tiles = (flat_size + Size2i(15, 15)) / 16;
	const Size2i max_src = rb->get_internal_size();
	const Size2i src = rb->get_effective_internal_size();
	const uint32_t views = rb->get_view_count();
	auto *sets = UniformSetCacheRD::get_singleton();
	RID sampler = MaterialStorage::get_singleton()->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
	RID linear_sampler = MaterialStorage::get_singleton()->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
	auto sample = [&](int binding, RID texture, bool linear = false) { return RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, binding, { linear ? linear_sampler : sampler, texture }); };
	auto image = [](int binding, RID texture) { return RD::Uniform(RD::UNIFORM_TYPE_IMAGE, binding, texture); };

	const bool fuse_sep = p_fuse_sep_trans && rb->has_texture(SNAME("separate_translucency"), SNAME("color")) && rb->has_texture(SNAME("separate_translucency"), SNAME("modulate"));
	if (!rb->has_texture(RB_SCOPE_MOTION_BLUR, SNAME("output"))) {
		constexpr uint32_t mb_out_usage = RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_CAN_COPY_TO_BIT;
		rb->create_transient_texture(RB_SCOPE_MOTION_BLUR, SNAME("output"), RenderSceneBuffersRD::TRANSIENT_GROUP_POST_OPTICS, view->output_format, mb_out_usage, RD::TEXTURE_SAMPLES_1, size, views);
	}
	const int gather_variant = p_resolve_only ? (fuse_sep ? RESOLVE_SEP_TRANS : RESOLVE) : (fuse_sep ? BLUR_SEP_TRANS : BLUR);
	// Use the sampled extent (including DRS padding) for both gather and its tile bound.
	const Size2i color_size = rd->texture_size(rb->has_taau_output() ? rb->get_taau_output_texture(0) : rb->get_internal_texture(0));
	auto draw_color = [&](uint32_t eye, float shutter_scale, bool prev_flat_valid, const auto &...motion_textures) {
		const RID color = rb->has_taau_output() ? rb->get_taau_output_texture(eye) : rb->get_internal_texture(eye);
		uint32_t gflags = 0u;
		if (prev_flat_valid) {
			gflags |= 1u;
		}
		if (p_force_opaque_alpha) {
			gflags |= 2u;
		}
		if (scene.cam_orthogonal) {
			gflags |= 4u;
		}
		if (size != src) {
			gflags |= 8u;
		}
		if (prev_flat_valid && (view->prev_sparse_views & (1u << eye))) {
			gflags |= 16u;
		}
		const Rect2i &rect = rb->get_sep_trans_rect();
		auto pack = [](Vector2i v) { return uint32_t(v.x) | (uint32_t(v.y) << 16); };
		const GatherPush gather_push{
			uint32_t(view->last_frame),
			gflags,
			shutter_scale > 1e-4f ? (1.0f / shutter_scale) : 0.0f,
			fuse_sep ? float(scene.view_projection[eye].get_z_near()) : 0.0f,
			fuse_sep ? float(scene.view_projection[eye].get_z_far()) : 0.0f,
			pack(src), pack(color_size), pack(flat_size),
			pack(rect.position), pack(rect.get_end()),
			{ float(flat_size.x) / color_size.x, float(flat_size.y) / color_size.y }
		};
		RID out_fb = FramebufferCacheRD::get_singleton()->get_cache(output_slice(rb, eye));
		if (fuse_sep) {
			RID sep_col = rb->get_texture_slice(SNAME("separate_translucency"), SNAME("color"), eye, 0);
			RID sep_mod = rb->get_texture_slice(SNAME("separate_translucency"), SNAME("modulate"), eye, 0);
			RID sep_depth = (rb->get_msaa_3d() != RSE::VIEWPORT_MSAA_DISABLED && !rd->has_feature(RD::SUPPORTS_FRAMEBUFFER_DEPTH_RESOLVE))
					? rb->get_texture_slice(RB_SCOPE_BUFFERS, RB_TEX_BACK_DEPTH, eye, 0)
					: rb->get_depth_texture(eye);
			draw_gather(out_fb, sets->get_cache(gather_kernels[gather_variant], 0, sample(0, color), motion_textures..., sample(5, sep_col, true), sample(6, sep_mod, true), sample(7, sep_depth)), gather_push, gather_variant);
		} else {
			draw_gather(out_fb, sets->get_cache(gather_kernels[gather_variant], 0, sample(0, color), motion_textures...), gather_push, gather_variant);
		}
	};

	// Some inputs still need a crop, finite HDR conversion or pre-tonemap
	// translucency. Reuse the exact center path without any motion resources.
	if (p_resolve_only) {
		RENDER_TIMESTAMP("PostFX: Color Resolve");
		for (uint32_t eye = 0; eye < views; ++eye) {
			draw_color(eye, 0.0f, false);
		}
		return rb->get_texture(RB_SCOPE_MOTION_BLUR, SNAME("output"));
	}

	constexpr uint32_t mb_usage = RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_CAN_COPY_TO_BIT;
	if (view->uniforms.is_empty()) {
		auto allocate = [&](const StringName &name, Size2i extent, RD::DataFormat fmt = RD::DATA_FORMAT_R16G16B16A16_SFLOAT, bool transient = false) {
			if (transient) {
				rb->create_transient_texture(RB_SCOPE_MOTION_BLUR, name, RenderSceneBuffersRD::TRANSIENT_GROUP_POST_OPTICS, fmt, mb_usage, RD::TEXTURE_SAMPLES_1, extent, views);
			} else {
				rb->create_texture(RB_SCOPE_MOTION_BLUR, name, fmt, mb_usage, RD::TEXTURE_SAMPLES_1, extent, views);
			}
		};
		allocate(SNAME("velocity_flat_0"), flat_size);
		rd->texture_clear(rb->get_texture(RB_SCOPE_MOTION_BLUR, SNAME("velocity_flat_0")), Color(0, 0, 0, 0), 0, 1, 0, views);
		if (p_curved) {
			allocate(SNAME("velocity_flat_1"), flat_size);
			rd->texture_clear(rb->get_texture(RB_SCOPE_MOTION_BLUR, SNAME("velocity_flat_1")), Color(0, 0, 0, 0), 0, 1, 0, views);
		}
		allocate(SNAME("tile_max"), tiles, RD::DATA_FORMAT_R16G16B16A16_SFLOAT, true);
		allocate(SNAME("neighbor_max"), tiles, RD::DATA_FORMAT_R16G16B16A16_SFLOAT, true);
		for (uint32_t eye = 0; eye < views; ++eye) {
			view->uniforms.push_back(rd->uniform_buffer_create(sizeof(FlattenUniforms)));
		}
	} else if (p_curved && !rb->has_texture(RB_SCOPE_MOTION_BLUR, SNAME("velocity_flat_1"))) {
		rb->create_texture(RB_SCOPE_MOTION_BLUR, SNAME("velocity_flat_1"), RD::DATA_FORMAT_R16G16B16A16_SFLOAT, mb_usage, RD::TEXTURE_SAMPLES_1, flat_size, views);
		rd->texture_clear(rb->get_texture(RB_SCOPE_MOTION_BLUR, SNAME("velocity_flat_1")), Color(0, 0, 0, 0), 0, 1, 0, views);
		view->has_prev_flat = false;
	}
	const bool prev_flat_valid = p_curved && view->has_prev_flat && rb->has_texture(RB_SCOPE_MOTION_BLUR, SNAME("velocity_flat_1"));
	const uint32_t write_slot = p_curved ? view->parity : 0u;
	const StringName flat_name = write_slot ? SNAME("velocity_flat_1") : SNAME("velocity_flat_0");
	const StringName prev_flat_name = p_curved ? (write_slot ? SNAME("velocity_flat_0") : SNAME("velocity_flat_1")) : SNAME("velocity_flat_0");

	const float ratio = dt > 0.0 ? CLAMP((1.0 / 60.0) / MAX(dt, 1e-4), 0.35, 2.0) : 1.0;
	const bool msaa = rb->uses_multisample_motion();
	const bool back_depth = !msaa && rb->get_msaa_3d() != RSE::VIEWPORT_MSAA_DISABLED && !rd->has_feature(RD::SUPPORTS_FRAMEBUFFER_DEPTH_RESOLVE);
	Projection correction;
	correction.set_depth_correction(scene.flip_y);

	// Straight taps have |t| <= 9.375/9.5. For curves |a| <= .85R, |v0| <= 1.425R.
	// Unscaled taps reach < 1.85R. Scaled even taps have |v0| * scale <= nb.w
	// and s <= 1.35 * 8.375/9.5, hence reach < 1.5R. Allow for FP16 rounding.
	// Round each stage independently: jitter plus depth dilation can cross one
	// tile boundary, neighbor-max another, then gather starts anywhere in that tile.
	const float shutter = settings.shutter_angle / 360.0f * ratio;
	const float reach = settings.max_radius_px * (prev_flat_valid ? 1.9f : 1.0f);
	const uint32_t radius = 2u + (uint32_t(Math::ceil(reach)) + 15u) / 16u;
	const bool can_scan = scan_pipeline.is_valid() && need_pipeline.is_valid() && sparse_pipeline.is_valid() &&
			uint32_t(tiles.x * tiles.y) <= rd->limit_get(RD::LIMIT_MAX_COMPUTE_WORKGROUP_COUNT_X) && radius <= 7 &&
			!msaa && rb->get_msaa_3d() == RSE::VIEWPORT_MSAA_DISABLED && flat_size == src &&
			flat_size.x <= color_size.x && flat_size.y <= color_size.y &&
			!rb->is_velocity_static_cleared() && shutter != 0.0f;
	uint32_t sparse_views = 0;
	rd->draw_command_begin_label("Motion Blur");
	for (uint32_t eye = 0; eye < views; ++eye) {
		FlattenUniforms u{};
		const Projection inv = (correction * scene.view_projection[eye]).inverse();
		MaterialStorage::store_camera(inv, u.inverse_projection);
		const Projection previous = correction * scene.prev_view_projection[eye];
		MaterialStorage::store_camera(previous * scene.prev_cam_transform.affine_inverse() * scene.cam_transform * inv, u.reprojection);
		const bool camera_stationary = scene.cam_transform == scene.prev_cam_transform && scene.view_projection[eye] == scene.prev_view_projection[eye];
		const bool simple_persp = !scene.cam_orthogonal &&
				Math::abs(inv.columns[0][2]) < 1e-7f && Math::abs(inv.columns[1][2]) < 1e-7f &&
				Math::abs(inv.columns[0][3]) < 1e-7f && Math::abs(inv.columns[1][3]) < 1e-7f;
		for (int axis = 0; axis < 2; ++axis) {
			u.target_size[axis] = size[axis];
			u.internal_size[axis] = src[axis];
			u.flat_size[axis] = flat_size[axis];
			u.jitter_px[axis] = -scene.taa_jitter[axis] * src[axis] * 0.5f;
		}
		u.shutter_scale = shutter;
		u.scan_radius = radius;
		u.max_radius_px = settings.max_radius_px;
		u.near_z = scene.view_projection[eye].get_z_near();
		u.far_z = scene.view_projection[eye].get_z_far();
		u.orthogonal = scene.cam_orthogonal;
		u.multiview = views > 1;
		u.static_velocity = rb->is_velocity_static_cleared();
		u.flags = (camera_stationary ? 1u : 0u) | (simple_persp ? 2u : 0u);
		u.inv_depth_size[0] = 1.0f / float(MAX(max_src.x, 1));
		u.inv_depth_size[1] = 1.0f / float(MAX(max_src.y, 1));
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
		RD::Uniform params(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 0, view->uniforms[eye]);
		if (eye == 0) {
			RENDER_TIMESTAMP("MB: Flatten+Tile");
		}
		// Fused 16x16 FLATTEN + TILE_MAX eliminates a full-res dispatch, barrier, and velocity_flat readback.
		const RID velocity = rb->get_velocity_buffer(msaa, eye);
		if (can_scan && camera_stationary && Math::abs(u.jitter_px[0]) <= 1.0f && Math::abs(u.jitter_px[1]) <= 1.0f) {
			if (view->sparse_buffers.is_empty()) {
				const uint32_t list_bytes = tiles.x * tiles.y * sizeof(uint32_t);
				for (uint32_t i = 0; i < views; ++i) {
					view->sparse_buffers.push_back({ rd->storage_buffer_create(12, {}, RD::STORAGE_BUFFER_USAGE_DISPATCH_INDIRECT), rd->storage_buffer_create(list_bytes) });
				}
			}
			const auto &b = view->sparse_buffers[eye];
			auto storage = [](int binding, RID buffer) { return RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, binding, buffer); };
			const uint32_t dispatch_args[] = { 0u, 1u, 1u };
			rd->buffer_update(b.sparse_indirect, 0, sizeof(dispatch_args), dispatch_args);
			const StringName need_name = write_slot ? SNAME("need_tile_1") : SNAME("need_tile_0");
			for (const StringName &name : { SNAME("active_tile"), need_name }) {
				if (!rb->has_texture(RB_SCOPE_MOTION_BLUR, name)) {
					rb->create_texture(RB_SCOPE_MOTION_BLUR, name, RD::DATA_FORMAT_R8_UINT, RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT, RD::TEXTURE_SAMPLES_1, tiles, views);
				}
			}
			const RID active = slice(SNAME("active_tile"));
			dispatch(scan_pipeline, sets->get_cache(scan_kernel, 0, params, sample(1, velocity), image(2, active)), tiles * 8);
			dispatch(need_pipeline, sets->get_cache(need_kernel, 0, params, sample(1, active), image(2, slice(need_name)), image(3, tile), storage(4, b.sparse_indirect), storage(5, b.sparse_tiles)), tiles);

			auto cl = rd->compute_list_begin();
			rd->compute_list_bind_compute_pipeline(cl, sparse_pipeline);
			rd->compute_list_bind_uniform_set(cl, sets->get_cache(sparse_kernel, 0, params, sample(1, velocity), sample(2, depth), image(3, flat), image(4, tile), storage(5, b.sparse_tiles)), 0);
			rd->compute_list_dispatch_indirect(cl, b.sparse_indirect, 0);
			rd->compute_list_end();
			sparse_views |= 1u << eye;
		} else {
			dispatch(msaa ? msaa_pipeline : pipelines[FLATTEN], sets->get_cache(msaa ? msaa_kernel : kernels[FLATTEN], 0, params, sample(1, velocity), sample(2, depth), image(3, flat), image(4, tile)), flat_size);
		}
		dispatch(pipelines[NEIGHBOR_MAX], sets->get_cache(kernels[NEIGHBOR_MAX], 0, sample(0, tile), image(1, neighbor)), tiles);
		if (eye == 0) {
			RENDER_TIMESTAMP("MB: Gather");
		}
		RID prev_need = TextureStorage::get_singleton()->texture_rd_get_default(TextureStorage::DEFAULT_RD_TEXTURE_2D_UINT);
		if (prev_flat_valid && (view->prev_sparse_views & (1u << eye))) {
			prev_need = slice(write_slot ? SNAME("need_tile_0") : SNAME("need_tile_1"));
		}
		draw_color(eye, u.shutter_scale, prev_flat_valid, sample(1, flat), sample(2, neighbor), sample(3, prev_need), sample(4, prev_flat));
	}
	if (p_curved) {
		view->parity ^= 1u;
	}
	view->has_prev_flat = p_curved;
	view->prev_sparse_views = p_curved ? sparse_views : 0;
	rd->draw_command_end_label();
	return rb->get_texture(RB_SCOPE_MOTION_BLUR, SNAME("output"));
}
