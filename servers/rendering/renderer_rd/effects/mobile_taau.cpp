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

#include "core/os/os.h"
#include "servers/rendering/renderer_compositor.h"
#include "servers/rendering/renderer_rd/effects/asr_upscaler.h"
#include "servers/rendering/renderer_rd/effects/bokeh_dof.h"
#include "servers/rendering/renderer_rd/effects/exposure_histogram.h"
#include "servers/rendering/renderer_rd/effects/fsr2_upscaler.h"
#include "servers/rendering/renderer_rd/effects/postfx_tier.h"
#include "servers/rendering/renderer_rd/effects/sgsr2_upscaler.h"
#include "servers/rendering/renderer_rd/effects/temporal_upscaler.h"
#include "servers/rendering/renderer_rd/framebuffer_cache_rd.h"
#include "servers/rendering/renderer_rd/pipeline_cache_rd.h"
#include "servers/rendering/renderer_rd/shaders/effects/mobile_taau.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/effects/mobile_taau_tsr_compute.glsl.gen.h"
#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_buffers_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_data_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/texture_storage.h"

#ifdef METAL_MFXTEMPORAL_ENABLED
#include "servers/rendering/renderer_rd/effects/metal_fx.h"
#endif
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"
#include "servers/rendering/rendering_server_globals.h"

using namespace RendererRD;

namespace {
constexpr uint32_t raster_usage = RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT;
constexpr uint32_t tsr_storage_usage = raster_usage | RD::TEXTURE_USAGE_STORAGE_BIT;
#define RB_SCOPE_TEMPORAL SNAME("taau")

class TSRTemporalAdapter;

class TemporalView : public RenderBufferCustomDataRD {
public:
	RID camera, depth_source[2];
	Vector<RID> depth_layers[2];
	uint64_t cut = 0, last_frame = 0;
	TemporalUpscaler *adapter = nullptr;
	TSRTemporalAdapter *tsr = nullptr;
	Vector<RID> uniforms;
	bool previous_zero_motion[RendererSceneRender::MAX_RENDER_VIEWS] = {};
	bool reconstruct = false;
	bool native = false;
	ViewportPostFX::Upscaler active_upscaler = ViewportPostFX::AUTO;
	ViewportPostFX::Profile active_profile = ViewportPostFX::MOBILE;
	void configure(RenderSceneBuffersRD *) override { free_data(); }
	void free_data() override {
		if (adapter) {
			memdelete(adapter);
			adapter = nullptr;
			tsr = nullptr;
		}
		for (int i = 0; i < 2; ++i) {
			for (RID layer : depth_layers[i]) {
				if (RD::get_singleton()->texture_is_valid(layer)) {
					RD::get_singleton()->free_rid(layer);
				}
			}
			depth_layers[i].clear();
			depth_source[i] = RID();
		}
		for (RID buffer : uniforms) {
			RD::get_singleton()->free_rid(buffer);
		}
		uniforms.clear();
		reconstruct = false;
		native = false;
	}
	RID layer(RID base, uint32_t eye, uint32_t views) {
		if (views == 1) {
			return base;
		}
		int slot = depth_source[0] == base || depth_source[0].is_null() ? 0 : 1;
		if (depth_source[slot] != base) {
			for (RID layer : depth_layers[slot]) {
				if (RD::get_singleton()->texture_is_valid(layer)) {
					RD::get_singleton()->free_rid(layer);
				}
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

RID attachment(const Ref<RenderSceneBuffersRD> &rb, const StringName &name, RD::DataFormat format, Size2i size, uint32_t usage = raster_usage) {
	if (!rb->has_texture(RB_SCOPE_TEMPORAL, name)) {
		rb->create_texture(RB_SCOPE_TEMPORAL, name, format, usage, RD::TEXTURE_SAMPLES_1, size);
	}
	return rb->get_texture(RB_SCOPE_TEMPORAL, name);
}
// std140, shared by the raster TSR and compute SGSR2 paths.
struct ReconstructionUniforms {
	float reprojection[16], inverse_projection[16], previous_inverse_projection[16], camera[16];
	float target[2], inverse_target[2], jitter[2], previous_jitter[2];
	uint32_t reset, multiview, static_motion, has_normals;
	float sharpness, orthogonal, inv_internal_size[2];
	float render_size[2], prev_render_size[2];
};
static_assert(sizeof(ReconstructionUniforms) == 336);
struct TemporalPush {
	float reprojection[16];
	float target[2], inverse_target[2], jitter[2], near_z, far_z;
	uint32_t reset, ortho;
	float previous_jitter[2];
	uint32_t multiview, static_motion;
	uint32_t render_size_packed, prev_render_size_packed;
};
static_assert(sizeof(TemporalPush) <= 128);
} //namespace

namespace RendererRD {
class TemporalKernels {
public:
	enum Pass { CONVERT,
		CONVERT_SAVE_DEPTH,
		NATIVE_CONVERT,
		RESTORE_EXPOSURE,
		UPSCALE,
		TSR,
		TSR_ZERO_MOTION,
		PUBLISH,
		PUBLISH_DOF,
		PASS_COUNT };
	MobileTaauShaderRD shader;
	RID version;
	PipelineCacheRD pipelines[PASS_COUNT];
	MobileTaauTsrComputeShaderRD tsr_cs;
	RID tsr_cs_version;
	bool use_compute_tsr = false;
	HashMap<uint64_t, RID> tsr_cs_pipelines;
	RID get_tsr_cs_pipeline(uint32_t p_variant, uint32_t p_spec);
	bool can_compute_tsr(const RenderSceneBuffersRD &rb) const {
		const Size2i src = rb.get_effective_internal_size();
		const Size2i dst = rb.get_target_size();
		return use_compute_tsr && src.x > 0 && src.y > 0 && src.x <= dst.x && src.y <= dst.y;
	}
#ifdef METAL_MFXTEMPORAL_ENABLED
	MFXTemporalEffect metal_fx;
#endif
	bool force_fragment;
	TemporalKernels();
	~TemporalKernels();
	void draw(Pass mode, RID fb, RID set, const TemporalPush &push, Span<char> label, const Rect2i &p_region = Rect2i(), uint32_t p_spec = 0u) {
		RD *rd = RD::get_singleton();
		rd->draw_command_begin_label(label);
		auto list = rd->draw_list_begin(fb, RD::DRAW_IGNORE_COLOR_ALL, Vector<Color>(), 1.0f, 0, p_region);
		rd->draw_list_bind_render_pipeline(list, pipelines[mode].get_render_pipeline(RD::INVALID_ID, rd->framebuffer_get_format(fb), false, 0, p_spec));
		rd->draw_list_bind_uniform_set(list, set, 0);
		if (mode < TSR) {
			rd->draw_list_set_push_constant(list, &push, sizeof(push));
		}
		rd->draw_list_draw(list, false, 1, 3);
		rd->draw_list_end();
		rd->draw_command_end_label();
	}
};
} //namespace RendererRD
TemporalKernels::TemporalKernels() {
	force_fragment = OS::get_singleton()->get_environment("ANGE_POSTFX_FORCE_FS") == "1";
	RD *rd = RD::get_singleton();
	const String fp16_def = rd->has_feature(RD::SUPPORTS_HALF_FLOAT) ? "#define EXPLICIT_FP16\n" : "";
	shader.initialize({ "#define CONVERT", "#define CONVERT\n#define SAVE_DEPTH", "#define CONVERT\n#define NATIVE_CONVERT", "#define RESTORE_EXPOSURE", fp16_def, fp16_def + "#define TSR", fp16_def + "#define TSR\n#define TSR_ZERO_MOTION", "#define PUBLISH", "#define PUBLISH\n#define DIAPHRAGM" });
	version = shader.version_create();
	// Mali-G615 loses AFBC compression on STORAGE_BIT history planes and LDS compute TSR regresses vs raster.
	use_compute_tsr = rd->get_device_vendor_name() != "ARM" &&
			rd->texture_is_format_supported_for_usage(RD::DATA_FORMAT_R16G16B16A16_SFLOAT, tsr_storage_usage) &&
			rd->texture_is_format_supported_for_usage(RD::DATA_FORMAT_R16_SFLOAT, tsr_storage_usage) &&
			rd->texture_is_format_supported_for_usage(RD::DATA_FORMAT_R32_UINT, tsr_storage_usage);
	if (use_compute_tsr) {
		tsr_cs.initialize({ fp16_def + "#define TSR\n#define FUSE_DOF_COMPOSITE\n",
				fp16_def + "#define TSR\n#define TSR_ZERO_MOTION\n#define FUSE_DOF_COMPOSITE\n" });
		tsr_cs_version = tsr_cs.version_create();
	}
	constexpr int attachments[] = { 3, 4, 3, 1, 1, 3, 2, 1, 1 };
	static_assert(sizeof(attachments) / sizeof(attachments[0]) == PASS_COUNT);
	for (int i = 0; i < PASS_COUNT; ++i) {
		pipelines[i].setup(shader.version_get_shader(version, i), RD::RENDER_PRIMITIVE_TRIANGLES, {}, {}, {}, RD::PipelineColorBlendState::create_disabled(attachments[i]), 0);
	}
}
RID TemporalKernels::get_tsr_cs_pipeline(uint32_t p_variant, uint32_t p_spec) {
	const uint64_t key = (uint64_t(p_variant) << 32) | p_spec;
	if (const RID *cached = tsr_cs_pipelines.getptr(key)) {
		return *cached;
	}
	Vector<RD::PipelineSpecializationConstant> specs;
	if (p_spec & (1u << 6)) {
		for (uint32_t i = 0; i < 7; ++i) {
			RD::PipelineSpecializationConstant sc;
			sc.constant_id = i;
			sc.type = RD::PIPELINE_SPECIALIZATION_CONSTANT_TYPE_BOOL;
			sc.bool_value = (p_spec & (1u << i)) != 0;
			specs.push_back(sc);
		}
	}
	RID pipeline = RD::get_singleton()->compute_pipeline_create(tsr_cs.version_get_shader(tsr_cs_version, p_variant), specs);
	ERR_FAIL_COND_V(pipeline.is_null(), RID());
	tsr_cs_pipelines.insert(key, pipeline);
	return pipeline;
}

TemporalKernels::~TemporalKernels() {
	for (const KeyValue<uint64_t, RID> &entry : tsr_cs_pipelines) {
		RD::get_singleton()->free_rid(entry.value);
	}
	if (tsr_cs_version.is_valid()) {
		tsr_cs.version_free(tsr_cs_version);
	}
	for (auto &pipe : pipelines) {
		pipe.clear();
	}
	shader.version_free(version);
}
MobileTAAU::MobileTAAU() {
	kernels = memnew(TemporalKernels);
}
MobileTAAU::~MobileTAAU() {
	memdelete(kernels);
}

RID MobileTAAU::reactive_mask(const Ref<RenderSceneBuffersRD> &rb) {
	return attachment(rb, SNAME("reactive"), RD::DATA_FORMAT_R8G8_UNORM, rb->get_internal_size());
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
			rb->create_texture(RB_SCOPE_TEMPORAL, SNAME("coverage_msaa"), RD::DATA_FORMAT_R8G8_UNORM, RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT, rb->get_texture_samples());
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
namespace {
RD::Uniform sample(int binding, RID texture, bool linear = false) {
	RID sampler = MaterialStorage::get_singleton()->sampler_rd_get_default(linear ? RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR : RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
	return RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, binding, { sampler, texture });
}
TemporalPush temporal_push(RenderSceneBuffersRD &rb, const TemporalUpscaler::Frame &f) {
	TemporalPush push{};
	MaterialStorage::store_camera(f.reprojection, push.reprojection);
	for (int axis = 0; axis < 2; ++axis) {
		push.target[axis] = rb.get_target_size()[axis];
		push.inverse_target[axis] = 1.f / push.target[axis];
		push.jitter[axis] = f.jitter[axis];
		push.previous_jitter[axis] = f.previous_jitter_uv[axis];
	}
	push.near_z = f.near_z;
	push.far_z = f.far_z;
	push.reset = f.reset;
	push.ortho = f.orthogonal;
	push.multiview = rb.get_view_count() > 1;
	push.static_motion = f.static_motion;
	const Size2i eff = rb.get_effective_internal_size();
	const Size2i prev_eff = rb.get_prev_effective_internal_size();
	push.render_size_packed = (uint32_t(eff.y) << 16u) | (uint32_t(eff.x) & 0xffffu);
	push.prev_render_size_packed = (uint32_t(prev_eff.y) << 16u) | (uint32_t(prev_eff.x) & 0xffffu);
	return push;
}
class TSRTemporalAdapter final : public TemporalUpscaler {
	TemporalKernels &kernels;
	const uint32_t usage;
	uint32_t write_index = 0;
	const StringName history[2] = { SNAME("history_0"), SNAME("history_1") };
	const StringName motion[2] = { SNAME("prev_motion_0"), SNAME("prev_motion_1") };
	const StringName depth[2] = { SNAME("prev_depth_0"), SNAME("prev_depth_1") };

public:
	explicit TSRTemporalAdapter(TemporalKernels &p_kernels) :
			kernels(p_kernels), usage(kernels.use_compute_tsr ? tsr_storage_usage : raster_usage) {}
	bool configure(RenderSceneBuffersRD &rb, const Configuration &cfg) override {
		// Preserve all three FP16 components. Quantizing either depth or motion can
		// flip the disocclusion test. Separate motion so static frames only store depth.
		for (int i = 0; i < 2; ++i) {
			attachment(&rb, history[i], RD::DATA_FORMAT_R16G16B16A16_SFLOAT, cfg.target_size, usage);
			attachment(&rb, depth[i], RD::DATA_FORMAT_R16_SFLOAT, cfg.target_size, usage);
		}
		return true;
	}
	StringName resolve(RenderSceneBuffersRD &rb, const Frame &f) override {
		return resolve(rb, f, {});
	}
	StringName resolve(RenderSceneBuffersRD &rb, const Frame &f, const BokehDOF::DeferredComposite &dof) {
		if (f.eye == 0) {
			write_index ^= 1;
		}
		auto slice = [&](const StringName &name) { return rb.get_texture_slice(RB_SCOPE_TEMPORAL, name, f.eye, 0); };
		const bool static_velocity = rb.is_velocity_static_cleared() || f.static_motion;
		const bool zero_motion = f.camera_stationary && static_velocity;
		const Size2i dst = rb.get_target_size();
		if (!zero_motion) {
			// Allocate a motion plane only on its first write. A stationary view
			// can leave the second plane unallocated after the initial reset.
			attachment(&rb, motion[write_index], RD::DATA_FORMAT_R32_UINT, dst, usage);
		}
		// Reset and implicit-zero histories never fetch the placeholder.
		const StringName &prev_motion = motion[write_index ^ 1];
		RID motion_input = rb.has_texture(RB_SCOPE_TEMPORAL, prev_motion) ? slice(prev_motion) : TextureStorage::get_singleton()->texture_rd_get_default(TextureStorage::DEFAULT_RD_TEXTURE_2D_UINT);
		LocalVector<RD::Uniform> uniforms = {
			RD::Uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 0, f.reconstruction_uniforms),
			sample(1, f.color), sample(2, f.depth), sample(3, f.velocity), sample(4, f.reactive, true),
			sample(5, f.normal_roughness.is_valid() ? f.normal_roughness : f.color),
			sample(6, motion_input), sample(7, slice(history[write_index ^ 1]), true),
			sample(8, f.previous_exposure), sample(9, slice(depth[write_index ^ 1]))
		};
		// Bit 6 forces PipelineCacheRD to supply all lower bools, including false values.
		const uint32_t tsr_spec = uint32_t(rb.get_effective_internal_size() == dst) |
				(uint32_t(static_velocity) << 1) | (uint32_t(rb.is_reactive_mask_empty()) << 2) |
				(uint32_t(f.camera_stationary) << 3) | (uint32_t(f.normal_roughness.is_valid()) << 4) |
				(uint32_t(f.simple_persp) << 5) | (1u << 6);
		auto *sets = UniformSetCacheRD::get_singleton();
		RID out_color = slice(history[write_index]);
		RID out_depth = slice(depth[write_index]);
		const bool fuse_dof = dof.background.is_valid();
		// Without deferred DoF composite to fuse, raster TSR stays faster than LDS compute (~0.11 ms on Adreno 830).
		if (fuse_dof && kernels.can_compute_tsr(rb)) {
			const uint32_t variant = uint32_t(zero_motion);
			RID shader = kernels.tsr_cs.version_get_shader(kernels.tsr_cs_version, variant);
			RID pipeline = kernels.get_tsr_cs_pipeline(variant, tsr_spec);
			uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 10, out_color));
			uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 11, out_depth));
			if (!zero_motion) {
				uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 12, slice(motion[write_index])));
			}
			if (fuse_dof) {
				uniforms.push_back(sample(13, dof.background, true));
				uniforms.push_back(sample(14, dof.foreground, true));
				uniforms.push_back(sample(15, dof.coc));
			}
			RID set = sets->get_cache_vec(shader, 0, uniforms);
			RD *rd = RD::get_singleton();
			rd->draw_command_begin_label("TAAU v5 TSR Compute LDS");
			auto list = rd->compute_list_begin();
			rd->compute_list_bind_compute_pipeline(list, pipeline);
			rd->compute_list_bind_uniform_set(list, set, 0);
			if (fuse_dof) {
				const struct DofCompositePush {
					int32_t eff_half[2];
					float inv_bg_size[2];
				} push = { { dof.eff_half.x, dof.eff_half.y }, { float(dof.inv_bg_size.x), float(dof.inv_bg_size.y) } };
				static_assert(sizeof(push) == 16);
				rd->compute_list_set_push_constant(list, &push, sizeof(push));
			}
			rd->compute_list_dispatch(list, (dst.x + 15) / 16, (dst.y + 15) / 16, 1);
			rd->compute_list_end();
			rd->draw_command_end_label();
		} else {
			const auto pass = zero_motion ? TemporalKernels::TSR_ZERO_MOTION : TemporalKernels::TSR;
			RID shader = kernels.shader.version_get_shader(kernels.version, pass);
			auto *fbs = FramebufferCacheRD::get_singleton();
			RID fb = zero_motion ? fbs->get_cache(out_color, out_depth) : fbs->get_cache(out_color, out_depth, slice(motion[write_index]));
			kernels.draw(pass, fb, sets->get_cache_vec(shader, 0, uniforms), {}, "TAAU v5 TSR FP16", Rect2i(), tsr_spec);
		}
		return history[write_index];
	}
};
class FragmentTemporalAdapter final : public TemporalUpscaler {
	TemporalKernels &k;
	uint32_t write_index = 0;

public:
	explicit FragmentTemporalAdapter(TemporalKernels &p_k) : k(p_k) {}
	bool configure(RenderSceneBuffersRD &rb, const Configuration &cfg) override {
		for (auto n : { SNAME("history_0"), SNAME("history_1") }) {
			attachment(&rb, n, rb.get_base_data_format(), cfg.target_size);
		}
		for (auto n : { SNAME("motion"), SNAME("mean"), SNAME("sigma") }) {
			if (!rb.has_texture(RB_SCOPE_TEMPORAL, n)) {
				rb.create_transient_texture(RB_SCOPE_TEMPORAL, n, RenderSceneBuffersRD::TRANSIENT_GROUP_TAAU, RD::DATA_FORMAT_R16G16B16A16_SFLOAT, raster_usage, RD::TEXTURE_SAMPLES_1, cfg.internal_size);
			}
		}
		return true;
	}
	StringName resolve(RenderSceneBuffersRD &rb, const Frame &f) override {
		auto slice = [&](StringName n) { return rb.get_texture_slice(RB_SCOPE_TEMPORAL, n, f.eye, 0); };
		const StringName history[] = { SNAME("history_0"), SNAME("history_1") };
		if (f.eye == 0) {
			write_index ^= 1;
		}
		const StringName depth[] = { SNAME("depth_0"), SNAME("depth_1") };
		auto *fbs = FramebufferCacheRD::get_singleton();
		auto *sets = UniformSetCacheRD::get_singleton();
		RID old_z = f.history_depth;
		RID motion = slice(SNAME("motion")), mean = slice(SNAME("mean")), sigma = slice(SNAME("sigma"));
		auto mode = old_z.is_valid() ? TemporalKernels::CONVERT : TemporalKernels::CONVERT_SAVE_DEPTH;
		RID fb;
		if (old_z.is_null()) {
			for (auto name : depth) {
				attachment(&rb, name, RD::DATA_FORMAT_R32_SFLOAT, rb.get_internal_size());
			}
			old_z = slice(depth[write_index ^ 1]);
			fb = fbs->get_cache(motion, mean, sigma, slice(depth[write_index]));
		} else {
			fb = fbs->get_cache(motion, mean, sigma);
		}
		auto push = temporal_push(rb, f);
		const Rect2i convert_region = rb.is_dynamic_resolution_active() ? Rect2i(Point2i(), rb.get_effective_internal_size()) : Rect2i();
		RID shader = k.shader.version_get_shader(k.version, mode);
		k.draw(mode, fb, sets->get_cache(shader, 0, sample(0, f.color), sample(1, f.depth), sample(2, f.velocity), sample(3, old_z)), push, "TAAU FS Convert", convert_region);
		shader = k.shader.version_get_shader(k.version, TemporalKernels::UPSCALE);
		k.draw(TemporalKernels::UPSCALE, fbs->get_cache(slice(history[write_index])),
				sets->get_cache(shader, 0, sample(0, f.color, true), sample(1, motion), sample(2, mean), sample(3, sigma),
						sample(4, slice(history[write_index ^ 1]), true), sample(5, f.previous_exposure), sample(6, f.reactive, true)),
				push, "TAAU FS Upscale");
		return history[write_index];
	}
};
#ifdef METAL_MFXTEMPORAL_ENABLED
class MetalTemporalAdapter final : public TemporalUpscaler {
	TemporalKernels &k;
	Vector<MFXTemporalContext *> scalers;

public:
	explicit MetalTemporalAdapter(TemporalKernels &p_k) : k(p_k) {}
	~MetalTemporalAdapter() override {
		for (auto *scaler : scalers) {
			memdelete(scaler);
		}
	}
	bool configure(RenderSceneBuffersRD &rb, const Configuration &cfg) override {
		RD *rd = RD::get_singleton();
		double min_scale = double(rd->limit_get(RD::LIMIT_METALFX_TEMPORAL_SCALER_MIN_SCALE)) / 1000000.0;
		double max_scale = double(rd->limit_get(RD::LIMIT_METALFX_TEMPORAL_SCALER_MAX_SCALE)) / 1000000.0;
		Vector2 scale = Vector2(cfg.internal_size) / Vector2(cfg.target_size);
		if (MIN(scale.x, scale.y) < min_scale || MAX(scale.x, scale.y) > max_scale) {
			return false;
		}
		MFXTemporalEffect::CreateParams cp;
		cp.input_size = cfg.internal_size;
		cp.output_size = cfg.target_size;
		cp.input_format = RD::DATA_FORMAT_R16G16B16A16_SFLOAT;
		cp.depth_format = rd->texture_get_format(cfg.depth).format;
		cp.motion_format = RD::DATA_FORMAT_R16G16_SFLOAT;
		cp.output_format = RD::DATA_FORMAT_R16G16B16A16_SFLOAT;
		cp.reactive_format = RD::DATA_FORMAT_R8_UNORM;
		cp.motion_vector_scale = cfg.internal_size;
		cp.dynamic_resolution = true;
		for (uint32_t i = 0; i < cfg.views; ++i) {
			auto *ctx = k.metal_fx.create_context(cp);
			if (!ctx) {
				return false;
			}
			scalers.push_back(ctx);
		}
		attachment(&rb, SNAME("motion"), cp.motion_format, cfg.internal_size);
		attachment(&rb, SNAME("native_input"), cp.input_format, cfg.internal_size);
		attachment(&rb, SNAME("native_reactive"), RD::DATA_FORMAT_R8_UNORM, cfg.internal_size);
		attachment(&rb, SNAME("native_result"), cp.output_format, cfg.target_size);
		rb.create_texture(RB_SCOPE_TEMPORAL, SNAME("native_radiance"), cp.output_format, RD::TEXTURE_USAGE_STORAGE_BIT | raster_usage, RD::TEXTURE_SAMPLES_1, cfg.target_size);
		return true;
	}
	StringName resolve(RenderSceneBuffersRD &rb, const Frame &f) override {
		auto slice = [&](StringName n) { return rb.get_texture_slice(RB_SCOPE_TEMPORAL, n, f.eye, 0); };
		RID motion = slice(SNAME("motion")), radiance = slice(SNAME("native_input")), reactive_r8 = slice(SNAME("native_reactive"));
		// P is GPU-resident. Remove the exact shading multiplier here so MetalFX
		// can apply its R16 exposure once and track changes in its own history.
		MobileTAAU::convert_native_inputs(k, rb, f, motion, radiance, reactive_r8);
		MFXTemporalEffect::Params args;
		args.src = radiance;
		args.motion = motion;
		args.depth = f.depth;
		args.exposure = f.exposure;
		args.reactive = reactive_r8;
		args.dst = slice(SNAME("native_radiance"));
		args.jitter_offset = Vector2(f.jitter.x, -f.jitter.y);
		args.input_content_size = rb.get_effective_internal_size();
		args.reset = f.reset;
		RD::get_singleton()->draw_command_begin_label("MetalFX Temporal Encode");
		k.metal_fx.process(scalers[f.eye], args);
		RD::get_singleton()->draw_command_end_label();
		MobileTAAU::restore_native_exposure(k, rb, f, args.dst, slice(SNAME("native_result")));
		return SNAME("native_result");
	}
};
#endif
} // namespace

void MobileTAAU::convert_native_inputs(TemporalKernels &p_kernels, RenderSceneBuffersRD &rb, const TemporalUpscaler::Frame &f, RID p_motion, RID p_radiance, RID p_reactive_r8) {
	auto *fbs = FramebufferCacheRD::get_singleton();
	auto *sets = UniformSetCacheRD::get_singleton();
	const TemporalPush push = temporal_push(rb, f);
	const Rect2i region = rb.is_dynamic_resolution_active() ? Rect2i(Point2i(), rb.get_effective_internal_size()) : Rect2i();
	RID shader = p_kernels.shader.version_get_shader(p_kernels.version, TemporalKernels::NATIVE_CONVERT);
	p_kernels.draw(TemporalKernels::NATIVE_CONVERT, fbs->get_cache(p_motion, p_radiance, p_reactive_r8),
			sets->get_cache(shader, 0, sample(0, f.color), sample(1, f.depth), sample(2, f.velocity), sample(3, f.previous_exposure), sample(4, f.reactive)),
			push, "Temporal Native Input and Motion", region);
}

void MobileTAAU::restore_native_exposure(TemporalKernels &p_kernels, RenderSceneBuffersRD &rb, const TemporalUpscaler::Frame &f, RID p_src, RID p_dst) {
	auto *fbs = FramebufferCacheRD::get_singleton();
	auto *sets = UniformSetCacheRD::get_singleton();
	const TemporalPush push = temporal_push(rb, f);
	RID shader = p_kernels.shader.version_get_shader(p_kernels.version, TemporalKernels::RESTORE_EXPOSURE);
	p_kernels.draw(TemporalKernels::RESTORE_EXPOSURE, fbs->get_cache(p_dst),
			sets->get_cache(shader, 0, sample(0, p_src), sample(3, f.previous_exposure)), push, "Temporal Restore Scene Exposure");
}

namespace {
struct TemporalSelection {
	ViewportPostFX::Upscaler upscaler;
	ViewportPostFX::Profile profile;
	bool try_metalfx = false;
	bool reconstruct;

	TemporalSelection(const ViewportPostFX &fx, const TemporalKernels &kernels) {
		profile = fx.profile;
		upscaler = (fx.upscaler == ViewportPostFX::AUTO && profile == ViewportPostFX::AAA) ? PostFXTier::budget_for(fx.tier).auto_upscaler : fx.upscaler;
		reconstruct = profile == ViewportPostFX::AAA || fx.upscaler != ViewportPostFX::AUTO;
#ifdef METAL_MFXTEMPORAL_ENABLED
		try_metalfx = (fx.upscaler == ViewportPostFX::METALFX || (fx.upscaler == ViewportPostFX::AUTO && !kernels.force_fragment)) &&
				RD::get_singleton()->has_feature(RD::SUPPORTS_METALFX_TEMPORAL);
#endif
	}
	bool matches(const TemporalView &view) const {
		return view.active_upscaler == upscaler && view.active_profile == profile;
	}
	bool fallback_is_tsr() const {
		return reconstruct && upscaler != ViewportPostFX::ASR && upscaler != ViewportPostFX::SGSR2;
	}
};
} // namespace

bool MobileTAAU::will_fuse_dof_composite(const Ref<RenderSceneBuffersRD> &rb, const RenderSceneDataRD &scene, RID current_depth) const {
	if (rb.is_null() || !kernels->can_compute_tsr(*rb.ptr()) || rb->get_msaa_3d() != RSE::VIEWPORT_MSAA_DISABLED ||
			rb->get_base_data_format() != RD::DATA_FORMAT_R16G16B16A16_SFLOAT || rb->get_view_count() == 0 ||
			rb->get_view_count() != scene.view_count || scene.view_count > RendererSceneRender::MAX_RENDER_VIEWS ||
			(current_depth.is_null() && rb->get_depth_texture(0).is_null())) {
		return false;
	}
	const TemporalSelection selection(rb->get_postfx(), *kernels);
	if (rb->has_custom_data(RB_SCOPE_TEMPORAL)) {
		const auto *view = static_cast<TemporalView *>(rb->get_custom_data(RB_SCOPE_TEMPORAL).ptr());
		if (view->adapter && selection.matches(*view)) {
			return view->tsr != nullptr;
		}
	}
	// A new native adapter may still succeed. Only defer once its fallback is known.
	return !selection.try_metalfx && selection.upscaler != ViewportPostFX::FSR2 && selection.fallback_is_tsr();
}

void MobileTAAU::process(const Ref<RenderSceneBuffersRD> &rb, const RenderSceneDataRD &scene, RID current_depth, RID previous_depth, bool has_normal_roughness, double delta_time, const BokehDOF *p_deferred_dof) {
	const Size2i max_src = rb->get_internal_size();
	const Size2i src = rb->get_effective_internal_size();
	const Size2i prev_src = rb->get_prev_effective_internal_size();
	const Size2i dst = rb->get_target_size();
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
	const ViewportPostFX &fx = rb->get_postfx();
	const TemporalSelection selection(fx, *kernels);
	const bool sgsr2 = selection.upscaler == ViewportPostFX::SGSR2;
	const bool fsr2 = selection.upscaler == ViewportPostFX::FSR2;
	const bool asr = selection.upscaler == ViewportPostFX::ASR;
	if (view->adapter && !selection.matches(*view)) {
		view->free_data();
		rb->set_taau_output(StringName());
		// Free adapter-owned temporal textures so switching between raster TSR/FS and
		// compute SGSR2/FSR2/ASR at the same resolution recreates textures with matching usage/format.
		// Preserve reactive, coverage_msaa, and unity which are shared with main pass / histogram.
		for (const StringName &name : { SNAME("history_0"), SNAME("history_1"), SNAME("prev_motion_0"), SNAME("prev_motion_1"),
					 SNAME("prev_depth_0"), SNAME("prev_depth_1"),
					 SNAME("motion"), SNAME("motion_depth_0"), SNAME("motion_depth_1"), SNAME("mean"), SNAME("sigma"),
					 SNAME("depth_0"), SNAME("depth_1"), SNAME("resolved"), SNAME("ycocg"), SNAME("activation"),
					 SNAME("asr_ycocg"), SNAME("asr_motion"), SNAME("luma_depth_0"), SNAME("luma_depth_1"),
					 SNAME("native_input"), SNAME("native_reactive"), SNAME("native_result"), SNAME("native_radiance"),
					 SNAME("fsr2_radiance") }) {
			rb->clear_texture(RB_SCOPE_TEMPORAL, name);
		}
	}
	const bool transparent_bg = rb->get_render_target().is_valid() && TextureStorage::get_singleton()->render_target_get_transparent(rb->get_render_target());
	if (!view->adapter) {
		view->active_upscaler = selection.upscaler;
		view->active_profile = selection.profile;
		TemporalUpscaler::Configuration cfg{ max_src, dst, views, current_depth.is_valid() ? current_depth : rb->get_depth_texture(0) };
#ifdef METAL_MFXTEMPORAL_ENABLED
		if (selection.try_metalfx) {
			auto *native = memnew(MetalTemporalAdapter(*kernels));
			if (native->configure(*rb.ptr(), cfg)) {
				view->native = true;
				view->adapter = native;
			} else {
				memdelete(native);
			}
		}
#endif
		if (!view->adapter && fsr2) {
			auto *fsr2_adapter = memnew(FSR2TemporalUpscaler(*kernels));
			if (fsr2_adapter->configure(*rb.ptr(), cfg)) {
				view->native = true;
				view->adapter = fsr2_adapter;
			} else {
				memdelete(fsr2_adapter);
			}
		}
		if (!view->adapter) {
			view->reconstruct = selection.reconstruct;
			if (asr) {
				view->adapter = memnew(ASRTemporalUpscaler);
			} else if (sgsr2) {
				view->adapter = memnew(SGSR2TemporalUpscaler);
			} else if (selection.fallback_is_tsr()) {
				view->tsr = memnew(TSRTemporalAdapter(*kernels));
				view->adapter = view->tsr;
			} else {
				view->adapter = memnew(FragmentTemporalAdapter(*kernels));
			}
			if (!view->adapter->configure(*rb.ptr(), cfg)) {
				view->free_data();
				ERR_FAIL_MSG("Temporal reconstruction configuration failed.");
			}
			if (view->reconstruct) {
				if (transparent_bg) {
					attachment(rb, SNAME("resolved"), RD::DATA_FORMAT_R16G16B16A16_SFLOAT, dst);
				}
				for (uint32_t eye = 0; eye < views; ++eye) {
					view->uniforms.push_back(rd->uniform_buffer_create(sizeof(ReconstructionUniforms)));
				}
			}
		}
	}
	uint64_t frame = RSG::rasterizer->get_frame_number();
	static const bool trace = OS::get_singleton()->get_environment("ANGE_POSTFX_TRACE") == "1";
	if (trace) {
		print_line(vformat("PostFX resolve frame=%d backend=%s views=%d", frame, view->native ? (fsr2 ? "FSR2" : "MetalFX") : (asr ? "ASR" : (sgsr2 ? "SGSR2" : (view->reconstruct ? "TSR" : "FS"))), views));
	}
	bool reset = !rb->has_taau_output() || view->camera != scene.camera || view->cut != scene.cut_revision || view->last_frame + 1 != frame;
	view->last_frame = frame;
	view->camera = scene.camera;
	view->cut = scene.cut_revision;
	Projection correction;
	correction.set_depth_correction(scene.flip_y);
	StringName output_name;
	rb->begin_transient_group(RenderSceneBuffersRD::TRANSIENT_GROUP_TAAU);
	for (uint32_t eye = 0; eye < views; ++eye) {
		TemporalUpscaler::Frame f{};
		f.eye = eye;
		f.color = rb->get_internal_texture(eye);
		f.depth = current_depth.is_valid() ? view->layer(current_depth, eye, views) : rb->get_depth_texture(eye);
		f.history_depth = previous_depth.is_valid() ? view->layer(previous_depth, eye, views) : RID();
		f.velocity = rb->get_velocity_buffer(false, eye);
		f.reactive = rb->get_texture_slice(RB_SCOPE_TEMPORAL, SNAME("reactive"), eye, 0);
		f.exposure = view->native ? ExposureHistogram::native_exposure(rb, eye) : RID();
		f.previous_exposure = ExposureHistogram::previous_eye(rb, eye);
		f.jitter = scene.taa_jitter * Vector2(src) * 0.5f;
		f.previous_jitter_uv = scene.prev_taa_jitter * 0.5f;
		Projection prev = correction * scene.prev_view_projection[eye], curr = correction * scene.view_projection[eye];
		f.reprojection = prev * scene.prev_cam_transform.affine_inverse() * scene.cam_transform * curr.inverse();
		f.near_z = scene.prev_cam_projection.get_z_near();
		f.far_z = scene.prev_cam_projection.get_z_far();
		f.fovy = scene.cam_orthogonal ? 1.0f : (2.0f * Math::atan(1.0f / MAX(Math::abs(scene.view_projection[eye][1][1]), 1e-4f)));
		f.delta_time = delta_time > 1e-5 ? float(delta_time) : (1.0f / 60.0f);
		f.sharpness = fx.sharpness;
		f.reset = reset;
		f.orthogonal = scene.cam_orthogonal;
		f.static_motion = rb->get_msaa_3d() != RSE::VIEWPORT_MSAA_DISABLED && !rd->has_feature(RD::SUPPORTS_FRAMEBUFFER_DEPTH_RESOLVE);
		if (view->reconstruct) {
			f.projection = curr;
			f.previous_projection = reset ? curr : prev;
			if (has_normal_roughness) {
				f.normal_roughness = rb->get_texture_slice(SNAME("compact_geometry"), SNAME("normal_roughness"), eye, 0);
			}
			f.reconstruction_uniforms = view->uniforms[eye];
			ReconstructionUniforms u{};
			const Projection inv_curr = f.projection.inverse();
			const Projection inv_prev = f.previous_projection.inverse();
			MaterialStorage::store_camera(reset ? Projection() : f.reprojection, u.reprojection);
			MaterialStorage::store_camera(inv_curr, u.inverse_projection);
			MaterialStorage::store_camera(inv_prev, u.previous_inverse_projection);
			MaterialStorage::store_transform(scene.cam_transform, u.camera);
			auto is_simple_persp = [](const Projection &m) {
				return Math::abs(m.columns[0][1]) < 1e-7f && Math::abs(m.columns[0][2]) < 1e-7f && Math::abs(m.columns[0][3]) < 1e-7f &&
						Math::abs(m.columns[1][0]) < 1e-7f && Math::abs(m.columns[1][2]) < 1e-7f && Math::abs(m.columns[1][3]) < 1e-7f &&
						Math::abs(m.columns[2][0]) < 1e-7f && Math::abs(m.columns[2][1]) < 1e-7f;
			};
			auto proj_equal = [](const Projection &a, const Projection &b) {
				for (int c = 0; c < 4; ++c) {
					for (int r = 0; r < 4; ++r) {
						if (a.columns[c][r] != b.columns[c][r]) {
							return false;
						}
					}
				}
				return true;
			};
			f.simple_persp = !f.orthogonal && is_simple_persp(inv_curr) && is_simple_persp(inv_prev);
			f.camera_stationary = !reset && scene.cam_transform == scene.prev_cam_transform && proj_equal(curr, prev);
			for (int axis = 0; axis < 2; ++axis) {
				u.target[axis] = dst[axis];
				u.inverse_target[axis] = 1.0f / dst[axis];
				// Godot adds the projection offset to positions. The sampling jitter has opposite sign.
				u.jitter[axis] = -f.jitter[axis];
				u.previous_jitter[axis] = f.previous_jitter_uv[axis];
			}
			u.reset = reset;
			u.multiview = views > 1;
			u.static_motion = f.static_motion || (asr && rb->is_velocity_static_cleared());
			u.has_normals = (f.normal_roughness.is_valid() ? 1u : 0u) | (f.simple_persp ? 2u : 0u) |
					(f.camera_stationary ? 4u : 0u) | (!reset && view->previous_zero_motion[eye] ? 8u : 0u);
			// A moving frame can follow an implicit-zero history, or vice versa.
			view->previous_zero_motion[eye] = f.camera_stationary && (f.static_motion || rb->is_velocity_static_cleared());
			u.sharpness = fx.sharpness;
			u.orthogonal = f.orthogonal;
			u.inv_internal_size[0] = 1.0f / float(MAX(max_src.x, 1));
			u.inv_internal_size[1] = 1.0f / float(MAX(max_src.y, 1));
			u.render_size[0] = float(src.x);
			u.render_size[1] = float(src.y);
			u.prev_render_size[0] = float(prev_src.x);
			u.prev_render_size[1] = float(prev_src.y);
			rd->buffer_update(f.reconstruction_uniforms, 0, sizeof(u), &u);
		}
		BokehDOF::DeferredComposite dof;
		if (p_deferred_dof && view->tsr && p_deferred_dof->get_deferred_composite(eye, dof)) {
			output_name = view->tsr->resolve(*rb.ptr(), f, dof);
		} else {
			output_name = view->adapter->resolve(*rb.ptr(), f);
		}
		if (view->reconstruct && transparent_bg) {
			// History alpha is a count. Restore scene alpha in the separate presentation image for transparent viewports.
			if (!rb->has_texture(RB_SCOPE_TEMPORAL, SNAME("resolved"))) {
				attachment(rb, SNAME("resolved"), RD::DATA_FORMAT_R16G16B16A16_SFLOAT, dst);
			}
			RID history = rb->get_texture_slice(RB_SCOPE_TEMPORAL, output_name, eye, 0);
			output_name = SNAME("resolved");
			RID fb = FramebufferCacheRD::get_singleton()->get_cache(rb->get_texture_slice(RB_SCOPE_TEMPORAL, output_name, eye, 0));
			RID coc = rb->get_dof_coc(eye);
			auto pass = coc.is_valid() ? TemporalKernels::PUBLISH_DOF : TemporalKernels::PUBLISH;
			RID shader = kernels->shader.version_get_shader(kernels->version, pass);
			auto *sets = UniformSetCacheRD::get_singleton();
			RD::Uniform params(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 0, f.reconstruction_uniforms);
			RID set = coc.is_valid() ? sets->get_cache(shader, 0, params, sample(1, history), sample(2, f.color, true), sample(3, coc, true)) : sets->get_cache(shader, 0, params, sample(1, history), sample(2, f.color, true));
			kernels->draw(pass, fb, set, {}, "Temporal Publish RCAS");
		}
	}
	rb->set_taau_output(output_name);
	rb->set_taau_history_direct(view->reconstruct && !transparent_bg);
	if (trace) {
		rb->set_meta(SNAME("_ange_temporal_output"), rb->get_taau_output_texture());
		rb->set_meta(SNAME("_ange_temporal_reset"), reset);
	}
}
