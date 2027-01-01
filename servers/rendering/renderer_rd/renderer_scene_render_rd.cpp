/**************************************************************************/
/*  renderer_scene_render_rd.cpp                                          */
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

#include "renderer_scene_render_rd.h"

#include "core/config/project_settings.h"
#include "core/extension/gdextension_scene_late_depth.h"
#include "core/io/image.h"
#include "servers/rendering/renderer_rd/effects/bilateral_grid.h"
#include "servers/rendering/renderer_rd/effects/combine_lut.h"
#include "servers/rendering/renderer_rd/effects/exposure_histogram.h"
#include "servers/rendering/renderer_rd/effects/lens_flare.h"
#include "servers/rendering/renderer_rd/effects/motion_blur.h"
#include "servers/rendering/renderer_rd/effects/postfx_tier.h"
#include "servers/rendering/renderer_rd/effects/separate_translucency.h"
#include "servers/rendering/renderer_rd/environment/aerial_perspective.h"
#include "servers/rendering/renderer_rd/environment/fog.h"
#include "servers/rendering/renderer_rd/environment/hemioct_cloud_cache.h"
#include "servers/rendering/renderer_rd/framebuffer_cache_rd.h"
#include "servers/rendering/renderer_rd/renderer_compositor_rd.h"
#include "servers/rendering/renderer_rd/shaders/decal_data_inc.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/light_data_inc.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/scene_data_inc.glsl.gen.h"
#include "servers/rendering/renderer_rd/storage_rd/particles_collision_scene_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/particles_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/render_data_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/texture_storage.h"
#include "servers/rendering/rendering_server_default.h"
#include "servers/rendering/rendering_server_enums.h"
#include "servers/rendering/shader_include_db.h"
#include "servers/rendering/storage/camera_attributes_storage.h"

void get_vogel_disk(float *r_kernel, int p_sample_count) {
	const float golden_angle = 2.4;

	for (int i = 0; i < p_sample_count; i++) {
		float r = Math::sqrt(float(i) + 0.5) / Math::sqrt(float(p_sample_count));
		float theta = float(i) * golden_angle;

		r_kernel[i * 4] = Math::cos(theta) * r;
		r_kernel[i * 4 + 1] = Math::sin(theta) * r;
	}
}

RID RendererSceneRenderRD::sky_allocate() {
	return sky.allocate_sky_rid();
}
void RendererSceneRenderRD::sky_initialize(RID p_rid) {
	sky.initialize_sky_rid(p_rid);
}

void RendererSceneRenderRD::sky_set_radiance_size(RID p_sky, int p_radiance_size) {
	sky.sky_set_radiance_size(p_sky, p_radiance_size);
}

void RendererSceneRenderRD::sky_set_mode(RID p_sky, RSE::SkyMode p_mode) {
	sky.sky_set_mode(p_sky, p_mode);
}

void RendererSceneRenderRD::sky_request_capture(RID p_sky, RID p_material, int64_t p_generation, const Vector3 &p_origin, double p_capture_time, const Color &p_fallback, RID p_environment) {
	sky.sky_request_capture(p_sky, p_material, p_generation, p_origin, p_capture_time, p_fallback, p_environment);
}
Dictionary RendererSceneRenderRD::sky_get_capture_status(RID p_sky) const {
	return sky.sky_get_capture_status(p_sky);
}
void RendererSceneRenderRD::sky_set_physical_source(RID p_sky, const Dictionary &p_source) {
	ERR_FAIL_NULL(sky.get_sky(p_sky));
	sky.physical_sky_view.set_source(p_sky, p_source);
}
Dictionary RendererSceneRenderRD::sky_get_physical_source_status(RID p_sky) const {
	return sky.physical_sky_view.get_status(p_sky);
}
Dictionary RendererSceneRenderRD::get_physical_sky_capabilities() const {
	return RendererRD::PhysicalSkyView::get_capabilities();
}
bool RendererSceneRenderRD::prepare_reflection_probe_sky(RID p_environment, RID p_probe, const Vector3 &p_origin) {
	return sky.physical_sky_view.prepare(p_environment.is_valid() ? environment_get_sky(p_environment) : RID(), p_probe, p_origin);
}
void RendererSceneRenderRD::finish_reflection_probe_sky(bool p_completed) {
	sky.physical_sky_view.finish(p_completed);
}
void RendererSceneRenderRD::sky_cancel_capture(RID p_sky) {
	sky.sky_cancel_capture(p_sky);
}

void RendererSceneRenderRD::sky_set_material(RID p_sky, RID p_material) {
	sky.sky_set_material(p_sky, p_material);
}

Ref<Image> RendererSceneRenderRD::sky_bake_panorama(RID p_sky, float p_energy, bool p_bake_irradiance, const Size2i &p_size) {
	return sky.sky_bake_panorama(p_sky, p_energy, p_bake_irradiance, p_size);
}

void RendererSceneRenderRD::environment_glow_set_use_bicubic_upscale(bool p_enable) {
	glow_bicubic_upscale = p_enable;
}

void RendererSceneRenderRD::environment_set_volumetric_fog_volume_size(int p_size, int p_depth) {
	volumetric_fog_size = p_size;
	volumetric_fog_depth = p_depth;
}

void RendererSceneRenderRD::environment_set_volumetric_fog_filter_active(bool p_enable) {
	volumetric_fog_filter_active = p_enable;
}

void RendererSceneRenderRD::environment_set_sdfgi_ray_count(RSE::EnvironmentSDFGIRayCount p_ray_count) {
	gi.sdfgi_ray_count = p_ray_count;
}

void RendererSceneRenderRD::environment_set_sdfgi_frames_to_converge(RSE::EnvironmentSDFGIFramesToConverge p_frames) {
	gi.sdfgi_frames_to_converge = p_frames;
}
void RendererSceneRenderRD::environment_set_sdfgi_frames_to_update_light(RSE::EnvironmentSDFGIFramesToUpdateLight p_update) {
	gi.sdfgi_frames_to_update_light = p_update;
}

Ref<Image> RendererSceneRenderRD::environment_bake_panorama(RID p_env, bool p_bake_irradiance, const Size2i &p_size) {
	ERR_FAIL_COND_V(p_env.is_null(), Ref<Image>());

	RSE::EnvironmentBG environment_background = environment_get_background(p_env);

	if (environment_background == RSE::ENV_BG_CAMERA_FEED || environment_background == RSE::ENV_BG_CANVAS || environment_background == RSE::ENV_BG_KEEP) {
		return Ref<Image>(); //nothing to bake
	}

	RSE::EnvironmentAmbientSource ambient_source = environment_get_ambient_source(p_env);

	bool use_ambient_light = false;
	bool use_octmap = false;
	if (ambient_source == RSE::ENV_AMBIENT_SOURCE_BG && (environment_background == RSE::ENV_BG_CLEAR_COLOR || environment_background == RSE::ENV_BG_COLOR)) {
		use_ambient_light = true;
	} else {
		use_octmap = (ambient_source == RSE::ENV_AMBIENT_SOURCE_BG && environment_background == RSE::ENV_BG_SKY) || ambient_source == RSE::ENV_AMBIENT_SOURCE_SKY;
		use_ambient_light = use_octmap || ambient_source == RSE::ENV_AMBIENT_SOURCE_COLOR;
	}
	use_octmap = use_octmap || (environment_background == RSE::ENV_BG_SKY && environment_get_sky(p_env).is_valid());

	Color ambient_color;
	float ambient_color_sky_mix = 0.0;
	if (use_ambient_light) {
		ambient_color_sky_mix = environment_get_ambient_sky_contribution(p_env);
		const float ambient_energy = environment_get_ambient_light_energy(p_env);
		ambient_color = environment_get_ambient_light(p_env);
		ambient_color = ambient_color.srgb_to_linear();
		ambient_color.r *= ambient_energy;
		ambient_color.g *= ambient_energy;
		ambient_color.b *= ambient_energy;
	}

	if (use_octmap) {
		Ref<Image> panorama = sky_bake_panorama(environment_get_sky(p_env), environment_get_bg_energy_multiplier(p_env), p_bake_irradiance, p_size);
		if (use_ambient_light && panorama.is_valid()) {
			for (int x = 0; x < p_size.width; x++) {
				for (int y = 0; y < p_size.height; y++) {
					panorama->set_pixel(x, y, ambient_color.lerp(panorama->get_pixel(x, y), ambient_color_sky_mix));
				}
			}
		}
		return panorama;
	} else {
		const float bg_energy_multiplier = environment_get_bg_energy_multiplier(p_env);
		Color panorama_color = ((environment_background == RSE::ENV_BG_CLEAR_COLOR) ? RSG::texture_storage->get_default_clear_color() : environment_get_bg_color(p_env));
		panorama_color = panorama_color.srgb_to_linear();
		panorama_color.r *= bg_energy_multiplier;
		panorama_color.g *= bg_energy_multiplier;
		panorama_color.b *= bg_energy_multiplier;

		if (use_ambient_light) {
			panorama_color = ambient_color.lerp(panorama_color, ambient_color_sky_mix);
		}

		Ref<Image> panorama = Image::create_empty(p_size.width, p_size.height, false, Image::FORMAT_RGBAF);
		panorama->fill(panorama_color);
		return panorama;
	}
}

/* REFLECTION PROBE */

RID RendererSceneRenderRD::reflection_probe_create_framebuffer(RID p_color, RID p_depth) {
	Vector<RID> fb;
	fb.push_back(p_color);
	fb.push_back(p_depth);
	return RD::get_singleton()->framebuffer_create(fb);
}

/* FOG VOLUME INSTANCE */

RID RendererSceneRenderRD::fog_volume_instance_create(RID p_fog_volume) {
	return RendererRD::Fog::get_singleton()->fog_volume_instance_create(p_fog_volume);
}

void RendererSceneRenderRD::fog_volume_instance_set_transform(RID p_fog_volume_instance, const Transform3D &p_transform) {
	RendererRD::Fog::get_singleton()->fog_volume_instance_set_transform(p_fog_volume_instance, p_transform);
}

void RendererSceneRenderRD::fog_volume_instance_set_active(RID p_fog_volume_instance, bool p_active) {
	RendererRD::Fog::get_singleton()->fog_volume_instance_set_active(p_fog_volume_instance, p_active);
}

RID RendererSceneRenderRD::fog_volume_instance_get_volume(RID p_fog_volume_instance) const {
	return RendererRD::Fog::get_singleton()->fog_volume_instance_get_volume(p_fog_volume_instance);
}

Vector3 RendererSceneRenderRD::fog_volume_instance_get_position(RID p_fog_volume_instance) const {
	return RendererRD::Fog::get_singleton()->fog_volume_instance_get_position(p_fog_volume_instance);
}

/* VOXEL GI */

RID RendererSceneRenderRD::voxel_gi_instance_create(RID p_base) {
	return gi.voxel_gi_instance_create(p_base);
}

void RendererSceneRenderRD::voxel_gi_instance_set_transform_to_data(RID p_probe, const Transform3D &p_xform) {
	if (!is_dynamic_gi_supported()) {
		return;
	}

	gi.voxel_gi_instance_set_transform_to_data(p_probe, p_xform);
}

bool RendererSceneRenderRD::voxel_gi_needs_update(RID p_probe) const {
	if (!is_dynamic_gi_supported()) {
		return false;
	}

	return gi.voxel_gi_needs_update(p_probe);
}

void RendererSceneRenderRD::voxel_gi_update(RID p_probe, bool p_update_light_instances, const Vector<RID> &p_light_instances, const PagedArray<RenderGeometryInstance *> &p_dynamic_objects) {
	if (!is_dynamic_gi_supported()) {
		return;
	}

	gi.voxel_gi_update(p_probe, p_update_light_instances, p_light_instances, p_dynamic_objects);
}

void RendererSceneRenderRD::_debug_sdfgi_probes(Ref<RenderSceneBuffersRD> p_render_buffers, RID p_framebuffer, const uint32_t p_view_count, const Projection *p_camera_with_transforms) {
	ERR_FAIL_COND(p_render_buffers.is_null());

	if (!p_render_buffers->has_custom_data(RB_SCOPE_SDFGI)) {
		return; //nothing to debug
	}

	Ref<RendererRD::GI::SDFGI> sdfgi = p_render_buffers->get_custom_data(RB_SCOPE_SDFGI);

	sdfgi->debug_probes(p_framebuffer, p_view_count, p_camera_with_transforms);
}

////////////////////////////////
Ref<RenderSceneBuffers> RendererSceneRenderRD::render_buffers_create() {
	Ref<RenderSceneBuffersRD> rb;
	rb.instantiate();

	rb->set_can_be_storage(_render_buffers_can_be_storage());
	rb->set_max_cluster_elements(max_cluster_elements);
	rb->set_preferred_data_format(_render_buffers_get_preferred_color_format());
	if (vrs) {
		rb->set_vrs(vrs);
	}

	setup_render_buffer_data(rb);

	return rb;
}

bool RendererSceneRenderRD::_compositor_effects_has_flag(const RenderDataRD *p_render_data, RSE::CompositorEffectFlags p_flag, RSE::CompositorEffectCallbackType p_callback_type) {
	RendererCompositorStorage *comp_storage = RendererCompositorStorage::get_singleton();

	if (p_render_data->compositor.is_null()) {
		return false;
	}

	if (p_render_data->reflection_probe.is_valid()) {
		return false;
	}

	ERR_FAIL_COND_V(!comp_storage->is_compositor(p_render_data->compositor), false);
	Vector<RID> re_rids = comp_storage->compositor_get_compositor_effects(p_render_data->compositor, p_callback_type, true);

	for (RID rid : re_rids) {
		if (comp_storage->compositor_effect_get_flag(rid, p_flag)) {
			return true;
		}
	}

	return false;
}

bool RendererSceneRenderRD::_has_compositor_effect(RSE::CompositorEffectCallbackType p_callback_type, const RenderDataRD *p_render_data) {
	RendererCompositorStorage *comp_storage = RendererCompositorStorage::get_singleton();

	if (p_render_data->compositor.is_null()) {
		return false;
	}

	if (p_render_data->reflection_probe.is_valid()) {
		return false;
	}

	ERR_FAIL_COND_V(!comp_storage->is_compositor(p_render_data->compositor), false);

	Vector<RID> effects = comp_storage->compositor_get_compositor_effects(p_render_data->compositor, p_callback_type, true);

	return effects.size() > 0;
}

void RendererSceneRenderRD::_process_compositor_effects(RSE::CompositorEffectCallbackType p_callback_type, const RenderDataRD *p_render_data) {
	RendererCompositorStorage *comp_storage = RendererCompositorStorage::get_singleton();

	if (p_render_data->compositor.is_null()) {
		return;
	}

	if (p_render_data->reflection_probe.is_valid()) {
		return;
	}

	ERR_FAIL_COND(!comp_storage->is_compositor(p_render_data->compositor));

	Vector<RID> re_rids = comp_storage->compositor_get_compositor_effects(p_render_data->compositor, p_callback_type, true);

	for (RID rid : re_rids) {
		Callable callback = comp_storage->compositor_effect_get_callback(rid);
		Array arr = { p_callback_type, p_render_data };
		callback.callv(arr);
	}
}

void RendererSceneRenderRD::_render_buffers_ensure_screen_texture(const RenderDataRD *p_render_data) {
	Ref<RenderSceneBuffersRD> rb = p_render_data->render_buffers;
	ERR_FAIL_COND(rb.is_null());

	if (!rb->has_internal_texture()) {
		// We're likely rendering reflection probes where we can't use our backbuffers.
		return;
	}

	bool can_use_storage = _render_buffers_can_be_storage();
	Size2i size = rb->get_internal_size();

	if (rb->can_reuse_blur_for_screen()) {
		rb->allocate_blur_textures();
	} else {
		rb->mark_back_color_used();
		if (!rb->has_texture(RB_SCOPE_BUFFERS, RB_TEX_BACK_COLOR)) {
			uint32_t usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_CAN_COPY_TO_BIT;
			usage_bits |= can_use_storage ? RD::TEXTURE_USAGE_STORAGE_BIT : RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT;
			// This needs to have mipmaps if any shader needs textureLod to work on screen_texture
			uint32_t mipmaps_required = Image::get_image_required_mipmaps(size.x, size.y, Image::FORMAT_RGBAH);
			rb->create_texture(RB_SCOPE_BUFFERS, RB_TEX_BACK_COLOR, rb->get_base_data_format(), usage_bits, RenderingDeviceCommons::TEXTURE_SAMPLES_1, { 0, 0 }, 0U, mipmaps_required);
		}
	}
}

void RendererSceneRenderRD::_render_buffers_copy_screen_texture(const RenderDataRD *p_render_data) {
	Ref<RenderSceneBuffersRD> rb = p_render_data->render_buffers;
	ERR_FAIL_COND(rb.is_null());

	if (!rb->has_internal_texture()) {
		// We're likely rendering reflection probes where we can't use our backbuffers.
		return;
	}

	RD::get_singleton()->draw_command_begin_label("Copy Screen Texture");

	const StringName texture_name = rb->can_reuse_blur_for_screen() ? RB_TEX_BLUR_0 : RB_TEX_BACK_COLOR;
	bool can_use_storage = _render_buffers_can_be_storage();
	Size2i size = rb->get_internal_size();

	for (uint32_t v = 0; v < rb->get_view_count(); v++) {
		RID texture = rb->get_internal_texture(v);
		int mipmaps = int(rb->get_texture_format(RB_SCOPE_BUFFERS, texture_name).mipmaps);
		RID dest = rb->get_texture_slice(RB_SCOPE_BUFFERS, texture_name, v, 0);

		if (can_use_storage) {
			copy_effects->copy_to_rect(texture, dest, Rect2i(0, 0, size.x, size.y));
		} else {
			RID fb = FramebufferCacheRD::get_singleton()->get_cache(dest);
			copy_effects->copy_to_fb_rect(texture, fb, Rect2i(0, 0, size.x, size.y));
		}

		for (int i = 1; i < mipmaps; i++) {
			RID source = dest;
			dest = rb->get_texture_slice(RB_SCOPE_BUFFERS, texture_name, v, i);
			Size2i msize = rb->get_texture_slice_size(RB_SCOPE_BUFFERS, texture_name, i);

			if (can_use_storage) {
				copy_effects->make_mipmap(source, dest, msize);
			} else {
				copy_effects->make_mipmap_raster(source, dest, msize);
			}
		}
	}

	RD::get_singleton()->draw_command_end_label();
}

void RendererSceneRenderRD::_render_buffers_ensure_depth_texture(const RenderDataRD *p_render_data) {
	Ref<RenderSceneBuffersRD> rb = p_render_data->render_buffers;
	ERR_FAIL_COND(rb.is_null());

	if (!rb->has_depth_texture()) {
		// We're likely rendering reflection probes where we can't use our backbuffers.
		return;
	}

	// Note, this only creates our back depth texture if we haven't already created it.
	rb->mark_back_depth_used();
	// Avoid setting STORAGE_BIT on mobile/raster-only renderers (where _render_buffers_can_be_storage()
	// is false) so Qualcomm Adreno UBWC / ARM AFBC lossless compression stays enabled on RB_TEX_BACK_DEPTH.
	// Include CAN_COPY_FROM_BIT (UBWC/AFBC-safe transfer source) so capture_particle_scene_depth_snapshot
	// can direct-copy RB_TEX_BACK_DEPTH without a redundant second raster copy pass.
	uint32_t usage_bits = BACK_DEPTH_RASTER_USAGE;
	if (_render_buffers_can_be_storage()) {
		usage_bits |= RD::TEXTURE_USAGE_STORAGE_BIT;
	}

#if defined(ANDROID_ENABLED) || defined(IOS_ENABLED)
	// Mobile TBDR (Adreno/Mali/Apple): allocate half-res RB_TEX_BACK_DEPTH when non-MSAA on
	// raster-only mobile renderers (matching RB_TEX_BACK_COLOR). All mobile depth_buffer readers
	// sample with normalized UV (SCREEN_UV / textureLod), while MSAA raster resolve uses
	// texelFetch(gl_FragCoord.xy) and therefore keeps full-res when MSAA is enabled.
	if (!_render_buffers_can_be_storage() && rb->get_msaa_3d() == RSE::VIEWPORT_MSAA_DISABLED) {
		const Size2i internal_size = rb->get_internal_size();
		const Size2i back_depth_size(MAX(1, internal_size.x / 2), MAX(1, internal_size.y / 2));
		rb->create_texture(RB_SCOPE_BUFFERS, RB_TEX_BACK_DEPTH, BACK_DEPTH_FORMAT, usage_bits, RD::TEXTURE_SAMPLES_1, back_depth_size, 0U, 1U);
		return;
	}
#endif

	rb->create_texture(RB_SCOPE_BUFFERS, RB_TEX_BACK_DEPTH, BACK_DEPTH_FORMAT, usage_bits, RD::TEXTURE_SAMPLES_1);
}

void RendererSceneRenderRD::_render_buffers_copy_depth_texture(const RenderDataRD *p_render_data, bool p_use_msaa, bool p_nearest_surface) {
	Ref<RenderSceneBuffersRD> rb = p_render_data->render_buffers;
	ERR_FAIL_COND(rb.is_null());

	if (!rb->has_depth_texture()) {
		// We're likely rendering reflection probes where we can't use our backbuffers.
		return;
	}
	rb->mark_back_depth_used();

	RD::get_singleton()->draw_command_begin_label("Copy Depth Texture");

	bool can_use_storage = _render_buffers_can_be_storage();
	Size2i size = rb->has_texture(RB_SCOPE_BUFFERS, RB_TEX_BACK_DEPTH)
			? rb->get_texture_slice_size(RB_SCOPE_BUFFERS, RB_TEX_BACK_DEPTH, 0)
			: rb->get_internal_size();
	if (size.x <= 0 || size.y <= 0) {
		size = rb->get_internal_size();
	}
	for (uint32_t v = 0; v < p_render_data->scene_data->view_count; v++) {
		RID depth_texture = rb->get_depth_texture(v);
		RID depth_back_texture = rb->get_texture_slice(RB_SCOPE_BUFFERS, RB_TEX_BACK_DEPTH, v, 0);

		if (can_use_storage) {
			copy_effects->copy_to_rect(depth_texture, depth_back_texture, Rect2i(0, 0, size.x, size.y));
		} else {
			RID depth_back_fb = FramebufferCacheRD::get_singleton()->get_cache(depth_back_texture);
			if (p_use_msaa) {
				static const int texture_multisamples[RSE::VIEWPORT_MSAA_MAX] = { 1, 2, 4, 8 };

				resolve_effects->resolve_depth_raster(rb->get_depth_msaa(v), depth_back_fb, texture_multisamples[rb->get_msaa_3d()], p_nearest_surface);
			} else {
				// Point-sampled nearest copy (p_bilinear_filtering=false) prevents depth averaging
				// across silhouettes and guarantees compatibility with D32F/D24S8 depth textures.
				copy_effects->copy_to_fb_rect(depth_texture, depth_back_fb, Rect2i(0, 0, size.x, size.y), false, false, false, false, RID(), false, false, false, false, Rect2(), 1.0f, false);
			}
		}
	}

	RD::get_singleton()->draw_command_end_label();
}

void RendererSceneRenderRD::resolve_flora_tiles(const Ref<RenderSceneBuffersRD> &rb, RenderDataRD *data, bool defer_fog, bool velocity) {
	const StringName scope = SNAME("flora_vis"), name = SNAME("compute_color");
	RID work = rb->has_texture(scope, name) ? rb->get_texture(scope, name) : rb->create_texture(scope, name, RD::DATA_FORMAT_R16G16B16A16_SFLOAT, RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_CAN_COPY_TO_BIT, RD::TEXTURE_SAMPLES_1, rb->get_internal_size(), 1);
	RD::get_singleton()->texture_clear(work, Color(0, 0, 0, 0), 0, 1, 0, 1);
	rb->get_flora_subpass_resolve_callback().call(int64_t(0), int64_t(0), int64_t(-1), data, defer_fog, velocity);
	copy_effects->composite_flora_tiles(work, rb->get_internal_texture(0));
}

static void bind_combined_look(const Ref<RenderSceneBuffersRD> &rb, RID env, const Projection &projection, RendererRD::ToneMapper::TonemapSettings &settings) {
	const Dictionary &state = RendererEnvironmentStorage::get_singleton()->environment_get_postfx_state(env);
	settings.combined_lut = RendererRD::CombineLUT::get(rb, settings.lut_size, settings.lut_all_graded);
	auto *textures = RendererRD::TextureStorage::get_singleton();
	const auto display = textures->render_target_get_output(rb->get_render_target());
	settings.display_space = display.color_space;
	settings.intermediate = textures->render_target_get_composition_space(rb->get_render_target()) != display.color_space;
	const bool aaa_lut = rb->get_postfx().profile == ViewportPostFX::AAA;
	settings.encoded_lut = !aaa_lut && (display.format == RD::DATA_FORMAT_MAX ? !textures->render_target_is_using_hdr(rb->get_render_target()) : !display.extended());
	settings.sharpen = state.get("sharpen_strength", 0);
	settings.lens_dirt = state.get("lens_dirt", false);
	settings.vignette = state.get("vignette", 0);
	settings.working_acescg = bool(state.get("working_acescg", false));
	settings.ray_scale = projection.is_orthogonal() ? Vector2() : Vector2(1.0f / projection[0][0], 1.0f / projection[1][1]);
	const bool high_precision = !settings.encoded_lut || display.color_space == RD::COLOR_SPACE_DISPLAY_P3_SRGB;
	settings.tetrahedral = aaa_lut || bool(state.get("high_precision", false)) || bool(state.get("tetrahedral", high_precision));
	if (settings.combined_lut.is_valid() && (state.has("grading") || state.has("volumes"))) {
		settings.use_1d_color_correction = false;
		settings.use_bcs = false;
		settings.use_color_correction = false;
		settings.color_correction_texture = textures->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_3D_WHITE);
	}
}

static RendererRD::ToneMapper::TonemapSettings::DebandingMode mobile_debanding_mode(RID p_target) {
	using Settings = RendererRD::ToneMapper::TonemapSettings;
	switch (RD::get_singleton()->texture_get_format(p_target).format) {
		case RD::DATA_FORMAT_R8G8B8A8_UNORM:
		case RD::DATA_FORMAT_B8G8R8A8_UNORM:
			return Settings::DEBANDING_MODE_8_BIT;
		case RD::DATA_FORMAT_A2B10G10R10_UNORM_PACK32:
		case RD::DATA_FORMAT_A2R10G10B10_UNORM_PACK32:
			return Settings::DEBANDING_MODE_10_BIT;
		default:
			return Settings::DEBANDING_MODE_DISABLED;
	}
}

void RendererSceneRenderRD::_render_buffers_post_process_and_tonemap(const RenderDataRD *p_render_data, bool p_use_msaa, bool p_motion_blur) {
	RendererRD::TextureStorage *texture_storage = RendererRD::TextureStorage::get_singleton();

	ERR_FAIL_NULL(p_render_data);

	Ref<RenderSceneBuffersRD> rb = p_render_data->render_buffers;
	ERR_FAIL_COND(rb.is_null());

	ERR_FAIL_COND_MSG(p_render_data->reflection_probe.is_valid(), "Post processes should not be applied on reflection probes.");

	// Glow, auto exposure and DoF (if enabled).

	Size2i target_size = rb->get_target_size();
	bool can_use_effects = target_size.x >= 8 && target_size.y >= 8; // FIXME I think this should check internal size, we do all our post processing at this size...
	can_use_effects &= _debug_draw_can_use_effects(debug_draw);
	bool can_use_storage = _render_buffers_can_be_storage();

	RSE::ViewportScaling3DMode scale_mode = rb->get_scaling_3d_mode();
	bool use_taau_output = rb->has_taau_output();
	bool use_upscaled_texture = rb->has_upscaled_texture() && (scale_mode == RSE::VIEWPORT_SCALING_3D_MODE_FSR2 || scale_mode == RSE::VIEWPORT_SCALING_3D_MODE_METALFX_TEMPORAL);
	SpatialUpscaler *spatial_upscaler = nullptr;
	if (can_use_effects && !use_taau_output) {
		if (scale_mode == RSE::VIEWPORT_SCALING_3D_MODE_FSR) {
			spatial_upscaler = fsr;
		} else if (scale_mode == RSE::VIEWPORT_SCALING_3D_MODE_METALFX_SPATIAL) {
#if METAL_ENABLED
			spatial_upscaler = mfx_spatial;
#endif
		}
	}

	bool use_fxaa = rb->get_screen_space_aa() == RSE::VIEWPORT_SCREEN_SPACE_AA_FXAA;
	bool use_smaa = smaa && rb->get_screen_space_aa() == RSE::VIEWPORT_SCREEN_SPACE_AA_SMAA;
	// If doing bilinear or nearest scaling + FXAA / SMAA, the framebuffer must be scaled in a framebuffer copy after AA is applied.
	bool using_scaling_pass = spatial_upscaler || (!use_taau_output && (use_fxaa || use_smaa) && (scale_mode == RSE::VIEWPORT_SCALING_3D_MODE_BILINEAR || scale_mode == RSE::VIEWPORT_SCALING_3D_MODE_NEAREST));

	RID render_target = rb->get_render_target();
	RID color_texture = use_taau_output ? rb->get_taau_output_texture() : (use_upscaled_texture ? rb->get_upscaled_texture() : rb->get_internal_texture());
	Size2i color_size = (use_taau_output || use_upscaled_texture) ? target_size : rb->get_effective_internal_size();

	if (use_taau_output) {
		RENDER_TIMESTAMP("PostFX: Post Optics");
	}
	// Switch to TRANSIENT_GROUP_POST_OPTICS (disjoint from DoF & TAAU scratch groups)
	// before MotionBlur, Glow, and Cinema Optics write into aliased transient memory.
	rb->begin_transient_group(RenderSceneBuffersRD::TRANSIENT_GROUP_POST_OPTICS);

	const bool metering = exposure_histogram && RendererRD::ExposureHistogram::display_texture(rb).is_valid();
	const bool optical_effects = can_use_effects || (!can_use_storage && _debug_draw_can_use_effects(debug_draw));
	const bool bloom = optical_effects && p_render_data->environment.is_valid() && environment_get_glow_enabled(p_render_data->environment);
	const auto &optics = RendererEnvironmentStorage::get_singleton()->environment_get_postfx_state(p_render_data->environment);
	const bool local = optical_effects && bilateral_grid && bool(optics.get("local", false));
	const bool taau_history_direct = use_taau_output && rb->is_taau_history_direct();
	RendererEnvironmentStorage::MotionBlurSettings mb_settings;
	bool zero_motion = false;
	if (p_motion_blur) {
		if (!motion_blur) {
			motion_blur = memnew(RendererRD::MotionBlur);
		}
		mb_settings = RendererEnvironmentStorage::get_singleton()->environment_get_motion_blur_settings(p_render_data->environment);
		const auto tier_budget = RendererRD::PostFXTier::budget_for(rb->get_postfx().tier);
		zero_motion = motion_blur->prepare_zero_motion(rb, *p_render_data->scene_data, mb_settings, color_size, tier_budget.mb_half_res_velocity);
	}
	const bool force_opaque_alpha = taau_history_direct || (p_motion_blur && !p_render_data->transparent_bg);

	// Preserve the post-gather input to exposure, glow and neighborhood filters when
	// bypassing. Only defer translucency to mobile tonemap if no earlier reader needs it.
	const bool sep_trans_active = rb->has_separate_translucency() && rb->get_sep_trans_rect().has_area();
	// Temporal reconstruction already sanitizes HDR. For raw scene color,
	// tonemap can take over gather's finite clamp only on a direct pixel read.
	const bool raw_color = !use_taau_output;
	const bool needs_color_resolve = zero_motion && (raw_color || sep_trans_active) && !can_use_storage &&
			(metering || local || bloom || (can_use_effects && RSG::camera_attributes->camera_attributes_uses_auto_exposure(p_render_data->camera_attributes)) ||
					use_fxaa || color_size != target_size || (raw_color && (rb->is_dynamic_resolution_active() || use_upscaled_texture)) ||
					(taau_history_direct && rb->get_postfx().sharpness > 0.0f) || float(optics.get("sharpen_strength", 0)) > 0.0f ||
					float(optics.get("halation", 0)) > 0.0f || float(optics.get("lens_flare_intensity", 0)) > 0.0f ||
					float(optics.get("lens_distortion", 0)) != 0.0f || float(optics.get("lens_chromatic_aberration", 0)) != 0.0f);
	const bool bypass_motion_blur = zero_motion && !needs_color_resolve;
	const bool run_motion_blur = p_motion_blur && !bypass_motion_blur;
	const bool fuse_sep_trans_mb = sep_trans_active && run_motion_blur;
	const bool fuse_sep_trans_tonemap = sep_trans_active && !run_motion_blur && !can_use_storage;
	bool composited_sep_trans = false;
	if (sep_trans_active && !fuse_sep_trans_mb && !fuse_sep_trans_tonemap) {
		if (!separate_translucency) {
			separate_translucency = memnew(RendererRD::SeparateTranslucency);
		}
		RID depth = (p_use_msaa && !RD::get_singleton()->has_feature(RD::SUPPORTS_FRAMEBUFFER_DEPTH_RESOLVE))
				? rb->get_texture(RB_SCOPE_BUFFERS, RB_TEX_BACK_DEPTH)
				: rb->get_depth_texture();
		RENDER_TIMESTAMP("PostFX: SepTrans Composite");
		color_texture = separate_translucency->composite(rb, *p_render_data->scene_data, color_texture, color_size, depth);
		composited_sep_trans = true;
	} else if (rb->has_texture(SNAME("separate_translucency"), SNAME("composited"))) {
		rb->clear_texture(SNAME("separate_translucency"), SNAME("composited"));
	}

	if (run_motion_blur) {
		if (!zero_motion) {
			RENDER_TIMESTAMP("PostFX: Motion Blur");
		}
		const bool curved_mb = bool(optics.get("motion_blur_curved", false));
		color_texture = motion_blur->process(rb, *p_render_data->scene_data, mb_settings, time_step, curved_mb, fuse_sep_trans_mb, force_opaque_alpha, zero_motion);
	}

	auto get_color_slice = [&](uint32_t p_view) {
		if (rb->get_view_count() == 1) {
			return color_texture;
		}
		if (run_motion_blur) {
			return RendererRD::MotionBlur::output_slice(rb, p_view);
		}
		if (composited_sep_trans) {
			return RendererRD::SeparateTranslucency::output_slice(rb, p_view);
		}
		if (use_taau_output) {
			return rb->get_taau_output_texture(p_view);
		}
		return use_upscaled_texture ? rb->get_upscaled_texture(p_view) : rb->get_internal_texture(p_view);
	};

	bool dest_is_msaa_2d = rb->get_view_count() == 1 && texture_storage->render_target_get_msaa(render_target) != RSE::VIEWPORT_MSAA_DISABLED;

	bool using_dof = RSG::camera_attributes->camera_attributes_uses_dof(p_render_data->camera_attributes);

	if (using_dof && p_render_data->transparent_bg) {
		WARN_PRINT_ONCE("Depth of field is not supported in viewports with a transparent background. Disabling DoF in transparent viewport.");
		using_dof = false;
	}

	RendererRD::ToneMapper::TonemapSettings::DebandingMode final_dither = RendererRD::ToneMapper::TonemapSettings::DEBANDING_MODE_DISABLED;
	if (!can_use_storage && rb->get_use_debanding()) {
		RID target = dest_is_msaa_2d ? texture_storage->render_target_get_rd_texture_msaa(render_target) : texture_storage->render_target_get_rd_texture(render_target);
		final_dither = mobile_debanding_mode(target);
	}

	if (can_use_storage && can_use_effects && using_dof) {
		RENDER_TIMESTAMP("Depth of Field");
		RD::get_singleton()->draw_command_begin_label("DOF");

		rb->allocate_blur_textures();

		RendererRD::BokehDOF::BokehBuffers buffers;

		// Textures we use
		buffers.base_texture_size = color_size;
		buffers.secondary_texture = rb->get_texture_slice(RB_SCOPE_BUFFERS, RB_TEX_BLUR_0, 0, 0);
		buffers.half_texture[0] = rb->get_texture_slice(RB_SCOPE_BUFFERS, RB_TEX_BLUR_1, 0, 0);
		buffers.half_texture[1] = rb->get_texture_slice(RB_SCOPE_BUFFERS, RB_TEX_BLUR_0, 0, 1);

		for (uint32_t i = 0; i < rb->get_view_count(); i++) {
			buffers.base_texture = get_color_slice(i);
			buffers.depth_texture = rb->get_depth_texture(i);

			// In stereo p_render_data->z_near and p_render_data->z_far can be offset for our combined frustum.
			float z_near = p_render_data->scene_data->view_projection[i].get_z_near();
			float z_far = p_render_data->scene_data->view_projection[i].get_z_far();
			bokeh_dof->bokeh_dof_compute(buffers, p_render_data->camera_attributes, z_near, z_far, p_render_data->scene_data->cam_orthogonal);
		};
		RD::get_singleton()->draw_command_end_label();
	}

	const bool physical = bloom && !can_use_storage && bool(optics.get("physical", false));
	RID grids[2];
	const Size2i analysis_size((color_size.x + 3) / 4, (color_size.y + 3) / 4);
	float auto_exposure_scale = 1.0;

	if (!metering && can_use_effects && RSG::camera_attributes->camera_attributes_uses_auto_exposure(p_render_data->camera_attributes)) {
		RENDER_TIMESTAMP("Auto exposure");

		RD::get_singleton()->draw_command_begin_label("Auto Exposure");

		// Keep the same reconstruction and metering extent across motion transitions.
		const Size2i meter_size = p_motion_blur ? color_size : rb->get_effective_internal_size();
		Ref<RendererRD::Luminance::LuminanceBuffers> luminance_buffers = luminance->get_luminance_buffers(rb);

		uint64_t auto_exposure_version = RSG::camera_attributes->camera_attributes_get_auto_exposure_version(p_render_data->camera_attributes);
		bool set_immediate = auto_exposure_version != rb->get_auto_exposure_version();
		rb->set_auto_exposure_version(auto_exposure_version);

		double step = RSG::camera_attributes->camera_attributes_get_auto_exposure_adjust_speed(p_render_data->camera_attributes) * time_step;
		float auto_exposure_min_sensitivity = RSG::camera_attributes->camera_attributes_get_auto_exposure_min_sensitivity(p_render_data->camera_attributes);
		float auto_exposure_max_sensitivity = RSG::camera_attributes->camera_attributes_get_auto_exposure_max_sensitivity(p_render_data->camera_attributes);
		// The shared meter samples a sampler2D, including on stereo targets.
		const RID meter_color = p_motion_blur ? get_color_slice(0) : rb->get_internal_texture(0);
		luminance->luminance_reduction(meter_color, meter_size, luminance_buffers, auto_exposure_min_sensitivity, auto_exposure_max_sensitivity, step, set_immediate);

		// Swap final reduce with prev luminance.

		auto_exposure_scale = RSG::camera_attributes->camera_attributes_get_auto_exposure_scale(p_render_data->camera_attributes);

		RenderingServerDefault::redraw_request(); // Redraw all the time if auto exposure rendering is on.
		RD::get_singleton()->draw_command_end_label();
	}

	int glow_mipmaps = 0;
	if (bloom) {
		RENDER_TIMESTAMP("Glow");

		Vector<float> glow_levels = environment_get_glow_levels(p_render_data->environment);

		int max_glow_index = -1;
		for (int i = 0; i < RSE::MAX_GLOW_LEVELS; i++) {
			if (glow_levels[i] > 0.01) {
				max_glow_index = MAX(max_glow_index, i);
			}
		}

		if (can_use_storage) {
			rb->allocate_blur_textures();
			glow_mipmaps = rb->get_texture_format(RB_SCOPE_BUFFERS, RB_TEX_BLUR_1).mipmaps;
		} else {
			const RendererRD::PostFXTierBudget glow_tier = RendererRD::PostFXTier::budget_for(rb->get_postfx().tier);
			glow_mipmaps = rb->allocate_glow_textures(color_size, physical ? glow_tier.glow_max_octaves : 6, physical);
			for (int i = glow_mipmaps; i < glow_levels.size(); ++i) {
				glow_levels.write[glow_mipmaps - 1] += glow_levels[i];
			}
			max_glow_index = glow_mipmaps - 1;
			if (physical) {
				float total = 0, radius_weight = 1;
				const float strength = environment_get_glow_strength(p_render_data->environment);
				for (int i = 0; i < glow_mipmaps; ++i) {
					// Energy-conserving dual-lobe Airy PSF: core exponential decay + broad atmospheric veil on coarse octaves.
					const float broad_veil = (i >= 3) ? (0.035f * Math::pow(1.25f, float(i - 3))) : 0.0f;
					glow_levels.write[i] *= (radius_weight + broad_veil);
					radius_weight *= strength;
					total += glow_levels[i];
				}
				for (int i = 0; i < glow_mipmaps; ++i) {
					glow_levels.write[i] = total > 0 ? glow_levels[i] / total : 0;
				}
			}
		}
		max_glow_index = MIN(max_glow_index, glow_mipmaps - 1);

		float luminance_multiplier = rb->get_luminance_multiplier();
		if (can_use_storage) {
			RD::get_singleton()->draw_command_begin_label("Gaussian Glow");
			RID luminance_texture;
			if (RSG::camera_attributes->camera_attributes_uses_auto_exposure(p_render_data->camera_attributes)) {
				luminance_texture = luminance->get_current_luminance_buffer(rb); // this will return and empty RID if we don't have an auto exposure buffer
			}
			for (uint32_t l = 0; l < rb->get_view_count(); l++) {
				Size2i vp_size = rb->get_texture_slice_size(RB_SCOPE_BUFFERS, RB_TEX_BLUR_1, 0);
				RID source = rb->get_internal_texture(l);
				RID dest = rb->get_texture_slice(RB_SCOPE_BUFFERS, RB_TEX_BLUR_1, l, 0);
				copy_effects->gaussian_glow(source, dest, vp_size, environment_get_glow_strength(p_render_data->environment), true, environment_get_glow_hdr_luminance_cap(p_render_data->environment), environment_get_exposure(p_render_data->environment), environment_get_glow_bloom(p_render_data->environment), environment_get_glow_hdr_bleed_threshold(p_render_data->environment), environment_get_glow_hdr_bleed_scale(p_render_data->environment), luminance_texture, auto_exposure_scale);

				for (int i = 1; i < (max_glow_index + 1); i++) {
					source = dest;
					vp_size = rb->get_texture_slice_size(RB_SCOPE_BUFFERS, RB_TEX_BLUR_1, i);
					dest = rb->get_texture_slice(RB_SCOPE_BUFFERS, RB_TEX_BLUR_1, l, i);
					copy_effects->gaussian_glow(source, dest, vp_size, environment_get_glow_strength(p_render_data->environment));
				}
			}
			RD::get_singleton()->draw_command_end_label();
		} else {
			// For the mobile renderer we blur down and up the mip chain. Which works out to (2*level-1) passes. This
			// allows us to gather our levels at low resolutions and ultimately save a lot of texture read bandwidth.
			// The tradeoff is that we need to use single-pass blur to minimize the number of render passes.

			RID source;
			RID dest;

			for (uint32_t l = 0; l < rb->get_view_count(); l++) {
				RD::get_singleton()->draw_command_begin_label("Gaussian Glow downsample");

				Size2i source_size = color_size;

				source = get_color_slice(l);
				dest = rb->get_texture_slice(RB_SCOPE_GLOW, RB_TEX_GLOW_DOWN, l, 0);

				RID mean;
				if (physical) {
					if (!rb->has_texture(RB_SCOPE_GLOW, SNAME("source_mean"))) {
						const uint32_t mean_usage = RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT;
						const RD::DataFormat mean_format = RD::get_singleton()->texture_is_format_supported_for_usage(RD::DATA_FORMAT_A2B10G10R10_UNORM_PACK32, mean_usage) ? RD::DATA_FORMAT_A2B10G10R10_UNORM_PACK32 : RD::DATA_FORMAT_R16G16B16A16_SFLOAT;
						rb->create_texture(RB_SCOPE_GLOW, SNAME("source_mean"), mean_format, mean_usage, RD::TEXTURE_SAMPLES_1, analysis_size);
					}
					mean = rb->get_texture_slice(RB_SCOPE_GLOW, SNAME("source_mean"), l, 0);
				}
				const bool working_acescg = bool(optics.get("working_acescg", false));
				float glow_shutter_mult = 1.0f;
				if (p_motion_blur && bool(optics.get("motion_blur_shutter_exposure_link", false))) {
					if (mb_settings.enabled) {
						glow_shutter_mult = MAX(mb_settings.shutter_angle, 1.0f) / 180.0f;
					}
				}
				copy_effects->gaussian_glow_downsample_raster(source, dest, luminance_multiplier, source_size, environment_get_glow_strength(p_render_data->environment), true, environment_get_glow_hdr_luminance_cap(p_render_data->environment), metering ? 1.0f : (environment_get_exposure(p_render_data->environment) * glow_shutter_mult), environment_get_glow_bloom(p_render_data->environment), environment_get_glow_hdr_bleed_threshold(p_render_data->environment), environment_get_glow_hdr_bleed_scale(p_render_data->environment), RendererRD::ExposureHistogram::analysis(rb, analysis_size, l), RendererRD::ExposureHistogram::previous_eye(rb, l), mean, working_acescg);

				Size2i vp_size;
				for (int i = 1; i < (max_glow_index + 1); i++) {
					source = dest;
					vp_size = rb->get_texture_slice_size(RB_SCOPE_GLOW, RB_TEX_GLOW_DOWN, i - 1);
					dest = rb->get_texture_slice(RB_SCOPE_GLOW, RB_TEX_GLOW_DOWN, l, i);

					copy_effects->gaussian_glow_downsample_raster(source, dest, luminance_multiplier, vp_size, physical ? 1.f : environment_get_glow_strength(p_render_data->environment));
				}
				RD::get_singleton()->draw_command_end_label();
				if (l == 0) {
					RENDER_TIMESTAMP("Glow Upsample");
				}
				RD::get_singleton()->draw_command_begin_label("Gaussian Glow upsample");

				if (max_glow_index <= 0) {
					// Only layer 1 is visible, just copy over.
					source = texture_storage->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_BLACK); // Technically a waste, but oh well. I'm not optimizing for the case of only level 1.
					vp_size = rb->get_texture_slice_size(RB_SCOPE_GLOW, RB_TEX_GLOW_UP, 0);
					dest = rb->get_texture_slice(RB_SCOPE_GLOW, RB_TEX_GLOW_UP, l, 0);
					RID blend_tex = rb->get_texture_slice(RB_SCOPE_GLOW, RB_TEX_GLOW_DOWN, l, 0);
					source_size = vp_size;

					copy_effects->gaussian_glow_upsample_raster(source, dest, blend_tex, luminance_multiplier, source_size, vp_size, glow_levels[0] * (physical ? 1.f : 0.5f), 0.0f, physical);
				}

				float tail_weight = glow_levels[max_glow_index];
				for (int i = max_glow_index - 1; i >= 0; i--) {
					source = dest;
					source_size = rb->get_texture_slice_size(RB_SCOPE_GLOW, RB_TEX_GLOW_DOWN, i + 1);
					vp_size = rb->get_texture_slice_size(RB_SCOPE_GLOW, RB_TEX_GLOW_UP, i);
					dest = rb->get_texture_slice(RB_SCOPE_GLOW, RB_TEX_GLOW_UP, l, i);
					RID blend_tex = rb->get_texture_slice(RB_SCOPE_GLOW, RB_TEX_GLOW_DOWN, l, i);

					float level = glow_levels[i] * 0.5f;
					float base_strength = i == max_glow_index - 1 ? glow_levels[i + 1] : 1.0f;
					if (physical) {
						// Each intermediate is a normalized radiance average. A constant
						// survives every FP16 store, including non-dyadic artist weights.
						tail_weight += glow_levels[i];
						level = tail_weight > 0.0f ? glow_levels[i] / tail_weight : 0.0f;
						base_strength = tail_weight > 0.0f ? 1.0f - level : 0.0f;
					}
					copy_effects->gaussian_glow_upsample_raster(source, dest, blend_tex, luminance_multiplier, source_size, vp_size, level, base_strength, physical);
				}
				RD::get_singleton()->draw_command_end_label();
			}
		}
	}

	if (metering || local) {
		RenderingServerDefault::redraw_request();
		const float temporal_speed = CLAMP(float(optics.get("local_temporal_speed", 6.0f)), 0.5f, 30.0f);
		for (uint32_t eye = 0; eye < rb->get_view_count(); ++eye) {
			RID analysis = RendererRD::ExposureHistogram::analysis(rb, analysis_size, eye);
			if (!bloom) {
				const bool working_acescg = bool(optics.get("working_acescg", false));
				copy_effects->gaussian_glow_downsample_raster(get_color_slice(eye), RID(), rb->get_luminance_multiplier(), color_size, 1, true, 0, 1, 0, 0, 0, analysis, RendererRD::ExposureHistogram::previous_eye(rb, eye), RID(), working_acescg);
			}
			if (local) {
				if (eye == 0) {
					RENDER_TIMESTAMP("PostFX: Local Exposure");
				}
				grids[eye] = bilateral_grid->build(rb, analysis, eye, p_render_data->environment,
						p_render_data->scene_data->camera, p_render_data->scene_data->cut_revision, time_step, temporal_speed);
			}
			if (metering) {
				if (eye == 0) {
					RENDER_TIMESTAMP("PostFX: Exposure Histogram");
				}
				exposure_histogram->measure(rb, p_render_data->environment, analysis, eye, time_step);
			}
		}
	}

	{
		RD::get_singleton()->draw_command_begin_label("Tonemap");

		RendererRD::ToneMapper::TonemapSettings tonemap;

		bool using_hdr = texture_storage->render_target_is_using_hdr(render_target);

		tonemap.local_grid[0] = grids[0];
		tonemap.local_grid[1] = grids[1];
		if (local) {
			tonemap.local_highlight_contrast = optics.get("local_highlight_contrast", tonemap.local_highlight_contrast);
			tonemap.local_shadow_contrast = optics.get("local_shadow_contrast", tonemap.local_shadow_contrast);
			tonemap.local_detail_strength = optics.get("local_detail_strength", tonemap.local_detail_strength);
		}
		if (bloom && !can_use_storage) {
			const int views = rb->get_view_count();
			const int mips = rb->get_texture_format(RB_SCOPE_GLOW, RB_TEX_GLOW_DOWN).mipmaps;
			tonemap.narrow = rb->get_texture_slice(RB_SCOPE_GLOW, RB_TEX_GLOW_DOWN, 0, 0, views);
			tonemap.wide = rb->get_texture_slice(RB_SCOPE_GLOW, RB_TEX_GLOW_DOWN, 0, mips - 1, views);
			if (physical) {
				tonemap.mean = rb->get_texture_slice(RB_SCOPE_GLOW, SNAME("source_mean"), 0, 0, views);
				tonemap.threshold = environment_get_glow_hdr_bleed_threshold(p_render_data->environment);
				tonemap.knee = environment_get_glow_hdr_bleed_scale(p_render_data->environment);
				tonemap.cap = environment_get_glow_hdr_luminance_cap(p_render_data->environment);
			}
		}
		tonemap.histogram_exposure = RendererRD::ExposureHistogram::display_texture(rb);
		tonemap.exposure_texture = metering ? RID() : luminance->get_current_luminance_buffer(rb);
		if (can_use_effects && RSG::camera_attributes->camera_attributes_uses_auto_exposure(p_render_data->camera_attributes) && tonemap.exposure_texture.is_valid()) {
			tonemap.use_auto_exposure = true;
			tonemap.auto_exposure_scale = auto_exposure_scale;
			if (auto *ap = RendererRD::AerialPerspective::get_singleton()) {
				ap->measure_exposure(p_render_data->environment, tonemap.exposure_texture, auto_exposure_scale);
			}
		} else {
			tonemap.exposure_texture = texture_storage->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_WHITE);
		}

		if (bloom) {
			tonemap.use_glow = true;
			tonemap.glow_mode = environment_get_glow_blend_mode(p_render_data->environment);
			tonemap.glow_intensity = tonemap.glow_mode == RSE::ENV_GLOW_BLEND_MODE_MIX ? environment_get_glow_mix(p_render_data->environment) : environment_get_glow_intensity(p_render_data->environment);
			for (int i = 0; i < RSE::MAX_GLOW_LEVELS; i++) {
				tonemap.glow_levels[i] = i < glow_mipmaps ? environment_get_glow_levels(p_render_data->environment)[i] : 0.0f;
			}

			Size2i msize = can_use_storage ? rb->get_texture_slice_size(RB_SCOPE_BUFFERS, RB_TEX_BLUR_1, 0) : rb->get_texture_slice_size(RB_SCOPE_GLOW, RB_TEX_GLOW_UP, 0);
			tonemap.glow_texture_size.x = msize.width;
			tonemap.glow_texture_size.y = msize.height;
			tonemap.glow_use_bicubic_upscale = glow_bicubic_upscale;

			if (can_use_storage) {
				tonemap.glow_texture = rb->get_texture(RB_SCOPE_BUFFERS, RB_TEX_BLUR_1);
			} else {
				tonemap.glow_texture = rb->get_texture_slice(RB_SCOPE_GLOW, RB_TEX_GLOW_UP, 0, 0, rb->get_view_count());
			}

			if (physical) {
				bool active = false;
				for (float weight : environment_get_glow_levels(p_render_data->environment)) {
					active |= weight > 0;
				}
				tonemap.glow_intensity = active && environment_get_glow_strength(p_render_data->environment) > 0 ? CLAMP(tonemap.glow_intensity, 0.f, 1.f) : 0.f;
			}
			if (environment_get_glow_map(p_render_data->environment).is_valid()) {
				tonemap.glow_map_strength = environment_get_glow_map_strength(p_render_data->environment);
				tonemap.glow_map = texture_storage->texture_get_rd_texture_for_sampling(environment_get_glow_map(p_render_data->environment));
			} else {
				tonemap.glow_map_strength = 0.0f;
				tonemap.glow_map = texture_storage->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_WHITE);
			}

		} else {
			tonemap.glow_texture = texture_storage->texture_rd_get_default(rb->get_view_count() > 1 ? RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_2D_ARRAY_BLACK : RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_BLACK);
			tonemap.glow_map = texture_storage->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_WHITE);
		}

		tonemap.use_fxaa = use_fxaa;
		tonemap.texture_size = Vector2i(color_size.x, color_size.y);

		if (p_render_data->environment.is_valid()) {
			// When we are using RGB10A2 render buffer format, our scene
			// is limited to a maximum of 2.0. In this case we should limit
			// the max white of tonemappers, specifically AgX which defaults
			// to a high white value.
			bool limit_agx_white = rb->get_base_data_format() == RD::DATA_FORMAT_A2B10G10R10_UNORM_PACK32;

			// When using HDR 2D, we use the parent window's output max value.
			// Otherwise, we're tonemapping to an SDR low bit depth buffer, so
			// we need to use SDR range with a max value of 1.0.
			float max_value = using_hdr ? p_render_data->window_output_max_value : 1.0;

			tonemap.tonemap_mode = environment_get_tone_mapper(p_render_data->environment);
			RendererEnvironmentStorage::TonemapParameters params = environment_get_tonemap_parameters(p_render_data->environment, limit_agx_white, max_value);
			tonemap.tonemapper_params[0] = params.tonemapper_params[0];
			tonemap.tonemapper_params[1] = params.tonemapper_params[1];
			tonemap.tonemapper_params[2] = params.tonemapper_params[2];
			tonemap.tonemapper_params[3] = params.tonemapper_params[3];
			tonemap.white = environment_get_white(p_render_data->environment, limit_agx_white, max_value);
			tonemap.exposure = environment_get_exposure(p_render_data->environment);
			if (p_motion_blur && bool(optics.get("motion_blur_shutter_exposure_link", false))) {
				if (mb_settings.enabled) {
					tonemap.exposure *= MAX(mb_settings.shutter_angle, 1.0f) / 180.0f;
				}
			}
			tonemap.max_value = max_value;
		}

		tonemap.use_color_correction = false;
		tonemap.use_1d_color_correction = false;
		tonemap.color_correction_texture = texture_storage->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_3D_WHITE);
		tonemap.convert_to_srgb = !using_hdr;

		if (can_use_effects && p_render_data->environment.is_valid()) {
			tonemap.use_bcs = environment_get_adjustments_enabled(p_render_data->environment);
			tonemap.brightness = environment_get_adjustments_brightness(p_render_data->environment);
			tonemap.contrast = environment_get_adjustments_contrast(p_render_data->environment);
			tonemap.saturation = environment_get_adjustments_saturation(p_render_data->environment);
			if (environment_get_adjustments_enabled(p_render_data->environment) && environment_get_color_correction(p_render_data->environment).is_valid()) {
				tonemap.use_color_correction = true;
				tonemap.use_1d_color_correction = environment_get_use_1d_color_correction(p_render_data->environment);
				tonemap.color_correction_texture = texture_storage->texture_get_rd_texture_for_sampling(environment_get_color_correction(p_render_data->environment), !tonemap.convert_to_srgb);
			}
		}

		tonemap.luminance_multiplier = rb->get_luminance_multiplier();
		tonemap.view_count = rb->get_view_count();

		RID dest_fb;
		RD::DataFormat dest_fb_format;
		if (using_scaling_pass || use_smaa) {
			// If we use a spatial upscaler to upscale or SMAA to antialias we need to write our result into an intermediate buffer.
			// Note that this is cached so we only create the texture the first time.
			dest_fb_format = rb->get_base_data_format();
			RID dest_texture = rb->create_texture(SNAME("Tonemapper"), SNAME("destination"), dest_fb_format, RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT, RD::TEXTURE_SAMPLES_1, Size2i(), 0, 1, true, true);
			dest_fb = FramebufferCacheRD::get_singleton()->get_cache_multiview(rb->get_view_count(), dest_texture);
			tonemap.dest_texture_size = rb->get_internal_size();
		} else {
			// If we do a nearest or bilinear upscale, we just render into our render target and our shader will upscale automatically.
			// Target size in this case is lying as we never get our real target size communicated.
			// Bit nasty but...

			if (dest_is_msaa_2d) {
				dest_fb = FramebufferCacheRD::get_singleton()->get_cache(texture_storage->render_target_get_rd_texture_msaa(render_target));
				texture_storage->render_target_set_msaa_needs_resolve(render_target, true); // Make sure this gets resolved.
			} else {
				dest_fb = texture_storage->render_target_get_rd_framebuffer(render_target);
			}

			tonemap.dest_texture_size = texture_storage->render_target_get_size(render_target);
			tonemap.bilinear_filtering = scale_mode != RSE::VIEWPORT_SCALING_3D_MODE_NEAREST;
		}

		if (combine_lut && optical_effects) {
			RENDER_TIMESTAMP("PostFX: CombineLUT");
			bind_combined_look(rb, p_render_data->environment, p_render_data->scene_data->cam_projection, tonemap);
			if (taau_history_direct) {
				const float taau_sharp = rb->get_postfx().sharpness;
				if (taau_sharp > 0.0f) {
					tonemap.sharpen = MAX(tonemap.sharpen, 0.5f * taau_sharp);
				}
				tonemap.dof_coc_tex = rb->get_dof_coc_texture();
			}
			tonemap.halation = optics.get("halation", 0);
			if (tonemap.halation > 0) {
				tonemap.halation_threshold = optics.get("halation_threshold", tonemap.halation_threshold);
			}
			if (bloom) {
				tonemap.anamorphic_ratio = optics.get("anamorphic_ratio", 0);
				tonemap.anamorphic_tint = optics.get("anamorphic_tint", tonemap.anamorphic_tint);
			}
			tonemap.lens_flare_intensity = optics.get("lens_flare_intensity", 0);
			if (tonemap.lens_flare_intensity > 0) {
				tonemap.lens_flare_threshold = optics.get("lens_flare_threshold", tonemap.lens_flare_threshold);
				tonemap.ghost_dispersion = optics.get("lens_flare_ghost_dispersion", tonemap.ghost_dispersion);
				tonemap.halo_radius = optics.get("lens_flare_halo_radius", tonemap.halo_radius);
				tonemap.lens_flare_starburst_intensity = MAX(float(optics.get("lens_flare_starburst_intensity", 0.0f)), 0.0f);
				tonemap.lens_flare_occlusion_enabled = bool(optics.get("lens_flare_occlusion_enabled", false));
			}
			const Dictionary diaphragm = p_render_data->camera_attributes.is_valid()
					? RSG::camera_attributes->camera_attributes_get_dof_diaphragm(p_render_data->camera_attributes)
					: Dictionary();
			tonemap.aperture_blades = CLAMP(int(diaphragm.get("aperture_blades", 7)), 3, 12);
			tonemap.blade_rotation_rad = float(diaphragm.get("blade_rotation_rad", 0.0f));
			tonemap.vignette_physical = bool(optics.get("lens_vignette_physical", false));
			if (tonemap.vignette_physical) {
				const float focal_mm = CLAMP(float(diaphragm.get("focal_length_mm", 50.0f)), 10.0f, 300.0f);
				tonemap.vignette_tan_half_fov = 18.0f / focal_mm;
				tonemap.vignette_cats_eye = CLAMP(float(diaphragm.get("cats_eye_vignetting", 0.0f)), 0.0f, 0.85f);
			}
			tonemap.chromatic_aberration = optics.get("lens_chromatic_aberration", 0);
			tonemap.lens_distortion = optics.get("lens_distortion", 0);
			tonemap.film_grain_intensity = optics.get("film_grain_intensity", 0);
			if (tonemap.film_grain_intensity > 0) {
				tonemap.film_grain_size_px = optics.get("film_grain_size_px", tonemap.film_grain_size_px);
				tonemap.film_grain_color_amount = optics.get("film_grain_color_amount", tonemap.film_grain_color_amount);
			}
			if (tonemap.needs_optical_textures()) {
				if (!lens_flare) {
					lens_flare = memnew(RendererRD::LensFlare);
				}
				if (!bloom && tonemap.lens_dirt && tonemap.lens_flare_intensity > 0 && environment_get_glow_map(p_render_data->environment).is_valid()) {
					tonemap.glow_map = texture_storage->texture_get_rd_texture_for_sampling(environment_get_glow_map(p_render_data->environment));
				}
				const Vector3 fwd = p_render_data->scene_data->cam_transform.basis.get_column(2);
				const float yaw = Math::atan2(fwd.x, fwd.z);
				const Transform3D cam_inv = p_render_data->scene_data->cam_transform.affine_inverse();
				auto rec709_to_working = [&](const Color &lin) -> Vector3 {
					if (!tonemap.working_acescg) {
						return Vector3(lin.r, lin.g, lin.b);
					}
					return Vector3(
							0.61309740f * lin.r + 0.33952315f * lin.g + 0.04737945f * lin.b,
							0.07019372f * lin.r + 0.91635388f * lin.g + 0.01345240f * lin.b,
							0.02061559f * lin.r + 0.10956977f * lin.g + 0.86981464f * lin.b);
				};
				auto collect_emitters = [&](uint32_t eye) -> LocalVector<RendererRD::LensFlare::FlareEmitter> {
					LocalVector<RendererRD::LensFlare::FlareEmitter> out;
					if (tonemap.lens_flare_intensity <= 0.0f || (!tonemap.lens_flare_occlusion_enabled && tonemap.lens_flare_starburst_intensity <= 0.0f)) {
						return out;
					}
					Projection correction;
					correction.set_depth_correction(p_render_data->scene_data->flip_y);
					const Projection vp = correction * p_render_data->scene_data->view_projection[eye];
					auto project_vec4 = [&](const Vector4 &v) -> Vector4 {
						return vp.columns[0] * v.x + vp.columns[1] * v.y + vp.columns[2] * v.z + vp.columns[3] * v.w;
					};
					// 1. Directional sun lights from visible scene lights.
					if (p_render_data->lights) {
						RendererRD::LightStorage *light_storage = RendererRD::LightStorage::get_singleton();
						for (uint32_t i = 0; i < p_render_data->lights->size() && out.size() < RendererRD::LensFlare::MAX_EMITTERS; ++i) {
							RID li = (*p_render_data->lights)[i];
							RID base = light_storage->light_instance_get_base_light(li);
							if (light_storage->light_get_type(base) != RSE::LIGHT_DIRECTIONAL) {
								continue;
							}
							const float energy = light_storage->light_get_param(base, RSE::LIGHT_PARAM_ENERGY);
							if (energy <= 0.01f) {
								continue;
							}
							const Transform3D lt = light_storage->light_instance_get_base_transform(li);
							const Vector3 sun_dir = cam_inv.basis.xform(lt.basis.xform(Vector3(0, 0, 1))).normalized();
							if (sun_dir.z >= -0.02f) {
								continue;
							}
							Vector4 clip = p_render_data->scene_data->cam_orthogonal
									? project_vec4(Vector4(sun_dir.x * 500.0f, sun_dir.y * 500.0f, sun_dir.z * 500.0f, 1.0f))
									: project_vec4(Vector4(sun_dir.x, sun_dir.y, sun_dir.z, 0.0f));
							if (clip.w <= 1e-5f) {
								continue;
							}
							const Vector2 uv(clip.x / clip.w * 0.5f + 0.5f, clip.y / clip.w * 0.5f + 0.5f);
							if (uv.x < -0.25f || uv.x > 1.25f || uv.y < -0.25f || uv.y > 1.25f) {
								continue;
							}
							const Vector3 col = rec709_to_working(light_storage->light_get_color(base).srgb_to_linear()) * energy;
							out.push_back({ Vector4(uv.x, uv.y, 0.0f, 0.025f), Vector4(col.x, col.y, col.z, 0.0f) });
						}
					}
					// 2. Explicit local flare lights (light.flare: true).
					const Array flare_lights = optics.get("flare_lights", Array());
					for (int i = 0; i < flare_lights.size() && out.size() < RendererRD::LensFlare::MAX_EMITTERS; ++i) {
						const Dictionary entry = flare_lights[i];
						const Vector3 world_pos = entry.get("position", Vector3());
						const float energy = float(entry.get("energy", 0.0f));
						if (energy <= 0.01f) {
							continue;
						}
						const Vector3 view_pos = cam_inv.xform(world_pos);
						const float view_z = -view_pos.z;
						if (view_z <= 0.05f) {
							continue;
						}
						const Vector4 clip = project_vec4(Vector4(view_pos.x, view_pos.y, view_pos.z, 1.0f));
						if (clip.w <= 1e-5f) {
							continue;
						}
						const Vector2 uv(clip.x / clip.w * 0.5f + 0.5f, clip.y / clip.w * 0.5f + 0.5f);
						if (uv.x < -0.25f || uv.x > 1.25f || uv.y < -0.25f || uv.y > 1.25f) {
							continue;
						}
						const Color c = Color(entry.get("color", Color(1, 1, 1))).srgb_to_linear();
						const float atten = 1.0f / (1.0f + 0.04f * view_z * view_z);
						const Vector3 col = rec709_to_working(c) * (energy * atten);
						const float probe_r = CLAMP(float(entry.get("radius", 0.018f)), 0.004f, 0.06f);
						out.push_back({ Vector4(uv.x, uv.y, view_z, probe_r), Vector4(col.x, col.y, col.z, 1.0f) });
					}
					return out;
				};
				const bool back_depth = p_use_msaa && !RD::get_singleton()->has_feature(RD::SUPPORTS_FRAMEBUFFER_DEPTH_RESOLVE);
				for (uint32_t eye = 0; eye < rb->get_view_count(); ++eye) {
					RID depth_slice = back_depth ? rb->get_texture_slice(RB_SCOPE_BUFFERS, RB_TEX_BACK_DEPTH, eye, 0) : rb->get_depth_texture(eye);
					RID analysis_slice = (metering || local) ? RendererRD::ExposureHistogram::analysis(rb, analysis_size, eye) : RID();
					const auto emitters = collect_emitters(eye);
					lens_flare->process(rb, eye, get_color_slice(eye), depth_slice, analysis_slice, *p_render_data->scene_data, yaw, time_step, emitters, tonemap);
				}
			}
		} else if (taau_history_direct) {
			const float taau_sharp = rb->get_postfx().sharpness;
			if (taau_sharp > 0.0f) {
				tonemap.sharpen = MAX(tonemap.sharpen, 0.5f * taau_sharp);
			}
			tonemap.dof_coc_tex = rb->get_dof_coc_texture();
		}
		tonemap.force_opaque_alpha = force_opaque_alpha && !run_motion_blur;
		tonemap.sanitize_source = bypass_motion_blur && raw_color;
		tonemap.sep_trans_internal_size = rb->get_effective_internal_size();
		if (fuse_sep_trans_tonemap) {
			tonemap.use_sep_trans = true;
			tonemap.sep_trans_rect = rb->get_sep_trans_rect();
			tonemap.sep_trans_color = rb->get_texture(SNAME("separate_translucency"), SNAME("color"));
			tonemap.sep_trans_modulate = rb->get_texture(SNAME("separate_translucency"), SNAME("modulate"));
			tonemap.sep_trans_depth = (p_use_msaa && !RD::get_singleton()->has_feature(RD::SUPPORTS_FRAMEBUFFER_DEPTH_RESOLVE))
					? rb->get_texture(RB_SCOPE_BUFFERS, RB_TEX_BACK_DEPTH)
					: rb->get_depth_texture();
			tonemap.sep_trans_near_z = p_render_data->scene_data->view_projection[0].get_z_near();
			tonemap.sep_trans_far_z = p_render_data->scene_data->view_projection[0].get_z_far();
			tonemap.sep_trans_ortho = p_render_data->scene_data->cam_orthogonal;
			tonemap.sep_trans_upscaled = (color_size != rb->get_effective_internal_size());
		}
		tonemap.debanding_mode = RendererRD::ToneMapper::TonemapSettings::DebandingMode::DEBANDING_MODE_DISABLED;
		if (rb->get_use_debanding()) {
			if (can_use_storage) {
				if (!using_hdr && !use_smaa) {
					tonemap.debanding_mode = RendererRD::ToneMapper::TonemapSettings::DEBANDING_MODE_8_BIT;
				}
			} else if (!using_scaling_pass && !use_smaa) {
				tonemap.debanding_mode = final_dither;
			}
		}

#ifdef ANDROID_ENABLED
		if (!can_use_storage && tonemap.use_fxaa && tonemap.view_count == 1) {
			static thread_local uint32_t paired_index = 0;
			// ABBA BAAB, then its complement, to balance frame parity and slow drift.
			tonemap.paired_center = (0x6996u & (1u << (paired_index++ & 15u))) != 0;
			if (tonemap.paired_center) {
				RENDER_TIMESTAMP("CenterB");
			} else {
				RENDER_TIMESTAMP("CenterA");
			}
		} else
#endif
		{
			RENDER_TIMESTAMP("Tonemap");
		}
		if (can_use_storage) {
			tone_mapper->tonemapper(color_texture, dest_fb, tonemap);
		} else {
			tone_mapper->tonemapper_mobile(color_texture, dest_fb, tonemap);
		}

		RD::get_singleton()->draw_command_end_label();
	}

	if (use_smaa) {
		RENDER_TIMESTAMP("SMAA");
		RD::get_singleton()->draw_command_begin_label("SMAA");

		// The legacy clustered path uses 1 for its original SMAA dither.
		const uint32_t dither_levels = can_use_storage ? uint32_t(rb->get_use_debanding() && !texture_storage->render_target_is_using_hdr(render_target)) : (using_scaling_pass ? 0u : uint32_t(final_dither));

		RID dest_fb;
		if (using_scaling_pass) {
			rb->create_texture(SNAME("SMAA"), SNAME("destination"), rb->get_base_data_format(), RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT, RD::TEXTURE_SAMPLES_1, Size2i(), 0, 1, true, true);
		}
		if (rb->get_view_count() > 1) {
			for (uint32_t v = 0; v < rb->get_view_count(); v++) {
				RID source_texture = rb->get_texture_slice(SNAME("Tonemapper"), SNAME("destination"), v, 0);

				RID dest_texture;
				if (using_scaling_pass) {
					dest_texture = rb->get_texture_slice(SNAME("SMAA"), SNAME("destination"), v, 0);
				} else {
					dest_texture = texture_storage->render_target_get_rd_texture_slice(render_target, v);
				}
				dest_fb = FramebufferCacheRD::get_singleton()->get_cache(dest_texture);

				smaa->process(rb, source_texture, dest_fb, dither_levels);
			}
		} else {
			RID source_texture = rb->get_texture(SNAME("Tonemapper"), SNAME("destination"));

			if (using_scaling_pass) {
				RID dest_texture = rb->create_texture(SNAME("SMAA"), SNAME("destination"), rb->get_base_data_format(), RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT, RD::TEXTURE_SAMPLES_1, Size2i(), 0, 1, true, true);
				dest_fb = FramebufferCacheRD::get_singleton()->get_cache(dest_texture);
			} else {
				if (dest_is_msaa_2d) {
					dest_fb = FramebufferCacheRD::get_singleton()->get_cache(texture_storage->render_target_get_rd_texture_msaa(render_target));
					texture_storage->render_target_set_msaa_needs_resolve(render_target, true); // Make sure this gets resolved.
				} else {
					dest_fb = texture_storage->render_target_get_rd_framebuffer(render_target);
				}
			}

			smaa->process(rb, source_texture, dest_fb, dither_levels);
		}

		RD::get_singleton()->draw_command_end_label();
	}

	const bool dither_spatial_output = spatial_upscaler && final_dither != RendererRD::ToneMapper::TonemapSettings::DEBANDING_MODE_DISABLED;
	if (!dither_spatial_output && rb->has_texture(SNAME("spatial_dither"), RB_TEXTURE)) {
		rb->clear_context(SNAME("spatial_dither"));
	}
	if (rb.is_valid() && using_scaling_pass) {
		RD::get_singleton()->draw_command_begin_label(spatial_upscaler ? spatial_upscaler->get_label() : "3D Viewport Scaling");

		if (spatial_upscaler) {
			// Direct spatial output is the only storage writer of the target slices.
			if (!dither_spatial_output && !texture_storage->render_target_ensure_storage(render_target)) {
				RD::get_singleton()->draw_command_end_label();
				ERR_FAIL_MSG("Spatial upscaling requires a storage-capable render target.");
			}
			// Native scalers cannot add noise at the integer store. Preserve their
			// output precision until the final quantizing draw when requested.
			if (dither_spatial_output) {
				rb->create_texture(SNAME("spatial_dither"), RB_TEXTURE, RD::DATA_FORMAT_R16G16B16A16_SFLOAT, RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT, RD::TEXTURE_SAMPLES_1, target_size);
			}

			for (uint32_t v = 0; v < rb->get_view_count(); v++) {
				RID source_texture = rb->get_texture_slice(use_smaa ? SNAME("SMAA") : SNAME("Tonemapper"), SNAME("destination"), v, 0);
				RID dest_texture = texture_storage->render_target_get_rd_texture_slice(render_target, v);

				RID scaled = dither_spatial_output ? rb->get_texture_slice(SNAME("spatial_dither"), RB_TEXTURE, v, 0) : dest_texture;
				if (v == 0) {
					spatial_upscaler->ensure_context(rb, scaled);
				}
				spatial_upscaler->process(rb, source_texture, scaled);
				if (dither_spatial_output) {
					RID fb = FramebufferCacheRD::get_singleton()->get_cache(dest_texture);
					copy_effects->copy_to_fb_rect(scaled, fb, Rect2i(Point2i(), target_size), false, false, false, false, RID(), false, false, false, false, Rect2(), 1.0, false, final_dither);
				}
			}
		} else {
			// If no spatial upscaler is set, we are using bilinear or nearest filtering for scaling.
			// This is only necessary if screen-space antialiasing is active, otherwise this happens automatically during tonemapping.
			RID source_texture = rb->get_texture(use_smaa ? SNAME("SMAA") : SNAME("Tonemapper"), SNAME("destination"));
			RID dest_texture = texture_storage->render_target_get_rd_texture(render_target);
			RID dest_fb = FramebufferCacheRD::get_singleton()->get_cache_multiview(rb->get_view_count(), dest_texture);
			copy_effects->copy_to_fb_rect(source_texture, dest_fb, Rect2i(Point2i(), rb->get_target_size()), false, false, false, false, RID(), rb->get_view_count() > 1, false, false, false, Rect2(), 1.0, scale_mode != RSE::VIEWPORT_SCALING_3D_MODE_NEAREST, final_dither);
		}

		if (dest_is_msaa_2d) {
			// We can't upscale directly into our MSAA buffer so we need to do a copy
			RID source_texture = texture_storage->render_target_get_rd_texture(render_target);
			RID dest_fb = FramebufferCacheRD::get_singleton()->get_cache(texture_storage->render_target_get_rd_texture_msaa(render_target));
			copy_effects->copy_to_fb_rect(source_texture, dest_fb, Rect2i(Point2i(), rb->get_target_size()));

			texture_storage->render_target_set_msaa_needs_resolve(render_target, true); // Make sure this gets resolved.
		}

		RD::get_singleton()->draw_command_end_label();
	}

	texture_storage->render_target_disable_clear_request(render_target);
}

void RendererSceneRenderRD::_post_process_subpass(RID p_source_texture, RID p_framebuffer, const RenderDataRD *p_render_data) {
	RendererRD::TextureStorage *texture_storage = RendererRD::TextureStorage::get_singleton();
	RD::get_singleton()->draw_command_begin_label("Post Process Subpass");

	Ref<RenderSceneBuffersRD> rb = p_render_data->render_buffers;
	ERR_FAIL_COND(rb.is_null());

	// FIXME: Our input it our internal_texture, shouldn't this be using internal_size ??
	// Seeing we don't support FSR in our mobile renderer right now target_size = internal_size...
	Size2i target_size = rb->get_target_size();
	bool can_use_effects = target_size.x >= 8 && target_size.y >= 8 && debug_draw == RSE::VIEWPORT_DEBUG_DRAW_DISABLED;

	RD::DrawListID draw_list = RD::get_singleton()->draw_list_switch_to_next_pass();

	RendererRD::ToneMapper::TonemapSettings tonemap;

	bool using_hdr = texture_storage->render_target_is_using_hdr(rb->get_render_target());

	if (p_render_data->environment.is_valid()) {
		// When we are using RGB10A2 render buffer format, our scene
		// is limited to a maximum of 2.0. In this case we should limit
		// the max white of tonemappers, specifically AgX which defaults
		// to a high white value.
		bool limit_agx_white = rb->get_base_data_format() == RD::DATA_FORMAT_A2B10G10R10_UNORM_PACK32;

		// When using HDR 2D, we use the parent window's output max value.
		// Otherwise, we're tonemapping to an SDR low bit depth buffer, so
		// we need to use SDR range with a max value of 1.0.
		float max_value = using_hdr ? p_render_data->window_output_max_value : 1.0;

		tonemap.tonemap_mode = environment_get_tone_mapper(p_render_data->environment);
		RendererEnvironmentStorage::TonemapParameters params = environment_get_tonemap_parameters(p_render_data->environment, limit_agx_white, max_value);
		tonemap.tonemapper_params[0] = params.tonemapper_params[0];
		tonemap.tonemapper_params[1] = params.tonemapper_params[1];
		tonemap.tonemapper_params[2] = params.tonemapper_params[2];
		tonemap.tonemapper_params[3] = params.tonemapper_params[3];
		tonemap.exposure = environment_get_exposure(p_render_data->environment);
		tonemap.white = environment_get_white(p_render_data->environment, limit_agx_white, max_value);
		tonemap.max_value = max_value;
	}

	// We don't support glow or auto exposure here, if they are needed, don't use subpasses!
	// The problem is that we need to use the result so far and process them before we can
	// apply this to our results.
	if (can_use_effects && p_render_data->environment.is_valid() && environment_get_glow_enabled(p_render_data->environment)) {
		ERR_FAIL_MSG("Glow is not supported when using subpasses.");
	}

	if (can_use_effects && RSG::camera_attributes->camera_attributes_uses_auto_exposure(p_render_data->camera_attributes)) {
		ERR_FAIL_MSG("Auto Exposure is not supported when using subpasses.");
	}

	tonemap.use_glow = false;
	tonemap.glow_texture = texture_storage->texture_rd_get_default(rb->get_view_count() > 1 ? RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_2D_ARRAY_BLACK : RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_BLACK);
	tonemap.glow_map = texture_storage->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_WHITE);
	tonemap.use_auto_exposure = false;
	tonemap.exposure_texture = texture_storage->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_WHITE);

	tonemap.use_color_correction = false;
	tonemap.use_1d_color_correction = false;
	tonemap.color_correction_texture = texture_storage->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_3D_WHITE);
	tonemap.convert_to_srgb = !using_hdr;

	if (can_use_effects && p_render_data->environment.is_valid()) {
		tonemap.use_bcs = environment_get_adjustments_enabled(p_render_data->environment);
		tonemap.brightness = environment_get_adjustments_brightness(p_render_data->environment);
		tonemap.contrast = environment_get_adjustments_contrast(p_render_data->environment);
		tonemap.saturation = environment_get_adjustments_saturation(p_render_data->environment);
		if (environment_get_adjustments_enabled(p_render_data->environment) && environment_get_color_correction(p_render_data->environment).is_valid()) {
			tonemap.use_color_correction = true;
			tonemap.use_1d_color_correction = environment_get_use_1d_color_correction(p_render_data->environment);
			tonemap.color_correction_texture = texture_storage->texture_get_rd_texture_for_sampling(environment_get_color_correction(p_render_data->environment), !tonemap.convert_to_srgb);
		}
	}

	if (combine_lut && can_use_effects) {
		bind_combined_look(rb, p_render_data->environment, p_render_data->scene_data->cam_projection, tonemap);
	}
	tonemap.texture_size = Vector2i(target_size.x, target_size.y);
	tonemap.dest_texture_size = p_render_data->render_region.size;
	tonemap.viewport_origin = p_render_data->render_region.position;

	tonemap.luminance_multiplier = rb->get_luminance_multiplier();
	tonemap.view_count = rb->get_view_count();

	if (rb->get_use_debanding()) {
		tonemap.debanding_mode = mobile_debanding_mode(texture_storage->render_target_get_rd_texture(rb->get_render_target()));
	}

	tone_mapper->tonemapper_subpass(draw_list, p_source_texture, RD::get_singleton()->framebuffer_get_format(p_framebuffer), tonemap);

	RD::get_singleton()->draw_command_end_label();
}

void RendererSceneRenderRD::_disable_clear_request(const RenderDataRD *p_render_data) {
	ERR_FAIL_COND(p_render_data->render_buffers.is_null());

	RendererRD::TextureStorage *texture_storage = RendererRD::TextureStorage::get_singleton();
	texture_storage->render_target_disable_clear_request(p_render_data->render_buffers->get_render_target());
}

bool RendererSceneRenderRD::_debug_draw_can_use_effects(RSE::ViewportDebugDraw p_debug_draw) {
	bool can_use_effects = true;
	switch (p_debug_draw) {
		// No debug draw, use camera effects
		case RSE::VIEWPORT_DEBUG_DRAW_DISABLED:
			can_use_effects = true;
			break;
		// Modes that completely override rendering to draw debug information should disable camera effects.
		case RSE::VIEWPORT_DEBUG_DRAW_UNSHADED:
		case RSE::VIEWPORT_DEBUG_DRAW_OVERDRAW:
		case RSE::VIEWPORT_DEBUG_DRAW_WIREFRAME:
		case RSE::VIEWPORT_DEBUG_DRAW_VOXEL_GI_ALBEDO:
		case RSE::VIEWPORT_DEBUG_DRAW_CLUSTER_OMNI_LIGHTS:
		case RSE::VIEWPORT_DEBUG_DRAW_CLUSTER_SPOT_LIGHTS:
		case RSE::VIEWPORT_DEBUG_DRAW_CLUSTER_AREA_LIGHTS:
		case RSE::VIEWPORT_DEBUG_DRAW_CLUSTER_DECALS:
		case RSE::VIEWPORT_DEBUG_DRAW_CLUSTER_REFLECTION_PROBES:
		case RSE::VIEWPORT_DEBUG_DRAW_INTERNAL_BUFFER:
			can_use_effects = false;
			break;
		// Modes that draws information over part of the viewport needs camera effects because we see partially the normal draw mode.
		case RSE::VIEWPORT_DEBUG_DRAW_SHADOW_ATLAS:
		case RSE::VIEWPORT_DEBUG_DRAW_DIRECTIONAL_SHADOW_ATLAS:
		case RSE::VIEWPORT_DEBUG_DRAW_DECAL_ATLAS:
		case RSE::VIEWPORT_DEBUG_DRAW_AREA_LIGHT_ATLAS:
		case RSE::VIEWPORT_DEBUG_DRAW_MOTION_VECTORS:
		// Modes that draws a buffer over viewport needs camera effects because if the buffer is not available it will be equivalent to normal draw mode.
		case RSE::VIEWPORT_DEBUG_DRAW_NORMAL_BUFFER:
		case RSE::VIEWPORT_DEBUG_DRAW_SSAO:
		case RSE::VIEWPORT_DEBUG_DRAW_SSIL:
		case RSE::VIEWPORT_DEBUG_DRAW_SDFGI:
		case RSE::VIEWPORT_DEBUG_DRAW_GI_BUFFER:
		case RSE::VIEWPORT_DEBUG_DRAW_OCCLUDERS:
			can_use_effects = true;
			break;
		// Other debug draw modes keep camera effects.
		case RSE::VIEWPORT_DEBUG_DRAW_LIGHTING:
		case RSE::VIEWPORT_DEBUG_DRAW_VOXEL_GI_LIGHTING:
		case RSE::VIEWPORT_DEBUG_DRAW_VOXEL_GI_EMISSION:
		case RSE::VIEWPORT_DEBUG_DRAW_SCENE_LUMINANCE:
		case RSE::VIEWPORT_DEBUG_DRAW_PSSM_SPLITS:
		case RSE::VIEWPORT_DEBUG_DRAW_SDFGI_PROBES:
		case RSE::VIEWPORT_DEBUG_DRAW_DISABLE_LOD:
			can_use_effects = true;
			break;
		default:
			break;
	}

	return can_use_effects;
}

void RendererSceneRenderRD::_render_buffers_debug_draw(const RenderDataRD *p_render_data) {
	RendererRD::LightStorage *light_storage = RendererRD::LightStorage::get_singleton();
	RendererRD::TextureStorage *texture_storage = RendererRD::TextureStorage::get_singleton();

	Ref<RenderSceneBuffersRD> rb = p_render_data->render_buffers;
	ERR_FAIL_COND(rb.is_null());

	RID render_target = rb->get_render_target();

	if (debug_draw == RSE::VIEWPORT_DEBUG_DRAW_SHADOW_ATLAS) {
		if (p_render_data->shadow_atlas.is_valid()) {
			RID shadow_atlas_texture = RendererRD::LightStorage::get_singleton()->shadow_atlas_get_texture(p_render_data->shadow_atlas);

			if (shadow_atlas_texture.is_null()) {
				shadow_atlas_texture = texture_storage->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_BLACK);
			}

			Size2 rtsize = texture_storage->render_target_get_size(render_target);
			copy_effects->copy_to_fb_rect(shadow_atlas_texture, texture_storage->render_target_get_rd_framebuffer(render_target), Rect2i(Vector2(), rtsize / 2), false, true);
		}
	}

	if (debug_draw == RSE::VIEWPORT_DEBUG_DRAW_DIRECTIONAL_SHADOW_ATLAS) {
		if (RendererRD::LightStorage::get_singleton()->directional_shadow_get_texture().is_valid()) {
			RID shadow_atlas_texture = RendererRD::LightStorage::get_singleton()->directional_shadow_get_texture();
			Size2i rtsize = texture_storage->render_target_get_size(render_target);
			RID dest_fb = texture_storage->render_target_get_rd_framebuffer(render_target);

			// Determine our display size, try and keep square by using the smallest edge.
			Size2i size = 2 * rtsize / 3;
			if (size.x < size.y) {
				size.y = size.x;
			} else if (size.y < size.x) {
				size.x = size.y;
			}

			copy_effects->copy_to_fb_rect(shadow_atlas_texture, dest_fb, Rect2i(Vector2(), size), false, true);

			// Visualize our view frustum to show coverage.
			for (int i = 0; i < p_render_data->render_shadow_count; i++) {
				RID light = p_render_data->render_shadows[i].light;
				RID base = light_storage->light_instance_get_base_light(light);

				if (light_storage->light_get_type(base) == RSE::LIGHT_DIRECTIONAL) {
					debug_effects->draw_shadow_frustum(light, p_render_data->scene_data->cam_projection, p_render_data->scene_data->cam_transform, dest_fb, Rect2(Size2(), size));
				}
			}
		}
	}

	if (debug_draw == RSE::VIEWPORT_DEBUG_DRAW_DECAL_ATLAS) {
		RID decal_atlas = RendererRD::TextureStorage::get_singleton()->decal_atlas_get_texture();

		if (decal_atlas.is_valid()) {
			Size2i rtsize = texture_storage->render_target_get_size(render_target);

			copy_effects->copy_to_fb_rect(decal_atlas, texture_storage->render_target_get_rd_framebuffer(render_target), Rect2i(Vector2(), rtsize / 2), false, false, true);
		}
	}

	if (debug_draw == RSE::VIEWPORT_DEBUG_DRAW_AREA_LIGHT_ATLAS) {
		RID area_light_atlas = RendererRD::TextureStorage::get_singleton()->area_light_atlas_get_texture();

		if (area_light_atlas.is_valid()) {
			Size2i rtsize = texture_storage->render_target_get_size(render_target);

			copy_effects->copy_to_fb_rect(area_light_atlas, texture_storage->render_target_get_rd_framebuffer(render_target), Rect2i(Vector2(), rtsize / 2), false, false, true);
		}
	}

	if (debug_draw == RSE::VIEWPORT_DEBUG_DRAW_SCENE_LUMINANCE) {
		RID luminance_texture = luminance->get_current_luminance_buffer(rb);
		if (luminance_texture.is_valid()) {
			Size2i rtsize = texture_storage->render_target_get_size(render_target);

			copy_effects->copy_to_fb_rect(luminance_texture, texture_storage->render_target_get_rd_framebuffer(render_target), Rect2(Vector2(), rtsize / 8), false, true);
		}
	}

	if (debug_draw == RSE::VIEWPORT_DEBUG_DRAW_INTERNAL_BUFFER) {
		Size2 rtsize = texture_storage->render_target_get_size(render_target);
		copy_effects->copy_to_fb_rect(rb->get_internal_texture(), texture_storage->render_target_get_rd_framebuffer(render_target), Rect2(Vector2(), rtsize), false, false);
	}

	if (debug_draw == RSE::VIEWPORT_DEBUG_DRAW_NORMAL_BUFFER && _render_buffers_get_normal_texture(rb).is_valid()) {
		Size2 rtsize = texture_storage->render_target_get_size(render_target);
		copy_effects->copy_to_fb_rect(_render_buffers_get_normal_texture(rb), texture_storage->render_target_get_rd_framebuffer(render_target), Rect2(Vector2(), rtsize), false, false, false, false, RID(), false, false, false, true);
	}

	if (debug_draw == RSE::VIEWPORT_DEBUG_DRAW_OCCLUDERS) {
		if (p_render_data->occluder_debug_tex.is_valid()) {
			Size2i rtsize = texture_storage->render_target_get_size(render_target);
			copy_effects->copy_to_fb_rect(texture_storage->texture_get_rd_texture_for_sampling(p_render_data->occluder_debug_tex), texture_storage->render_target_get_rd_framebuffer(render_target), Rect2i(Vector2(), rtsize), true, false);
		}
	}

	if (debug_draw == RSE::VIEWPORT_DEBUG_DRAW_MOTION_VECTORS && _render_buffers_get_velocity_texture(rb).is_valid()) {
		RID velocity = _render_buffers_get_velocity_texture(rb);
		RID depth = rb->get_depth_texture();
		RID dest_fb = texture_storage->render_target_get_rd_framebuffer(render_target);
		Size2i resolution = rb->get_internal_size();

		debug_effects->draw_motion_vectors(velocity, depth, dest_fb, p_render_data->scene_data->cam_projection, p_render_data->scene_data->cam_transform, p_render_data->scene_data->prev_cam_projection, p_render_data->scene_data->prev_cam_transform, resolution);
	}
}

RID RendererSceneRenderRD::render_buffers_get_default_voxel_gi_buffer() {
	return gi.default_voxel_gi_buffer;
}

RD::DataFormat RendererSceneRenderRD::_render_buffers_get_preferred_color_format() {
	return RD::DATA_FORMAT_R16G16B16A16_SFLOAT;
}

bool RendererSceneRenderRD::_render_buffers_can_be_storage() {
	return true;
}

void RendererSceneRenderRD::gi_set_use_half_resolution(bool p_enable) {
	gi.half_resolution = p_enable;
}

void RendererSceneRenderRD::positional_soft_shadow_filter_set_quality(RSE::ShadowQuality p_quality) {
	ERR_FAIL_INDEX_MSG(p_quality, RSE::SHADOW_QUALITY_MAX, "Shadow quality too high, please see RenderingServer's ShadowQuality enum");

	if (shadows_quality != p_quality) {
		shadows_quality = p_quality;

		switch (shadows_quality) {
			case RSE::SHADOW_QUALITY_HARD: {
				penumbra_shadow_samples = 4;
				soft_shadow_samples = 0;
				shadows_quality_radius = 1.0;
			} break;
			case RSE::SHADOW_QUALITY_SOFT_VERY_LOW: {
				penumbra_shadow_samples = 4;
				soft_shadow_samples = 1;
				shadows_quality_radius = 1.5;
			} break;
			case RSE::SHADOW_QUALITY_SOFT_LOW: {
				penumbra_shadow_samples = 8;
				soft_shadow_samples = 4;
				shadows_quality_radius = 2.0;
			} break;
			case RSE::SHADOW_QUALITY_SOFT_MEDIUM: {
				penumbra_shadow_samples = 12;
				soft_shadow_samples = 8;
				shadows_quality_radius = 2.0;
			} break;
			case RSE::SHADOW_QUALITY_SOFT_HIGH: {
				penumbra_shadow_samples = 24;
				soft_shadow_samples = 16;
				shadows_quality_radius = 3.0;
			} break;
			case RSE::SHADOW_QUALITY_SOFT_ULTRA: {
				penumbra_shadow_samples = 32;
				soft_shadow_samples = 32;
				shadows_quality_radius = 4.0;
			} break;
			case RSE::SHADOW_QUALITY_MAX:
				break;
		}
		get_vogel_disk(penumbra_shadow_kernel, penumbra_shadow_samples);
		get_vogel_disk(soft_shadow_kernel, soft_shadow_samples);
	}

	_update_shader_quality_settings();
}

void RendererSceneRenderRD::directional_soft_shadow_filter_set_quality(RSE::ShadowQuality p_quality) {
	ERR_FAIL_INDEX_MSG(p_quality, RSE::SHADOW_QUALITY_MAX, "Shadow quality too high, please see RenderingServer's ShadowQuality enum");

	if (directional_shadow_quality != p_quality) {
		directional_shadow_quality = p_quality;

		switch (directional_shadow_quality) {
			case RSE::SHADOW_QUALITY_HARD: {
				directional_penumbra_shadow_samples = 4;
				directional_soft_shadow_samples = 0;
				directional_shadow_quality_radius = 1.0;
			} break;
			case RSE::SHADOW_QUALITY_SOFT_VERY_LOW: {
				directional_penumbra_shadow_samples = 4;
				directional_soft_shadow_samples = 1;
				directional_shadow_quality_radius = 1.5;
			} break;
			case RSE::SHADOW_QUALITY_SOFT_LOW: {
				directional_penumbra_shadow_samples = 8;
				directional_soft_shadow_samples = 4;
				directional_shadow_quality_radius = 2.0;
			} break;
			case RSE::SHADOW_QUALITY_SOFT_MEDIUM: {
				directional_penumbra_shadow_samples = 12;
				directional_soft_shadow_samples = 8;
				directional_shadow_quality_radius = 2.0;
			} break;
			case RSE::SHADOW_QUALITY_SOFT_HIGH: {
				directional_penumbra_shadow_samples = 24;
				directional_soft_shadow_samples = 16;
				directional_shadow_quality_radius = 3.0;
			} break;
			case RSE::SHADOW_QUALITY_SOFT_ULTRA: {
				directional_penumbra_shadow_samples = 32;
				directional_soft_shadow_samples = 32;
				directional_shadow_quality_radius = 4.0;
			} break;
			case RSE::SHADOW_QUALITY_MAX:
				break;
		}
		get_vogel_disk(directional_penumbra_shadow_kernel, directional_penumbra_shadow_samples);
		get_vogel_disk(directional_soft_shadow_kernel, directional_soft_shadow_samples);
	}

	_update_shader_quality_settings();
}

void RendererSceneRenderRD::decals_set_filter(RSE::DecalFilter p_filter) {
	if (decals_filter == p_filter) {
		return;
	}
	decals_filter = p_filter;
	_update_shader_quality_settings();
}
void RendererSceneRenderRD::light_projectors_set_filter(RSE::LightProjectorFilter p_filter) {
	if (light_projectors_filter == p_filter) {
		return;
	}
	light_projectors_filter = p_filter;
	_update_shader_quality_settings();
}

void RendererSceneRenderRD::lightmaps_set_bicubic_filter(bool p_enable) {
	if (lightmap_filter_bicubic == p_enable) {
		return;
	}
	lightmap_filter_bicubic = p_enable;
	_update_shader_quality_settings();
}

void RendererSceneRenderRD::material_set_use_debanding(bool p_enable) {
	material_use_debanding = p_enable;
	_update_shader_quality_settings();
}

int RendererSceneRenderRD::get_roughness_layers() const {
	return sky.roughness_layers;
}

bool RendererSceneRenderRD::is_using_radiance_octmap_array() const {
	return sky.sky_use_octmap_array;
}

void RendererSceneRenderRD::_update_vrs(Ref<RenderSceneBuffersRD> p_render_buffers) {
	if (p_render_buffers.is_null()) {
		return;
	}

	RID render_target = p_render_buffers->get_render_target();
	if (render_target.is_null()) {
		// must be rendering reflection probes
		return;
	}

	if (vrs) {
		RendererRD::TextureStorage *texture_storage = RendererRD::TextureStorage::get_singleton();

		RSE::ViewportVRSMode vrs_mode = texture_storage->render_target_get_vrs_mode(render_target);
		if (vrs_mode != RSE::VIEWPORT_VRS_DISABLED) {
			RID vrs_texture = p_render_buffers->get_texture(RB_SCOPE_VRS, RB_TEXTURE);

			// We use get_cache_multipass instead of get_cache_multiview because the default behavior is for
			// our vrs_texture to be used as the VRS attachment. In this particular case we're writing to it
			// so it needs to be set as our color attachment

			Vector<RID> textures;
			textures.push_back(vrs_texture);

			Vector<RD::FramebufferPass> passes;
			RD::FramebufferPass pass;
			pass.color_attachments.push_back(0);
			passes.push_back(pass);

			RID vrs_fb = FramebufferCacheRD::get_singleton()->get_cache_multipass(textures, passes, p_render_buffers->get_view_count());

			vrs->update_vrs_texture(vrs_fb, p_render_buffers->get_render_target());
		}
	}
}

bool RendererSceneRenderRD::_needs_post_prepass_render(RenderDataRD *p_render_data, bool p_use_gi) {
	if (p_render_data->render_buffers.is_valid()) {
		if (p_render_data->render_buffers->has_custom_data(RB_SCOPE_SDFGI)) {
			return true;
		}
	}
	return false;
}

void RendererSceneRenderRD::_post_prepass_render(RenderDataRD *p_render_data, bool p_use_gi) {
	if (p_render_data->render_buffers.is_valid() && p_use_gi) {
		if (!p_render_data->render_buffers->has_custom_data(RB_SCOPE_SDFGI)) {
			return;
		}

		Ref<RendererRD::GI::SDFGI> sdfgi = p_render_data->render_buffers->get_custom_data(RB_SCOPE_SDFGI);
		sdfgi->update_probes(p_render_data->environment, sky.sky_owner.get_or_null(environment_get_sky(p_render_data->environment)));
	}
}

void RendererSceneRenderRD::render_scene(const Ref<RenderSceneBuffers> &p_render_buffers, const CameraData *p_camera_data, const CameraData *p_prev_camera_data, const PagedArray<RenderGeometryInstance *> &p_instances, const PagedArray<RID> &p_lights, const PagedArray<RID> &p_reflection_probes, const PagedArray<RID> &p_voxel_gi_instances, const PagedArray<RID> &p_decals, const PagedArray<RID> &p_lightmaps, const PagedArray<RID> &p_fog_volumes, RID p_environment, RID p_camera_attributes, RID p_compositor, RID p_shadow_atlas, RID p_occluder_debug_tex, RID p_reflection_atlas, RID p_reflection_probe, int p_reflection_probe_pass, float p_screen_mesh_lod_threshold, const RenderShadowData *p_render_shadows, int p_render_shadow_count, const RenderSDFGIData *p_render_sdfgi_regions, int p_render_sdfgi_region_count, float p_window_output_max_value, const RenderSDFGIUpdateData *p_sdfgi_update_data, RenderingServerTypes::RenderInfo *r_render_info) {
	RendererRD::LightStorage *light_storage = RendererRD::LightStorage::get_singleton();
	RendererRD::TextureStorage *texture_storage = RendererRD::TextureStorage::get_singleton();

	// getting this here now so we can direct call a bunch of things more easily
	ERR_FAIL_COND(p_render_buffers.is_null());
	Ref<RenderSceneBuffersRD> rb = p_render_buffers;
	ERR_FAIL_COND(rb.is_null());

	if (p_reflection_probe.is_null() && RendererEnvironmentStorage::get_singleton()->environment_get_cloud_plate(p_environment).mode == 2) {
		Vector3 direction(0, 1, 0);
		Color color(1, 1, 1);
		float energy = 0;
		for (uint32_t i = 0; i < p_lights.size(); ++i) {
			const RID instance = p_lights[i], base = light_storage->light_instance_get_base_light(instance);
			if (light_storage->light_get_type(base) != RSE::LIGHT_DIRECTIONAL) {
				continue;
			}
			const float intensity = light_storage->light_get_param(base, RSE::LIGHT_PARAM_ENERGY);
			if (intensity <= energy) {
				continue;
			}
			energy = intensity;
			color = light_storage->light_get_color(base).srgb_to_linear();
			direction = light_storage->light_instance_get_base_transform(instance).basis.get_column(2).normalized();
		}
		HemioctCloudCache::update(p_environment, p_camera_data->main_transform, direction, color, energy, time, RSG::rasterizer->get_frame_number());
	}

	// setup scene data
	RenderSceneDataRD scene_data;
	{
		// Our first camera is used by default
		scene_data.camera = p_camera_data->camera;
		scene_data.cut_revision = p_camera_data->cut_revision;
		scene_data.cam_transform = p_camera_data->main_transform;
		scene_data.cam_projection = p_camera_data->main_projection;
		scene_data.cam_orthogonal = p_camera_data->is_orthogonal;
		scene_data.camera_visible_layers = p_camera_data->visible_layers;
		scene_data.taa_jitter = p_camera_data->taa_jitter;
		scene_data.taa_frame_count = p_camera_data->taa_frame_count;
		scene_data.main_cam_transform = p_camera_data->main_transform;
		scene_data.flip_y = !p_reflection_probe.is_valid();

		scene_data.view_count = p_camera_data->view_count;
		for (uint32_t v = 0; v < p_camera_data->view_count; v++) {
			scene_data.view_eye_offset[v] = p_camera_data->view_offset[v].origin;
			scene_data.view_projection[v] = p_camera_data->view_projection[v];
		}

		scene_data.prev_cam_transform = p_prev_camera_data->main_transform;
		scene_data.prev_cam_projection = p_prev_camera_data->main_projection;
		scene_data.prev_taa_jitter = p_prev_camera_data->taa_jitter;

		for (uint32_t v = 0; v < p_camera_data->view_count; v++) {
			scene_data.prev_view_projection[v] = p_prev_camera_data->view_projection[v];
		}

		scene_data.z_near = p_camera_data->main_projection.get_z_near();
		scene_data.z_far = p_camera_data->main_projection.get_z_far();

		// this should be the same for all cameras..
		const float lod_distance_multiplier = p_camera_data->main_projection.get_lod_multiplier();

		// Also, take into account resolution scaling for the multiplier, since we have more leeway with quality
		// degradation visibility. Conversely, allow upwards scaling, too, for increased mesh detail at high res.
		const float scaling_3d_scale = GLOBAL_GET_CACHED(float, "rendering/scaling_3d/scale");
		scene_data.lod_distance_multiplier = lod_distance_multiplier * (1.0 / scaling_3d_scale);

		if (get_debug_draw_mode() == RSE::VIEWPORT_DEBUG_DRAW_DISABLE_LOD) {
			scene_data.screen_mesh_lod_threshold = 0.0;
		} else {
			scene_data.screen_mesh_lod_threshold = p_screen_mesh_lod_threshold;
		}

		if (p_shadow_atlas.is_valid()) {
			int shadow_atlas_size = light_storage->shadow_atlas_get_size(p_shadow_atlas);
			scene_data.shadow_atlas_pixel_size.x = 1.0 / shadow_atlas_size;
			scene_data.shadow_atlas_pixel_size.y = 1.0 / shadow_atlas_size;
		}
		{
			int directional_shadow_size = light_storage->directional_shadow_get_size();
			scene_data.directional_shadow_pixel_size.x = 1.0 / directional_shadow_size;
			scene_data.directional_shadow_pixel_size.y = 1.0 / directional_shadow_size;
		}

		if (p_environment.is_valid()) {
			RID sky_rid = environment_get_sky(p_environment);
			if (sky_rid.is_valid()) {
				int radiance_size = sky.sky_get_radiance_size(sky_rid);
				scene_data.radiance_pixel_size = 1.0f / radiance_size;
				float uv_border_size = sky.sky_get_uv_border_size(sky_rid);
				scene_data.radiance_border_size = uv_border_size;
			}
		}

		if (p_reflection_atlas.is_valid()) {
			float border_size = light_storage->reflection_atlas_get_border_size(p_reflection_atlas);
			scene_data.reflection_atlas_border_size.x = border_size;
			scene_data.reflection_atlas_border_size.y = 1.0f - border_size * 2.0;
		}

		scene_data.time = time;
		scene_data.time_step = time_step;
		scene_data.prev_time_step = prev_time_step;
	}

	//assign render data
	RenderDataRD render_data;
	{
		// Preserve the exact camera source tuple through RenderDataRD. Consumers
		// may use it to match a packet to the viewport epoch; no frame counter or
		// mutable camera state is substituted here.
		render_data.source_viewport = p_camera_data->source_viewport;
		render_data.set_camera_source(p_camera_data->source_view_id, p_camera_data->source_view_epoch, p_camera_data->source_capture_ordinal);
		// This RenderDataRD is passed unchanged to Mobile or Clustered and all
		// its color passes. Ordinary unregistered cameras create no source borrow.
		if (p_camera_data->has_source_token() && p_camera_data->source_viewport.is_valid() && RSG::viewport) {
			if (render_data.retain_native_camera_source(*RSG::viewport, *p_camera_data, p_render_buffers)) {
				RSG::viewport->viewport_notify_camera_source_retained(p_camera_data->source_viewport, render_data.get_native_camera_source());
			}
		}
		render_data.set_previous_camera_source(p_prev_camera_data->source_view_id, p_prev_camera_data->source_view_epoch, p_prev_camera_data->source_capture_ordinal);
		render_data.render_buffers = rb;
		render_data.scene_data = &scene_data;

		render_data.instances = &p_instances;
		render_data.lights = &p_lights;
		render_data.reflection_probes = &p_reflection_probes;
		render_data.voxel_gi_instances = &p_voxel_gi_instances;
		render_data.decals = &p_decals;
		render_data.lightmaps = &p_lightmaps;
		render_data.fog_volumes = &p_fog_volumes;
		render_data.environment = p_environment;
		render_data.compositor = p_compositor;
		render_data.camera_attributes = p_camera_attributes;
		render_data.shadow_atlas = p_shadow_atlas;
		render_data.occluder_debug_tex = p_occluder_debug_tex;
		render_data.reflection_atlas = p_reflection_atlas;
		render_data.reflection_probe = p_reflection_probe;
		render_data.reflection_probe_pass = p_reflection_probe_pass;

		render_data.render_shadows = p_render_shadows;
		render_data.render_shadow_count = p_render_shadow_count;
		render_data.render_sdfgi_regions = p_render_sdfgi_regions;
		render_data.render_sdfgi_region_count = p_render_sdfgi_region_count;
		render_data.sdfgi_update_data = p_sdfgi_update_data;
		render_data.window_output_max_value = p_window_output_max_value;

		render_data.render_info = r_render_info;

		if (p_render_buffers.is_valid() && p_reflection_probe.is_null()) {
			render_data.transparent_bg = texture_storage->render_target_get_transparent(rb->get_render_target());
			render_data.render_region = texture_storage->render_target_get_render_region(rb->get_render_target());
			if (render_data.render_region == Rect2i() && rb->is_dynamic_resolution_active()) {
				render_data.render_region = Rect2i(Point2i(), rb->get_effective_internal_size());
			}
		}
	}

	PagedArray<RID> empty;

	if (get_debug_draw_mode() == RSE::VIEWPORT_DEBUG_DRAW_UNSHADED || get_debug_draw_mode() == RSE::VIEWPORT_DEBUG_DRAW_OVERDRAW) {
		render_data.lights = &empty;
		render_data.reflection_probes = &empty;
		render_data.voxel_gi_instances = &empty;
		render_data.lightmaps = &empty;
	}

	if (get_debug_draw_mode() == RSE::VIEWPORT_DEBUG_DRAW_UNSHADED ||
			get_debug_draw_mode() == RSE::VIEWPORT_DEBUG_DRAW_OVERDRAW ||
			get_debug_draw_mode() == RSE::VIEWPORT_DEBUG_DRAW_LIGHTING ||
			get_debug_draw_mode() == RSE::VIEWPORT_DEBUG_DRAW_PSSM_SPLITS) {
		render_data.decals = &empty;
	}

	Color clear_color;
	if (p_render_buffers.is_valid() && p_reflection_probe.is_null()) {
		clear_color = texture_storage->render_target_get_clear_request_color(rb->get_render_target());
	} else {
		clear_color = RSG::texture_storage->get_default_clear_color();
	}

	// Genuine early native seam: no renderer draw/compute/ray list is active.
	// Keep it separate from delayed source delivery and compositor phase flags.
	// Production facets currently inherit the closed native default. The DSO
	// receiver cannot run until its original RS/RD lifetime guard is integrated.
	if (RSG::viewport && render_data.get_native_camera_source().is_valid()) {
		auto capture = render_data.get_native_camera_source();
		auto *viewport = RSG::viewport->viewport_owner.get_or_null(capture->get_viewport());
		if (viewport) {
			auto deliver = [&](RendererViewport::Viewport::CameraSourceSubscriber *subscriber) {
				RendererViewport::CameraInvocationScope invocation(*RSG::viewport, capture);
				if (invocation.select(subscriber) && invocation.is_recordable(subscriber, capture)) {
					render_data.native_invocation = &invocation;
					subscriber->camera_source_native_invocation(invocation);
					render_data.native_invocation = nullptr;
				}
			};
			deliver(viewport->camera_source_observer);
			for (auto *subscriber = viewport->camera_source_subscribers; subscriber;) {
				// Original close custody stays retained if another node detaches.
				auto *next = subscriber->next_subscriber;
				deliver(subscriber);
				subscriber = next;
			}
		}
	}
	//calls _pre_opaque_render between depth pre-pass and opaque pass
	if (combine_lut && p_reflection_probe.is_null()) {
		bool hdr = texture_storage->render_target_is_using_hdr(rb->get_render_target());
		RendererCompositorRD::get_singleton()->get_stbn_texture();
		const Dictionary &state = RendererEnvironmentStorage::get_singleton()->environment_get_postfx_state(p_environment);
		exposure_histogram->begin_frame(rb, p_environment, p_camera_data->camera, p_camera_data->cut_revision, scene_data.cam_transform, scene_data.cam_projection,
				bool(state.get("auto", false)) && _debug_draw_can_use_effects(debug_draw));
		auto scaling = rb->get_scaling_3d_mode();
		const bool temporal_coverage = rb->get_use_taa() || scaling == RSE::VIEWPORT_SCALING_3D_MODE_TAAU ||
				scaling == RSE::VIEWPORT_SCALING_3D_MODE_METALFX_TEMPORAL;
		if (rb->get_msaa_3d() != RSE::VIEWPORT_MSAA_DISABLED) {
			rb->set_meta(SNAME("_ange_temporal_coverage"), temporal_coverage);
		}
		if (!temporal_coverage && rb->has_custom_data(SNAME("taau"))) {
			rb->set_taau_output(StringName());
			rb->set_custom_data(SNAME("taau"), {});
			rb->clear_context(SNAME("taau"));
		}
		if (!bool(state.get("local", false))) {
			rb->clear_context(SNAME("bilateral"));
		}
		if (!bool(state.get("local", false)) && !bool(state.get("auto", false)) &&
				(!p_environment.is_valid() || !environment_get_glow_enabled(p_environment))) {
			rb->clear_context(SNAME("postfx_analysis"));
		}
		combine_lut->prepare(rb, p_environment, scene_data.cam_transform.origin, hdr, hdr ? MAX(1.0f, p_window_output_max_value) : 1.0f);
	}
	_render_scene(&render_data, clear_color);
	if (rb.is_valid() && p_reflection_probe.is_null() && !rb->get_can_be_storage()) {
		rb->release_unused_raster_buffers();
	}
	if (p_reflection_probe.is_null()) {
		if (RendererRD::ParticlesStorage *ps = RendererRD::ParticlesStorage::get_singleton()) {
			if (RendererRD::ParticlesCollisionSceneRD *cs = ps->get_collision_scene_rd(); cs && cs->has_any_depth_snapshot_slots()) {
				const uint64_t frame_num = RSG::rasterizer ? RSG::rasterizer->get_frame_number() : UINT64_MAX;
				cs->sweep_idle_depth_snapshots(frame_num);
			}
		}
	}
}

void RendererSceneRenderRD::render_material(const Transform3D &p_cam_transform, const Projection &p_cam_projection, bool p_cam_orthogonal, const PagedArray<RenderGeometryInstance *> &p_instances, RID p_framebuffer, const Rect2i &p_region) {
	_render_material(p_cam_transform, p_cam_projection, p_cam_orthogonal, p_instances, p_framebuffer, p_region, 1.0);
}

Transform3D RendererSceneRenderRD::heightfield_capture_camera(const Transform3D &p_transform, float p_scaled_half_height) {
	const Vector3 up = p_transform.basis.get_column(Vector3::AXIS_Y).normalized();
	const Vector3 back = -p_transform.basis.get_column(Vector3::AXIS_Z).normalized();
	const Vector3 position = p_transform.origin + up * p_scaled_half_height;
	Transform3D camera;
	camera.set_look_at(position, position - up, back);
	return camera;
}

bool RendererSceneRenderRD::heightfield_capture_preflight(const Transform3D &p_transform, const Vector3 &p_extents, Transform3D &r_camera, Projection &r_projection) {
	const real_t determinant = p_transform.basis.determinant();
	if (!p_transform.is_finite() || !Math::is_finite(determinant) || determinant == 0.0) {
		return false;
	}
	const Vector3 extents = p_extents * p_transform.basis.get_scale();
	if (!extents.is_finite() || extents.x <= 0.0 || extents.y <= 0.0 || extents.z <= 0.0) {
		return false;
	}
	Projection projection;
	projection.set_orthogonal(-extents.x, extents.x, -extents.z, extents.z, 0, extents.y * 2.0);
	const real_t projection_determinant = projection.determinant();
	if (!Math::is_finite(projection_determinant) || projection_determinant == 0.0) {
		return false;
	}
	const Projection inverse_projection = projection.inverse();
	for (int column = 0; column < 4; ++column) {
		if (!projection[column].is_finite() || !inverse_projection[column].is_finite()) {
			return false;
		}
	}
	const Transform3D camera = heightfield_capture_camera(p_transform, extents.y);
	if (!camera.is_finite() || !camera.affine_inverse().is_finite()) {
		return false;
	}
	r_camera = camera;
	r_projection = projection;
	return true;
}

Error RendererSceneRenderRD::render_particle_collider_heightfield_checked(RID p_framebuffer, const Transform3D &p_transform, const Vector3 &p_extents, const PagedArray<RenderGeometryInstance *> &p_instances, RendererRD::HeightCaptureCheckedSink &p_sink) {
	Projection projection;
	Transform3D camera;
	if (!heightfield_capture_preflight(p_transform, p_extents, camera, projection)) {
		return p_sink.reject(ERR_INVALID_PARAMETER);
	}
	return _render_particle_collider_heightfield_checked(p_framebuffer, camera, projection, p_instances, p_sink);
}

void RendererSceneRenderRD::render_particle_collider_heightfield(RID p_collision_instance, const Transform3D &p_transform, const PagedArray<RenderGeometryInstance *> &p_instances) {
	RendererRD::ParticlesStorage *particles_storage = RendererRD::ParticlesStorage::get_singleton();
	const RID collider = particles_storage->particles_collision_instance_get_collision(p_collision_instance);

	ERR_FAIL_COND(!particles_storage->particles_collision_is_heightfield(collider));
	Projection cm;
	Transform3D cam_xform;
	// Validate all capture constants before acquiring a framebuffer or recording work.
	ERR_FAIL_COND(!heightfield_capture_preflight(p_transform, particles_storage->particles_collision_get_extents(collider), cam_xform, cm));

	if (particles_storage->particles_collision_capture_scene_candidate(*this, p_collision_instance, p_instances)) {
		return;
	}

	RID fb = particles_storage->particles_collision_get_heightfield_framebuffer(p_collision_instance);
	ERR_FAIL_COND(fb.is_null());

	_render_particle_collider_heightfield(fb, cam_xform, cm, p_instances);
}

bool RendererSceneRenderRD::free(RID p_rid) {
	if (is_environment(p_rid)) {
		environment_free(p_rid);
	} else if (is_compositor(p_rid)) {
		compositor_free(p_rid);
	} else if (is_compositor_effect(p_rid)) {
		compositor_effect_free(p_rid);
	} else if (RSG::camera_attributes->owns_camera_attributes(p_rid)) {
		RSG::camera_attributes->camera_attributes_free(p_rid);
	} else if (gi.voxel_gi_instance_owns(p_rid)) {
		gi.voxel_gi_instance_free(p_rid);
	} else if (sky.sky_owner.owns(p_rid)) {
		sky.update_dirty_skys();
		sky.free_sky(p_rid);
	} else if (RendererRD::Fog::get_singleton()->owns_fog_volume_instance(p_rid)) {
		RendererRD::Fog::get_singleton()->fog_instance_free(p_rid);
	} else {
		return false;
	}

	return true;
}

void RendererSceneRenderRD::set_debug_draw_mode(RSE::ViewportDebugDraw p_debug_draw) {
	debug_draw = p_debug_draw;
}

void RendererSceneRenderRD::update() {
	sky.update_dirty_skys();
}

void RendererSceneRenderRD::update_sky_captures() {
	sky.process_captures();
}

void RendererSceneRenderRD::set_time(double p_time, double p_step) {
	if (p_step > 0.0) {
		prev_time_step = MIN(p_step, 1.0 / 60.0);
	}
	time = p_time;
	time_step = p_step;
}

void RendererSceneRenderRD::screen_space_roughness_limiter_set_active(bool p_enable, float p_amount, float p_limit) {
	screen_space_roughness_limiter = p_enable;
	screen_space_roughness_limiter_amount = p_amount;
	screen_space_roughness_limiter_limit = p_limit;
}

bool RendererSceneRenderRD::screen_space_roughness_limiter_is_active() const {
	return screen_space_roughness_limiter;
}

float RendererSceneRenderRD::screen_space_roughness_limiter_get_amount() const {
	return screen_space_roughness_limiter_amount;
}

float RendererSceneRenderRD::screen_space_roughness_limiter_get_limit() const {
	return screen_space_roughness_limiter_limit;
}

TypedArray<Image> RendererSceneRenderRD::bake_render_uv2(RID p_base, const TypedArray<RID> &p_material_overrides, const Size2i &p_image_size) {
	ERR_FAIL_COND_V_MSG(p_image_size.width <= 0, TypedArray<Image>(), "Image width must be greater than 0.");
	ERR_FAIL_COND_V_MSG(p_image_size.height <= 0, TypedArray<Image>(), "Image height must be greater than 0.");
	RD::TextureFormat tf;
	tf.format = RD::DATA_FORMAT_R8G8B8A8_UNORM;
	tf.width = p_image_size.width; // Always 64x64
	tf.height = p_image_size.height;
	tf.usage_bits = RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_CAN_COPY_FROM_BIT;

	RID albedo_alpha_tex = RD::get_singleton()->texture_create(tf, RD::TextureView());
	RID normal_tex = RD::get_singleton()->texture_create(tf, RD::TextureView());
	RID orm_tex = RD::get_singleton()->texture_create(tf, RD::TextureView());

	tf.format = RD::DATA_FORMAT_R16G16B16A16_SFLOAT;
	RID emission_tex = RD::get_singleton()->texture_create(tf, RD::TextureView());

	tf.format = RD::DATA_FORMAT_R32_SFLOAT;
	RID depth_write_tex = RD::get_singleton()->texture_create(tf, RD::TextureView());

	tf.usage_bits = RD::TEXTURE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | RD::TEXTURE_USAGE_CAN_COPY_FROM_BIT;
	tf.format = RD::get_singleton()->texture_is_format_supported_for_usage(RD::DATA_FORMAT_D32_SFLOAT, RD::TEXTURE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) ? RD::DATA_FORMAT_D32_SFLOAT : RD::DATA_FORMAT_X8_D24_UNORM_PACK32;
	RID depth_tex = RD::get_singleton()->texture_create(tf, RD::TextureView());

	Vector<RID> fb_tex;
	fb_tex.push_back(albedo_alpha_tex);
	fb_tex.push_back(normal_tex);
	fb_tex.push_back(orm_tex);
	fb_tex.push_back(emission_tex);
	fb_tex.push_back(depth_write_tex);
	fb_tex.push_back(depth_tex);

	RID fb = RD::get_singleton()->framebuffer_create(fb_tex);

	//RID sampled_light;

	RenderGeometryInstance *gi_inst = geometry_instance_create(p_base);
	ERR_FAIL_NULL_V(gi_inst, TypedArray<Image>());

	uint32_t sc = RSG::mesh_storage->mesh_get_surface_count(p_base);
	Vector<RID> materials;
	materials.resize(sc);

	for (uint32_t i = 0; i < sc; i++) {
		if (i < (uint32_t)p_material_overrides.size()) {
			materials.write[i] = p_material_overrides[i];
		}
	}

	gi_inst->set_surface_materials(materials);

	if (cull_argument.size() == 0) {
		cull_argument.push_back(nullptr);
	}
	cull_argument[0] = gi_inst;
	_render_uv2(cull_argument, fb, Rect2i(0, 0, p_image_size.width, p_image_size.height));

	geometry_instance_free(gi_inst);

	TypedArray<Image> ret;

	{
		PackedByteArray data = RD::get_singleton()->texture_get_data(albedo_alpha_tex, 0);
		Ref<Image> img = Image::create_from_data(p_image_size.width, p_image_size.height, false, Image::FORMAT_RGBA8, data);
		RD::get_singleton()->free_rid(albedo_alpha_tex);
		ret.push_back(img);
	}

	{
		PackedByteArray data = RD::get_singleton()->texture_get_data(normal_tex, 0);
		Ref<Image> img = Image::create_from_data(p_image_size.width, p_image_size.height, false, Image::FORMAT_RGBA8, data);
		RD::get_singleton()->free_rid(normal_tex);
		ret.push_back(img);
	}

	{
		PackedByteArray data = RD::get_singleton()->texture_get_data(orm_tex, 0);
		Ref<Image> img = Image::create_from_data(p_image_size.width, p_image_size.height, false, Image::FORMAT_RGBA8, data);
		RD::get_singleton()->free_rid(orm_tex);
		ret.push_back(img);
	}

	{
		PackedByteArray data = RD::get_singleton()->texture_get_data(emission_tex, 0);
		Ref<Image> img = Image::create_from_data(p_image_size.width, p_image_size.height, false, Image::FORMAT_RGBAH, data);
		RD::get_singleton()->free_rid(emission_tex);
		ret.push_back(img);
	}

	RD::get_singleton()->free_rid(depth_write_tex);
	RD::get_singleton()->free_rid(depth_tex);

	return ret;
}

PackedByteArray RendererSceneRenderRD::bake_render_area_light_atlas(const TypedArray<RID> &p_area_light_textures, const TypedArray<Rect2> &p_area_light_atlas_texture_rects, const Size2i &p_size, int p_mipmaps) {
	PackedByteArray data;
	ERR_FAIL_COND_V_MSG(p_mipmaps <= 0, data, "Mipmaps must be greater than 0");
	ERR_FAIL_COND_V_MSG(p_size.width < pow(2, p_mipmaps), data, "Image width must be greater than mipmaps to power of 2");
	ERR_FAIL_COND_V_MSG(p_size.height < pow(2, p_mipmaps), data, "Image height must be greater than mipmaps to power of 2");
	ERR_FAIL_COND_V_MSG(p_size.width != Math::nearest_power_of_2_templated(p_size.width) || p_size.height != Math::nearest_power_of_2_templated(p_size.height), data, "Image size must be a power of 2");
	ERR_FAIL_COND_V_MSG(p_area_light_textures.size() != p_area_light_atlas_texture_rects.size(), data, "Number of Texture2Ds and number of Rect2s must match");

	RD::TextureFormat tf;
	tf.format = RD::DATA_FORMAT_R8G8B8A8_UNORM;
	tf.width = p_size.width;
	tf.height = p_size.height;
	tf.mipmaps = p_mipmaps;
	tf.usage_bits = RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_CAN_COPY_TO_BIT | RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_CAN_COPY_FROM_BIT | RD::TEXTURE_USAGE_CAN_COPY_TO_BIT;
	tf.shareable_formats.push_back(RD::DATA_FORMAT_R8G8B8A8_UNORM);
	RID area_light_atlas_texture = RD::get_singleton()->texture_create(tf, RD::TextureView());
	RD::get_singleton()->texture_clear(area_light_atlas_texture, Color(0, 0, 0, 0), 0, p_mipmaps, 0, 1);

	for (int t_idx = 0; t_idx < p_area_light_textures.size(); t_idx++) {
		RID texture = p_area_light_textures[t_idx];
		Rect2 uv_rect = p_area_light_atlas_texture_rects[t_idx];
		uv_rect.position = uv_rect.position.clampf(0.0, 1.0);
		uv_rect.size = uv_rect.size.clamp(Vector2(0.0, 0.0), Vector2(1.0 - uv_rect.position.x, 1.0 - uv_rect.position.y));
		Vector<RID> blur_textures;
		RID prev_blur_texture;

		for (int i = 0; i < p_mipmaps; i++) {
			RID mip_tex = RD::get_singleton()->texture_create_shared_from_slice(RD::TextureView(), area_light_atlas_texture, 0, i);
			Vector<RID> fb;
			fb.push_back(mip_tex);
			RID mip_fb = RD::get_singleton()->framebuffer_create(fb);

			Vector2i mip_size = p_size / pow(2, i);
			Vector2i mip_tex_size = uv_rect.size * mip_size;
			Rect2i uv_recti = Rect2i(uv_rect.position * mip_size, uv_rect.size * mip_size);
			RID rd_texture = RendererRD::TextureStorage::get_singleton()->texture_get_rd_texture_for_sampling(texture);

			RD::TextureFormat tf_blur;
			tf_blur.format = RD::DATA_FORMAT_R8G8B8A8_UNORM;
			tf_blur.width = mip_tex_size.width;
			tf_blur.height = mip_tex_size.height;
			tf_blur.texture_type = RD::TEXTURE_TYPE_2D;
			tf_blur.usage_bits = RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_CAN_COPY_TO_BIT;
			RID blur_tex = RD::get_singleton()->texture_create(tf_blur, RD::TextureView());
			blur_textures.push_back(blur_tex);

			if (i == 0) {
				Vector<Color> cc;
				cc.push_back(Color(0, 0, 0, 0));
				RID shared_tex = RD::get_singleton()->texture_create_shared_from_slice(RD::TextureView(), blur_tex, 0, 0);
				Vector<RID> fb_vec;
				fb_vec.push_back(shared_tex);
				RID blur_fb = RD::get_singleton()->framebuffer_create(fb_vec);
				RD::DrawListID rescale_draw_list = RD::get_singleton()->draw_list_begin(blur_fb, RD::DRAW_CLEAR_ALL, cc);
				copy_effects->copy_to_atlas_fb(rd_texture, blur_fb, Rect2(Vector2(0.0, 0.0), Vector2(1.0, 1.0)), rescale_draw_list);
				RD::get_singleton()->draw_list_end();

				copy_effects->copy_to_fb_rect(blur_tex, mip_fb, uv_recti);
				prev_blur_texture = blur_tex;
			} else {
				Rect2i copy_rect = Rect2i(Vector2i(0, 0), mip_tex_size);
				if (RendererSceneRenderRD::get_singleton()->_render_buffers_can_be_storage()) {
					copy_effects->gaussian_blur(prev_blur_texture, blur_tex, copy_rect, mip_tex_size, true);
				} else {
					copy_effects->gaussian_blur_raster(prev_blur_texture, blur_tex, copy_rect, mip_tex_size);
				}
				copy_effects->copy_to_fb_rect(blur_tex, mip_fb, uv_recti, false, false, false, false, RID(), false, false, true);
				prev_blur_texture = blur_tex;
			}
		}
		for (int i = 0; i < blur_textures.size(); i++) { // start at one, don't free original texture
			RD::get_singleton()->free_rid(blur_textures[i]);
		}
	}

	data = RD::get_singleton()->texture_get_data(area_light_atlas_texture, 0);
	RD::get_singleton()->free_rid(area_light_atlas_texture);
	return data;
}

void RendererSceneRenderRD::sdfgi_set_debug_probe_select(const Vector3 &p_position, const Vector3 &p_dir) {
	gi.sdfgi_debug_probe_pos = p_position;
	gi.sdfgi_debug_probe_dir = p_dir;
}

RendererSceneRenderRD *RendererSceneRenderRD::singleton = nullptr;

bool RendererSceneRenderRD::is_vrs_supported() const {
	return RD::get_singleton()->has_feature(RD::SUPPORTS_ATTACHMENT_VRS);
}

bool RendererSceneRenderRD::is_dynamic_gi_supported() const {
	// usable by default (unless low end = true)
	return true;
}

bool RendererSceneRenderRD::is_volumetric_supported() const {
	// usable by default (unless low end = true)
	return true;
}

uint32_t RendererSceneRenderRD::get_max_elements() const {
	return GLOBAL_GET_CACHED(uint32_t, "rendering/limits/cluster_builder/max_clustered_elements");
}

RendererSceneRenderRD::RendererSceneRenderRD() {
	singleton = this;
}

void RendererSceneRenderRD::init() {
	max_cluster_elements = get_max_elements();
	RendererRD::LightStorage::get_singleton()->set_max_cluster_elements(max_cluster_elements);

	/* Forward ID */
	forward_id_storage = create_forward_id_storage();

	/* Register the include files we make available by default to our users */
	{
		ShaderIncludeDB::register_built_in_include_file("godot/decal_data_inc.glsl", decal_data_inc_shader_glsl);
		ShaderIncludeDB::register_built_in_include_file("godot/light_data_inc.glsl", light_data_inc_shader_glsl);
		ShaderIncludeDB::register_built_in_include_file("godot/scene_data_inc.glsl", scene_data_inc_shader_glsl);
	}

	/* SKY SHADER */

	sky.init();

	/* GI */

	if (is_dynamic_gi_supported()) {
		gi.init(&sky);
	}

	{ //decals
		RendererRD::TextureStorage::get_singleton()->set_max_decals(max_cluster_elements);
	}

	{ //lights
	}

	if (is_volumetric_supported()) {
		RendererRD::Fog::get_singleton()->init_fog_shader(RendererRD::LightStorage::get_singleton()->get_max_directional_lights(), get_roughness_layers(), is_using_radiance_octmap_array());
	}

	RSG::camera_attributes->camera_attributes_set_dof_blur_bokeh_shape(RSE::DOFBokehShape(int(GLOBAL_GET("rendering/camera/depth_of_field/depth_of_field_bokeh_shape"))));
	RSG::camera_attributes->camera_attributes_set_dof_blur_quality(RSE::DOFBlurQuality(int(GLOBAL_GET("rendering/camera/depth_of_field/depth_of_field_bokeh_quality"))), GLOBAL_GET("rendering/camera/depth_of_field/depth_of_field_use_jitter"));
	use_physical_light_units = GLOBAL_GET("rendering/lights_and_shadows/use_physical_light_units");

	screen_space_roughness_limiter = GLOBAL_GET("rendering/anti_aliasing/screen_space_roughness_limiter/enabled");
	screen_space_roughness_limiter_amount = GLOBAL_GET("rendering/anti_aliasing/screen_space_roughness_limiter/amount");
	screen_space_roughness_limiter_limit = GLOBAL_GET("rendering/anti_aliasing/screen_space_roughness_limiter/limit");
	glow_bicubic_upscale = int(GLOBAL_GET("rendering/environment/glow/upscale_mode")) > 0;

	directional_penumbra_shadow_kernel = memnew_arr(float, 128);
	directional_soft_shadow_kernel = memnew_arr(float, 128);
	penumbra_shadow_kernel = memnew_arr(float, 128);
	soft_shadow_kernel = memnew_arr(float, 128);
	positional_soft_shadow_filter_set_quality(RSE::ShadowQuality(int(GLOBAL_GET("rendering/lights_and_shadows/positional_shadow/soft_shadow_filter_quality"))));
	directional_soft_shadow_filter_set_quality(RSE::ShadowQuality(int(GLOBAL_GET("rendering/lights_and_shadows/directional_shadow/soft_shadow_filter_quality"))));

	environment_set_volumetric_fog_volume_size(GLOBAL_GET("rendering/environment/volumetric_fog/volume_size"), GLOBAL_GET("rendering/environment/volumetric_fog/volume_depth"));
	environment_set_volumetric_fog_filter_active(GLOBAL_GET("rendering/environment/volumetric_fog/use_filter"));
	fog_use_legacy_blending = GLOBAL_GET("rendering/environment/fog/use_legacy_blending");

	decals_set_filter(RSE::DecalFilter(int(GLOBAL_GET("rendering/textures/decals/filter"))));
	light_projectors_set_filter(RSE::LightProjectorFilter(int(GLOBAL_GET("rendering/textures/light_projectors/filter"))));
	lightmaps_set_bicubic_filter(GLOBAL_GET("rendering/lightmapping/lightmap_gi/use_bicubic_filter"));
	material_set_use_debanding(GLOBAL_GET("rendering/anti_aliasing/quality/use_debanding"));

	cull_argument.set_page_pool(&cull_argument_pool);

	bool can_use_storage = _render_buffers_can_be_storage();
	bool can_use_vrs = is_vrs_supported();
	BitField<RendererRD::CopyEffects::RasterEffects> raster_effects = {};
	if (!can_use_storage) {
		raster_effects.set_flag(RendererRD::CopyEffects::RASTER_EFFECT_COPY);
		raster_effects.set_flag(RendererRD::CopyEffects::RASTER_EFFECT_GAUSSIAN_BLUR);

		// This path can be used to redirect certain devices to use the raster version of the effect, either due to performance, lack of capabilities, or driver errors.
		bool use_raster_for_octmaps = false;

		// Compute octmap downsampler/filter/roughness shaders only support RGB10_A2 and RGBA16F;
		// redirect B10G11R11F (and any format lacking storage support) to the raster octmap path.
		RD::DataFormat preferred_color_format = _render_buffers_get_preferred_color_format();
		if ((preferred_color_format != RD::DATA_FORMAT_A2B10G10R10_UNORM_PACK32 && preferred_color_format != RD::DATA_FORMAT_R16G16B16A16_SFLOAT) || !RD::get_singleton()->texture_is_format_supported_for_usage(preferred_color_format, RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_STORAGE_BIT)) {
			use_raster_for_octmaps = true;
		}

		if (use_raster_for_octmaps) {
			raster_effects.set_flag(RendererRD::CopyEffects::RASTER_EFFECT_OCTMAP);
		}
	}

	bokeh_dof = memnew(RendererRD::BokehDOF(!can_use_storage));
	copy_effects = memnew(RendererRD::CopyEffects(raster_effects));
	debug_effects = memnew(RendererRD::DebugEffects);
	luminance = memnew(RendererRD::Luminance(!can_use_storage));
	smaa = memnew(RendererRD::SMAA);
	if (!can_use_storage) {
		combine_lut = memnew(RendererRD::CombineLUT);
		bilateral_grid = memnew(RendererRD::BilateralGrid);
		exposure_histogram = memnew(RendererRD::ExposureHistogram);
	}
	tone_mapper = memnew(RendererRD::ToneMapper(!can_use_storage));
	if (can_use_vrs) {
		vrs = memnew(RendererRD::VRS);
	}
	if (can_use_storage) {
		fsr = memnew(RendererRD::FSR);
	}
	mobile_taau = memnew(RendererRD::MobileTAAU);
#ifdef METAL_ENABLED
	mfx_spatial = memnew(RendererRD::MFXSpatialEffect);
#endif
	resolve_effects = memnew(RendererRD::Resolve(!can_use_storage));
}

RendererSceneRenderRD::~RendererSceneRenderRD() {
	HemioctCloudCache::shutdown();
	if (RD *rd = RD::get_singleton()) {
		for (uint32_t i = 0; i < PARTICLE_DEPTH_SLICE_CACHE_SIZE; ++i) {
			if (cached_particle_depth_slices[i].slice_texture.is_valid() && rd->texture_is_valid(cached_particle_depth_slices[i].slice_texture)) {
				rd->free_rid(cached_particle_depth_slices[i].slice_texture);
			}
			cached_particle_depth_slices[i] = CachedParticleDepthSlice();
		}
	}
	if (forward_id_storage) {
		memdelete(forward_id_storage);
	}

	if (bokeh_dof) {
		memdelete(bokeh_dof);
	}
	if (copy_effects) {
		memdelete(copy_effects);
	}
	if (debug_effects) {
		memdelete(debug_effects);
	}
	if (luminance) {
		memdelete(luminance);
	}
	if (smaa) {
		memdelete(smaa);
	}
	if (combine_lut) {
		memdelete(combine_lut);
	}
	if (lens_flare) {
		memdelete(lens_flare);
	}
	if (bilateral_grid) {
		memdelete(bilateral_grid);
	}
	if (exposure_histogram) {
		memdelete(exposure_histogram);
	}
	if (tone_mapper) {
		memdelete(tone_mapper);
	}
	if (vrs) {
		memdelete(vrs);
	}
	if (fsr) {
		memdelete(fsr);
	}
	if (motion_blur) {
		memdelete(motion_blur);
	}
	if (separate_translucency) {
		memdelete(separate_translucency);
	}
	if (mobile_taau) {
		memdelete(mobile_taau);
	}
#ifdef METAL_ENABLED
	if (mfx_spatial) {
		memdelete(mfx_spatial);
	}
#endif

	if (resolve_effects) {
		memdelete(resolve_effects);
	}

	if (sky.sky_scene_state.uniform_set.is_valid() && RD::get_singleton()->uniform_set_is_valid(sky.sky_scene_state.uniform_set)) {
		RD::get_singleton()->free_rid(sky.sky_scene_state.uniform_set);
	}

	if (is_dynamic_gi_supported()) {
		gi.free();
	}

	if (is_volumetric_supported()) {
		RendererRD::Fog::get_singleton()->free_fog_shader();
	}

	memdelete_arr(directional_penumbra_shadow_kernel);
	memdelete_arr(directional_soft_shadow_kernel);
	memdelete_arr(penumbra_shadow_kernel);
	memdelete_arr(soft_shadow_kernel);

	RSG::light_storage->directional_shadow_atlas_set_size(0);
	cull_argument.reset(); //avoid exit error
}

RID RendererSceneRenderRD::_acquire_particle_depth_slice_from_cache(
		RD *p_rd,
		CachedParticleDepthSlice *p_slots,
		uint32_t p_slot_count,
		uint64_t &r_cache_tick,
		RID p_src_depth,
		const RD::TextureFormat &p_src_fmt) {
	if (!p_rd || !p_slots || p_slot_count == 0u || p_src_depth.is_null()) {
		return RID();
	}
	++r_cache_tick;
	uint32_t hit_idx = UINT32_MAX;
	uint32_t free_idx = UINT32_MAX;
	uint32_t lru_idx = 0;
	uint64_t lru_tick = UINT64_MAX;
	for (uint32_t i = 0; i < p_slot_count; ++i) {
		CachedParticleDepthSlice &entry = p_slots[i];
		if (entry.slice_texture.is_valid() && !p_rd->texture_is_valid(entry.slice_texture)) {
			entry = CachedParticleDepthSlice();
		}
		if (entry.slice_texture.is_null()) {
			if (free_idx == UINT32_MAX) {
				free_idx = i;
			}
			continue;
		}
		if (entry.source_texture == p_src_depth &&
				entry.width == p_src_fmt.width &&
				entry.height == p_src_fmt.height &&
				entry.format == p_src_fmt.format &&
				entry.texture_type == p_src_fmt.texture_type &&
				entry.array_layers == p_src_fmt.array_layers) {
			hit_idx = i;
			break;
		}
		if (entry.last_used_tick < lru_tick) {
			lru_tick = entry.last_used_tick;
			lru_idx = i;
		}
	}
	if (hit_idx == UINT32_MAX) {
		const uint32_t target_idx = (free_idx != UINT32_MAX) ? free_idx : lru_idx;
		CachedParticleDepthSlice &slot = p_slots[target_idx];
		if (slot.slice_texture.is_valid() && p_rd->texture_is_valid(slot.slice_texture)) {
			p_rd->free_rid(slot.slice_texture);
		}
		slot = CachedParticleDepthSlice();
		const RID slice = p_rd->texture_create_shared_from_slice(RD::TextureView(), p_src_depth, 0u, 0u, 1u, RD::TEXTURE_SLICE_2D);
		if (slice.is_null()) {
			return RID();
		}
		slot.source_texture = p_src_depth;
		slot.slice_texture = slice;
		slot.width = p_src_fmt.width;
		slot.height = p_src_fmt.height;
		slot.format = p_src_fmt.format;
		slot.texture_type = p_src_fmt.texture_type;
		slot.array_layers = p_src_fmt.array_layers;
		hit_idx = target_idx;
	}
	p_slots[hit_idx].last_used_tick = r_cache_tick;
	return p_slots[hit_idx].slice_texture;
}

void RendererSceneRenderRD::capture_particle_scene_depth_snapshot(RD *p_rd, const RenderDataRD *p_render_data, bool p_is_reflection_probe, bool p_allow_back_depth) {
	if (!p_rd || !p_render_data || p_is_reflection_probe || p_render_data->render_buffers.is_null() || !copy_effects) {
		return;
	}
	Ref<RenderSceneBuffersRD> rb = p_render_data->render_buffers;
	const uint32_t view_count = p_render_data->scene_data ? MAX(p_render_data->scene_data->view_count, 1u) : MAX(rb->get_view_count(), 1u);
	if (view_count != 1u) {
		return;
	}
	RendererRD::ParticlesStorage *ps = RendererRD::ParticlesStorage::get_singleton();
	RendererRD::ParticlesCollisionSceneRD *collision_scene = ps ? ps->get_collision_scene_rd() : nullptr;
	if (!collision_scene) {
		return;
	}

	RID viewport = p_render_data->source_viewport.is_valid()
			? p_render_data->source_viewport
			: (p_render_data->get_native_camera_source().is_valid() ? p_render_data->get_native_camera_source()->get_viewport() : RID());
	if (viewport.is_null() && rb->get_render_target().is_valid()) {
		viewport = collision_scene->find_viewport_by_render_target(rb->get_render_target());
	}
	if (viewport.is_null()) {
		return;
	}

	const uint64_t frame_number = RSG::rasterizer ? RSG::rasterizer->get_frame_number() : 0u;
	if (!collision_scene->has_pending_depth_snapshot_request(viewport, frame_number)) {
		return;
	}

	const Size2i internal_size = rb->get_internal_size();
	if (internal_size.x < 2 || internal_size.y < 2) {
		return;
	}

	RID src_depth;
	if (p_allow_back_depth && rb->has_texture(RB_SCOPE_BUFFERS, RB_TEX_BACK_DEPTH)) {
		src_depth = rb->get_texture_slice(RB_SCOPE_BUFFERS, RB_TEX_BACK_DEPTH, 0u, 0u);
	} else if (rb->has_depth_texture()) {
		src_depth = rb->get_depth_texture(0u);
	}
	if (src_depth.is_null()) {
		return;
	}

	const RD::TextureFormat src_fmt = p_rd->texture_get_format(src_depth);
	RID src_depth_view = src_depth;
	if (src_fmt.format == RD::DATA_FORMAT_D32_SFLOAT_S8_UINT ||
			src_fmt.format == RD::DATA_FORMAT_D24_UNORM_S8_UINT ||
			src_fmt.format == RD::DATA_FORMAT_D16_UNORM_S8_UINT ||
			src_fmt.texture_type != RD::TEXTURE_TYPE_2D ||
			src_fmt.array_layers > 1u) {
		src_depth_view = _acquire_particle_depth_slice_from_cache(
				p_rd,
				cached_particle_depth_slices,
				PARTICLE_DEPTH_SLICE_CACHE_SIZE,
				particle_depth_slice_cache_tick,
				src_depth,
				src_fmt);
		if (src_depth_view.is_null()) {
			return;
		}
	}

	const bool wants_normal = collision_scene->has_pending_depth_snapshot_normal_request(viewport, frame_number);
	const RID src_normal = wants_normal ? _render_buffers_get_particle_collision_normal_texture(rb) : RID();

#if defined(ANDROID_ENABLED) || defined(IOS_ENABLED)
	// Mobile v24.1: Half-resolution collision depth snapshot (4x less bandwidth & VRAM;
	// particle depth collision uses ~0.45m slab tolerance and UV-scales by meta width/height).
	const uint32_t snap_w = MAX(2u, uint32_t(internal_size.x) / 2u);
	const uint32_t snap_h = MAX(2u, uint32_t(internal_size.y) / 2u);
#else
	const uint32_t snap_w = uint32_t(internal_size.x);
	const uint32_t snap_h = uint32_t(internal_size.y);
#endif

	Ref<RendererRD::ParticlesCollisionSceneRD::DepthSnapshotGeneration> dst_gen;
	if (collision_scene->prepare_viewport_depth_snapshot_target(
				viewport,
				snap_w,
				snap_h,
				rb->get_render_target(),
				dst_gen,
				src_normal.is_valid()) != OK ||
			dst_gen.is_null()) {
		return;
	}

	// When RB_TEX_BACK_DEPTH was already copied on this frame at matching R32_SFLOAT dimensions
	// (e.g. half-res on mobile or full-res on desktop), perform a direct GPU transfer copy into
	// dst_gen->depth_texture instead of launching a second redundant raster copy_to_fb_rect pass.
	// Preserves independent RID ownership on DepthSnapshotGeneration (safe across multi-viewport,
	// resize, active DepthReadLease lifetimes, and teardown).
	const bool can_direct_depth_copy = dst_gen->depth_texture.is_valid() &&
			src_depth_view == src_depth &&
			src_fmt.format == RD::DATA_FORMAT_R32_SFLOAT &&
			src_fmt.texture_type == RD::TEXTURE_TYPE_2D &&
			src_fmt.samples == RD::TEXTURE_SAMPLES_1 &&
			src_fmt.array_layers == 1u &&
			src_fmt.width == snap_w &&
			src_fmt.height == snap_h &&
			(src_fmt.usage_bits & RD::TEXTURE_USAGE_CAN_COPY_FROM_BIT) != 0u;
	bool depth_copied = false;
	if (can_direct_depth_copy) {
		depth_copied = (p_rd->texture_copy(
								src_depth_view,
								dst_gen->depth_texture,
								Vector3(0.0f, 0.0f, 0.0f),
								Vector3(0.0f, 0.0f, 0.0f),
								Vector3(float(snap_w), float(snap_h), 1.0f),
								0u,
								0u,
								0u,
								0u) == OK);
	}
	if (!depth_copied) {
		copy_effects->copy_to_fb_rect(
				src_depth_view,
				dst_gen->framebuffer_rid,
				Rect2i(0, 0, int(snap_w), int(snap_h)),
				false,
				false,
				false,
				false,
				RID(),
				false,
				false,
				/*p_linear=*/false,
				false,
				Rect2(),
				1.0f,
				/*p_bilinear_filtering=*/false);
	}

	bool has_normal_buffer = false;
	if (src_normal.is_valid() && dst_gen->normal_framebuffer_rid.is_valid()) {
		copy_effects->copy_to_fb_rect(
				src_normal,
				dst_gen->normal_framebuffer_rid,
				Rect2i(0, 0, int(snap_w), int(snap_h)),
				false,
				false,
				false,
				false,
				RID(),
				false,
				false,
				/*p_linear=*/false,
				false,
				Rect2(),
				1.0f,
				/*p_bilinear_filtering=*/false);
		has_normal_buffer = true;
	}

	Transform3D cam_transform;
	Projection cam_projection;
	float z_near = 0.0f;
	float z_far = 0.0f;
	if (p_render_data->scene_data) {
		cam_transform = p_render_data->scene_data->cam_transform;
		cam_projection = p_render_data->scene_data->get_cam_projection();
		z_near = p_render_data->scene_data->z_near;
		z_far = p_render_data->scene_data->z_far;
	}
	(void)collision_scene->finalize_viewport_depth_snapshot_target(
			viewport,
			dst_gen,
			cam_transform,
			cam_projection,
			z_near,
			z_far,
			frame_number,
			rb->get_render_target(),
			has_normal_buffer);
}

void RendererSceneRenderRD::dispatch_late_particle_collision_phase(RD *p_rd, const RenderDataRD *p_render_data, bool p_is_reflection_probe, bool p_allow_back_depth) {
	if (!p_rd || !p_render_data || p_is_reflection_probe || p_render_data->render_buffers.is_null()) {
		return;
	}
	capture_particle_scene_depth_snapshot(p_rd, p_render_data, p_is_reflection_probe, p_allow_back_depth);
	Ref<RenderSceneBuffersRD> rb = p_render_data->render_buffers;
	RID readable_depth;
	Size2i depth_size = rb->get_internal_size();
	if (p_allow_back_depth && rb->has_texture(RB_SCOPE_BUFFERS, RB_TEX_BACK_DEPTH)) {
		readable_depth = rb->get_texture(RB_SCOPE_BUFFERS, RB_TEX_BACK_DEPTH);
		const Size2i back_depth_size = rb->get_texture_slice_size(RB_SCOPE_BUFFERS, RB_TEX_BACK_DEPTH, 0);
		if (back_depth_size.x > 0 && back_depth_size.y > 0) {
			depth_size = back_depth_size;
		}
	} else if (rb->has_depth_texture()) {
		readable_depth = rb->get_depth_texture();
	}
	if (readable_depth.is_null() || depth_size.x <= 0 || depth_size.y <= 0) {
		return;
	}

	GDExtensionDeviceExit::LateTransparentDepthDescriptor desc;
	desc.viewport = p_render_data->source_viewport.is_valid()
			? p_render_data->source_viewport
			: (p_render_data->get_native_camera_source().is_valid() ? p_render_data->get_native_camera_source()->get_viewport() : RID());
	desc.depth_texture = readable_depth;
	desc.width = uint32_t(depth_size.x);
	desc.height = uint32_t(depth_size.y);
	desc.view_count = p_render_data->scene_data ? MAX(p_render_data->scene_data->view_count, 1u) : MAX(rb->get_view_count(), 1u);
	desc.reverse_z = true;
	desc.z_near = (p_render_data->scene_data && p_render_data->scene_data->z_near > 0.0f) ? p_render_data->scene_data->z_near : 0.05f;
	desc.z_far = (p_render_data->scene_data && p_render_data->scene_data->z_far > desc.z_near) ? p_render_data->scene_data->z_far : (desc.z_near + 4000.0f);
	desc.frame_number = RSG::rasterizer ? RSG::rasterizer->get_frame_number() : 0u;
	if (p_render_data->scene_data) {
		desc.camera_transform = p_render_data->scene_data->cam_transform;
		desc.camera_projection = p_render_data->scene_data->cam_projection;
	}

	late_particle_phase_dispatches.increment();
	GDExtensionDeviceExit::dispatch_late_transparent_depth_phase(*p_rd, desc);
}
