/**************************************************************************/
/*  render_forward_mobile.cpp                                             */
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

#include "render_forward_mobile.h"

#include "core/config/project_settings.h"
#include "core/extension/gdextension_scene_late_depth.h"
#include "servers/rendering/render_capture_test_hooks.h" // IWYU pragma: keep
#include "servers/rendering/renderer_rd/effects/exposure_histogram.h"
#include "servers/rendering/renderer_rd/effects/separate_translucency.h"

#ifdef TESTS_ENABLED
#include "core/os/os.h"
#endif

#include "servers/rendering/renderer_rd/forward_mobile/flora_tile_vis.h"
#include "servers/rendering/renderer_rd/framebuffer_cache_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/light_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/mesh_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/particles_collision_scene_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/particles_decal_bridge_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/particles_mesh_light_sort_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/particles_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/texture_storage.h"
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"
#include "servers/rendering/rendering_device.h"
#include "servers/rendering/rendering_server_default.h"
#include "servers/rendering/storage/environment_storage.h"
#include "servers/rendering/storage/ltc_lut.gen.h"

#include "modules/modules_enabled.gen.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>

#ifndef XR_DISABLED
#include "servers/xr/xr_interface.h"
#include "servers/xr/xr_server.h"
#endif

#include "modules/modules_enabled.gen.h" // IWYU pragma: keep
#ifdef MODULE_TEXTURE_STREAMING_ENABLED
#include "modules/texture_streaming/texture_streaming.h"
#endif

#define PRELOAD_PIPELINES_ON_SURFACE_CACHE_CONSTRUCTION 1

using namespace RendererSceneRenderImplementation;

RendererRD::ForwardID RenderForwardMobile::ForwardIDStorageMobile::allocate_forward_id(RendererRD::ForwardIDType p_type) {
	int32_t index = -1;
	for (uint32_t i = 0; i < forward_id_allocators[p_type].allocations.size(); i++) {
		if (forward_id_allocators[p_type].allocations[i] == false) {
			index = i;
			break;
		}
	}

	if (index == -1) {
		index = forward_id_allocators[p_type].allocations.size();
		forward_id_allocators[p_type].allocations.push_back(true);
		forward_id_allocators[p_type].map.push_back(0xFF);
		forward_id_allocators[p_type].last_pass.push_back(0);
	} else {
		forward_id_allocators[p_type].allocations[index] = true;
	}

	return index;
}
void RenderForwardMobile::ForwardIDStorageMobile::free_forward_id(RendererRD::ForwardIDType p_type, RendererRD::ForwardID p_id) {
	ERR_FAIL_INDEX(p_id, (RendererRD::ForwardID)forward_id_allocators[p_type].allocations.size());
	forward_id_allocators[p_type].allocations[p_id] = false;
}

void RenderForwardMobile::ForwardIDStorageMobile::map_forward_id(RendererRD::ForwardIDType p_type, RendererRD::ForwardID p_id, uint32_t p_index, uint64_t p_last_pass) {
	forward_id_allocators[p_type].map[p_id] = p_index;
	forward_id_allocators[p_type].last_pass[p_id] = p_last_pass;
}

void RenderForwardMobile::fill_push_constant_instance_indices(SceneState::InstanceData *p_instance_data, const GeometryInstanceForwardMobile *p_instance, ParticleLightDecalCounts *r_counts) {
	uint64_t current_frame = RSG::rasterizer->get_frame_number();
	uint8_t particle_omni_added = 0;
	uint8_t particle_spot_added = 0;
	uint8_t particle_decal_added = 0;

	p_instance_data->omni_lights[0] = 0xFFFFFFFF;
	p_instance_data->omni_lights[1] = 0xFFFFFFFF;

	uint32_t idx = 0;
	for (uint32_t i = 0; i < p_instance->omni_light_count; i++) {
		uint32_t ofs = idx < 4 ? 0 : 1;
		uint32_t shift = (idx & 0x3) << 3;
		uint32_t mask = ~(0xFF << shift);

		if (forward_id_storage_mobile->forward_id_allocators[RendererRD::FORWARD_ID_TYPE_OMNI_LIGHT].last_pass[p_instance->omni_lights[i]] == current_frame) {
			p_instance_data->omni_lights[ofs] &= mask;
			p_instance_data->omni_lights[ofs] |= uint32_t(forward_id_storage_mobile->forward_id_allocators[RendererRD::FORWARD_ID_TYPE_OMNI_LIGHT].map[p_instance->omni_lights[i]]) << shift;
			idx++;
		}
	}
	if (idx < uint32_t(MAX_RDL_CULL)) {
		if (const RendererRD::LightStorage *ls = RendererRD::LightStorage::get_singleton()) {
			uint32_t particle_indices[MAX_RDL_CULL] = {};
			const uint32_t p_count = ls->count_intersecting_particle_omni_lights(p_instance->transformed_aabb, particle_indices, uint32_t(MAX_RDL_CULL) - idx);
			for (uint32_t pi = 0; pi < p_count && idx < uint32_t(MAX_RDL_CULL); pi++) {
				uint32_t ofs = idx < 4 ? 0 : 1;
				uint32_t shift = (idx & 0x3) << 3;
				uint32_t mask = ~(0xFF << shift);
				p_instance_data->omni_lights[ofs] &= mask;
				p_instance_data->omni_lights[ofs] |= (particle_indices[pi] & 0xFFu) << shift;
				idx++;
				particle_omni_added++;
			}
		}
	}

	p_instance_data->spot_lights[0] = 0xFFFFFFFF;
	p_instance_data->spot_lights[1] = 0xFFFFFFFF;

	idx = 0;
	for (uint32_t i = 0; i < p_instance->spot_light_count; i++) {
		uint32_t ofs = idx < 4 ? 0 : 1;
		uint32_t shift = (idx & 0x3) << 3;
		uint32_t mask = ~(0xFF << shift);
		if (forward_id_storage_mobile->forward_id_allocators[RendererRD::FORWARD_ID_TYPE_SPOT_LIGHT].last_pass[p_instance->spot_lights[i]] == current_frame) {
			p_instance_data->spot_lights[ofs] &= mask;
			p_instance_data->spot_lights[ofs] |= uint32_t(forward_id_storage_mobile->forward_id_allocators[RendererRD::FORWARD_ID_TYPE_SPOT_LIGHT].map[p_instance->spot_lights[i]]) << shift;
			idx++;
		}
	}
	if (idx < uint32_t(MAX_RDL_CULL)) {
		if (const RendererRD::LightStorage *ls = RendererRD::LightStorage::get_singleton()) {
			uint32_t particle_indices[MAX_RDL_CULL] = {};
			const uint32_t p_count = ls->count_intersecting_particle_spot_lights(p_instance->transformed_aabb, particle_indices, uint32_t(MAX_RDL_CULL) - idx);
			for (uint32_t pi = 0; pi < p_count && idx < uint32_t(MAX_RDL_CULL); pi++) {
				uint32_t ofs = idx < 4 ? 0 : 1;
				uint32_t shift = (idx & 0x3) << 3;
				uint32_t mask = ~(0xFF << shift);
				p_instance_data->spot_lights[ofs] &= mask;
				p_instance_data->spot_lights[ofs] |= (particle_indices[pi] & 0xFFu) << shift;
				idx++;
				particle_spot_added++;
			}
		}
	}

	p_instance_data->area_lights[0] = 0xFFFFFFFF;
	p_instance_data->area_lights[1] = 0xFFFFFFFF;

	idx = 0;
	for (uint32_t i = 0; i < p_instance->area_light_count; i++) {
		uint32_t ofs = idx < 4 ? 0 : 1;
		uint32_t shift = (idx & 0x3) << 3;
		uint32_t mask = ~(0xFF << shift);
		if (forward_id_storage_mobile->forward_id_allocators[RendererRD::FORWARD_ID_TYPE_AREA_LIGHT].last_pass[p_instance->area_lights[i]] == current_frame) {
			p_instance_data->area_lights[ofs] &= mask;
			p_instance_data->area_lights[ofs] |= uint32_t(forward_id_storage_mobile->forward_id_allocators[RendererRD::FORWARD_ID_TYPE_AREA_LIGHT].map[p_instance->area_lights[i]]) << shift;
			idx++;
		}
	}

	p_instance_data->decals[0] = 0xFFFFFFFF;
	p_instance_data->decals[1] = 0xFFFFFFFF;

	// [B-220-A1] Volumetric/billboard particle instances should not receive projected surface decals.
	const bool allow_decals = !(p_instance->data && p_instance->data->base_type == RSE::INSTANCE_PARTICLES);
	if (allow_decals) {
		idx = 0;
		for (uint32_t i = 0; i < p_instance->decals_count; i++) {
			uint32_t ofs = idx < 4 ? 0 : 1;
			uint32_t shift = (idx & 0x3) << 3;
			uint32_t mask = ~(0xFF << shift);
			if (forward_id_storage_mobile->forward_id_allocators[RendererRD::FORWARD_ID_TYPE_DECAL].last_pass[p_instance->decals[i]] == current_frame) {
				p_instance_data->decals[ofs] &= mask;
				p_instance_data->decals[ofs] |= uint32_t(forward_id_storage_mobile->forward_id_allocators[RendererRD::FORWARD_ID_TYPE_DECAL].map[p_instance->decals[i]]) << shift;
				idx++;
			}
		}
		if (idx < uint32_t(MAX_RDL_CULL)) {
			if (const RendererRD::TextureStorage *ts = RendererRD::TextureStorage::get_singleton()) {
				uint32_t particle_decal_indices[MAX_RDL_CULL] = {};
				const uint32_t p_count = ts->count_intersecting_particle_decals(p_instance->transformed_aabb, particle_decal_indices, uint32_t(MAX_RDL_CULL) - idx);
				for (uint32_t pi = 0; pi < p_count && idx < uint32_t(MAX_RDL_CULL); pi++) {
					uint32_t ofs = idx < 4 ? 0 : 1;
					uint32_t shift = (idx & 0x3) << 3;
					uint32_t mask = ~(0xFF << shift);
					p_instance_data->decals[ofs] &= mask;
					p_instance_data->decals[ofs] |= (particle_decal_indices[pi] & 0xFFu) << shift;
					idx++;
					particle_decal_added++;
				}
			}
		}
	}

	if (r_counts) {
		r_counts->omni = particle_omni_added;
		r_counts->spot = particle_spot_added;
		r_counts->decal = particle_decal_added;
		r_counts->valid = true;
	}

	p_instance_data->reflection_probes[0] = 0xFFFFFFFF;
	p_instance_data->reflection_probes[1] = 0xFFFFFFFF;

	ForwardIDByMapSort sorted_reflection_probes[MAX_RDL_CULL];
	for (uint32_t i = 0; i < p_instance->reflection_probe_count; i++) {
		sorted_reflection_probes[i].forward_id = p_instance->reflection_probes[i];
		sorted_reflection_probes[i].map = forward_id_storage_mobile->forward_id_allocators[RendererRD::FORWARD_ID_TYPE_REFLECTION_PROBE].map[p_instance->reflection_probes[i]];
	}

	SortArray<ForwardIDByMapSort> sort_array;
	sort_array.sort(sorted_reflection_probes, p_instance->reflection_probe_count);

	idx = 0;
	for (uint32_t i = 0; i < p_instance->reflection_probe_count; i++) {
		uint32_t ofs = idx < 4 ? 0 : 1;
		uint32_t shift = (idx & 0x3) << 3;
		uint32_t mask = ~(0xFF << shift);
		if (forward_id_storage_mobile->forward_id_allocators[RendererRD::FORWARD_ID_TYPE_REFLECTION_PROBE].last_pass[sorted_reflection_probes[i].forward_id] == current_frame) {
			p_instance_data->reflection_probes[ofs] &= mask;
			p_instance_data->reflection_probes[ofs] |= uint32_t(forward_id_storage_mobile->forward_id_allocators[RendererRD::FORWARD_ID_TYPE_REFLECTION_PROBE].map[sorted_reflection_probes[i].forward_id]) << shift;
			idx++;
		}
	}
}

/* Render buffer */

void RenderForwardMobile::RenderBufferDataForwardMobile::free_data() {
	// this should already be done but JIC..
	if (render_buffers) {
		render_buffers->clear_context(RB_SCOPE_MOBILE);
	}
	half_res_alpha_used_this_frame = false;
	half_res_alpha_idle_frames = 0;
}

void RenderForwardMobile::RenderBufferDataForwardMobile::configure(RenderSceneBuffersRD *p_render_buffers) {
	if (render_buffers) {
		// JIC
		free_data();
	}

	render_buffers = p_render_buffers;
	ERR_FAIL_NULL(render_buffers); // Huh? really?
}

RID RendererSceneRenderImplementation::RenderForwardMobile::RenderBufferDataForwardMobile::get_motion_vectors_fb() {
	ERR_FAIL_NULL_V(render_buffers, RID());

	RendererRD::TextureStorage *texture_storage = RendererRD::TextureStorage::get_singleton();
	ERR_FAIL_NULL_V(texture_storage, RID());

	if (render_buffers->uses_multisample_motion()) {
		return FramebufferCacheRD::get_singleton()->get_cache_multiview(render_buffers->get_view_count(), render_buffers->get_velocity_buffer(true), render_buffers->get_depth_msaa());
	}
	RID velocity = render_buffers->get_velocity_buffer(false);
	RID velocity_depth = render_buffers->get_velocity_depth_buffer();
	if (velocity_depth.is_null()) {
		velocity_depth = render_buffers->get_depth_texture();
	}

	if (velocity.is_valid() && velocity_depth.is_valid()) {
		Vector<RID> textures;
		textures.push_back(velocity);
		textures.push_back(velocity_depth);

		Vector<RD::FramebufferPass> passes;
		RD::FramebufferPass pass;
		pass.color_attachments.push_back(0);
		pass.depth_attachment = 1;
		passes.push_back(pass);

		uint32_t view_count = render_buffers->get_view_count();

		return FramebufferCacheRD::get_singleton()->get_cache_multipass(textures, passes, view_count);
	}

	return RID();
}

RID RenderForwardMobile::RenderBufferDataForwardMobile::ensure_half_res_alpha_fb(RID &r_color_texture, RID &r_depth_texture, RID &r_depth_fb, Size2i &r_half_size) {
	r_color_texture = RID();
	r_depth_texture = RID();
	r_depth_fb = RID();
	r_half_size = Size2i();
	ERR_FAIL_NULL_V(render_buffers, RID());

	const Size2i internal_size = render_buffers->get_internal_size();
	if (internal_size.x < 2 || internal_size.y < 2) {
		return RID();
	}
	r_half_size = Size2i(MAX(1, internal_size.x / 2), MAX(1, internal_size.y / 2));

	static const StringName kHalfColorName("half_res_alpha_color");
	static const StringName kHalfDepthName("half_res_alpha_depth");

	RID color_tex;
	if (render_buffers->has_texture(RB_SCOPE_MOBILE, kHalfColorName)) {
		color_tex = render_buffers->get_texture(RB_SCOPE_MOBILE, kHalfColorName);
	} else {
		const uint32_t color_usage = RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT;
		color_tex = render_buffers->create_texture(RB_SCOPE_MOBILE, kHalfColorName, RD::DATA_FORMAT_R16G16B16A16_SFLOAT, color_usage, RD::TEXTURE_SAMPLES_1, r_half_size, 1, 1, true, true);
	}

	RID depth_tex;
	if (render_buffers->has_texture(RB_SCOPE_MOBILE, kHalfDepthName)) {
		depth_tex = render_buffers->get_texture(RB_SCOPE_MOBILE, kHalfDepthName);
	} else {
		const uint32_t depth_usage = RD::TEXTURE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT;
		// Half-res alpha explicitly excludes stencil-enabled shaders; prefer 4 B/px D32_SFLOAT
		// to avoid Metal's silent 8 B/px Depth32Float_Stencil8 promotion from D24_UNORM_S8_UINT.
		const RD::DataFormat depth_fmt = RD::get_singleton()->texture_is_format_supported_for_usage(RD::DATA_FORMAT_D32_SFLOAT, depth_usage)
				? RD::DATA_FORMAT_D32_SFLOAT
				: RenderSceneBuffersRD::get_depth_format(false, false, false);
		depth_tex = render_buffers->create_texture(RB_SCOPE_MOBILE, kHalfDepthName, depth_fmt, depth_usage, RD::TEXTURE_SAMPLES_1, r_half_size, 1, 1, true, true);
	}

	if (color_tex.is_null() || depth_tex.is_null()) {
		return RID();
	}

	r_color_texture = color_tex;
	r_depth_texture = depth_tex;
	r_depth_fb = FramebufferCacheRD::get_singleton()->get_cache(depth_tex);
	half_res_alpha_used_this_frame = true;
	half_res_alpha_idle_frames = 0;
	return FramebufferCacheRD::get_singleton()->get_cache(color_tex, depth_tex);
}

void RenderForwardMobile::RenderBufferDataForwardMobile::tick_half_res_alpha_idle() {
	if (half_res_alpha_used_this_frame) {
		half_res_alpha_used_this_frame = false;
		half_res_alpha_idle_frames = 0;
		return;
	}
	if (!render_buffers) {
		return;
	}
	static const StringName kHalfColorName("half_res_alpha_color");
	static const StringName kHalfDepthName("half_res_alpha_depth");
	if (!render_buffers->has_texture(RB_SCOPE_MOBILE, kHalfColorName) &&
			!render_buffers->has_texture(RB_SCOPE_MOBILE, kHalfDepthName)) {
		half_res_alpha_idle_frames = 0;
		return;
	}
	constexpr uint32_t kHalfResAlphaIdleReleaseFrames = 120u;
	if (++half_res_alpha_idle_frames >= kHalfResAlphaIdleReleaseFrames) {
		render_buffers->clear_texture(RB_SCOPE_MOBILE, kHalfColorName);
		render_buffers->clear_texture(RB_SCOPE_MOBILE, kHalfDepthName);
		half_res_alpha_idle_frames = 0;
	}
}

RID RenderForwardMobile::RenderBufferDataForwardMobile::get_color_fbs(FramebufferConfigType p_config_type, bool p_resolve_depth) {
	ERR_FAIL_NULL_V(render_buffers, RID());

	RendererRD::TextureStorage *texture_storage = RendererRD::TextureStorage::get_singleton();
	ERR_FAIL_NULL_V(texture_storage, RID());

	// We use our framebuffer cache here instead of building these in RenderBufferDataForwardMobile::configure
	// This approach ensures we only build the framebuffers we actually need for this viewport.
	// In the (near) future this means that if we cycle through a texture chain for our render target, we'll also support
	// this.

	RSE::ViewportMSAA msaa_3d = render_buffers->get_msaa_3d();
	bool use_msaa = msaa_3d != RSE::VIEWPORT_MSAA_DISABLED;

	uint32_t view_count = render_buffers->get_view_count();

	RID vrs_texture;
#ifndef XR_DISABLED
	if (render_buffers->get_vrs_mode() == RSE::VIEWPORT_VRS_XR) {
		Ref<XRInterface> interface = XRServer::get_singleton()->get_primary_interface();
		if (interface.is_valid() && RD::get_singleton()->vrs_get_method() == RD::VRS_METHOD_FRAGMENT_DENSITY_MAP && interface->get_vrs_texture_format() == XRInterface::XR_VRS_TEXTURE_FORMAT_FRAGMENT_DENSITY_MAP) {
			vrs_texture = interface->get_vrs_texture();
		}
	}
#endif // XR_DISABLED
	if (vrs_texture.is_null() && render_buffers->has_texture(RB_SCOPE_VRS, RB_TEXTURE)) {
		vrs_texture = render_buffers->get_texture(RB_SCOPE_VRS, RB_TEXTURE);
	}

	Vector<RID> textures;
	int color_buffer_id = 0;
	int depth_buffer_id = 1;
	if (p_config_type == FB_CONFIG_RENDER_AND_POST_PASS && vrs_texture.is_valid() && texture_storage->render_target_is_subsampled_enabled(render_buffers->get_render_target())) {
		textures.push_back(use_msaa ? render_buffers->get_color_msaa_subsampled() : render_buffers->get_color_subsampled()); // 0 - color buffer.
		textures.push_back(use_msaa ? render_buffers->get_depth_msaa_subsampled() : render_buffers->get_depth_subsampled()); // 1 - depth buffer.
	} else {
		textures.push_back(use_msaa ? render_buffers->get_color_msaa() : render_buffers->get_internal_texture()); // 0 - color buffer.
		textures.push_back(use_msaa ? render_buffers->get_depth_msaa() : render_buffers->get_depth_texture()); // 1 - depth buffer.
	}
	if (vrs_texture.is_valid()) {
		textures.push_back(vrs_texture); // 2 - vrs texture.
	}
	if (use_msaa) {
		color_buffer_id = textures.size();
		textures.push_back(render_buffers->get_internal_texture()); // Color buffer for resolve.
	}
	if (use_msaa && p_resolve_depth) {
		depth_buffer_id = textures.size();
		textures.push_back(render_buffers->get_depth_texture()); // Depth buffer for resolve.
	}

	// Now define our subpasses.
	Vector<RD::FramebufferPass> passes;

	switch (p_config_type) {
		case FB_CONFIG_RENDER_PASS: {
			RD::FramebufferPass pass;
			pass.color_attachments.push_back(0);
			pass.depth_attachment = 1;

			if (use_msaa) {
				// Add color resolve.
				pass.resolve_attachments.push_back(color_buffer_id);

				if (p_resolve_depth) {
					// Add depth resolve.
					pass.depth_resolve_attachment = depth_buffer_id;
				}
			}
			passes.push_back(pass);

			return FramebufferCacheRD::get_singleton()->get_cache_multipass(textures, passes, view_count);
		} break;

		case FB_CONFIG_RENDER_AND_POST_PASS: {
			Size2i target_size = render_buffers->get_target_size();
			Size2i internal_size = render_buffers->get_internal_size();

			// Can't do our blit pass if resolutions don't match, this should already have been checked.
			ERR_FAIL_COND_V(target_size != internal_size, RID());

			RD::FramebufferPass pass;
			pass.color_attachments.push_back(0);
			pass.depth_attachment = 1;

			if (use_msaa) {
				// Add color resolve.
				pass.resolve_attachments.push_back(color_buffer_id);

				if (p_resolve_depth) {
					// Add depth resolve.
					pass.depth_resolve_attachment = depth_buffer_id;
				}
			}

			passes.push_back(pass);

			// Add blit to 2D pass.
			RID render_target = render_buffers->get_render_target();
			ERR_FAIL_COND_V(render_target.is_null(), RID());
			RID target_buffer;
			if (view_count > 1 || texture_storage->render_target_get_msaa(render_target) == RSE::VIEWPORT_MSAA_DISABLED) {
				target_buffer = texture_storage->render_target_get_rd_texture(render_target);
			} else {
				target_buffer = texture_storage->render_target_get_rd_texture_msaa(render_target);
				texture_storage->render_target_set_msaa_needs_resolve(render_target, true); // Make sure this gets resolved.
			}
			ERR_FAIL_COND_V(target_buffer.is_null(), RID());

			int target_buffer_id = textures.size();
			textures.push_back(target_buffer); // Target buffer.

			RD::FramebufferPass blit_pass;
			blit_pass.input_attachments.push_back(color_buffer_id); // Read from our (resolved) color buffer.
			blit_pass.color_attachments.push_back(target_buffer_id); // Write into our target buffer.
			// This doesn't need VRS or depth.
			passes.push_back(blit_pass);

			return FramebufferCacheRD::get_singleton()->get_cache_multipass(textures, passes, view_count);
		} break;
		default:
			break;
	};

	return RID();
}

RID RenderForwardMobile::reflection_probe_create_framebuffer(RID p_color, RID p_depth) {
	// Our attachments
	Vector<RID> attachments;
	attachments.push_back(p_color); // 0
	attachments.push_back(p_depth); // 1

	return RD::get_singleton()->framebuffer_create(attachments);
}

void RenderForwardMobile::setup_render_buffer_data(Ref<RenderSceneBuffersRD> p_render_buffers) {
	Ref<RenderBufferDataForwardMobile> data;
	data.instantiate();

	p_render_buffers->set_custom_data(RB_SCOPE_MOBILE, data);
}

void RenderForwardMobile::mesh_generate_pipelines(RID p_mesh, bool p_background_compilation) {
	RendererRD::MaterialStorage *material_storage = RendererRD::MaterialStorage::get_singleton();
	RendererRD::MeshStorage *mesh_storage = RendererRD::MeshStorage::get_singleton();
	RID shadow_mesh = mesh_storage->mesh_get_shadow_mesh(p_mesh);
	uint32_t surface_count = 0;
	const RID *materials = mesh_storage->mesh_get_surface_count_and_materials(p_mesh, surface_count);
	Vector<ShaderPipelinePair> pipeline_pairs;
	for (uint32_t i = 0; i < surface_count; i++) {
		if (materials[i].is_null()) {
			continue;
		}

		void *mesh_surface = mesh_storage->mesh_get_surface(p_mesh, i);
		void *mesh_surface_shadow = mesh_surface;
		SceneShaderForwardMobile::MaterialData *material = static_cast<SceneShaderForwardMobile::MaterialData *>(material_storage->material_get_data(materials[i], RendererRD::MaterialStorage::SHADER_TYPE_3D));
		if (material == nullptr || !material->shader_data->is_valid()) {
			continue;
		}

		SceneShaderForwardMobile::ShaderData *shader = material->shader_data;
		SceneShaderForwardMobile::ShaderData *shader_shadow = shader;
		if (material->shader_data->uses_shared_shadow_material()) {
			SceneShaderForwardMobile::MaterialData *material_shadow = static_cast<SceneShaderForwardMobile::MaterialData *>(material_storage->material_get_data(scene_shader.default_material, RendererRD::MaterialStorage::SHADER_TYPE_3D));
			if (material_shadow != nullptr) {
				shader_shadow = material_shadow->shader_data;
				if (shadow_mesh.is_valid() && !mesh_storage->mesh_surface_is_external(mesh_surface)) {
					mesh_surface_shadow = mesh_storage->mesh_get_surface(shadow_mesh, i);
				}
			}
		}

		if (!shader->is_valid()) {
			continue;
		}

		SurfacePipelineData surface;
		surface.mesh_surface = mesh_surface;
		surface.mesh_surface_shadow = mesh_surface_shadow;
		surface.shader = shader;
		surface.shader_shadow = shader_shadow;
		surface.instanced = mesh_storage->mesh_needs_instance(p_mesh, true);
		surface.uses_opaque = !material->shader_data->uses_alpha_pass();
		surface.uses_transparent = material->shader_data->uses_alpha_pass();
		surface.uses_depth = surface.uses_opaque || (surface.uses_transparent && material->shader_data->uses_depth_in_alpha_pass());
		surface.can_use_lightmap = mesh_storage->mesh_surface_get_format(mesh_surface) & RSE::ARRAY_FORMAT_TEX_UV2;
		_mesh_compile_pipelines_for_surface(surface, global_pipeline_data_required, RSE::PIPELINE_SOURCE_MESH, &pipeline_pairs);
	}

	// Try to wait for all the pipelines that were compiled. This will force the loader to wait on all ubershader pipelines to be ready.
	if (!p_background_compilation && !pipeline_pairs.is_empty()) {
		for (ShaderPipelinePair pair : pipeline_pairs) {
			pair.first->pipeline_hash_map.wait_for_pipeline(pair.second.hash());
		}
	}
}

uint32_t RenderForwardMobile::get_pipeline_compilations(RSE::PipelineSource p_source) {
	return scene_shader.get_pipeline_compilations(p_source);
}

void RenderForwardMobile::enable_features(BitField<FeatureBits> p_feature_bits) {
	if (p_feature_bits.has_flag(FEATURE_FP32_BIT)) {
		scene_shader.enable_fp32_shader_group();
	}

	if (p_feature_bits.has_flag(FEATURE_FP16_BIT)) {
		scene_shader.enable_fp16_shader_group();
	}

	if (p_feature_bits.has_flag(FEATURE_MULTIVIEW_BIT)) {
		scene_shader.enable_multiview_shader_group();
	}

	if (p_feature_bits.has_flag(FEATURE_VRS_BIT)) {
		gi.enable_vrs_shader_group();
	}
}

String RenderForwardMobile::get_name() const {
	return "forward_mobile";
}

bool RenderForwardMobile::free(RID p_rid) {
	if (RendererSceneRenderRD::free(p_rid)) {
		return true;
	}
	return false;
}

void RenderForwardMobile::update() {
	RendererSceneRenderRD::update();
	_update_global_pipeline_data_requirements_from_project();
	_update_global_pipeline_data_requirements_from_light_storage();
}

/* Render functions */

RD::DataFormat RenderForwardMobile::_render_buffers_get_preferred_color_format() {
	// Using 32bit buffers enables AFBC on mobile devices which should have a definite performance improvement (MALI G710 and newer support this on 64bit RTs)
	return RD::DATA_FORMAT_A2B10G10R10_UNORM_PACK32;
}

bool RenderForwardMobile::_render_buffers_can_be_storage() {
	// Doesn't support storage
	return false;
}

RID RenderForwardMobile::_setup_render_pass_uniform_set(RenderListType p_render_list, const RenderDataRD *p_render_data, bool p_is_multiview, RID p_radiance_texture, const RendererRD::MaterialStorage::Samplers &p_samplers, bool p_use_directional_shadow_atlas, uint32_t p_pass_offset, Error *p_error, Vector<RD::Uniform> *p_native_sources, RID p_scene_ubo_override) {
	if (p_native_sources) {
#ifdef MODULE_TEXTURE_STREAMING_ENABLED
		if (p_error) {
			*p_error = ERR_UNAVAILABLE;
		}
		return RID();
#endif
		if (!p_error) {
			return RID();
		}
		if (!RD::get_singleton() || !RD::get_singleton()->native_immutable_is_render_thread()) {
			*p_error = ERR_UNAUTHORIZED;
			return RID();
		}
		*p_error = OK;
		if (p_render_list < 0 || p_render_list >= RENDER_LIST_MAX || scene_state.instance_buffer[p_render_list]._get_if_ready(0u).is_null()) {
			*p_error = ERR_BUSY;
			return RID();
		}
		if (scene_state.uniform_buffers._get_if_ready(uint32_t(0u - p_pass_offset)).is_null()) {
			*p_error = ERR_BUSY;
			return RID();
		}
	}

	RendererRD::LightStorage *light_storage = RendererRD::LightStorage::get_singleton();
	RendererRD::TextureStorage *texture_storage = RendererRD::TextureStorage::get_singleton();

	bool is_multiview = p_is_multiview;

	Ref<RenderBufferDataForwardMobile> rb_data;
	Ref<RenderSceneBuffersRD> rb;
	if (p_render_data && p_render_data->render_buffers.is_valid()) {
		rb = p_render_data->render_buffers;
		if (rb->has_custom_data(RB_SCOPE_MOBILE)) {
			// Our forward mobile custom data buffer will only be available when we're rendering our normal view.
			// This will not be available when rendering reflection probes.
			rb_data = rb->get_custom_data(RB_SCOPE_MOBILE);
		}
	}

	// default render buffer and scene state uniform set
	// loaded into set 1

	thread_local LocalVector<RD::Uniform> uniforms;
	uniforms.clear();
	RD::Uniform plate(RD::UNIFORM_TYPE_TEXTURE, 47, Vector<RID>({ RenderSceneDataRD::cloud_plate_resources(p_render_data ? p_render_data->environment : RID()) }));
	uniforms.push_back(plate);
	for (int eye = 0; eye < 2; eye++) {
		RD::Uniform ap_texture;
		ap_texture.binding = 27 + eye;
		ap_texture.uniform_type = RD::UNIFORM_TYPE_TEXTURE;
		ap_texture.append_id(p_render_data ? aerial_perspective.get_texture(eye) : texture_storage->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_3D_BLACK));
		uniforms.push_back(ap_texture);
	}

	{
		RD::Uniform u;
		u.binding = 0;
		u.uniform_type = RD::UNIFORM_TYPE_UNIFORM_BUFFER_DYNAMIC;
		// Negative on purpose. We've created multiple uniform_buffers by calling prepare_for_upload()
		// many times in a row, now we must reference those.
		// We use 0u - p_pass_offset instead of -p_pass_offset to make MSVC warnings shut up.
		// See the "Tricks" section of MultiUmaBuffer documentation.
		u.append_id(p_scene_ubo_override.is_valid() ? p_scene_ubo_override : scene_state.uniform_buffers._get(uint32_t(0u - p_pass_offset)));
		uniforms.push_back(u);
	}

	{
		RD::Uniform u;
		u.binding = 1;
		u.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER_DYNAMIC;
		if (scene_state.instance_buffer[p_render_list].get_size(0u) == 0u) {
			if (p_native_sources) {
				*p_error = ERR_BUSY;
				return RID();
			}
			// Any buffer will do since it's not used, so just create one.
			// We can't use scene_shader.default_vec4_xform_buffer because it's not dynamic.
			scene_state.instance_buffer[p_render_list].set_storage_size(0u, INSTANCE_DATA_BUFFER_MIN_SIZE * sizeof(SceneState::InstanceData));
			scene_state.instance_buffer[p_render_list].prepare_for_upload();
		}
		RID instance_buffer = scene_state.instance_buffer[p_render_list]._get(0u);
		if (p_error && instance_buffer.is_null()) {
			*p_error = ERR_CANT_CREATE;
			return RID();
		}
		u.append_id(instance_buffer);
		uniforms.push_back(u);
	}

	{
		RID radiance_texture;
		if (p_radiance_texture.is_valid()) {
			radiance_texture = p_radiance_texture;
		} else {
			radiance_texture = texture_storage->texture_rd_get_default(is_using_radiance_octmap_array() ? RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_2D_ARRAY_BLACK : RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_BLACK);
		}
		RD::Uniform u;
		u.binding = 2;
		u.uniform_type = RD::UNIFORM_TYPE_TEXTURE;
		u.append_id(radiance_texture);
		uniforms.push_back(u);
		RID next_radiance;
		if (p_render_data && p_render_data->environment.is_valid()) {
			next_radiance = sky.sky_get_next_radiance_texture_rd(environment_get_sky(p_render_data->environment), p_render_data->reflection_probe.is_valid());
		}
		RD::Uniform next;
		next.binding = 26;
		next.uniform_type = RD::UNIFORM_TYPE_TEXTURE;
		next.append_id(next_radiance.is_valid() ? next_radiance : radiance_texture);
		uniforms.push_back(next);
	}

	{
		RID ref_texture = (p_render_data && p_render_data->reflection_atlas.is_valid()) ? light_storage->reflection_atlas_get_texture(p_render_data->reflection_atlas) : RID();
		RD::Uniform u;
		u.binding = 3;
		u.uniform_type = RD::UNIFORM_TYPE_TEXTURE;
		if (ref_texture.is_valid()) {
			u.append_id(ref_texture);
		} else {
			u.append_id(texture_storage->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_2D_ARRAY_BLACK));
		}
		uniforms.push_back(u);
	}

	{
		RD::Uniform u;
		u.binding = 4;
		u.uniform_type = RD::UNIFORM_TYPE_TEXTURE;
		RID texture;
		if (p_render_data && p_render_data->shadow_atlas.is_valid()) {
			texture = light_storage->shadow_atlas_get_texture(p_render_data->shadow_atlas);
		}
		if (!texture.is_valid()) {
			texture = texture_storage->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_DEPTH);
		}
		u.append_id(texture);
		uniforms.push_back(u);
	}
	{
		RD::Uniform u;
		u.binding = 5;
		u.uniform_type = RD::UNIFORM_TYPE_TEXTURE;
		if (p_use_directional_shadow_atlas && light_storage->directional_shadow_get_texture().is_valid()) {
			u.append_id(light_storage->directional_shadow_get_texture());
		} else {
			u.append_id(texture_storage->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_DEPTH));
		}
		uniforms.push_back(u);
	}

	/* we have limited ability to keep textures like this so we're moving this to a set we change before drawing geometry and just pushing the needed texture in */
	{
		Vector<RID> textures;
		textures.resize(scene_state.max_lightmaps * 2);

		RID default_tex = texture_storage->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_2D_ARRAY_WHITE);
		for (uint32_t i = 0; i < scene_state.max_lightmaps * 2; i++) {
			uint32_t current_lightmap_index = i < scene_state.max_lightmaps ? i : i - scene_state.max_lightmaps;

			if (p_render_data && current_lightmap_index < p_render_data->lightmaps->size()) {
				RID base = light_storage->lightmap_instance_get_lightmap((*p_render_data->lightmaps)[current_lightmap_index]);
				RID texture;

				if (i < scene_state.max_lightmaps) {
					// Lightmap
					texture = light_storage->lightmap_get_texture(base);
				} else {
					// Shadowmask
					texture = light_storage->shadowmask_get_texture(base);
				}

				if (texture.is_valid()) {
					RID rd_texture = texture_storage->texture_get_rd_texture(texture);
					textures.write[i] = rd_texture;
					continue;
				}
			}

			textures.write[i] = default_tex;
		}
		RD::Uniform u(RD::UNIFORM_TYPE_TEXTURE, 6, textures);
		uniforms.push_back(u);
	}

	/*
	{
		RD::Uniform u;
		u.binding = 7;
		u.uniform_type = RD::UNIFORM_TYPE_TEXTURE;
		u.ids.resize(MAX_VOXEL_GI_INSTANCESS);
		RID default_tex = texture_storage->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_3D_WHITE);
		for (int i = 0; i < MAX_VOXEL_GI_INSTANCESS; i++) {
			if (i < (int)p_voxel_gi_instances.size()) {
				RID tex = gi.voxel_gi_instance_get_texture(p_voxel_gi_instances[i]);
				if (!tex.is_valid()) {
					tex = default_tex;
				}
				u.ids.write[i] = tex;
			} else {
				u.ids.write[i] = default_tex;
			}
		}

		uniforms.push_back(u);
	}
	*/

	{
		RD::Uniform u;
		u.binding = 9;
		u.uniform_type = RD::UNIFORM_TYPE_TEXTURE;
		RID texture;
		if (rb.is_valid() && rb->has_texture(RB_SCOPE_BUFFERS, RB_TEX_BACK_DEPTH)) {
			texture = rb->get_texture(RB_SCOPE_BUFFERS, RB_TEX_BACK_DEPTH);
		} else if (is_multiview) {
			texture = texture_storage->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_2D_ARRAY_DEPTH);
		} else {
			texture = texture_storage->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_DEPTH);
		}
		u.append_id(texture);
		uniforms.push_back(u);
	}
	{
		RD::Uniform u;
		u.binding = 10;
		u.uniform_type = RD::UNIFORM_TYPE_TEXTURE;
		RID texture = rb_data.is_valid() ? rb->get_back_buffer_texture() : RID();
		if (texture.is_null()) {
			if (is_multiview) {
				texture = texture_storage->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_2D_ARRAY_DEPTH);
			} else {
				texture = texture_storage->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_BLACK);
			}
		}
		u.append_id(texture);
		uniforms.push_back(u);
	}

	{
		RD::Uniform u;
		u.binding = 11;
		u.uniform_type = RD::UNIFORM_TYPE_SAMPLER;
		RID sampler;
		switch (decals_get_filter()) {
			case RSE::DECAL_FILTER_NEAREST: {
				sampler = p_samplers.get_sampler(RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
			} break;
			case RSE::DECAL_FILTER_LINEAR: {
				sampler = p_samplers.get_sampler(RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
			} break;
			case RSE::DECAL_FILTER_NEAREST_MIPMAPS: {
				sampler = p_samplers.get_sampler(RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST_WITH_MIPMAPS, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
			} break;
			case RSE::DECAL_FILTER_LINEAR_MIPMAPS: {
				sampler = p_samplers.get_sampler(RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR_WITH_MIPMAPS, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
			} break;
			case RSE::DECAL_FILTER_NEAREST_MIPMAPS_ANISOTROPIC: {
				sampler = p_samplers.get_sampler(RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST_WITH_MIPMAPS_ANISOTROPIC, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
			} break;
			case RSE::DECAL_FILTER_LINEAR_MIPMAPS_ANISOTROPIC: {
				sampler = p_samplers.get_sampler(RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR_WITH_MIPMAPS_ANISOTROPIC, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
			} break;
		}

		u.append_id(sampler);
		uniforms.push_back(u);
	}

	{
		RD::Uniform u;
		u.binding = 12;
		u.uniform_type = RD::UNIFORM_TYPE_SAMPLER;
		RID sampler;
		switch (light_projectors_get_filter()) {
			case RSE::LIGHT_PROJECTOR_FILTER_NEAREST: {
				sampler = p_samplers.get_sampler(RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
			} break;
			case RSE::LIGHT_PROJECTOR_FILTER_LINEAR: {
				sampler = p_samplers.get_sampler(RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
			} break;
			case RSE::LIGHT_PROJECTOR_FILTER_NEAREST_MIPMAPS: {
				sampler = p_samplers.get_sampler(RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST_WITH_MIPMAPS, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
			} break;
			case RSE::LIGHT_PROJECTOR_FILTER_LINEAR_MIPMAPS: {
				sampler = p_samplers.get_sampler(RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR_WITH_MIPMAPS, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
			} break;
			case RSE::LIGHT_PROJECTOR_FILTER_NEAREST_MIPMAPS_ANISOTROPIC: {
				sampler = p_samplers.get_sampler(RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST_WITH_MIPMAPS_ANISOTROPIC, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
			} break;
			case RSE::LIGHT_PROJECTOR_FILTER_LINEAR_MIPMAPS_ANISOTROPIC: {
				sampler = p_samplers.get_sampler(RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR_WITH_MIPMAPS_ANISOTROPIC, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
			} break;
		}

		u.append_id(sampler);
		uniforms.push_back(u);
	}

	p_samplers.append_uniforms(uniforms, 13);

#ifdef MODULE_TEXTURE_STREAMING_ENABLED
	{
		RD::Uniform u;
		u.binding = 25;
		u.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
		RID instance_buffer = TextureStreaming::get_singleton()->feedback_buffer_get_uniform_rid();
		if (instance_buffer.is_null()) {
			instance_buffer = scene_shader.default_material_feedback_buffer;
		}
		u.append_id(instance_buffer);
		uniforms.push_back(u);
	}
#endif // MODULE_TEXTURE_STREAMING_ENABLED

	uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 43, RendererRD::ExposureHistogram::shading_texture(p_render_data && p_render_data->reflection_probe.is_null() ? rb : Ref<RenderSceneBuffersRD>())));

	if (p_native_sources) {
		Vector<RD::Uniform> sources;
		if (sources.resize(uniforms.size()) != OK) {
			*p_error = ERR_OUT_OF_MEMORY;
			return RID();
		}
		for (uint32_t i = 0; i < uniforms.size(); i++) {
			sources.write[i] = uniforms[i];
		}
		*p_native_sources = std::move(sources);
		return RID(); // Source collection has no UniformSet identity.
	}

	const RID uniform_set = UniformSetCacheRD::get_singleton()->get_cache_vec(scene_shader.default_shader_rd, RENDER_PASS_UNIFORM_SET, uniforms);
	if (p_error && uniform_set.is_null()) {
		*p_error = ERR_CANT_CREATE;
	}
	return uniform_set;
}

void RenderForwardMobile::_setup_lightmaps(const RenderDataRD *p_render_data, const PagedArray<RID> &p_lightmaps, const Transform3D &p_cam_transform) {
	RendererRD::LightStorage *light_storage = RendererRD::LightStorage::get_singleton();

	// This probably needs to change...
	scene_state.lightmaps_used = 0;
	for (int i = 0; i < (int)p_lightmaps.size(); i++) {
		if (i >= (int)scene_state.max_lightmaps) {
			break;
		}

		RID lightmap = light_storage->lightmap_instance_get_lightmap(p_lightmaps[i]);

		// Transform (for directional lightmaps).
		Basis to_lm = light_storage->lightmap_instance_get_transform(p_lightmaps[i]).basis.inverse() * p_cam_transform.basis;
		to_lm = to_lm.inverse().transposed(); //will transform normals
		RendererRD::MaterialStorage::store_transform_3x3(to_lm, scene_state.lightmaps[i].normal_xform_and_specular_intensity);

		// Light texture size.
		Vector2i lightmap_size = light_storage->lightmap_get_light_texture_size(lightmap);
		scene_state.lightmaps[i].texture_size[0] = lightmap_size[0];
		scene_state.lightmaps[i].texture_size[1] = lightmap_size[1];

		// Exposure.
		scene_state.lightmaps[i].exposure_normalization = 1.0;
		scene_state.lightmaps[i].flags = light_storage->lightmap_get_shadowmask_mode(lightmap);
		if (p_render_data->camera_attributes.is_valid()) {
			float baked_exposure = light_storage->lightmap_get_baked_exposure_normalization(lightmap);
			float enf = RSG::camera_attributes->camera_attributes_get_exposure_normalization_factor(p_render_data->camera_attributes);
			scene_state.lightmaps[i].exposure_normalization = enf / baked_exposure;
		}

		scene_state.lightmap_ids[i] = p_lightmaps[i];
		scene_state.lightmap_has_sh[i] = light_storage->lightmap_uses_spherical_harmonics(lightmap);

		scene_state.lightmaps_used++;
	}
	if (scene_state.lightmaps_used > 0) {
		RD::get_singleton()->buffer_update(scene_state.lightmap_buffer, 0, sizeof(LightmapData) * scene_state.lightmaps_used, scene_state.lightmaps);
	}
}

void RenderForwardMobile::_pre_opaque_render(RenderDataRD *p_render_data) {
	RendererRD::LightStorage *light_storage = RendererRD::LightStorage::get_singleton();

	RENDER_TIMESTAMP("Setup Shadows");

	p_render_data->cube_shadows.clear();
	p_render_data->shadows.clear();
	p_render_data->directional_shadows.clear();

	float lod_distance_multiplier = p_render_data->scene_data->cam_projection.get_lod_multiplier();
	{
		for (int i = 0; i < p_render_data->render_shadow_count; i++) {
			RID li = p_render_data->render_shadows[i].light;
			RID base = light_storage->light_instance_get_base_light(li);

			if (light_storage->light_get_type(base) == RSE::LIGHT_DIRECTIONAL) {
				p_render_data->directional_shadows.push_back(i);
			} else if (light_storage->light_get_type(base) == RSE::LIGHT_OMNI && light_storage->light_omni_get_shadow_mode(base) == RSE::LIGHT_OMNI_SHADOW_CUBE) {
				p_render_data->cube_shadows.push_back(i);
			} else {
				p_render_data->shadows.push_back(i);
			}
		}

		//cube shadows are rendered in their own way
		for (const int &index : p_render_data->cube_shadows) {
			_render_shadow_pass(p_render_data->render_shadows[index].light, p_render_data->shadow_atlas, p_render_data->render_shadows[index].pass, p_render_data->render_shadows[index].instances, lod_distance_multiplier, p_render_data->scene_data->screen_mesh_lod_threshold, true, true, true, p_render_data->render_info, p_render_data->scene_data->cam_transform, p_render_data);
		}

		if (p_render_data->directional_shadows.size()) {
			//open the pass for directional shadows
			light_storage->update_directional_shadow_atlas();
			RD::get_singleton()->draw_list_begin(light_storage->direction_shadow_get_fb(), RD::DRAW_CLEAR_DEPTH, Vector<Color>(), 0.0f);
			RD::get_singleton()->draw_list_end();
		}
	}

	bool render_shadows = p_render_data->directional_shadows.size() || p_render_data->shadows.size();

	//prepare shadow rendering
	if (render_shadows) {
		RENDER_TIMESTAMP("Render Shadows");

		_render_shadow_begin();

		//render directional shadows
		for (uint32_t i = 0; i < p_render_data->directional_shadows.size(); i++) {
			_render_shadow_pass(p_render_data->render_shadows[p_render_data->directional_shadows[i]].light, p_render_data->shadow_atlas, p_render_data->render_shadows[p_render_data->directional_shadows[i]].pass, p_render_data->render_shadows[p_render_data->directional_shadows[i]].instances, lod_distance_multiplier, p_render_data->scene_data->screen_mesh_lod_threshold, false, i == p_render_data->directional_shadows.size() - 1, false, p_render_data->render_info, p_render_data->scene_data->cam_transform, p_render_data);
		}
		//render positional shadows
		for (uint32_t i = 0; i < p_render_data->shadows.size(); i++) {
			_render_shadow_pass(p_render_data->render_shadows[p_render_data->shadows[i]].light, p_render_data->shadow_atlas, p_render_data->render_shadows[p_render_data->shadows[i]].pass, p_render_data->render_shadows[p_render_data->shadows[i]].instances, lod_distance_multiplier, p_render_data->scene_data->screen_mesh_lod_threshold, i == 0, i == p_render_data->shadows.size() - 1, true, p_render_data->render_info, p_render_data->scene_data->cam_transform, p_render_data);
		}

		_render_shadow_process();

		_render_shadow_end(p_render_data);
	}
}

void RenderForwardMobile::_render_scene(RenderDataRD *p_render_data, const Color &p_default_bg_color) {
	struct ActiveRenderDataReset {
		const RenderDataRD *&slot;
		~ActiveRenderDataReset() { slot = nullptr; }
	} active_render_data_reset{ active_render_data };

	// The render lists may refer to these Surface nodes until the last color
	// list closes. They never survive the original RenderData invocation.
	LocalVector<GeometryInstanceSurfaceDataCache *> generated_surfaces;
	struct GeneratedSurfaceReturn {
		RenderForwardMobile &renderer;
		LocalVector<GeometryInstanceSurfaceDataCache *> &surfaces;
		~GeneratedSurfaceReturn() {
			if (!surfaces.is_empty()) {
				renderer.render_list[RENDER_LIST_OPAQUE].clear();
				renderer.render_list[RENDER_LIST_ALPHA].clear();
			}
			for (auto *surface : surfaces) {
				const Error returned = RendererRD::ParticlesStorage::get_singleton()->particles_external_surface_release(surface->external_surface);
				CRASH_COND(returned != OK);
				renderer.geometry_instance_surface_alloc.free(surface);
			}
		}
	} generated_surface_return{ *this, generated_surfaces };

	RendererRD::LightStorage *light_storage = RendererRD::LightStorage::get_singleton();
	RendererRD::TextureStorage *texture_storage = RendererRD::TextureStorage::get_singleton();

	ERR_FAIL_NULL(p_render_data);

	// External packets must carry an admitted camera source tuple. Ordinary
	// Mesh packets keep the existing path because `external` remains false.
	if (!RenderDataRD::admission_succeeded(p_render_data->admit_camera_status())) {
		ERR_PRINT("External render packet has no admitted camera source.");
		return;
	}
	if (p_render_data->packet_identity.external && !p_render_data->previous_camera_source_admitted()) {
		ERR_PRINT("External render packet has no admitted previous camera source.");
		p_render_data->retire_packet();
		return;
	}

	Ref<RenderSceneBuffersRD> rb = p_render_data->render_buffers;
	ERR_FAIL_COND(rb.is_null());

	Ref<RenderBufferDataForwardMobile> rb_data;
	if (rb->has_custom_data(RB_SCOPE_MOBILE)) {
		// Our forward mobile custom data buffer will only be available when we're rendering our normal view.
		// This will not be available when rendering reflection probes.
		rb_data = rb->get_custom_data(RB_SCOPE_MOBILE);
	}
	bool is_reflection_probe = p_render_data->reflection_probe.is_valid();
	bool is_multiview = rb->get_view_count() > 1;

	RENDER_TIMESTAMP("Prepare 3D Scene");

	_update_vrs(rb);

	if (rb->has_texture(RB_SCOPE_VRS, RB_TEXTURE)) {
		global_pipeline_data_required.use_vrs = true;
	}

	RENDER_TIMESTAMP("Setup 3D Scene");

	bool has_depth_texture_override = false;
	bool has_override_velocity = false;
	bool supports_depth_resolve = RenderingDevice::get_singleton()->has_feature(RD::SUPPORTS_FRAMEBUFFER_DEPTH_RESOLVE);

	RID render_target = rb->get_render_target();
	if (render_target.is_valid()) {
		has_override_velocity = texture_storage->render_target_get_override_velocity(render_target).is_valid();
		has_depth_texture_override = texture_storage->render_target_get_override_depth(render_target).is_valid();
	}

	bool using_debug_mvs = get_debug_draw_mode() == RSE::VIEWPORT_DEBUG_DRAW_MOTION_VECTORS;
	bool using_taa = !is_reflection_probe && rb->get_use_taa();
	bool ce_needs_motion_vectors = _compositor_effects_has_flag(p_render_data, RSE::COMPOSITOR_EFFECT_FLAG_NEEDS_MOTION_VECTORS);

	const bool using_upscaling = !is_reflection_probe && rb->uses_mobile_temporal_upscaler();
	const bool temporal_coverage = using_taa || using_upscaling;
	const bool motion_blur_active = !is_reflection_probe && rb->get_postfx().motion_blur && _debug_draw_can_use_effects(get_debug_draw_mode());
	bool motion_vectors_required = !is_reflection_probe && (motion_blur_active || has_override_velocity || using_debug_mvs || ce_needs_motion_vectors || using_taa || using_upscaling);
	p_render_data->scene_data->calculate_motion_vectors = motion_vectors_required;

	p_render_data->scene_data->directional_light_count = 0;
	p_render_data->scene_data->opaque_prepass_threshold = 0.0;

	// We can only use our full subpass approach if we're:
	// - not reading from SCREEN_TEXTURE/DEPTH_TEXTURE
	// - not using ssr/sss (currently not supported)
	// - not using glow or other post effects (can't do 4th subpass)
	// - rendering to a half sized render buffer (can't do 4th subpass)
	// We'll need to restrict how far we're going with subpasses based on this.

	Size2i screen_size;
	RID framebuffer;
	bool reverse_cull = p_render_data->scene_data->cam_transform.basis.determinant() < 0;
	bool merge_transparent_pass = !temporal_coverage; // If true: we can do our transparent pass in the same pass as our opaque pass.
	const Dictionary &post_state = RendererEnvironmentStorage::get_singleton()->environment_get_postfx_state(p_render_data->environment);
	const bool post_neighborhood = motion_blur_active || bool(post_state.get("local", false)) || float(post_state.get("sharpen_strength", 0)) > 0 ||
			float(post_state.get("halation", 0)) > 0 || float(post_state.get("lens_flare_intensity", 0)) > 0 ||
			float(post_state.get("lens_chromatic_aberration", 0)) > 0 || Math::abs(float(post_state.get("lens_distortion", 0))) > 1e-6f ||
			float(post_state.get("film_grain_intensity", 0)) > 0 || bool(post_state.get("lens_vignette_physical", false));
	bool using_subpass_post_process = true; // If true: we can do our post processing in a subpass
	RendererRD::MaterialStorage::Samplers samplers;
	bool hdr_render_target = false;

	RSE::ViewportMSAA msaa = rb->get_msaa_3d();
	bool use_msaa = msaa != RSE::VIEWPORT_MSAA_DISABLED;
	bool resolve_depth_buffer = (use_msaa && (has_depth_texture_override || temporal_coverage || motion_blur_active)); // We'll check more conditions later.

	bool ce_has_post_opaque = _has_compositor_effect(RSE::COMPOSITOR_EFFECT_CALLBACK_TYPE_POST_OPAQUE, p_render_data);
	bool ce_has_pre_transparent = _has_compositor_effect(RSE::COMPOSITOR_EFFECT_CALLBACK_TYPE_PRE_TRANSPARENT, p_render_data);
	bool ce_has_post_transparent = _has_compositor_effect(RSE::COMPOSITOR_EFFECT_CALLBACK_TYPE_POST_TRANSPARENT, p_render_data);

	if (ce_has_post_opaque) {
		// As we're doing opaque and sky in subpasses we don't support this *yet*
		WARN_PRINT_ONCE("Post opaque rendering effect callback is not supported in the mobile renderer");
	}

	// Using RenderingEffects limits our ability to do subpasses..
	if (ce_has_pre_transparent) {
		merge_transparent_pass = false;
		using_subpass_post_process = false;
	}
	if (ce_has_post_transparent) {
		using_subpass_post_process = false;
	}

	if (use_msaa && _compositor_effects_has_flag(p_render_data, RSE::COMPOSITOR_EFFECT_FLAG_ACCESS_RESOLVED_DEPTH, RSE::COMPOSITOR_EFFECT_CALLBACK_TYPE_ANY)) {
		// We'll be able to do this when we finish PR #78598
		WARN_PRINT_ONCE("Depth buffer resolve for rendering effect callback is not supported in the mobile renderer");
	}

	// We don't need to check resolve color flag, it will be resolved for transparent passes regardless.

	bool using_shadows = true;

	if (p_render_data->reflection_probe.is_valid()) {
		if (!RSG::light_storage->reflection_probe_renders_shadows(light_storage->reflection_probe_instance_get_probe(p_render_data->reflection_probe))) {
			using_shadows = false;
		}
	} else {
		//do not render reflections when rendering a reflection probe
		light_storage->update_reflection_probe_buffer(p_render_data, *p_render_data->reflection_probes, p_render_data->scene_data->cam_transform.affine_inverse(), p_render_data->environment);
	}

	// Update light and decal buffer first so we know what lights and decals are safe to pair with.
	uint32_t directional_light_count = 0;
	uint32_t positional_light_count = 0;
	light_storage->update_light_buffers(p_render_data, *p_render_data->lights, p_render_data->scene_data->cam_transform, p_render_data->shadow_atlas, using_shadows, directional_light_count, positional_light_count, p_render_data->directional_light_soft_shadows);
	const RendererViewport::Viewport *src_vp = (RSG::viewport && p_render_data->source_viewport.is_valid()) ? RSG::viewport->viewport_owner.get_or_null(p_render_data->source_viewport) : nullptr;
	const RID src_scenario = src_vp ? src_vp->scenario : RID();
	texture_storage->update_decal_buffer(*p_render_data->decals, p_render_data->scene_data->cam_transform, p_render_data->source_viewport, src_scenario, p_render_data->reflection_probe.is_valid());

	p_render_data->directional_light_count = directional_light_count;

	// Lightmaps need to be set up before _fill_render_list as it depends on them.
	_setup_lightmaps(p_render_data, *p_render_data->lightmaps, p_render_data->scene_data->cam_transform);

	// fill our render lists early so we can find out if we use various features
	_fill_render_list(RENDER_LIST_OPAQUE, p_render_data, PASS_MODE_COLOR, false, &generated_surfaces);
	// Flora can use the low seven bits for per-sample material IDs only
	// when neither opaque nor transparent surfaces use the stencil buffer.
	// Mali-G615 MC6 is faster replaying geometry than shading full-screen
	// material buckets at its native 4x MSAA.
	if (use_msaa && ce_has_pre_transparent && RD::get_singleton()->get_device_name() != "Mali-G615 MC6") {
		p_render_data->set_meta(SNAME("_flora_stencil_available"), !scene_state.used_stencil);
	}
	if (scene_state.used_opaque_stencil) {
		render_list[RENDER_LIST_OPAQUE].sort_by_key_and_stencil();
	} else {
		render_list[RENDER_LIST_OPAQUE].sort_by_key();
	}
	render_list[RENDER_LIST_ALPHA].sort_by_reverse_depth_and_priority();
	{
		// Additive blending is commutative: within maximal contiguous runs of additive
		// external particle surfaces sharing render_priority and half-res eligibility
		// (without depth write, screen-texture reads, or stencil), group by (shader, material, mesh)
		// without disturbing depth ordering of any alpha-blended surface.
		auto is_commutative_additive_external = [](const GeometryInstanceSurfaceDataCache *p_el) -> bool {
			if (!p_el || p_el->external_surface_index == UINT32_MAX || !p_el->shader) {
				return false;
			}
			if (p_el->shader->blend_mode != SceneShaderForwardMobile::ShaderData::BLEND_MODE_ADD) {
				return false;
			}
			if (p_el->shader->depth_draw == SceneShaderForwardMobile::ShaderData::DEPTH_DRAW_ALWAYS ||
					p_el->shader->uses_screen_texture ||
					p_el->shader->stencil_enabled ||
					(p_el->flags & (GeometryInstanceSurfaceDataCache::FLAG_USES_SCREEN_TEXTURE | GeometryInstanceSurfaceDataCache::FLAG_USES_STENCIL))) {
				return false;
			}
			return true;
		};
		auto &alpha_list = render_list[RENDER_LIST_ALPHA];
		const uint32_t alpha_count = alpha_list.has_external_surfaces ? alpha_list.elements.size() : 0u;
		uint32_t run_start = 0u;
		while (run_start < alpha_count) {
			const GeometryInstanceSurfaceDataCache *first = alpha_list.elements[run_start];
			if (!is_commutative_additive_external(first)) {
				++run_start;
				continue;
			}
			const uint64_t run_priority = first->sort.priority;
			const bool run_half_res = _is_half_res_alpha_surface(first);
			uint32_t run_end = run_start + 1u;
			while (run_end < alpha_count) {
				const GeometryInstanceSurfaceDataCache *cand = alpha_list.elements[run_end];
				if (!is_commutative_additive_external(cand) ||
						cand->sort.priority != run_priority ||
						_is_half_res_alpha_surface(cand) != run_half_res) {
					break;
				}
				++run_end;
			}
			if (run_end - run_start > 1u) {
				alpha_list.sort_by_key_range(run_start, run_end - run_start);
			}
			run_start = run_end;
		}
	}

	_fill_instance_data(RENDER_LIST_OPAQUE);
	_fill_instance_data(RENDER_LIST_ALPHA);

	rb->set_separate_translucency_active(false);
	RenderList &after_dof = render_list[RENDER_LIST_ALPHA_AFTER_DOF];
	if (!after_dof.elements.is_empty()) {
		after_dof.sort_by_reverse_depth_and_priority();
		_fill_instance_data(RENDER_LIST_ALPHA_AFTER_DOF);
		using_subpass_post_process = false;
	}

	if (p_render_data->render_info) {
		p_render_data->render_info->info[RSE::VIEWPORT_RENDER_INFO_TYPE_VISIBLE][RSE::VIEWPORT_RENDER_INFO_DRAW_CALLS_IN_FRAME] = p_render_data->instances->size();
		p_render_data->render_info->info[RSE::VIEWPORT_RENDER_INFO_TYPE_VISIBLE][RSE::VIEWPORT_RENDER_INFO_OBJECTS_IN_FRAME] = p_render_data->instances->size();
	}

	if (is_reflection_probe) {
		uint32_t resolution = light_storage->reflection_probe_instance_get_resolution(p_render_data->reflection_probe);
		screen_size.x = resolution;
		screen_size.y = resolution;

		framebuffer = light_storage->reflection_probe_instance_get_framebuffer(p_render_data->reflection_probe, p_render_data->reflection_probe_pass);

		if (light_storage->reflection_probe_is_interior(light_storage->reflection_probe_instance_get_probe(p_render_data->reflection_probe))) {
			p_render_data->environment = RID(); //no environment on interiors
		}

		reverse_cull = true;
		merge_transparent_pass = true; // we ignore our screen/depth texture here
		using_subpass_post_process = false; // not applicable at all for reflection probes.
		samplers = RendererRD::MaterialStorage::get_singleton()->samplers_rd_get_default();

		// Indicate pipelines for reflection probes are required.
		global_pipeline_data_required.use_reflection_probes = true;
	} else if (rb_data.is_valid()) {
		// setup rendering to render buffer
		screen_size = p_render_data->render_buffers->get_effective_internal_size();

		if (rb->get_scaling_3d_mode() != RSE::VIEWPORT_SCALING_3D_MODE_OFF || rb->is_dynamic_resolution_active() || using_taa || using_upscaling) {
			// can't do blit subpass because we're scaling or temporally resolving
			using_subpass_post_process = false;
		} else if (RSG::camera_attributes->camera_attributes_uses_dof(p_render_data->camera_attributes) || (p_render_data->environment.is_valid() && (post_neighborhood || RendererRD::ExposureHistogram::display_texture(rb).is_valid() || environment_get_glow_enabled(p_render_data->environment) || RSG::camera_attributes->camera_attributes_uses_auto_exposure(p_render_data->camera_attributes) || environment_get_background(p_render_data->environment) == RSE::ENV_BG_CANVAS))) {
			// can't do blit subpass because we're using post processes
			using_subpass_post_process = false;
		}

		if (rb->get_screen_space_aa() != RSE::VIEWPORT_SCREEN_SPACE_AA_DISABLED) {
			// Can't do blit subpass because we're using screen space AA.
			using_subpass_post_process = false;
		}

		if (use_msaa && RSG::camera_attributes->camera_attributes_uses_dof(p_render_data->camera_attributes)) {
			// Need to resolve depth texture for DOF when using MSAA.
			scene_state.used_depth_texture = true;
			resolve_depth_buffer = true;
		}

		RendererRD::ParticlesStorage *ps = RendererRD::ParticlesStorage::get_singleton();
		RendererRD::ParticlesCollisionSceneRD *collision_scene = (!is_reflection_probe && ps) ? ps->get_collision_scene_rd() : nullptr;
		RID scene_viewport = p_render_data->source_viewport.is_valid()
				? p_render_data->source_viewport
				: (p_render_data->get_native_camera_source().is_valid() ? p_render_data->get_native_camera_source()->get_viewport() : RID());
		if (scene_viewport.is_null() && collision_scene && rb->get_render_target().is_valid()) {
			scene_viewport = collision_scene->find_viewport_by_render_target(rb->get_render_target());
		}
		const uint64_t frame_number = RSG::rasterizer ? RSG::rasterizer->get_frame_number() : 0u;
		const bool has_late_transparent_depth_phase = GDExtensionDeviceExit::has_active_late_transparent_depth_phase(RD::get_singleton(), scene_viewport);
		if (has_late_transparent_depth_phase ||
				(collision_scene && collision_scene->has_pending_depth_snapshot_request(scene_viewport, frame_number))) {
			scene_state.used_depth_texture = true;
		}
		if (ps && p_render_data->instances && has_late_transparent_depth_phase) {
			// Surfaces already cached on minst (INSTANCE_192) or already collected during
			// _fill_render_list() (non-deferred INDEXED_144) have already updated
			// scene_state.used_screen_texture / used_depth_texture. Only query uncached particle
			// owners whose surfaces may still be appended by _append_late_generated_alpha_surfaces()
			// after opaque rendering when a late transparent depth phase is active.
			bool ext_screen_tex = false;
			bool ext_depth_tex = false;
			for (uint32_t i = 0; i < p_render_data->instances->size() && (!ext_screen_tex || !ext_depth_tex); ++i) {
				const RenderGeometryInstance *ginst = (*p_render_data->instances)[i];
				const GeometryInstanceForwardMobile *minst = static_cast<const GeometryInstanceForwardMobile *>(ginst);
				if (minst && minst->surface_caches == nullptr && minst->data && minst->data->base_type == RSE::INSTANCE_PARTICLES) {
					ps->particles_external_query_owner_framebuffer_reads(minst->data->base, ext_screen_tex, ext_depth_tex);
				}
			}
			if (ext_screen_tex) {
				scene_state.used_screen_texture = true;
			}
			if (ext_depth_tex) {
				scene_state.used_depth_texture = true;
			}
		}

		const bool full_res_alpha_reads_depth = scene_state.used_depth_texture;
		const bool warm_ext_screen_tex = !is_reflection_probe && global_surface_data.screen_texture_used && !external_screen_texture_warmed;
		const bool warm_ext_depth_tex = !is_reflection_probe && global_surface_data.depth_texture_used && !external_depth_texture_warmed;

		// Horizon 2 [B-091] / Route A [A3]: Check if any external volumetric particle surface is
		// eligible for half-resolution transparent offload (signaled via owner->force_alpha <= 0.55f).
		// Gate on empty render_region so half-res depth/composite UV alignment stays exact.
		bool has_half_res_external_alpha = false;
		const bool can_use_half_res_alpha = !temporal_coverage &&
				render_list[RENDER_LIST_ALPHA].has_external_surfaces &&
				!is_reflection_probe && !is_multiview && !use_msaa && rb_data.is_valid() &&
				p_render_data->scene_data->view_count == 1 && p_render_data->render_region == Rect2();
		if (can_use_half_res_alpha) {
			const uint32_t alpha_count = render_list[RENDER_LIST_ALPHA].elements.size();
			for (uint32_t ai = 0; ai < alpha_count; ++ai) {
				const GeometryInstanceSurfaceDataCache *el = render_list[RENDER_LIST_ALPHA].elements[ai];
				if (!_is_half_res_alpha_surface(el)) {
					continue;
				}
				// Skip dormant external particle emitters so zero-live volumetric emitters do not
				// needlessly force used_depth_texture and split the mobile TBDR render pass.
				if (el->owner && el->owner->instance_count == 0 &&
						el->external_surface.get_profile() != RendererRD::ExternalOutputConfig::INDEXED_144) {
					continue;
				}
				if ((el->flags & GeometryInstanceSurfaceDataCache::FLAG_USES_DEPTH_TEXTURE) &&
						ps && !el->external_surface.is_empty() && el->owner && el->owner->data &&
						el->owner->data->base_type == RSE::INSTANCE_PARTICLES) {
					bool ext_screen_tex = false;
					bool ext_depth_tex = false;
					ps->particles_external_query_owner_framebuffer_reads(el->owner->data->base, ext_screen_tex, ext_depth_tex);
					if (!ext_depth_tex) {
						continue;
					}
				}
				has_half_res_external_alpha = true;
				break;
			}
		}
		// Keep full_res_alpha_reads_depth separate from has_half_res_external_alpha so standalone
		// half-res alpha can sample RB_TEX_DEPTH directly into half_depth_fb and color-only composite
		// without paying for an extra RB_TEX_BACK_DEPTH copy pass.
		if (scene_state.used_screen_texture || full_res_alpha_reads_depth || warm_ext_screen_tex || warm_ext_depth_tex || has_half_res_external_alpha) {
			// can't use our last two subpasses because we're reading from screen texture or depth texture
			merge_transparent_pass = false;
			using_subpass_post_process = false;
		}

		if (use_msaa && (full_res_alpha_reads_depth || warm_ext_depth_tex)) {
			resolve_depth_buffer = true;
		}

		if (using_subpass_post_process) {
			// We can do all in one go.
			framebuffer = rb_data->get_color_fbs(RenderBufferDataForwardMobile::FB_CONFIG_RENDER_AND_POST_PASS, resolve_depth_buffer && supports_depth_resolve);
			global_pipeline_data_required.use_subpass_post_pass = true;
		} else {
			// We separate things out.
			framebuffer = rb_data->get_color_fbs(RenderBufferDataForwardMobile::FB_CONFIG_RENDER_PASS, resolve_depth_buffer && supports_depth_resolve);
			global_pipeline_data_required.use_separate_post_pass = true;
		}
		samplers = rb->get_samplers();

		hdr_render_target = RendererRD::TextureStorage::get_singleton()->render_target_is_using_hdr(rb->get_render_target());
		if (hdr_render_target) {
			global_pipeline_data_required.use_hdr_render_target = true;
		} else {
			global_pipeline_data_required.use_ldr_render_target = true;
		}
	} else {
		ERR_FAIL(); //bug?
	}

	if (render_target.is_valid()) {
		// Set subsampled images as not allowed on this render target, if we are using incompatible rendering features.
		texture_storage->render_target_set_subsampled_allowed(render_target, using_subpass_post_process);
	}

	if (p_render_data->scene_data->view_count > 1) {
		global_pipeline_data_required.use_multiview = true;
	}

	if (scene_state.used_lightmap) {
		global_pipeline_data_required.use_lightmaps = true;
	}

	if (global_surface_data.screen_texture_used || global_surface_data.depth_texture_used) {
		if (rb_data.is_valid()) {
			// Just called to create the framebuffer since we know we will need it later.
			rb_data->get_color_fbs(RenderBufferDataForwardMobile::FB_CONFIG_RENDER_PASS);
		}
		global_pipeline_data_required.use_separate_post_pass = true;
	}

	// A viewport can override the project MSAA setting. Use the actual
	// attachment and resolve layout before off-screen surfaces enter view.
	bool new_color_format = false;
	if (!disable_ubershaders && !is_reflection_probe && msaa != RSE::VIEWPORT_MSAA_DISABLED && p_render_data->scene_data->view_count == 1) {
		RD::FramebufferFormatID format = RD::get_singleton()->framebuffer_get_format(framebuffer);
		if (!msaa_color_formats.has(format)) {
			msaa_color_formats.push_back(format);
			new_color_format = true;
		}
	}
	_update_dirty_geometry_pipelines(new_color_format);

	p_render_data->scene_data->emissive_exposure_normalization = -1.0;

	RD::get_singleton()->draw_command_begin_label("Render Setup");

	_setup_environment(p_render_data, is_reflection_probe, screen_size, screen_size, p_default_bg_color, false);

	// May have changed due to the above (light buffer enlarged, as an example).
	_update_render_base_uniform_set();

	RD::get_singleton()->draw_command_end_label(); // Render Setup

	// setup environment
	RID radiance_texture;
	bool draw_sky = false;
	bool draw_sky_fog_only = false;
	Color flat_background;
	// We invert luminance_multiplier for sky so that we can combine it with exposure value.
	float inverse_luminance_multiplier = 1.0 / rb->get_luminance_multiplier();
	float sky_luminance_multiplier = 1.0 / 2.0; // Hardcoded since sky always uses LDR in the mobile renderer
	float sky_brightness_multiplier = 1.0;

	Color clear_color = p_default_bg_color;
	bool load_color = false;
	bool copy_canvas = false;
	bool use_ambient_cubemap = false;
	bool use_reflection_cubemap = false;

	if (get_debug_draw_mode() == RSE::VIEWPORT_DEBUG_DRAW_OVERDRAW) {
		clear_color = Color(0, 0, 0, 1); //in overdraw mode, BG should always be black
	} else if (is_environment(p_render_data->environment)) {
		// Compile before an off-screen probe enters the frustum. The capture
		// still evaluates the sky at its actual origin when scheduled.
		if (!is_reflection_probe && light_storage->has_reflection_probe_instances()) {
			sky.physical_sky_view.precompile(environment_get_sky(p_render_data->environment));
		}
		RSE::EnvironmentAmbientSource ambient_source = environment_get_ambient_source(p_render_data->environment);
		RSE::EnvironmentBG bg_mode = environment_get_background(p_render_data->environment);
		float bg_energy_multiplier = environment_get_bg_energy_multiplier(p_render_data->environment);
		bg_energy_multiplier *= environment_get_bg_intensity(p_render_data->environment);
		RSE::EnvironmentReflectionSource reflection_source = environment_get_reflection_source(p_render_data->environment);
		use_ambient_cubemap = (ambient_source == RSE::ENV_AMBIENT_SOURCE_BG && bg_mode == RSE::ENV_BG_SKY) || ambient_source == RSE::ENV_AMBIENT_SOURCE_SKY;
		use_reflection_cubemap = (reflection_source == RSE::ENV_REFLECTION_SOURCE_BG && bg_mode == RSE::ENV_BG_SKY) || reflection_source == RSE::ENV_REFLECTION_SOURCE_SKY;

		if (p_render_data->camera_attributes.is_valid()) {
			bg_energy_multiplier *= RSG::camera_attributes->camera_attributes_get_exposure_normalization_factor(p_render_data->camera_attributes);
		}

		switch (bg_mode) {
			case RSE::ENV_BG_CLEAR_COLOR:
			case RSE::ENV_BG_COLOR: {
				clear_color = bg_mode == RSE::ENV_BG_CLEAR_COLOR ? p_default_bg_color : environment_get_bg_color(p_render_data->environment);

				const Color linear_clear_color = clear_color.srgb_to_linear();
				const Color scaled_clear_color(
						linear_clear_color.r * bg_energy_multiplier,
						linear_clear_color.g * bg_energy_multiplier,
						linear_clear_color.b * bg_energy_multiplier,
						clear_color.a);

				const RendererEnvironmentStorage::HeightFogData height_fog = RendererEnvironmentStorage::get_singleton()->environment_get_height_fog_data(p_render_data->environment);
				const bool fog_enabled = environment_get_fog_enabled(p_render_data->environment);
				const bool has_height_fog = height_fog.control[3] > 0.0f || height_fog.options[2] > 0.0f;
				const bool has_volumetric_fog = environment_get_volumetric_fog_enabled(p_render_data->environment);
				const bool force_flat_sky = RendererRD::ExposureHistogram::display_texture(rb).is_valid() || (!p_render_data->transparent_bg && post_neighborhood);

				if (force_flat_sky || (!p_render_data->transparent_bg && (fog_enabled || height_fog.control[3] > 0.0f))) {
					bool skip_redundant_sky_fog = false;
					if (!force_flat_sky && rb_data.is_valid() && !is_reflection_probe && !has_height_fog && !has_volumetric_fog && fog_enabled &&
							environment_get_fog_mode(p_render_data->environment) == RSE::ENV_FOG_MODE_EXPONENTIAL) {
						const float fog_sky_affect = environment_get_fog_sky_affect(p_render_data->environment);
						const float fog_aerial_perspective = environment_get_fog_aerial_perspective(p_render_data->environment);
						const float fog_sun_scatter = environment_get_fog_sun_scatter(p_render_data->environment);
						const bool no_sun_scatter = fog_sun_scatter <= 0.001f || p_render_data->directional_light_count == 0;
						const bool no_aerial = fog_aerial_perspective <= 1e-4f;

						if (fog_sky_affect <= 1e-4f) {
							skip_redundant_sky_fog = true;
						} else if (no_sun_scatter && no_aerial && Math::abs(fog_sky_affect - 1.0f) < 1e-4f) {
							const Color fog_linear = environment_get_fog_light_color(p_render_data->environment).srgb_to_linear();
							const float fog_energy = environment_get_fog_light_energy(p_render_data->environment);
							const Color effective_fog(
									fog_linear.r * fog_energy,
									fog_linear.g * fog_energy,
									fog_linear.b * fog_energy,
									1.0f);
							if (Math::abs(effective_fog.r - scaled_clear_color.r) <= 1e-3f &&
									Math::abs(effective_fog.g - scaled_clear_color.g) <= 1e-3f &&
									Math::abs(effective_fog.b - scaled_clear_color.b) <= 1e-3f) {
								skip_redundant_sky_fog = true;
							}
						}
					}

					if (!skip_redundant_sky_fog) {
						draw_sky_fog_only = true;
						flat_background = linear_clear_color;
						flat_background.a = p_render_data->transparent_bg ? -1.0f : 1.0f;
						RendererRD::MaterialStorage::get_singleton()->material_set_param(sky.sky_scene_state.fog_material, "clear_color", Variant(clear_color));
					}
				}

				clear_color = scaled_clear_color;
			} break;
			case RSE::ENV_BG_SKY: {
				draw_sky = !p_render_data->transparent_bg;
			} break;
			case RSE::ENV_BG_CANVAS: {
				if (rb_data.is_valid()) {
					copy_canvas = true;
				}
			} break;
			case RSE::ENV_BG_KEEP: {
				load_color = true;
			} break;
			case RSE::ENV_BG_CAMERA_FEED: {
			} break;
			default: {
			}
		}

		// setup sky if used for ambient, reflections, or background
		if (draw_sky || draw_sky_fog_only || RendererEnvironmentStorage::get_singleton()->environment_get_height_fog_data(p_render_data->environment).source[3] > 0.0f || (reflection_source == RSE::ENV_REFLECTION_SOURCE_BG && bg_mode == RSE::ENV_BG_SKY) || reflection_source == RSE::ENV_REFLECTION_SOURCE_SKY || ambient_source == RSE::ENV_AMBIENT_SOURCE_SKY) {
			RENDER_TIMESTAMP("Setup Sky");
			RD::get_singleton()->draw_command_begin_label("Setup Sky");

			sky.setup_sky(p_render_data, screen_size);

			sky_brightness_multiplier *= bg_energy_multiplier;

			RID sky_rid = environment_get_sky(p_render_data->environment);
			if (sky_rid.is_valid()) {
				sky.update_radiance_buffers(rb, p_render_data->environment, p_render_data->scene_data->cam_transform.origin, time, sky_luminance_multiplier, sky_brightness_multiplier);
				radiance_texture = sky.sky_get_radiance_texture_rd(sky_rid);
			} else {
				// do not try to draw sky if invalid
				draw_sky = false;
			}

			if (draw_sky || draw_sky_fog_only) {
				// update sky half/quarter res buffers (if required)
				sky.update_res_buffers(rb, p_render_data->environment, time, sky_luminance_multiplier, sky_brightness_multiplier);
			}
			RD::get_singleton()->draw_command_end_label(); // Setup Sky
		}

		if (bg_mode != RSE::ENV_BG_CLEAR_COLOR && bg_mode != RSE::ENV_BG_COLOR) {
			clear_color = clear_color.srgb_to_linear();
		}
		if (!is_reflection_probe && !draw_sky && !draw_sky_fog_only &&
				bool(RendererEnvironmentStorage::get_singleton()->environment_get_postfx_state(p_render_data->environment).get("working_acescg", false))) {
			const float r = clear_color.r, g = clear_color.g, b = clear_color.b;
			clear_color.r = MAX(0.613097f * r + 0.339523f * g + 0.047379f * b, 0.0f);
			clear_color.g = MAX(0.070194f * r + 0.916354f * g + 0.013452f * b, 0.0f);
			clear_color.b = MAX(0.020616f * r + 0.109570f * g + 0.869815f * b, 0.0f);
		}
	} else {
		clear_color = p_default_bg_color.srgb_to_linear();
	}

	// After this point clear_color has linear encoding.

	// We don't have access to any rendered buffers but we may be able to effect mesh data...
	_process_compositor_effects(RSE::COMPOSITOR_EFFECT_CALLBACK_TYPE_PRE_OPAQUE, p_render_data);

	_pre_opaque_render(p_render_data);

	SceneShaderForwardMobile::ShaderSpecialization base_specialization = scene_shader.default_specialization;

	{
		base_specialization.use_directional_soft_shadows = p_render_data->directional_light_count > 0 ? p_render_data->directional_light_soft_shadows : false;
		base_specialization.directional_lights = SceneShaderForwardMobile::shader_count_for(p_render_data->directional_light_count);
		base_specialization.directional_light_blend_splits = light_storage->get_directional_light_blend_splits(p_render_data->directional_light_count);

		if (!is_environment(p_render_data->environment) || !environment_get_fog_enabled(p_render_data->environment)) {
			base_specialization.disable_fog = true;
			base_specialization.use_fog_aerial_perspective = false;
			base_specialization.use_fog_sun_scatter = false;
			base_specialization.use_fog_height_density = false;
			base_specialization.use_depth_fog = false;
		} else {
			base_specialization.disable_fog = false;
			base_specialization.use_fog_aerial_perspective = environment_get_fog_aerial_perspective(p_render_data->environment) > 0.0;
			base_specialization.use_fog_sun_scatter = environment_get_fog_sun_scatter(p_render_data->environment) > 0.001;
			base_specialization.use_fog_height_density = std::abs(environment_get_fog_height_density(p_render_data->environment)) >= 0.0001;
			base_specialization.use_depth_fog = p_render_data->environment.is_valid() && environment_get_fog_mode(p_render_data->environment) == RSE::EnvironmentFogMode::ENV_FOG_MODE_DEPTH;
		}

		base_specialization.scene_use_ambient_cubemap = use_ambient_cubemap;
		base_specialization.scene_use_reflection_cubemap = use_reflection_cubemap;
		base_specialization.scene_roughness_limiter_enabled = p_render_data->render_buffers.is_valid() && screen_space_roughness_limiter_is_active();
		base_specialization.luminance_multiplier = p_render_data->render_buffers.is_valid() ? p_render_data->render_buffers->get_luminance_multiplier() : 1.0;
	}

	{
		RDD::BreadcrumbMarker breadcrumb;
		if (rb_data.is_valid()) {
			RD::get_singleton()->draw_command_begin_label("Render 3D Pass");
			breadcrumb = RDD::BreadcrumbMarker::OPAQUE_PASS;
		} else {
			RD::get_singleton()->draw_command_begin_label("Render Reflection Probe Pass");
			breadcrumb = RDD::BreadcrumbMarker::REFLECTION_PROBES;
		}

		if (rb_data.is_valid() && motion_vectors_required && !has_override_velocity) {
			rb->ensure_velocity();
		}
		if (rb_data.is_valid() && p_render_data->scene_data->calculate_motion_vectors && has_override_velocity) {
			RID mv_fb = rb_data->get_motion_vectors_fb();

			if (mv_fb.is_valid()) {
				RENDER_TIMESTAMP("Render Motion Vectors");

				Vector<Color> mv_pass_clear;
				mv_pass_clear.push_back(Color(0, 0, 0, 0));

				RD::get_singleton()->draw_command_begin_label("Render Motion Vectors");

				RID rp_uniform_set = _setup_render_pass_uniform_set(RENDER_LIST_OPAQUE, nullptr, is_multiview, RID(), samplers);
				RenderListParameters render_list_params(render_list[RENDER_LIST_OPAQUE].elements.ptr(), render_list[RENDER_LIST_OPAQUE].element_info.ptr(), render_list[RENDER_LIST_OPAQUE].elements.size(), reverse_cull, PASS_MODE_MOTION_VECTORS, rp_uniform_set, base_specialization, get_debug_draw_mode() == RSE::VIEWPORT_DEBUG_DRAW_WIREFRAME, Vector2(), p_render_data->scene_data->lod_distance_multiplier, p_render_data->scene_data->screen_mesh_lod_threshold, p_render_data->scene_data->view_count);
				_render_list_with_draw_list(&render_list_params, mv_fb, RD::DRAW_CLEAR_ALL, mv_pass_clear, 0.0f, 0u, p_render_data->render_region, is_reflection_probe ? nullptr : p_render_data);

				RD::get_singleton()->draw_command_end_label();
			}
		}

		// opaque pass
		RD::get_singleton()->draw_command_begin_label("Render Opaque");

		p_render_data->scene_data->directional_light_count = p_render_data->directional_light_count;

		// Shadow pass can change the base uniform set samplers.
		_update_render_base_uniform_set();

		aerial_perspective.prepare(p_render_data);
		p_render_data->scene_data->aerial_perspective_parameters = aerial_perspective.get_parameters();
		_setup_environment(p_render_data, is_reflection_probe, screen_size, screen_size, p_default_bg_color, p_render_data->render_buffers.is_valid(), false, radiance_texture, nullptr, !is_reflection_probe);

		if (merge_transparent_pass && using_subpass_post_process) {
			RENDER_TIMESTAMP("Render Opaque + Transparent + Tonemap");
		} else if (merge_transparent_pass) {
			RENDER_TIMESTAMP("Render Opaque + Transparent");
		} else {
			RENDER_TIMESTAMP("Render Opaque");
		}

		RID rp_uniform_set = _setup_render_pass_uniform_set(RENDER_LIST_OPAQUE, p_render_data, is_multiview, radiance_texture, samplers, true);
		bool fog_requested = rb_data.is_valid() && (!copy_canvas || !is_multiview) && ce_has_pre_transparent && _compositor_effects_has_flag(p_render_data, RSE::COMPOSITOR_EFFECT_FLAG_NEEDS_POST_OPAQUE_FOG, RSE::COMPOSITOR_EFFECT_CALLBACK_TYPE_PRE_TRANSPARENT);
		RID next_radiance = p_render_data->environment.is_valid() ? sky.sky_get_next_radiance_texture_rd(environment_get_sky(p_render_data->environment), false) : RID();
		bool defer_fog = rb_data.is_valid() && mobile_fog.prepare(p_render_data, fog_requested, radiance_texture, next_radiance, aerial_perspective.get_texture(0), aerial_perspective.get_texture(1), is_using_radiance_octmap_array(), get_roughness_layers(), 1.0f / inverse_luminance_multiplier);
		const bool use_flora_tile_vis = rb_data.is_valid() && !copy_canvas && RendererRD::FloraTileVis::is_supported(rb, is_reflection_probe, use_msaa);
		bool velocity_cleared_by_flora_subpass = false;

		// Post-Translucency Distortion: materials with render_priority >= 100 that read
		// SCREEN_TEXTURE trigger a screen-texture copy AFTER all translucent surfaces with
		// render_priority < 100 have rendered (including flushed half-res particle runs),
		// allowing shockwaves/gravitational lenses/heat-haze to refract both opaque geometry
		// and glowing translucent VFX behind them with zero extra copies when no lower-priority
		// screen-texture surface exists.
		constexpr uint8_t kPostAlphaScreenCopyPriority = uint8_t(100 - RSE::MATERIAL_RENDER_PRIORITY_MIN);
		auto ensure_screen_texture_mobile = [&]() {
#if defined(ANDROID_ENABLED) || defined(IOS_ENABLED)
			if (rb->has_internal_texture() && !rb->has_texture(RB_SCOPE_BUFFERS, RB_TEX_BACK_COLOR)) {
				const Size2i internal_size = rb->get_internal_size();
				const Size2i back_size(MAX(1, internal_size.x / 2), MAX(1, internal_size.y / 2));
				const uint32_t usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_CAN_COPY_TO_BIT | RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT;
				rb->create_texture(RB_SCOPE_BUFFERS, RB_TEX_BACK_COLOR, rb->get_base_data_format(), usage_bits, RD::TEXTURE_SAMPLES_1, back_size, 0U, 1U);
			}
#else
			_render_buffers_ensure_screen_texture(p_render_data);
#endif
		};
		auto copy_screen_texture_mobile = [&](const Span<char> p_label) {
#if defined(ANDROID_ENABLED) || defined(IOS_ENABLED)
			if (rb->has_internal_texture()) {
				const Size2i dest_size = rb->get_texture_slice_size(RB_SCOPE_BUFFERS, RB_TEX_BACK_COLOR, 0);
				if (dest_size.x > 0 && dest_size.y > 0) {
					RD::get_singleton()->draw_command_begin_label(p_label);
					for (uint32_t v = 0; v < rb->get_view_count(); v++) {
						RID src_texture = rb->get_internal_texture(v);
						RID dest = rb->get_texture_slice(RB_SCOPE_BUFFERS, RB_TEX_BACK_COLOR, v, 0);
						RID dest_fb = FramebufferCacheRD::get_singleton()->get_cache(dest);
						if (src_texture.is_valid() && dest_fb.is_valid()) {
							copy_effects->copy_to_fb_rect(src_texture, dest_fb, Rect2i(0, 0, dest_size.x, dest_size.y));
						}
					}
					RD::get_singleton()->draw_command_end_label();
				}
			}
#else
			RD::get_singleton()->draw_command_begin_label(p_label);
			_render_buffers_copy_screen_texture(p_render_data);
			RD::get_singleton()->draw_command_end_label();
#endif
		};
		auto analyze_post_alpha_screen_copy = [&](uint32_t &r_split_idx, bool &r_has_pre_split_screen_read) {
			r_split_idx = UINT32_MAX;
			r_has_pre_split_screen_read = false;
			if (!scene_state.used_screen_texture) {
				return;
			}
			const uint32_t alpha_count = render_list[RENDER_LIST_ALPHA].elements.size();
			for (uint32_t ai = 0; ai < alpha_count; ++ai) {
				const GeometryInstanceSurfaceDataCache *el = render_list[RENDER_LIST_ALPHA].elements[ai];
				if (!el || !el->shader || !el->shader->uses_screen_texture) {
					continue;
				}
				if (el->sort.priority < kPostAlphaScreenCopyPriority) {
					r_has_pre_split_screen_read = true;
				} else if (r_split_idx == UINT32_MAX) {
					r_split_idx = ai;
				}
			}
			if (r_split_idx == 0u || r_split_idx >= alpha_count) {
				if (r_split_idx == 0u) {
					r_has_pre_split_screen_read = true;
				}
				r_split_idx = UINT32_MAX;
			}
		};

		// Shared non-merged transparent pass executor used by both standard Forward Mobile
		// and FloraTileVis (mobile subpass + desktop tile compute) when merge_transparent_pass
		// is false. Preserves exact (render_priority, reverse_depth) order, offloads eligible
		// external volumetric VFX runs to half-res with bilateral upsample/fusion, brackets
		// ANGE VFX fragment timestamps, and fuses Flora's translucent callback into the final
		// full-res draw list whenever possible.
		auto render_unmerged_transparent_pass = [&](RID p_target_fb, RD::FramebufferFormatID p_target_fb_format, bool p_prepare_external_color, bool p_has_post_alpha_split, uint32_t p_post_alpha_split_idx, bool p_depth_copied_this_frame, bool p_invoke_flora_translucent, bool p_flora_defer_fog, bool p_flora_has_velocity, bool p_write_reactive = false) {
			if (render_list[RENDER_LIST_ALPHA].element_info.size() == 0) {
				if (p_invoke_flora_translucent) {
					rb->get_flora_subpass_resolve_callback().call(int64_t(0), int64_t(p_target_fb_format), int64_t(-2), p_render_data, p_flora_defer_fog, p_flora_has_velocity);
				}
				return;
			}

			RD::get_singleton()->draw_command_begin_label("Render Transparent Pass");
			RENDER_TIMESTAMP("Render Transparent");

			// Route A [A3]: Preserve exact sorted (render_priority, reverse_depth) order
			// across RENDER_LIST_ALPHA with ZERO element reordering. Only contiguous eligible
			// half-res segments offload to the premultiplied half-res target (bounded to
			// kMaxHalfResPasses; smallest excess runs demote cleanly back to full-res).
			const uint32_t alpha_total = render_list[RENDER_LIST_ALPHA].elements.size();
			const bool can_use_half_res = !temporal_coverage && !p_write_reactive && p_prepare_external_color &&
					render_list[RENDER_LIST_ALPHA].has_external_surfaces &&
					!is_reflection_probe && !is_multiview && !use_msaa &&
					rb_data.is_valid() && p_render_data->scene_data->view_count == 1 &&
					p_render_data->render_region == Rect2();

			uint32_t half_res_count = 0;
			LocalVector<uint8_t> half_flags;
			if (can_use_half_res) {
				RendererRD::ParticlesStorage *ps = RendererRD::ParticlesStorage::get_singleton();
				auto is_active_half_res_alpha = [&](const GeometryInstanceSurfaceDataCache *p_el) -> bool {
					if (!_is_half_res_alpha_surface(p_el)) {
						return false;
					}
					// Match the pre-opaque dormant/depth-read gate so zero-live volumetric
					// emitters never allocate half-res buffers or run full-screen bilateral upsample.
					if (p_el->owner && p_el->owner->instance_count == 0 &&
							p_el->external_surface.get_profile() != RendererRD::ExternalOutputConfig::INDEXED_144) {
						return false;
					}
					if ((p_el->flags & GeometryInstanceSurfaceDataCache::FLAG_USES_DEPTH_TEXTURE) &&
							ps && !p_el->external_surface.is_empty() && p_el->owner && p_el->owner->data &&
							p_el->owner->data->base_type == RSE::INSTANCE_PARTICLES) {
						bool ext_screen_tex = false;
						bool ext_depth_tex = false;
						ps->particles_external_query_owner_framebuffer_reads(p_el->owner->data->base, ext_screen_tex, ext_depth_tex);
						if (!ext_depth_tex) {
							return false;
						}
					}
					return true;
				};
				for (uint32_t ai = 0; ai < alpha_total; ++ai) {
					if (is_active_half_res_alpha(render_list[RENDER_LIST_ALPHA].elements[ai])) {
						if (half_flags.is_empty()) {
							half_flags.resize(alpha_total);
							memset(half_flags.ptr(), 0, alpha_total);
						}
						half_flags[ai] = 1u;
						++half_res_count;
					}
				}
			}

			RID full_rp_uniform_set;
			auto ensure_full_rp_uniform_set = [&]() -> RID {
				if (full_rp_uniform_set.is_null()) {
					full_rp_uniform_set = _setup_render_pass_uniform_set(RENDER_LIST_ALPHA, p_render_data, is_multiview, radiance_texture, samplers, true);
				}
				return full_rp_uniform_set;
			};

			const bool capture_vfx_frag_ts = p_prepare_external_color &&
					render_list[RENDER_LIST_ALPHA].has_external_surfaces &&
					!is_reflection_probe && !is_multiview &&
					RD::get_singleton() != nullptr
#ifdef ANDROID_ENABLED
					// 15 Hz cadence on Android (every 4 frames) lets ANGE's governor EMA react
					// to 2K fragment overdraw in ~67ms while cutting timestamp query pairs by 75%.
					&& ((RSG::rasterizer->get_frame_number() % 4u) == 0u)
#endif
					;
			if (capture_vfx_frag_ts) {
				RD::get_singleton()->capture_timestamp("ange_vfx_frag_b");
			}
			const PassMode alpha_mode = p_prepare_external_color ? PASS_MODE_COLOR_TRANSPARENT : PASS_MODE_COLOR;
			bool flora_translucent_invoked = false;

			auto invoke_flora_translucent_in_draw_list = [&](RD::DrawListID p_draw_list) {
				if (!p_invoke_flora_translucent || flora_translucent_invoked) {
					return;
				}
				rb->get_flora_subpass_resolve_callback().call(int64_t(p_draw_list), int64_t(p_target_fb_format), -2 - int64_t(RD::get_singleton()->draw_list_get_current_pass()), p_render_data, p_flora_defer_fog, p_flora_has_velocity);
				flora_translucent_invoked = true;
			};

			auto draw_full_res_alpha_slice = [&](uint32_t p_start, uint32_t p_count, bool p_invoke_flora_cb, bool p_slice_write_reactive) {
				if (p_count == 0u) {
					return;
				}
				RenderListParameters render_list_params(render_list[RENDER_LIST_ALPHA].elements.ptr() + p_start, render_list[RENDER_LIST_ALPHA].element_info.ptr() + p_start, p_count, reverse_cull, alpha_mode, ensure_full_rp_uniform_set(), base_specialization, get_debug_draw_mode() == RSE::VIEWPORT_DEBUG_DRAW_WIREFRAME, Vector2(), p_render_data->scene_data->lod_distance_multiplier, p_render_data->scene_data->screen_mesh_lod_threshold, p_render_data->scene_data->view_count, p_start, !is_reflection_probe);
				render_list_params.write_reactive = p_slice_write_reactive;
				// Every non-merged transparent slice opens a fresh single-pass draw list at subpass 0.
				ERR_FAIL_COND_MSG(!_select_native_pass(render_list_params.pass_mode, render_list_params.view_count, render_list_params.defer_opaque_fog, p_target_fb_format, 0u, render_list_params.native_pass, p_slice_write_reactive, false), "Invalid native pass selection");
				if (p_prepare_external_color) {
					render_list_params.external_prepared_render_data = p_render_data;
					_prepare_external_color(render_list_params);
				}

				RD::DrawListID alpha_draw_list = RD::get_singleton()->draw_list_begin(p_target_fb, RD::DRAW_DEFAULT_ALL, Vector<Color>(), 1.0f, 0, p_render_data->render_region, breadcrumb);
				_render_list(alpha_draw_list, &render_list_params, 0, render_list_params.element_count);
				if (p_invoke_flora_cb) {
					invoke_flora_translucent_in_draw_list(alpha_draw_list);
				}
				RD::get_singleton()->draw_list_end();
			};

			bool executed_order_preserving_runs = false;
			if (half_res_count > 0) {
				RID half_color_tex;
				RID half_depth_tex;
				RID half_depth_fb;
				Size2i half_size;
				RID half_fb = rb_data->ensure_half_res_alpha_fb(half_color_tex, half_depth_tex, half_depth_fb, half_size);
#if defined(ANDROID_ENABLED) || defined(IOS_ENABLED)
				// Mobile TBDR (Adreno GMEM / Mali Tile / Apple Tile): cap at 2 half-res
				// passes per frame so multi-emitter combat scenes do not fragment Adreno
				// GMEM sub-passes (+4.85 ms SubVP split regression observed at 4u).
				constexpr uint32_t kMaxHalfResPasses = 2u;
#else
				constexpr uint32_t kMaxHalfResPasses = 3u;
#endif
				const bool can_fuse_half_res_composite =
						p_target_fb.is_valid() &&
						p_target_fb_format != RD::INVALID_FORMAT_ID &&
						!using_subpass_post_process &&
						!is_multiview &&
						!use_msaa &&
						p_render_data->scene_data->view_count == 1 &&
						rb->get_view_count() == 1 &&
						rb->get_msaa_3d() == RSE::VIEWPORT_MSAA_DISABLED &&
						rb->get_vrs_mode() == RSE::VIEWPORT_VRS_DISABLED &&
						!rb->has_texture(RB_SCOPE_VRS, RB_TEXTURE) &&
						RD::get_singleton()->framebuffer_format_get_texture_samples(p_target_fb_format, 0) == RD::TEXTURE_SAMPLES_1;

				// Resolve the color-only composite FB upfront so we can prove whether standalone
				// bilateral composite avoids attaching RB_TEX_DEPTH (zero Vulkan/Metal feedback hazard).
				RID color_only_fb;
				if (rb->get_msaa_3d() == RSE::VIEWPORT_MSAA_DISABLED && rb->get_view_count() == 1) {
					RID color_only_tex = rb->get_internal_texture();
					if (color_only_tex.is_valid()) {
						color_only_fb = FramebufferCacheRD::get_singleton()->get_cache(color_only_tex);
					}
				}

				bool has_valid_back_depth = p_depth_copied_this_frame && rb->has_texture(RB_SCOPE_BUFFERS, RB_TEX_BACK_DEPTH);
				if (!has_valid_back_depth) {
					// Fused composite renders into p_target_fb (which attaches RB_TEX_DEPTH), so
					// bilateral sampling in a fused draw list MUST sample RB_TEX_BACK_DEPTH rather
					// than RB_TEX_DEPTH. When only standalone color-only composite runs and no shader
					// or late depth phase requires RB_TEX_BACK_DEPTH, we can sample RB_TEX_DEPTH
					// directly into half_depth_fb and color_only_fb with zero feedback loop.
					bool need_back_depth_copy = use_msaa || !color_only_fb.is_valid() || scene_state.used_depth_texture;
					if (!need_back_depth_copy && can_fuse_half_res_composite) {
						if (p_invoke_flora_translucent && rb->has_flora_translucent()) {
							need_back_depth_copy = true;
						} else {
							auto segment_has_full_res_after_half_res = [&](uint32_t p_seg_start, uint32_t p_seg_count) -> bool {
								if (p_seg_count == 0u) {
									return false;
								}
								LocalVector<AlphaDrawRun> preview_runs;
								plan_order_preserving_alpha_runs(half_flags.ptr() + p_seg_start, p_seg_count, kMaxHalfResPasses, preview_runs);
								bool seen_half = false;
								for (uint32_t ri = 0; ri < preview_runs.size(); ++ri) {
									if (preview_runs[ri].count == 0) {
										continue;
									}
									if (preview_runs[ri].use_half_res) {
										seen_half = true;
									} else if (seen_half) {
										return true;
									}
								}
								return false;
							};
							if (p_has_post_alpha_split) {
								need_back_depth_copy =
										segment_has_full_res_after_half_res(0u, p_post_alpha_split_idx) ||
										segment_has_full_res_after_half_res(p_post_alpha_split_idx, alpha_total - p_post_alpha_split_idx);
							} else {
								need_back_depth_copy = segment_has_full_res_after_half_res(0u, alpha_total);
							}
						}
					}
					if (need_back_depth_copy) {
						_render_buffers_ensure_depth_texture(p_render_data);
						_render_buffers_copy_depth_texture(p_render_data, use_msaa && !supports_depth_resolve);
						has_valid_back_depth = rb->has_texture(RB_SCOPE_BUFFERS, RB_TEX_BACK_DEPTH);
					}
				}

				// Never read a stale RB_TEX_BACK_DEPTH from a prior frame when !has_valid_back_depth.
				RID full_back_depth_tex = has_valid_back_depth
						? rb->get_texture(RB_SCOPE_BUFFERS, RB_TEX_BACK_DEPTH)
						: RID();
				RID raw_scene_depth_tex = rb->get_depth_texture(0);
				if (raw_scene_depth_tex.is_null()) {
					raw_scene_depth_tex = rb->get_depth_texture();
				}
				RID src_depth_tex = full_back_depth_tex.is_valid()
						? full_back_depth_tex
						: raw_scene_depth_tex;
				NativePassSelection half_native_pass;
				const bool half_ready = half_fb.is_valid() && half_color_tex.is_valid() && half_depth_tex.is_valid() && half_depth_fb.is_valid() && src_depth_tex.is_valid() &&
						_select_native_pass(alpha_mode, 1, false, RD::get_singleton()->framebuffer_get_format(half_fb), 0, half_native_pass);
				if (half_ready) {
					copy_effects->copy_depth_to_fb(src_depth_tex, half_depth_fb);
					RID half_scene_ubo = _setup_half_res_scene_ubo(p_render_data, half_size);
					RID half_rp_uniform_set = _setup_render_pass_uniform_set(RENDER_LIST_ALPHA, p_render_data, is_multiview, radiance_texture, samplers, true, 0u, nullptr, nullptr, half_scene_ubo);

					bool half_depth_dirty = false;
					const float bilateral_z_near = p_render_data->scene_data->cam_projection.get_z_near();
					const float bilateral_z_far = p_render_data->scene_data->cam_projection.get_z_far();
					const bool bilateral_is_ortho = p_render_data->scene_data->cam_orthogonal;

					struct PendingHalfResComposite {
						bool active = false;
						bool use_bilateral = false;
						RID half_color;
						RID half_depth;
						RID full_back_depth;
						Size2i composite_half_size;
						float z_near = 0.05f;
						float z_far = 4000.0f;
						bool is_orthogonal = false;
					};
					PendingHalfResComposite pending_fused_half_res_composite;

					// Structural safety gate: fused composite into p_target_fb (which attaches
					// RB_TEX_DEPTH) is only permitted when RB_TEX_BACK_DEPTH was copied this frame.
					const bool allow_fused_half_res_composite = can_fuse_half_res_composite && has_valid_back_depth;

					auto composite_in_open_draw_list = [&](RD::DrawListID p_draw_list, PendingHalfResComposite &p_pending) {
						if (!p_pending.active) {
							return;
						}
						RD::get_singleton()->draw_command_begin_label("Half-Res Composite (Fused)");
						if (p_pending.use_bilateral && has_valid_back_depth && p_pending.full_back_depth.is_valid() && p_pending.half_depth.is_valid()) {
							copy_effects->composite_premul_bilateral_in_draw_list(p_draw_list, p_target_fb_format, p_pending.half_color, p_pending.half_depth, p_pending.full_back_depth, p_pending.composite_half_size, p_pending.z_near, p_pending.z_far, p_pending.is_orthogonal);
						} else {
							copy_effects->composite_premul_in_draw_list(p_draw_list, p_target_fb_format, p_pending.half_color);
						}
						RD::get_singleton()->draw_command_end_label();
						p_pending.active = false;
					};

					auto flush_standalone_half_res_composite = [&](PendingHalfResComposite &p_pending) {
						if (!p_pending.active) {
							return;
						}
						// Use a color-only framebuffer when non-MSAA so mobile TBDR GPUs (Adreno/Mali)
						// do not load/store full-res depth out of GMEM during the bilateral color composite,
						// and so sampling RB_TEX_DEPTH directly has zero attachment overlap.
						RID composite_fb = color_only_fb.is_valid() ? color_only_fb : p_target_fb;
						const bool composite_attaches_scene_depth = (composite_fb == p_target_fb);
						if (p_pending.use_bilateral && (!composite_attaches_scene_depth || has_valid_back_depth) && p_pending.full_back_depth.is_valid() && p_pending.half_depth.is_valid()) {
							copy_effects->composite_premul_bilateral_to_fb(p_pending.half_color, p_pending.half_depth, p_pending.full_back_depth, p_pending.composite_half_size, p_pending.z_near, p_pending.z_far, p_pending.is_orthogonal, composite_fb, p_render_data->render_region);
						} else {
							copy_effects->composite_premul_to_fb(p_pending.half_color, composite_fb, p_render_data->render_region);
						}
						p_pending.active = false;
					};

					auto execute_half_res_aware_segment = [&](uint32_t p_seg_start, uint32_t p_seg_count, bool p_is_final_segment) {
						if (p_seg_count == 0u) {
							return;
						}
						LocalVector<AlphaDrawRun> alpha_runs;
						plan_order_preserving_alpha_runs(half_flags.ptr() + p_seg_start, p_seg_count, kMaxHalfResPasses, alpha_runs);
						uint32_t last_non_empty_run_idx = UINT32_MAX;
						for (uint32_t ri = 0; ri < alpha_runs.size(); ++ri) {
							if (alpha_runs[ri].count > 0) {
								last_non_empty_run_idx = ri;
							}
						}
						for (uint32_t ri = 0; ri < alpha_runs.size(); ++ri) {
							AlphaDrawRun run = alpha_runs[ri];
							run.start += p_seg_start;
							if (run.count == 0) {
								continue;
							}
							const bool is_final_run = p_is_final_segment && (ri == last_non_empty_run_idx);
							if (run.use_half_res) {
								if (pending_fused_half_res_composite.active) {
									flush_standalone_half_res_composite(pending_fused_half_res_composite);
								}
								RD::get_singleton()->draw_command_begin_label("Half-Res Translucent Particles Run");
								if (half_depth_dirty) {
									if (has_valid_back_depth) {
										_render_buffers_copy_depth_texture(p_render_data, false);
										full_back_depth_tex = rb->has_texture(RB_SCOPE_BUFFERS, RB_TEX_BACK_DEPTH)
												? rb->get_texture(RB_SCOPE_BUFFERS, RB_TEX_BACK_DEPTH)
												: RID();
										src_depth_tex = full_back_depth_tex.is_valid() ? full_back_depth_tex : raw_scene_depth_tex;
									}
									if (src_depth_tex.is_valid()) {
										copy_effects->copy_depth_to_fb(src_depth_tex, half_depth_fb);
									}
									half_depth_dirty = false;
								}
								RenderListParameters half_params(render_list[RENDER_LIST_ALPHA].elements.ptr() + run.start, render_list[RENDER_LIST_ALPHA].element_info.ptr() + run.start, run.count, reverse_cull, alpha_mode, half_rp_uniform_set, base_specialization, get_debug_draw_mode() == RSE::VIEWPORT_DEBUG_DRAW_WIREFRAME, Vector2(), p_render_data->scene_data->lod_distance_multiplier, p_render_data->scene_data->screen_mesh_lod_threshold, 1, run.start, true);
								half_params.native_pass = half_native_pass;
								half_params.external_prepared_render_data = p_render_data;
								half_params.half_res_alpha = true;
								_prepare_external_color(half_params);

								Vector<Color> clear_transparent;
								clear_transparent.push_back(Color(0.0f, 0.0f, 0.0f, 0.0f));
								RD::DrawListID half_draw_list = RD::get_singleton()->draw_list_begin(half_fb, RD::DRAW_CLEAR_COLOR_0, clear_transparent, 1.0f, 0, Rect2(), breadcrumb);
								_render_list(half_draw_list, &half_params, 0, half_params.element_count);
								RD::get_singleton()->draw_list_end();

								PendingHalfResComposite composite_req;
								composite_req.active = true;
								composite_req.use_bilateral = src_depth_tex.is_valid() && half_depth_tex.is_valid();
								composite_req.half_color = half_color_tex;
								composite_req.half_depth = half_depth_tex;
								composite_req.full_back_depth = src_depth_tex;
								composite_req.composite_half_size = half_size;
								composite_req.z_near = bilateral_z_near;
								composite_req.z_far = bilateral_z_far;
								composite_req.is_orthogonal = bilateral_is_ortho;

								bool next_is_full_res_run = false;
								for (uint32_t nj = ri + 1; nj < alpha_runs.size(); ++nj) {
									if (alpha_runs[nj].count == 0) {
										continue;
									}
									next_is_full_res_run = !alpha_runs[nj].use_half_res;
									break;
								}

								if (allow_fused_half_res_composite && next_is_full_res_run) {
									// Fuse the half-res composite directly into the start of the immediately
									// following full-res transparent render pass on `p_target_fb` to avoid a
									// full-resolution color GMEM load+store round-trip on mobile TBDR GPUs.
									pending_fused_half_res_composite = composite_req;
								} else if (allow_fused_half_res_composite && is_final_run && p_invoke_flora_translucent && rb->has_flora_translucent()) {
									// Fuse the final half-res composite directly with Flora's translucent pass
									// on `p_target_fb` so mobile TBDR GPUs avoid an extra full-res color round-trip.
									RD::DrawListID fused_draw_list = RD::get_singleton()->draw_list_begin(p_target_fb, RD::DRAW_DEFAULT_ALL, Vector<Color>(), 1.0f, 0, p_render_data->render_region, breadcrumb);
									composite_in_open_draw_list(fused_draw_list, composite_req);
									invoke_flora_translucent_in_draw_list(fused_draw_list);
									RD::get_singleton()->draw_list_end();
								} else {
									flush_standalone_half_res_composite(composite_req);
								}
								RD::get_singleton()->draw_command_end_label();
							} else {
								RenderListParameters render_list_params(render_list[RENDER_LIST_ALPHA].elements.ptr() + run.start, render_list[RENDER_LIST_ALPHA].element_info.ptr() + run.start, run.count, reverse_cull, alpha_mode, ensure_full_rp_uniform_set(), base_specialization, get_debug_draw_mode() == RSE::VIEWPORT_DEBUG_DRAW_WIREFRAME, Vector2(), p_render_data->scene_data->lod_distance_multiplier, p_render_data->scene_data->screen_mesh_lod_threshold, p_render_data->scene_data->view_count, run.start, !is_reflection_probe);
								render_list_params.write_reactive = p_write_reactive;
								if (!_select_native_pass(render_list_params.pass_mode, render_list_params.view_count, render_list_params.defer_opaque_fog, p_target_fb_format, 0u, render_list_params.native_pass, p_write_reactive, false)) {
									flush_standalone_half_res_composite(pending_fused_half_res_composite);
									ERR_FAIL_MSG("Invalid native pass selection");
								}
								if (p_prepare_external_color) {
									render_list_params.external_prepared_render_data = p_render_data;
									_prepare_external_color(render_list_params);
								}
								RD::DrawListID full_draw_list = RD::get_singleton()->draw_list_begin(p_target_fb, RD::DRAW_DEFAULT_ALL, Vector<Color>(), 1.0f, 0, p_render_data->render_region, breadcrumb);
								composite_in_open_draw_list(full_draw_list, pending_fused_half_res_composite);
								_render_list(full_draw_list, &render_list_params, 0, render_list_params.element_count);
								if (is_final_run && p_invoke_flora_translucent) {
									invoke_flora_translucent_in_draw_list(full_draw_list);
								}
								RD::get_singleton()->draw_list_end();

								for (uint32_t ei = run.start; ei < run.start + run.count; ++ei) {
									const GeometryInstanceSurfaceDataCache *el = render_list[RENDER_LIST_ALPHA].elements[ei];
									if (el && el->shader && el->shader->depth_draw == SceneShaderForwardMobile::ShaderData::DEPTH_DRAW_ALWAYS) {
										half_depth_dirty = true;
										break;
									}
								}
							}
						}
						DEV_ASSERT(!pending_fused_half_res_composite.active);
						if (pending_fused_half_res_composite.active) {
							flush_standalone_half_res_composite(pending_fused_half_res_composite);
						}
					};

					if (p_has_post_alpha_split) {
						execute_half_res_aware_segment(0u, p_post_alpha_split_idx, false);
						external_screen_texture_warmed = true;
						copy_screen_texture_mobile("Copy Post-Translucency Screen Texture");
						execute_half_res_aware_segment(p_post_alpha_split_idx, alpha_total - p_post_alpha_split_idx, true);
					} else {
						execute_half_res_aware_segment(0u, alpha_total, true);
					}
					// Dedicated half_res_uniform_buffers never mutated scene_state.uniform_buffers
					// or p_render_data->scene_data->get_uniform_buffer(), so full-res SceneData UBO
					// remains active for all subsequent passes without a redundant restore upload.
					executed_order_preserving_runs = true;
				}
			}

			if (!executed_order_preserving_runs) {
				if (p_has_post_alpha_split) {
					draw_full_res_alpha_slice(0u, p_post_alpha_split_idx, false, p_write_reactive);
					external_screen_texture_warmed = true;
					copy_screen_texture_mobile("Copy Post-Translucency Screen Texture");
					draw_full_res_alpha_slice(p_post_alpha_split_idx, alpha_total - p_post_alpha_split_idx, p_invoke_flora_translucent, p_write_reactive);
				} else {
					draw_full_res_alpha_slice(0u, alpha_total, p_invoke_flora_translucent, p_write_reactive);
				}
			}

			if (capture_vfx_frag_ts) {
				RD::get_singleton()->capture_timestamp("ange_vfx_frag_e");
			}

			if (p_invoke_flora_translucent && !flora_translucent_invoked) {
				rb->get_flora_subpass_resolve_callback().call(int64_t(0), int64_t(p_target_fb_format), int64_t(-2), p_render_data, p_flora_defer_fog, p_flora_has_velocity);
			}

			RD::get_singleton()->draw_command_end_label(); // Render Transparent Pass
		};

		if (use_flora_tile_vis) {
			RendererRD::FloraTileVisPassConfig flora_cfg = RendererRD::FloraTileVis::prepare_pass(
					rb,
					clear_color * inverse_luminance_multiplier,
					load_color,
					defer_fog,
					motion_vectors_required && !has_override_velocity,
					merge_transparent_pass && using_subpass_post_process);

			if (using_subpass_post_process) {
				using_subpass_post_process = merge_transparent_pass && flora_cfg.has_post_subpass;
			}

			RD::FramebufferFormatID fb_format = RD::get_singleton()->framebuffer_get_format(flora_cfg.framebuffer);
			const bool prepare_external_color = !is_reflection_probe && p_render_data->scene_data->view_count == 1 && p_render_data->get_native_camera_source().is_valid();
			RenderListParameters opaque_params(render_list[RENDER_LIST_OPAQUE].elements.ptr(), render_list[RENDER_LIST_OPAQUE].element_info.ptr(), render_list[RENDER_LIST_OPAQUE].elements.size(), reverse_cull, PASS_MODE_COLOR, rp_uniform_set, base_specialization, get_debug_draw_mode() == RSE::VIEWPORT_DEBUG_DRAW_WIREFRAME, Vector2(), p_render_data->scene_data->lod_distance_multiplier, p_render_data->scene_data->screen_mesh_lod_threshold, p_render_data->scene_data->view_count, 0, !is_reflection_probe);
			opaque_params.defer_opaque_fog = flora_cfg.defer_fog;
			if (opaque_params.element_count > 0) {
				ERR_FAIL_COND_MSG(!_select_native_pass(PASS_MODE_COLOR, opaque_params.view_count, opaque_params.defer_opaque_fog, fb_format, 0, opaque_params.native_pass), "Invalid native pass selection");
				if (prepare_external_color) {
					opaque_params.external_prepared_render_data = p_render_data;
					_prepare_external_color(opaque_params);
				}
			}
			const bool has_merged_flora_alpha = !flora_cfg.desktop_tile_compute && merge_transparent_pass && render_list[RENDER_LIST_ALPHA].element_info.size() > 0;
			RenderListParameters merged_alpha_params(render_list[RENDER_LIST_ALPHA].elements.ptr(), render_list[RENDER_LIST_ALPHA].element_info.ptr(), render_list[RENDER_LIST_ALPHA].elements.size(), reverse_cull, PASS_MODE_COLOR_TRANSPARENT, RID(), base_specialization, get_debug_draw_mode() == RSE::VIEWPORT_DEBUG_DRAW_WIREFRAME, Vector2(), p_render_data->scene_data->lod_distance_multiplier, p_render_data->scene_data->screen_mesh_lod_threshold, p_render_data->scene_data->view_count, 0, !is_reflection_probe);
			if (has_merged_flora_alpha) {
				// Subpass 3: Sky + Merged Transparent in Flora subpass container.
				ERR_FAIL_COND_MSG(!_select_native_pass(PASS_MODE_COLOR_TRANSPARENT, merged_alpha_params.view_count, false, fb_format, 3u, merged_alpha_params.native_pass), "Invalid native pass selection");
				if (prepare_external_color) {
					merged_alpha_params.external_prepared_render_data = p_render_data;
					_prepare_external_color(merged_alpha_params);
				}
			}

			RD::DrawListID draw_list = RD::get_singleton()->draw_list_begin(flora_cfg.framebuffer, flora_cfg.clear_flags, flora_cfg.clear_colors, 0.0f, 0, p_render_data->render_region, breadcrumb);

			// Subpass 0: Standard Opaque Geometry (subpass == 0).
			if (opaque_params.element_count > 0) {
				_render_list(draw_list, &opaque_params, 0, opaque_params.element_count);
			}
			RD::get_singleton()->draw_command_end_label(); // Render Opaque

			// Subpass 1: Flora Visibility Buffer + Stencil 0x80.
			RD::get_singleton()->draw_command_begin_label("Flora Subpass Vis");
			draw_list = RD::get_singleton()->draw_list_switch_to_next_pass();
			rb->get_flora_subpass_vis_callback().call(int64_t(draw_list), int64_t(fb_format), int64_t(RD::get_singleton()->draw_list_get_current_pass()), p_render_data);
			RD::get_singleton()->draw_command_end_label();

			if (!flora_cfg.desktop_tile_compute) {
				// Subpass 2: Flora Visible-Only Resolve (subpassLoad + Early-Stencil == 0x80).
				RD::get_singleton()->draw_command_begin_label("Flora Subpass Resolve");
				draw_list = RD::get_singleton()->draw_list_switch_to_next_pass();
				rb->get_flora_subpass_resolve_callback().call(int64_t(draw_list), int64_t(fb_format), int64_t(RD::get_singleton()->draw_list_get_current_pass()), p_render_data, flora_cfg.defer_fog, flora_cfg.has_velocity);
				RD::get_singleton()->draw_command_end_label();
				velocity_cleared_by_flora_subpass = flora_cfg.has_velocity;

				// Subpass 3: Sky + Merged Transparent.
				draw_list = RD::get_singleton()->draw_list_switch_to_next_pass();
				if (draw_sky || draw_sky_fog_only) {
					RD::get_singleton()->draw_command_begin_label("Draw Sky");
					sky.draw_sky(draw_list, rb, p_render_data->environment, flora_cfg.framebuffer, time, inverse_luminance_multiplier, sky_brightness_multiplier, draw_sky_fog_only ? &flat_background : nullptr);
					RD::get_singleton()->draw_command_end_label();
				}

				if (merge_transparent_pass) {
					if (has_merged_flora_alpha) {
						RD::get_singleton()->draw_command_begin_label("Render Transparent");
						merged_alpha_params.render_pass_uniform_set = _setup_render_pass_uniform_set(RENDER_LIST_ALPHA, p_render_data, is_multiview, radiance_texture, samplers, true);
						_render_list(draw_list, &merged_alpha_params, 0, merged_alpha_params.element_count);
						RD::get_singleton()->draw_command_end_label();
					}
					if (!temporal_coverage) {
						rb->get_flora_subpass_resolve_callback().call(int64_t(draw_list), int64_t(fb_format), -2 - int64_t(RD::get_singleton()->draw_list_get_current_pass()), p_render_data, flora_cfg.defer_fog, flora_cfg.has_velocity);
					}

					if (using_subpass_post_process) {
						_post_process_subpass(rb->get_internal_texture(), flora_cfg.framebuffer, p_render_data);
					}

					RD::get_singleton()->draw_command_end_label(); // Render 3D Pass
					RD::get_singleton()->draw_list_end();

					dispatch_late_particle_collision_phase(RD::get_singleton(), p_render_data, is_reflection_probe, false);
				} else {
					RD::get_singleton()->draw_list_end();
					RD::get_singleton()->draw_command_end_label(); // Render 3D Pass

					if (ce_has_pre_transparent) {
						_process_compositor_effects(RSE::COMPOSITOR_EFFECT_CALLBACK_TYPE_PRE_TRANSPARENT, p_render_data);
					}
					if (defer_fog) {
						mobile_fog.finish(rb);
					}
					fb_format = RD::get_singleton()->framebuffer_get_format(framebuffer);
					if (!is_reflection_probe && p_render_data->scene_data->view_count == 1 && rb.is_valid() && !_is_auxiliary_warmup_viewport_size(rb->get_internal_size())) {
						last_external_transparent_fb_format = fb_format;
						last_external_transparent_subpass = 0;
					}

					bool depth_copied_this_frame = false;
					if (scene_state.used_depth_texture ||
							(!is_reflection_probe && global_surface_data.depth_texture_used && !external_depth_texture_warmed)) {
						_render_buffers_ensure_depth_texture(p_render_data);
						external_depth_texture_warmed = true;
						aerial_perspective.record_scene_depth_copy(false);
						_render_buffers_copy_depth_texture(p_render_data, false);
						depth_copied_this_frame = true;
					}

					dispatch_late_particle_collision_phase(RD::get_singleton(), p_render_data, is_reflection_probe, depth_copied_this_frame);
					_append_late_generated_alpha_surfaces(p_render_data, generated_surfaces);

					uint32_t post_alpha_split_idx = UINT32_MAX;
					bool has_pre_split_screen_read = false;
					analyze_post_alpha_screen_copy(post_alpha_split_idx, has_pre_split_screen_read);
					const bool has_post_alpha_split = post_alpha_split_idx != UINT32_MAX;

					if (scene_state.used_screen_texture || global_surface_data.screen_texture_used) {
						ensure_screen_texture_mobile();
						if (scene_state.used_screen_texture && (!has_post_alpha_split || has_pre_split_screen_read)) {
							copy_screen_texture_mobile("Copy Screen Texture");
						}
					}

					if (!temporal_coverage) {
						render_unmerged_transparent_pass(framebuffer, fb_format, prepare_external_color, has_post_alpha_split, post_alpha_split_idx, depth_copied_this_frame, true, flora_cfg.defer_fog, flora_cfg.has_velocity);
					}
				}
			} else {
				// Desktop IMR 8x8 Tile VisID Bitmask DispatchIndirect Compute Resolve path.
				using_subpass_post_process = false;
				RD::get_singleton()->draw_list_end();
				RD::get_singleton()->draw_command_end_label(); // Render 3D Pass

				if (flora_cfg.has_velocity) {
					RID mv_fb = rb_data->get_motion_vectors_fb();
					if (mv_fb.is_valid()) {
						Vector<Color> mv_clear = { Color(-1.0f, -1.0f, 0.0f, 0.0f) };
						RD::get_singleton()->draw_list_begin(mv_fb, RD::DRAW_CLEAR_COLOR_0, mv_clear);
						RD::get_singleton()->draw_list_end();
						velocity_cleared_by_flora_subpass = true;
					}
				}

				RD::get_singleton()->draw_command_begin_label("Flora Tile Compute Resolve");
				resolve_flora_tiles(rb, p_render_data, flora_cfg.defer_fog, flora_cfg.has_velocity);
				RD::get_singleton()->draw_command_end_label();

				RID post_flora_fb = rb_data->get_color_fbs(RenderBufferDataForwardMobile::FB_CONFIG_RENDER_PASS);
				fb_format = RD::get_singleton()->framebuffer_get_format(post_flora_fb);
				const bool has_desktop_merged_alpha = merge_transparent_pass && render_list[RENDER_LIST_ALPHA].element_info.size() > 0;
				if (draw_sky || draw_sky_fog_only || has_desktop_merged_alpha) {
					RenderListParameters desktop_alpha_params(render_list[RENDER_LIST_ALPHA].elements.ptr(), render_list[RENDER_LIST_ALPHA].element_info.ptr(), render_list[RENDER_LIST_ALPHA].elements.size(), reverse_cull, PASS_MODE_COLOR_TRANSPARENT, RID(), base_specialization, get_debug_draw_mode() == RSE::VIEWPORT_DEBUG_DRAW_WIREFRAME, Vector2(), p_render_data->scene_data->lod_distance_multiplier, p_render_data->scene_data->screen_mesh_lod_threshold, p_render_data->scene_data->view_count, 0, !is_reflection_probe);
					if (has_desktop_merged_alpha) {
						ERR_FAIL_COND_MSG(!_select_native_pass(PASS_MODE_COLOR_TRANSPARENT, desktop_alpha_params.view_count, false, fb_format, 0, desktop_alpha_params.native_pass), "Invalid native pass selection");
						if (prepare_external_color) {
							desktop_alpha_params.external_prepared_render_data = p_render_data;
							_prepare_external_color(desktop_alpha_params);
						}
					}
					draw_list = RD::get_singleton()->draw_list_begin(post_flora_fb, RD::DRAW_DEFAULT_ALL, Vector<Color>(), 1.0f, 0, p_render_data->render_region, breadcrumb);
					if (draw_sky || draw_sky_fog_only) {
						RD::get_singleton()->draw_command_begin_label("Draw Sky");
						sky.draw_sky(draw_list, rb, p_render_data->environment, post_flora_fb, time, inverse_luminance_multiplier, sky_brightness_multiplier, draw_sky_fog_only ? &flat_background : nullptr);
						RD::get_singleton()->draw_command_end_label();
					}
					if (has_desktop_merged_alpha) {
						RD::get_singleton()->draw_command_begin_label("Render Transparent");
						desktop_alpha_params.render_pass_uniform_set = _setup_render_pass_uniform_set(RENDER_LIST_ALPHA, p_render_data, is_multiview, radiance_texture, samplers, true);
						_render_list(draw_list, &desktop_alpha_params, 0, desktop_alpha_params.element_count);
						RD::get_singleton()->draw_command_end_label();
					}
					if (merge_transparent_pass) {
						if (!temporal_coverage) {
							rb->get_flora_subpass_resolve_callback().call(int64_t(draw_list), int64_t(fb_format), -2 - int64_t(RD::get_singleton()->draw_list_get_current_pass()), p_render_data, flora_cfg.defer_fog, flora_cfg.has_velocity);
						}
					}
					RD::get_singleton()->draw_list_end();
				} else if (merge_transparent_pass) {
					if (!temporal_coverage) {
						rb->get_flora_subpass_resolve_callback().call(int64_t(0), int64_t(fb_format), int64_t(-2), p_render_data, flora_cfg.defer_fog, flora_cfg.has_velocity);
					}
				}

				if (merge_transparent_pass) {
					dispatch_late_particle_collision_phase(RD::get_singleton(), p_render_data, is_reflection_probe, false);
				} else {
					if (ce_has_pre_transparent) {
						_process_compositor_effects(RSE::COMPOSITOR_EFFECT_CALLBACK_TYPE_PRE_TRANSPARENT, p_render_data);
					}
					if (defer_fog) {
						mobile_fog.finish(rb);
					}
					if (!is_reflection_probe && p_render_data->scene_data->view_count == 1 && rb.is_valid() && !_is_auxiliary_warmup_viewport_size(rb->get_internal_size())) {
						last_external_transparent_fb_format = fb_format;
						last_external_transparent_subpass = 0;
					}
					bool depth_copied_this_frame = false;
					if (scene_state.used_depth_texture ||
							(!is_reflection_probe && global_surface_data.depth_texture_used && !external_depth_texture_warmed)) {
						_render_buffers_ensure_depth_texture(p_render_data);
						external_depth_texture_warmed = true;
						aerial_perspective.record_scene_depth_copy(false);
						_render_buffers_copy_depth_texture(p_render_data, false);
						depth_copied_this_frame = true;
					}
					dispatch_late_particle_collision_phase(RD::get_singleton(), p_render_data, is_reflection_probe, depth_copied_this_frame);
					_append_late_generated_alpha_surfaces(p_render_data, generated_surfaces);

					uint32_t post_alpha_split_idx = UINT32_MAX;
					bool has_pre_split_screen_read = false;
					analyze_post_alpha_screen_copy(post_alpha_split_idx, has_pre_split_screen_read);
					const bool has_post_alpha_split = post_alpha_split_idx != UINT32_MAX;

					if (scene_state.used_screen_texture || global_surface_data.screen_texture_used) {
						ensure_screen_texture_mobile();
						if (scene_state.used_screen_texture && (!has_post_alpha_split || has_pre_split_screen_read)) {
							copy_screen_texture_mobile("Copy Screen Texture");
						}
					}

					if (!temporal_coverage) {
						render_unmerged_transparent_pass(post_flora_fb, fb_format, prepare_external_color, has_post_alpha_split, post_alpha_split_idx, depth_copied_this_frame, true, flora_cfg.defer_fog, flora_cfg.has_velocity);
					}
				}
			}
		} else {
			RID opaque_framebuffer = defer_fog ? mobile_fog.get_framebuffer(rb, resolve_depth_buffer) : framebuffer;

			// Set clear colors.
			Vector<Color> c;
			if (!load_color) {
				Color cc = clear_color * inverse_luminance_multiplier;
				if (rb_data.is_valid()) {
					cc.a = 0; // For transparent viewport backgrounds.
				}

				c.push_back(cc); // Our render buffer.
				if (rb_data.is_valid()) {
					if (use_msaa) {
						c.push_back(clear_color * inverse_luminance_multiplier); // Our resolve buffer.
					}
					if (using_subpass_post_process) {
						c.push_back(Color()); // Our 2D buffer we're copying into.
					}
				}
			}

			if (defer_fog && copy_canvas) {
				RD::DrawListID canvas_list = RD::get_singleton()->draw_list_begin(framebuffer, RD::DRAW_DEFAULT_ALL);
				RID canvas_texture = RendererRD::TextureStorage::get_singleton()->render_target_get_rd_texture(rb->get_render_target());
				copy_effects->copy_to_drawlist(canvas_list, RD::get_singleton()->framebuffer_get_format(framebuffer), canvas_texture, !hdr_render_target, 2.0f);
				RD::get_singleton()->draw_list_end();
				copy_canvas = false;
				load_color = true; // Preserve the canvas copied into the opaque color target.
			}
			uint32_t clear_flags = load_color ? RD::DRAW_CLEAR_DEPTH : (RD::DRAW_CLEAR_COLOR_0 | RD::DRAW_CLEAR_DEPTH);
			if (defer_fog) {
				c.resize(use_msaa ? 3 : 2);
				c.write[1] = Color(0, 0, 0, 0);
				clear_flags |= RD::DRAW_CLEAR_COLOR_1;
			}
			RD::FramebufferFormatID fb_format = RD::get_singleton()->framebuffer_get_format(opaque_framebuffer);
			if (!is_reflection_probe && !is_multiview && !draw_sky && !draw_sky_fog_only) {
				const bool is_flat_color_bg = !is_environment(p_render_data->environment) ||
						environment_get_background(p_render_data->environment) == RSE::ENV_BG_CLEAR_COLOR ||
						environment_get_background(p_render_data->environment) == RSE::ENV_BG_COLOR;
				if (is_flat_color_bg) {
					const uint32_t sky_subpass = defer_fog ? 1u : 0u;
					const uint64_t sky_fog_key = (uint64_t(fb_format) << 8) | uint64_t(sky_subpass);
					if (!warmed_sky_fog_formats.has(sky_fog_key)) {
						if (warmed_sky_fog_formats.size() >= MAX_SKY_FOG_WARM_FORMATS) {
							warmed_sky_fog_formats.clear();
						}
						sky.warm_fog_only_pipeline(fb_format, sky_subpass, false);
						warmed_sky_fog_formats.insert(sky_fog_key);
					}
				}
			}
			NativePassSelection opaque_pass;
			ERR_FAIL_COND_MSG(!_select_native_pass(PASS_MODE_COLOR, p_render_data->scene_data->view_count, defer_fog, fb_format, 0, opaque_pass), "Invalid native pass selection");
			if (!is_reflection_probe && p_render_data->scene_data->view_count == 1 && rb.is_valid() && !_is_auxiliary_warmup_viewport_size(rb->get_internal_size())) {
				last_external_opaque_fb_format = fb_format;
				last_external_opaque_defer_fog = defer_fog;
				if (merge_transparent_pass) {
					last_external_transparent_fb_format = fb_format;
					last_external_transparent_subpass = defer_fog ? 1u : 0u;
				}
			}
			const bool has_merged_alpha = merge_transparent_pass && render_list[RENDER_LIST_ALPHA].element_info.size() > 0;
			RenderListParameters merged_alpha_params(render_list[RENDER_LIST_ALPHA].elements.ptr(), render_list[RENDER_LIST_ALPHA].element_info.ptr(), render_list[RENDER_LIST_ALPHA].elements.size(), reverse_cull, PASS_MODE_COLOR_TRANSPARENT, RID(), base_specialization, get_debug_draw_mode() == RSE::VIEWPORT_DEBUG_DRAW_WIREFRAME, Vector2(), p_render_data->scene_data->lod_distance_multiplier, p_render_data->scene_data->screen_mesh_lod_threshold, p_render_data->scene_data->view_count, 0, !is_reflection_probe);
			if (has_merged_alpha) {
				// The existing fog branch switches this container to subpass 1
				// before sky and merged alpha, without deferring alpha's fog.
				ERR_FAIL_COND_MSG(!_select_native_pass(PASS_MODE_COLOR_TRANSPARENT, p_render_data->scene_data->view_count, false, fb_format, defer_fog ? 1u : 0u, merged_alpha_params.native_pass), "Invalid native pass selection");
			}
			RenderListParameters opaque_params(render_list[RENDER_LIST_OPAQUE].elements.ptr(), render_list[RENDER_LIST_OPAQUE].element_info.ptr(), render_list[RENDER_LIST_OPAQUE].elements.size(), reverse_cull, PASS_MODE_COLOR, rp_uniform_set, base_specialization, get_debug_draw_mode() == RSE::VIEWPORT_DEBUG_DRAW_WIREFRAME, Vector2(), p_render_data->scene_data->lod_distance_multiplier, p_render_data->scene_data->screen_mesh_lod_threshold, p_render_data->scene_data->view_count, 0, !is_reflection_probe);
			opaque_params.native_pass = opaque_pass;
			const bool prepare_external_color = !is_reflection_probe && opaque_params.view_count == 1 && p_render_data->get_native_camera_source().is_valid();
			if (prepare_external_color) {
				opaque_params.external_prepared_render_data = p_render_data;
				_prepare_external_color(opaque_params);
				if (has_merged_alpha) {
					merged_alpha_params.external_prepared_render_data = p_render_data;
					_prepare_external_color(merged_alpha_params);
				}
			}
			RD::DrawListID draw_list = RD::get_singleton()->draw_list_begin(opaque_framebuffer, clear_flags, c, 0.0f, 0, p_render_data->render_region, breadcrumb);

			if (copy_canvas) {
				if (p_render_data->scene_data->view_count > 1) {
					WARN_PRINT_ONCE("Canvas background is not supported in multiview!");
				} else {
					RID texture = RendererRD::TextureStorage::get_singleton()->render_target_get_rd_texture(rb->get_render_target());
					bool convert_to_linear = !hdr_render_target;

					copy_effects->copy_to_drawlist(draw_list, fb_format, texture, convert_to_linear, 2.0f);
				}
			}

			if (opaque_params.element_count > 0) {
				_render_list(draw_list, &opaque_params, 0, opaque_params.element_count);
			}

			RD::get_singleton()->draw_command_end_label(); //Render Opaque
			if (defer_fog) {
				RD::get_singleton()->draw_list_switch_to_next_pass();
			}

			if (draw_sky || draw_sky_fog_only) {
				RD::get_singleton()->draw_command_begin_label("Draw Sky");

				// Note, sky.setup should have been called up above and setup stuff we need.

				sky.draw_sky(draw_list, rb, p_render_data->environment, opaque_framebuffer, time, inverse_luminance_multiplier, sky_brightness_multiplier, draw_sky_fog_only ? &flat_background : nullptr);

				RD::get_singleton()->draw_command_end_label(); // Draw Sky
			}

			if (merge_transparent_pass) {
				if (has_merged_alpha) {
					// transparent pass

					RD::get_singleton()->draw_command_begin_label("Render Transparent");

					merged_alpha_params.render_pass_uniform_set = _setup_render_pass_uniform_set(RENDER_LIST_ALPHA, p_render_data, is_multiview, radiance_texture, samplers, true);
					_render_list(draw_list, &merged_alpha_params, 0, merged_alpha_params.element_count);

					RD::get_singleton()->draw_command_end_label(); // Render Transparent Subpass
				}

				// blit to tonemap
				if (rb_data.is_valid() && using_subpass_post_process) {
					_post_process_subpass(p_render_data->render_buffers->get_internal_texture(), framebuffer, p_render_data);
				}

				RD::get_singleton()->draw_command_end_label(); // Render 3D Pass / Render Reflection Probe Pass

				RD::get_singleton()->draw_list_end();

				dispatch_late_particle_collision_phase(RD::get_singleton(), p_render_data, is_reflection_probe, false);

				// note, if MSAA is used we should get an automatic resolve of the color buffer here.

				if (use_msaa && has_depth_texture_override && !supports_depth_resolve) {
					// We don't have a fallback for this, See PR #111322
					WARN_PRINT_ONCE("MSAA Depth buffer resolve is not supported on this platform.");
				}
			} else {
				// We're done with our subpasses so end our container pass
				// note, if MSAA is used we should get an automatic resolve of the color buffer here.

				RD::get_singleton()->draw_list_end();

				RD::get_singleton()->draw_command_end_label(); // Render 3D Pass / Render Reflection Probe Pass

				// rendering effects
				if (ce_has_pre_transparent) {
					_process_compositor_effects(RSE::COMPOSITOR_EFFECT_CALLBACK_TYPE_PRE_TRANSPARENT, p_render_data);
				}
				if (defer_fog) {
					mobile_fog.finish(rb);
				}
				fb_format = RD::get_singleton()->framebuffer_get_format(framebuffer);
				if (!is_reflection_probe && p_render_data->scene_data->view_count == 1 && rb.is_valid() && !_is_auxiliary_warmup_viewport_size(rb->get_internal_size())) {
					last_external_transparent_fb_format = fb_format;
					last_external_transparent_subpass = 0;
				}

				if (use_msaa && has_depth_texture_override && !supports_depth_resolve) {
					// We don't have a fallback for this, See PR #111322
					WARN_PRINT_ONCE("MSAA Depth buffer resolve is not supported on this platform.");
				}

				bool depth_copied_this_frame = false;
				if (scene_state.used_depth_texture ||
						(!is_reflection_probe && global_surface_data.depth_texture_used && !external_depth_texture_warmed)) {
					_render_buffers_ensure_depth_texture(p_render_data);
					external_depth_texture_warmed = true;
					// Copy depth texture to backbuffer so we can read from it.
					aerial_perspective.record_scene_depth_copy(use_msaa && !supports_depth_resolve);
					_render_buffers_copy_depth_texture(p_render_data, use_msaa && !supports_depth_resolve); // Note, once fallback for has_depth_texture_override works, we also don't need to do our resolve here.
					depth_copied_this_frame = true;
				}

				dispatch_late_particle_collision_phase(RD::get_singleton(), p_render_data, is_reflection_probe, depth_copied_this_frame);
				_append_late_generated_alpha_surfaces(p_render_data, generated_surfaces);

				uint32_t post_alpha_split_idx = UINT32_MAX;
				bool has_pre_split_screen_read = false;
				analyze_post_alpha_screen_copy(post_alpha_split_idx, has_pre_split_screen_read);
				const bool has_post_alpha_split = post_alpha_split_idx != UINT32_MAX;

				if (scene_state.used_screen_texture || global_surface_data.screen_texture_used) {
					ensure_screen_texture_mobile();
					const bool need_pre_alpha_copy = (scene_state.used_screen_texture && (!has_post_alpha_split || has_pre_split_screen_read)) ||
							(!is_reflection_probe && !external_screen_texture_warmed);
					if (need_pre_alpha_copy) {
						external_screen_texture_warmed = true;
						copy_screen_texture_mobile("Copy Screen Texture");
					}
				}

				if (!temporal_coverage) {
					render_unmerged_transparent_pass(framebuffer, fb_format, prepare_external_color, has_post_alpha_split, post_alpha_split_idx, depth_copied_this_frame, false, false, false);
				}
			}
		}

		// Sparse dynamic motion vectors (0 cost for static terrain/buildings; (-1, -1) sentinel derived inline).
		if (temporal_coverage) {
			RID fb = RendererRD::MobileTAAU::reactive_framebuffer(rb, resolve_depth_buffer && supports_depth_resolve);
			auto fmt = RD::get_singleton()->framebuffer_get_format(fb);
			if (!render_list[RENDER_LIST_ALPHA].elements.is_empty()) {
				RID set = _setup_render_pass_uniform_set(RENDER_LIST_ALPHA, p_render_data, is_multiview, radiance_texture, samplers, true);
				RenderListParameters params(render_list[RENDER_LIST_ALPHA].elements.ptr(), render_list[RENDER_LIST_ALPHA].element_info.ptr(), render_list[RENDER_LIST_ALPHA].elements.size(), reverse_cull, PASS_MODE_COLOR_TRANSPARENT, set, base_specialization, get_debug_draw_mode() == RSE::VIEWPORT_DEBUG_DRAW_WIREFRAME, Vector2(), p_render_data->scene_data->lod_distance_multiplier, p_render_data->scene_data->screen_mesh_lod_threshold, p_render_data->scene_data->view_count, 0, true);
				params.write_reactive = true;
				ERR_FAIL_COND_MSG(!_select_native_pass(params.pass_mode, params.view_count, false, fmt, 0u, params.native_pass, true, false), "Invalid native pass selection");
				const bool prepare_external_color = !is_reflection_probe && p_render_data->scene_data->view_count == 1 && p_render_data->get_native_camera_source().is_valid();
				if (prepare_external_color) {
					params.external_prepared_render_data = p_render_data;
					_prepare_external_color(params);
				}
				auto dl = RD::get_singleton()->draw_list_begin(fb, RD::DRAW_CLEAR_COLOR_1, Vector<Color>({ Color(), Color(0, 0, 0, 0) }), 0.0f, 0, p_render_data->render_region);
				_render_list(dl, &params, 0, params.element_count);
				if (rb->get_flora_subpass_resolve_callback().is_valid() && rb->has_flora_translucent()) {
					rb->get_flora_subpass_resolve_callback().call(int64_t(dl), int64_t(fmt), int64_t(-2), p_render_data, false, false);
				}
				RD::get_singleton()->draw_list_end();
			} else {
				auto dl = RD::get_singleton()->draw_list_begin(fb, RD::DRAW_CLEAR_COLOR_1, Vector<Color>({ Color(), Color(0, 0, 0, 0) }), 0.0f, 0, p_render_data->render_region);
				if (rb->get_flora_subpass_resolve_callback().is_valid() && rb->has_flora_translucent()) {
					rb->get_flora_subpass_resolve_callback().call(int64_t(dl), int64_t(fmt), int64_t(-2), p_render_data, false, false);
				}
				RD::get_singleton()->draw_list_end();
			}
		}
		if (rb_data.is_valid() && motion_vectors_required && !has_override_velocity && (!use_msaa || motion_blur_active || (temporal_coverage && supports_depth_resolve))) {
			const bool need_clear = !velocity_cleared_by_flora_subpass;
			const bool need_draw = scene_state.has_dynamic_opaque_motion;
			if (need_clear || need_draw) {
				RID mv_fb = rb_data->get_motion_vectors_fb();
				if (mv_fb.is_valid()) {
					RENDER_TIMESTAMP("Render Dynamic Motion Vectors");
					RD::get_singleton()->draw_command_begin_label("Render Dynamic Motion Vectors");
					Vector<Color> mv_clear;
					BitField<RD::DrawFlags> mv_flags = RD::DRAW_DEFAULT_ALL;
					if (need_clear) {
						mv_clear.push_back(Color(-1.0f, -1.0f, 0.0f, 0.0f));
						mv_flags = RD::DRAW_CLEAR_COLOR_0;
					}
					if (need_draw) {
						RID mv_rp_set = _setup_render_pass_uniform_set(RENDER_LIST_OPAQUE, nullptr, is_multiview, RID(), samplers);
						RenderListParameters mv_params(render_list[RENDER_LIST_OPAQUE].elements.ptr(), render_list[RENDER_LIST_OPAQUE].element_info.ptr(), render_list[RENDER_LIST_OPAQUE].elements.size(), reverse_cull, PASS_MODE_MOTION_VECTORS, mv_rp_set, base_specialization, false, Vector2(), p_render_data->scene_data->lod_distance_multiplier, p_render_data->scene_data->screen_mesh_lod_threshold, p_render_data->scene_data->view_count);
						mv_params.dynamic_motion_only = true;
						_render_list_with_draw_list(&mv_params, mv_fb, mv_flags, mv_clear, 0.0f, 0u, p_render_data->render_region);
					} else {
						RD::get_singleton()->draw_list_begin(mv_fb, mv_flags, mv_clear, 0.0f, 0u, p_render_data->render_region);
						RD::get_singleton()->draw_list_end();
					}
					RD::get_singleton()->draw_command_end_label();
				}
			}
		}
	}

	if (rb_data.is_valid() && !using_subpass_post_process) {
		RD::get_singleton()->draw_command_begin_label("Post Process Pass");

		if (ce_has_post_transparent) {
			_process_compositor_effects(RSE::COMPOSITOR_EFFECT_CALLBACK_TYPE_POST_TRANSPARENT, p_render_data);
		}

		RID resolved_depth;
		if (use_msaa && !supports_depth_resolve && ((motion_blur_active && has_override_velocity) || temporal_coverage || RSG::camera_attributes->camera_attributes_uses_dof(p_render_data->camera_attributes))) {
			_render_buffers_ensure_depth_texture(p_render_data);
			_render_buffers_copy_depth_texture(p_render_data, true, true);
			resolved_depth = rb->get_texture(RB_SCOPE_BUFFERS, RB_TEX_BACK_DEPTH);
		}

		if (!after_dof.elements.is_empty()) {
			RENDER_TIMESTAMP("Mobile: Separate Translucency");
			RID fb = RendererRD::SeparateTranslucency::framebuffer(rb, use_msaa, false);
			auto fmt = RD::get_singleton()->framebuffer_get_format(fb);
			RID set = _setup_render_pass_uniform_set(RENDER_LIST_ALPHA_AFTER_DOF, p_render_data, is_multiview, radiance_texture, samplers, true);
			RenderListParameters params(after_dof.elements.ptr(), after_dof.element_info.ptr(), after_dof.elements.size(), reverse_cull, PASS_MODE_COLOR_TRANSPARENT, set, base_specialization, get_debug_draw_mode() == RSE::VIEWPORT_DEBUG_DRAW_WIREFRAME, Vector2(), p_render_data->scene_data->lod_distance_multiplier, p_render_data->scene_data->screen_mesh_lod_threshold, p_render_data->scene_data->view_count, 0, true);
			params.separate_translucency = true;
			ERR_FAIL_COND_MSG(!_select_native_pass(params.pass_mode, params.view_count, false, fmt, 0u, params.native_pass, false, true), "Invalid native pass selection");
			const bool prepare_external_color = !is_reflection_probe && p_render_data->scene_data->view_count == 1 && p_render_data->get_native_camera_source().is_valid();
			if (prepare_external_color) {
				params.external_prepared_render_data = p_render_data;
				_prepare_external_color(params);
			}
			const Vector<Color> clears = { Color(0, 0, 0, 0), Color(1, 1, 1, 1) };
			auto dl = RD::get_singleton()->draw_list_begin(fb, RD::DRAW_CLEAR_COLOR_0 | RD::DRAW_CLEAR_COLOR_1, clears, 0.0f, 0, p_render_data->render_region);
			_render_list(dl, &params, 0, params.element_count);
			RD::get_singleton()->draw_list_end();
			rb->set_separate_translucency_active(true);
		}

		if (_debug_draw_can_use_effects(get_debug_draw_mode())) {
			bokeh_dof->process_pre_temporal(p_render_data, resolved_depth.is_valid(), temporal_coverage);
		}

		if (temporal_coverage && mobile_taau) {
			mobile_taau->process(rb, *p_render_data->scene_data, resolved_depth);
		}

		// If we need extra effects we do this in its own pass
		RENDER_TIMESTAMP("Tonemap");

		_render_buffers_post_process_and_tonemap(p_render_data, use_msaa, motion_blur_active);

		RD::get_singleton()->draw_command_end_label(); // Post process pass
	}

	if (rb_data.is_valid()) {
		texture_storage->render_target_set_use_ign(rb->get_render_target(), using_subpass_post_process);
		_disable_clear_request(p_render_data);
		if (!is_reflection_probe) {
			rb_data->tick_half_res_alpha_idle();
		}
	}

	_render_buffers_debug_draw(p_render_data);
}

/* these are being called from RendererSceneRenderRD::_pre_opaque_render */

void RenderForwardMobile::_render_shadow_pass(RID p_light, RID p_shadow_atlas, int p_pass, const PagedArray<RenderGeometryInstance *> &p_instances, float p_lod_distance_multiplier, float p_screen_mesh_lod_threshold, bool p_open_pass, bool p_close_pass, bool p_clear_region, RenderingServerTypes::RenderInfo *p_render_info, const Transform3D &p_main_cam_transform, const RenderDataRD *p_scene_render_data) {
	RendererRD::LightStorage *light_storage = RendererRD::LightStorage::get_singleton();

	ERR_FAIL_COND(!light_storage->owns_light_instance(p_light));

	RID base = light_storage->light_instance_get_base_light(p_light);

	Rect2i atlas_rect;
	uint32_t atlas_size = 1;
	RID atlas_fb;

	bool using_dual_paraboloid = false;
	bool using_dual_paraboloid_flip = false;
	Vector2i dual_paraboloid_offset;
	RID render_fb;
	RID render_texture;
	float zfar;
	float split_far = 0.0f;

	bool use_pancake = false;
	bool render_cubemap = false;
	bool finalize_cubemap = false;

	bool flip_y = false;

	Projection light_projection;
	Transform3D light_transform;

	if (light_storage->light_get_type(base) == RSE::LIGHT_DIRECTIONAL) {
		//set pssm stuff
		uint64_t last_scene_shadow_pass = light_storage->light_instance_get_shadow_pass(p_light);
		if (last_scene_shadow_pass != get_scene_pass()) {
			light_storage->light_instance_set_directional_rect(p_light, light_storage->get_directional_shadow_rect());
			light_storage->directional_shadow_increase_current_light();
			light_storage->light_instance_set_shadow_pass(p_light, get_scene_pass());
		}

		use_pancake = light_storage->light_get_param(base, RSE::LIGHT_PARAM_SHADOW_PANCAKE_SIZE) > 0;
		light_projection = light_storage->light_instance_get_shadow_camera(p_light, p_pass);
		light_transform = light_storage->light_instance_get_shadow_transform(p_light, p_pass);

		atlas_rect = light_storage->light_instance_get_directional_rect(p_light);

		if (light_storage->light_directional_get_shadow_mode(base) == RSE::LIGHT_DIRECTIONAL_SHADOW_PARALLEL_4_SPLITS) {
			atlas_rect.size.width /= 2;
			atlas_rect.size.height /= 2;

			if (p_pass == 1) {
				atlas_rect.position.x += atlas_rect.size.width;
			} else if (p_pass == 2) {
				atlas_rect.position.y += atlas_rect.size.height;
			} else if (p_pass == 3) {
				atlas_rect.position += atlas_rect.size;
			}
		} else if (light_storage->light_directional_get_shadow_mode(base) == RSE::LIGHT_DIRECTIONAL_SHADOW_PARALLEL_2_SPLITS) {
			atlas_rect.size.height /= 2;

			if (p_pass == 0) {
			} else {
				atlas_rect.position.y += atlas_rect.size.height;
			}
		}

		float directional_shadow_size = light_storage->directional_shadow_get_size();
		Rect2 atlas_rect_norm = atlas_rect;
		atlas_rect_norm.position /= directional_shadow_size;
		atlas_rect_norm.size /= directional_shadow_size;
		light_storage->light_instance_set_directional_shadow_atlas_rect(p_light, p_pass, atlas_rect_norm);

		zfar = RSG::light_storage->light_get_param(base, RSE::LIGHT_PARAM_RANGE);
		split_far = light_storage->light_instance_get_directional_shadow_split(p_light, p_pass);

		render_fb = light_storage->direction_shadow_get_fb();
		render_texture = RID();
		flip_y = true;

	} else {
		//set from shadow atlas

		ERR_FAIL_COND(!light_storage->owns_shadow_atlas(p_shadow_atlas));
		ERR_FAIL_COND(!light_storage->shadow_atlas_owns_light_instance(p_shadow_atlas, p_light));

		RSG::light_storage->shadow_atlas_update(p_shadow_atlas);

		uint32_t key = light_storage->shadow_atlas_get_light_instance_key(p_shadow_atlas, p_light);

		uint32_t quadrant = (key >> RendererRD::LightStorage::QUADRANT_SHIFT) & 0x3;
		uint32_t shadow = key & RendererRD::LightStorage::SHADOW_INDEX_MASK;
		uint32_t subdivision = light_storage->shadow_atlas_get_quadrant_subdivision(p_shadow_atlas, quadrant);

		ERR_FAIL_INDEX((int)shadow, light_storage->shadow_atlas_get_quadrant_shadow_size(p_shadow_atlas, quadrant));

		uint32_t shadow_atlas_size = light_storage->shadow_atlas_get_size(p_shadow_atlas);
		uint32_t quadrant_size = shadow_atlas_size >> 1;

		atlas_rect.position.x = (quadrant & 1) * quadrant_size;
		atlas_rect.position.y = (quadrant >> 1) * quadrant_size;

		uint32_t shadow_size = (quadrant_size / subdivision);
		atlas_rect.position.x += (shadow % subdivision) * shadow_size;
		atlas_rect.position.y += (shadow / subdivision) * shadow_size;

		atlas_rect.size.width = shadow_size;
		atlas_rect.size.height = shadow_size;

		zfar = light_storage->light_get_param(base, RSE::LIGHT_PARAM_RANGE);

		if (light_storage->light_get_type(base) == RSE::LIGHT_OMNI) {
			bool wrap = (shadow + 1) % subdivision == 0;
			dual_paraboloid_offset = wrap ? Vector2i(1 - subdivision, 1) : Vector2i(1, 0);

			if (light_storage->light_omni_get_shadow_mode(base) == RSE::LIGHT_OMNI_SHADOW_CUBE) {
				render_texture = light_storage->get_cubemap(shadow_size / 2);
				render_fb = light_storage->get_cubemap_fb(shadow_size / 2, p_pass);

				light_projection = light_storage->light_instance_get_shadow_camera(p_light, p_pass);
				light_transform = light_storage->light_instance_get_shadow_transform(p_light, p_pass);
				render_cubemap = true;
				finalize_cubemap = p_pass == 5;
				atlas_fb = light_storage->shadow_atlas_get_fb(p_shadow_atlas);

				atlas_size = shadow_atlas_size;

				if (p_pass == 0) {
					_render_shadow_begin();
				}

			} else {
				atlas_rect.position.x += 1;
				atlas_rect.position.y += 1;
				atlas_rect.size.x -= 2;
				atlas_rect.size.y -= 2;

				atlas_rect.position += p_pass * atlas_rect.size * dual_paraboloid_offset;

				light_projection = light_storage->light_instance_get_shadow_camera(p_light, 0);
				light_transform = light_storage->light_instance_get_shadow_transform(p_light, 0);

				using_dual_paraboloid = true;
				using_dual_paraboloid_flip = p_pass == 1;
				render_fb = light_storage->shadow_atlas_get_fb(p_shadow_atlas);
				flip_y = true;
			}

		} else if (light_storage->light_get_type(base) == RSE::LIGHT_SPOT) {
			light_projection = light_storage->light_instance_get_shadow_camera(p_light, 0);
			light_transform = light_storage->light_instance_get_shadow_transform(p_light, 0);

			render_fb = light_storage->shadow_atlas_get_fb(p_shadow_atlas);

			flip_y = true;
		} else if (light_storage->light_get_type(base) == RSE::LIGHT_AREA) {
			Vector2 area_size = light_storage->light_area_get_size(base);
			zfar = light_storage->light_get_param(base, RSE::LIGHT_PARAM_RANGE) + area_size.length() / 2.0;

			light_transform = light_storage->light_instance_get_shadow_transform(p_light, 0);
			light_projection = light_storage->light_instance_get_shadow_camera(p_light, 0);

			render_fb = light_storage->shadow_atlas_get_fb(p_shadow_atlas);
			flip_y = true;
			using_dual_paraboloid = true;
		}
	}

	const bool is_directional_light = light_storage->light_get_type(base) == RSE::LIGHT_DIRECTIONAL;

	if (render_cubemap) {
		//rendering to cubemap
		_render_shadow_append(render_fb, p_instances, light_projection, light_transform, zfar, 0, 0, false, false, use_pancake, p_lod_distance_multiplier, p_screen_mesh_lod_threshold, Rect2(), false, true, true, true, p_render_info, p_main_cam_transform, false, 0);
		if (finalize_cubemap) {
			_render_shadow_process();
			_render_shadow_end(p_scene_render_data);

			// reblit
			Rect2 atlas_rect_norm = atlas_rect;
			atlas_rect_norm.position /= float(atlas_size);
			atlas_rect_norm.size /= float(atlas_size);
			copy_effects->copy_cubemap_to_dp(render_texture, atlas_fb, atlas_rect_norm, atlas_rect.size, light_projection.get_z_near(), zfar, false);
			atlas_rect_norm.position += Vector2(dual_paraboloid_offset) * atlas_rect_norm.size;
			copy_effects->copy_cubemap_to_dp(render_texture, atlas_fb, atlas_rect_norm, atlas_rect.size, light_projection.get_z_near(), zfar, true);

			//restore transform so it can be properly used
			light_storage->light_instance_set_shadow_transform(p_light, Projection(), light_storage->light_instance_get_base_transform(p_light), zfar, 0, 0, 0);
		}

	} else {
		//render shadow
		_render_shadow_append(render_fb, p_instances, light_projection, light_transform, zfar, 0, 0, using_dual_paraboloid, using_dual_paraboloid_flip, use_pancake, p_lod_distance_multiplier, p_screen_mesh_lod_threshold, atlas_rect, flip_y, p_clear_region, p_open_pass, p_close_pass, p_render_info, p_main_cam_transform, is_directional_light, p_pass, split_far);
	}
}

void RenderForwardMobile::_render_shadow_begin() {
	scene_state.shadow_passes.clear();
	RD::get_singleton()->draw_command_begin_label("Shadow Setup");
	_update_render_base_uniform_set();

	render_list[RENDER_LIST_SECONDARY].clear();
}

void RenderForwardMobile::_render_shadow_append(RID p_framebuffer, const PagedArray<RenderGeometryInstance *> &p_instances, const Projection &p_projection, const Transform3D &p_transform, float p_zfar, float p_bias, float p_normal_bias, bool p_use_dp, bool p_use_dp_flip, bool p_use_pancake, float p_lod_distance_multiplier, float p_screen_mesh_lod_threshold, const Rect2i &p_rect, bool p_flip_y, bool p_clear_region, bool p_begin, bool p_end, RenderingServerTypes::RenderInfo *p_render_info, const Transform3D &p_main_cam_transform, bool p_is_directional, int32_t p_cascade_index, float p_split_far) {
	SceneState::ShadowPass shadow_pass;

	if (p_render_info) {
		p_render_info->info[RSE::VIEWPORT_RENDER_INFO_TYPE_SHADOW][RSE::VIEWPORT_RENDER_INFO_DRAW_CALLS_IN_FRAME] = p_instances.size();
		p_render_info->info[RSE::VIEWPORT_RENDER_INFO_TYPE_SHADOW][RSE::VIEWPORT_RENDER_INFO_OBJECTS_IN_FRAME] = p_instances.size();
	}

	RenderSceneDataRD scene_data;
	scene_data.flip_y = !p_flip_y; // Q: Why is this inverted? Do we assume flip in shadow logic?
	scene_data.cam_projection = p_projection;
	scene_data.cam_transform = p_transform;
	scene_data.view_projection[0] = p_projection;
	scene_data.z_near = 0.0;
	scene_data.z_far = p_zfar;
	scene_data.lod_distance_multiplier = p_lod_distance_multiplier;
	scene_data.dual_paraboloid_side = p_use_dp_flip ? -1 : 1;
	scene_data.opaque_prepass_threshold = 0.1;
	scene_data.time = time;
	scene_data.time_step = time_step;
	scene_data.main_cam_transform = p_main_cam_transform;

	RenderDataRD render_data;
	render_data.scene_data = &scene_data;
	render_data.instances = &p_instances;
	render_data.render_info = p_render_info;

	Size2i screen_size = RD::get_singleton()->framebuffer_get_size(p_framebuffer);
	Size2i viewport_size = p_rect.size;
	if (viewport_size == Size2()) {
		viewport_size = screen_size;
	}
	_setup_environment(&render_data, true, screen_size, viewport_size, Color(), false, p_use_pancake);

	if (get_debug_draw_mode() == RSE::VIEWPORT_DEBUG_DRAW_DISABLE_LOD) {
		scene_data.screen_mesh_lod_threshold = 0.0;
	} else {
		scene_data.screen_mesh_lod_threshold = p_screen_mesh_lod_threshold;
	}

	PassMode pass_mode = p_use_dp ? PASS_MODE_SHADOW_DP : PASS_MODE_SHADOW;

	uint32_t render_list_from = render_list[RENDER_LIST_SECONDARY].elements.size();
	_fill_render_list(RENDER_LIST_SECONDARY, &render_data, pass_mode, true);
	uint32_t render_list_size = render_list[RENDER_LIST_SECONDARY].elements.size() - render_list_from;
	render_list[RENDER_LIST_SECONDARY].sort_by_key_range(render_list_from, render_list_size);
	_fill_instance_data(RENDER_LIST_SECONDARY, render_list_from, render_list_size, false);

	{
		//regular forward for now
		bool flip_cull = p_use_dp_flip;
		if (p_flip_y) {
			flip_cull = !flip_cull;
		}

		shadow_pass.element_from = render_list_from;
		shadow_pass.element_count = render_list_size;
		shadow_pass.flip_cull = flip_cull;
		shadow_pass.pass_mode = pass_mode;

		shadow_pass.rp_uniform_set = RID(); //will be filled later when instance buffer is complete
		shadow_pass.screen_mesh_lod_threshold = scene_data.screen_mesh_lod_threshold;
		shadow_pass.lod_distance_multiplier = scene_data.lod_distance_multiplier;

		shadow_pass.framebuffer = p_framebuffer;
		shadow_pass.clear_depth = p_begin || p_clear_region;
		shadow_pass.rect = p_rect;
		shadow_pass.is_directional = p_is_directional;
		shadow_pass.cascade_index = p_cascade_index;
		shadow_pass.projection = p_projection;
		shadow_pass.transform = p_transform;
		shadow_pass.zfar = p_zfar;
		shadow_pass.split_far = p_split_far;

		scene_state.shadow_passes.push_back(shadow_pass);
	}
}

void RenderForwardMobile::_render_shadow_process() {
	RenderingDevice *rd = RenderingDevice::get_singleton();
	if (scene_state.instance_buffer[RENDER_LIST_SECONDARY].get_size(0u) > 0u) {
		const RID inst_buf = scene_state.instance_buffer[RENDER_LIST_SECONDARY]._get_if_ready(0u);
		if (unlikely(inst_buf.is_null())) {
			WARN_PRINT_ONCE("RenderForwardMobile: secondary instance buffer unavailable (OOM); skipping shadow passes.");
			scene_state.shadow_passes.clear();
			RD::get_singleton()->draw_command_end_label();
			return;
		}
		rd->buffer_flush(inst_buf);
	}

	//render shadows one after the other, so this can be done un-barriered and the driver can optimize (as well as allow us to run compute at the same time)

	for (uint32_t i = 0; i < scene_state.shadow_passes.size(); i++) {
		//render passes need to be configured after instance buffer is done, since they need the latest version
		SceneState::ShadowPass &shadow_pass = scene_state.shadow_passes[i];
		shadow_pass.rp_uniform_set = _setup_render_pass_uniform_set(RENDER_LIST_SECONDARY, nullptr, false, RID(), RendererRD::MaterialStorage::get_singleton()->samplers_rd_get_default(), false, scene_state.shadow_passes.size() - 1u - i);
	}

	RD::get_singleton()->draw_command_end_label();
}

void RenderForwardMobile::_render_shadow_end(const RenderDataRD *p_scene_render_data) {
	RD::get_singleton()->draw_command_begin_label("Shadow Render");
	Ref<RenderSceneBuffersRD> rb = p_scene_render_data ? p_scene_render_data->render_buffers : Ref<RenderSceneBuffersRD>();
	const bool has_flora_shadow = rb.is_valid() && rb->is_flora_tile_vis_active() && rb->get_flora_shadow_callback().is_valid();

	const RenderDataRD *shadow_external_render_data =
			(p_scene_render_data && p_scene_render_data->reflection_probe.is_null() &&
					p_scene_render_data->get_native_camera_source().is_valid())
			? p_scene_render_data
			: nullptr;

	const bool is_aux_warmup_viewport = rb.is_valid() && _is_auxiliary_warmup_viewport_size(rb->get_internal_size());
	for (SceneState::ShadowPass &shadow_pass : scene_state.shadow_passes) {
		if (!is_aux_warmup_viewport && shadow_pass.pass_mode == PASS_MODE_SHADOW && shadow_pass.framebuffer.is_valid()) {
			last_external_shadow_fb_format = RD::get_singleton()->framebuffer_get_format(shadow_pass.framebuffer);
		}
		RenderListParameters render_list_parameters(render_list[RENDER_LIST_SECONDARY].elements.ptr() + shadow_pass.element_from, render_list[RENDER_LIST_SECONDARY].element_info.ptr() + shadow_pass.element_from, shadow_pass.element_count, shadow_pass.flip_cull, shadow_pass.pass_mode, shadow_pass.rp_uniform_set, scene_shader.default_specialization, false, Vector2(), shadow_pass.lod_distance_multiplier, shadow_pass.screen_mesh_lod_threshold, 1, shadow_pass.element_from);
		if (has_flora_shadow && shadow_pass.is_directional) {
			RD::FramebufferFormatID fb_format = RD::get_singleton()->framebuffer_get_format(shadow_pass.framebuffer);
			ERR_FAIL_COND_MSG(!_select_native_pass(render_list_parameters.pass_mode, render_list_parameters.view_count, render_list_parameters.defer_opaque_fog, fb_format, render_list_parameters.subpass, render_list_parameters.native_pass), "Invalid native pass selection");
			if (shadow_external_render_data) {
				render_list_parameters.external_prepared_render_data = shadow_external_render_data;
				_prepare_external_color(render_list_parameters);
			}
			RD::DrawListID draw_list = RD::get_singleton()->draw_list_begin(shadow_pass.framebuffer, shadow_pass.clear_depth ? RD::DRAW_CLEAR_DEPTH : RD::DRAW_DEFAULT_ALL, Vector<Color>(), 0.0f, 0, shadow_pass.rect);
			_render_list(draw_list, &render_list_parameters, 0, render_list_parameters.element_count);
			rb->get_flora_shadow_callback().call(int64_t(draw_list), int64_t(fb_format), shadow_pass.cascade_index, shadow_pass.rect, shadow_pass.projection, shadow_pass.transform, shadow_pass.split_far > 0.0f ? shadow_pass.split_far : shadow_pass.zfar);
			RD::get_singleton()->draw_list_end();
		} else {
			_render_list_with_draw_list(&render_list_parameters, shadow_pass.framebuffer, shadow_pass.clear_depth ? RD::DRAW_CLEAR_DEPTH : RD::DRAW_DEFAULT_ALL, Vector<Color>(), 0.0f, 0, shadow_pass.rect, shadow_external_render_data);
		}
	}

	if (has_flora_shadow) {
		rb->get_flora_shadow_callback().call(int64_t(-1), int64_t(0), int32_t(-1), Rect2i(), Projection(), Transform3D(), 0.0);
	}

	RD::get_singleton()->draw_command_end_label();
}

/* */

void RenderForwardMobile::_render_material(const Transform3D &p_cam_transform, const Projection &p_cam_projection, bool p_cam_orthogonal, const PagedArray<RenderGeometryInstance *> &p_instances, RID p_framebuffer, const Rect2i &p_region, float p_exposure_normalization) {
	RENDER_TIMESTAMP("Setup Rendering 3D Material");

	RD::get_singleton()->draw_command_begin_label("Render 3D Material");

	_update_render_base_uniform_set();

	RenderSceneDataRD scene_data;
	scene_data.cam_projection = p_cam_projection;
	scene_data.cam_transform = p_cam_transform;
	scene_data.view_projection[0] = p_cam_projection;
	scene_data.dual_paraboloid_side = 0;
	scene_data.material_uv2_mode = false;
	scene_data.opaque_prepass_threshold = 0.0f;
	scene_data.emissive_exposure_normalization = p_exposure_normalization;
	scene_data.time = time;
	scene_data.time_step = time_step;
	scene_data.main_cam_transform = p_cam_transform;

	RenderDataRD render_data;
	render_data.scene_data = &scene_data;
	render_data.instances = &p_instances;

	Size2i screen_size = RD::get_singleton()->framebuffer_get_size(p_framebuffer);
	Size2i viewport_size = p_region.size;
	if (viewport_size == Size2()) {
		viewport_size = screen_size;
	}
	_setup_environment(&render_data, true, screen_size, viewport_size, Color());

	PassMode pass_mode = PASS_MODE_DEPTH_MATERIAL;
	_fill_render_list(RENDER_LIST_SECONDARY, &render_data, pass_mode);
	render_list[RENDER_LIST_SECONDARY].sort_by_key();
	_fill_instance_data(RENDER_LIST_SECONDARY);

	RID rp_uniform_set = _setup_render_pass_uniform_set(RENDER_LIST_SECONDARY, nullptr, false, RID(), RendererRD::MaterialStorage::get_singleton()->samplers_rd_get_default());

	RENDER_TIMESTAMP("Render 3D Material");

	{
		RenderListParameters render_list_params(render_list[RENDER_LIST_SECONDARY].elements.ptr(), render_list[RENDER_LIST_SECONDARY].element_info.ptr(), render_list[RENDER_LIST_SECONDARY].elements.size(), true, pass_mode, rp_uniform_set, scene_shader.default_specialization);
		//regular forward for now
		Vector<Color> clear = {
			Color(0, 0, 0, 0),
			Color(0, 0, 0, 0),
			Color(0, 0, 0, 0),
			Color(0, 0, 0, 0),
			Color(0, 0, 0, 0)
		};
		const RD::FramebufferFormatID fb_format = RD::get_singleton()->framebuffer_get_format(p_framebuffer);
		ERR_FAIL_COND_MSG(!_select_native_pass(render_list_params.pass_mode, render_list_params.view_count, render_list_params.defer_opaque_fog, fb_format, render_list_params.subpass, render_list_params.native_pass), "Invalid native pass selection");
		RD::DrawListID draw_list = RD::get_singleton()->draw_list_begin(p_framebuffer, RD::DRAW_CLEAR_ALL, clear, 0.0f, 0, p_region);
		_render_list(draw_list, &render_list_params, 0, render_list_params.element_count);
		RD::get_singleton()->draw_list_end();
	}

	RD::get_singleton()->draw_command_end_label();
}

void RenderForwardMobile::_render_uv2(const PagedArray<RenderGeometryInstance *> &p_instances, RID p_framebuffer, const Rect2i &p_region) {
	RENDER_TIMESTAMP("Setup Rendering UV2");

	RD::get_singleton()->draw_command_begin_label("Render UV2");

	_update_render_base_uniform_set();

	RenderSceneDataRD scene_data;
	scene_data.dual_paraboloid_side = 0;
	scene_data.material_uv2_mode = true;
	scene_data.emissive_exposure_normalization = -1.0;

	RenderDataRD render_data;
	render_data.scene_data = &scene_data;
	render_data.instances = &p_instances;

	Size2i screen_size = RD::get_singleton()->framebuffer_get_size(p_framebuffer);
	Size2i viewport_size = p_region.size;
	if (viewport_size == Size2()) {
		viewport_size = screen_size;
	}
	_setup_environment(&render_data, true, screen_size, viewport_size, Color());

	PassMode pass_mode = PASS_MODE_DEPTH_MATERIAL;
	_fill_render_list(RENDER_LIST_SECONDARY, &render_data, pass_mode);
	render_list[RENDER_LIST_SECONDARY].sort_by_key();
	_fill_instance_data(RENDER_LIST_SECONDARY);

	RID rp_uniform_set = _setup_render_pass_uniform_set(RENDER_LIST_SECONDARY, nullptr, false, RID(), RendererRD::MaterialStorage::get_singleton()->samplers_rd_get_default());

	RENDER_TIMESTAMP("Render 3D Material");

	{
		RenderListParameters render_list_params(render_list[RENDER_LIST_SECONDARY].elements.ptr(), render_list[RENDER_LIST_SECONDARY].element_info.ptr(), render_list[RENDER_LIST_SECONDARY].elements.size(), true, pass_mode, rp_uniform_set, scene_shader.default_specialization, false);
		//regular forward for now
		Vector<Color> clear = {
			Color(0, 0, 0, 0),
			Color(0, 0, 0, 0),
			Color(0, 0, 0, 0),
			Color(0, 0, 0, 0),
			Color(0, 0, 0, 0)
		};

		const RD::FramebufferFormatID fb_format = RD::get_singleton()->framebuffer_get_format(p_framebuffer);
		ERR_FAIL_COND_MSG(!_select_native_pass(render_list_params.pass_mode, render_list_params.view_count, render_list_params.defer_opaque_fog, fb_format, render_list_params.subpass, render_list_params.native_pass), "Invalid native pass selection");
		RD::DrawListID draw_list = RD::get_singleton()->draw_list_begin(p_framebuffer, RD::DRAW_CLEAR_ALL, clear, 0.0f, 0, p_region);

		const int uv_offset_count = 9;
		static const Vector2 uv_offsets[uv_offset_count] = {
			Vector2(-1, 1),
			Vector2(1, 1),
			Vector2(1, -1),
			Vector2(-1, -1),
			Vector2(-1, 0),
			Vector2(1, 0),
			Vector2(0, -1),
			Vector2(0, 1),
			Vector2(0, 0),

		};

		for (int i = 0; i < uv_offset_count; i++) {
			Vector2 ofs = uv_offsets[i];
			ofs.x /= p_region.size.width;
			ofs.y /= p_region.size.height;
			render_list_params.uv_offset = ofs;
			_render_list(draw_list, &render_list_params, 0, render_list_params.element_count); //first wireframe, for pseudo conservative
		}
		render_list_params.uv_offset = Vector2();
		_render_list(draw_list, &render_list_params, 0, render_list_params.element_count); //second regular triangles

		RD::get_singleton()->draw_list_end();
	}

	RD::get_singleton()->draw_command_end_label();
}

void RenderForwardMobile::_render_sdfgi(Ref<RenderSceneBuffersRD> p_render_buffers, const Vector3i &p_from, const Vector3i &p_size, const AABB &p_bounds, const PagedArray<RenderGeometryInstance *> &p_instances, const RID &p_albedo_texture, const RID &p_emission_texture, const RID &p_emission_aniso_texture, const RID &p_geom_facing_texture, float p_exposure_normalization) {
	// we don't do SDFGI in low end..
}

void RenderForwardMobile::_render_particle_collider_heightfield(RID p_fb, const Transform3D &p_cam_transform, const Projection &p_cam_projection, const PagedArray<RenderGeometryInstance *> &p_instances) {
	_render_particle_collider_heightfield_impl(p_fb, p_cam_transform, p_cam_projection, p_instances, nullptr);
}

Error RenderForwardMobile::_render_particle_collider_heightfield_checked(RID p_fb, const Transform3D &p_cam_transform, const Projection &p_cam_projection, const PagedArray<RenderGeometryInstance *> &p_instances, RendererRD::HeightCaptureCheckedSink &r_sink) {
	return _render_particle_collider_heightfield_impl(p_fb, p_cam_transform, p_cam_projection, p_instances, &r_sink);
}

Error RenderForwardMobile::_render_particle_collider_heightfield_impl(RID p_fb, const Transform3D &p_cam_transform, const Projection &p_cam_projection, const PagedArray<RenderGeometryInstance *> &p_instances, RendererRD::HeightCaptureCheckedSink *p_sink) {
	if (p_sink && p_sink->get_error() != OK) {
		return p_sink->get_error();
	}
	if (!p_sink) {
		RENDER_TIMESTAMP("Setup GPUParticlesCollisionHeightField3D");
		RD::get_singleton()->draw_command_begin_label("Render Collider Heightfield");
	}

	Error setup_error = OK;
	Error *setup_result = p_sink ? &setup_error : nullptr;
	_update_render_base_uniform_set(setup_result);
	if (p_sink && setup_error != OK) {
		return p_sink->reject(setup_error);
	}

	RenderSceneDataRD scene_data;
	scene_data.flip_y = true;
	scene_data.cam_projection = p_cam_projection;
	scene_data.cam_transform = p_cam_transform;
	scene_data.view_projection[0] = p_cam_projection;
	scene_data.z_near = 0.0;
	scene_data.z_far = p_cam_projection.get_z_far();
	scene_data.dual_paraboloid_side = 0;
	scene_data.opaque_prepass_threshold = 0.0;
	scene_data.time = time;
	scene_data.time_step = time_step;
	scene_data.main_cam_transform = p_cam_transform;

	RenderDataRD render_data;
	render_data.scene_data = &scene_data;
	render_data.instances = &p_instances;

	Size2i screen_size = RD::get_singleton()->framebuffer_get_size(p_fb);
	_setup_environment(&render_data, true, screen_size, screen_size, Color(), false, false, RID(), setup_result);
	if (p_sink && setup_error != OK) {
		return p_sink->reject(setup_error);
	}

	PassMode pass_mode = PASS_MODE_SHADOW;

	_fill_render_list(RENDER_LIST_SECONDARY, &render_data, pass_mode);
	render_list[RENDER_LIST_SECONDARY].sort_by_key();
	_fill_instance_data(RENDER_LIST_SECONDARY, 0, -1, true, setup_result);
	if (p_sink && setup_error != OK) {
		return p_sink->reject(setup_error);
	}

	RID rp_uniform_set = _setup_render_pass_uniform_set(RENDER_LIST_SECONDARY, nullptr, false, RID(), RendererRD::MaterialStorage::get_singleton()->samplers_rd_get_default(), false, 0u, setup_result);
	if (p_sink && setup_error != OK) {
		return p_sink->reject(setup_error);
	}

	if (!p_sink) {
		RENDER_TIMESTAMP("Render Collider Heightfield");
	}

	{
		//regular forward for now
		RenderListParameters render_list_params(render_list[RENDER_LIST_SECONDARY].elements.ptr(), render_list[RENDER_LIST_SECONDARY].element_info.ptr(), render_list[RENDER_LIST_SECONDARY].elements.size(), false, pass_mode, rp_uniform_set, scene_shader.default_specialization);
		if (p_sink) {
			_render_height_list_checked(&render_list_params, p_fb, *p_sink);
		} else {
			_render_list_with_draw_list(&render_list_params, p_fb, RD::DRAW_CLEAR_DEPTH);
		}
	}
	if (!p_sink) {
		RD::get_singleton()->draw_command_end_label();
	}
	return p_sink ? p_sink->get_error() : OK;
}

void RenderForwardMobile::base_uniforms_changed() {
	if (!render_base_uniform_set.is_null() && RD::get_singleton()->uniform_set_is_valid(render_base_uniform_set)) {
		RD::get_singleton()->free_rid(render_base_uniform_set);
	}
	render_base_uniform_set = RID();
}

void RenderForwardMobile::_update_render_base_uniform_set(Error *p_error, Vector<RD::Uniform> *p_native_sources) {
	if (p_native_sources) {
#ifdef MODULE_TEXTURE_STREAMING_ENABLED
		if (p_error) {
			*p_error = ERR_UNAVAILABLE;
		}
		return;
#endif
		if (!p_error) {
			return;
		}
		if (!RD::get_singleton() || !RD::get_singleton()->native_immutable_is_render_thread()) {
			*p_error = ERR_UNAUTHORIZED;
			return;
		}
		*p_error = OK;
		if (ltc.lut1_texture.is_null() || ltc.lut2_texture.is_null() ||
				native_qualification_zero_storage_buffer.is_null() || native_qualification_zero_uniform_buffer.is_null()) {
			*p_error = ERR_BUSY;
			return;
		}
	}

	RendererRD::LightStorage *light_storage = RendererRD::LightStorage::get_singleton();

	if (p_native_sources || render_base_uniform_set.is_null() || !RD::get_singleton()->uniform_set_is_valid(render_base_uniform_set) || (lightmap_texture_array_version != light_storage->lightmap_array_get_version())) {
		if (!p_native_sources && render_base_uniform_set.is_valid() && RD::get_singleton()->uniform_set_is_valid(render_base_uniform_set)) {
			RD::get_singleton()->free_rid(render_base_uniform_set);
		}

		if (!p_native_sources) {
			lightmap_texture_array_version = light_storage->lightmap_array_get_version();
		}

		auto *texture_storage = RendererRD::TextureStorage::get_singleton();
		// The fixed qualification scene has no lights, probes, lightmaps, decals,
		// or globals. Use fixed zero-initialized Set-0 buffers so live per-frame
		// mutable renderer buffers are never pinned immutable.
		const RID fixed_atlas = p_native_sources
				? texture_storage->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_BLACK)
				: RID();
		const RID fixed_storage = p_native_sources ? native_qualification_zero_storage_buffer : RID();
		const RID fixed_uniform = p_native_sources ? native_qualification_zero_uniform_buffer : RID();
		thread_local LocalVector<RD::Uniform> uniforms;
		uniforms.clear();

		{
			RD::Uniform u;
			u.binding = 2;
			u.uniform_type = RD::UNIFORM_TYPE_SAMPLER;
			u.append_id(scene_shader.shadow_sampler);
			u.immutable_sampler = true;
			uniforms.push_back(u);
		}

		{
			RD::Uniform u;
			u.binding = 3;
			u.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
			u.append_id(p_native_sources ? fixed_storage : RendererRD::LightStorage::get_singleton()->get_omni_light_buffer());
			uniforms.push_back(u);
		}
		{
			RD::Uniform u;
			u.binding = 4;
			u.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
			u.append_id(p_native_sources ? fixed_storage : RendererRD::LightStorage::get_singleton()->get_spot_light_buffer());
			uniforms.push_back(u);
		}
		{
			RD::Uniform u;
			u.binding = 5;
			u.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
			u.append_id(p_native_sources ? fixed_storage : RendererRD::LightStorage::get_singleton()->get_area_light_buffer());
			uniforms.push_back(u);
		}

		{
			RD::Uniform u;
			u.binding = 6;
			u.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
			u.append_id(p_native_sources ? fixed_storage : RendererRD::LightStorage::get_singleton()->get_reflection_probe_buffer());
			uniforms.push_back(u);
		}
		{
			RD::Uniform u;
			u.binding = 7;
			u.uniform_type = RD::UNIFORM_TYPE_UNIFORM_BUFFER;
			u.append_id(p_native_sources ? fixed_uniform : RendererRD::LightStorage::get_singleton()->get_directional_light_buffer());
			uniforms.push_back(u);
		}
		{
			RD::Uniform u;
			u.binding = 8;
			u.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
			u.append_id(p_native_sources ? fixed_storage : scene_state.lightmap_buffer);
			uniforms.push_back(u);
		}
		{
			RD::Uniform u;
			u.binding = 9;
			u.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
			u.append_id(p_native_sources ? fixed_storage : scene_state.lightmap_capture_buffer);
			uniforms.push_back(u);
		}
		{
			RD::Uniform u;
			u.binding = 10;
			u.uniform_type = RD::UNIFORM_TYPE_TEXTURE;
			RID decal_atlas = p_native_sources ? fixed_atlas : texture_storage->decal_atlas_get_texture();
			u.append_id(decal_atlas);
			uniforms.push_back(u);
		}
		{
			RD::Uniform u;
			u.binding = 11;
			u.uniform_type = RD::UNIFORM_TYPE_TEXTURE;
			RID decal_atlas = p_native_sources ? fixed_atlas : texture_storage->decal_atlas_get_texture_srgb();
			u.append_id(decal_atlas);
			uniforms.push_back(u);
		}
		{
			RD::Uniform u;
			u.binding = 12;
			u.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
			u.append_id(p_native_sources ? fixed_storage : RendererRD::TextureStorage::get_singleton()->get_decal_buffer());
			uniforms.push_back(u);
		}

		{
			RD::Uniform u;
			u.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
			u.binding = 13;
			u.append_id(p_native_sources ? fixed_storage : RendererRD::MaterialStorage::get_singleton()->global_shader_uniforms_get_storage_buffer());
			uniforms.push_back(u);
		}

		{
			RD::Uniform u;
			u.binding = 14;
			u.uniform_type = RD::UNIFORM_TYPE_SAMPLER;
			u.append_id(RendererRD::MaterialStorage::get_singleton()->sampler_rd_get_default(RSE::CanvasItemTextureFilter::CANVAS_ITEM_TEXTURE_FILTER_LINEAR_WITH_MIPMAPS, RSE::CanvasItemTextureRepeat::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED));
			uniforms.push_back(u);
		}

		if (!p_error) { // Lookup-table for Area Lights - Linearly transformed cosines (LTC)
			if (ltc.lut1_texture.is_null() || ltc.lut2_texture.is_null()) {
				Ref<Image> lut1_image;
				int dimensions = LTC_LUT_DIMENSIONS;
				int lut1_bytes = 4 * dimensions * dimensions;
				size_t lut1_size = lut1_bytes * 4; // float

				Vector<uint8_t> lut1_data;
				lut1_data.resize(lut1_size);

				memcpy(lut1_data.ptrw(), LTC_LUT1, lut1_size);
				lut1_image = Image::create_from_data(dimensions, dimensions, false, Image::FORMAT_RGBAF, lut1_data);

				ltc.lut1_texture = RS::get_singleton()->texture_2d_create(lut1_image);

				int lut2_bytes = 4 * dimensions * dimensions;
				size_t lut2_size = lut2_bytes * 4;

				Ref<Image> lut2_image;
				Vector<uint8_t> lut2_data;
				lut2_data.resize(lut2_size);

				memcpy(lut2_data.ptrw(), LTC_LUT2, lut2_size);
				lut2_image = Image::create_from_data(dimensions, dimensions, false, Image::FORMAT_RGBAF, lut2_data);

				ltc.lut2_texture = RS::get_singleton()->texture_2d_create(lut2_image);
			}
		} else { // Lookup-table for Area Lights - Linearly transformed cosines (LTC)
			int dimensions = LTC_LUT_DIMENSIONS;
			if (ltc.lut1_texture.is_null()) {
				Ref<Image> lut1_image;
				int lut1_bytes = 4 * dimensions * dimensions;
				size_t lut1_size = lut1_bytes * 4; // float

				Vector<uint8_t> lut1_data;
				lut1_data.resize(lut1_size);

				memcpy(lut1_data.ptrw(), LTC_LUT1, lut1_size);
				lut1_image = Image::create_from_data(dimensions, dimensions, false, Image::FORMAT_RGBAF, lut1_data);

				if (p_error && lut1_image.is_null()) {
					*p_error = ERR_CANT_CREATE;
					return;
				}
				ltc.lut1_texture = RS::get_singleton()->texture_2d_create(lut1_image);
				if (p_error && ltc.lut1_texture.is_null()) {
					*p_error = ERR_CANT_CREATE;
					return;
				}
			}
			if (ltc.lut2_texture.is_null()) {
				int lut2_bytes = 4 * dimensions * dimensions;
				size_t lut2_size = lut2_bytes * 4;

				Ref<Image> lut2_image;
				Vector<uint8_t> lut2_data;
				lut2_data.resize(lut2_size);

				memcpy(lut2_data.ptrw(), LTC_LUT2, lut2_size);
				lut2_image = Image::create_from_data(dimensions, dimensions, false, Image::FORMAT_RGBAF, lut2_data);

				if (p_error && lut2_image.is_null()) {
					*p_error = ERR_CANT_CREATE;
					return;
				}
				ltc.lut2_texture = RS::get_singleton()->texture_2d_create(lut2_image);
				if (p_error && ltc.lut2_texture.is_null()) {
					*p_error = ERR_CANT_CREATE;
					return;
				}
			}
		}

		{
			RD::Uniform u;
			u.binding = 15;
			u.uniform_type = RD::UNIFORM_TYPE_TEXTURE;
			const RID texture = RendererRD::TextureStorage::get_singleton()->texture_get_rd_texture(ltc.lut1_texture);
			if (p_error && texture.is_null()) {
				*p_error = ERR_CANT_CREATE;
				return;
			}
			u.append_id(texture);
			uniforms.push_back(u);
		}

		{
			RD::Uniform u;
			u.binding = 16;
			u.uniform_type = RD::UNIFORM_TYPE_TEXTURE;
			const RID texture = RendererRD::TextureStorage::get_singleton()->texture_get_rd_texture(ltc.lut2_texture);
			if (p_error && texture.is_null()) {
				*p_error = ERR_CANT_CREATE;
				return;
			}
			u.append_id(texture);
			uniforms.push_back(u);
		}

		{
			RD::Uniform u;
			u.binding = 17;
			u.uniform_type = RD::UNIFORM_TYPE_TEXTURE;
			RID decal_atlas = p_native_sources ? fixed_atlas : texture_storage->area_light_atlas_get_texture();
			u.append_id(decal_atlas);
			uniforms.push_back(u);
		}

		uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 18, kulla_conty_lut.get_texture()));

		if (p_native_sources) {
			Vector<RD::Uniform> sources;
			if (sources.resize(uniforms.size()) != OK) {
				*p_error = ERR_OUT_OF_MEMORY;
				return;
			}
			for (uint32_t i = 0; i < uniforms.size(); i++) {
				sources.write[i] = uniforms[i];
			}
			*p_native_sources = std::move(sources);
			return;
		}

		render_base_uniform_set = UniformSetCacheRD::get_singleton()->get_cache_vec(scene_shader.default_shader_rd, SCENE_UNIFORM_SET, uniforms);
	}
	if (p_error && !RD::get_singleton()->uniform_set_is_valid(render_base_uniform_set)) {
		*p_error = ERR_CANT_CREATE;
	}
}

RID RenderForwardMobile::_render_buffers_get_normal_texture(Ref<RenderSceneBuffersRD> p_render_buffers) {
	return RID();
}

RID RenderForwardMobile::_render_buffers_get_velocity_texture(Ref<RenderSceneBuffersRD> p_render_buffers) {
	if (p_render_buffers.is_null() || !p_render_buffers->has_velocity_buffer(false)) {
		return RID();
	}
	return p_render_buffers->get_velocity_buffer(false);
}

void RenderForwardMobile::SceneState::grow_instance_buffer(RenderListType p_render_list, uint32_t p_req_element_count, bool p_append) {
	if (p_req_element_count > 0) {
		if (instance_buffer[p_render_list].get_size(0u) < p_req_element_count * sizeof(SceneState::InstanceData)) {
			instance_buffer[p_render_list].uninit();
			uint32_t new_size = Math::nearest_power_of_2_templated(MAX(uint64_t(INSTANCE_DATA_BUFFER_MIN_SIZE), p_req_element_count));
			instance_buffer[p_render_list].set_storage_size(0u, new_size * sizeof(SceneState::InstanceData));
			curr_gpu_ptr[p_render_list] = nullptr;
		}

		const bool must_remap = instance_buffer[p_render_list].prepare_for_map(p_append);
		if (must_remap) {
			curr_gpu_ptr[p_render_list] = nullptr;
		}
	} else if (instance_buffer[p_render_list].shrink_if_idle()) {
		curr_gpu_ptr[p_render_list] = nullptr;
	}
}

void RenderForwardMobile::_fill_instance_data(RenderListType p_render_list, uint32_t p_offset, int32_t p_max_elements, bool p_update_buffer, Error *p_error) {
	RenderList *rl = &render_list[p_render_list];
	uint32_t element_total = p_max_elements >= 0 ? uint32_t(p_max_elements) : rl->elements.size();

	rl->element_info.resize(p_offset + element_total);

	uint64_t frame = RSG::rasterizer->get_frame_number();

	scene_state.grow_instance_buffer(p_render_list, p_offset + element_total, p_offset != 0u);
	if (element_total > 0u && scene_state.instance_buffer[p_render_list]._get_if_ready(0u).is_null()) {
		if (p_error) {
			*p_error = ERR_CANT_CREATE;
		}
		memset(rl->element_info.ptr() + p_offset, 0, sizeof(RenderElementInfo) * element_total);
		return;
	}
	if (!scene_state.curr_gpu_ptr[p_render_list] && element_total > 0u) {
		// The old buffer was replaced for another larger one. We must start copying from scratch.
		element_total += p_offset;
		p_offset = 0u;
		scene_state.curr_gpu_ptr[p_render_list] = reinterpret_cast<SceneState::InstanceData *>(scene_state.instance_buffer[p_render_list].map_raw_for_upload(0u));
		if (!scene_state.curr_gpu_ptr[p_render_list]) {
			if (p_error) {
				*p_error = ERR_CANT_CREATE;
			}
			memset(rl->element_info.ptr() + p_offset, 0, sizeof(RenderElementInfo) * element_total);
			return;
		}
	}
	const GeometryInstanceForwardMobile *prev_inst = nullptr;
	uint32_t prev_omni_lights[2] = { 0xFFFFFFFFu, 0xFFFFFFFFu };
	uint32_t prev_spot_lights[2] = { 0xFFFFFFFFu, 0xFFFFFFFFu };
	uint32_t prev_area_lights[2] = { 0xFFFFFFFFu, 0xFFFFFFFFu };
	uint32_t prev_decals[2] = { 0xFFFFFFFFu, 0xFFFFFFFFu };
	uint32_t prev_reflection_probes[2] = { 0xFFFFFFFFu, 0xFFFFFFFFu };
	ParticleLightDecalCounts prev_counts;
	for (uint32_t i = 0; i < element_total; i++) {
		GeometryInstanceSurfaceDataCache *surface = rl->elements[i + p_offset];
		GeometryInstanceForwardMobile *inst = surface->owner;

		SceneState::InstanceData instance_data;

		if (inst->prev_transform_dirty && frame > inst->prev_transform_change_frame && inst->prev_transform_change_frame) {
			inst->prev_transform = inst->transform;
			inst->prev_transform_dirty = false;
		}

		if (inst->store_transform_cache) {
			RendererRD::MaterialStorage::store_transform_transposed_3x4(inst->transform, instance_data.transform);
			RendererRD::MaterialStorage::store_transform_transposed_3x4(inst->prev_transform, instance_data.prev_transform);

#ifdef REAL_T_IS_DOUBLE
			// Split the origin into two components, the float approximation and the missing precision.
			// In the shader we will combine these back together to restore the lost precision.
			RendererRD::MaterialStorage::split_double(inst->transform.origin.x, &instance_data.transform[3], &instance_data.model_precision[0]);
			RendererRD::MaterialStorage::split_double(inst->transform.origin.y, &instance_data.transform[7], &instance_data.model_precision[1]);
			RendererRD::MaterialStorage::split_double(inst->transform.origin.z, &instance_data.transform[11], &instance_data.model_precision[2]);
			RendererRD::MaterialStorage::split_double(inst->prev_transform.origin.x, &instance_data.prev_transform[3], &instance_data.prev_model_precision[0]);
			RendererRD::MaterialStorage::split_double(inst->prev_transform.origin.y, &instance_data.prev_transform[7], &instance_data.prev_model_precision[1]);
			RendererRD::MaterialStorage::split_double(inst->prev_transform.origin.z, &instance_data.prev_transform[11], &instance_data.prev_model_precision[2]);
#endif
		} else {
			RendererRD::MaterialStorage::store_transform_transposed_3x4(Transform3D(), instance_data.transform);
			RendererRD::MaterialStorage::store_transform_transposed_3x4(Transform3D(), instance_data.prev_transform);
#ifdef REAL_T_IS_DOUBLE
			memset(instance_data.model_precision, 0, sizeof(instance_data.model_precision));
			memset(instance_data.prev_model_precision, 0, sizeof(instance_data.prev_model_precision));
#endif
		}

		instance_data.flags = inst->flags_cache;
		instance_data.gi_offset = inst->gi_offset_cache;
		instance_data.layer_mask = inst->layer_mask;
		instance_data.instance_uniforms_ofs = uint32_t(inst->shader_uniforms_offset);
		instance_data.set_lightmap_uv_scale(inst->lightmap_uv_scale);

		AABB surface_aabb = AABB(Vector3(0.0, 0.0, 0.0), Vector3(1.0, 1.0, 1.0));
		uint64_t format = RendererRD::MeshStorage::get_singleton()->mesh_surface_get_format(surface->surface);
		Vector4 uv_scale = Vector4(0.0, 0.0, 0.0, 0.0);

		if (format & RSE::ARRAY_FLAG_COMPRESS_ATTRIBUTES) {
			surface_aabb = RendererRD::MeshStorage::get_singleton()->mesh_surface_get_aabb(surface->surface);
			uv_scale = RendererRD::MeshStorage::get_singleton()->mesh_surface_get_uv_scale(surface->surface);
		}

		ParticleLightDecalCounts particle_counts;
		if (inst == prev_inst) {
			instance_data.omni_lights[0] = prev_omni_lights[0];
			instance_data.omni_lights[1] = prev_omni_lights[1];
			instance_data.spot_lights[0] = prev_spot_lights[0];
			instance_data.spot_lights[1] = prev_spot_lights[1];
			instance_data.area_lights[0] = prev_area_lights[0];
			instance_data.area_lights[1] = prev_area_lights[1];
			instance_data.decals[0] = prev_decals[0];
			instance_data.decals[1] = prev_decals[1];
			instance_data.reflection_probes[0] = prev_reflection_probes[0];
			instance_data.reflection_probes[1] = prev_reflection_probes[1];
			particle_counts = prev_counts;
		} else {
			fill_push_constant_instance_indices(&instance_data, inst, &particle_counts);
			prev_inst = inst;
			prev_omni_lights[0] = instance_data.omni_lights[0];
			prev_omni_lights[1] = instance_data.omni_lights[1];
			prev_spot_lights[0] = instance_data.spot_lights[0];
			prev_spot_lights[1] = instance_data.spot_lights[1];
			prev_area_lights[0] = instance_data.area_lights[0];
			prev_area_lights[1] = instance_data.area_lights[1];
			prev_decals[0] = instance_data.decals[0];
			prev_decals[1] = instance_data.decals[1];
			prev_reflection_probes[0] = instance_data.reflection_probes[0];
			prev_reflection_probes[1] = instance_data.reflection_probes[1];
			prev_counts = particle_counts;
		}

		uint32_t material_feedback_index = UINT32_MAX;
#ifdef MODULE_TEXTURE_STREAMING_ENABLED
		if (surface->material->material_feedback_rid.is_valid()) {
			material_feedback_index = TextureStreaming::get_singleton()->feedback_buffer_material_index(surface->material->material_feedback_rid);
		}
#endif

		instance_data.set_compressed_aabb(surface_aabb);
		instance_data.material_feedback_index = material_feedback_index;
		instance_data.set_uv_scale(uv_scale);
		instance_data.material_reactive = surface->material ? surface->material->postfx_reactive : -1.0f;
		instance_data.padding = 0u;
		// Horizon 2 [B-091]: Forward CommercialBudgetOrchestrator effective_size_scale via
		// inst->lod_bias into external particle GPU vertex scaling (0u = 1.0x zero-cost bypass).
		if (surface->external_surface_index != UINT32_MAX && inst->lod_bias > 0.0f && inst->lod_bias < 0.999f) {
			const float clamped_scale = CLAMP(inst->lod_bias, 0.25f, 1.0f);
			memcpy(&instance_data.padding, &clamped_scale, sizeof(float));
		}

		scene_state.curr_gpu_ptr[p_render_list][i + p_offset] = instance_data;

		RenderElementInfo &element_info = rl->element_info[p_offset + i];

		// Sets lod_index and uses_lightmap at once.
		element_info.value = uint32_t(surface->sort.sort_key1 & 0x1FF);
		if (particle_counts.valid) {
			element_info.particle_counts_valid = 1u;
			element_info.particle_omni_count = particle_counts.omni;
			element_info.particle_spot_count = particle_counts.spot;
			element_info.particle_has_decal = particle_counts.decal > 0u ? 1u : 0u;
		}
	}

	if (p_update_buffer && element_total > 0u) {
		RenderingDevice::get_singleton()->buffer_flush(scene_state.instance_buffer[p_render_list]._get(0u));
	}
}

_FORCE_INLINE_ static uint32_t _indices_to_primitives(RSE::PrimitiveType p_primitive, uint32_t p_indices) {
	static const uint32_t divisor[RSE::PRIMITIVE_MAX] = { 1, 2, 1, 3, 1 };
	static const uint32_t subtractor[RSE::PRIMITIVE_MAX] = { 0, 0, 1, 0, 2 };
	return (p_indices - subtractor[p_primitive]) / divisor[p_primitive];
}

void RenderForwardMobile::_fill_render_list(RenderListType p_render_list, const RenderDataRD *p_render_data, PassMode p_pass_mode, bool p_append, LocalVector<GeometryInstanceSurfaceDataCache *> *p_generated_surfaces) {
	active_render_data = (p_render_list == RENDER_LIST_OPAQUE) ? p_render_data : nullptr;
	RendererRD::MeshStorage *mesh_storage = RendererRD::MeshStorage::get_singleton();

	if (p_render_list == RENDER_LIST_OPAQUE) {
		scene_state.used_screen_texture = false;
		scene_state.used_depth_texture = false;
		scene_state.used_lightmap = false;
		scene_state.used_stencil = false;
		scene_state.used_opaque_stencil = false;
		scene_state.has_dynamic_opaque_motion = false;
	}
	uint32_t lightmap_captures_used = 0;

	Plane near_plane(-p_render_data->scene_data->cam_transform.basis.get_column(Vector3::AXIS_Z), p_render_data->scene_data->cam_transform.origin);
	near_plane.d += p_render_data->scene_data->cam_projection.get_z_near();
	float z_max = p_render_data->scene_data->cam_projection.get_z_far() - p_render_data->scene_data->cam_projection.get_z_near();

	RenderList *rl = &render_list[p_render_list];

	// Parse any updates on our geometry, updates surface caches and such
	_update_dirty_geometry_instances();

	if (!p_append) {
		rl->clear();
		if (p_render_list == RENDER_LIST_OPAQUE) {
			render_list[RENDER_LIST_ALPHA].clear(); //opaque fills alpha too
			render_list[RENDER_LIST_ALPHA_AFTER_DOF].clear();
		}
	}

	//fill list

	for (int i = 0; i < (int)p_render_data->instances->size(); i++) {
		GeometryInstanceForwardMobile *inst = static_cast<GeometryInstanceForwardMobile *>((*p_render_data->instances)[i]);

		Vector3 center = inst->transform.origin;
		if (p_render_data->scene_data->cam_orthogonal) {
			if (inst->use_aabb_center) {
				center = inst->transformed_aabb.get_support(-near_plane.normal);
			}
			inst->depth = near_plane.distance_to(center) - inst->sorting_offset;
		} else {
			if (inst->use_aabb_center) {
				center = inst->transformed_aabb.position + (inst->transformed_aabb.size * 0.5);
			}
			inst->depth = p_render_data->scene_data->cam_transform.origin.distance_to(center) - inst->sorting_offset;
		}
		uint32_t depth_layer = CLAMP(int(inst->depth * 16 / z_max), 0, 15);

		uint32_t flags = inst->base_flags; //fill flags if appropriate

		if (inst->non_uniform_scale) {
			flags |= INSTANCE_DATA_FLAGS_NON_UNIFORM_SCALE;
		}

		bool uses_lightmap = false;
		// bool uses_gi = false;

		if (p_render_list == RENDER_LIST_OPAQUE) {
			if (inst->lightmap_instance.is_valid()) {
				int32_t lightmap_cull_index = -1;
				for (uint32_t j = 0; j < scene_state.lightmaps_used; j++) {
					if (scene_state.lightmap_ids[j] == inst->lightmap_instance) {
						lightmap_cull_index = j;
						break;
					}
				}
				if (lightmap_cull_index >= 0) {
					inst->gi_offset_cache = inst->lightmap_slice_index << 16;
					inst->gi_offset_cache |= lightmap_cull_index;
					flags |= INSTANCE_DATA_FLAG_USE_LIGHTMAP;
					if (scene_state.lightmap_has_sh[lightmap_cull_index]) {
						flags |= INSTANCE_DATA_FLAG_USE_SH_LIGHTMAP;
					}
					uses_lightmap = true;
				} else {
					inst->gi_offset_cache = 0xFFFFFFFF;
				}

			} else if (inst->lightmap_sh) {
				if (lightmap_captures_used < scene_state.max_lightmap_captures) {
					const Color *src_capture = inst->lightmap_sh->sh;
					LightmapCaptureData &lcd = scene_state.lightmap_captures[lightmap_captures_used];
					for (int j = 0; j < 9; j++) {
						lcd.sh[j * 4 + 0] = src_capture[j].r;
						lcd.sh[j * 4 + 1] = src_capture[j].g;
						lcd.sh[j * 4 + 2] = src_capture[j].b;
						lcd.sh[j * 4 + 3] = src_capture[j].a;
					}
					flags |= INSTANCE_DATA_FLAG_USE_LIGHTMAP_CAPTURE;
					inst->gi_offset_cache = lightmap_captures_used;
					lightmap_captures_used++;
					uses_lightmap = true;
				}
			}

			bool transform_changed = inst->prev_transform_dirty;
			bool has_mesh_instance = inst->mesh_instance.is_valid();
			bool uses_particles = (inst->base_flags & INSTANCE_DATA_FLAG_PARTICLES) != 0;
			bool is_multimesh_with_motion = !uses_particles && (inst->base_flags & INSTANCE_DATA_FLAG_MULTIMESH) && mesh_storage->_multimesh_uses_motion_vectors_offsets(inst->data->base);
			if (transform_changed || has_mesh_instance || uses_particles || is_multimesh_with_motion) {
				flags |= INSTANCE_DATA_FLAGS_DYNAMIC;
			}
		}
		inst->flags_cache = flags;

		GeometryInstanceSurfaceDataCache *surf = inst->surface_caches;
		if (p_generated_surfaces && !surf && inst->data->base_type == RSE::INSTANCE_PARTICLES) {
			RID fill_viewport = p_render_data->source_viewport.is_valid()
					? p_render_data->source_viewport
					: (p_render_data->get_native_camera_source().is_valid() ? p_render_data->get_native_camera_source()->get_viewport() : RID());
			const bool allow_adopted_replay = p_render_data->reflection_probe.is_null();
			const bool defer_transparent_replay = allow_adopted_replay &&
					GDExtensionDeviceExit::has_active_late_transparent_depth_phase(RD::get_singleton(), fill_viewport);
			surf = _collect_generated_slot_surfaces(inst, *p_render_data, *p_generated_surfaces, allow_adopted_replay, defer_transparent_replay);
		}

		float lod_distance = 0.0;

		if (p_render_data->scene_data->cam_orthogonal) {
			lod_distance = 1.0;
		} else {
			Vector3 aabb_min = inst->transformed_aabb.position;
			Vector3 aabb_max = inst->transformed_aabb.position + inst->transformed_aabb.size;
			Vector3 camera_position = p_render_data->scene_data->main_cam_transform.origin;
			Vector3 surface_distance = Vector3(0.0, 0.0, 0.0).max(aabb_min - camera_position).max(camera_position - aabb_max);

			lod_distance = surface_distance.length();
		}

		while (surf) {
			if (!RenderDataRD::admission_succeeded(p_render_data->admit_surface_status(surf->material_generation))) {
				surf = surf->next;
				continue;
			}
			surf->sort.uses_lightmap = 0;

			// LOD

			if (p_render_data->scene_data->screen_mesh_lod_threshold > 0.0 && mesh_storage->mesh_surface_has_lod(surf->surface)) {
				uint32_t indices = 0;
				surf->sort.lod_index = mesh_storage->mesh_surface_get_lod(surf->surface, inst->lod_model_scale * inst->lod_bias, lod_distance * p_render_data->scene_data->lod_distance_multiplier, p_render_data->scene_data->screen_mesh_lod_threshold, indices);
				if (p_render_data->render_info) {
					indices = _indices_to_primitives(surf->primitive, indices);
					if (p_render_list == RENDER_LIST_OPAQUE) { //opaque
						p_render_data->render_info->info[RSE::VIEWPORT_RENDER_INFO_TYPE_VISIBLE][RSE::VIEWPORT_RENDER_INFO_PRIMITIVES_IN_FRAME] += indices;
					} else if (p_render_list == RENDER_LIST_SECONDARY) { //shadow
						p_render_data->render_info->info[RSE::VIEWPORT_RENDER_INFO_TYPE_SHADOW][RSE::VIEWPORT_RENDER_INFO_PRIMITIVES_IN_FRAME] += indices;
					}
				}
			} else {
				surf->sort.lod_index = 0;
				if (p_render_data->render_info) {
					uint32_t to_draw = mesh_storage->mesh_surface_get_vertices_drawn_count(surf->surface);
					to_draw = _indices_to_primitives(surf->primitive, to_draw);
					to_draw *= inst->instance_count;
					if (p_render_list == RENDER_LIST_OPAQUE) { //opaque
						p_render_data->render_info->info[RSE::VIEWPORT_RENDER_INFO_TYPE_VISIBLE][RSE::VIEWPORT_RENDER_INFO_PRIMITIVES_IN_FRAME] += to_draw;
					} else if (p_render_list == RENDER_LIST_SECONDARY) { //shadow
						p_render_data->render_info->info[RSE::VIEWPORT_RENDER_INFO_TYPE_SHADOW][RSE::VIEWPORT_RENDER_INFO_PRIMITIVES_IN_FRAME] += to_draw;
					}
				}
			}

			// ADD Element
			if (p_pass_mode == PASS_MODE_COLOR || p_pass_mode == PASS_MODE_COLOR_TRANSPARENT || p_pass_mode == PASS_MODE_MOTION_VECTORS) {
#ifdef DEBUG_ENABLED
				bool force_alpha = unlikely(get_debug_draw_mode() == RSE::VIEWPORT_DEBUG_DRAW_OVERDRAW);
#else
				bool force_alpha = false;
#endif
				const bool after_dof = !force_alpha && p_render_data->reflection_probe.is_null() &&
						surf->material && surf->shader && surf->material->postfx_translucency_stage == 2 &&
						!(surf->flags & GeometryInstanceSurfaceDataCache::FLAG_USES_SCREEN_TEXTURE) &&
						surf->shader->blend_mode != SceneShaderForwardMobile::ShaderData::BLEND_MODE_MUL &&
						surf->shader->blend_mode != SceneShaderForwardMobile::ShaderData::BLEND_MODE_SUB;
				if (!after_dof && !force_alpha && (surf->flags & GeometryInstanceSurfaceDataCache::FLAG_PASS_OPAQUE)) {
					rl->add_element(surf);
					if ((inst->flags_cache & INSTANCE_DATA_FLAGS_DYNAMIC) || (surf->shader && (surf->shader->uses_camera_dependent_vertex() || (surf->shader->uses_vertex_time && surf->shader->uses_vertex)))) {
						scene_state.has_dynamic_opaque_motion = true;
					}
				}
				if (after_dof) {
					render_list[RENDER_LIST_ALPHA_AFTER_DOF].add_element(surf);
				} else if (force_alpha || (surf->flags & GeometryInstanceSurfaceDataCache::FLAG_PASS_ALPHA)) {
					render_list[RENDER_LIST_ALPHA].add_element(surf);
				}

				if (uses_lightmap) {
					surf->sort.uses_lightmap = 1; // This needs to become our lightmap index but we'll do that in a separate PR.
					scene_state.used_lightmap = true;
				}

				if (surf->flags & (GeometryInstanceSurfaceDataCache::FLAG_USES_SCREEN_TEXTURE | GeometryInstanceSurfaceDataCache::FLAG_USES_DEPTH_TEXTURE)) {
					bool uses_screen_tex = (surf->flags & GeometryInstanceSurfaceDataCache::FLAG_USES_SCREEN_TEXTURE) != 0;
					bool uses_depth_tex = (surf->flags & GeometryInstanceSurfaceDataCache::FLAG_USES_DEPTH_TEXTURE) != 0;
					// Do not force backbuffer screen/depth copies (which split the mobile TBDR
					// render pass) for zero-instance non-INDEXED_144 draws or dormant external
					// particle owners with zero live slots.
					if (inst->instance_count == 0 && surf->external_surface.get_profile() != RendererRD::ExternalOutputConfig::INDEXED_144) {
						uses_screen_tex = false;
						uses_depth_tex = false;
					} else if (surf->external_surface_index != UINT32_MAX && !surf->external_surface.is_empty() &&
							inst->data && inst->data->base_type == RSE::INSTANCE_PARTICLES) {
						if (RendererRD::ParticlesStorage *ps = RendererRD::ParticlesStorage::get_singleton()) {
							bool ext_screen_tex = false;
							bool ext_depth_tex = false;
							ps->particles_external_query_owner_framebuffer_reads(inst->data->base, ext_screen_tex, ext_depth_tex);
							uses_screen_tex &= ext_screen_tex;
							uses_depth_tex &= ext_depth_tex;
						}
					}
					if (uses_screen_tex) {
						scene_state.used_screen_texture = true;
					}
					if (uses_depth_tex) {
						scene_state.used_depth_texture = true;
					}
				}
				if (surf->flags & GeometryInstanceSurfaceDataCache::FLAG_USES_STENCIL) {
					scene_state.used_stencil = true;
					if (!force_alpha && (surf->flags & (GeometryInstanceSurfaceDataCache::FLAG_PASS_DEPTH | GeometryInstanceSurfaceDataCache::FLAG_PASS_OPAQUE))) {
						scene_state.used_opaque_stencil = true;
					}
				}

			} else if (p_pass_mode == PASS_MODE_SHADOW || p_pass_mode == PASS_MODE_SHADOW_DP) {
				if (surf->flags & GeometryInstanceSurfaceDataCache::FLAG_PASS_SHADOW) {
					rl->add_element(surf);
				}
			} else if (p_pass_mode == PASS_MODE_DEPTH_MATERIAL) {
				if (surf->flags & (GeometryInstanceSurfaceDataCache::FLAG_PASS_DEPTH | GeometryInstanceSurfaceDataCache::FLAG_PASS_OPAQUE | GeometryInstanceSurfaceDataCache::FLAG_PASS_ALPHA)) {
					rl->add_element(surf);
				}
			} else {
				if (surf->flags & (GeometryInstanceSurfaceDataCache::FLAG_PASS_DEPTH | GeometryInstanceSurfaceDataCache::FLAG_PASS_OPAQUE)) {
					rl->add_element(surf);
				}
			}

			surf->sort.depth_layer = depth_layer;

			surf = surf->next;
		}
	}

	if (p_render_list == RENDER_LIST_OPAQUE && lightmap_captures_used) {
		RD::get_singleton()->buffer_update(scene_state.lightmap_capture_buffer, 0, sizeof(LightmapCaptureData) * lightmap_captures_used, scene_state.lightmap_captures);
	}
}

void RenderForwardMobile::_setup_environment(const RenderDataRD *p_render_data, bool p_no_fog, const Size2i &p_screen_size, const Size2 &p_viewport_size, const Color &p_default_bg_color, bool p_opaque_render_buffers, bool p_pancake_shadows, RID p_radiance, Error *p_error, bool p_capture_ubo_cache) {
	RID env = is_environment(p_render_data->environment) ? p_render_data->environment : RID();
	RID reflection_probe_instance = p_render_data->reflection_probe.is_valid() ? RendererRD::LightStorage::get_singleton()->reflection_probe_instance_get_probe(p_render_data->reflection_probe) : RID();

	// May do this earlier in RenderSceneRenderRD::render_scene
	if (scene_state.uniform_buffers.get_size(0u) == 0u) {
		scene_state.uniform_buffers.set_uniform_size(0u, p_render_data->scene_data->get_uniform_buffer_size_bytes());
	}

	float luminance_multiplier = p_render_data->render_buffers.is_valid() ? p_render_data->render_buffers->get_luminance_multiplier() : 1.0;

	// Start a new setup.
	scene_state.uniform_buffers.prepare_for_upload();
	float scale_sq = 1.0f;
	if (p_render_data->render_buffers.is_valid()) {
		const Size2i in_sz = p_render_data->render_buffers->get_internal_size();
		const Size2i out_sz = p_render_data->render_buffers->get_target_size();
		if (in_sz.x > 0 && out_sz.x > 0 && in_sz.x < out_sz.x) {
			const float ratio = float(in_sz.x) / float(out_sz.x);
			scale_sq = CLAMP(ratio * ratio, 0.1f, 1.0f);
		}
	}
	p_render_data->scene_data->roughness_limiter_scale = scale_sq;
	const RID uniform_buffer = scene_state.uniform_buffers.get_for_upload(0u);
	if (p_error && uniform_buffer.is_null()) {
		*p_error = ERR_CANT_CREATE;
		return;
	}
	LocalVector<uint8_t> *ubo_cache = p_capture_ubo_cache ? &scene_state.last_main_ubo_bytes : nullptr;
	p_render_data->scene_data->update_ubo(uniform_buffer, get_debug_draw_mode(), env, reflection_probe_instance, p_render_data->camera_attributes, p_pancake_shadows, p_screen_size, p_viewport_size, p_default_bg_color, luminance_multiplier, p_opaque_render_buffers, false, p_opaque_render_buffers && !p_no_fog ? p_render_data->render_buffers.ptr() : nullptr, p_radiance, p_error, ubo_cache);
	if (p_capture_ubo_cache) {
		scene_state.last_main_ubo_rid = uniform_buffer;
	}
}

RID RenderForwardMobile::_setup_half_res_scene_ubo(const RenderDataRD *p_render_data, const Size2i &p_half_size) {
	if (scene_state.half_res_uniform_buffers.get_size(0u) == 0u) {
		scene_state.half_res_uniform_buffers.set_uniform_size(0u, p_render_data->scene_data->get_uniform_buffer_size_bytes());
	}
	scene_state.half_res_uniform_buffers.prepare_for_upload();
	const RID half_ubo = scene_state.half_res_uniform_buffers.get_for_upload(0u);

	const RID main_ubo = scene_state.uniform_buffers._get_if_ready(0u);
	DEV_ASSERT(main_ubo.is_valid() && main_ubo == scene_state.last_main_ubo_rid && !scene_state.last_main_ubo_bytes.is_empty());
	if (likely(main_ubo.is_valid() && main_ubo == scene_state.last_main_ubo_rid && !scene_state.last_main_ubo_bytes.is_empty())) {
		if (likely(RenderSceneDataRD::upload_resized_ubo_from_cache(half_ubo, scene_state.last_main_ubo_bytes, p_half_size, p_half_size) == OK)) {
			return half_ubo;
		}
	}
	return main_ubo;
}

/// RENDERING ///

bool RenderForwardMobile::_select_native_pass(PassMode p_pass_mode, uint32_t p_view_count, bool p_defer_opaque_fog, RD::FramebufferFormatID p_framebuffer_format, uint32_t p_subpass, NativePassSelection &r_selection, bool p_write_reactive, bool p_separate_translucency) {
	NativePassSelection selected;
	selected.pass_mode = p_pass_mode;
	selected.framebuffer_format = p_framebuffer_format;
	selected.subpass = p_subpass;

	switch (p_pass_mode) {
		case PASS_MODE_COLOR:
		case PASS_MODE_COLOR_TRANSPARENT: {
			if (p_separate_translucency) {
				selected.version = p_view_count > 1 ? SceneShaderForwardMobile::SHADER_VERSION_SEPARATE_TRANSLUCENCY_MULTIVIEW : SceneShaderForwardMobile::SHADER_VERSION_SEPARATE_TRANSLUCENCY;
				selected.lightmap_version = p_view_count > 1 ? SceneShaderForwardMobile::SHADER_VERSION_SEPARATE_TRANSLUCENCY_LIGHTMAP_MULTIVIEW : SceneShaderForwardMobile::SHADER_VERSION_SEPARATE_TRANSLUCENCY_LIGHTMAP;
			} else if (p_write_reactive) {
				selected.version = p_view_count > 1 ? SceneShaderForwardMobile::SHADER_VERSION_REACTIVE_MULTIVIEW : SceneShaderForwardMobile::SHADER_VERSION_REACTIVE;
				selected.lightmap_version = p_view_count > 1 ? SceneShaderForwardMobile::SHADER_VERSION_REACTIVE_LIGHTMAP_MULTIVIEW : SceneShaderForwardMobile::SHADER_VERSION_REACTIVE_LIGHTMAP;
			} else if (p_defer_opaque_fog) {
				selected.version = p_view_count > 1 ? SceneShaderForwardMobile::SHADER_VERSION_COLOR_FOG_MASK_MULTIVIEW : SceneShaderForwardMobile::SHADER_VERSION_COLOR_FOG_MASK;
				selected.lightmap_version = p_view_count > 1 ? SceneShaderForwardMobile::SHADER_VERSION_LIGHTMAP_FOG_MASK_MULTIVIEW : SceneShaderForwardMobile::SHADER_VERSION_LIGHTMAP_FOG_MASK;
			} else {
				selected.version = p_view_count > 1 ? SceneShaderForwardMobile::SHADER_VERSION_COLOR_PASS_MULTIVIEW : SceneShaderForwardMobile::SHADER_VERSION_COLOR_PASS;
				selected.lightmap_version = p_view_count > 1 ? SceneShaderForwardMobile::SHADER_VERSION_LIGHTMAP_COLOR_PASS_MULTIVIEW : SceneShaderForwardMobile::SHADER_VERSION_LIGHTMAP_COLOR_PASS;
			}
		} break;
		case PASS_MODE_SHADOW: {
			selected.version = p_view_count > 1 ? SceneShaderForwardMobile::SHADER_VERSION_SHADOW_PASS_MULTIVIEW : SceneShaderForwardMobile::SHADER_VERSION_SHADOW_PASS;
			selected.lightmap_version = selected.version;
		} break;
		case PASS_MODE_SHADOW_DP: {
			if (p_view_count > 1) {
				return false;
			}
			selected.version = SceneShaderForwardMobile::SHADER_VERSION_SHADOW_PASS_DP;
			selected.lightmap_version = selected.version;
		} break;
		case PASS_MODE_DEPTH_MATERIAL: {
			if (p_view_count > 1) {
				return false;
			}
			selected.version = SceneShaderForwardMobile::SHADER_VERSION_DEPTH_PASS_WITH_MATERIAL;
			selected.lightmap_version = selected.version;
		} break;
		case PASS_MODE_MOTION_VECTORS: {
			selected.version = p_view_count > 1 ? SceneShaderForwardMobile::SHADER_VERSION_MOTION_VECTORS_MULTIVIEW : SceneShaderForwardMobile::SHADER_VERSION_MOTION_VECTORS;
			selected.lightmap_version = selected.version;
		} break;
		default:
			return false;
	}

	r_selection = selected;
	return true;
}

void RenderForwardMobile::_render_list(RenderingDevice::DrawListID p_draw_list, RenderListParameters *p_params, uint32_t p_from_element, uint32_t p_to_element) {
	//use template for faster performance (pass mode comparisons are inlined)

	switch (p_params->native_pass.pass_mode) {
		case PASS_MODE_COLOR: {
			_render_list_template<PASS_MODE_COLOR>(p_draw_list, p_params, p_from_element, p_to_element);
		} break;
		case PASS_MODE_COLOR_TRANSPARENT: {
			_render_list_template<PASS_MODE_COLOR_TRANSPARENT>(p_draw_list, p_params, p_from_element, p_to_element);
		} break;
		case PASS_MODE_SHADOW: {
			_render_list_template<PASS_MODE_SHADOW>(p_draw_list, p_params, p_from_element, p_to_element);
		} break;
		case PASS_MODE_SHADOW_DP: {
			_render_list_template<PASS_MODE_SHADOW_DP>(p_draw_list, p_params, p_from_element, p_to_element);
		} break;
		case PASS_MODE_DEPTH_MATERIAL: {
			_render_list_template<PASS_MODE_DEPTH_MATERIAL>(p_draw_list, p_params, p_from_element, p_to_element);
		} break;
		case PASS_MODE_MOTION_VECTORS: {
			_render_list_template<PASS_MODE_MOTION_VECTORS>(p_draw_list, p_params, p_from_element, p_to_element);
		}
	}
}

void RenderForwardMobile::_render_list_with_draw_list(RenderListParameters *p_params, RID p_framebuffer, BitField<RD::DrawFlags> p_draw_flags, const Vector<Color> &p_clear_color_values, float p_clear_depth_value, uint32_t p_clear_stencil_value, const Rect2 &p_region, const RenderDataRD *p_color_render_data) {
	const RenderDataRD *prev_active_render_data = active_render_data;
	RD::FramebufferFormatID fb_format = RD::get_singleton()->framebuffer_get_format(p_framebuffer);
	ERR_FAIL_COND_MSG(!_select_native_pass(p_params->pass_mode, p_params->view_count, p_params->defer_opaque_fog, fb_format, p_params->subpass, p_params->native_pass, p_params->write_reactive, p_params->separate_translucency), "Invalid native pass selection");

	if (p_color_render_data &&
			(p_params->native_pass.pass_mode == PASS_MODE_COLOR ||
					p_params->native_pass.pass_mode == PASS_MODE_COLOR_TRANSPARENT ||
					p_params->native_pass.pass_mode == PASS_MODE_MOTION_VECTORS ||
					p_params->native_pass.pass_mode == PASS_MODE_SHADOW ||
					p_params->native_pass.pass_mode == PASS_MODE_SHADOW_DP) &&
			p_params->view_count == 1 &&
			p_color_render_data->get_native_camera_source().is_valid()) {
		p_params->external_prepared_render_data = p_color_render_data;
		_prepare_external_color(*p_params);
	}

	RD::DrawListID draw_list = RD::get_singleton()->draw_list_begin(p_framebuffer, p_draw_flags, p_clear_color_values, p_clear_depth_value, p_clear_stencil_value, p_region);
	_render_list(draw_list, p_params, 0, p_params->element_count);
	RD::get_singleton()->draw_list_end();
	active_render_data = prev_active_render_data;
}

Error RenderForwardMobile::_render_height_list_checked(RenderListParameters *p_params, RID p_framebuffer, RendererRD::HeightCaptureCheckedSink &r_sink) {
	RD *rd = RD::get_singleton();
	if (!rd->uniform_set_is_valid(render_base_uniform_set) || !rd->uniform_set_is_valid(p_params->render_pass_uniform_set) || !rd->uniform_set_is_valid(scene_shader.default_vec4_xform_uniform_set)) {
		return r_sink.reject(ERR_INVALID_DATA);
	}
	const RD::FramebufferFormatID format = rd->framebuffer_get_format(p_framebuffer);
	if (!_select_native_pass(p_params->pass_mode, p_params->view_count, p_params->defer_opaque_fog, format, p_params->subpass, p_params->native_pass)) {
		return r_sink.reject(ERR_INVALID_PARAMETER);
	}
	LocalVector<PreparedHeightGeometry> prepared;
	prepared.reserve(p_params->element_count);
	// This is the existing resolver template in preparation mode, not a second
	// resolver or a pipeline cache. No list is open during resource lookup.
	_render_list_template<PASS_MODE_SHADOW>(RD::INVALID_ID, p_params, 0, p_params->element_count, &r_sink, &prepared);
	if (r_sink.get_error() != OK) {
		return r_sink.get_error();
	}
	{
		// Count the exact calls made below from this prepared list, using the
		// same bind-elision conditions. Geometry is prepared only once.
		uint64_t native_records = 5; // Begin, three global sets, End.
		uint64_t transfer_records = 0;
		auto count_transfers = [&](RendererRD::HeightCaptureCheckedSink::Operation operation, RID resource) -> Error {
			uint32_t bound = 0;
			const Error error = r_sink.get_bind_transfer_bound(operation, resource, bound);
			if (error != OK) {
				return error;
			}
			// Each prior sum fits uint32 capacity, so uint64 cannot wrap.
			transfer_records += bound;
			return transfer_records <= r_sink.get_transfer_capacity() ? OK : ERR_BUSY;
		};
		using HeightOperation = RendererRD::HeightCaptureCheckedSink::Operation;
		for (RID set : { render_base_uniform_set, p_params->render_pass_uniform_set, scene_shader.default_vec4_xform_uniform_set }) {
			const Error error = count_transfers(HeightOperation::UniformSet, set);
			if (error != OK) {
				return r_sink.reject(error);
			}
		}
		RID previous_vertex_array;
		RID previous_index_array;
		RID previous_pipeline;
		RID previous_transforms;
		RID previous_material;
		for (const PreparedHeightGeometry &item : prepared) {
			Error error = OK;
			if (previous_vertex_array != item.vertex_array) {
				++native_records;
				error = count_transfers(HeightOperation::VertexArray, item.vertex_array);
			}
			previous_vertex_array = item.vertex_array;
			if (error == OK && previous_index_array != item.index_array && item.index_array.is_valid()) {
				++native_records;
				error = count_transfers(HeightOperation::IndexArray, item.index_array);
			}
			previous_index_array = item.index_array;
			if (previous_pipeline != item.pipeline) {
				++native_records;
			}
			previous_pipeline = item.pipeline;
			if (error == OK && item.transforms.is_valid() && previous_transforms != item.transforms) {
				++native_records;
				error = count_transfers(HeightOperation::UniformSet, item.transforms);
			}
			previous_transforms = item.transforms;
			if (error == OK && item.material.is_valid() && previous_material != item.material) {
				++native_records;
				error = count_transfers(HeightOperation::UniformSet, item.material);
			}
			previous_material = item.material;
			if (error != OK) {
				return r_sink.reject(error);
			}
			native_records += 2; // Push constant and direct draw.
		}
		if (native_records > r_sink.get_business_capacity()) {
			return r_sink.reject(ERR_BUSY); // Before Begin and before_modify.
		}
	}
	if (r_sink.begin(p_framebuffer, RD::DRAW_CLEAR_DEPTH) != OK) {
		return r_sink.finish();
	}
	if (r_sink.bind_uniform_set(render_base_uniform_set, SCENE_UNIFORM_SET) != OK ||
			r_sink.bind_uniform_set(p_params->render_pass_uniform_set, RENDER_PASS_UNIFORM_SET) != OK ||
			r_sink.bind_uniform_set(scene_shader.default_vec4_xform_uniform_set, TRANSFORMS_UNIFORM_SET) != OK) {
		return r_sink.finish();
	}
	RID previous_vertex_array;
	RID previous_index_array;
	RID previous_pipeline;
	RID previous_transforms;
	RID previous_material;
	for (const PreparedHeightGeometry &item : prepared) {
		if (previous_vertex_array != item.vertex_array && r_sink.bind_vertex_array(item.vertex_array) != OK) {
			return r_sink.finish();
		}
		previous_vertex_array = item.vertex_array;
		if (previous_index_array != item.index_array && item.index_array.is_valid() && r_sink.bind_index_array(item.index_array) != OK) {
			return r_sink.finish();
		}
		previous_index_array = item.index_array;
		if (previous_pipeline != item.pipeline && r_sink.bind_pipeline(item.pipeline) != OK) {
			return r_sink.finish();
		}
		previous_pipeline = item.pipeline;
		if (item.transforms.is_valid() && previous_transforms != item.transforms && r_sink.bind_uniform_set(item.transforms, TRANSFORMS_UNIFORM_SET) != OK) {
			return r_sink.finish();
		}
		previous_transforms = item.transforms;
		if (item.material.is_valid() && previous_material != item.material && r_sink.bind_uniform_set(item.material, MATERIAL_UNIFORM_SET) != OK) {
			return r_sink.finish();
		}
		previous_material = item.material;
		if (r_sink.set_push_constant(&item.push_constant, item.push_constant_size) != OK || r_sink.draw_geometry_prepared(item.index_array.is_valid(), item.instance_count) != OK) {
			return r_sink.finish();
		}
	}
	return r_sink.finish();
}

bool RenderForwardMobile::_select_native_surface_pipeline(const RenderListParameters &p_params, uint32_t p_element,
		const NativeSurfacePipelineOverride &p_override, NativeSurfacePipelineSelection &r_selection) {
	const GeometryInstanceSurfaceDataCache *surf = p_params.elements[p_element];
	const GeometryInstanceForwardMobile *inst = surf->owner;
	if (inst->instance_count == 0 && surf->external_surface.get_profile() != RendererRD::ExternalOutputConfig::INDEXED_144) {
		return false;
	}
	const bool allow_override = surf->external_surface_index == UINT32_MAX && p_override.shader;
	const bool shadow_pass = p_params.native_pass.pass_mode == PASS_MODE_SHADOW || p_params.native_pass.pass_mode == PASS_MODE_SHADOW_DP;
	const bool color_pass = p_params.native_pass.pass_mode == PASS_MODE_COLOR || p_params.native_pass.pass_mode == PASS_MODE_COLOR_TRANSPARENT;
	bool uses_dynamic_particle_lighting = false;
	NativeSurfacePipelineSelection selected;
	auto &specialization = selected.base_key.shader_specialization;
	specialization = p_params.base_specialization;
	specialization.multimesh = bool(inst->flags_cache & INSTANCE_DATA_FLAG_MULTIMESH);
	specialization.multimesh_format_2d = bool(inst->flags_cache & INSTANCE_DATA_FLAG_MULTIMESH_FORMAT_2D);
	specialization.multimesh_has_color = bool(inst->flags_cache & INSTANCE_DATA_FLAG_MULTIMESH_HAS_COLOR);
	specialization.multimesh_has_custom_data = bool(inst->flags_cache & INSTANCE_DATA_FLAG_MULTIMESH_HAS_CUSTOM_DATA);
	if (shadow_pass) {
		selected.material_uniform_set = surf->material_uniform_set_shadow;
		selected.shader = surf->shader_shadow;
		selected.mesh_surface = surf->surface_shadow;
	} else {
		specialization.use_light_projector = inst->use_projector;
		specialization.use_light_soft_shadows = inst->use_soft_shadow;
		const RenderElementInfo &elem_info = p_params.element_info[p_element];
		uint32_t total_omni_lights = MIN(uint32_t(MAX_RDL_CULL), inst->omni_light_count);
		uint32_t particle_omni_lights = 0;
		if (elem_info.particle_counts_valid) {
			particle_omni_lights = elem_info.particle_omni_count;
			total_omni_lights = MIN(uint32_t(MAX_RDL_CULL), total_omni_lights + particle_omni_lights);
		} else if (total_omni_lights < uint32_t(MAX_RDL_CULL)) {
			if (const RendererRD::LightStorage *ls = RendererRD::LightStorage::get_singleton()) {
				particle_omni_lights = ls->count_intersecting_particle_omni_lights(inst->transformed_aabb, nullptr, uint32_t(MAX_RDL_CULL) - total_omni_lights);
				total_omni_lights += particle_omni_lights;
			}
		}
		uint32_t total_spot_lights = MIN(uint32_t(MAX_RDL_CULL), inst->spot_light_count);
		uint32_t particle_spot_lights = 0;
		if (elem_info.particle_counts_valid) {
			particle_spot_lights = elem_info.particle_spot_count;
			total_spot_lights = MIN(uint32_t(MAX_RDL_CULL), total_spot_lights + particle_spot_lights);
		} else if (total_spot_lights < uint32_t(MAX_RDL_CULL)) {
			if (const RendererRD::LightStorage *ls = RendererRD::LightStorage::get_singleton()) {
				particle_spot_lights = ls->count_intersecting_particle_spot_lights(inst->transformed_aabb, nullptr, uint32_t(MAX_RDL_CULL) - total_spot_lights);
				total_spot_lights += particle_spot_lights;
			}
		}
		specialization.area_lights = SceneShaderForwardMobile::shader_count_for(inst->area_light_count);
		specialization.reflection_probes = SceneShaderForwardMobile::shader_count_for(inst->reflection_probe_count);
		const bool allow_decals = !(inst->data && inst->data->base_type == RSE::INSTANCE_PARTICLES);
		uint32_t particle_decals = 0;
		if (allow_decals && inst->decals_count == 0) {
			if (elem_info.particle_counts_valid) {
				particle_decals = elem_info.particle_has_decal;
			} else if (const RendererRD::TextureStorage *ts = RendererRD::TextureStorage::get_singleton()) {
				particle_decals = ts->count_intersecting_particle_decals(inst->transformed_aabb, nullptr, 1);
			}
		}
		// Quantize dynamic particle light/decal tuples onto the single prewarmed
		// ceiling (omni=MULT_NO_SHADOW, spot=MULT_NO_SHADOW, decals=allow_decals)
		// compiled by warmup_second_draw so staggered VFX lights/decals never trigger
		// mid-play RenderThread vkCreateGraphicsPipelines storms. Unused slots break
		// immediately on 0xFF inside scene_forward_mobile.glsl.
		const bool any_particle_light_or_decal =
				(particle_omni_lights > 0 || particle_spot_lights > 0 || particle_decals > 0);
		const uint32_t effective_omni_lights =
				any_particle_light_or_decal ? uint32_t(MAX_RDL_CULL) : total_omni_lights;
		specialization.omni_lights = (effective_omni_lights > 1 && !inst->omni_light_has_shadow)
				? SceneShaderForwardMobile::SHADER_COUNT_MULTIPLE_NO_SHADOW
				: SceneShaderForwardMobile::shader_count_for(effective_omni_lights);
		const uint32_t effective_spot_lights =
				any_particle_light_or_decal ? uint32_t(MAX_RDL_CULL) : total_spot_lights;
		specialization.spot_lights = (effective_spot_lights > 1 && !inst->spot_light_has_shadow)
				? SceneShaderForwardMobile::SHADER_COUNT_MULTIPLE_NO_SHADOW
				: SceneShaderForwardMobile::shader_count_for(effective_spot_lights);
		specialization.decals = allow_decals && ((inst->decals_count > 0) || any_particle_light_or_decal);
		uses_dynamic_particle_lighting = color_pass && any_particle_light_or_decal;
		(void)uses_dynamic_particle_lighting;
		selected.material_uniform_set = allow_override ? p_override.material_uniform_set : surf->material_uniform_set;
		selected.shader = allow_override ? p_override.shader : surf->shader;
		selected.used_material = allow_override ? nullptr : surf->material;
		selected.mesh_surface = surf->surface;
	}
	if (p_params.native_pass.pass_mode == PASS_MODE_DEPTH_MATERIAL || (shadow_pass && (surf->flags & GeometryInstanceSurfaceDataCache::FLAG_USES_DOUBLE_SIDED_SHADOWS))) {
		selected.cull_variant = SceneShaderForwardMobile::ShaderData::CULL_VARIANT_DOUBLE_SIDED;
	} else {
		const bool mirror = inst->mirror != p_params.reverse_cull;
		selected.cull_variant = mirror ? SceneShaderForwardMobile::ShaderData::CULL_VARIANT_REVERSED : SceneShaderForwardMobile::ShaderData::CULL_VARIANT_NORMAL;
	}
	selected.base_key.primitive_type = surf->primitive;
	selected.base_key.version = p_params.native_pass.version_for_surface(p_params.element_info[p_element].uses_lightmap);
	selected.base_key.framebuffer_format_id = p_params.native_pass.framebuffer_format;
	selected.base_key.wireframe = p_params.force_wireframe;
	selected.base_key.render_pass = p_params.native_pass.subpass;
	selected.base_key.ubershader = false;
	r_selection = selected;
	return true;
}

RendererRD::ExternalPacketPipelineRequest RenderForwardMobile::_external_pipeline_request(const RenderListParameters &p_params,
		const GeometryInstanceSurfaceDataCache &p_surface, const NativeSurfacePipelineSelection &p_selection) {
	RendererRD::ExternalPacketPipelineRequest external_request;
	external_request.backend = RendererRD::ExternalPacketPipelineRequest::Backend::MOBILE;
	external_request.framebuffer_format = p_selection.base_key.framebuffer_format_id;
	external_request.version = p_selection.base_key.version;
	// BUG-227: Use Forward Mobile's native ubershader for external particle pipelines so dynamic
	// omni/spot/area lights, decals, and fog map to one stable pipeline tuple per
	// (surface, pass_mode, variant) while live specialization flows via push constants at draw time.
	external_request.color_flags = SceneShaderForwardMobile::EXTERNAL_COLOR_FLAG_UBERSHADER;
	if (p_params.half_res_alpha && p_surface.shader &&
			p_surface.shader->blend_mode == SceneShaderForwardMobile::ShaderData::BLEND_MODE_ADD) {
		external_request.color_flags |= SceneShaderForwardMobile::EXTERNAL_COLOR_FLAG_HALF_RES_ADD_ZERO_ALPHA;
	}
	external_request.subpass = p_selection.base_key.render_pass;
	external_request.view_count = p_params.view_count;
	external_request.wireframe = p_params.force_wireframe;
	external_request.reverse_cull = p_params.reverse_cull;
	external_request.double_sided_shadow = (p_surface.flags & GeometryInstanceSurfaceDataCache::FLAG_USES_DOUBLE_SIDED_SHADOWS) != 0;
	external_request.specialization[0] = 0;
	external_request.specialization[1] = 0;
	external_request.specialization[2] = 0;
	switch (p_params.native_pass.pass_mode) {
		case PASS_MODE_COLOR:
			external_request.pass = RendererRD::ExternalPacketPass::OPAQUE;
			break;
		case PASS_MODE_COLOR_TRANSPARENT:
			external_request.pass = RendererRD::ExternalPacketPass::TRANSPARENT;
			break;
		case PASS_MODE_SHADOW:
		case PASS_MODE_SHADOW_DP:
			external_request.pass = RendererRD::ExternalPacketPass::SHADOW;
			break;
		case PASS_MODE_MOTION_VECTORS:
			external_request.pass = RendererRD::ExternalPacketPass::MOTION;
			break;
		default:
			external_request.pass = RendererRD::ExternalPacketPass::DEPTH;
	}
	return external_request;
}

void RenderForwardMobile::_prepare_external_color(const RenderListParameters &p_params) {
	bool any_list_has_external = false;
	for (int rl = 0; rl < RENDER_LIST_MAX; ++rl) {
		if (render_list[rl].has_external_surfaces) {
			any_list_has_external = true;
			break;
		}
	}
	if (likely(!any_list_has_external)) {
		return;
	}
	const bool shadow = p_params.native_pass.pass_mode == PASS_MODE_SHADOW ||
			p_params.native_pass.pass_mode == PASS_MODE_SHADOW_DP;
	const bool transparent = p_params.native_pass.pass_mode == PASS_MODE_COLOR_TRANSPARENT;
	const uint32_t pass = shadow
			? RendererRD::ExternalOutputConfig::PASS_SHADOW
			: (transparent ? RendererRD::ExternalOutputConfig::PASS_TRANSPARENT : RendererRD::ExternalOutputConfig::PASS_OPAQUE);
	const uint32_t surface_flag = shadow
			? GeometryInstanceSurfaceDataCache::FLAG_PASS_SHADOW
			: (transparent ? GeometryInstanceSurfaceDataCache::FLAG_PASS_ALPHA : GeometryInstanceSurfaceDataCache::FLAG_PASS_OPAQUE);
	auto *particles_storage = RendererRD::ParticlesStorage::get_singleton();

	// BUG-227 Phase 1: Warm all external shader variants across every surface in the render list
	// BEFORE committing any pipeline preparation row so cold multi-surface emitters (Surfaces 0..N)
	// never stall mid-slot on shader compilation and strand Surfaces 1..N behind a stage deadline.
	prepared_external_pre_draw_items.clear();
	for (int i = 0; i < p_params.element_count; i++) {
		const auto &element = *p_params.elements[i];
		const auto &surface = element.external_surface;
		if (element.external_surface_index == UINT32_MAX || surface.is_empty() ||
				!(surface.get_pass_mask() & pass) || !(element.flags & surface_flag)) {
			continue;
		}
		NativeSurfacePipelineSelection selected;
		if (!_select_native_surface_pipeline(p_params, i, {}, selected) || !selected.mesh_surface || !selected.shader) {
			continue;
		}
		const auto request = _external_pipeline_request(p_params, element, selected);
		const bool use_ubershader = (request.color_flags & SceneShaderForwardMobile::EXTERNAL_COLOR_FLAG_UBERSHADER) != 0;
		const bool indexed144 = surface.get_profile() == RendererRD::ExternalOutputConfig::INDEXED_144;
		const bool instance192 = RendererRD::ExternalOutputConfig::is_instance_profile(surface.get_profile());
		bool shader_ready = true;
		if (indexed144 || (instance192 && selected.shader->instance192_shader_supported())) {
			const auto version = selected.base_key.version;
			if (!SceneShaderForwardMobile::is_external_shader_version_supported(version)) {
				shader_ready = false;
				prepared_external_pre_draw_items.push_back({ i, selected, request, shader_ready });
				continue;
			}
			RID native_shader;
			uint64_t input_mask = 0;
			Error ready = selected.shader->get_native_shader_if_ready(version, use_ubershader, indexed144, instance192, native_shader, input_mask);
			if (ready == ERR_UNAVAILABLE || ready == ERR_BUSY) {
				RendererRD::ExternalPacketViewLease view;
				if (particles_storage->particles_external_view_acquire(surface, p_params.external_prepared_render_data, view) == OK) {
					if (particles_storage->particles_external_view_can_prepare_shader(view)) {
						// Enable the real renderer's exact precision group before the paid
						// preparation begins. Its backend still observes shader readiness.
						const RID variant = selected.shader->get_shader_variant(version, use_ubershader, indexed144, instance192);
						if (variant.is_valid()) {
							ready = selected.shader->get_native_shader_if_ready(version, use_ubershader, indexed144, instance192, native_shader, input_mask);
							if (ready == ERR_BUSY) {
								selected.shader->is_valid(); // Join any other outstanding groups of this version.
								ready = selected.shader->get_native_shader_if_ready(version, use_ubershader, indexed144, instance192, native_shader, input_mask);
							}
						}
					}
					ERR_FAIL_COND(view.release_checked() != OK);
				}
			}
			shader_ready = (ready == OK);
		}
		prepared_external_pre_draw_items.push_back({ i, selected, request, shader_ready });
	}

	if (prepared_external_pre_draw_items.is_empty()) {
		return;
	}

	const bool has_pending_uploads = RD::get_singleton()->has_pending_material_transfer_uploads();

	// BUG-227 Phase 2: All eligible shader variants are now warm; prepare pipeline rows back-to-back
	// for every surface so multi-surface slots commit together without mid-slot shader stalls.
	for (const PreparedExternalPreDrawItem &item : prepared_external_pre_draw_items) {
		if (!item.shader_ready) {
			continue;
		}
		const auto &element = *p_params.elements[item.element_index];
		const auto &surface = element.external_surface;
		if (has_pending_uploads && item.selected.material_uniform_set.is_valid() &&
				!RD::get_singleton()->settle_material_transfer_worker_uploads(item.selected.material_uniform_set)) {
			continue;
		}
		RendererRD::ExternalPacketViewLease view;
		if (particles_storage->particles_external_view_acquire(surface, p_params.external_prepared_render_data, view) != OK) {
			continue;
		}
		const RendererRD::ExternalPipelinePreparation *preparation = nullptr;
		// The original row retains preparation errors and partial custody. Only
		// the in-list resolver can accept a complete ready row for this key.
		const Error prep_err = external_pipeline_prepare_for_view(surface, view, item.request, preparation, true);
		if (prep_err != OK && prep_err != ERR_BUSY) {
			static std::atomic<uint64_t> external_prep_err_count{ 0 };
			const uint64_t count = external_prep_err_count.fetch_add(1, std::memory_order_relaxed) + 1;
			if (count <= 4 || (count & (count - 1)) == 0) {
				const char *site = (preparation && preparation->prep_fail_site)
						? preparation->prep_fail_site
						: particles_storage->get_last_external_prepare_fail_site();
				const int reused = preparation ? int(preparation->last_call_reused) : 0;
				const int row_state = preparation ? int(preparation->tuple_state) : -1;
				WARN_PRINT(vformat("ForwardMobile: external_pipeline_prepare_for_view failed (err=%d, count=%d, site=%s, profile=%d, pass=%d, reused=%d, row_state=%d).",
						int(prep_err), int64_t(count), site ? site : "unknown", int(view.get_profile()), int(item.request.pass), reused, row_state));
			}
		}
		ERR_FAIL_COND(view.release_checked() != OK);
	}
	prepared_external_pre_draw_items.clear();
}

template <RenderForwardMobile::PassMode p_pass_mode>
void RenderForwardMobile::_render_list_template(RenderingDevice::DrawListID p_draw_list, RenderListParameters *p_params, uint32_t p_from_element, uint32_t p_to_element, RendererRD::HeightCaptureCheckedSink *p_height_sink, LocalVector<PreparedHeightGeometry> *p_height_geometry) {
	RendererRD::MeshStorage *mesh_storage = RendererRD::MeshStorage::get_singleton();
	RendererRD::ParticlesStorage *particles_storage = RendererRD::ParticlesStorage::get_singleton();

	RD::DrawListID draw_list = p_draw_list;

	if (!p_height_sink) {
		//global scope bindings
		RD::get_singleton()->draw_list_bind_uniform_set(draw_list, render_base_uniform_set, SCENE_UNIFORM_SET);
		RD::get_singleton()->draw_list_bind_uniform_set(draw_list, p_params->render_pass_uniform_set, RENDER_PASS_UNIFORM_SET);
		RD::get_singleton()->draw_list_bind_uniform_set(draw_list, scene_shader.default_vec4_xform_uniform_set, TRANSFORMS_UNIFORM_SET);
	}

	RID material_uniform_set;
	RID prev_material_uniform_set;

	RID prev_vertex_array_rd;
	RID prev_index_array_rd;
	RID prev_xforms_uniform_set;
	bool should_request_redraw = false;

	void *mesh_surface;
	SceneShaderForwardMobile::ShaderData *shader = nullptr;
	SceneShaderForwardMobile::ShaderData *prev_shader = nullptr;
	SceneShaderForwardMobile::ShaderData::PipelineKey pipeline_key;
	uint32_t pipeline_hash = 0;
	uint32_t prev_pipeline_hash = 0;
	const GeometryInstanceForwardMobile *prev_ext_owner = nullptr;
	const void *prev_ext_surface = nullptr;
	const SceneShaderForwardMobile::MaterialData *prev_ext_material = nullptr;
	uint32_t prev_ext_base_index = 0;
	RID height_previous_pipeline;
	bool height_saw_indexed = false;

	NativeSurfacePipelineOverride debug_override;
#ifdef DEBUG_ENABLED
	if (unlikely(get_debug_draw_mode() == RSE::VIEWPORT_DEBUG_DRAW_LIGHTING)) {
		debug_override.material_uniform_set = scene_shader.default_material_uniform_set;
		debug_override.shader = scene_shader.default_material_shader_ptr;
	} else if (unlikely(get_debug_draw_mode() == RSE::VIEWPORT_DEBUG_DRAW_OVERDRAW)) {
		debug_override.material_uniform_set = scene_shader.overdraw_material_uniform_set;
		debug_override.shader = scene_shader.overdraw_material_shader_ptr;
	} else if (unlikely(get_debug_draw_mode() == RSE::VIEWPORT_DEBUG_DRAW_PSSM_SPLITS)) {
		debug_override.material_uniform_set = scene_shader.debug_shadow_splits_material_uniform_set;
		debug_override.shader = scene_shader.debug_shadow_splits_material_shader_ptr;
	}
#endif

	for (uint32_t i = p_from_element; i < p_to_element; i++) {
		const GeometryInstanceSurfaceDataCache *surf = p_params->elements[i];
		const RenderElementInfo &element_info = p_params->element_info[i];
		if constexpr (p_pass_mode == PASS_MODE_MOTION_VECTORS) {
			if (p_params->dynamic_motion_only && !(surf->owner->flags_cache & INSTANCE_DATA_FLAGS_DYNAMIC) && !(surf->shader && (surf->shader->uses_camera_dependent_vertex() || (surf->shader->uses_vertex_time && surf->shader->uses_vertex)))) {
				continue;
			}
		}
		NativeSurfacePipelineSelection selected;
		if (!_select_native_surface_pipeline(*p_params, i, debug_override, selected)) {
			continue;
		}
		const SceneShaderForwardMobile::ShaderSpecialization pipeline_specialization = selected.base_key.shader_specialization;

		SceneState::PushConstant push_constant;
		push_constant.base_index = i + p_params->element_offset;

		if constexpr (p_pass_mode == PASS_MODE_DEPTH_MATERIAL) {
			push_constant.uv_offset = Math::make_half_float(p_params->uv_offset.y) << 16;
			push_constant.uv_offset |= Math::make_half_float(p_params->uv_offset.x);
		} else {
			push_constant.uv_offset = 0;
		}

		material_uniform_set = selected.material_uniform_set;
		shader = selected.shader;
		mesh_surface = selected.mesh_surface;
		if (selected.used_material) {
			selected.used_material->set_as_used();
		}

		if (!mesh_surface || (p_height_sink && !shader)) {
			if (p_height_sink) {
				p_height_sink->reject(ERR_INVALID_DATA);
				return;
			}
			continue;
		}
		if (p_height_sink && surf->primitive != RSE::PRIMITIVE_TRIANGLES) {
			p_height_sink->reject(ERR_UNAVAILABLE);
			return;
		}

		//request a redraw if one of the shaders uses TIME
		if (shader->uses_time) {
			should_request_redraw = true;
		}

		pipeline_key = selected.base_key;
		RID xforms_uniform_set = surf->owner->transforms_uniform_set.is_valid() ? surf->owner->transforms_uniform_set : scene_shader.default_vec4_xform_uniform_set;
		if (surf->external_surface_index != UINT32_MAX) {
			// Dispatch before ordinary VA creation, pipeline compilation, binding and native offsets.
			if (p_height_sink) {
				p_height_sink->reject(ERR_UNAVAILABLE);
				return;
			}
			const bool prepared_only = p_params->external_prepared_render_data != nullptr;
			const RenderDataRD *external_render_data = prepared_only ? p_params->external_prepared_render_data : active_render_data;
			if (!external_render_data || surf->external_surface.is_empty()) {
				prev_ext_owner = nullptr;
				continue;
			}
			// Consecutive surfaces from the same emitter with identical (owner, mesh surface, material)
			// have bit-identical InstanceData entries; reusing the same base_index keeps push constants
			// identical so adopted multi-surface indirect draws can coalesce into one multi-draw call.
			if (surf->owner == prev_ext_owner && surf->surface == prev_ext_surface && surf->material == prev_ext_material) {
				push_constant.base_index = prev_ext_base_index;
			} else {
				prev_ext_owner = surf->owner;
				prev_ext_surface = surf->surface;
				prev_ext_material = surf->material;
				prev_ext_base_index = push_constant.base_index;
			}
			const auto external_request = _external_pipeline_request(*p_params, *surf, selected);
			const auto external_cull_variant = (external_request.pass == RendererRD::ExternalPacketPass::SHADOW && external_request.double_sided_shadow) ? SceneShaderForwardMobile::ShaderData::CULL_VARIANT_DOUBLE_SIDED : (external_request.reverse_cull ? SceneShaderForwardMobile::ShaderData::CULL_VARIANT_REVERSED : SceneShaderForwardMobile::ShaderData::CULL_VARIANT_NORMAL);
			const RD::PolygonCullMode external_cull_mode = selected.shader->get_cull_mode_from_cull_variant(external_cull_variant);
			struct ExternalPushContext {
				SceneState::PushConstant *push;
				const SceneShaderForwardMobile::ShaderSpecialization *specialization;
				RD::PolygonCullMode cull_mode;
			} push_context = { &push_constant, &pipeline_specialization, external_cull_mode };
			push_constant.multimesh_motion_vectors_current_offset = 0;
			push_constant.multimesh_motion_vectors_previous_offset = 0;
			using ExternalDrawPreparation = RendererRD::ParticlesStorage::ExternalDrawPreparation;
			const bool is_color_or_motion_pass = (p_pass_mode == PASS_MODE_COLOR || p_pass_mode == PASS_MODE_COLOR_TRANSPARENT || p_pass_mode == PASS_MODE_MOTION_VECTORS);
			const ExternalDrawPreparation draw_preparation = (prepared_only || !is_color_or_motion_pass) ? ExternalDrawPreparation::PREPARED_ONLY : ExternalDrawPreparation::PREPARE_FOR_DRAW;
			const Error external_error = particles_storage->particles_external_draw(surf->external_surface, external_render_data, draw_list, external_request, +[](void *renderer, const RendererRD::ExternalSurfaceSelection &surface, const RendererRD::ExternalPacketViewLease &view, const RendererRD::ExternalPacketPipelineRequest &request, const RendererRD::ExternalPipelinePreparation *&out) { return static_cast<RenderForwardMobile *>(renderer)->external_pipeline_prepare_for_view(surface, view, request, out); }, this, +[](void *context, const RendererRD::ExternalPacketBinding &binding, const void *&out_push, uint32_t &out_bytes) {
						auto &selected_push = *static_cast<ExternalPushContext *>(context);
						out_push = selected_push.push;
						if (binding.uses_ubershader()) {
							selected_push.push->ubershader.specialization = *selected_push.specialization;
							selected_push.push->ubershader.constants = {};
							selected_push.push->ubershader.constants.cull_mode = selected_push.cull_mode;
							out_bytes = sizeof(SceneState::PushConstant);
						} else {
							out_bytes = sizeof(SceneState::PushConstant) - sizeof(SceneState::PushConstantUbershader);
						}
						return OK; }, &push_context, draw_preparation);
			// ERR_UNAVAILABLE returns before touching RD draw_list bindings, so preserve ordinary
			// cached state across skipped external draws. Only invalidate when an external draw
			// (or partial checked bind) actually mutated draw_list state.
			if (external_error != ERR_UNAVAILABLE) {
				prev_shader = nullptr;
				prev_pipeline_hash = 0;
				prev_vertex_array_rd = RID();
				prev_index_array_rd = RID();
				prev_xforms_uniform_set = RID();
				prev_material_uniform_set = RID();
			}
			if (external_error != OK) {
				prev_ext_owner = nullptr;
			}
			if (external_error != OK && external_error != ERR_UNAVAILABLE) {
				static std::atomic<uint64_t> s_ext_draw_err_cnt{ 0 };
				const uint64_t ec = s_ext_draw_err_cnt.fetch_add(1, std::memory_order_relaxed) + 1;
				if (ec <= 8) {
					WARN_PRINT(vformat("ForwardMobile: particles_external_draw failed (err=%d, count=%d, pass=%d, prep_only=%d).",
							int(external_error), int64_t(ec), int(p_pass_mode), int(draw_preparation)));
				}
				continue;
			}

			continue;
		}
		prev_ext_owner = nullptr;

		if ((surf->owner->base_flags & INSTANCE_DATA_FLAG_MULTIMESH) && !(surf->owner->base_flags & INSTANCE_DATA_FLAG_PARTICLES)) {
			if (!surf->owner->transforms_uniform_set.is_valid() || !RD::get_singleton()->uniform_set_is_valid(surf->owner->transforms_uniform_set)) {
				continue;
			}
		}
		pipeline_key.indexed144 = mesh_storage->mesh_surface_is_external(mesh_surface);
		pipeline_key.ubershader = !disable_ubershaders && shader->prefer_color_ubershader &&
				pipeline_key.version == SceneShaderForwardMobile::SHADER_VERSION_COLOR_PASS;

		bool emulate_point_size = shader->uses_point_size && scene_shader.emulate_point_size;

		const RD::PolygonCullMode cull_mode = selected.get_cull_mode();
		RD::VertexFormatID vertex_format = -1;
		RID pipeline_rd;
		RID vertex_array_rd;
		RID index_array_rd;
		if (disable_ubershaders) {
			pipeline_key.ubershader = false;
		}
		uint32_t ubershader_iterations = (disable_ubershaders ? 1 : 2);
		bool pipeline_valid = false;
		while (pipeline_key.ubershader < ubershader_iterations) {
			// Skeleton and blend shape.
			uint64_t input_mask = shader->get_vertex_input_mask(pipeline_key.version, pipeline_key.ubershader, pipeline_key.indexed144);
			if (surf->owner->mesh_instance.is_valid()) {
				mesh_storage->mesh_instance_surface_get_vertex_arrays_and_format(surf->owner->mesh_instance, surf->surface_index, input_mask, p_pass_mode == PASS_MODE_MOTION_VECTORS, emulate_point_size, vertex_array_rd, vertex_format);
			} else {
				mesh_storage->mesh_surface_get_vertex_arrays_and_format(mesh_surface, input_mask, p_pass_mode == PASS_MODE_MOTION_VECTORS, emulate_point_size, vertex_array_rd, vertex_format);
			}

			if (p_height_sink && (!vertex_array_rd.is_valid() || vertex_format == RD::INVALID_ID)) {
				p_height_sink->reject(ERR_INVALID_DATA);
				return;
			}

			pipeline_key.vertex_format_id = vertex_format;

			if (pipeline_key.ubershader) {
				pipeline_key.shader_specialization = {};
				pipeline_key.cull_mode = RD::POLYGON_CULL_DISABLED;
			} else {
				pipeline_key.shader_specialization = pipeline_specialization;
				pipeline_key.cull_mode = cull_mode;
			}

			pipeline_hash = pipeline_key.hash();

			if (shader != prev_shader || pipeline_hash != prev_pipeline_hash) {
				RSE::PipelineSource pipeline_source = pipeline_key.ubershader ? RSE::PIPELINE_SOURCE_DRAW : RSE::PIPELINE_SOURCE_SPECIALIZATION;
				pipeline_rd = shader->pipeline_hash_map.get_pipeline(pipeline_key, pipeline_hash, pipeline_key.ubershader == (ubershader_iterations - 1), pipeline_source);

				if (pipeline_rd.is_valid()) {
					pipeline_valid = true;
					prev_shader = shader;
					prev_pipeline_hash = pipeline_hash;
					break;
				} else {
					if (pipeline_key.ubershader == 1) {
						// If ubershader failed to compile, retry specialized shader and wait for it to finish compilation.
						// This prevents pop-in at the cost of shader compilation stutters.
						pipeline_key.ubershader = 0;
						ubershader_iterations = 1;
					} else {
						pipeline_key.ubershader++;
					}
				}
			} else {
				// The same pipeline is bound already.
				pipeline_valid = true;
				break;
			}
		}

		if (p_height_sink) {
			if (!pipeline_valid) {
				p_height_sink->reject(ERR_CANT_CREATE);
				return;
			}
			if (pipeline_rd.is_valid()) {
				height_previous_pipeline = pipeline_rd;
			} else {
				pipeline_rd = height_previous_pipeline;
			}
		}

		if (pipeline_valid) {
			if (!emulate_point_size) {
				index_array_rd = mesh_storage->mesh_surface_get_index_array(mesh_surface, element_info.lod_index);
			} else {
				index_array_rd = RID();
			}

			if (!p_height_sink) {
				if (prev_vertex_array_rd != vertex_array_rd) {
					RD::get_singleton()->draw_list_bind_vertex_array(draw_list, vertex_array_rd);
					prev_vertex_array_rd = vertex_array_rd;
				}

				if (prev_index_array_rd != index_array_rd) {
					if (index_array_rd.is_valid()) {
						RD::get_singleton()->draw_list_bind_index_array(draw_list, index_array_rd);
					}
					prev_index_array_rd = index_array_rd;
				}

				if (!pipeline_rd.is_null()) {
					RD::get_singleton()->draw_list_bind_render_pipeline(draw_list, pipeline_rd);
				}

				if (xforms_uniform_set.is_valid() && prev_xforms_uniform_set != xforms_uniform_set) {
					RD::get_singleton()->draw_list_bind_uniform_set(draw_list, xforms_uniform_set, TRANSFORMS_UNIFORM_SET);
					prev_xforms_uniform_set = xforms_uniform_set;
				}

				if (material_uniform_set != prev_material_uniform_set) {
					// Update uniform set.
					if (material_uniform_set.is_valid() && RD::get_singleton()->uniform_set_is_valid(material_uniform_set)) { // Material may not have a uniform set.
						RD::get_singleton()->draw_list_bind_uniform_set(draw_list, material_uniform_set, MATERIAL_UNIFORM_SET);
					}

					prev_material_uniform_set = material_uniform_set;
				}
			}

			if (surf->owner->base_flags & INSTANCE_DATA_FLAG_PARTICLES) {
				particles_storage->particles_get_instance_buffer_motion_vectors_offsets(surf->owner->data->base, push_constant.multimesh_motion_vectors_current_offset, push_constant.multimesh_motion_vectors_previous_offset);
			} else if (surf->owner->base_flags & INSTANCE_DATA_FLAG_MULTIMESH) {
				mesh_storage->_multimesh_get_motion_vectors_offsets(surf->owner->data->base, push_constant.multimesh_motion_vectors_current_offset, push_constant.multimesh_motion_vectors_previous_offset);
			} else {
				push_constant.multimesh_motion_vectors_current_offset = 0;
				push_constant.multimesh_motion_vectors_previous_offset = 0;
			}

			size_t push_constant_size = 0;
			if (pipeline_key.ubershader) {
				push_constant_size = sizeof(SceneState::PushConstant);
				push_constant.ubershader.specialization = pipeline_specialization;
				push_constant.ubershader.constants = {};
				push_constant.ubershader.constants.cull_mode = cull_mode;
			} else {
				push_constant_size = sizeof(SceneState::PushConstant) - sizeof(SceneState::PushConstantUbershader);
			}

			if (!p_height_sink) {
				RD::get_singleton()->draw_list_set_push_constant(draw_list, &push_constant, push_constant_size);
			}

			uint32_t instance_count = surf->owner->instance_count > 1 ? surf->owner->instance_count : 1;
			if (surf->flags & GeometryInstanceSurfaceDataCache::FLAG_USES_PARTICLE_TRAILS) {
				instance_count /= surf->owner->trail_steps;
			}

			bool indirect = bool(surf->owner->base_flags & INSTANCE_DATA_FLAG_MULTIMESH_INDIRECT);
			if (p_height_sink) {
				// Keep indirect and emulated-point draws outside the prepared profile.
				if (emulate_point_size || indirect) {
					p_height_sink->reject(ERR_UNAVAILABLE);
					return;
				}
				const bool source_indexed = mesh_storage->mesh_surface_get_format(mesh_surface) & RSE::ARRAY_FORMAT_INDEX;
				if (source_indexed && !index_array_rd.is_valid()) {
					p_height_sink->reject(ERR_INVALID_DATA);
					return;
				}
				if (height_saw_indexed && !index_array_rd.is_valid()) {
					// The present checked RD profile cannot clear a stale IA binding.
					p_height_sink->reject(ERR_UNAVAILABLE);
					return;
				}
				height_saw_indexed |= index_array_rd.is_valid();
				const bool material_required = shader->ubo_size || !shader->texture_uniforms.is_empty();
				if ((material_required && !material_uniform_set.is_valid()) || (material_uniform_set.is_valid() && !RD::get_singleton()->uniform_set_is_valid(material_uniform_set))) {
					p_height_sink->reject(ERR_INVALID_DATA);
					return;
				}
				PreparedHeightGeometry prepared;
				prepared.vertex_array = vertex_array_rd;
				prepared.index_array = index_array_rd;
				prepared.pipeline = pipeline_rd;
				prepared.transforms = xforms_uniform_set;
				prepared.material = material_uniform_set;
				prepared.push_constant = push_constant;
				prepared.push_constant_size = push_constant_size;
				prepared.instance_count = instance_count;
				p_height_geometry->push_back(prepared);
				continue;
			}

			RID indirect_command;
			if (indirect) {
				indirect_command = mesh_storage->_multimesh_get_command_buffer_rd_rid(surf->owner->data->base);
				if (!indirect_command.is_valid()) {
					continue;
				}
			}

#if defined(TESTS_ENABLED) && defined(MODULE_SKINNED_MESH_CAPTURE_TESTS_ENABLED)
			const uint64_t skinned_mesh_capture_test_before_draw = RenderCaptureTestHooks::draw_record_count();
#endif
			if (emulate_point_size) {
				if (indirect) {
					WARN_PRINT("Indirect draws are not supported when emulating point size.");
				}
				RD::get_singleton()->draw_list_draw(draw_list, false, mesh_storage->mesh_surface_get_vertex_count(mesh_surface), instance_count * 6);
			} else if (indirect) {
				RD::get_singleton()->draw_list_draw_indirect(draw_list, index_array_rd.is_valid(), indirect_command, surf->surface_index * sizeof(uint32_t) * mesh_storage->INDIRECT_MULTIMESH_COMMAND_STRIDE, 1, 0);
			} else {
				RD::get_singleton()->draw_list_draw(draw_list, index_array_rd.is_valid(), instance_count);
			}
#if defined(TESTS_ENABLED) && defined(MODULE_SKINNED_MESH_CAPTURE_TESTS_ENABLED)
			if ((p_pass_mode == PASS_MODE_COLOR || p_pass_mode == PASS_MODE_COLOR_TRANSPARENT) && surf->owner->mesh_instance.is_valid()) {
				RenderCaptureTestHooks::observe_draw(surf->owner->mesh_instance, surf->surface_index, vertex_array_rd, skinned_mesh_capture_test_before_draw, 2, uint32_t(p_pass_mode));
			}
#endif
		}
	}

	// Make the actual redraw request
	if (should_request_redraw) {
		RenderingServerDefault::redraw_request();
	}
}

/* Geometry instance */

RenderGeometryInstance *RenderForwardMobile::geometry_instance_create(RID p_base) {
	RSE::InstanceType type = RSG::utilities->get_base_type(p_base);
	ERR_FAIL_COND_V(!((1 << type) & RSE::INSTANCE_GEOMETRY_MASK), nullptr);

	GeometryInstanceForwardMobile *ginstance = geometry_instance_alloc.alloc();
	ginstance->data = memnew(GeometryInstanceForwardMobile::Data);

	ginstance->data->base = p_base;
	ginstance->data->base_type = type;
	ginstance->data->dependency_tracker.userdata = ginstance;
	ginstance->data->dependency_tracker.changed_callback = _geometry_instance_dependency_changed;
	ginstance->data->dependency_tracker.deleted_callback = _geometry_instance_dependency_deleted;

	ginstance->_mark_dirty();

	return ginstance;
}

void RendererSceneRenderImplementation::RenderForwardMobile::GeometryInstanceForwardMobile::set_transform(const Transform3D &p_transform, const AABB &p_aabb, const AABB &p_transformed_aabb) {
	uint64_t frame = RSG::rasterizer->get_frame_number();
	if (frame != prev_transform_change_frame) {
		prev_transform = transform;
		prev_transform_change_frame = frame;
		prev_transform_dirty = true;
	}

	RenderGeometryInstanceBase::set_transform(p_transform, p_aabb, p_transformed_aabb);
}

void RenderForwardMobile::GeometryInstanceForwardMobile::set_use_lightmap(RID p_lightmap_instance, const Rect2 &p_lightmap_uv_scale, int p_lightmap_slice_index) {
	lightmap_instance = p_lightmap_instance;
	lightmap_uv_scale = p_lightmap_uv_scale;
	lightmap_slice_index = p_lightmap_slice_index;

	_mark_dirty();
}

void RenderForwardMobile::GeometryInstanceForwardMobile::set_lightmap_capture(const Color *p_sh9) {
	if (p_sh9) {
		if (lightmap_sh == nullptr) {
			lightmap_sh = RenderForwardMobile::get_singleton()->geometry_instance_lightmap_sh.alloc();
		}

		memcpy(lightmap_sh->sh, p_sh9, sizeof(Color) * 9);
	} else {
		if (lightmap_sh != nullptr) {
			RenderForwardMobile::get_singleton()->geometry_instance_lightmap_sh.free(lightmap_sh);
			lightmap_sh = nullptr;
		}
	}
	_mark_dirty();
}

void RenderForwardMobile::geometry_instance_free(RenderGeometryInstance *p_geometry_instance) {
	GeometryInstanceForwardMobile *ginstance = static_cast<GeometryInstanceForwardMobile *>(p_geometry_instance);
	ERR_FAIL_NULL(ginstance);
	if (ginstance->lightmap_sh != nullptr) {
		geometry_instance_lightmap_sh.free(ginstance->lightmap_sh);
	}
	GeometryInstanceSurfaceDataCache *surf = ginstance->surface_caches;
	while (surf) {
		GeometryInstanceSurfaceDataCache *next = surf->next;
		if (!surf->external_surface.is_empty()) {
			const Error released = RendererRD::ParticlesStorage::get_singleton()->particles_external_surface_release(surf->external_surface);
			CRASH_COND(released != OK);
		}
		geometry_instance_surface_alloc.free(surf);
		surf = next;
	}
	memdelete(ginstance->data);
	geometry_instance_alloc.free(ginstance);
}

uint32_t RenderForwardMobile::geometry_instance_get_pair_mask() {
	return ((1 << RSE::INSTANCE_LIGHT) + (1 << RSE::INSTANCE_REFLECTION_PROBE) + (1 << RSE::INSTANCE_DECAL));
}

uint32_t RenderForwardMobile::get_max_lights_total() {
	return (uint32_t)get_singleton()->get_max_elements();
}

uint32_t RenderForwardMobile::get_max_lights_per_mesh() {
	return (uint32_t)MAX_RDL_CULL;
}

void RenderForwardMobile::GeometryInstanceForwardMobile::clear_light_instances() {
	omni_light_count = 0;
	omni_light_has_shadow = false;
	spot_light_count = 0;
	spot_light_has_shadow = false;
	area_light_count = 0;
}

void RenderForwardMobile::GeometryInstanceForwardMobile::pair_light_instance(
		const RID p_light_instance, RSE::LightType light_type, uint32_t placement_idx) {
	if (placement_idx < (uint32_t)MAX_RDL_CULL) {
		RendererRD::LightStorage *ls = RendererRD::LightStorage::get_singleton();
		RendererRD::ForwardID light_id = ls->light_instance_get_forward_id(p_light_instance);
		const RID base_light = ls->light_instance_get_base_light(p_light_instance);
		const bool has_shadow = base_light.is_valid() && ls->light_has_shadow(base_light);
		switch (light_type) {
			case RSE::LIGHT_OMNI: {
				omni_lights[placement_idx] = light_id;
				if (has_shadow) {
					omni_light_has_shadow = true;
				}
				if (placement_idx >= omni_light_count) {
					omni_light_count = placement_idx + 1;
				}
			} break;
			case RSE::LIGHT_SPOT: {
				spot_lights[placement_idx] = light_id;
				if (has_shadow) {
					spot_light_has_shadow = true;
				}
				if (placement_idx >= spot_light_count) {
					spot_light_count = placement_idx + 1;
				}
			} break;
			case RSE::LIGHT_AREA: {
				area_lights[placement_idx] = light_id;
				if (placement_idx >= area_light_count) {
					area_light_count = placement_idx + 1;
				}
			} break;
			default:
				break;
		}
	}
}

void RenderForwardMobile::GeometryInstanceForwardMobile::pair_reflection_probe_instances(const RID *p_reflection_probe_instances, uint32_t p_reflection_probe_instance_count) {
	reflection_probe_count = p_reflection_probe_instance_count < (uint32_t)MAX_RDL_CULL ? p_reflection_probe_instance_count : (uint32_t)MAX_RDL_CULL;
	for (uint32_t i = 0; i < reflection_probe_count; i++) {
		reflection_probes[i] = RendererRD::LightStorage::get_singleton()->reflection_probe_instance_get_forward_id(p_reflection_probe_instances[i]);
	}
}

void RenderForwardMobile::GeometryInstanceForwardMobile::pair_decal_instances(const RID *p_decal_instances, uint32_t p_decal_instance_count) {
	decals_count = p_decal_instance_count < (uint32_t)MAX_RDL_CULL ? p_decal_instance_count : (uint32_t)MAX_RDL_CULL;
	for (uint32_t i = 0; i < decals_count; i++) {
		decals[i] = RendererRD::TextureStorage::get_singleton()->decal_instance_get_forward_id(p_decal_instances[i]);
	}
}

void RenderForwardMobile::GeometryInstanceForwardMobile::set_softshadow_projector_pairing(bool p_softshadow, bool p_projector) {
	use_projector = p_projector;
	use_soft_shadow = p_softshadow;
}

void RenderForwardMobile::GeometryInstanceForwardMobile::_mark_dirty() {
	if (dirty_list_element.in_list()) {
		return;
	}

	//clear surface caches
	GeometryInstanceSurfaceDataCache *surf = surface_caches;

	while (surf) {
		GeometryInstanceSurfaceDataCache *next = surf->next;
		if (!surf->external_surface.is_empty()) {
			const Error released = RendererRD::ParticlesStorage::get_singleton()->particles_external_surface_release(surf->external_surface);
			CRASH_COND(released != OK);
		}
		RenderForwardMobile::get_singleton()->geometry_instance_surface_alloc.free(surf);
		surf = next;
	}

	surface_caches = nullptr;

	RenderForwardMobile::get_singleton()->geometry_instance_dirty_list.add(&dirty_list_element);
}

void RenderForwardMobile::_update_global_pipeline_data_requirements_from_project() {
	const int msaa_2d_mode = GLOBAL_GET("rendering/anti_aliasing/quality/msaa_2d");
	const int msaa_3d_mode = GLOBAL_GET("rendering/anti_aliasing/quality/msaa_3d");
	const bool directional_shadow_16_bits = GLOBAL_GET("rendering/lights_and_shadows/directional_shadow/16_bits");
	const bool positional_shadow_16_bits = GLOBAL_GET("rendering/lights_and_shadows/positional_shadow/atlas_16_bits");
	global_pipeline_data_required.use_16_bit_shadows = directional_shadow_16_bits || positional_shadow_16_bits;
	global_pipeline_data_required.use_32_bit_shadows = !directional_shadow_16_bits || !positional_shadow_16_bits;
	global_pipeline_data_required.target_samples = RenderSceneBuffersRD::msaa_to_samples(RendererRD::TextureStorage::render_target_get_nearest_supported_msaa(RSE::ViewportMSAA(msaa_2d_mode), false));
	global_pipeline_data_required.texture_samples = RenderSceneBuffersRD::msaa_to_samples(RenderSceneBuffersRD::get_nearest_supported_msaa_3d(RSE::ViewportMSAA(msaa_3d_mode), _render_buffers_can_be_storage()));
}

void RenderForwardMobile::_update_global_pipeline_data_requirements_from_light_storage() {
	RendererRD::LightStorage *light_storage = RendererRD::LightStorage::get_singleton();
	global_pipeline_data_required.use_shadow_cubemaps = light_storage->get_shadow_cubemaps_used();
	global_pipeline_data_required.use_shadow_dual_paraboloid = light_storage->get_shadow_dual_paraboloid_used();
}

void RenderForwardMobile::_geometry_instance_add_surface_with_material(GeometryInstanceForwardMobile *ginstance, uint32_t p_surface, SceneShaderForwardMobile::MaterialData *p_material, uint32_t p_material_id, uint32_t p_shader_id, RID p_mesh, RendererRD::ExternalSurfaceSelection *p_external) {
	RendererRD::MeshStorage *mesh_storage = RendererRD::MeshStorage::get_singleton();
	uint32_t flags = 0;

	if (p_material->shader_data->uses_sss) {
		flags |= GeometryInstanceSurfaceDataCache::FLAG_USES_SUBSURFACE_SCATTERING;
	}

	if (p_material->shader_data->uses_screen_texture) {
		flags |= GeometryInstanceSurfaceDataCache::FLAG_USES_SCREEN_TEXTURE;
		// Do not permanently latch global screen/depth flags from external particle surfaces:
		// dormant/zero-live or non-soft-depth external emitters would otherwise force
		// use_separate_post_pass permanently. Live external reads are queried per frame in
		// _fill_render_list() via particles_external_query_owner_framebuffer_reads().
		if (!p_external) {
			global_surface_data.screen_texture_used = true;
		}
	}

	if (p_material->shader_data->uses_depth_texture) {
		flags |= GeometryInstanceSurfaceDataCache::FLAG_USES_DEPTH_TEXTURE;
		if (!p_external) {
			global_surface_data.depth_texture_used = true;
		}
	}

	if (p_material->shader_data->uses_normal_texture) {
		flags |= GeometryInstanceSurfaceDataCache::FLAG_USES_NORMAL_TEXTURE;
	}

	if (ginstance->data->cast_double_sided_shadows) {
		flags |= GeometryInstanceSurfaceDataCache::FLAG_USES_DOUBLE_SIDED_SHADOWS;
	}

	if (p_material->shader_data->stencil_enabled) {
		flags |= GeometryInstanceSurfaceDataCache::FLAG_USES_STENCIL;
	}

	if (p_material->shader_data->uses_alpha_pass()) {
		flags |= GeometryInstanceSurfaceDataCache::FLAG_PASS_ALPHA;
		if (p_material->shader_data->uses_depth_in_alpha_pass()) {
			flags |= GeometryInstanceSurfaceDataCache::FLAG_PASS_DEPTH;
			flags |= GeometryInstanceSurfaceDataCache::FLAG_PASS_SHADOW;
		}
	} else {
		flags |= GeometryInstanceSurfaceDataCache::FLAG_PASS_OPAQUE;
		flags |= GeometryInstanceSurfaceDataCache::FLAG_PASS_DEPTH;
		flags |= GeometryInstanceSurfaceDataCache::FLAG_PASS_SHADOW;
	}

	if (p_material->shader_data->uses_particle_trails) {
		flags |= GeometryInstanceSurfaceDataCache::FLAG_USES_PARTICLE_TRAILS;
	}

	if (p_material->shader_data->stencil_enabled) {
		if (p_material->shader_data->stencil_flags & SceneShaderForwardMobile::ShaderData::STENCIL_FLAG_READ) {
			// Stencil materials which read from the stencil buffer must be in the alpha pass.
			// This is critical to preserve compatibility once we'll have the compositor.
			if (!(flags & GeometryInstanceSurfaceDataCache::FLAG_PASS_ALPHA)) {
				String shader_path = p_material->shader_data->path.is_empty() ? "" : "(" + p_material->shader_data->path + ")";
				ERR_PRINT_ED(vformat("Attempting to use a shader %s that reads stencil but is not in the alpha queue. Ensure the material uses alpha blending or has depth_draw disabled or depth_test disabled.", shader_path));
			}
		}
	}

	SceneShaderForwardMobile::MaterialData *material_shadow = nullptr;
	void *surface_shadow = nullptr;
	if (!p_external && p_material->shader_data->uses_shared_shadow_material()) {
		flags |= GeometryInstanceSurfaceDataCache::FLAG_USES_SHARED_SHADOW_MATERIAL;
		material_shadow = static_cast<SceneShaderForwardMobile::MaterialData *>(RendererRD::MaterialStorage::get_singleton()->material_get_data(scene_shader.default_material, RendererRD::MaterialStorage::SHADER_TYPE_3D));

		RID shadow_mesh = mesh_storage->mesh_get_shadow_mesh(p_mesh);

		if (shadow_mesh.is_valid() && !mesh_storage->mesh_surface_is_external(mesh_storage->mesh_get_surface(p_mesh, p_surface))) {
			surface_shadow = mesh_storage->mesh_get_surface(shadow_mesh, p_surface);
		}

	} else {
		material_shadow = p_material;
	}

	GeometryInstanceSurfaceDataCache *sdcache = geometry_instance_surface_alloc.alloc();

	sdcache->flags = flags;

	sdcache->shader = p_material->shader_data;
	sdcache->material = p_material;
	sdcache->material_generation = p_material->generation;
	sdcache->material_uniform_set = p_material->uniform_set;
	sdcache->surface = p_external ? p_external->geometry_source->get_retained_surface() : mesh_storage->mesh_get_surface(p_mesh, p_surface);
	sdcache->primitive = mesh_storage->mesh_surface_get_primitive(sdcache->surface);
	sdcache->surface_index = p_surface;
	if (p_external) {
		sdcache->external_surface_index = p_external->get_flattened_surface();
		sdcache->external_surface = std::move(*p_external);
	}

	if (!p_external && ginstance->data->dirty_dependencies) {
		RSG::utilities->base_update_dependency(p_mesh, &ginstance->data->dependency_tracker);
	}

	//shadow
	sdcache->shader_shadow = material_shadow->shader_data;
	sdcache->material_uniform_set_shadow = material_shadow->uniform_set;

	sdcache->surface_shadow = surface_shadow ? surface_shadow : sdcache->surface;

	sdcache->owner = ginstance;

	sdcache->next = ginstance->surface_caches;
	ginstance->surface_caches = sdcache;

	//sortkey

	sdcache->sort.sort_key1 = 0;
	sdcache->sort.sort_key2 = 0;

	sdcache->sort.surface_index = p_surface;
	sdcache->sort.material_id_hi = (p_material_id & 0xFF000000) >> 24;
	sdcache->sort.material_id_lo = (p_material_id & 0x00FFFFFF);
	sdcache->sort.shader_id = p_shader_id;
	sdcache->sort.geometry_id = p_mesh.get_local_index();
	sdcache->sort.priority = p_material->priority;

	uint64_t format = RendererRD::MeshStorage::get_singleton()->mesh_surface_get_format(sdcache->surface);
	if (!p_external && p_material->shader_data->uses_tangent && !p_material->shader_data->writes_tangent && !(format & RSE::ARRAY_FORMAT_TANGENT)) {
		String shader_path = p_material->shader_data->path.is_empty() ? "" : "(" + p_material->shader_data->path + ")";
		String mesh_path = mesh_storage->mesh_get_path(p_mesh).is_empty() ? "" : "(" + mesh_storage->mesh_get_path(p_mesh) + ")";
		WARN_PRINT_ED(vformat("Attempting to use a shader %s that requires tangents with a mesh %s that doesn't contain tangents. Ensure that meshes are imported with the 'ensure_tangents' option. If creating your own meshes, add an `ARRAY_TANGENT` array (when using ArrayMesh) or call `generate_tangents()` (when using SurfaceTool).", shader_path, mesh_path));
	}

#if PRELOAD_PIPELINES_ON_SURFACE_CACHE_CONSTRUCTION
	if (p_external) {
		return; // External preparation owns its exact Instance192 pipeline rows.
	}
	if (!sdcache->compilation_dirty_element.in_list()) {
		geometry_surface_compilation_dirty_list.add(&sdcache->compilation_dirty_element);
	}

	if (!sdcache->compilation_all_element.in_list()) {
		geometry_surface_compilation_all_list.add(&sdcache->compilation_all_element);
	}
#endif
}

void RenderForwardMobile::_geometry_instance_add_surface_with_material_chain(GeometryInstanceForwardMobile *ginstance, uint32_t p_surface, SceneShaderForwardMobile::MaterialData *p_material, RID p_mat_src, RID p_mesh) {
	SceneShaderForwardMobile::MaterialData *material = p_material;
	RendererRD::MaterialStorage *material_storage = RendererRD::MaterialStorage::get_singleton();

	_geometry_instance_add_surface_with_material(ginstance, p_surface, material, p_mat_src.get_local_index(), material_storage->material_get_shader_id(p_mat_src), p_mesh);

	while (material->next_pass.is_valid()) {
		RID next_pass = material->next_pass;
		material = static_cast<SceneShaderForwardMobile::MaterialData *>(material_storage->material_get_data(next_pass, RendererRD::MaterialStorage::SHADER_TYPE_3D));
		if (!material || !material->shader_data->is_valid()) {
			break;
		}
		if (ginstance->data->dirty_dependencies) {
			material_storage->material_update_dependency(next_pass, &ginstance->data->dependency_tracker);
		}
		_geometry_instance_add_surface_with_material(ginstance, p_surface, material, next_pass.get_local_index(), material_storage->material_get_shader_id(next_pass), p_mesh);
	}
}

void RenderForwardMobile::_geometry_instance_add_surface(GeometryInstanceForwardMobile *ginstance, uint32_t p_surface, RID p_material, RID p_mesh) {
	RendererRD::MaterialStorage *material_storage = RendererRD::MaterialStorage::get_singleton();
	RID m_src;

	m_src = ginstance->data->material_override.is_valid() ? ginstance->data->material_override : p_material;

	SceneShaderForwardMobile::MaterialData *material = nullptr;

	if (m_src.is_valid()) {
		material = static_cast<SceneShaderForwardMobile::MaterialData *>(material_storage->material_get_data(m_src, RendererRD::MaterialStorage::SHADER_TYPE_3D));
		if (!material || !material->shader_data->is_valid()) {
			material = nullptr;
		}
	}

	if (material) {
		if (ginstance->data->dirty_dependencies) {
			material_storage->material_update_dependency(m_src, &ginstance->data->dependency_tracker);
		}
	} else {
		material = static_cast<SceneShaderForwardMobile::MaterialData *>(material_storage->material_get_data(scene_shader.default_material, RendererRD::MaterialStorage::SHADER_TYPE_3D));
		m_src = scene_shader.default_material;
	}

	ERR_FAIL_NULL(material);

	_geometry_instance_add_surface_with_material_chain(ginstance, p_surface, material, m_src, p_mesh);

	if (ginstance->data->material_overlay.is_valid()) {
		m_src = ginstance->data->material_overlay;

		material = static_cast<SceneShaderForwardMobile::MaterialData *>(material_storage->material_get_data(m_src, RendererRD::MaterialStorage::SHADER_TYPE_3D));
		if (material && material->shader_data->is_valid()) {
			if (ginstance->data->dirty_dependencies) {
				material_storage->material_update_dependency(m_src, &ginstance->data->dependency_tracker);
			}

			_geometry_instance_add_surface_with_material_chain(ginstance, p_surface, material, m_src, p_mesh);
		}
	}
}

RenderForwardMobile::GeometryInstanceSurfaceDataCache *RenderForwardMobile::_collect_generated_slot_surfaces(GeometryInstanceForwardMobile *p_instance, const RenderDataRD &p_render_data,
		LocalVector<GeometryInstanceSurfaceDataCache *> &r_surfaces, bool p_allow_adopted_replay, bool p_defer_transparent_replay) {
	auto *particles = RendererRD::ParticlesStorage::get_singleton();
	uint32_t slot = UINT32_MAX, count = 0;
	if (particles->particles_external_generated_surfaces_for_view(p_instance->data->base, p_render_data, slot, count, p_allow_adopted_replay, p_defer_transparent_replay) != OK) {
		return nullptr;
	}
	auto *materials = RendererRD::MaterialStorage::get_singleton();
	for (uint32_t i = 0; i < count; ++i) {
		RendererRD::ExternalSurfaceSelection selected;
		if (particles->particles_external_slot_surface_acquire(p_instance->data->base, slot, i, selected) != OK) {
			continue;
		}
		RendererRD::MaterialStorage::MaterialData *data = nullptr;
		const Error observed = materials->material_get_native_preparation_data(selected.material_selection, selected.material_generation, data);
		auto *material = static_cast<SceneShaderForwardMobile::MaterialData *>(data);
		if (observed != OK || !data || data->get_native_recipe_backend() != 1 || !material->shader_data ||
				!material->shader_data->is_valid() || !selected.geometry_source || !selected.geometry_source->get_retained_surface()) {
			const Error returned = particles->particles_external_surface_release(selected);
			CRASH_COND(returned != OK);
			continue;
		}
		_geometry_instance_add_surface_with_material(p_instance, i, material, selected.material_selection.get_local_index(), 0, RID(), &selected);
		r_surfaces.push_back(p_instance->surface_caches);
	}
	// Publish the temporary chain only to this invocation's list fill.
	auto *surfaces = p_instance->surface_caches;
	p_instance->surface_caches = nullptr;
	return surfaces;
}

void RenderForwardMobile::_append_late_generated_alpha_surfaces(const RenderDataRD *p_render_data, LocalVector<GeometryInstanceSurfaceDataCache *> &r_generated_surfaces) {
	if (!p_render_data || !p_render_data->instances || !p_render_data->scene_data || p_render_data->reflection_probe.is_valid()) {
		return;
	}
	RendererRD::ParticlesStorage *ps = RendererRD::ParticlesStorage::get_singleton();
	if (likely(!ps || !ps->has_active_external_outputs())) {
		return;
	}
	const float z_max = p_render_data->scene_data->cam_projection.get_z_far() - p_render_data->scene_data->cam_projection.get_z_near();
#ifdef DEBUG_ENABLED
	const bool force_alpha = unlikely(get_debug_draw_mode() == RSE::VIEWPORT_DEBUG_DRAW_OVERDRAW);
#else
	const bool force_alpha = false;
#endif
	bool appended = false;
	const uint32_t existing_generated = r_generated_surfaces.size();
	for (uint32_t i = 0; i < p_render_data->instances->size(); ++i) {
		GeometryInstanceForwardMobile *inst = static_cast<GeometryInstanceForwardMobile *>((*p_render_data->instances)[i]);
		if (!inst || inst->surface_caches || !inst->data || inst->data->base_type != RSE::INSTANCE_PARTICLES) {
			continue;
		}
		bool already_collected = false;
		for (uint32_t g = 0; g < existing_generated; ++g) {
			if (r_generated_surfaces[g] && r_generated_surfaces[g]->owner == inst) {
				already_collected = true;
				break;
			}
		}
		if (already_collected) {
			continue;
		}
		GeometryInstanceSurfaceDataCache *surf = _collect_generated_slot_surfaces(inst, *p_render_data, r_generated_surfaces, true);
		if (!surf) {
			continue;
		}
		const uint32_t depth_layer = z_max > 0.0f ? uint32_t(CLAMP(int(inst->depth * 16.0f / z_max), 0, 15)) : 0u;
		const bool uses_lightmap = (inst->flags_cache & (INSTANCE_DATA_FLAG_USE_LIGHTMAP | INSTANCE_DATA_FLAG_USE_LIGHTMAP_CAPTURE)) != 0;
		while (surf) {
			if (!RenderDataRD::admission_succeeded(p_render_data->admit_surface_status(surf->material_generation))) {
				surf = surf->next;
				continue;
			}
			surf->sort.uses_lightmap = uses_lightmap ? 1 : 0;
			surf->sort.lod_index = 0;
			surf->sort.depth_layer = depth_layer;
			if (force_alpha || (surf->flags & GeometryInstanceSurfaceDataCache::FLAG_PASS_ALPHA)) {
				render_list[RENDER_LIST_ALPHA].add_element(surf);
				appended = true;
			}
			surf = surf->next;
		}
	}
	if (appended) {
		render_list[RENDER_LIST_ALPHA].sort_by_reverse_depth_and_priority();
		auto is_commutative_additive_external = [](const GeometryInstanceSurfaceDataCache *p_el) -> bool {
			if (!p_el || p_el->external_surface_index == UINT32_MAX || !p_el->shader) {
				return false;
			}
			if (p_el->shader->blend_mode != SceneShaderForwardMobile::ShaderData::BLEND_MODE_ADD) {
				return false;
			}
			if (p_el->shader->depth_draw == SceneShaderForwardMobile::ShaderData::DEPTH_DRAW_ALWAYS ||
					p_el->shader->uses_screen_texture ||
					p_el->shader->stencil_enabled ||
					(p_el->flags & (GeometryInstanceSurfaceDataCache::FLAG_USES_SCREEN_TEXTURE | GeometryInstanceSurfaceDataCache::FLAG_USES_STENCIL))) {
				return false;
			}
			return true;
		};
		auto &alpha_list = render_list[RENDER_LIST_ALPHA];
		const uint32_t alpha_count = alpha_list.has_external_surfaces ? alpha_list.elements.size() : 0u;
		uint32_t run_start = 0u;
		while (run_start < alpha_count) {
			const GeometryInstanceSurfaceDataCache *first = alpha_list.elements[run_start];
			if (!is_commutative_additive_external(first)) {
				++run_start;
				continue;
			}
			const uint64_t run_priority = first->sort.priority;
			const bool run_half_res = _is_half_res_alpha_surface(first);
			uint32_t run_end = run_start + 1u;
			while (run_end < alpha_count) {
				const GeometryInstanceSurfaceDataCache *cand = alpha_list.elements[run_end];
				if (!is_commutative_additive_external(cand) ||
						cand->sort.priority != run_priority ||
						_is_half_res_alpha_surface(cand) != run_half_res) {
					break;
				}
				++run_end;
			}
			if (run_end - run_start > 1u) {
				alpha_list.sort_by_key_range(run_start, run_end - run_start);
			}
			run_start = run_end;
		}
		_fill_instance_data(RENDER_LIST_ALPHA);
	}
}

void RenderForwardMobile::_geometry_instance_update(RenderGeometryInstance *p_geometry_instance) {
	RendererRD::MeshStorage *mesh_storage = RendererRD::MeshStorage::get_singleton();
	RendererRD::ParticlesStorage *particles_storage = RendererRD::ParticlesStorage::get_singleton();
	GeometryInstanceForwardMobile *ginstance = static_cast<GeometryInstanceForwardMobile *>(p_geometry_instance);

	if (ginstance->data->dirty_dependencies) {
		ginstance->data->dependency_tracker.update_begin();
	}

	// Only the original SceneOnly profile is metadata without particle geometry.
	// Render profiles keep their own native consumer/admission requirements.
	const bool scene_only_particles = ginstance->data->base_type == RSE::INSTANCE_PARTICLES && particles_storage->particles_is_external_scene_only(ginstance->data->base);
	const bool external_particles = ginstance->data->base_type == RSE::INSTANCE_PARTICLES && particles_storage->particles_is_external(ginstance->data->base);

	//add geometry for drawing
	switch (ginstance->data->base_type) {
		case RSE::INSTANCE_MESH: {
			const RID *materials = nullptr;
			uint32_t surface_count;
			RID mesh = ginstance->data->base;

			materials = mesh_storage->mesh_get_surface_count_and_materials(mesh, surface_count);
			if (materials) {
				//if no materials, no surfaces.
				const RID *inst_materials = ginstance->data->surface_materials.ptr();
				uint32_t surf_mat_count = ginstance->data->surface_materials.size();

				for (uint32_t j = 0; j < surface_count; j++) {
					RID material = (j < surf_mat_count && inst_materials[j].is_valid()) ? inst_materials[j] : materials[j];
					_geometry_instance_add_surface(ginstance, j, material, mesh);
				}
			}

			ginstance->instance_count = 1;

		} break;

		case RSE::INSTANCE_MULTIMESH: {
			if (ginstance->data->dirty_dependencies) {
				RSG::utilities->base_update_dependency(ginstance->data->base, &ginstance->data->dependency_tracker);
			}
			if (!mesh_storage->_multimesh_get_buffer_rd_rid(ginstance->data->base).is_valid()) {
				ginstance->instance_count = 0;
				break;
			}
			RID mesh = mesh_storage->multimesh_get_mesh(ginstance->data->base);
			if (mesh.is_valid()) {
				const RID *materials = nullptr;
				uint32_t surface_count;

				materials = mesh_storage->mesh_get_surface_count_and_materials(mesh, surface_count);
				if (materials) {
					for (uint32_t j = 0; j < surface_count; j++) {
						_geometry_instance_add_surface(ginstance, j, materials[j], mesh);
					}
				}

				ginstance->instance_count = mesh_storage->multimesh_get_instances_to_draw(ginstance->data->base);
			}

		} break;
#if 0
		case RSE::INSTANCE_IMMEDIATE: {
			RasterizerStorageGLES3::Immediate *immediate = storage->immediate_owner.get_or_null(inst->base);
			ERR_CONTINUE(!immediate);

			_add_geometry(immediate, inst, nullptr, -1, p_depth_pass, p_shadow_pass);

		} break;
#endif
		case RSE::INSTANCE_PARTICLES: {
			if (scene_only_particles) {
				ginstance->instance_count = 0;
				break;
			}
			if (external_particles) {
				const uint32_t surface_count = particles_storage->particles_external_surface_count(ginstance->data->base);
				for (uint32_t flattened = 0; flattened < surface_count; ++flattened) {
					RendererRD::ExternalSurfaceSelection selected;
					if (particles_storage->particles_external_surface_acquire(ginstance->data->base, flattened, selected) != OK) {
						continue;
					}
					RendererRD::MaterialStorage::MaterialData *material_data = nullptr;
					const Error material_error = RendererRD::MaterialStorage::get_singleton()->material_get_native_preparation_data(selected.material_selection, selected.material_generation, material_data);
					auto *material = static_cast<SceneShaderForwardMobile::MaterialData *>(material_data);
					if (material_error != OK || !material_data || material_data->get_native_recipe_backend() != 1 || !material || !material->shader_data || !material->shader_data->is_valid() ||
							!selected.geometry_source || !selected.geometry_source->get_retained_surface()) {
						const Error released = particles_storage->particles_external_surface_release(selected);
						CRASH_COND(released != OK);
						continue;
					}
					// Native surface ordinals can restart for each retained mesh; packet ordinals cannot.
					_geometry_instance_add_surface_with_material(ginstance, selected.native_surface, material, selected.material_selection.get_local_index(), 0, selected.mesh, &selected);
				}
				// CPU eligibility only. The guarded indirect command owns the actual instance count,
				// including capacity zero and the explicit empty packet path.
				ginstance->instance_count = ginstance->surface_caches ? 1 : 0;
				break;
			}
			int draw_passes = particles_storage->particles_get_draw_passes(ginstance->data->base);

			for (int j = 0; j < draw_passes; j++) {
				RID mesh = particles_storage->particles_get_draw_pass_mesh(ginstance->data->base, j);
				if (!mesh.is_valid()) {
					continue;
				}

				const RID *materials = nullptr;
				uint32_t surface_count;

				materials = mesh_storage->mesh_get_surface_count_and_materials(mesh, surface_count);
				if (materials) {
					for (uint32_t k = 0; k < surface_count; k++) {
						_geometry_instance_add_surface(ginstance, k, materials[k], mesh);
					}
				}
			}

			ginstance->instance_count = particles_storage->particles_get_amount(ginstance->data->base, ginstance->trail_steps);

		} break;

		default: {
		}
	}

	//Fill push constant

	bool store_transform = true;
	ginstance->base_flags = 0;

	if (scene_only_particles) {
		ginstance->transforms_uniform_set = RID();
		if (ginstance->data->dirty_dependencies) {
			particles_storage->particles_update_dependency(ginstance->data->base, &ginstance->data->dependency_tracker);
		}
	} else if (external_particles) {
		// Keep render-list instances distinct. Instance192 ignores the native multimesh layout.
		ginstance->base_flags = INSTANCE_DATA_FLAG_PARTICLES | INSTANCE_DATA_FLAG_MULTIMESH;
		ginstance->transforms_uniform_set = RID();
		store_transform = false; // C already contains Host for Local output.
		if (ginstance->data->dirty_dependencies) {
			particles_storage->particles_update_dependency(ginstance->data->base, &ginstance->data->dependency_tracker);
		}
	} else if (ginstance->data->base_type == RSE::INSTANCE_MULTIMESH) {
		ginstance->base_flags |= INSTANCE_DATA_FLAG_MULTIMESH;

		if (mesh_storage->multimesh_get_transform_format(ginstance->data->base) == RSE::MULTIMESH_TRANSFORM_2D) {
			ginstance->base_flags |= INSTANCE_DATA_FLAG_MULTIMESH_FORMAT_2D;
		}
		if (mesh_storage->multimesh_uses_colors(ginstance->data->base)) {
			ginstance->base_flags |= INSTANCE_DATA_FLAG_MULTIMESH_HAS_COLOR;
		}
		if (mesh_storage->multimesh_uses_custom_data(ginstance->data->base)) {
			ginstance->base_flags |= INSTANCE_DATA_FLAG_MULTIMESH_HAS_CUSTOM_DATA;
		}
		if (mesh_storage->multimesh_uses_indirect(ginstance->data->base)) {
			ginstance->base_flags |= INSTANCE_DATA_FLAG_MULTIMESH_INDIRECT;
		}

		ginstance->transforms_uniform_set = mesh_storage->_multimesh_get_buffer_rd_rid(ginstance->data->base).is_valid() ? mesh_storage->multimesh_get_3d_uniform_set(ginstance->data->base, scene_shader.default_shader_rd, TRANSFORMS_UNIFORM_SET) : RID();

	} else if (ginstance->data->base_type == RSE::INSTANCE_PARTICLES) {
		ginstance->base_flags |= INSTANCE_DATA_FLAG_PARTICLES;
		ginstance->base_flags |= INSTANCE_DATA_FLAG_MULTIMESH;
		if (false) { // 2D particles
			ginstance->base_flags |= INSTANCE_DATA_FLAG_MULTIMESH_FORMAT_2D;
		}

		ginstance->base_flags |= INSTANCE_DATA_FLAG_MULTIMESH_HAS_COLOR;
		ginstance->base_flags |= INSTANCE_DATA_FLAG_MULTIMESH_HAS_CUSTOM_DATA;

		//for particles, stride is the trail size
		ginstance->base_flags |= (ginstance->trail_steps << INSTANCE_DATA_FLAGS_PARTICLE_TRAIL_SHIFT);

		if (!particles_storage->particles_is_using_local_coords(ginstance->data->base)) {
			store_transform = false;
		}
		if (particles_storage->particles_get_frame_counter(ginstance->data->base) == 0) {
			// Particles haven't been cleared or updated, update once now to ensure they are ready to render.
			particles_storage->update_particles();
		}

		ginstance->transforms_uniform_set = particles_storage->particles_get_instance_buffer_uniform_set(ginstance->data->base, scene_shader.default_shader_rd, TRANSFORMS_UNIFORM_SET);

		if (ginstance->data->dirty_dependencies) {
			particles_storage->particles_update_dependency(ginstance->data->base, &ginstance->data->dependency_tracker);
		}
	} else if (ginstance->data->base_type == RSE::INSTANCE_MESH) {
		if (mesh_storage->skeleton_is_valid(ginstance->data->skeleton)) {
			ginstance->transforms_uniform_set = mesh_storage->skeleton_get_3d_uniform_set(ginstance->data->skeleton, scene_shader.default_shader_rd, TRANSFORMS_UNIFORM_SET);
			if (ginstance->data->dirty_dependencies) {
				mesh_storage->skeleton_update_dependency(ginstance->data->skeleton, &ginstance->data->dependency_tracker);
			}
		} else {
			ginstance->transforms_uniform_set = RID();
		}
	}

	ginstance->store_transform_cache = store_transform;

	if (ginstance->data->dirty_dependencies) {
		ginstance->data->dependency_tracker.update_end();
		ginstance->data->dirty_dependencies = false;
	}

	ginstance->dirty_list_element.remove_from_list();
}

static RD::FramebufferFormatID _get_color_framebuffer_format_for_pipeline(RD::DataFormat p_color_format, bool p_can_be_storage, RD::TextureSamples p_samples, RD::TextureSamples p_target_samples, bool p_vrs, bool p_post_pass, bool p_hdr, uint32_t p_view_count) {
	const bool multisampling = p_samples > RD::TEXTURE_SAMPLES_1;
	RD::AttachmentFormat attachment;

	RD::AttachmentFormat unused_attachment;
	unused_attachment.usage_flags = RD::AttachmentFormat::UNUSED_ATTACHMENT;

	thread_local Vector<RD::AttachmentFormat> attachments;
	attachments.clear();

	// Color attachment.
	attachment.samples = p_samples;
	attachment.format = p_color_format;
	attachment.usage_flags = RenderSceneBuffersRD::get_color_usage_bits(false, multisampling, p_can_be_storage);
	attachments.push_back(attachment);

	// Depth attachment.
	attachment.samples = p_samples;
	attachment.format = RenderSceneBuffersRD::get_depth_format(false, multisampling, p_can_be_storage);
	attachment.usage_flags = RenderSceneBuffersRD::get_depth_usage_bits(false, multisampling, p_can_be_storage);
	attachments.push_back(attachment);

	if (p_vrs) {
		// VRS attachment.
		attachment.samples = RD::TEXTURE_SAMPLES_1;
		attachment.format = RenderSceneBuffersRD::get_vrs_format();
		attachment.usage_flags = RenderSceneBuffersRD::get_vrs_usage_bits();
		attachments.push_back(attachment);
	}

	if (multisampling) {
		// Resolve attachment.
		attachment.samples = RD::TEXTURE_SAMPLES_1;
		attachment.format = p_color_format;
		attachment.usage_flags = RenderSceneBuffersRD::get_color_usage_bits(true, false, p_can_be_storage);
		attachments.push_back(attachment);
	}

	RD::FramebufferPass pass;
	thread_local Vector<RD::FramebufferPass> passes;
	passes.clear();
	pass.color_attachments.clear();
	pass.color_attachments.push_back(0);
	pass.depth_attachment = 1;

	if (multisampling) {
		pass.resolve_attachments.push_back(attachments.size() - 1);
	}

	passes.push_back(pass);

	if (p_post_pass) {
		attachment.format = RendererRD::TextureStorage::render_target_get_color_format(p_hdr, false);

		if (p_view_count > 1 || p_target_samples == RD::TEXTURE_SAMPLES_1) {
			attachment.samples = RD::TEXTURE_SAMPLES_1;
			attachment.usage_flags = RendererRD::TextureStorage::render_target_get_color_usage_bits(false);
		} else {
			attachment.samples = p_target_samples;
			attachment.usage_flags = RendererRD::TextureStorage::render_target_get_color_usage_bits(true);
		}

		attachments.push_back(attachment);

		RD::FramebufferPass blit_pass;
		blit_pass.input_attachments.push_back(multisampling ? (attachments.size() - 2) : 0);
		blit_pass.color_attachments.push_back(attachments.size() - 1);
		passes.push_back(blit_pass);
	}

	int32_t vrs_attachment = p_vrs ? 2 : -1;
	return RD::get_singleton()->framebuffer_format_create_multipass(attachments, passes, p_view_count, vrs_attachment);
}

static RD::FramebufferFormatID _get_reflection_probe_color_framebuffer_format_for_pipeline(bool p_storage) {
	RD::AttachmentFormat attachment;
	thread_local Vector<RD::AttachmentFormat> attachments;
	attachments.clear();

	attachment.format = RendererRD::LightStorage::get_reflection_probe_color_format();
	attachment.usage_flags = RendererRD::LightStorage::get_reflection_probe_color_usage_bits(p_storage);
	attachments.push_back(attachment);

	attachment.format = RendererRD::LightStorage::get_reflection_probe_depth_format();
	attachment.usage_flags = RendererRD::LightStorage::get_reflection_probe_depth_usage_bits();
	attachments.push_back(attachment);

	return RD::get_singleton()->framebuffer_format_create(attachments);
}

static RD::FramebufferFormatID _get_shadow_cubemap_framebuffer_format_for_pipeline() {
	thread_local LocalVector<RD::AttachmentFormat> attachments;
	attachments.clear();

	RD::AttachmentFormat attachment;
	attachment.format = RendererRD::LightStorage::get_cubemap_depth_format();
	attachment.usage_flags = RendererRD::LightStorage::get_cubemap_depth_usage_bits();
	attachments.push_back(attachment);

	return RD::get_singleton()->framebuffer_format_create(Vector<RD::AttachmentFormat>(attachments));
}

static RD::FramebufferFormatID _get_shadow_atlas_framebuffer_format_for_pipeline(bool p_use_16_bits) {
	thread_local LocalVector<RD::AttachmentFormat> attachments;
	attachments.clear();

	RD::AttachmentFormat attachment;
	attachment.format = RendererRD::LightStorage::get_shadow_atlas_depth_format(p_use_16_bits);
	attachment.usage_flags = RendererRD::LightStorage::get_shadow_atlas_depth_usage_bits() |
			RD::TEXTURE_USAGE_CAN_COPY_FROM_BIT | RD::TEXTURE_USAGE_CAN_COPY_TO_BIT;
	attachments.push_back(attachment);

	return RD::get_singleton()->framebuffer_format_create(Vector<RD::AttachmentFormat>(attachments));
}

void RenderForwardMobile::_mesh_compile_pipeline_for_surface(SceneShaderForwardMobile::ShaderData *p_shader, void *p_mesh_surface, bool p_instanced_surface, RSE::PipelineSource p_source, SceneShaderForwardMobile::ShaderData::PipelineKey &r_pipeline_key, Vector<ShaderPipelinePair> *r_pipeline_pairs) {
	if (disable_ubershaders) {
		return;
	}

	RendererRD::MeshStorage *mesh_storage = RendererRD::MeshStorage::get_singleton();
	r_pipeline_key.indexed144 = mesh_storage->mesh_surface_is_external(p_mesh_surface);
	uint64_t input_mask = p_shader->get_vertex_input_mask(r_pipeline_key.version, true, r_pipeline_key.indexed144);
	bool emulate_point_size = p_shader->uses_point_size && scene_shader.emulate_point_size;
	r_pipeline_key.vertex_format_id = mesh_storage->mesh_surface_get_vertex_format(p_mesh_surface, input_mask, p_instanced_surface, false, emulate_point_size);
	r_pipeline_key.ubershader = true;
	// Keep background mesh/surface precompilations at low priority so PipelineCompilation
	// tasks never saturate all WorkerThreadPool threads and starve nested ShaderCompilation tasks.
	const bool high_priority = r_pipeline_key.ubershader && p_source != RSE::PIPELINE_SOURCE_MESH && p_source != RSE::PIPELINE_SOURCE_SURFACE;
	p_shader->pipeline_hash_map.compile_pipeline(r_pipeline_key, r_pipeline_key.hash(), p_source, high_priority);

	if (r_pipeline_pairs != nullptr) {
		r_pipeline_pairs->push_back({ p_shader, r_pipeline_key });
	}
}

void RenderForwardMobile::_mesh_compile_pipelines_for_surface(const SurfacePipelineData &p_surface, const GlobalPipelineData &p_global, RSE::PipelineSource p_source, Vector<ShaderPipelinePair> *r_pipeline_pairs) {
	RendererRD::MeshStorage *mesh_storage = RendererRD::MeshStorage::get_singleton();
	bool octmap_use_storage = !copy_effects->get_raster_effects().has_flag(RendererRD::CopyEffects::RASTER_EFFECT_OCTMAP);

	// Set the attributes common to all pipelines.
	SceneShaderForwardMobile::ShaderData::PipelineKey pipeline_key;
	pipeline_key.cull_mode = RD::POLYGON_CULL_DISABLED;
	pipeline_key.primitive_type = mesh_storage->mesh_surface_get_primitive(p_surface.mesh_surface);
	pipeline_key.wireframe = false;

	const bool multiview_enabled = p_global.use_multiview && scene_shader.is_multiview_shader_group_enabled();
	const bool buffers_can_be_storage = _render_buffers_can_be_storage();
	const uint32_t vrs_iterations = p_global.use_vrs ? 2 : 1;

	const uint32_t post_pass_start = p_global.use_separate_post_pass ? 0 : 1;
	const uint32_t post_pass_iterations = p_global.use_subpass_post_pass ? 2 : (post_pass_start + 1);

	const uint32_t hdr_start = p_global.use_ldr_render_target ? 0 : 1;
	const uint32_t hdr_target_iterations = p_global.use_hdr_render_target ? 2 : 1;

	const bool resolve_target = RD::TextureSamples(p_global.texture_samples) > RD::TEXTURE_SAMPLES_1;
	const bool supports_packed_hdr = RD::get_singleton()->texture_is_format_supported_for_usage(
			RD::DATA_FORMAT_B10G11R11_UFLOAT_PACK32,
			RenderSceneBuffersRD::get_color_usage_bits(resolve_target, false, buffers_can_be_storage));

	for (uint32_t use_vrs = 0; use_vrs < vrs_iterations; use_vrs++) {
		for (uint32_t use_post_pass = post_pass_start; use_post_pass < post_pass_iterations; use_post_pass++) {
			const uint32_t hdr_iterations = use_post_pass ? hdr_target_iterations : (hdr_start + 1);
			for (uint32_t use_hdr = hdr_start; use_hdr < hdr_iterations; use_hdr++) {
				const RD::DataFormat buffers_color_format = _select_external_warmup_color_format(use_hdr != 0, supports_packed_hdr, _render_buffers_get_preferred_color_format());
				pipeline_key.version = SceneShaderForwardMobile::SHADER_VERSION_COLOR_PASS;
				pipeline_key.framebuffer_format_id = _get_color_framebuffer_format_for_pipeline(buffers_color_format, buffers_can_be_storage, RD::TextureSamples(p_global.texture_samples), RD::TextureSamples(p_global.target_samples), use_vrs, use_post_pass, use_hdr, 1);
				_mesh_compile_pipeline_for_surface(p_surface.shader, p_surface.mesh_surface, p_surface.instanced, p_source, pipeline_key, r_pipeline_pairs);

				if (p_global.use_lightmaps && p_surface.can_use_lightmap) {
					pipeline_key.version = SceneShaderForwardMobile::SHADER_VERSION_LIGHTMAP_COLOR_PASS;
					_mesh_compile_pipeline_for_surface(p_surface.shader, p_surface.mesh_surface, p_surface.instanced, p_source, pipeline_key, r_pipeline_pairs);
				}

				if (multiview_enabled) {
					// View count is assumed to be 2 as the configuration is dependent on the viewport. It's likely a safe assumption for stereo rendering.
					const uint32_t view_count = 2;
					pipeline_key.version = SceneShaderForwardMobile::SHADER_VERSION_COLOR_PASS_MULTIVIEW;
					pipeline_key.framebuffer_format_id = _get_color_framebuffer_format_for_pipeline(buffers_color_format, buffers_can_be_storage, RD::TextureSamples(p_global.texture_samples), RD::TextureSamples(p_global.target_samples), use_vrs, use_post_pass, use_hdr, view_count);
					_mesh_compile_pipeline_for_surface(p_surface.shader, p_surface.mesh_surface, p_surface.instanced, p_source, pipeline_key, r_pipeline_pairs);

					if (p_global.use_lightmaps && p_surface.can_use_lightmap) {
						pipeline_key.version = SceneShaderForwardMobile::SHADER_VERSION_LIGHTMAP_COLOR_PASS_MULTIVIEW;
						_mesh_compile_pipeline_for_surface(p_surface.shader, p_surface.mesh_surface, p_surface.instanced, p_source, pipeline_key, r_pipeline_pairs);
					}
				}
			}
		}
	}

	if (p_global.use_reflection_probes) {
		pipeline_key.version = SceneShaderForwardMobile::SHADER_VERSION_COLOR_PASS;
		pipeline_key.framebuffer_format_id = _get_reflection_probe_color_framebuffer_format_for_pipeline(octmap_use_storage);
		_mesh_compile_pipeline_for_surface(p_surface.shader, p_surface.mesh_surface, p_surface.instanced, p_source, pipeline_key, r_pipeline_pairs);
	}

	if (!p_surface.uses_depth) {
		return;
	}

	if (p_global.use_shadow_cubemaps) {
		pipeline_key.version = SceneShaderForwardMobile::SHADER_VERSION_SHADOW_PASS;
		pipeline_key.framebuffer_format_id = _get_shadow_cubemap_framebuffer_format_for_pipeline();
		_mesh_compile_pipeline_for_surface(p_surface.shader_shadow, p_surface.mesh_surface_shadow, p_surface.instanced, p_source, pipeline_key, r_pipeline_pairs);
	}

	const uint32_t use_16_bits_start = p_global.use_32_bit_shadows ? 0 : 1;
	const uint32_t use_16_bits_iterations = p_global.use_16_bit_shadows ? 2 : 1;
	for (uint32_t use_16_bits = use_16_bits_start; use_16_bits < use_16_bits_iterations; use_16_bits++) {
		pipeline_key.version = SceneShaderForwardMobile::SHADER_VERSION_SHADOW_PASS;
		pipeline_key.framebuffer_format_id = _get_shadow_atlas_framebuffer_format_for_pipeline(use_16_bits);
		_mesh_compile_pipeline_for_surface(p_surface.shader_shadow, p_surface.mesh_surface_shadow, p_surface.instanced, p_source, pipeline_key, r_pipeline_pairs);

		if (p_global.use_shadow_dual_paraboloid) {
			pipeline_key.version = SceneShaderForwardMobile::SHADER_VERSION_SHADOW_PASS_DP;
			_mesh_compile_pipeline_for_surface(p_surface.shader_shadow, p_surface.mesh_surface_shadow, p_surface.instanced, p_source, pipeline_key, r_pipeline_pairs);
		}

		if (multiview_enabled) {
			pipeline_key.version = SceneShaderForwardMobile::SHADER_VERSION_SHADOW_PASS_MULTIVIEW;
			_mesh_compile_pipeline_for_surface(p_surface.shader_shadow, p_surface.mesh_surface_shadow, p_surface.instanced, p_source, pipeline_key, r_pipeline_pairs);
		}
	}
}

void RenderForwardMobile::_mesh_generate_all_pipelines_for_surface_cache(GeometryInstanceSurfaceDataCache *p_surface_cache, const GlobalPipelineData &p_global) {
	bool uses_alpha_pass = (p_surface_cache->flags & GeometryInstanceSurfaceDataCache::FLAG_PASS_ALPHA) != 0;
	SurfacePipelineData surface;
	surface.mesh_surface = p_surface_cache->surface;
	surface.mesh_surface_shadow = p_surface_cache->surface_shadow;
	surface.shader = p_surface_cache->shader;
	surface.shader_shadow = p_surface_cache->shader_shadow;
	surface.instanced = p_surface_cache->owner->mesh_instance.is_valid();
	surface.uses_opaque = !uses_alpha_pass;
	surface.uses_transparent = uses_alpha_pass;
	surface.uses_depth = (p_surface_cache->flags & (GeometryInstanceSurfaceDataCache::FLAG_PASS_DEPTH | GeometryInstanceSurfaceDataCache::FLAG_PASS_OPAQUE | GeometryInstanceSurfaceDataCache::FLAG_PASS_SHADOW)) != 0;
	surface.can_use_lightmap = p_surface_cache->owner->lightmap_instance.is_valid() || p_surface_cache->owner->lightmap_sh;
	_mesh_compile_pipelines_for_surface(surface, p_global, RSE::PIPELINE_SOURCE_SURFACE);

	// Keep observed formats on the render thread. Mesh loading can run on workers.
	for (RD::FramebufferFormatID format : msaa_color_formats) {
		SceneShaderForwardMobile::ShaderData::PipelineKey key;
		key.cull_mode = RD::POLYGON_CULL_DISABLED;
		key.primitive_type = RendererRD::MeshStorage::get_singleton()->mesh_surface_get_primitive(surface.mesh_surface);
		key.version = SceneShaderForwardMobile::SHADER_VERSION_COLOR_PASS;
		key.framebuffer_format_id = format;
		_mesh_compile_pipeline_for_surface(surface.shader, surface.mesh_surface, surface.instanced, RSE::PIPELINE_SOURCE_SURFACE, key, nullptr);
	}
}

void RenderForwardMobile::_update_dirty_geometry_instances() {
	while (geometry_instance_dirty_list.first()) {
		_geometry_instance_update(geometry_instance_dirty_list.first()->self());
	}

	_update_dirty_geometry_pipelines();
}

void RenderForwardMobile::_update_dirty_geometry_pipelines(bool p_new_color_format) {
	if (p_new_color_format || global_pipeline_data_required.key != global_pipeline_data_compiled.key) {
		// Go through the entire list of surfaces and compile pipelines for everything again.
		SelfList<GeometryInstanceSurfaceDataCache> *list = geometry_surface_compilation_all_list.first();
		while (list != nullptr) {
			GeometryInstanceSurfaceDataCache *surface_cache = list->self();
			_mesh_generate_all_pipelines_for_surface_cache(surface_cache, global_pipeline_data_required);

			if (surface_cache->compilation_dirty_element.in_list()) {
				// Remove any elements from the dirty list as they don't need to be processed again.
				geometry_surface_compilation_dirty_list.remove(&surface_cache->compilation_dirty_element);
			}

			list = list->next();
		}

		global_pipeline_data_compiled.key = global_pipeline_data_required.key;
	} else {
		// Compile pipelines only for the dirty list.
		if (!geometry_surface_compilation_dirty_list.first()) {
			return;
		}

		while (geometry_surface_compilation_dirty_list.first() != nullptr) {
			GeometryInstanceSurfaceDataCache *surface_cache = geometry_surface_compilation_dirty_list.first()->self();
			_mesh_generate_all_pipelines_for_surface_cache(surface_cache, global_pipeline_data_compiled);
			surface_cache->compilation_dirty_element.remove_from_list();
		}
	}
}

void RenderForwardMobile::_geometry_instance_dependency_changed(Dependency::DependencyChangedNotification p_notification, DependencyTracker *p_tracker) {
	switch (p_notification) {
		case Dependency::DEPENDENCY_CHANGED_MATERIAL:
		case Dependency::DEPENDENCY_CHANGED_MESH:
		case Dependency::DEPENDENCY_CHANGED_PARTICLES:
		case Dependency::DEPENDENCY_CHANGED_PARTICLES_INSTANCES:
		case Dependency::DEPENDENCY_CHANGED_MULTIMESH:
		case Dependency::DEPENDENCY_CHANGED_SKELETON_DATA: {
			static_cast<RenderGeometryInstance *>(p_tracker->userdata)->_mark_dirty();
			static_cast<GeometryInstanceForwardMobile *>(p_tracker->userdata)->data->dirty_dependencies = true;
		} break;
		case Dependency::DEPENDENCY_CHANGED_MULTIMESH_VISIBLE_INSTANCES: {
			GeometryInstanceForwardMobile *ginstance = static_cast<GeometryInstanceForwardMobile *>(p_tracker->userdata);
			if (ginstance->data->base_type == RSE::INSTANCE_MULTIMESH) {
				RendererRD::MeshStorage *mesh_storage = RendererRD::MeshStorage::get_singleton();
				ginstance->instance_count = mesh_storage->_multimesh_get_buffer_rd_rid(ginstance->data->base).is_valid() ? mesh_storage->multimesh_get_instances_to_draw(ginstance->data->base) : 0;
			}
		} break;
		default: {
			//rest of notifications of no interest
		} break;
	}
}
void RenderForwardMobile::_geometry_instance_dependency_deleted(const RID &p_dependency, DependencyTracker *p_tracker) {
	static_cast<RenderGeometryInstance *>(p_tracker->userdata)->_mark_dirty();
	static_cast<GeometryInstanceForwardMobile *>(p_tracker->userdata)->data->dirty_dependencies = true;
}

/* misc */

bool RenderForwardMobile::is_dynamic_gi_supported() const {
	return false;
}

bool RenderForwardMobile::is_volumetric_supported() const {
	return false;
}

uint32_t RenderForwardMobile::get_max_elements() const {
	return 256;
}

RenderForwardMobile *RenderForwardMobile::singleton = nullptr;

void RenderForwardMobile::_update_shader_quality_settings() {
	SceneShaderForwardMobile::ShaderSpecialization specialization = {};
	specialization.soft_shadow_samples = soft_shadow_samples_get();
	specialization.penumbra_shadow_samples = penumbra_shadow_samples_get();
	specialization.directional_soft_shadow_samples = directional_soft_shadow_samples_get();
	specialization.directional_penumbra_shadow_samples = directional_penumbra_shadow_samples_get();
	specialization.decal_use_mipmaps =
			decals_get_filter() == RSE::DECAL_FILTER_NEAREST_MIPMAPS ||
			decals_get_filter() == RSE::DECAL_FILTER_LINEAR_MIPMAPS ||
			decals_get_filter() == RSE::DECAL_FILTER_NEAREST_MIPMAPS_ANISOTROPIC ||
			decals_get_filter() == RSE::DECAL_FILTER_LINEAR_MIPMAPS_ANISOTROPIC;

	specialization.projector_use_mipmaps =
			light_projectors_get_filter() == RSE::LIGHT_PROJECTOR_FILTER_NEAREST_MIPMAPS ||
			light_projectors_get_filter() == RSE::LIGHT_PROJECTOR_FILTER_LINEAR_MIPMAPS ||
			light_projectors_get_filter() == RSE::LIGHT_PROJECTOR_FILTER_NEAREST_MIPMAPS_ANISOTROPIC ||
			light_projectors_get_filter() == RSE::LIGHT_PROJECTOR_FILTER_LINEAR_MIPMAPS_ANISOTROPIC;

	specialization.use_lightmap_bicubic_filter = lightmap_filter_bicubic_get();
	specialization.use_material_debanding = material_use_debanding_get();
	specialization.luminance_multiplier = 2.0f;
	scene_shader.set_default_specialization(specialization);

	base_uniforms_changed(); //also need this
}

RenderForwardMobile::RenderForwardMobile() {
	kulla_conty_lut.initialize();
	singleton = this;

	disable_ubershaders = RD::get_singleton()->get_driver_workarounds().disable_ubershaders;
	if (disable_ubershaders) {
		print_verbose("Ubershaders: Disabled");
	} else {
		print_verbose("Ubershaders: Enabled");
	}

	sky.set_texture_format(_render_buffers_get_preferred_color_format());

	String defines;

	defines += "\n#define MAX_ROUGHNESS_LOD " + itos(get_roughness_layers() - 1) + ".0\n";
	if (is_using_radiance_octmap_array()) {
		defines += "\n#define USE_RADIANCE_OCTMAP_ARRAY \n";
	}
	// defines += "\n#define SDFGI_OCT_SIZE " + itos(gi.sdfgi_get_lightprobe_octahedron_size()) + "\n";
	defines += "\n#define MAX_DIRECTIONAL_LIGHT_DATA_STRUCTS " + itos(MAX_DIRECTIONAL_LIGHTS) + "\n";

	bool force_vertex_shading = GLOBAL_GET("rendering/shading/overrides/force_vertex_shading");
	if (force_vertex_shading) {
		defines += "\n#define USE_VERTEX_LIGHTING\n";
	}

	bool specular_occlusion = GLOBAL_GET("rendering/reflections/specular_occlusion/enabled");
	if (!specular_occlusion) {
		defines += "\n#define SPECULAR_OCCLUSION_DISABLED\n";
	}

	{
		//lightmaps
		scene_state.max_lightmaps = MAX_LIGHTMAPS;
		defines += "\n#define MAX_LIGHTMAP_TEXTURES " + itos(scene_state.max_lightmaps) + "\n";
		defines += "\n#define MAX_LIGHTMAPS " + itos(scene_state.max_lightmaps) + "\n";

		scene_state.lightmap_buffer = RD::get_singleton()->storage_buffer_create(sizeof(LightmapData) * scene_state.max_lightmaps);
	}
	{
		//captures
		scene_state.max_lightmap_captures = 2048;
		scene_state.lightmap_captures = memnew_arr(LightmapCaptureData, scene_state.max_lightmap_captures);
		scene_state.lightmap_capture_buffer = RD::get_singleton()->storage_buffer_create(sizeof(LightmapCaptureData) * scene_state.max_lightmap_captures);
	}
	{
		defines += "\n#define MATERIAL_UNIFORM_SET " + itos(MATERIAL_UNIFORM_SET) + "\n";
	}
#ifdef REAL_T_IS_DOUBLE
	{
		defines += "\n#define USE_DOUBLE_PRECISION \n";
	}
#endif
	{
#ifdef MODULE_TEXTURE_STREAMING_ENABLED
		bool texture_streaming = GLOBAL_GET("rendering/textures/streaming/enabled");
		if (texture_streaming) {
			defines += "\n#define TEXTURE_STREAMING\n";
		}
#endif
	}

	scene_shader.init(defines);

	_update_shader_quality_settings();
	_update_global_pipeline_data_requirements_from_project();

	// Only update these from the project setting at init time.
	const bool root_hdr_render_target = GLOBAL_GET("rendering/viewport/hdr_2d");
	global_pipeline_data_required.use_hdr_render_target = root_hdr_render_target;
	global_pipeline_data_required.use_ldr_render_target = !root_hdr_render_target;
}

RenderForwardMobile::~RenderForwardMobile() {
	kulla_conty_lut.free();
	warmed_external_pipelines.clear();
	warmed_sky_fog_formats.clear();
	RSG::light_storage->directional_shadow_atlas_set_size(0);

	if (ltc.lut1_texture.is_valid()) {
		RS::get_singleton()->free_rid(ltc.lut1_texture);
	}
	if (ltc.lut2_texture.is_valid()) {
		RS::get_singleton()->free_rid(ltc.lut2_texture);
	}
	if (native_qualification_zero_storage_buffer.is_valid()) {
		RD::get_singleton()->free_rid(native_qualification_zero_storage_buffer);
	}
	if (native_qualification_zero_uniform_buffer.is_valid()) {
		RD::get_singleton()->free_rid(native_qualification_zero_uniform_buffer);
	}

	{
		scene_state.uniform_buffers.uninit();
		scene_state.half_res_uniform_buffers.uninit();
		for (uint32_t i = 0; i < RENDER_LIST_MAX; i++) {
			scene_state.instance_buffer[i].uninit();
		}
		RD::get_singleton()->free_rid(scene_state.lightmap_buffer);
		RD::get_singleton()->free_rid(scene_state.lightmap_capture_buffer);
		memdelete_arr(scene_state.lightmap_captures);
	}
}

Error RenderForwardMobile::external_pipeline_prepare(const RendererRD::ExternalSurfaceSelection &p_surface, RendererRD::ExternalPipelinePreparation &r_preparation) {
	using namespace RendererRD;
#ifdef TESTS_ENABLED
	const bool trace_enabled = OS::get_singleton()->get_environment("ANGE_TEST_STAGED_MOBILE_PIPELINE_PHASE") == "1";
	auto trace_result = [&](const char *p_stage, Error p_error) {
		if (trace_enabled) {
			std::fprintf(stdout, "STAGED_MOBILE_PIPELINE_PHASE stage=%s error=%d\n", p_stage, int(p_error));
			std::fflush(stdout);
		}
	};
#endif
	auto *rd = RD::get_singleton();
	if (!rd || !rd->native_immutable_is_render_thread()) {
#ifdef TESTS_ENABLED
		trace_result("render_thread", ERR_UNAUTHORIZED);
#endif
		return ERR_UNAUTHORIZED;
	}
	auto fail = [&](const char *p_stage, Error p_error) {
		r_preparation.last_error = p_error;
		if (p_error != OK && !r_preparation.prep_fail_site) {
			r_preparation.prep_fail_site = p_stage;
		}
#ifdef TESTS_ENABLED
		trace_result(p_stage, p_error);
#endif
		return p_error;
	};
	// Owner must open this finite row only after accepting the original source,
	// charge and preparation opportunity. This method never creates that grant.
	if (!r_preparation.owner || r_preparation.owner != p_surface.owner || r_preparation.source_sealed ||
			!r_preparation.serial || r_preparation.generation != p_surface.generation || !r_preparation.max_resources ||
			!r_preparation.pipeline_pin || !r_preparation.pipeline_owned_group || !r_preparation.pipeline_original_root ||
			!p_surface.geometry_source || !p_surface.geometry_source->is_valid()) {
		return fail("preparation_input", ERR_UNCONFIGURED);
	}
	if (r_preparation.created_pipeline.is_valid() || r_preparation.material.is_active() ||
			r_preparation.geometry[0].is_active() || r_preparation.geometry[1].is_active()) {
		return fail("preparation_reentry", ERR_ALREADY_IN_USE);
	}
	const Error prefix_ready = r_preparation._pipeline_preflight();
	if (prefix_ready != OK) {
		return fail("original_prefix", prefix_ready);
	}
	const ExternalPacketPipelineRequest &request = r_preparation.selection;
	if (request.backend != ExternalPacketPipelineRequest::Backend::MOBILE || request.view_count != 1 ||
			request.version >= SceneShaderForwardMobile::SHADER_VERSION_MAX ||
			p_surface.primitive >= RSE::PRIMITIVE_MAX) {
		return fail("selection_input", ERR_INVALID_PARAMETER);
	}
	auto *storage = MaterialStorage::get_singleton();
	MaterialStorage::MaterialData *original = nullptr;
	const Error selected = storage->material_get_native_preparation_data(p_surface.material_selection, p_surface.material_generation, original);
	if (selected != OK) {
		return fail("material_lookup", selected);
	}
	auto *material = static_cast<SceneShaderForwardMobile::MaterialData *>(original);
	auto *shader = material->shader_data;
	const bool instance64 = p_surface.profile == ExternalOutputConfig::INSTANCE_64;
	const bool instance192 = ExternalOutputConfig::is_instance_profile(p_surface.profile);
	const bool indexed144 = p_surface.profile == ExternalOutputConfig::INDEXED_144;
	// The checked source is the original flattened mesh or generated slot Surface.
	const bool checked_geometry = instance192 || (indexed144 && r_preparation.source_geometry);
	if (checked_geometry && (!r_preparation.source_geometry || p_surface.geometry_source != r_preparation.source_geometry || p_surface.material_selection != r_preparation.source_material || p_surface.material_generation != r_preparation.source_material_generation || !r_preparation.source_geometry->metadata_matches(p_surface.primitive, p_surface.surface_format, p_surface.surface_aabb, p_surface.surface_uv_scale))) {
		return fail("geometry_source_match", ERR_INVALID_DATA);
	}
	const auto *geometry_source = checked_geometry ? r_preparation.source_geometry : p_surface.geometry_source;
	if ((!instance192 && !indexed144) || indexed144 != p_surface.geometry_source->is_external() || !shader ||
			(instance192 && !shader->instance192_shader_supported()) || shader->uses_point_size || shader->uses_particle_trails) {
		return fail("shader_profile", ERR_UNAVAILABLE);
	}
	// This is the original shader classifier, not a product qualification claim.
	ExternalMaterialPassClassification classification;
	classification.transparent = shader->uses_alpha_pass();
	classification.opaque = !classification.transparent;
	classification.depth = classification.opaque || shader->uses_depth_in_alpha_pass();
	classification.shadow = classification.depth;
	classification.subsurface = shader->uses_sss;
	classification.screen_texture = shader->uses_screen_texture;
	classification.depth_texture = shader->uses_depth_texture;
	classification.normal_texture = shader->uses_normal_texture;
	classification.stencil = shader->stencil_enabled;
	classification.uses_time = shader->uses_time;
	classification.motion = shader->is_animated();
	classification.double_sided_shadow = request.double_sided_shadow;
	bool eligible = false;
	switch (request.pass) {
		case ExternalPacketPass::OPAQUE:
			eligible = classification.opaque && (p_surface.pass_mask & ExternalOutputConfig::PASS_OPAQUE);
			break;
		case ExternalPacketPass::TRANSPARENT:
			eligible = classification.transparent && (p_surface.pass_mask & ExternalOutputConfig::PASS_TRANSPARENT);
			break;
		case ExternalPacketPass::DEPTH:
			eligible = classification.depth && (p_surface.pass_mask & ExternalOutputConfig::PASS_DEPTH);
			break;
		case ExternalPacketPass::SHADOW:
			eligible = classification.shadow && (p_surface.pass_mask & ExternalOutputConfig::PASS_SHADOW);
			break;
		case ExternalPacketPass::PROBE:
			eligible = (p_surface.pass_mask & ExternalOutputConfig::PASS_PROBE);
			break;
		case ExternalPacketPass::MOTION:
			eligible = classification.opaque && (p_surface.pass_mask & ExternalOutputConfig::PASS_OPAQUE) && p_surface.motion == ExternalOutputConfig::REQUIRED;
			break;
	}
	if (!eligible) {
		return fail("pass_classification", ERR_UNAVAILABLE);
	}
	SceneShaderForwardMobile::ShaderData::PipelineKey key = {};
	const Error keyed = shader->get_external_pipeline_key(request, p_surface.primitive, instance192, indexed144, classification.transparent, key, instance64);
	if (keyed != OK) {
		return fail("pipeline_key", keyed);
	}
	RID native_shader;
	uint64_t input_mask = 0;
	Error error = shader->get_native_shader_if_ready(key.version, key.ubershader, indexed144, instance192, native_shader, input_mask);
	if (error != OK) {
		return fail("shader_readiness", error);
	}
	SceneShaderForwardMobile::ShaderData::NativePipelineValuePlan observed;
	MaterialStorage::NativeMaterialFuturePipelinePlan material_observed;
	if (checked_geometry) {
		// Consume this exact ready key/state and retained source in the original
		// row's aggregate closure/capacity/origin validator before factories.
		// Native execution revalidates actual derived VA/VF and ready Shader;
		// the observation itself grants no physical custody or public readiness.
		MeshStorage::mesh_surface_settle_completed_fallback_uploads(*geometry_source, input_mask);
		error = shader->get_external_pipeline_value_plan(request, p_surface.primitive, instance192, indexed144, native_shader, *geometry_source, observed, false, instance64);
		if (error != OK) {
			return fail("value_plan", error);
		}
		if (observed.native_shader != native_shader || observed.input_mask != input_mask ||
				observed.key.version != key.version || observed.key.framebuffer_format_id != key.framebuffer_format_id ||
				observed.key.primitive_type != key.primitive_type || observed.key.cull_mode != key.cull_mode ||
				observed.key.wireframe != key.wireframe || observed.key.ubershader != key.ubershader ||
				observed.key.instance192 != key.instance192 || observed.key.instance64 != key.instance64 || observed.key.indexed144 != key.indexed144 ||
				observed.key.shader_specialization.packed_0 != key.shader_specialization.packed_0 ||
				observed.key.shader_specialization.packed_1 != key.shader_specialization.packed_1 ||
				memcmp(&observed.key.shader_specialization.packed_2, &key.shader_specialization.packed_2, sizeof(key.shader_specialization.packed_2)) != 0 || observed.key.render_pass != key.render_pass) {
			return fail("value_plan_match", ERR_INVALID_DATA);
		}
		error = r_preparation._prospective_admission(observed.native_shader, observed.input_mask, observed.geometry, material->uniform_set,
				observed.key.framebuffer_format_id, observed.state.primitive, observed.state.raster, observed.state.multisample,
				observed.state.depth_stencil, observed.state.blend, observed.key.render_pass, observed.state.specialization, material_observed);
		if (error != OK) {
			return fail("prospective_admission", error);
		}
	}
	const bool input_motion_vectors = indexed144 && request.pass == ExternalPacketPass::MOTION;
	error = MeshStorage::mesh_surface_hold_derive(*geometry_source, input_mask, input_motion_vectors, false, 0, r_preparation.geometry[0]);
	if (error != OK) {
		return fail("geometry_derive", error);
	}
	if (checked_geometry) {
		error = r_preparation._prospective_execution_geometry_matches(observed.geometry);
		if (error != OK) {
			return fail("prospective_geometry_match", error);
		}
	}
	key.vertex_format_id = r_preparation.geometry[0].get_vertex_format();
	r_preparation.last_error = ERR_CANT_CREATE;
	r_preparation.created_pipeline = shader->create_native_pipeline(key, &r_preparation, checked_geometry ? &observed : nullptr);
	if (r_preparation.created_pipeline.is_null()) {
		return fail("pipeline_factory", r_preparation.last_error);
	}
	// Keep both prefixes in the admitted row on every failure. Its original
	// service path, not this stack frame, owns retirement and resource charges.
	error = storage->material_native_hold_acquire(p_surface.material_selection, native_shader,
			r_preparation.created_pipeline, material->uniform_set, r_preparation.material, r_preparation.max_resources, p_surface.material_generation, checked_geometry ? &material_observed : nullptr);
	if (error != OK) {
		return fail("material_hold", error);
	}
	r_preparation.selected_geometry = 0;
	r_preparation.classification = classification;
	r_preparation.ubershader = key.ubershader;
	r_preparation.cull_mode = key.cull_mode;
	return fail("complete", OK);
}

Error RenderForwardMobile::external_pipeline_prepare_for_view(const RendererRD::ExternalSurfaceSelection &surface, const RendererRD::ExternalPacketViewLease &view, const RendererRD::ExternalPacketPipelineRequest &selection, const RendererRD::ExternalPipelinePreparation *&out, bool p_pre_list) {
	return RendererRD::ParticlesStorage::get_singleton()->particles_external_prepare_pipeline(surface, view, selection, +[](void *renderer, const RendererRD::ExternalSurfaceSelection &source, RendererRD::ExternalPipelinePreparation &row) { return static_cast<RenderForwardMobile *>(renderer)->external_pipeline_prepare(source, row); }, this, out, p_pre_list);
}

Error RenderForwardMobile::build_native_material_fixed_pass_data(Vector<uint8_t> &r_instance, Vector<uint8_t> &r_implementation, Vector<uint8_t> &r_cluster, Vector<uint8_t> &r_push) {
#ifdef REAL_T_IS_DOUBLE
	return ERR_UNAVAILABLE;
#else
	SceneState::InstanceData instance{};
	const Transform3D identity;
	RendererRD::MaterialStorage::store_transform(identity, instance.transform);
	RendererRD::MaterialStorage::store_transform(identity, instance.prev_transform);
	instance.layer_mask = 1;
	instance.set_compressed_aabb(AABB(Vector3(-0.5, -0.5, 0), Vector3(1, 1, 0)));
	instance.set_uv_scale(Vector4());
	auto bytes = [](const void *data, uint32_t size) {
		Vector<uint8_t> result;
		if (result.resize(size) != OK) {
			return result;
		}
		memcpy(result.ptrw(), data, size);
		return result;
	};
	Vector<uint8_t> implementation_bytes, cluster_bytes;
	// Pipeline specialization light counts must be NONE. Light code only
	// checks sentinel after the first light. Decals/probes stop at i=0.
	for (int i = 0; i < 2; ++i) {
		instance.omni_lights[i] = instance.spot_lights[i] = instance.area_lights[i] = UINT32_MAX;
		instance.decals[i] = instance.reflection_probes[i] = UINT32_MAX;
	}
	const uint32_t push[4] = {};
	Vector<uint8_t> instance_bytes = bytes(&instance, sizeof(instance));
	Vector<uint8_t> push_bytes = bytes(push, sizeof(push));
	if (instance_bytes.size() != sizeof(instance) || push_bytes.size() != sizeof(push)) {
		return ERR_OUT_OF_MEMORY;
	}
	r_instance = instance_bytes;
	r_implementation = implementation_bytes;
	r_cluster = cluster_bytes;
	r_push = push_bytes;
	return OK;
#endif
}

Error RenderForwardMobile::_plan_native_material_recipe(RID selected_material, RID selected_mesh, uint32_t selected_surface, RD::FramebufferFormatID actual_format, RendererRD::NativeMaterialRecipeRoster &plan, uint32_t limit, uint32_t p_allowed_rejections) {
	using namespace RendererRD;
	auto *storage = MaterialStorage::get_singleton();
	auto *meshes = MeshStorage::get_singleton();
	if (!storage || !meshes || get_singleton() != this) {
		return ERR_UNCONFIGURED;
	}
	Error error = plan._begin(*storage, *meshes, selected_material, selected_mesh, selected_surface, actual_format, limit, p_allowed_rejections);
	if (error != OK) {
		return error;
	}
	auto fail = [&](Error p_err) { const Error returned = plan.release(); return returned == OK ? p_err : returned; };
	MaterialStorage::MaterialData *original = nullptr;
	error = plan._material_data(original);
	if (error != OK) {
		return fail(error);
	}
	if (!original || original->get_native_recipe_backend() != 1) {
		return fail(ERR_UNAVAILABLE);
	}
	auto *material = static_cast<SceneShaderForwardMobile::MaterialData *>(original);
	if (!material->shader_data || material->shader_data->depth_test == SceneShaderForwardMobile::ShaderData::DEPTH_TEST_ENABLED_INVERTED) {
		return fail(ERR_UNAVAILABLE);
	}
	const bool alpha_pass = material->shader_data->uses_alpha_pass();
	const uint32_t alpha_pass_gate_bits = uint32_t(MaterialStorage::ShaderData::MATERIAL_RECIPE_ALPHA) |
			uint32_t(MaterialStorage::ShaderData::MATERIAL_RECIPE_DEPTH_MODE) |
			uint32_t(MaterialStorage::ShaderData::MATERIAL_RECIPE_FRAMEBUFFER_READ);
	if (alpha_pass && (p_allowed_rejections & alpha_pass_gate_bits) != alpha_pass_gate_bits) {
		return fail(ERR_UNAVAILABLE);
	}
	ExternalPacketPipelineRequest request;
	request.backend = ExternalPacketPipelineRequest::Backend::MOBILE;
	request.pass = alpha_pass ? ExternalPacketPass::TRANSPARENT : ExternalPacketPass::OPAQUE;
	request.framebuffer_format = actual_format;
	request.version = SceneShaderForwardMobile::SHADER_VERSION_COLOR_PASS;
	request.view_count = 1;
	SceneShaderForwardMobile::ShaderSpecialization specialization = {};
	specialization.omni_lights = SceneShaderForwardMobile::shader_count_for(0);
	specialization.spot_lights = SceneShaderForwardMobile::shader_count_for(0);
	specialization.area_lights = SceneShaderForwardMobile::shader_count_for(0);
	specialization.reflection_probes = SceneShaderForwardMobile::shader_count_for(0);
	specialization.directional_lights = SceneShaderForwardMobile::shader_count_for(0);
	specialization.decals = false;
	specialization.disable_fog = true;
	specialization.luminance_multiplier = 1.0f;
	request.specialization[0] = specialization.packed_0;
	request.specialization[1] = specialization.packed_1;
	memcpy(&request.specialization[2], &specialization.packed_2, sizeof(request.specialization[2]));
	SceneShaderForwardMobile::ShaderData::NativePipelineValuePlan pipeline;
	error = material->shader_data->get_external_pipeline_value_plan(request, plan.surface.get_primitive(), true, false, plan.material.get_plan().material.snapshot.shader, plan.surface, pipeline, true);
	if (error != OK) {
		return fail(error);
	}
	if (pipeline.input_mask != plan.material.get_input_mask() || pipeline.native_shader != plan.material.get_plan().material.snapshot.shader) {
		return fail(ERR_INVALID_DATA);
	}
	plan.primitive = pipeline.state.primitive;
	plan.raster = pipeline.state.raster;
	plan.multisample = pipeline.state.multisample;
	plan.depth_stencil = pipeline.state.depth_stencil;
	plan.blend = pipeline.state.blend;
	plan.specialization = pipeline.state.specialization;
	Vector<RD::Uniform> base, pass;
	_update_render_base_uniform_set(&error, &base);
	if (error != OK) {
		return fail(error);
	}
	const auto &samplers = storage->samplers_rd_get_default();
	_setup_render_pass_uniform_set(alpha_pass ? RENDER_LIST_ALPHA : RENDER_LIST_OPAQUE, nullptr, false, RID(), samplers, false, 0u, &error, &pass);
	if (error != OK) {
		return fail(error);
	}
	NativeMaterialRecipeRoster::FixedData fixed;
	error = RenderSceneDataRD::build_native_material_fixed_scene_data(fixed.scene, 32u, p_allowed_rejections ? 16u : 32u);
	if (error == OK) {
		error = build_native_material_fixed_pass_data(fixed.instance, fixed.implementation, fixed.cluster, fixed.push);
	}
	if (error == OK && fixed.instance.size() == sizeof(SceneState::InstanceData)) {
		auto *inst_data = reinterpret_cast<SceneState::InstanceData *>(fixed.instance.ptrw());
		const bool compressed = (plan.surface.get_format() & RSE::ARRAY_FLAG_COMPRESS_ATTRIBUTES) != 0;
		inst_data->set_compressed_aabb(compressed ? plan.surface.get_aabb() : AABB(Vector3(0.0, 0.0, 0.0), Vector3(1.0, 1.0, 1.0)));
		inst_data->set_uv_scale(compressed ? plan.surface.get_uv_scale() : Vector4(0.0, 0.0, 0.0, 0.0));
	}
	if (error != OK) {
		return fail(error);
	}
	// Exact finite Instance192 current/reset CPU input. No GPU or mesh-byte
	// qualification is inferred from these bytes or the retained candidate.
	float instance[48] = {};
	instance[0] = instance[5] = instance[10] = 1.0f;
	instance[11] = -2.0f;
	instance[12] = instance[17] = instance[22] = 1.0f;
	instance[24] = instance[29] = instance[34] = 1.0f;
	instance[35] = 2.0f;
	instance[36] = instance[37] = instance[38] = instance[39] = 1.0f;
	if (fixed.current.resize(sizeof(instance)) != OK) {
		return fail(ERR_OUT_OF_MEMORY);
	}
	memcpy(fixed.current.ptrw(), instance, sizeof(instance));
	fixed.previous = fixed.current;
	if (fixed.aux.resize_initialized(32) != OK) {
		return fail(ERR_OUT_OF_MEMORY);
	}
	error = plan._finish(NativeMaterialRecipeRoster::Backend::MOBILE, pipeline.geometry, base, pass, fixed, limit);
	return error == OK ? OK : fail(error);
}

Error RenderForwardMobile::ensure_native_material_recipe_sources_ready() {
	auto *rd = RD::get_singleton();
	auto *storage = RendererRD::MaterialStorage::get_singleton();
	auto *textures = RendererRD::TextureStorage::get_singleton();
	if (!rd || !rd->native_immutable_is_render_thread() || !storage || !textures || get_singleton() != this) {
		return ERR_UNAUTHORIZED;
	}
	if (ltc.lut1_texture.is_null() || ltc.lut2_texture.is_null()) {
		_update_render_base_uniform_set(nullptr, nullptr);
	}
	if (native_qualification_zero_storage_buffer.is_null()) {
		Vector<uint8_t> zero_storage;
		if (zero_storage.resize_initialized(512) != OK) {
			return ERR_OUT_OF_MEMORY;
		}
		native_qualification_zero_storage_buffer = rd->storage_buffer_create(uint32_t(zero_storage.size()), zero_storage);
		if (native_qualification_zero_storage_buffer.is_null()) {
			return ERR_CANT_CREATE;
		}
	}
	if (native_qualification_zero_uniform_buffer.is_null()) {
		const auto *light_storage = RendererRD::LightStorage::get_singleton();
		const uint32_t dir_light_bytes = light_storage ? light_storage->get_directional_light_buffer_size() : 0u;
		const uint32_t ubo_bytes = MAX(dir_light_bytes, 64u);
		Vector<uint8_t> zero_ubo;
		if (zero_ubo.resize_initialized(ubo_bytes) != OK) {
			return ERR_OUT_OF_MEMORY;
		}
		native_qualification_zero_uniform_buffer = rd->uniform_buffer_create(ubo_bytes, zero_ubo);
		if (native_qualification_zero_uniform_buffer.is_null()) {
			return ERR_CANT_CREATE;
		}
	}
	if (scene_state.instance_buffer[RENDER_LIST_OPAQUE]._get_if_ready(0u).is_null()) {
		if (scene_state.instance_buffer[RENDER_LIST_OPAQUE].get_size(0u) == 0u) {
			scene_state.instance_buffer[RENDER_LIST_OPAQUE].set_storage_size(0u, INSTANCE_DATA_BUFFER_MIN_SIZE * sizeof(SceneState::InstanceData));
		}
		scene_state.instance_buffer[RENDER_LIST_OPAQUE].prepare_for_upload();
	}
	if (scene_state.instance_buffer[RENDER_LIST_ALPHA]._get_if_ready(0u).is_null()) {
		if (scene_state.instance_buffer[RENDER_LIST_ALPHA].get_size(0u) == 0u) {
			scene_state.instance_buffer[RENDER_LIST_ALPHA].set_storage_size(0u, INSTANCE_DATA_BUFFER_MIN_SIZE * sizeof(SceneState::InstanceData));
		}
		scene_state.instance_buffer[RENDER_LIST_ALPHA].prepare_for_upload();
	}
	if (scene_state.uniform_buffers._get_if_ready(0u).is_null()) {
		if (scene_state.uniform_buffers.get_size(0u) == 0u) {
			RenderSceneDataRD tmp_scene_data;
			scene_state.uniform_buffers.set_uniform_size(0u, tmp_scene_data.get_uniform_buffer_size_bytes());
		}
		scene_state.uniform_buffers.prepare_for_upload();
	}
	Error error = OK;
	Vector<RD::Uniform> base, pass, alpha_pass;
	_update_render_base_uniform_set(&error, &base);
	if (error != OK) {
		return error;
	}
	const auto &samplers = storage->samplers_rd_get_default();
	_setup_render_pass_uniform_set(RENDER_LIST_OPAQUE, nullptr, false, RID(), samplers, false, 0u, &error, &pass);
	if (error != OK) {
		return error;
	}
	_setup_render_pass_uniform_set(RENDER_LIST_ALPHA, nullptr, false, RID(), samplers, false, 0u, &error, &alpha_pass);
	if (error != OK) {
		return error;
	}
	for (const RD::Uniform &u : base) {
		for (uint32_t i = 0; i < u.get_id_count(); ++i) {
			const Error settled = rd->_native_settle_transfer_worker(u.get_id(i));
			if (settled != OK) {
				return settled;
			}
		}
	}
	for (const RD::Uniform &u : pass) {
		for (uint32_t i = 0; i < u.get_id_count(); ++i) {
			const Error settled = rd->_native_settle_transfer_worker(u.get_id(i));
			if (settled != OK) {
				return settled;
			}
		}
	}
	for (const RD::Uniform &u : alpha_pass) {
		for (uint32_t i = 0; i < u.get_id_count(); ++i) {
			const Error settled = rd->_native_settle_transfer_worker(u.get_id(i));
			if (settled != OK) {
				return settled;
			}
		}
	}
	return OK;
}

Error RenderForwardMobile::warm_native_material_instance192_shader(RID p_material, RSE::PrimitiveType p_primitive, uint32_t p_allowed_rejections) {
	auto *rd = RD::get_singleton();
	auto *storage = RendererRD::MaterialStorage::get_singleton();
	if (!rd || !rd->native_immutable_is_render_thread() || !storage || get_singleton() != this) {
		return ERR_UNAUTHORIZED;
	}
	const Error prep_err = storage->material_prepare_native_qualification(p_material);
	if (prep_err != OK) {
		return prep_err;
	}
	RendererRD::MaterialStorage::MaterialData *raw = storage->material_get_data(p_material, RendererRD::MaterialStorage::SHADER_TYPE_3D);
	if (!raw || raw->get_native_recipe_backend() != 1) {
		return ERR_UNAVAILABLE;
	}
	auto *material = static_cast<SceneShaderForwardMobile::MaterialData *>(raw);
	if (!material->shader_data || !material->shader_data->instance192_shader_supported() || material->shader_data->depth_test == SceneShaderForwardMobile::ShaderData::DEPTH_TEST_ENABLED_INVERTED) {
		return ERR_UNAVAILABLE;
	}
	RendererRD::MaterialStorage::ShaderData::NativeInstance192ShaderFeatures features;
	const Error classified = material->shader_data->get_native_instance192_shader_features(features);
	if (classified != OK || !features.zero_displacement || (features.material_recipe_rejections & ~p_allowed_rejections) != 0 || material->shader_data->depth_test == SceneShaderForwardMobile::ShaderData::DEPTH_TEST_ENABLED_INVERTED) {
		return classified == OK ? ERR_UNAVAILABLE : classified;
	}
	RID native_shader;
	uint64_t input_mask = 0;
	Error ready = material->shader_data->get_native_recipe_shader_variant_if_ready(native_shader, input_mask);
	if (ready == ERR_UNAVAILABLE || ready == ERR_BUSY) {
		const RID variant = material->shader_data->warm_native_recipe_shader_variant();
		if (variant.is_valid() && material->shader_data->get_native_recipe_shader_variant_if_ready(native_shader, input_mask) == ERR_BUSY) {
			material->shader_data->is_valid();
		}
		ready = material->shader_data->get_native_recipe_shader_variant_if_ready(native_shader, input_mask);
	}
	if (ready == OK) {
		const Error settled = storage->material_settle_native_uploads(p_material);
		if (settled != OK) {
			return settled;
		}
	}
	return ready;
}

Error RenderForwardMobile::plan_native_material_recipe(RID p_material, RID p_mesh, uint32_t p_surface, RD::FramebufferFormatID p_actual_format, RendererRD::NativeMaterialRecipeRoster &r_plan, uint32_t p_limit, uint32_t p_allowed_rejections) {
	return _plan_native_material_recipe(p_material, p_mesh, p_surface, p_actual_format, r_plan, p_limit, p_allowed_rejections);
}

Error RenderForwardMobile::warm_external_particle_render_pipeline(RID p_material, RID p_mesh, uint32_t p_surface, RendererRD::ExternalOutputConfig::Profile p_profile, uint32_t p_pass_mask) {
	auto *rd = RD::get_singleton();
	auto *material_storage = RendererRD::MaterialStorage::get_singleton();
	auto *mesh_storage = RendererRD::MeshStorage::get_singleton();
	if (!rd || !rd->native_immutable_is_render_thread() || !material_storage || !mesh_storage || get_singleton() != this) {
		return ERR_UNAUTHORIZED;
	}
	if (rd->draw_list.active || rd->compute_list.active || rd->raytracing_list.active) {
		return ERR_BUSY;
	}
	const bool instance64 = p_profile == RendererRD::ExternalOutputConfig::INSTANCE_64;
	const bool instance192 = RendererRD::ExternalOutputConfig::is_instance_profile(p_profile);
	const bool indexed144 = p_profile == RendererRD::ExternalOutputConfig::INDEXED_144;
	if ((!instance192 && !indexed144) || p_material.is_null() || p_pass_mask == 0 ||
			(p_pass_mask & ~uint32_t(RendererRD::ExternalOutputConfig::PASS_KNOWN_MASK)) != 0) {
		return ERR_INVALID_PARAMETER;
	}
	if (!material_storage->owns_material(p_material)) {
		return ERR_INVALID_PARAMETER;
	}
	RendererRD::MaterialStorage::MaterialData *raw = material_storage->material_get_data(p_material, RendererRD::MaterialStorage::SHADER_TYPE_3D);
	if (!raw || raw->get_native_recipe_backend() != 1) {
		return ERR_UNAVAILABLE;
	}
	auto *material = static_cast<SceneShaderForwardMobile::MaterialData *>(raw);
	SceneShaderForwardMobile::ShaderData *shader_data = material->shader_data;
	if (!shader_data || !shader_data->version.is_valid() || shader_data->uses_point_size || shader_data->uses_particle_trails) {
		return ERR_UNAVAILABLE;
	}
	if (instance192 && !shader_data->instance192_shader_supported()) {
		return ERR_UNAVAILABLE;
	}

	void *mesh_surface = nullptr;
	RSE::PrimitiveType primitive = RSE::PRIMITIVE_TRIANGLES;
	if (instance192) {
		if (p_mesh.is_null() || !mesh_storage->owns_mesh(p_mesh)) {
			return ERR_INVALID_PARAMETER;
		}
		const int surface_count = mesh_storage->mesh_get_surface_count(p_mesh);
		if (surface_count <= 0 || p_surface >= uint32_t(surface_count)) {
			return ERR_INVALID_PARAMETER;
		}
		mesh_surface = mesh_storage->mesh_get_surface(p_mesh, p_surface);
		if (!mesh_surface) {
			return ERR_INVALID_PARAMETER;
		}
		primitive = mesh_storage->mesh_surface_get_primitive(mesh_surface);
		if (primitive >= RSE::PRIMITIVE_MAX) {
			return ERR_INVALID_PARAMETER;
		}
	}

	const bool transparent = shader_data->uses_alpha_pass();
	auto warm_single_pass = [&](SceneShaderForwardMobile::ShaderVersion p_version, RendererRD::ExternalPacketPass p_pass, RD::FramebufferFormatID p_fb_format, uint32_t p_subpass, bool p_reverse_cull, bool p_half_res_add_zero_alpha = false) -> Error {
		if (p_fb_format == RD::INVALID_FORMAT_ID) {
			return ERR_UNAVAILABLE;
		}
		RID native_shader;
		uint64_t input_mask = 0;
		Error ready = shader_data->get_native_shader_if_ready(p_version, true, indexed144, instance192, native_shader, input_mask);
		if (ready == ERR_UNAVAILABLE || ready == ERR_BUSY) {
			const RID variant = shader_data->get_shader_variant(p_version, true, indexed144, instance192);
			if (variant.is_valid()) {
				ready = shader_data->get_native_shader_if_ready(p_version, true, indexed144, instance192, native_shader, input_mask);
				if (ready == ERR_BUSY) {
					shader_data->is_valid();
					ready = shader_data->get_native_shader_if_ready(p_version, true, indexed144, instance192, native_shader, input_mask);
				}
			}
		}
		if (ready != OK || native_shader.is_null()) {
			return ready == OK ? ERR_UNAVAILABLE : ready;
		}

		RD::VertexFormatID vertex_format_id = 0;
		if (instance192) {
			vertex_format_id = mesh_storage->mesh_surface_get_vertex_format(mesh_surface, input_mask, false, false, false);
		} else {
			vertex_format_id = RendererRD::MeshStorage::mesh_surface_get_external_vertex_format(input_mask, false);
		}
		if (vertex_format_id == 0 || vertex_format_id == RD::INVALID_FORMAT_ID) {
			return ERR_UNAVAILABLE;
		}

		RendererRD::ExternalPacketPipelineRequest request;
		request.backend = RendererRD::ExternalPacketPipelineRequest::Backend::MOBILE;
		request.pass = p_pass;
		request.framebuffer_format = p_fb_format;
		request.subpass = p_subpass;
		request.version = uint32_t(p_version);
		request.color_flags = SceneShaderForwardMobile::EXTERNAL_COLOR_FLAG_UBERSHADER;
		if (p_half_res_add_zero_alpha && shader_data->blend_mode == SceneShaderForwardMobile::ShaderData::BLEND_MODE_ADD) {
			request.color_flags |= SceneShaderForwardMobile::EXTERNAL_COLOR_FLAG_HALF_RES_ADD_ZERO_ALPHA;
		}
		request.view_count = 1;
		request.wireframe = false;
		request.reverse_cull = p_reverse_cull;
		request.double_sided_shadow = (p_pass == RendererRD::ExternalPacketPass::SHADOW) && (shader_data->cull_mode == RSE::CULL_MODE_DISABLED);
		request.specialization[0] = 0;
		request.specialization[1] = 0;
		request.specialization[2] = 0;

		SceneShaderForwardMobile::ShaderData::PipelineKey key = {};
		const Error keyed = shader_data->get_external_pipeline_key(request, primitive, instance192, indexed144, transparent, key, instance64);
		if (keyed != OK) {
			return keyed;
		}
		if (key.instance192 && key.cull_mode > RD::POLYGON_CULL_BACK) {
			return ERR_INVALID_PARAMETER;
		}
		key.vertex_format_id = vertex_format_id;

		ExternalPipelineWarmKey warm_key;
		warm_key.shader_rid = native_shader;
		warm_key.vertex_format_id = key.vertex_format_id;
		warm_key.fb_format = key.framebuffer_format_id;
		warm_key.subpass = key.render_pass;
		warm_key.cull_mode = key.cull_mode;
		warm_key.primitive = key.primitive_type;
		warm_key.pass = request.pass;
		warm_key.half_res_add_zero_alpha = key.half_res_add_zero_alpha;
		warm_key.instance64 = key.instance64;
		if (warmed_external_pipelines.has(warm_key)) {
			return OK;
		}

		const RD::TextureSamples samples = rd->framebuffer_format_get_texture_samples(key.framebuffer_format_id, 0);
		const SceneShaderForwardMobile::ShaderData::NativePipelineValueState state =
				shader_data->_build_native_pipeline_value_state(key, samples, scene_shader.emulate_point_size, false);
		const RID tmp_pipeline = rd->render_pipeline_create(
				native_shader,
				key.framebuffer_format_id,
				key.vertex_format_id,
				state.primitive,
				state.raster,
				state.multisample,
				state.depth_stencil,
				state.blend,
				0,
				key.render_pass,
				state.specialization);
		if (tmp_pipeline.is_null()) {
			return ERR_CANT_CREATE;
		}
		rd->free_rid(tmp_pipeline);
		if (warmed_external_pipelines.size() >= MAX_EXTERNAL_PIPELINE_WARM_CACHE) {
			warmed_external_pipelines.clear();
		}
		warmed_external_pipelines.insert(warm_key);
		return OK;
	};

	if (RendererRD::ParticlesMeshLightSortRD *mls = get_particles_mesh_light_sort_rd()) {
		(void)mls->ensure_light_gpu_bridge(rd);
	}
	if (RendererRD::TextureStorage *ts = RendererRD::TextureStorage::get_singleton()) {
		if (RendererRD::ParticlesDecalBridgeRD *decal_bridge = ts->get_decal_bridge_rd()) {
			(void)decal_bridge->ensure_decal_gpu_bridge(rd);
		}
	}
	if (RendererRD::ParticlesCollisionSceneRD *collision_scene = get_particles_collision_scene_rd()) {
		(void)collision_scene->warm_standalone_copy_pipelines();
	}
	if (!external_depth_copy_pso_warmed) {
		if (RendererRD::CopyEffects *copy_fx = RendererRD::CopyEffects::get_singleton()) {
			copy_fx->warm_particle_depth_copy_pipeline();
		}
		external_depth_copy_pso_warmed = true;
	}
	// Do NOT permanently latch global_surface_data.{screen,depth}_texture_used or
	// global_pipeline_data_required.use_separate_post_pass during prewarm: _render_scene
	// queries visible external particle framebuffer reads per-frame, avoiding permanent
	// subpass-merge disablement on prewarm-only or zero-VFX worlds.

	const uint32_t effective_pass_mask = transparent
			? (p_pass_mask & ~uint32_t(RendererRD::ExternalOutputConfig::PASS_OPAQUE))
			: p_pass_mask;
	const uint32_t color_pass_bit = transparent
			? uint32_t(RendererRD::ExternalOutputConfig::PASS_TRANSPARENT)
			: uint32_t(RendererRD::ExternalOutputConfig::PASS_OPAQUE);
	Error first_error = OK;
	if (effective_pass_mask & color_pass_bit) {
		RD::FramebufferFormatID color_fb_format = transparent ? last_external_transparent_fb_format : last_external_opaque_fb_format;
		uint32_t color_subpass = transparent ? last_external_transparent_subpass : 0u;
		SceneShaderForwardMobile::ShaderVersion color_version = SceneShaderForwardMobile::SHADER_VERSION_COLOR_PASS;
		if (color_fb_format == RD::INVALID_FORMAT_ID) {
			const bool buffers_can_be_storage = _render_buffers_can_be_storage();
			const bool use_vrs = global_pipeline_data_required.use_vrs;
			const bool use_post_pass = !global_pipeline_data_required.use_separate_post_pass;
			const bool use_hdr = global_pipeline_data_required.use_hdr_render_target;
			const bool resolve_target = RD::TextureSamples(global_pipeline_data_required.texture_samples) > RD::TEXTURE_SAMPLES_1;
			const bool supports_packed_hdr = RD::get_singleton()->texture_is_format_supported_for_usage(
					RD::DATA_FORMAT_B10G11R11_UFLOAT_PACK32,
					RenderSceneBuffersRD::get_color_usage_bits(resolve_target, false, buffers_can_be_storage));
			const RD::DataFormat buffers_color_format = _select_external_warmup_color_format(use_hdr, supports_packed_hdr, _render_buffers_get_preferred_color_format());
			color_fb_format = _get_color_framebuffer_format_for_pipeline(
					buffers_color_format,
					buffers_can_be_storage,
					RD::TextureSamples(global_pipeline_data_required.texture_samples),
					RD::TextureSamples(global_pipeline_data_required.target_samples),
					use_vrs,
					use_post_pass,
					use_hdr,
					1);
			color_subpass = 0u;
		} else if (!transparent && last_external_opaque_defer_fog) {
			color_version = SceneShaderForwardMobile::SHADER_VERSION_COLOR_FOG_MASK;
		}
		const RendererRD::ExternalPacketPass color_pass = transparent
				? RendererRD::ExternalPacketPass::TRANSPARENT
				: RendererRD::ExternalPacketPass::OPAQUE;
		first_error = warm_single_pass(color_version, color_pass, color_fb_format, color_subpass, false);
		if (!transparent) {
			// Also warm SHADER_VERSION_COLOR_PASS (1 color attachment, output_mask=1) against
			// the non-merged opaque framebuffer format (use_post_pass=false, subpass=0) used
			// when a depth_texture/screen_texture VFX disables merge_transparent_pass mid-run.
			// Never cross-pair COLOR_FOG_MASK (output_mask=3, 2 attachments) with a 1-attachment
			// FB or COLOR_PASS with a 2-attachment MobileFog FB.
			const bool buffers_can_be_storage = _render_buffers_can_be_storage();
			const bool use_vrs = global_pipeline_data_required.use_vrs;
			const bool use_hdr = global_pipeline_data_required.use_hdr_render_target;
			const bool resolve_target = RD::TextureSamples(global_pipeline_data_required.texture_samples) > RD::TEXTURE_SAMPLES_1;
			const bool supports_packed_hdr = RD::get_singleton()->texture_is_format_supported_for_usage(
					RD::DATA_FORMAT_B10G11R11_UFLOAT_PACK32,
					RenderSceneBuffersRD::get_color_usage_bits(resolve_target, false, buffers_can_be_storage));
			const RD::DataFormat buffers_color_format = _select_external_warmup_color_format(use_hdr, supports_packed_hdr, _render_buffers_get_preferred_color_format());
			const RD::FramebufferFormatID unmerged_fb_format = _get_color_framebuffer_format_for_pipeline(
					buffers_color_format,
					buffers_can_be_storage,
					RD::TextureSamples(global_pipeline_data_required.texture_samples),
					RD::TextureSamples(global_pipeline_data_required.target_samples),
					use_vrs,
					false,
					use_hdr,
					1);
			if (unmerged_fb_format != RD::INVALID_FORMAT_ID &&
					(color_version != SceneShaderForwardMobile::SHADER_VERSION_COLOR_PASS ||
							unmerged_fb_format != color_fb_format)) {
				(void)warm_single_pass(SceneShaderForwardMobile::SHADER_VERSION_COLOR_PASS, color_pass, unmerged_fb_format, 0u, false);
			}
		}
		if (transparent) {
			// Also warm the non-merged transparent framebuffer format (use_post_pass=false, subpass=0)
			// used when refraction/screen_texture or depth_texture disables merge_transparent_pass.
			const bool buffers_can_be_storage = _render_buffers_can_be_storage();
			const bool use_vrs = global_pipeline_data_required.use_vrs;
			const bool use_hdr = global_pipeline_data_required.use_hdr_render_target;
			const bool resolve_target = RD::TextureSamples(global_pipeline_data_required.texture_samples) > RD::TEXTURE_SAMPLES_1;
			const bool supports_packed_hdr = RD::get_singleton()->texture_is_format_supported_for_usage(
					RD::DATA_FORMAT_B10G11R11_UFLOAT_PACK32,
					RenderSceneBuffersRD::get_color_usage_bits(resolve_target, false, buffers_can_be_storage));
			const RD::DataFormat buffers_color_format = _select_external_warmup_color_format(use_hdr, supports_packed_hdr, _render_buffers_get_preferred_color_format());
			const RD::FramebufferFormatID unmerged_fb_format = _get_color_framebuffer_format_for_pipeline(
					buffers_color_format,
					buffers_can_be_storage,
					RD::TextureSamples(global_pipeline_data_required.texture_samples),
					RD::TextureSamples(global_pipeline_data_required.target_samples),
					use_vrs,
					false,
					use_hdr,
					1);
			if (unmerged_fb_format != RD::INVALID_FORMAT_ID &&
					(unmerged_fb_format != color_fb_format || color_subpass != 0u)) {
				(void)warm_single_pass(SceneShaderForwardMobile::SHADER_VERSION_COLOR_PASS, color_pass, unmerged_fb_format, 0u, false);
			}
			// Warm the 1-sample RGBA16F + depth half-res alpha framebuffer format & CopyEffects
			// pipelines for eligible volumetric transparent shaders so first half-res offload
			// never triggers a 65-68ms mid-run Metal PSO compile hitch.
			const int bm = shader_data->blend_mode;
			const bool half_res_eligible = !shader_data->uses_screen_texture &&
					shader_data->depth_draw != SceneShaderForwardMobile::ShaderData::DEPTH_DRAW_ALWAYS &&
					!shader_data->stencil_enabled &&
					(bm == SceneShaderForwardMobile::ShaderData::BLEND_MODE_MIX ||
							bm == SceneShaderForwardMobile::ShaderData::BLEND_MODE_PREMULTIPLIED_ALPHA ||
							bm == SceneShaderForwardMobile::ShaderData::BLEND_MODE_ADD);
			if (half_res_eligible) {
				const uint32_t half_depth_usage = RD::TEXTURE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT;
				const RD::DataFormat half_depth_fmt = rd->texture_is_format_supported_for_usage(RD::DATA_FORMAT_D32_SFLOAT, half_depth_usage)
						? RD::DATA_FORMAT_D32_SFLOAT
						: RenderSceneBuffersRD::get_depth_format(false, false, false);
				if (RendererRD::CopyEffects *copy_fx = RendererRD::CopyEffects::get_singleton()) {
					const RD::FramebufferFormatID composite_target_fb =
							(unmerged_fb_format != RD::INVALID_FORMAT_ID) ? unmerged_fb_format : color_fb_format;
					copy_fx->warm_half_res_alpha_pipelines(composite_target_fb, half_depth_fmt);
					if (color_subpass == 0u && color_fb_format != RD::INVALID_FORMAT_ID && color_fb_format != composite_target_fb) {
						copy_fx->warm_half_res_alpha_pipelines(color_fb_format, RD::DATA_FORMAT_MAX);
					}
					// Also warm the 1-attachment color-only framebuffer format used by
					// flush_standalone_half_res_composite() when non-MSAA && view_count == 1
					// (single color attachment, TEXTURE_SAMPLES_1, no depth attachment).
					const uint32_t color_only_usage = RenderSceneBuffersRD::get_color_usage_bits(false, false, buffers_can_be_storage);
					auto warm_color_only_composite = [&](RD::DataFormat p_color_fmt) {
						Vector<RD::AttachmentFormat> color_only_attachments;
						RD::AttachmentFormat color_only_att;
						color_only_att.format = p_color_fmt;
						color_only_att.samples = RD::TEXTURE_SAMPLES_1;
						color_only_att.usage_flags = color_only_usage;
						color_only_attachments.push_back(color_only_att);
						const RD::FramebufferFormatID color_only_fb_format = rd->framebuffer_format_create(color_only_attachments);
						if (color_only_fb_format != RD::INVALID_FORMAT_ID && color_only_fb_format != composite_target_fb) {
							copy_effects->warm_half_res_alpha_pipelines(color_only_fb_format, RD::DATA_FORMAT_MAX);
						}
					};
					warm_color_only_composite(buffers_color_format);
					if (!buffers_can_be_storage &&
							buffers_color_format != RD::DATA_FORMAT_B10G11R11_UFLOAT_PACK32 &&
							rd->texture_is_format_supported_for_usage(RD::DATA_FORMAT_B10G11R11_UFLOAT_PACK32, color_only_usage)) {
						warm_color_only_composite(RD::DATA_FORMAT_B10G11R11_UFLOAT_PACK32);
					}
				}
				Vector<RD::AttachmentFormat> half_attachments;
				RD::AttachmentFormat half_color;
				half_color.format = RD::DATA_FORMAT_R16G16B16A16_SFLOAT;
				half_color.samples = RD::TEXTURE_SAMPLES_1;
				half_color.usage_flags = RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT;
				half_attachments.push_back(half_color);
				RD::AttachmentFormat half_depth;
				half_depth.format = half_depth_fmt;
				half_depth.samples = RD::TEXTURE_SAMPLES_1;
				half_depth.usage_flags = half_depth_usage;
				half_attachments.push_back(half_depth);
				const RD::FramebufferFormatID half_res_fb_format = rd->framebuffer_format_create(half_attachments);
				if (half_res_fb_format != RD::INVALID_FORMAT_ID) {
					(void)warm_single_pass(SceneShaderForwardMobile::SHADER_VERSION_COLOR_PASS, color_pass, half_res_fb_format, 0u, false, true);
				}
			}
		}
	}

	const bool can_warm_shadow = !shader_data->shadows_disabled &&
			(!transparent || shader_data->uses_depth_in_alpha_pass()) &&
			shader_data->casts_shadows();
	if (can_warm_shadow && (effective_pass_mask & uint32_t(RendererRD::ExternalOutputConfig::PASS_SHADOW))) {
		RD::FramebufferFormatID shadow_fb_format = last_external_shadow_fb_format;
		if (shadow_fb_format == RD::INVALID_FORMAT_ID) {
			if (RendererRD::LightStorage *ls = RendererRD::LightStorage::get_singleton()) {
				const RID dir_fb = ls->direction_shadow_get_fb();
				if (dir_fb.is_valid()) {
					shadow_fb_format = rd->framebuffer_get_format(dir_fb);
				}
			}
		}
		if (shadow_fb_format == RD::INVALID_FORMAT_ID &&
				(global_pipeline_data_required.use_16_bit_shadows || global_pipeline_data_required.use_32_bit_shadows)) {
			const bool use_16_bits = global_pipeline_data_required.use_16_bit_shadows && !global_pipeline_data_required.use_32_bit_shadows;
			shadow_fb_format = _get_shadow_atlas_framebuffer_format_for_pipeline(use_16_bits);
		}
		if (shadow_fb_format != RD::INVALID_FORMAT_ID) {
			const Error shadow_err = warm_single_pass(
					SceneShaderForwardMobile::SHADER_VERSION_SHADOW_PASS,
					RendererRD::ExternalPacketPass::SHADOW,
					shadow_fb_format,
					0u,
					true);
			if (first_error == OK && shadow_err != OK) {
				first_error = shadow_err;
			}
		}
	}

	return first_error;
}

Error RenderForwardMobile::kick_external_particle_render_pipeline_shaders(RID p_material, RID p_mesh, uint32_t p_surface, RendererRD::ExternalOutputConfig::Profile p_profile, uint32_t p_pass_mask) {
	auto *rd = RD::get_singleton();
	auto *material_storage = RendererRD::MaterialStorage::get_singleton();
	auto *mesh_storage = RendererRD::MeshStorage::get_singleton();
	if (!rd || !rd->native_immutable_is_render_thread() || !material_storage || !mesh_storage || get_singleton() != this) {
		return ERR_UNAUTHORIZED;
	}
	const bool instance192 = RendererRD::ExternalOutputConfig::is_instance_profile(p_profile);
	const bool indexed144 = p_profile == RendererRD::ExternalOutputConfig::INDEXED_144;
	if ((!instance192 && !indexed144) || p_material.is_null() || p_pass_mask == 0 ||
			(p_pass_mask & ~uint32_t(RendererRD::ExternalOutputConfig::PASS_KNOWN_MASK)) != 0) {
		return ERR_INVALID_PARAMETER;
	}
	if (!material_storage->owns_material(p_material)) {
		return ERR_INVALID_PARAMETER;
	}
	RendererRD::MaterialStorage::MaterialData *raw = material_storage->material_get_data(p_material, RendererRD::MaterialStorage::SHADER_TYPE_3D);
	if (!raw || raw->get_native_recipe_backend() != 1) {
		return ERR_UNAVAILABLE;
	}
	auto *material = static_cast<SceneShaderForwardMobile::MaterialData *>(raw);
	SceneShaderForwardMobile::ShaderData *shader_data = material->shader_data;
	if (!shader_data || !shader_data->version.is_valid() || shader_data->uses_point_size || shader_data->uses_particle_trails) {
		return ERR_UNAVAILABLE;
	}
	if (instance192 && !shader_data->instance192_shader_supported()) {
		return ERR_UNAVAILABLE;
	}
	if (instance192) {
		if (p_mesh.is_null() || !mesh_storage->owns_mesh(p_mesh)) {
			return ERR_INVALID_PARAMETER;
		}
		const int surface_count = mesh_storage->mesh_get_surface_count(p_mesh);
		if (surface_count <= 0 || p_surface >= uint32_t(surface_count) || !mesh_storage->mesh_get_surface(p_mesh, p_surface)) {
			return ERR_INVALID_PARAMETER;
		}
	}
	const bool transparent = shader_data->uses_alpha_pass();
	const uint32_t effective_pass_mask = transparent
			? (p_pass_mask & ~uint32_t(RendererRD::ExternalOutputConfig::PASS_OPAQUE))
			: p_pass_mask;
	const uint32_t color_pass_bit = transparent
			? uint32_t(RendererRD::ExternalOutputConfig::PASS_TRANSPARENT)
			: uint32_t(RendererRD::ExternalOutputConfig::PASS_OPAQUE);
	auto kick_version = [&](SceneShaderForwardMobile::ShaderVersion p_version) {
		RID native_shader;
		uint64_t input_mask = 0;
		const Error ready = shader_data->get_native_shader_if_ready(p_version, true, indexed144, instance192, native_shader, input_mask);
		if (ready == ERR_UNAVAILABLE || ready == ERR_BUSY) {
			shader_data->kick_shader_variant(p_version, true, indexed144, instance192);
		}
	};
	if (effective_pass_mask & color_pass_bit) {
		SceneShaderForwardMobile::ShaderVersion color_version = SceneShaderForwardMobile::SHADER_VERSION_COLOR_PASS;
		if (!transparent && last_external_opaque_fb_format != RD::INVALID_FORMAT_ID && last_external_opaque_defer_fog) {
			color_version = SceneShaderForwardMobile::SHADER_VERSION_COLOR_FOG_MASK;
		}
		kick_version(color_version);
		if (!transparent) {
			const SceneShaderForwardMobile::ShaderVersion alt_opaque_version =
					(color_version == SceneShaderForwardMobile::SHADER_VERSION_COLOR_FOG_MASK)
					? SceneShaderForwardMobile::SHADER_VERSION_COLOR_PASS
					: SceneShaderForwardMobile::SHADER_VERSION_COLOR_FOG_MASK;
			kick_version(alt_opaque_version);
		}
		if (transparent && color_version != SceneShaderForwardMobile::SHADER_VERSION_COLOR_PASS) {
			kick_version(SceneShaderForwardMobile::SHADER_VERSION_COLOR_PASS);
		}
	}
	const bool can_warm_shadow = !shader_data->shadows_disabled &&
			(!transparent || shader_data->uses_depth_in_alpha_pass()) &&
			shader_data->casts_shadows();
	if (can_warm_shadow && (effective_pass_mask & uint32_t(RendererRD::ExternalOutputConfig::PASS_SHADOW))) {
		kick_version(SceneShaderForwardMobile::SHADER_VERSION_SHADOW_PASS);
	}
	return OK;
}

RendererRD::ParticlesMeshLightSortRD *RenderForwardMobile::get_particles_mesh_light_sort_rd() const {
	RendererRD::ParticlesStorage *ps = RendererRD::ParticlesStorage::get_singleton();
	return ps ? ps->get_mesh_light_sort_rd() : nullptr;
}

RendererRD::ParticlesCollisionSceneRD *RenderForwardMobile::get_particles_collision_scene_rd() const {
	RendererRD::ParticlesStorage *ps = RendererRD::ParticlesStorage::get_singleton();
	return ps ? ps->get_collision_scene_rd() : nullptr;
}

bool RenderForwardMobile::_is_half_res_alpha_surface(const GeometryInstanceSurfaceDataCache *p_el) {
	if (!p_el || p_el->external_surface_index == UINT32_MAX || !p_el->owner || p_el->owner->force_alpha > 0.55f) {
		return false;
	}
	if (!p_el->shader || p_el->shader->uses_screen_texture) {
		return false;
	}
	if (p_el->shader->depth_draw == SceneShaderForwardMobile::ShaderData::DEPTH_DRAW_ALWAYS || p_el->shader->stencil_enabled) {
		return false;
	}
	const int bm = p_el->shader->blend_mode;
	return bm == SceneShaderForwardMobile::ShaderData::BLEND_MODE_MIX ||
			bm == SceneShaderForwardMobile::ShaderData::BLEND_MODE_PREMULTIPLIED_ALPHA ||
			bm == SceneShaderForwardMobile::ShaderData::BLEND_MODE_ADD;
}

void RenderForwardMobile::plan_order_preserving_alpha_runs(const uint8_t *p_half_flags, uint32_t p_count, uint32_t p_max_half_res_passes, LocalVector<AlphaDrawRun> &r_runs) {
	r_runs.clear();
	if (!p_half_flags || p_count == 0) {
		return;
	}

	// Step 1: Coalesce contiguous runs strictly preserving the sorted element order.
	for (uint32_t i = 0; i < p_count; ++i) {
		const bool want_half = (p_max_half_res_passes > 0u) && (p_half_flags[i] != 0u);
		if (!r_runs.is_empty() && r_runs[r_runs.size() - 1].use_half_res == want_half) {
			r_runs[r_runs.size() - 1].count += 1u;
		} else {
			AlphaDrawRun run;
			run.start = i;
			run.count = 1u;
			run.use_half_res = want_half;
			r_runs.push_back(run);
		}
	}

	// Step 2: Enforce bounded half-res pass count by demoting the smallest half-res runs to
	// full-res and coalescing adjacent full-res runs (zero element reordering).
	auto count_half_runs = [&]() -> uint32_t {
		uint32_t c = 0u;
		for (uint32_t r = 0; r < r_runs.size(); ++r) {
			if (r_runs[r].use_half_res) {
				++c;
			}
		}
		return c;
	};

	while (count_half_runs() > p_max_half_res_passes) {
		uint32_t victim = UINT32_MAX;
		for (uint32_t r = 0; r < r_runs.size(); ++r) {
			if (!r_runs[r].use_half_res) {
				continue;
			}
			if (victim == UINT32_MAX || r_runs[r].count < r_runs[victim].count) {
				victim = r;
			}
		}
		if (victim == UINT32_MAX) {
			break;
		}
		r_runs[victim].use_half_res = false;

		uint32_t write = 0u;
		for (uint32_t r = 0; r < r_runs.size(); ++r) {
			if (write > 0u && r_runs[write - 1u].use_half_res == r_runs[r].use_half_res) {
				r_runs[write - 1u].count += r_runs[r].count;
			} else {
				r_runs[write++] = r_runs[r];
			}
		}
		r_runs.resize(write);
	}
}

RD::DataFormat RenderForwardMobile::_select_external_warmup_color_format(bool p_use_hdr, bool p_supports_packed_hdr, RD::DataFormat p_preferred_format) {
	// Match RenderSceneBuffersRD::configure(): non-transparent Mobile 3D viewports use
	// 32-bit packed float HDR (B10G11R11_UFLOAT_PACK32) whenever supported, even when
	// hdr_2d / scene_hdr is enabled; only fall back to R16G16B16A16_SFLOAT or the
	// preferred format when packed HDR is unsupported.
	if (p_supports_packed_hdr) {
		return RD::DATA_FORMAT_B10G11R11_UFLOAT_PACK32;
	}
	return p_use_hdr ? RD::DATA_FORMAT_R16G16B16A16_SFLOAT : p_preferred_format;
}

bool RenderForwardMobile::_is_auxiliary_warmup_viewport_size(const Size2i &p_internal_size) {
	return p_internal_size.x <= 64 && p_internal_size.y <= 64;
}
