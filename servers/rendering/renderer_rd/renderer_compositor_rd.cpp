/**************************************************************************/
/*  renderer_compositor_rd.cpp                                            */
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

#include "renderer_compositor_rd.h"

#include "core/config/engine.h"
#include "core/config/project_settings.h"
#include "core/io/dir_access.h"
#include "core/os/os.h"
#include "servers/display/display_server.h"
#include "servers/rendering/renderer_rd/ange_unified/render_ange_unified.h"
#include "servers/rendering/renderer_rd/deferred_shader_warmup.h"
#include "servers/rendering/renderer_rd/effects/stbn.gen.h"
#include "servers/rendering/renderer_rd/forward_clustered/render_forward_clustered.h"
#include "servers/rendering/renderer_rd/forward_mobile/render_forward_mobile.h"
#include "servers/rendering/rendering_server_types.h"

void RendererCompositorRD::blit_render_targets_to_screen(DisplayServerEnums::WindowID p_screen, const RenderingServerTypes::BlitToScreen *p_render_targets, int p_amount) {
	Error err = RD::get_singleton()->screen_prepare_for_drawing(p_screen);
	if (err != OK) {
		// Window is minimized and does not have valid swapchain, skip drawing without printing errors.
		return;
	}

	RID stbn = get_stbn_texture();
	const RD::FramebufferFormatID screen_fb_format = RD::get_singleton()->screen_get_framebuffer_format(p_screen);
	for (int i = 0; i < p_amount; i++) {
		BlitMode mode = p_render_targets[i].lens_distortion.apply ? BLIT_MODE_LENS : (p_render_targets[i].multi_view.use_layer ? BLIT_MODE_USE_LAYER : BLIT_MODE_NORMAL);
		_get_blit_pipeline(screen_fb_format, mode);
	}

	Size2 logical_screen_size(RD::get_singleton()->screen_get_width(p_screen), RD::get_singleton()->screen_get_height(p_screen));
	const int pre_rot_deg = -RD::get_singleton()->screen_get_pre_rotation_degrees(p_screen);
	if (pre_rot_deg % 180 != 0) {
		SWAP(logical_screen_size.width, logical_screen_size.height);
	}
	bool full_screen_overwrite = false;
	for (int i = 0; i < p_amount; i++) {
		if (!p_render_targets[i].lens_distortion.apply &&
				p_render_targets[i].dst_rect.position.x <= 0.0f &&
				p_render_targets[i].dst_rect.position.y <= 0.0f &&
				p_render_targets[i].dst_rect.position.x + p_render_targets[i].dst_rect.size.width >= logical_screen_size.width &&
				p_render_targets[i].dst_rect.position.y + p_render_targets[i].dst_rect.size.height >= logical_screen_size.height) {
			full_screen_overwrite = true;
			break;
		}
	}

	RD::DrawListID draw_list = full_screen_overwrite
			? RD::get_singleton()->draw_list_begin_for_screen_discard(p_screen)
			: RD::get_singleton()->draw_list_begin_for_screen(p_screen);
	ERR_FAIL_COND(draw_list == RD::INVALID_ID);

	const auto display = RD::get_singleton()->screen_get_output(p_screen);
	const RD::ColorSpace color_space = display.color_space;
	const float output_max_value = display.peak / MAX(display.paper_white, 1.f);
	const float reference_multiplier = _compute_reference_multiplier(color_space, display.paper_white, display.linear_unit_nits);

	const RID default_ui_tex = texture_storage->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_BLACK);
	for (int i = 0; i < p_amount; i++) {
		RID rd_texture = texture_storage->render_target_get_rd_texture(p_render_targets[i].render_target);
		ERR_CONTINUE(rd_texture.is_null());
		const bool has_ui_overlay = texture_storage->render_target_uses_hdr_ui_overlay(p_render_targets[i].render_target) &&
				texture_storage->render_target_is_ui_overlay_used(p_render_targets[i].render_target);
		RID ui_texture = has_ui_overlay ? texture_storage->render_target_get_rd_ui_overlay_texture(p_render_targets[i].render_target) : default_ui_tex;
		if (ui_texture.is_null()) {
			ui_texture = default_ui_tex;
		}

		HashMap<RID, BlitDescriptor>::Iterator it = render_target_descriptors.find(rd_texture);
		if (it == render_target_descriptors.end() || !RD::get_singleton()->uniform_set_is_valid(it->value.uniform_set) || it->value.ui_texture != ui_texture) {
			if (it != render_target_descriptors.end() && it->value.uniform_set.is_valid() && RD::get_singleton()->uniform_set_is_valid(it->value.uniform_set)) {
				RD::get_singleton()->free_rid(it->value.uniform_set);
			}
			Vector<RD::Uniform> uniforms;
			RD::Uniform u;
			u.uniform_type = RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE;
			u.binding = 0;
			u.append_id(blit.sampler);
			u.append_id(rd_texture);
			uniforms.push_back(u);
			uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 1, { blit.sampler, stbn }));
			uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 2, { blit.sampler, ui_texture }));
			RID uniform_set = RD::get_singleton()->uniform_set_create(uniforms, blit.shader.version_get_shader(blit.shader_version, BLIT_MODE_NORMAL), 0);

			it = render_target_descriptors.insert(rd_texture, BlitDescriptor{ uniform_set, ui_texture });
		}

		Size2 screen_size(RD::get_singleton()->screen_get_width(p_screen), RD::get_singleton()->screen_get_height(p_screen));
		BlitMode mode = p_render_targets[i].lens_distortion.apply ? BLIT_MODE_LENS : (p_render_targets[i].multi_view.use_layer ? BLIT_MODE_USE_LAYER : BLIT_MODE_NORMAL);

		RD::get_singleton()->draw_list_bind_render_pipeline(draw_list, _get_blit_pipeline(screen_fb_format, mode));
		RD::get_singleton()->draw_list_bind_index_array(draw_list, blit.array);
		RD::get_singleton()->draw_list_bind_uniform_set(draw_list, it->value.uniform_set, 0);

		// We need to invert the phone rotation.
		const int screen_rotation_degrees = -RD::get_singleton()->screen_get_pre_rotation_degrees(p_screen);
		float screen_rotation = Math::deg_to_rad((float)screen_rotation_degrees);

		blit.push_constant.rotation_cos = Math::cos(screen_rotation);
		blit.push_constant.rotation_sin = Math::sin(screen_rotation);
		// Swap width and height when the orientation is not the native one.
		if (screen_rotation_degrees % 180 != 0) {
			SWAP(screen_size.width, screen_size.height);
		}
		blit.push_constant.src_rect[0] = p_render_targets[i].src_rect.position.x;
		blit.push_constant.src_rect[1] = p_render_targets[i].src_rect.position.y;
		blit.push_constant.src_rect[2] = p_render_targets[i].src_rect.size.width;
		blit.push_constant.src_rect[3] = p_render_targets[i].src_rect.size.height;
		blit.push_constant.dst_rect[0] = p_render_targets[i].dst_rect.position.x / screen_size.width;
		blit.push_constant.dst_rect[1] = p_render_targets[i].dst_rect.position.y / screen_size.height;
		blit.push_constant.dst_rect[2] = p_render_targets[i].dst_rect.size.width / screen_size.width;
		blit.push_constant.dst_rect[3] = p_render_targets[i].dst_rect.size.height / screen_size.height;
		blit.push_constant.layer = p_render_targets[i].multi_view.layer;
		blit.push_constant.eye_center[0] = p_render_targets[i].lens_distortion.eye_center.x;
		blit.push_constant.eye_center[1] = p_render_targets[i].lens_distortion.eye_center.y;
		blit.push_constant.k1 = p_render_targets[i].lens_distortion.k1;
		blit.push_constant.k2 = p_render_targets[i].lens_distortion.k2;
		blit.push_constant.upscale = p_render_targets[i].lens_distortion.upscale;
		blit.push_constant.aspect_ratio = p_render_targets[i].lens_distortion.aspect_ratio;
		blit.push_constant.frame_index = frame;
		blit.push_constant.source_space = texture_storage->render_target_get_composition_space(p_render_targets[i].render_target);
		blit.push_constant.source_is_srgb = !texture_storage->render_target_is_using_hdr(p_render_targets[i].render_target);
		blit.push_constant.dither_levels = 0;
		if (texture_storage->render_target_is_using_debanding(p_render_targets[i].render_target)) {
			switch (display.format) {
				case RD::DATA_FORMAT_A2B10G10R10_UNORM_PACK32:
				case RD::DATA_FORMAT_A2R10G10B10_UNORM_PACK32:
					blit.push_constant.dither_levels = 1023;
					break;
				case RD::DATA_FORMAT_B8G8R8A8_UNORM:
				case RD::DATA_FORMAT_R8G8B8A8_UNORM:
				case RD::DATA_FORMAT_B8G8R8A8_SRGB:
				case RD::DATA_FORMAT_R8G8B8A8_SRGB:
					blit.push_constant.dither_levels = 255;
					break;
				default:
					break;
			}
			if (texture_storage->render_target_is_using_ign(p_render_targets[i].render_target)) {
				blit.push_constant.dither_levels = -blit.push_constant.dither_levels;
			}
		}
		blit.push_constant.target_color_space = color_space;
		blit.push_constant.reference_multiplier = reference_multiplier;
		blit.push_constant.output_max_value = output_max_value;
		const float display_pw = MAX(display.paper_white, 1.0f);
		const float ui_pw_req = texture_storage->render_target_get_ui_paper_white_nits(p_render_targets[i].render_target);
		const float eff_ui_pw = ui_pw_req > 1.0f ? ui_pw_req : display_pw;
		const float scrim_nits = texture_storage->render_target_get_hdr_ui_scrim_nits(p_render_targets[i].render_target);
		blit.push_constant.ui_paper_white_scale = eff_ui_pw / display_pw;
		blit.push_constant.hdr_ui_scrim_scale = scrim_nits > 1.0f ? (scrim_nits / display_pw) : 0.0f;
		blit.push_constant.use_ui_overlay = (has_ui_overlay && ui_texture != default_ui_tex) ? 1u : 0u;
		blit.push_constant.pad_ui = 0u;

		RD::get_singleton()->draw_list_set_push_constant(draw_list, &blit.push_constant, sizeof(BlitPushConstant));
		RD::get_singleton()->draw_list_draw(draw_list, true);
	}

	RD::get_singleton()->draw_list_end();
}

void RendererCompositorRD::begin_frame(double frame_step) {
	frame++;
	delta = frame_step;
	time += frame_step;

	double time_roll_over = GLOBAL_GET_CACHED(double, "rendering/limits/time/time_rollover_secs");
	time = Math::fmod(time, time_roll_over);

	canvas->set_time(time);
	scene->set_time(time, frame_step);
}

void RendererCompositorRD::end_frame(bool p_present) {
	RD::get_singleton()->swap_buffers(p_present);
	if (std::shared_ptr<RendererRD::DeferredShaderWarmup> warmup = RendererRD::DeferredShaderWarmup::acquire_singleton()) {
		warmup->on_frame_presented();
	}
}

void RendererCompositorRD::initialize() {
	{
		// Initialize blit with lazy groups so cold boot only compiles BLIT_MODE_NORMAL
		// (shared with BLIT_MODE_NORMAL_ALPHA) and defers XR multiview/lens variants.
		Vector<ShaderRD::VariantDefine> blit_modes;
		blit_modes.push_back(ShaderRD::VariantDefine(BLIT_MODE_NORMAL, "\n", true));
		blit_modes.push_back(ShaderRD::VariantDefine(BLIT_MODE_USE_LAYER, "\n#define USE_LAYER\n", false));
		blit_modes.push_back(ShaderRD::VariantDefine(BLIT_MODE_LENS, "\n#define USE_LAYER\n#define APPLY_LENS_DISTORTION\n", false));

		blit.shader.initialize(blit_modes);
		blit.shader_version = blit.shader.version_create();

		//create index array for copy shader
		Vector<uint8_t> pv;
		pv.resize(6 * 2);
		{
			uint8_t *w = pv.ptrw();
			uint16_t *p16 = (uint16_t *)w;
			p16[0] = 0;
			p16[1] = 1;
			p16[2] = 2;
			p16[3] = 0;
			p16[4] = 2;
			p16[5] = 3;
		}
		blit.index_buffer = RD::get_singleton()->index_buffer_create(6, RenderingDevice::INDEX_BUFFER_FORMAT_UINT16, pv);
		blit.array = RD::get_singleton()->index_array_create(blit.index_buffer, 0, 6);

		blit.sampler = RD::get_singleton()->sampler_create(RD::SamplerState());
	}
}

uint64_t RendererCompositorRD::frame = 1;

RID RendererCompositorRD::get_stbn_texture() {
	if (blit.stbn_texture.is_null()) {
		constexpr uint32_t SLICE_SIZE = 64;
		constexpr uint32_t SLICE_BYTES = SLICE_SIZE * SLICE_SIZE;
		const uint32_t layer_count = sizeof(stbn_atlas) / SLICE_BYTES;
		RD::TextureFormat tf;
		tf.texture_type = RD::TEXTURE_TYPE_2D_ARRAY;
		tf.format = RD::DATA_FORMAT_R8_UNORM;
		tf.width = SLICE_SIZE;
		tf.height = SLICE_SIZE;
		tf.array_layers = layer_count;
		tf.usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT;
		Vector<Vector<uint8_t>> layers;
		layers.resize(layer_count);
		for (uint32_t i = 0; i < layer_count; ++i) {
			Vector<uint8_t> slice;
			slice.resize(SLICE_BYTES);
			memcpy(slice.ptrw(), stbn_atlas + i * SLICE_BYTES, SLICE_BYTES);
			layers.write[i] = slice;
		}
		blit.stbn_texture = RD::get_singleton()->texture_create(tf, RD::TextureView(), layers);
	}
	return blit.stbn_texture;
}

void RendererCompositorRD::finalize() {
	if (std::shared_ptr<RendererRD::DeferredShaderWarmup> warmup = RendererRD::DeferredShaderWarmup::acquire_singleton()) {
		warmup->shutdown_and_wait();
	}
	texture_storage->_tex_blit_shader_free();
	memdelete(scene);
	memdelete(canvas);
	memdelete(fog);
	memdelete(particles_storage);
	memdelete(light_storage);
	memdelete(mesh_storage);
	memdelete(material_storage);
	memdelete(texture_storage);
	memdelete(utilities);

	//only need to erase these, the rest are erased by cascade
	blit.shader.version_free(blit.shader_version);
	RD::get_singleton()->free_rid(blit.index_buffer);
	RD::get_singleton()->free_rid(blit.sampler);
	if (blit.stbn_texture.is_valid()) {
		RD::get_singleton()->free_rid(blit.stbn_texture);
	}
}

RID RendererCompositorRD::_get_blit_pipeline(RenderingDevice::FramebufferFormatID p_format, BlitMode p_mode) {
	BlitPipelines &pipelines = blit.pipelines_by_format[p_format];
	if (pipelines.pipelines[p_mode].is_valid()) {
		return pipelines.pipelines[p_mode];
	}

	const int shader_variant = (p_mode == BLIT_MODE_NORMAL_ALPHA) ? BLIT_MODE_NORMAL : int(p_mode);
	if (!blit.shader.is_group_enabled(shader_variant)) {
		blit.shader.enable_group(shader_variant);
	}
	pipelines.pipelines[p_mode] = RD::get_singleton()->render_pipeline_create(
			blit.shader.version_get_shader(blit.shader_version, shader_variant),
			p_format,
			RD::INVALID_ID,
			RD::RENDER_PRIMITIVE_TRIANGLES,
			RD::PipelineRasterizationState(),
			RD::PipelineMultisampleState(),
			RD::PipelineDepthStencilState(),
			p_mode == BLIT_MODE_NORMAL_ALPHA ? RenderingDevice::PipelineColorBlendState::create_blend() : RenderingDevice::PipelineColorBlendState::create_disabled(),
			0);
	return pipelines.pipelines[p_mode];
}

float RendererCompositorRD::_compute_reference_multiplier(RD::ColorSpace p_color_space, const float p_reference_luminance, const float p_linear_luminance_scale) {
	switch (p_color_space) {
		case RD::COLOR_SPACE_REC2020_PQ:
			return p_reference_luminance / 10000.f;
		case RD::COLOR_SPACE_DISPLAY_P3_LINEAR:
		case RD::COLOR_SPACE_REC709_LINEAR:
			return p_reference_luminance / p_linear_luminance_scale;
		default:
			return 1.0f;
	}
}

void RendererCompositorRD::set_boot_image_with_stretch(const Ref<Image> &p_image, const Color &p_color, RSE::SplashStretchMode p_stretch_mode, bool p_use_filter) {
	if (p_image.is_null() || p_image->is_empty()) {
		return;
	}

	Error err = RD::get_singleton()->screen_prepare_for_drawing(DisplayServerEnums::MAIN_WINDOW_ID);
	if (err != OK) {
		// Window is minimized and does not have valid swapchain, skip drawing without printing errors.
		return;
	}

	RID stbn = get_stbn_texture();
	RID alpha_blit_pipeline = _get_blit_pipeline(RD::get_singleton()->screen_get_framebuffer_format(DisplayServerEnums::MAIN_WINDOW_ID), BLIT_MODE_NORMAL_ALPHA);

	RID texture = texture_storage->texture_allocate();
	texture_storage->texture_2d_initialize(texture, p_image);
	RID rd_texture = texture_storage->texture_get_rd_texture(texture, false);

	RD::SamplerState sampler_state;
	sampler_state.min_filter = p_use_filter ? RD::SAMPLER_FILTER_LINEAR : RD::SAMPLER_FILTER_NEAREST;
	sampler_state.mag_filter = p_use_filter ? RD::SAMPLER_FILTER_LINEAR : RD::SAMPLER_FILTER_NEAREST;
	sampler_state.max_lod = 0;
	RID sampler = RD::get_singleton()->sampler_create(sampler_state);

	RID uset;
	{
		Vector<RD::Uniform> uniforms;
		RD::Uniform u;
		u.uniform_type = RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE;
		u.binding = 0;
		u.append_id(sampler);
		u.append_id(rd_texture);
		uniforms.push_back(u);
		uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 1, { blit.sampler, stbn }));
		uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 2, { blit.sampler, texture_storage->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_BLACK) }));
		uset = RD::get_singleton()->uniform_set_create(uniforms, blit.shader.version_get_shader(blit.shader_version, BLIT_MODE_NORMAL), 0);
	}

	Size2 window_size = DisplayServer::get_singleton()->window_get_size();

	Rect2 screenrect = RenderingServerTypes::get_splash_stretched_screen_rect(p_image->get_size(), window_size, p_stretch_mode);
	screenrect.position /= window_size;
	screenrect.size /= window_size;

	const auto display = RD::get_singleton()->screen_get_output(DisplayServerEnums::MAIN_WINDOW_ID);
	const RD::ColorSpace color_space = display.color_space;
	const float output_max_value = display.peak / MAX(display.paper_white, 1.f);
	const float reference_multiplier = _compute_reference_multiplier(color_space, display.paper_white, display.linear_unit_nits);

	Color clear_color = p_color;
	if (color_space == RD::COLOR_SPACE_REC709_LINEAR || color_space == RD::COLOR_SPACE_DISPLAY_P3_LINEAR) {
		// draw_list_begin_for_screen requires linear-encoded Color when using an HDR buffer.
		clear_color = p_color.srgb_to_linear();

		clear_color.r *= reference_multiplier;
		clear_color.g *= reference_multiplier;
		clear_color.b *= reference_multiplier;
	}

	RD::DrawListID draw_list = RD::get_singleton()->draw_list_begin_for_screen(DisplayServerEnums::MAIN_WINDOW_ID, clear_color);

	RD::get_singleton()->draw_list_bind_render_pipeline(draw_list, alpha_blit_pipeline);
	RD::get_singleton()->draw_list_bind_index_array(draw_list, blit.array);
	RD::get_singleton()->draw_list_bind_uniform_set(draw_list, uset, 0);

	const int screen_rotation_degrees = -RD::get_singleton()->screen_get_pre_rotation_degrees(DisplayServerEnums::MAIN_WINDOW_ID);
	float screen_rotation = Math::deg_to_rad((float)screen_rotation_degrees);
	blit.push_constant.rotation_cos = Math::cos(screen_rotation);
	blit.push_constant.rotation_sin = Math::sin(screen_rotation);
	blit.push_constant.src_rect[0] = 0.0;
	blit.push_constant.src_rect[1] = 0.0;
	blit.push_constant.src_rect[2] = 1.0;
	blit.push_constant.src_rect[3] = 1.0;
	blit.push_constant.dst_rect[0] = screenrect.position.x;
	blit.push_constant.dst_rect[1] = screenrect.position.y;
	blit.push_constant.dst_rect[2] = screenrect.size.width;
	blit.push_constant.dst_rect[3] = screenrect.size.height;
	blit.push_constant.layer = 0;
	blit.push_constant.eye_center[0] = 0;
	blit.push_constant.eye_center[1] = 0;
	blit.push_constant.k1 = 0;
	blit.push_constant.k2 = 0;
	blit.push_constant.upscale = 1.0;
	blit.push_constant.aspect_ratio = 1.0;
	blit.push_constant.source_space = RD::COLOR_SPACE_REC709_NONLINEAR_SRGB;
	blit.push_constant.frame_index = frame;
	blit.push_constant.source_is_srgb = true;
	blit.push_constant.dither_levels = 0;
	blit.push_constant.target_color_space = color_space;
	blit.push_constant.reference_multiplier = reference_multiplier;
	blit.push_constant.output_max_value = output_max_value;
	blit.push_constant.ui_paper_white_scale = 1.0f;
	blit.push_constant.hdr_ui_scrim_scale = 0.0f;
	blit.push_constant.use_ui_overlay = 0u;
	blit.push_constant.pad_ui = 0u;

	RD::get_singleton()->draw_list_set_push_constant(draw_list, &blit.push_constant, sizeof(BlitPushConstant));
	RD::get_singleton()->draw_list_draw(draw_list, true);

	RD::get_singleton()->draw_list_end();

	RD::get_singleton()->swap_buffers(true);

	texture_storage->texture_free(texture);
	RD::get_singleton()->free_rid(sampler);
}

RendererCompositorRD *RendererCompositorRD::singleton = nullptr;

RendererCompositorRD::RendererCompositorRD() {
	uniform_set_cache = memnew(UniformSetCacheRD);
	framebuffer_cache = memnew(FramebufferCacheRD);

	bool shader_cache_enabled = GLOBAL_GET("rendering/shader_compiler/shader_cache/enabled");
	bool compress = GLOBAL_GET("rendering/shader_compiler/shader_cache/compress");
	bool use_zstd = GLOBAL_GET("rendering/shader_compiler/shader_cache/use_zstd_compression");
	bool strip_debug = GLOBAL_GET("rendering/shader_compiler/shader_cache/strip_debug");
	ShaderRD::set_shader_cache_save_compressed(compress);
	ShaderRD::set_shader_cache_save_compressed_zstd(use_zstd);
	ShaderRD::set_shader_cache_save_debug(!strip_debug);

	// Shader cache is forcefully enabled when running the editor.
	if (shader_cache_enabled || Engine::get_singleton()->is_editor_hint()) {
		// Attempt to create a folder for the shader cache that the user can write to. Shaders will only be attempted to be saved if this path exists.
		String shader_cache_user_dir = Engine::get_singleton()->get_shader_cache_path();
		if (shader_cache_user_dir.is_empty()) {
			String env_shader_cache_dir = OS::get_singleton()->get_environment("ANGE_SHADER_CACHE_DIR");
			if (!env_shader_cache_dir.is_empty()) {
				Ref<DirAccess> env_da = DirAccess::create_for_path(env_shader_cache_dir);
				if (env_da.is_valid()) {
					env_da->make_dir_recursive(env_shader_cache_dir);
				}
				shader_cache_user_dir = env_shader_cache_dir;
			} else {
#if defined(IOS_ENABLED) || defined(ANDROID_ENABLED)
				String os_cache_path = OS::get_singleton()->get_cache_path();
				if (!os_cache_path.is_empty()) {
					DirAccess::make_dir_recursive_absolute(os_cache_path);
					shader_cache_user_dir = os_cache_path;
				} else {
					shader_cache_user_dir = "user://";
				}
#else
				shader_cache_user_dir = "user://";
#endif
			}
		}

		Ref<DirAccess> user_da = DirAccess::open(shader_cache_user_dir);
		if (user_da.is_null()) {
			ERR_PRINT("Can't create shader cache folder, no shader caching will happen: " + shader_cache_user_dir);
		} else {
			Error err = user_da->change_dir("shader_cache");
			if (err != OK) {
				err = user_da->make_dir("shader_cache");
			}

			if (err != OK) {
				ERR_PRINT("Can't create shader cache folder, no shader caching will happen: " + shader_cache_user_dir);
			} else {
				shader_cache_user_dir = shader_cache_user_dir.path_join("shader_cache");
				ShaderRD::set_shader_cache_user_dir(shader_cache_user_dir);
				ShaderRD::prune_shader_cache_dir(shader_cache_user_dir, 128ull * 1024ull * 1024ull, true);
			}
		}

		// Check if a directory exists for the shader cache to pull shaders from as read-only. This is used on exported projects with baked shaders.
		String shader_cache_res_dir = OS::get_singleton()->get_environment("ANGE_AOT_SHADER_CACHE_RES_DIR");
		if (shader_cache_res_dir.is_empty()) {
			shader_cache_res_dir = "res://.godot/shader_cache";
		}
		Ref<DirAccess> res_da = DirAccess::open(shader_cache_res_dir);
		if (res_da.is_valid()) {
			ShaderRD::set_shader_cache_res_dir(shader_cache_res_dir);
		}
	}

	ERR_FAIL_COND_MSG(singleton != nullptr, "A RendererCompositorRD singleton already exists.");
	singleton = this;

	utilities = memnew(RendererRD::Utilities);
	texture_storage = memnew(RendererRD::TextureStorage);
	material_storage = memnew(RendererRD::MaterialStorage);
	mesh_storage = memnew(RendererRD::MeshStorage);
	light_storage = memnew(RendererRD::LightStorage);
	particles_storage = memnew(RendererRD::ParticlesStorage);
	fog = memnew(RendererRD::Fog);
	canvas = memnew(RendererCanvasRenderRD());
	texture_storage->_tex_blit_shader_initialize();

	String rendering_method = OS::get_singleton()->get_current_rendering_method();
	uint64_t textures_per_stage = RD::get_singleton()->limit_get(RD::LIMIT_MAX_TEXTURES_PER_SHADER_STAGE);

	if (rendering_method == "ange_unified") {
		scene = memnew(RendererSceneRenderImplementation::RenderAngeUnified());
	} else if (rendering_method == "mobile" || textures_per_stage < 48) {
		if (rendering_method == "forward_plus") {
			WARN_PRINT_ONCE("Platform supports less than 48 textures per stage which is less than required by the Clustered renderer. Defaulting to Mobile renderer.");
		}
		scene = memnew(RendererSceneRenderImplementation::RenderForwardMobile());
	} else if (rendering_method == "forward_plus") {
		scene = memnew(RendererSceneRenderImplementation::RenderForwardClustered());
	} else {
		// Fall back to our high end renderer.
		ERR_PRINT(vformat("Cannot instantiate RenderingDevice-based renderer with renderer type '%s'. Defaulting to Forward+ renderer.", rendering_method));
		scene = memnew(RendererSceneRenderImplementation::RenderForwardClustered());
	}

	scene->init();
}

RendererCompositorRD::~RendererCompositorRD() {
	RendererRD::DeferredShaderWarmup::destroy_singleton();
	singleton = nullptr;
	memdelete(uniform_set_cache);
	memdelete(framebuffer_cache);
	ShaderRD::set_shader_cache_user_dir(String());
	ShaderRD::set_shader_cache_res_dir(String());
}
