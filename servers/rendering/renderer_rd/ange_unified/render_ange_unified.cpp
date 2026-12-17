/**************************************************************************/
/*  render_ange_unified.cpp                                               */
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

#include "render_ange_unified.h"
#include "water_absorption_lut.h"

#include "core/config/project_settings.h"
#include "core/object/callable_mp.h"
#include "core/os/os.h"
#include "servers/rendering/renderer_rd/forward_mobile/flora_tile_vis.h"
#include "servers/rendering/renderer_rd/framebuffer_cache_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/light_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/mesh_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/particles_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/texture_storage.h"
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"
#include "servers/rendering/rendering_device.h"
#include "servers/rendering/rendering_server_default.h"
#include "servers/rendering/storage/ltc_lut.gen.h"
#include "servers/rendering/storage/utilities.h"

#include <algorithm>

#include "modules/modules_enabled.gen.h" // IWYU pragma: keep
#ifdef MODULE_TEXTURE_STREAMING_ENABLED
#include "modules/texture_streaming/texture_streaming.h"
#endif

#define PRELOAD_PIPELINES_ON_SURFACE_CACHE_CONSTRUCTION 1

using namespace RendererSceneRenderImplementation;

RendererRD::ForwardID RenderAngeUnified::ForwardIDStorageUnified::allocate_forward_id(RendererRD::ForwardIDType p_type) {
	int32_t index = -1;
	for (uint32_t i = 0; i < forward_id_allocators[p_type].allocations.size(); i++) {
		if (!forward_id_allocators[p_type].allocations[i]) {
			index = i;
			break;
		}
	}
	if (index == -1) {
		index = forward_id_allocators[p_type].allocations.size();
		forward_id_allocators[p_type].allocations.push_back(true);
		forward_id_allocators[p_type].map.push_back(0xFFFFFFFFu);
		forward_id_allocators[p_type].last_pass.push_back(0);
	} else {
		forward_id_allocators[p_type].allocations[index] = true;
	}
	return index;
}

void RenderAngeUnified::ForwardIDStorageUnified::free_forward_id(RendererRD::ForwardIDType p_type, RendererRD::ForwardID p_id) {
	ERR_FAIL_INDEX(p_id, (RendererRD::ForwardID)forward_id_allocators[p_type].allocations.size());
	forward_id_allocators[p_type].allocations[p_id] = false;
}

void RenderAngeUnified::ForwardIDStorageUnified::map_forward_id(RendererRD::ForwardIDType p_type, RendererRD::ForwardID p_id, uint32_t p_index, uint64_t p_last_pass) {
	forward_id_allocators[p_type].map[p_id] = p_index;
	forward_id_allocators[p_type].last_pass[p_id] = p_last_pass;
}

bool RenderAngeUnified::fill_push_constant_instance_indices(SceneState::InstanceData *p_instance_data, const GeometryInstanceAngeUnified *p_instance, uint64_t p_current_frame, bool p_gbuffer_only) {
	auto pack_ids = [&](RendererRD::ForwardIDType p_type, const RendererRD::ForwardID *p_ids, uint32_t p_count, uint32_t *r_out) {
		if (p_count == 0) {
			r_out[0] = 0xFFFFFFFFu;
			r_out[1] = 0xFFFFFFFFu;
			return false;
		}
		uint32_t packed[2] = { 0xFFFFFFFFu, 0xFFFFFFFFu };
		uint32_t idx = 0;
		const ForwardIDStorageUnified::ForwardIDAllocator &alloc = forward_id_storage_unified->forward_id_allocators[p_type];
		for (uint32_t i = 0; i < p_count && idx < 8; i++) {
			RendererRD::ForwardID fid = p_ids[i];
			if (alloc.last_pass[fid] == p_current_frame) {
				uint32_t mapped = alloc.map[fid];
				if (mapped < 0xFFu) {
					uint32_t ofs = idx < 4 ? 0 : 1;
					uint32_t shift = (idx & 0x3) << 3;
					packed[ofs] = (packed[ofs] & ~(0xFFu << shift)) | (mapped << shift);
					idx++;
				}
			}
		}
		r_out[0] = packed[0];
		r_out[1] = packed[1];
		return idx != 0;
	};

	pack_ids(RendererRD::FORWARD_ID_TYPE_DECAL, p_instance->decals, p_instance->decals_count, p_instance_data->decals);
	if (p_gbuffer_only || (p_instance->omni_light_count | p_instance->spot_light_count | p_instance->area_light_count | p_instance->reflection_probe_count) == 0u) {
		// G-buffer pass (Subpass 0) only evaluates decals; forward/alpha passes with zero paired lights/probes fill directly.
		p_instance_data->omni_lights[0] = 0xFFFFFFFFu;
		p_instance_data->omni_lights[1] = 0xFFFFFFFFu;
		p_instance_data->spot_lights[0] = 0xFFFFFFFFu;
		p_instance_data->spot_lights[1] = 0xFFFFFFFFu;
		p_instance_data->area_lights[0] = 0xFFFFFFFFu;
		p_instance_data->area_lights[1] = 0xFFFFFFFFu;
		p_instance_data->reflection_probes[0] = 0xFFFFFFFFu;
		p_instance_data->reflection_probes[1] = 0xFFFFFFFFu;
		return false;
	}

	bool has_local_lights = pack_ids(RendererRD::FORWARD_ID_TYPE_OMNI_LIGHT, p_instance->omni_lights, p_instance->omni_light_count, p_instance_data->omni_lights);
	has_local_lights |= pack_ids(RendererRD::FORWARD_ID_TYPE_SPOT_LIGHT, p_instance->spot_lights, p_instance->spot_light_count, p_instance_data->spot_lights);
	has_local_lights |= pack_ids(RendererRD::FORWARD_ID_TYPE_AREA_LIGHT, p_instance->area_lights, p_instance->area_light_count, p_instance_data->area_lights);

	uint32_t rprobes[2] = { 0xFFFFFFFFu, 0xFFFFFFFFu };
	if (p_instance->reflection_probe_count > 0) {
		const ForwardIDStorageUnified::ForwardIDAllocator &rp_alloc = forward_id_storage_unified->forward_id_allocators[RendererRD::FORWARD_ID_TYPE_REFLECTION_PROBE];
		ForwardIDByMapSort sorted_probes[MAX_RDL_CULL];
		for (uint32_t i = 0; i < p_instance->reflection_probe_count; i++) {
			sorted_probes[i].forward_id = p_instance->reflection_probes[i];
			sorted_probes[i].map = rp_alloc.map[p_instance->reflection_probes[i]];
		}
		SortArray<ForwardIDByMapSort> sort_array;
		sort_array.sort(sorted_probes, p_instance->reflection_probe_count);
		uint32_t ridx = 0;
		for (uint32_t i = 0; i < p_instance->reflection_probe_count && ridx < 8; i++) {
			if (rp_alloc.last_pass[sorted_probes[i].forward_id] == p_current_frame && sorted_probes[i].map < 0xFFu) {
				uint32_t ofs = ridx < 4 ? 0 : 1;
				uint32_t shift = (ridx & 0x3) << 3;
				rprobes[ofs] = (rprobes[ofs] & ~(0xFFu << shift)) | (sorted_probes[i].map << shift);
				ridx++;
			}
		}
	}
	p_instance_data->reflection_probes[0] = rprobes[0];
	p_instance_data->reflection_probes[1] = rprobes[1];
	return has_local_lights;
}

/* RenderBufferDataAngeUnified */

void RenderAngeUnified::RenderBufferDataAngeUnified::free_data() {
	water_budget.detach();
	RD *rd = RD::get_singleton();
	for (RID *id : { &gbuf0, &gbuf1, &gbuf2, &raw_scene_color }) {
		if (id->is_valid()) {
			rd->free_rid(*id);
			*id = RID();
		}
	}
	gbuf_depth[0] = RID();
	gbuf_depth[1] = RID();
	last_resolved_color = RID();
	last_resolved_depth = RID();
	screen_history = ScreenGIHistory();
	if (water_reflections.dispatch.is_valid()) {
		rd->free_rid(water_reflections.dispatch);
	}
	water_reflections = WaterReflectionBuffers();
	water_caustics = WaterCausticsCache();
	clear_cached_handles();
	allocated_size = Size2i();
	allocated_views = 0;
	prev_frame_valid = false;
	velocity_static_cleared = false;
	if (sdsm.buffer.is_valid()) {
		rd->free_rid(sdsm.buffer);
	}
	const uint64_t next_generation = sdsm.generation + 1;
	sdsm = ShadowDistribution();
	sdsm.generation = next_generation;
	if (render_buffers) {
		render_buffers->clear_context(RB_SCOPE_ANGE_UNIFIED);
		render_buffers->clear_context(SNAME("ange_taau"));
		render_buffers->clear_context(SNAME("ange_unified_gi"));
		render_buffers->clear_context(SNAME("ange_unified_gbuf"));
		render_buffers->clear_context(SNAME("ange_water_refraction"));
	}
}

void RenderAngeUnified::RenderBufferDataAngeUnified::configure(RenderSceneBuffersRD *p_render_buffers) {
	if (render_buffers) {
		free_data();
	}
	render_buffers = p_render_buffers;
}

void RenderAngeUnified::RenderBufferDataAngeUnified::ensure_allocated(RD::DataFormat p_color_format) {
	ERR_FAIL_NULL(render_buffers);
	const Size2i sz = render_buffers->get_internal_size();
	const uint32_t views = render_buffers->get_view_count();
	if (gbuf0.is_valid() && allocated_size == sz && allocated_color_format == p_color_format && allocated_views == views) {
		return;
	}

	RD *rd = RD::get_singleton();
	for (RID *id : { &gbuf0, &gbuf1, &gbuf2, &raw_scene_color }) {
		if (id->is_valid()) {
			rd->free_rid(*id);
			*id = RID();
		}
	}
	gbuf_depth[0] = RID();
	gbuf_depth[1] = RID();

	// A storage-capable flora pass can change the native attachment format.
	render_buffers->clear_context(SNAME("ange_unified_gbuf"));
	render_buffers->clear_context(SNAME("ange_water_refraction"));

	// Keep SAMPLING_BIT off GBuf0/1/2 so Metal promotes them to MTL::StorageModeMemoryless
	// and fuses all 5 TBDR subpasses inside a single hardware RenderCommandEncoder!
	const uint32_t gbuf_transient_usage = RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_INPUT_ATTACHMENT_BIT | RD::TEXTURE_USAGE_TRANSIENT_BIT;
	const uint32_t gbuf_depth_usage = RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_INPUT_ATTACHMENT_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT;

	auto make_tex = [&](RD::DataFormat p_fmt, uint32_t p_usage) -> RID {
		RD::TextureFormat tf;
		tf.format = p_fmt;
		tf.width = MAX(1, sz.x);
		tf.height = MAX(1, sz.y);
		tf.mipmaps = 1;
		tf.usage_bits = p_usage;
		// The G-buffer inputs expire with this render pass. Depth history and scene color survive it.
		tf.is_discardable = (p_usage & RD::TEXTURE_USAGE_TRANSIENT_BIT) != 0;
		if (views > 1) {
			tf.texture_type = RD::TEXTURE_TYPE_2D_ARRAY;
			tf.array_layers = views;
		}
		return rd->texture_create(tf, RD::TextureView());
	};

	gbuf0 = make_tex(RD::DATA_FORMAT_R8G8B8A8_UNORM, gbuf_transient_usage);
	gbuf1 = make_tex(RD::DATA_FORMAT_A2B10G10R10_UNORM_PACK32, gbuf_transient_usage);
	gbuf2 = make_tex(RD::DATA_FORMAT_R8G8B8A8_UNORM, gbuf_transient_usage);
	// Register ping-pong gbuf_depth in RenderSceneBuffersRD so Pre-Opaque consumers (FloraPreHiz)
	// can bind pre-underside opaque depth directly with zero copy and zero CAN_COPY_FROM_BIT.
	gbuf_depth[0] = render_buffers->create_texture(SNAME("ange_unified_gbuf"), SNAME("depth_0"), RD::DATA_FORMAT_R32_SFLOAT, gbuf_depth_usage);
	gbuf_depth[1] = render_buffers->create_texture(SNAME("ange_unified_gbuf"), SNAME("depth_1"), RD::DATA_FORMAT_R32_SFLOAT, gbuf_depth_usage);

	// Clear both ping-pong depth targets once so prev_depth_pyramid is valid immediately.
	for (int p = 0; p < 2; p++) {
		RID clear_fb = FramebufferCacheRD::get_singleton()->get_cache(gbuf_depth[p]);
		Vector<Color> zero_col = { Color(0, 0, 0, 0) };
		rd->draw_list_begin(clear_fb, RD::DRAW_CLEAR_COLOR_0, zero_col);
		rd->draw_list_end();
	}

	allocated_size = sz;
	allocated_color_format = p_color_format;
	allocated_views = views;
	curr_depth_ping = 0;
	last_valid_depth_ping = 0;
	prev_frame_valid = false;
	velocity_static_cleared = false;
	clear_cached_handles();
}

RID RenderAngeUnified::RenderBufferDataAngeUnified::ensure_raw_scene_color() {
	if (raw_scene_color.is_valid()) {
		return raw_scene_color;
	}
	ERR_FAIL_NULL_V(render_buffers, RID());
	RD::TextureFormat tf;
	tf.format = allocated_color_format;
	tf.width = allocated_size.x;
	tf.height = allocated_size.y;
	tf.usage_bits = RenderSceneBuffersRD::get_color_usage_bits(false, false, false);
	if (allocated_views > 1) {
		tf.texture_type = RD::TEXTURE_TYPE_2D_ARRAY;
		tf.array_layers = allocated_views;
	}
	raw_scene_color = RD::get_singleton()->texture_create(tf, RD::TextureView());
	return raw_scene_color;
}

RID RenderAngeUnified::RenderBufferDataAngeUnified::get_main_multipass_fb(bool p_use_raw_color, bool p_use_flora, bool p_flora_desktop_compute, bool p_flora_has_velocity, bool p_water_input) {
	ERR_FAIL_NULL_V(render_buffers, RID());
	ensure_allocated(render_buffers->get_base_data_format());

	const RID color_tex = p_use_raw_color ? ensure_raw_scene_color() : render_buffers->get_internal_texture();
	const RID depth_tex = render_buffers->get_depth_texture();
	RID vis_tex;
	RID vel_tex;
	if (p_use_flora) {
		vis_tex = render_buffers->ensure_flora_vis_texture();
		if (vis_tex.is_valid()) {
			if (p_flora_has_velocity && !p_flora_desktop_compute) {
				if (!render_buffers->has_velocity_buffer(false)) {
					velocity_static_cleared = false;
				}
				render_buffers->ensure_velocity();
				vel_tex = render_buffers->get_velocity_buffer(false);
			}
		} else {
			p_use_flora = false;
		}
	}

	const bool coverage_resolve = p_use_flora && !p_flora_desktop_compute && render_buffers->get_flora_coverage_resolve_callback().is_valid();
	const uint32_t views = render_buffers->get_view_count();
	const uint32_t fb_idx = (p_use_raw_color ? 1u : 0u) | (p_use_flora ? 2u : 0u) |
			(p_flora_desktop_compute ? 4u : 0u) | (p_flora_has_velocity ? 8u : 0u) |
			(coverage_resolve ? 16u : 0u) | ((curr_depth_ping & 1u) << 5) | (uint32_t(p_water_input) << 6);
	MainFBCacheEntry &ce = cached_main_fb[fb_idx];
	if (ce.fb.is_valid() && ce.color_tex == color_tex && ce.depth_tex == depth_tex &&
			ce.gbuf0_rid == gbuf0 && ce.vis_tex == vis_tex && ce.vel_tex == vel_tex &&
			ce.views == views && RD::get_singleton()->framebuffer_is_valid(ce.fb)) {
		return ce.fb;
	}

	Vector<RID> textures;
	textures.push_back(color_tex); // 0: SceneColor
	textures.push_back(gbuf0); // 1: GBuf0
	textures.push_back(gbuf1); // 2: GBuf1
	textures.push_back(gbuf2); // 3: GBuf2
	textures.push_back(gbuf_depth[curr_depth_ping]); // 4: GBufDepth
	textures.push_back(depth_tex); // 5: HardwareDepth

	int vis_att = -1;
	int vel_att = -1;
	if (p_use_flora && vis_tex.is_valid()) {
		vis_att = textures.size();
		textures.push_back(vis_tex);
		if (vel_tex.is_valid()) {
			vel_att = textures.size();
			textures.push_back(vel_tex);
		}
	}
	Vector<RD::FramebufferPass> passes;

	// Subpass 0: Opaque & Cutout G-Buffer + Emissive/Unshaded SceneColor
	RD::FramebufferPass pass0;
	pass0.color_attachments.push_back(0);
	pass0.color_attachments.push_back(1);
	pass0.color_attachments.push_back(2);
	pass0.color_attachments.push_back(3);
	pass0.color_attachments.push_back(4);
	pass0.depth_attachment = 5;
	if (vis_att >= 0) {
		pass0.preserve_attachments.push_back(vis_att);
	}
	if (vel_att >= 0) {
		pass0.preserve_attachments.push_back(vel_att);
	}
	passes.push_back(pass0);

	// Single-pass on-chip deferred tile lighting (ONE + ONE onto SceneColor)
	// Attach HardwareDepth read-only for Early-Depth (0.0 < depth culls 100% Sky)
	// and Early-Stencil ((S & 0x80) == 0 culls covered Flora quads in coverage_resolve).
	RD::FramebufferPass pass1;
	pass1.input_attachments.push_back(1);
	pass1.input_attachments.push_back(2);
	pass1.input_attachments.push_back(3);
	pass1.input_attachments.push_back(4);
	pass1.color_attachments.push_back(0);
	pass1.depth_attachment = 5;
	if (vis_att >= 0 && !coverage_resolve) {
		pass1.preserve_attachments.push_back(vis_att);
	}
	if (vel_att >= 0) {
		pass1.preserve_attachments.push_back(vel_att);
	}
	if (!coverage_resolve) {
		passes.push_back(pass1);
	}

	if (p_use_flora) {
		// Flora visibility buffer (R32_UINT VisID + HardwareDepth + Stencil 0x80)
		RD::FramebufferPass pass2;
		pass2.color_attachments.push_back(vis_att);
		pass2.depth_attachment = 5;
		pass2.preserve_attachments.push_back(0);
		if (p_water_input && !coverage_resolve) pass2.preserve_attachments.push_back(4);
		if (vel_att >= 0) {
			pass2.preserve_attachments.push_back(vel_att);
		}
		if (coverage_resolve) {
			for (int attachment : pass1.input_attachments) {
				pass2.preserve_attachments.push_back(attachment);
			}
		}
		passes.push_back(pass2);

		if (!p_flora_desktop_compute) {
			// Single-sample on-chip Flora resolve (subpassLoad(vis_id) + Early-Stencil == 0x80)
			RD::FramebufferPass pass3;
			pass3.input_attachments.push_back(vis_att);
			pass3.color_attachments.push_back(0);
			if (vel_att >= 0) {
				pass3.color_attachments.push_back(vel_att);
			}
			pass3.depth_attachment = 5;
			if (p_water_input && !coverage_resolve) pass3.preserve_attachments.push_back(4);
			if (coverage_resolve) {
				// Hardware Early-Stencil ((S & 0x80) == 0) in Tile Lighting culls covered Flora quads
				// before FS launch, so preserve all G-buffer inputs without a dead 3rd MRT write to gbuf2.
				for (int attachment : pass1.input_attachments) {
					pass3.preserve_attachments.push_back(attachment);
				}
			}
			passes.push_back(pass3);
			if (coverage_resolve) {
				passes.push_back(pass1);
			}

			// Subpass 4: Sky + Custom-Light Escape Hatch + Sorted Transparents
			RD::FramebufferPass pass4;
			pass4.color_attachments.push_back(0);
			pass4.depth_attachment = 5;
			if (p_water_input) pass4.input_attachments.push_back(4);
			if (vel_att >= 0) {
				pass4.preserve_attachments.push_back(vel_att);
			}
			passes.push_back(pass4);
		}
	} else {
		// Subpass 2: Sky + Custom-Light Escape Hatch + Sorted Transparents
		RD::FramebufferPass pass2;
		pass2.color_attachments.push_back(0);
		pass2.depth_attachment = 5;
		if (p_water_input) pass2.input_attachments.push_back(4);
		passes.push_back(pass2);
	}

	RID fb = FramebufferCacheRD::get_singleton()->get_cache_multipass(textures, passes, views);
	ce = { fb, color_tex, depth_tex, gbuf0, vis_tex, vel_tex, views };
	return fb;
}

RID RenderAngeUnified::RenderBufferDataAngeUnified::get_single_forward_fb(bool p_use_raw_color, bool p_resolve_depth) {
	ERR_FAIL_NULL_V(render_buffers, RID());
	ensure_allocated(render_buffers->get_base_data_format());

	const bool use_msaa = render_buffers->get_msaa_3d() != RSE::VIEWPORT_MSAA_DISABLED;
	Vector<RID> textures;
	if (use_msaa) {
		textures.push_back(render_buffers->get_color_msaa());
		textures.push_back(render_buffers->get_depth_msaa());
		textures.push_back(p_use_raw_color ? ensure_raw_scene_color() : render_buffers->get_internal_texture());
	} else {
		textures.push_back(p_use_raw_color ? ensure_raw_scene_color() : render_buffers->get_internal_texture());
		textures.push_back(render_buffers->get_depth_texture());
	}

	Vector<RD::FramebufferPass> passes;
	RD::FramebufferPass pass;
	pass.color_attachments.push_back(0);
	pass.depth_attachment = 1;
	if (use_msaa) {
		pass.resolve_attachments.push_back(2);
		if (p_resolve_depth) {
			pass.depth_resolve_attachment = textures.size();
			textures.push_back(render_buffers->get_depth_texture());
		}
	}
	passes.push_back(pass);

	return FramebufferCacheRD::get_singleton()->get_cache_multipass(textures, passes, render_buffers->get_view_count());
}

RID RenderAngeUnified::RenderBufferDataAngeUnified::get_gbuffer_input_uniform_set(RID p_tile_shader_rd) {
	const uint32_t ping = curr_depth_ping & 1u;
	GBufferInputUsetEntry &ce = cached_gbuf_input_uset[ping];
	const RID depth_rid = gbuf_depth[ping];
	if (ce.uset.is_valid() && ce.shader_rd == p_tile_shader_rd && ce.gbuf0_rid == gbuf0 &&
			ce.gbuf_depth_rid == depth_rid && RD::get_singleton()->uniform_set_is_valid(ce.uset)) {
		return ce.uset;
	}
	RD::Uniform u0(RD::UNIFORM_TYPE_INPUT_ATTACHMENT, 0, gbuf0);
	RD::Uniform u1(RD::UNIFORM_TYPE_INPUT_ATTACHMENT, 1, gbuf1);
	RD::Uniform u2(RD::UNIFORM_TYPE_INPUT_ATTACHMENT, 2, gbuf2);
	RD::Uniform u3(RD::UNIFORM_TYPE_INPUT_ATTACHMENT, 3, depth_rid);
	RID uset = UniformSetCacheRD::get_singleton()->get_cache(p_tile_shader_rd, 2, u0, u1, u2, u3);
	ce = { p_tile_shader_rd, gbuf0, depth_rid, uset };
	return uset;
}

RID RenderAngeUnified::RenderBufferDataAngeUnified::get_motion_vectors_fb() {
	ERR_FAIL_NULL_V(render_buffers, RID());
	RID velocity = render_buffers->get_velocity_buffer(false);
	RID velocity_depth = render_buffers->get_velocity_depth_buffer();
	if (velocity_depth.is_null()) {
		velocity_depth = render_buffers->get_depth_texture();
	}
	if (velocity.is_valid() && velocity_depth.is_valid()) {
		Vector<RID> textures = { velocity, velocity_depth };
		Vector<RD::FramebufferPass> passes;
		RD::FramebufferPass pass;
		pass.color_attachments.push_back(0);
		pass.depth_attachment = 1;
		passes.push_back(pass);
		return FramebufferCacheRD::get_singleton()->get_cache_multipass(textures, passes, render_buffers->get_view_count());
	}
	return RID();
}

RID RenderAngeUnified::reflection_probe_create_framebuffer(RID p_color, RID p_depth) {
	Vector<RID> attachments = { p_color, p_depth };
	return RD::get_singleton()->framebuffer_create(attachments);
}

void RenderAngeUnified::setup_render_buffer_data(Ref<RenderSceneBuffersRD> p_render_buffers) {
	Ref<RenderBufferDataAngeUnified> data;
	data.instantiate();
	p_render_buffers->set_custom_data(RB_SCOPE_ANGE_UNIFIED, data);
}

RD::DataFormat RenderAngeUnified::_render_buffers_get_preferred_color_format() {
	const uint32_t required = RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_INPUT_ATTACHMENT_BIT;
	if (RD::get_singleton()->texture_is_format_supported_for_usage(RD::DATA_FORMAT_B10G11R11_UFLOAT_PACK32, required)) {
		return RD::DATA_FORMAT_B10G11R11_UFLOAT_PACK32;
	}
	return RD::DATA_FORMAT_R16G16B16A16_SFLOAT;
}

bool RenderAngeUnified::_render_buffers_can_be_storage() {
	// Keep STORAGE_BIT off SceneColor so hardware AFBC/UBWC/AGX Lossless Compression stays active!
	return false;
}

RID RenderAngeUnified::_render_buffers_get_normal_texture(Ref<RenderSceneBuffersRD> p_render_buffers) {
	return RID();
}

RID RenderAngeUnified::_render_buffers_get_velocity_texture(Ref<RenderSceneBuffersRD> p_render_buffers) {
	if (p_render_buffers.is_null() || !p_render_buffers->has_velocity_buffer(false)) {
		return RID();
	}
	return p_render_buffers->get_velocity_buffer(false);
}

/* Uniform Sets & Tile Lighting Pipeline */

RID RenderAngeUnified::_get_tile_lighting_shader(uint32_t p_variant) {
	ERR_FAIL_COND_V(p_variant >= TILE_SHADER_VARIANT_MAX, RID());
	if (!tile_lighting_shader.is_group_enabled(int(p_variant))) {
		tile_lighting_shader.enable_group(int(p_variant));
	}
	return tile_lighting_shader.version_get_shader(tile_lighting_version, int(p_variant));
}

RID RenderAngeUnified::_get_tile_lighting_pipeline(const TilePipelineKey &p_key, RID p_shader_rid) {
	if (RID *existing = tile_lighting_pipelines.getptr(p_key)) {
		return *existing;
	}

	RID shader_rid = p_shader_rid.is_valid() ? p_shader_rid : _get_tile_lighting_shader(p_key.variant);
	ERR_FAIL_COND_V(shader_rid.is_null(), RID());

	RD::PipelineColorBlendState::Attachment att;
	att.enable_blend = true;
	att.src_color_blend_factor = RD::BLEND_FACTOR_ONE;
	att.dst_color_blend_factor = RD::BLEND_FACTOR_ONE;
	att.color_blend_op = RD::BLEND_OP_ADD;
	att.src_alpha_blend_factor = RD::BLEND_FACTOR_ZERO;
	att.dst_alpha_blend_factor = RD::BLEND_FACTOR_ONE;
	att.alpha_blend_op = RD::BLEND_OP_ADD;

	RD::PipelineColorBlendState blend;
	blend.attachments.push_back(att);

	Vector<RD::PipelineSpecializationConstant> specs;
	RD::PipelineSpecializationConstant sc;
	sc.constant_id = 0;
	sc.int_value = p_key.spec_packed_0;
	sc.type = RD::PIPELINE_SPECIALIZATION_CONSTANT_TYPE_INT;
	specs.push_back(sc);

	sc.constant_id = 1;
	sc.int_value = p_key.spec_packed_1;
	sc.type = RD::PIPELINE_SPECIALIZATION_CONSTANT_TYPE_INT;
	specs.push_back(sc);

	sc.constant_id = 2;
	sc.float_value = p_key.spec_packed_2;
	sc.type = RD::PIPELINE_SPECIALIZATION_CONSTANT_TYPE_FLOAT;
	specs.push_back(sc);

	sc = {};
	sc.constant_id = 3;
	sc.bool_value = false;
	sc.type = RD::PIPELINE_SPECIALIZATION_CONSTANT_TYPE_BOOL;
	specs.push_back(sc);

	sc.constant_id = 4;
	sc.type = RD::PIPELINE_SPECIALIZATION_CONSTANT_TYPE_INT;
	sc.int_value = p_key.view_features;
	specs.push_back(sc);

	RD::PipelineDepthStencilState depth_stencil;
	// Full-screen triangle emits z = 0.0 (Reversed-Z sky clear = 0.0, opaque geometry > 0.0).
	// 0.0 < stored_depth hardware-culls 100% of sky quads before fragment shader launch.
	depth_stencil.enable_depth_test = true;
	depth_stencil.enable_depth_write = false;
	depth_stencil.depth_compare_operator = RD::COMPARE_OP_LESS;
	if ((p_key.view_features & TILE_EARLY_STENCIL) != 0u) {
		// In coverage_resolve mode, Flora VisBuffer sets stencil bit 0x80 on foreground Flora.
		// Hardware Early-Stencil ((S & 0x80) == 0) culls covered Flora quads before FS launch.
		depth_stencil.enable_stencil = true;
		RD::PipelineDepthStencilState::StencilOperationState sop;
		sop.fail = RD::STENCIL_OP_KEEP;
		sop.pass = RD::STENCIL_OP_KEEP;
		sop.depth_fail = RD::STENCIL_OP_KEEP;
		sop.compare = RD::COMPARE_OP_EQUAL;
		sop.compare_mask = 0x80;
		sop.write_mask = 0x0;
		sop.reference = 0x0;
		depth_stencil.front_op = sop;
		depth_stencil.back_op = sop;
	}

	RID pipe = RD::get_singleton()->render_pipeline_create(
			shader_rid,
			p_key.fb_format,
			RD::INVALID_ID,
			RD::RENDER_PRIMITIVE_TRIANGLES,
			RD::PipelineRasterizationState(),
			RD::PipelineMultisampleState(),
			depth_stencil,
			blend,
			0,
			p_key.subpass,
			specs);
	ERR_FAIL_COND_V(pipe.is_null(), RID());
	tile_lighting_pipelines.insert(p_key, pipe);
	return pipe;
}

void RenderAngeUnified::_populate_base_uniforms(LocalVector<RD::Uniform> &r_uniforms) {
	r_uniforms.clear();

	{
		RD::Uniform u;
		u.binding = 2;
		u.uniform_type = RD::UNIFORM_TYPE_SAMPLER;
		u.append_id(scene_shader.shadow_sampler);
		u.immutable_sampler = true;
		r_uniforms.push_back(u);
	}
	{
		RD::Uniform u(RD::UNIFORM_TYPE_STORAGE_BUFFER, 3, RendererRD::LightStorage::get_singleton()->get_omni_light_buffer());
		r_uniforms.push_back(u);
	}
	{
		RD::Uniform u(RD::UNIFORM_TYPE_STORAGE_BUFFER, 4, RendererRD::LightStorage::get_singleton()->get_spot_light_buffer());
		r_uniforms.push_back(u);
	}
	{
		RD::Uniform u(RD::UNIFORM_TYPE_STORAGE_BUFFER, 5, RendererRD::LightStorage::get_singleton()->get_area_light_buffer());
		r_uniforms.push_back(u);
	}
	{
		RD::Uniform u(RD::UNIFORM_TYPE_STORAGE_BUFFER, 6, RendererRD::LightStorage::get_singleton()->get_reflection_probe_buffer());
		r_uniforms.push_back(u);
	}
	{
		RD::Uniform u(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 7, RendererRD::LightStorage::get_singleton()->get_directional_light_buffer());
		r_uniforms.push_back(u);
	}
	{
		RD::Uniform u(RD::UNIFORM_TYPE_STORAGE_BUFFER, 8, scene_state.lightmap_buffer);
		r_uniforms.push_back(u);
	}
	{
		RD::Uniform u(RD::UNIFORM_TYPE_STORAGE_BUFFER, 9, scene_state.lightmap_capture_buffer);
		r_uniforms.push_back(u);
	}
	{
		RD::Uniform u(RD::UNIFORM_TYPE_TEXTURE, 10, RendererRD::TextureStorage::get_singleton()->decal_atlas_get_texture());
		r_uniforms.push_back(u);
	}
	{
		RD::Uniform u(RD::UNIFORM_TYPE_TEXTURE, 11, RendererRD::TextureStorage::get_singleton()->decal_atlas_get_texture_srgb());
		r_uniforms.push_back(u);
	}
	{
		RD::Uniform u(RD::UNIFORM_TYPE_STORAGE_BUFFER, 12, RendererRD::TextureStorage::get_singleton()->get_decal_buffer());
		r_uniforms.push_back(u);
	}
	{
		RD::Uniform u(RD::UNIFORM_TYPE_STORAGE_BUFFER, 13, RendererRD::MaterialStorage::get_singleton()->global_shader_uniforms_get_storage_buffer());
		r_uniforms.push_back(u);
	}
	{
		RD::Uniform u(RD::UNIFORM_TYPE_SAMPLER, 14, RendererRD::MaterialStorage::get_singleton()->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR_WITH_MIPMAPS, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED));
		r_uniforms.push_back(u);
	}
	if (ltc.lut1_texture.is_null() || ltc.lut2_texture.is_null()) {
		int dim = LTC_LUT_DIMENSIONS;
		size_t lut_bytes = size_t(4 * dim * dim) * sizeof(float);
		Vector<uint8_t> d1;
		d1.resize(lut_bytes);
		memcpy(d1.ptrw(), LTC_LUT1, lut_bytes);
		ltc.lut1_texture = RS::get_singleton()->texture_2d_create(Image::create_from_data(dim, dim, false, Image::FORMAT_RGBAF, d1));

		Vector<uint8_t> d2;
		d2.resize(lut_bytes);
		memcpy(d2.ptrw(), LTC_LUT2, lut_bytes);
		ltc.lut2_texture = RS::get_singleton()->texture_2d_create(Image::create_from_data(dim, dim, false, Image::FORMAT_RGBAF, d2));
	}
	{
		RD::Uniform u(RD::UNIFORM_TYPE_TEXTURE, 15, RendererRD::TextureStorage::get_singleton()->texture_get_rd_texture(ltc.lut1_texture));
		r_uniforms.push_back(u);
	}
	{
		RD::Uniform u(RD::UNIFORM_TYPE_TEXTURE, 16, RendererRD::TextureStorage::get_singleton()->texture_get_rd_texture(ltc.lut2_texture));
		r_uniforms.push_back(u);
	}
	{
		RD::Uniform u(RD::UNIFORM_TYPE_TEXTURE, 17, RendererRD::TextureStorage::get_singleton()->area_light_atlas_get_texture());
		r_uniforms.push_back(u);
	}
	{
		RD::Uniform u(RD::UNIFORM_TYPE_TEXTURE, 18, kulla_conty_lut.get_texture());
		r_uniforms.push_back(u);
		r_uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 19, water_absorption_lut));
		r_uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 20, water_textures.detail_atlas));
		r_uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 21, water_textures.rain_flipbook));
		r_uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 22, water_textures.breaker_lut));
	}
}

void RenderAngeUnified::base_uniforms_changed() {
	if (render_base_uniform_set.is_valid() && RD::get_singleton()->uniform_set_is_valid(render_base_uniform_set)) {
		RD::get_singleton()->free_rid(render_base_uniform_set);
	}
	render_base_uniform_set = RID();
	for (uint32_t i = 0; i < TILE_SHADER_VARIANT_MAX; i++) {
		tile_base_uniform_sets[i] = RID();
	}
}

void RenderAngeUnified::_update_render_base_uniform_set() {
	RendererRD::LightStorage *light_storage = RendererRD::LightStorage::get_singleton();

	if (render_base_uniform_set.is_null() || !RD::get_singleton()->uniform_set_is_valid(render_base_uniform_set) || (lightmap_texture_array_version != light_storage->lightmap_array_get_version())) {
		lightmap_texture_array_version = light_storage->lightmap_array_get_version();

		thread_local LocalVector<RD::Uniform> uniforms;
		_populate_base_uniforms(uniforms);

		render_base_uniform_set = UniformSetCacheRD::get_singleton()->get_cache_vec(scene_shader.default_shader_rd, SCENE_UNIFORM_SET, uniforms);
		for (uint32_t i = 0; i < TILE_SHADER_VARIANT_MAX; i++) {
			tile_base_uniform_sets[i] = RID();
		}
	}
}

RID RenderAngeUnified::_get_tile_base_uniform_set(uint32_t p_variant, RID p_tile_shader_rd) {
	ERR_FAIL_COND_V(p_variant >= TILE_SHADER_VARIANT_MAX || p_tile_shader_rd.is_null(), RID());
	RID &cached = tile_base_uniform_sets[p_variant];
	if (cached.is_null() || !RD::get_singleton()->uniform_set_is_valid(cached)) {
		thread_local LocalVector<RD::Uniform> uniforms;
		_populate_base_uniforms(uniforms);
		cached = UniformSetCacheRD::get_singleton()->get_cache_vec(p_tile_shader_rd, SCENE_UNIFORM_SET, uniforms);
	}
	return cached;
}

void RenderAngeUnified::_populate_render_pass_uniforms(LocalVector<RD::Uniform> &r_uniforms, RenderListType p_render_list, const RenderDataRD *p_render_data, bool p_is_multiview, RID p_radiance_texture, const RendererRD::MaterialStorage::Samplers &p_samplers, bool p_use_directional_shadow_atlas, uint32_t p_pass_offset, bool p_voxel_capture) {
	RendererRD::LightStorage *light_storage = RendererRD::LightStorage::get_singleton();
	RendererRD::TextureStorage *texture_storage = RendererRD::TextureStorage::get_singleton();

	Ref<RenderBufferDataAngeUnified> rb_data;
	Ref<RenderSceneBuffersRD> rb;
	if (p_render_data && p_render_data->render_buffers.is_valid()) {
		rb = p_render_data->render_buffers;
		if (rb->has_custom_data(RB_SCOPE_ANGE_UNIFIED)) {
			rb_data = rb->get_custom_data(RB_SCOPE_ANGE_UNIFIED);
		}
	}

	r_uniforms.clear();

	for (int eye = 0; eye < 2; eye++) {
		RD::Uniform ap_tex;
		ap_tex.binding = 27 + eye;
		ap_tex.uniform_type = RD::UNIFORM_TYPE_TEXTURE;
		ap_tex.append_id(p_render_data ? aerial_perspective.get_texture(eye) : texture_storage->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_3D_BLACK));
		r_uniforms.push_back(ap_tex);
	}

	{
		RD::Uniform u;
		u.binding = 0;
		u.uniform_type = RD::UNIFORM_TYPE_UNIFORM_BUFFER_DYNAMIC;
		u.append_id(scene_state.uniform_buffers._get(uint32_t(0u - p_pass_offset)));
		r_uniforms.push_back(u);
	}

	{
		RD::Uniform u;
		u.binding = 1;
		u.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER_DYNAMIC;
		if (scene_state.instance_buffer[p_render_list].get_size(0u) == 0u) {
			scene_state.instance_buffer[p_render_list].set_storage_size(0u, INSTANCE_DATA_BUFFER_MIN_SIZE * sizeof(SceneState::InstanceData));
			scene_state.instance_buffer[p_render_list].prepare_for_upload();
		}
		u.append_id(scene_state.instance_buffer[p_render_list]._get(0u));
		r_uniforms.push_back(u);
	}

	{
		RID rad = p_radiance_texture.is_valid()
				? p_radiance_texture
				: texture_storage->texture_rd_get_default(is_using_radiance_octmap_array() ? RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_2D_ARRAY_BLACK : RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_BLACK);
		r_uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 2, rad));

		RID next_rad;
		if (p_render_data && p_render_data->environment.is_valid()) {
			next_rad = sky.sky_get_next_radiance_texture_rd(environment_get_sky(p_render_data->environment), p_render_data->reflection_probe.is_valid());
		}
		r_uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 26, next_rad.is_valid() ? next_rad : rad));
	}

	{
		RID ref_tex = (p_render_data && p_render_data->reflection_probe.is_null() && p_render_data->reflection_atlas.is_valid()) ? light_storage->reflection_atlas_get_texture(p_render_data->reflection_atlas) : RID();
		if (ref_tex.is_null()) {
			ref_tex = texture_storage->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_2D_ARRAY_BLACK);
		}
		r_uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 3, ref_tex));
	}

	{
		RID sh_tex = (p_render_data && p_render_data->shadow_atlas.is_valid()) ? light_storage->shadow_atlas_get_texture(p_render_data->shadow_atlas) : RID();
		if (sh_tex.is_null()) {
			sh_tex = texture_storage->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_DEPTH);
		}
		r_uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 4, sh_tex));
	}

	{
		RID dsh_tex = (p_use_directional_shadow_atlas && light_storage->directional_shadow_get_texture().is_valid())
				? light_storage->directional_shadow_get_texture()
				: texture_storage->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_DEPTH);
		r_uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 5, dsh_tex));
		r_uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 30, shadow_tiles.texture_for(dsh_tex)));
	}

	{
		RD::Uniform u;
		u.binding = 6;
		u.uniform_type = RD::UNIFORM_TYPE_TEXTURE;
		RID def_lm = texture_storage->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_2D_ARRAY_WHITE);
		const uint32_t lm_total = scene_state.max_lightmaps * 2;
		for (uint32_t i = 0; i < lm_total; i++) {
			uint32_t cur = i < scene_state.max_lightmaps ? i : i - scene_state.max_lightmaps;
			RID bound = def_lm;
			if (p_render_data && cur < p_render_data->lightmaps->size()) {
				RID base = light_storage->lightmap_instance_get_lightmap((*p_render_data->lightmaps)[cur]);
				RID tex = (i < scene_state.max_lightmaps) ? light_storage->lightmap_get_texture(base) : light_storage->shadowmask_get_texture(base);
				if (tex.is_valid()) {
					bound = texture_storage->texture_get_rd_texture(tex);
				}
			}
			u.append_id(bound);
		}
		r_uniforms.push_back(u);
	}

	{
		RID dtex;
		if (rb.is_valid() && rb->has_texture(RB_SCOPE_BUFFERS, RB_TEX_BACK_DEPTH)) {
			dtex = rb->get_texture(RB_SCOPE_BUFFERS, RB_TEX_BACK_DEPTH);
		} else {
			dtex = texture_storage->texture_rd_get_default(p_is_multiview ? RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_2D_ARRAY_DEPTH : RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_DEPTH);
		}
		r_uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 9, dtex));
	}

	{
		RID ctex = rb_data.is_valid() ? rb->get_back_buffer_texture() : RID();
		if (ctex.is_null()) {
			ctex = texture_storage->texture_rd_get_default(p_is_multiview ? RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_2D_ARRAY_DEPTH : RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_BLACK);
		}
		r_uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 10, ctex));
	}

	{
		RSE::CanvasItemTextureFilter df = RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR_WITH_MIPMAPS;
		switch (decals_get_filter()) {
			case RSE::DECAL_FILTER_NEAREST:
				df = RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST;
				break;
			case RSE::DECAL_FILTER_LINEAR:
				df = RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR;
				break;
			case RSE::DECAL_FILTER_NEAREST_MIPMAPS:
				df = RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST_WITH_MIPMAPS;
				break;
			case RSE::DECAL_FILTER_LINEAR_MIPMAPS:
				df = RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR_WITH_MIPMAPS;
				break;
			case RSE::DECAL_FILTER_NEAREST_MIPMAPS_ANISOTROPIC:
				df = RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST_WITH_MIPMAPS_ANISOTROPIC;
				break;
			case RSE::DECAL_FILTER_LINEAR_MIPMAPS_ANISOTROPIC:
				df = RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR_WITH_MIPMAPS_ANISOTROPIC;
				break;
		}
		r_uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_SAMPLER, 11, p_samplers.get_sampler(df, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED)));
	}

	{
		RSE::CanvasItemTextureFilter pf = RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR_WITH_MIPMAPS;
		switch (light_projectors_get_filter()) {
			case RSE::LIGHT_PROJECTOR_FILTER_NEAREST:
				pf = RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST;
				break;
			case RSE::LIGHT_PROJECTOR_FILTER_LINEAR:
				pf = RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR;
				break;
			case RSE::LIGHT_PROJECTOR_FILTER_NEAREST_MIPMAPS:
				pf = RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST_WITH_MIPMAPS;
				break;
			case RSE::LIGHT_PROJECTOR_FILTER_LINEAR_MIPMAPS:
				pf = RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR_WITH_MIPMAPS;
				break;
			case RSE::LIGHT_PROJECTOR_FILTER_NEAREST_MIPMAPS_ANISOTROPIC:
				pf = RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST_WITH_MIPMAPS_ANISOTROPIC;
				break;
			case RSE::LIGHT_PROJECTOR_FILTER_LINEAR_MIPMAPS_ANISOTROPIC:
				pf = RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR_WITH_MIPMAPS_ANISOTROPIC;
				break;
		}
		r_uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_SAMPLER, 12, p_samplers.get_sampler(pf, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED)));
	}

	p_samplers.append_uniforms(r_uniforms, 13);

#ifdef MODULE_TEXTURE_STREAMING_ENABLED
	{
		RID fb_buf = TextureStreaming::get_singleton()->feedback_buffer_get_uniform_rid();
		if (fb_buf.is_null()) {
			fb_buf = scene_shader.default_vec4_xform_buffer;
		}
		r_uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 25, fb_buf));
	}
#endif

	// Unified Lighting & GI bindings [29, 32..38]:
	// Secondary passes (shadow cascades, RSM, local shadow atlas, material/uv2) pass p_render_data == nullptr;
	// bind neutral read-only defaults there so a shadow/RSM draw list never binds its own attachment parent texture!
	const bool sample_unified_buffers = (p_render_data != nullptr);
	r_uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 29, unified_params_ubo));
	r_uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 32, sample_unified_buffers ? hybrid_gi.get_irradiance_l0_texture() : texture_storage->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_3D_BLACK)));
	r_uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 33, sample_unified_buffers ? hybrid_gi.get_direction_l1_texture() : texture_storage->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_3D_BLACK)));
	r_uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 34, (sample_unified_buffers && current_screen_gi.short_range.is_valid()) ? current_screen_gi.short_range : hybrid_gi.get_fallback_screen_gi_texture()));
	r_uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 35, zbin_light_grid.get_buffer()));
	r_uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 36, (sample_unified_buffers && rb.is_valid() && rb->get_msaa_3d() == RSE::VIEWPORT_MSAA_DISABLED && current_prev_depth_tex.is_valid()) ? current_prev_depth_tex : texture_storage->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_BLACK)));
	r_uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 37, (sample_unified_buffers && current_screen_gi.bent_normal.is_valid()) ? current_screen_gi.bent_normal : hybrid_gi.get_fallback_bent_texture()));
	r_uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 38, (sample_unified_buffers && current_screen_gi.linear_depth.is_valid()) ? current_screen_gi.linear_depth : texture_storage->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_BLACK)));
	r_uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 39, (sample_unified_buffers && world_voxels.is_valid()) ? world_voxels.get_probes() : texture_storage->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_3D_BLACK)));
	r_uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 40, world_voxels.get_geometry(p_voxel_capture)));
	r_uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 41, world_voxels.get_params(p_voxel_capture)));
	r_uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 42, sample_unified_buffers && current_screen_gi.radiance.is_valid() ? current_screen_gi.radiance : texture_storage->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_BLACK)));
	for (int binding = 43; binding <= WaterRenderContract::reflection; ++binding)
		r_uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, binding, texture_storage->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_BLACK)));
	const RID black = texture_storage->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_BLACK);
	r_uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, WaterRenderContract::caustics, sample_unified_buffers && current_water_caustics.is_valid() ? current_water_caustics : black));
	r_uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, WaterRenderContract::height_grid, sample_unified_buffers && current_water_height.is_valid() ? current_water_height : black));
	r_uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, WaterRenderContract::shafts, sample_unified_buffers && current_water_shafts.is_valid() ? current_water_shafts : texture_storage->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_2D_ARRAY_BLACK)));
	r_uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, WaterRenderContract::scene_color_full, black));
	r_uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, WaterRenderContract::wave_field, sample_unified_buffers && current_water_wave.is_valid() ? current_water_wave : black));
	r_uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, WaterRenderContract::reflection_guide, black));
}

void RenderAngeUnified::_build_base_render_pass_uset_key(RenderPassUsetKey &r_key, RID p_shader_rd, RenderListType p_render_list, const RenderDataRD *p_render_data, bool p_is_multiview, RID p_radiance_texture, const RendererRD::MaterialStorage::Samplers &p_samplers, bool p_use_directional_shadow_atlas, uint32_t p_pass_offset, bool p_voxel_capture) {
	RendererRD::TextureStorage *texture_storage = RendererRD::TextureStorage::get_singleton();
	RendererRD::LightStorage *light_storage = RendererRD::LightStorage::get_singleton();

	Ref<RenderBufferDataAngeUnified> rb_data;
	Ref<RenderSceneBuffersRD> rb;
	if (p_render_data && p_render_data->render_buffers.is_valid()) {
		rb = p_render_data->render_buffers;
		if (rb->has_custom_data(RB_SCOPE_ANGE_UNIFIED)) {
			rb_data = rb->get_custom_data(RB_SCOPE_ANGE_UNIFIED);
		}
	}

	if (scene_state.instance_buffer[p_render_list].get_size(0u) == 0u) {
		scene_state.instance_buffer[p_render_list].set_storage_size(0u, INSTANCE_DATA_BUFFER_MIN_SIZE * sizeof(SceneState::InstanceData));
		scene_state.instance_buffer[p_render_list].prepare_for_upload();
	}

	r_key = RenderPassUsetKey{};
	r_key.shader_rd = p_shader_rd;

	const RID def_3d_black = texture_storage->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_3D_BLACK);
	const RID def_2d_black = texture_storage->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_BLACK);
	const RID def_depth = texture_storage->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_DEPTH);
	const RID def_2d_arr_black = texture_storage->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_2D_ARRAY_BLACK);

	for (int eye = 0; eye < 2; eye++) {
		r_key.ap_tex[eye] = p_render_data ? aerial_perspective.get_texture(eye) : def_3d_black;
	}
	r_key.scene_ubo = scene_state.uniform_buffers._get(uint32_t(0u - p_pass_offset));
	r_key.inst_buf = scene_state.instance_buffer[p_render_list]._get(0u);

	r_key.rad = p_radiance_texture.is_valid()
			? p_radiance_texture
			: (is_using_radiance_octmap_array() ? def_2d_arr_black : def_2d_black);
	RID next_rad;
	if (p_render_data && p_render_data->environment.is_valid()) {
		next_rad = sky.sky_get_next_radiance_texture_rd(environment_get_sky(p_render_data->environment), p_render_data->reflection_probe.is_valid());
	}
	r_key.next_rad = next_rad.is_valid() ? next_rad : r_key.rad;

	r_key.ref_tex = (p_render_data && p_render_data->reflection_probe.is_null() && p_render_data->reflection_atlas.is_valid()) ? light_storage->reflection_atlas_get_texture(p_render_data->reflection_atlas) : RID();
	if (r_key.ref_tex.is_null()) {
		r_key.ref_tex = def_2d_arr_black;
	}

	r_key.sh_tex = (p_render_data && p_render_data->shadow_atlas.is_valid()) ? light_storage->shadow_atlas_get_texture(p_render_data->shadow_atlas) : RID();
	if (r_key.sh_tex.is_null()) {
		r_key.sh_tex = def_depth;
	}

	r_key.dsh_tex = (p_use_directional_shadow_atlas && light_storage->directional_shadow_get_texture().is_valid())
			? light_storage->directional_shadow_get_texture()
			: def_depth;
	r_key.dsh_minmax = shadow_tiles.texture_for(r_key.dsh_tex);

	const RID def_lm = texture_storage->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_2D_ARRAY_WHITE);
	const uint32_t lm_count = p_render_data ? (uint32_t)p_render_data->lightmaps->size() : 0u;
	for (uint32_t i = 0; i < MAX_LIGHTMAPS * 2; i++) {
		const uint32_t cur = i < MAX_LIGHTMAPS ? i : i - MAX_LIGHTMAPS;
		RID bound = def_lm;
		if (cur < lm_count) {
			RID base = light_storage->lightmap_instance_get_lightmap((*p_render_data->lightmaps)[cur]);
			RID tex = (i < MAX_LIGHTMAPS) ? light_storage->lightmap_get_texture(base) : light_storage->shadowmask_get_texture(base);
			if (tex.is_valid()) {
				bound = texture_storage->texture_get_rd_texture(tex);
			}
		}
		r_key.lightmaps[i] = bound;
	}

	if (rb.is_valid() && rb->has_texture(RB_SCOPE_BUFFERS, RB_TEX_BACK_DEPTH)) {
		r_key.dtex = rb->get_texture(RB_SCOPE_BUFFERS, RB_TEX_BACK_DEPTH);
	} else {
		r_key.dtex = p_is_multiview ? texture_storage->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_2D_ARRAY_DEPTH) : def_depth;
	}

	r_key.ctex = rb_data.is_valid() ? rb->get_back_buffer_texture() : RID();
	if (r_key.ctex.is_null()) {
		r_key.ctex = p_is_multiview ? texture_storage->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_2D_ARRAY_DEPTH) : def_2d_black;
	}

	RSE::CanvasItemTextureFilter df = RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR_WITH_MIPMAPS;
	switch (decals_get_filter()) {
		case RSE::DECAL_FILTER_NEAREST:
			df = RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST;
			break;
		case RSE::DECAL_FILTER_LINEAR:
			df = RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR;
			break;
		case RSE::DECAL_FILTER_NEAREST_MIPMAPS:
			df = RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST_WITH_MIPMAPS;
			break;
		case RSE::DECAL_FILTER_LINEAR_MIPMAPS:
			df = RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR_WITH_MIPMAPS;
			break;
		case RSE::DECAL_FILTER_NEAREST_MIPMAPS_ANISOTROPIC:
			df = RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST_WITH_MIPMAPS_ANISOTROPIC;
			break;
		case RSE::DECAL_FILTER_LINEAR_MIPMAPS_ANISOTROPIC:
			df = RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR_WITH_MIPMAPS_ANISOTROPIC;
			break;
	}
	r_key.decal_sampler = p_samplers.get_sampler(df, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);

	RSE::CanvasItemTextureFilter pf = RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR_WITH_MIPMAPS;
	switch (light_projectors_get_filter()) {
		case RSE::LIGHT_PROJECTOR_FILTER_NEAREST:
			pf = RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST;
			break;
		case RSE::LIGHT_PROJECTOR_FILTER_LINEAR:
			pf = RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR;
			break;
		case RSE::LIGHT_PROJECTOR_FILTER_NEAREST_MIPMAPS:
			pf = RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST_WITH_MIPMAPS;
			break;
		case RSE::LIGHT_PROJECTOR_FILTER_LINEAR_MIPMAPS:
			pf = RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR_WITH_MIPMAPS;
			break;
		case RSE::LIGHT_PROJECTOR_FILTER_NEAREST_MIPMAPS_ANISOTROPIC:
			pf = RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST_WITH_MIPMAPS_ANISOTROPIC;
			break;
		case RSE::LIGHT_PROJECTOR_FILTER_LINEAR_MIPMAPS_ANISOTROPIC:
			pf = RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR_WITH_MIPMAPS_ANISOTROPIC;
			break;
	}
	r_key.proj_sampler = p_samplers.get_sampler(pf, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
	memcpy(r_key.sampler_rids, p_samplers.rids, sizeof(r_key.sampler_rids));

#ifdef MODULE_TEXTURE_STREAMING_ENABLED
	r_key.fb_buf = TextureStreaming::get_singleton()->feedback_buffer_get_uniform_rid();
	if (r_key.fb_buf.is_null()) {
		r_key.fb_buf = scene_shader.default_vec4_xform_buffer;
	}
#endif

	const bool sample_unified_buffers = (p_render_data != nullptr);
	r_key.unified_ubo = unified_params_ubo;
	r_key.gi_l0 = sample_unified_buffers ? hybrid_gi.get_irradiance_l0_texture() : def_3d_black;
	r_key.gi_l1 = sample_unified_buffers ? hybrid_gi.get_direction_l1_texture() : def_3d_black;
	r_key.short_range = (sample_unified_buffers && current_screen_gi.short_range.is_valid()) ? current_screen_gi.short_range : hybrid_gi.get_fallback_screen_gi_texture();
	r_key.zbin_buf = zbin_light_grid.get_buffer();
	r_key.prev_depth = (sample_unified_buffers && rb.is_valid() && rb->get_msaa_3d() == RSE::VIEWPORT_MSAA_DISABLED && current_prev_depth_tex.is_valid()) ? current_prev_depth_tex : def_2d_black;
	r_key.bent_normal = (sample_unified_buffers && current_screen_gi.bent_normal.is_valid()) ? current_screen_gi.bent_normal : hybrid_gi.get_fallback_bent_texture();
	r_key.lin_depth = (sample_unified_buffers && current_screen_gi.linear_depth.is_valid()) ? current_screen_gi.linear_depth : def_2d_black;
	r_key.voxel_probes = (sample_unified_buffers && world_voxels.is_valid()) ? world_voxels.get_probes() : def_3d_black;
	r_key.voxel_geom = world_voxels.get_geometry(p_voxel_capture);
	r_key.voxel_params = world_voxels.get_params(p_voxel_capture);
	r_key.screen_rad = (sample_unified_buffers && current_screen_gi.radiance.is_valid()) ? current_screen_gi.radiance : def_2d_black;
	r_key.lake_reflection = r_key.water_depth = r_key.water_hiz = r_key.water_radiance = def_2d_black;
	r_key.water_reflection_guide = r_key.water_reflection_resolved = r_key.water_scene_color_full = def_2d_black;
	r_key.water_caustics_map = sample_unified_buffers && current_water_caustics.is_valid() ? current_water_caustics : def_2d_black;
	r_key.water_height_grid = sample_unified_buffers && current_water_height.is_valid() ? current_water_height : def_2d_black;
	r_key.water_wave_field = sample_unified_buffers && current_water_wave.is_valid() ? current_water_wave : def_2d_black;
	r_key.water_shafts = sample_unified_buffers && current_water_shafts.is_valid() ? current_water_shafts : def_2d_arr_black;
}

RID RenderAngeUnified::_resolve_cached_render_pass_uset(const RenderPassUsetKey &p_key, uint32_t p_bucket, const RendererRD::MaterialStorage::Samplers &p_samplers) {
	RD *rd = RD::get_singleton();
	for (int w = 0; w < 2; w++) {
		const RenderPassUsetMemoEntry &me = rp_uset_memo[p_bucket][w];
		if (me.uset.is_valid() && memcmp(&me.key, &p_key, sizeof(p_key)) == 0 && rd->uniform_set_is_valid(me.uset)) {
			return me.uset;
		}
	}

	// Cache miss: populate persistent template (zero Vector<RID> reallocation on binding 6).
	if (!rp_uniform_template_initialized) {
		rp_uniform_template.clear();
		rp_uniform_template.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 27, p_key.ap_tex[0]));
		rp_uniform_template.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 28, p_key.ap_tex[1]));
		rp_uniform_template.push_back(RD::Uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER_DYNAMIC, 0, p_key.scene_ubo));
		rp_uniform_template.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER_DYNAMIC, 1, p_key.inst_buf));
		rp_uniform_template.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 2, p_key.rad));
		rp_uniform_template.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 26, p_key.next_rad));
		rp_uniform_template.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 3, p_key.ref_tex));
		rp_uniform_template.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 4, p_key.sh_tex));
		rp_uniform_template.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 5, p_key.dsh_tex));
		{
			RD::Uniform u;
			u.binding = 6;
			u.uniform_type = RD::UNIFORM_TYPE_TEXTURE;
			for (uint32_t i = 0; i < MAX_LIGHTMAPS * 2; i++) {
				u.append_id(p_key.lightmaps[i]);
			}
			rp_uniform_template.push_back(u);
		}
		rp_uniform_template.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 9, p_key.dtex));
		rp_uniform_template.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 10, p_key.ctex));
		rp_uniform_template.push_back(RD::Uniform(RD::UNIFORM_TYPE_SAMPLER, 11, p_key.decal_sampler));
		rp_uniform_template.push_back(RD::Uniform(RD::UNIFORM_TYPE_SAMPLER, 12, p_key.proj_sampler));
		p_samplers.append_uniforms(rp_uniform_template, 13);
#ifdef MODULE_TEXTURE_STREAMING_ENABLED
		rp_uniform_template.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 25, p_key.fb_buf));
#endif
		rp_uniform_template.push_back(RD::Uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 29, p_key.unified_ubo));
		rp_uniform_template.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 30, p_key.dsh_minmax));
		rp_uniform_template.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 32, p_key.gi_l0));
		rp_uniform_template.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 33, p_key.gi_l1));
		rp_uniform_template.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 34, p_key.short_range));
		rp_uniform_template.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 35, p_key.zbin_buf));
		rp_uniform_template.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 36, p_key.prev_depth));
		rp_uniform_template.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 37, p_key.bent_normal));
		rp_uniform_template.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 38, p_key.lin_depth));
		rp_uniform_template.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 39, p_key.voxel_probes));
		rp_uniform_template.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 40, p_key.voxel_geom));
		rp_uniform_template.push_back(RD::Uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 41, p_key.voxel_params));
		rp_uniform_template.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 42, p_key.screen_rad));
		rp_uniform_template.push_back(RD::Uniform(p_key.water_input.is_valid() ? RD::UNIFORM_TYPE_INPUT_ATTACHMENT : RD::UNIFORM_TYPE_TEXTURE, 43, p_key.water_input.is_valid() ? p_key.water_input : p_key.water_depth));
		rp_uniform_template.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 44, p_key.water_hiz));
		rp_uniform_template.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 45, p_key.water_radiance));
		rp_uniform_template.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 46, p_key.lake_reflection));
		rp_uniform_template.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, WaterRenderContract::reflection, p_key.water_reflection_resolved));
		rp_uniform_template.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, WaterRenderContract::caustics, p_key.water_caustics_map));
		rp_uniform_template.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, WaterRenderContract::height_grid, p_key.water_height_grid));
		rp_uniform_template.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, WaterRenderContract::shafts, p_key.water_shafts));
		rp_uniform_template.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, WaterRenderContract::scene_color_full, p_key.water_scene_color_full));
		rp_uniform_template.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, WaterRenderContract::wave_field, p_key.water_wave_field));
		rp_uniform_template.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, WaterRenderContract::reflection_guide, p_key.water_reflection_guide));
		rp_uniform_template_initialized = true;
	} else {
		uint32_t idx = 0;
		rp_uniform_template[idx++] = RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 27, p_key.ap_tex[0]);
		rp_uniform_template[idx++] = RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 28, p_key.ap_tex[1]);
		rp_uniform_template[idx++] = RD::Uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER_DYNAMIC, 0, p_key.scene_ubo);
		rp_uniform_template[idx++] = RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER_DYNAMIC, 1, p_key.inst_buf);
		rp_uniform_template[idx++] = RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 2, p_key.rad);
		rp_uniform_template[idx++] = RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 26, p_key.next_rad);
		rp_uniform_template[idx++] = RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 3, p_key.ref_tex);
		rp_uniform_template[idx++] = RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 4, p_key.sh_tex);
		rp_uniform_template[idx++] = RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 5, p_key.dsh_tex);
		{
			RD::Uniform &u = rp_uniform_template[idx++];
			for (uint32_t i = 0; i < MAX_LIGHTMAPS * 2; i++) {
				u.set_id(i, p_key.lightmaps[i]);
			}
		}
		rp_uniform_template[idx++] = RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 9, p_key.dtex);
		rp_uniform_template[idx++] = RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 10, p_key.ctex);
		rp_uniform_template[idx++] = RD::Uniform(RD::UNIFORM_TYPE_SAMPLER, 11, p_key.decal_sampler);
		rp_uniform_template[idx++] = RD::Uniform(RD::UNIFORM_TYPE_SAMPLER, 12, p_key.proj_sampler);
		rp_uniform_template[idx++] = RD::Uniform(RD::UNIFORM_TYPE_SAMPLER, 13, p_samplers.rids[RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST][RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED]);
		rp_uniform_template[idx++] = RD::Uniform(RD::UNIFORM_TYPE_SAMPLER, 14, p_samplers.rids[RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR][RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED]);
		rp_uniform_template[idx++] = RD::Uniform(RD::UNIFORM_TYPE_SAMPLER, 15, p_samplers.rids[RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST_WITH_MIPMAPS][RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED]);
		rp_uniform_template[idx++] = RD::Uniform(RD::UNIFORM_TYPE_SAMPLER, 16, p_samplers.rids[RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR_WITH_MIPMAPS][RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED]);
		rp_uniform_template[idx++] = RD::Uniform(RD::UNIFORM_TYPE_SAMPLER, 17, p_samplers.rids[RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST_WITH_MIPMAPS_ANISOTROPIC][RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED]);
		rp_uniform_template[idx++] = RD::Uniform(RD::UNIFORM_TYPE_SAMPLER, 18, p_samplers.rids[RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR_WITH_MIPMAPS_ANISOTROPIC][RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED]);
		rp_uniform_template[idx++] = RD::Uniform(RD::UNIFORM_TYPE_SAMPLER, 19, p_samplers.rids[RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST][RSE::CANVAS_ITEM_TEXTURE_REPEAT_ENABLED]);
		rp_uniform_template[idx++] = RD::Uniform(RD::UNIFORM_TYPE_SAMPLER, 20, p_samplers.rids[RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR][RSE::CANVAS_ITEM_TEXTURE_REPEAT_ENABLED]);
		rp_uniform_template[idx++] = RD::Uniform(RD::UNIFORM_TYPE_SAMPLER, 21, p_samplers.rids[RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST_WITH_MIPMAPS][RSE::CANVAS_ITEM_TEXTURE_REPEAT_ENABLED]);
		rp_uniform_template[idx++] = RD::Uniform(RD::UNIFORM_TYPE_SAMPLER, 22, p_samplers.rids[RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR_WITH_MIPMAPS][RSE::CANVAS_ITEM_TEXTURE_REPEAT_ENABLED]);
		rp_uniform_template[idx++] = RD::Uniform(RD::UNIFORM_TYPE_SAMPLER, 23, p_samplers.rids[RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST_WITH_MIPMAPS_ANISOTROPIC][RSE::CANVAS_ITEM_TEXTURE_REPEAT_ENABLED]);
		rp_uniform_template[idx++] = RD::Uniform(RD::UNIFORM_TYPE_SAMPLER, 24, p_samplers.rids[RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR_WITH_MIPMAPS_ANISOTROPIC][RSE::CANVAS_ITEM_TEXTURE_REPEAT_ENABLED]);
#ifdef MODULE_TEXTURE_STREAMING_ENABLED
		rp_uniform_template[idx++] = RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 25, p_key.fb_buf);
#endif
		rp_uniform_template[idx++] = RD::Uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 29, p_key.unified_ubo);
		rp_uniform_template[idx++] = RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 30, p_key.dsh_minmax);
		rp_uniform_template[idx++] = RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 32, p_key.gi_l0);
		rp_uniform_template[idx++] = RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 33, p_key.gi_l1);
		rp_uniform_template[idx++] = RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 34, p_key.short_range);
		rp_uniform_template[idx++] = RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 35, p_key.zbin_buf);
		rp_uniform_template[idx++] = RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 36, p_key.prev_depth);
		rp_uniform_template[idx++] = RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 37, p_key.bent_normal);
		rp_uniform_template[idx++] = RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 38, p_key.lin_depth);
		rp_uniform_template[idx++] = RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 39, p_key.voxel_probes);
		rp_uniform_template[idx++] = RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 40, p_key.voxel_geom);
		rp_uniform_template[idx++] = RD::Uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 41, p_key.voxel_params);
		rp_uniform_template[idx++] = RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 42, p_key.screen_rad);
		rp_uniform_template[idx++] = RD::Uniform(p_key.water_input.is_valid() ? RD::UNIFORM_TYPE_INPUT_ATTACHMENT : RD::UNIFORM_TYPE_TEXTURE, 43, p_key.water_input.is_valid() ? p_key.water_input : p_key.water_depth);
		rp_uniform_template[idx++] = RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 44, p_key.water_hiz);
		rp_uniform_template[idx++] = RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 45, p_key.water_radiance);
		rp_uniform_template[idx++] = RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 46, p_key.lake_reflection);
		rp_uniform_template[idx++] = RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, WaterRenderContract::reflection, p_key.water_reflection_resolved);
		rp_uniform_template[idx++] = RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, WaterRenderContract::caustics, p_key.water_caustics_map);
		rp_uniform_template[idx++] = RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, WaterRenderContract::height_grid, p_key.water_height_grid);
		rp_uniform_template[idx++] = RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, WaterRenderContract::shafts, p_key.water_shafts);
		rp_uniform_template[idx++] = RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, WaterRenderContract::scene_color_full, p_key.water_scene_color_full);
		rp_uniform_template[idx++] = RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, WaterRenderContract::wave_field, p_key.water_wave_field);
		rp_uniform_template[idx++] = RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, WaterRenderContract::reflection_guide, p_key.water_reflection_guide);
	}

	if (p_key.water_dispatch.is_valid()) {
		rp_uniform_template.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 54, p_key.water_dispatch));
	}
	RID uset = UniformSetCacheRD::get_singleton()->get_cache_vec(p_key.shader_rd, RENDER_PASS_UNIFORM_SET, rp_uniform_template);
	if (p_key.water_dispatch.is_valid()) {
		rp_uniform_template.resize(rp_uniform_template.size() - 1);
	}
	const uint8_t way = rp_uset_memo_next[p_bucket] & 1u;
	rp_uset_memo_next[p_bucket] = way ^ 1u;
	rp_uset_memo[p_bucket][way].key = p_key;
	rp_uset_memo[p_bucket][way].uset = uset;
	return uset;
}

RID RenderAngeUnified::_get_cached_render_pass_uniform_set(RID p_shader_rd, RenderListType p_render_list, const RenderDataRD *p_render_data, bool p_is_multiview, RID p_radiance_texture, const RendererRD::MaterialStorage::Samplers &p_samplers, bool p_use_directional_shadow_atlas, uint32_t p_pass_offset, bool p_voxel_capture) {
	RenderPassUsetKey key;
	_build_base_render_pass_uset_key(key, p_shader_rd, p_render_list, p_render_data, p_is_multiview, p_radiance_texture, p_samplers, p_use_directional_shadow_atlas, p_pass_offset, p_voxel_capture);

	// Fast 2-way ping-pong associative bucket keyed by pass identity + shader so alternating frames hit 100%.
	uint32_t bh = hash_murmur3_one_64(p_shader_rd.get_id());
	bh = hash_murmur3_one_32((uint32_t(p_render_list) << 8) | (p_pass_offset & 0x3Fu) | (p_voxel_capture ? 0x40u : 0u) | (p_use_directional_shadow_atlas ? 0x80u : 0u), bh);
	bh = hash_murmur3_one_64(key.scene_ubo.get_id(), bh);
	const uint32_t bucket = hash_fmix32(bh) & (RP_USET_MEMO_BUCKETS - 1u);

	return _resolve_cached_render_pass_uset(key, bucket, p_samplers);
}

RID RenderAngeUnified::_setup_render_pass_uniform_set(RenderListType p_render_list, const RenderDataRD *p_render_data, bool p_is_multiview, RID p_radiance_texture, const RendererRD::MaterialStorage::Samplers &p_samplers, bool p_use_directional_shadow_atlas, uint32_t p_pass_offset) {
	return _get_cached_render_pass_uniform_set(scene_shader.default_shader_rd, p_render_list, p_render_data, p_is_multiview, p_radiance_texture, p_samplers, p_use_directional_shadow_atlas, p_pass_offset, false);
}

RID RenderAngeUnified::_setup_tile_lighting_pass_uniform_set(const RenderDataRD *p_render_data, bool p_is_multiview, RID p_tile_shader_rd, RID p_radiance_texture, const RendererRD::MaterialStorage::Samplers &p_samplers) {
	const bool use_dir_shadow = (p_render_data != nullptr && p_render_data->directional_light_count > 0);
	return _get_cached_render_pass_uniform_set(p_tile_shader_rd, RENDER_LIST_OPAQUE, p_render_data, p_is_multiview, p_radiance_texture, p_samplers, use_dir_shadow, 0u, false);
}

void RenderAngeUnified::_setup_lightmaps(const RenderDataRD *p_render_data, const PagedArray<RID> &p_lightmaps, const Transform3D &p_cam_transform) {
	RendererRD::LightStorage *light_storage = RendererRD::LightStorage::get_singleton();
	scene_state.lightmaps_used = 0;
	for (int i = 0; i < (int)p_lightmaps.size() && i < (int)scene_state.max_lightmaps; i++) {
		RID lightmap = light_storage->lightmap_instance_get_lightmap(p_lightmaps[i]);
		Basis to_lm = (light_storage->lightmap_instance_get_transform(p_lightmaps[i]).basis.inverse() * p_cam_transform.basis).inverse().transposed();
		RendererRD::MaterialStorage::store_transform_3x3(to_lm, scene_state.lightmaps[i].normal_xform_and_specular_intensity);

		Vector2i sz = light_storage->lightmap_get_light_texture_size(lightmap);
		scene_state.lightmaps[i].texture_size[0] = sz[0];
		scene_state.lightmaps[i].texture_size[1] = sz[1];
		scene_state.lightmaps[i].exposure_normalization = 1.0f;
		scene_state.lightmaps[i].flags = light_storage->lightmap_get_shadowmask_mode(lightmap);
		if (p_render_data->camera_attributes.is_valid()) {
			float baked_exp = light_storage->lightmap_get_baked_exposure_normalization(lightmap);
			float enf = RSG::camera_attributes->camera_attributes_get_exposure_normalization_factor(p_render_data->camera_attributes);
			scene_state.lightmaps[i].exposure_normalization = enf / MAX(baked_exp, 1e-6f);
		}
		scene_state.lightmap_ids[i] = p_lightmaps[i];
		scene_state.lightmap_has_sh[i] = light_storage->lightmap_uses_spherical_harmonics(lightmap);
		scene_state.lightmaps_used++;
	}
	if (scene_state.lightmaps_used > 0) {
		RD::get_singleton()->buffer_update(scene_state.lightmap_buffer, 0, sizeof(LightmapData) * scene_state.lightmaps_used, scene_state.lightmaps);
	}
}

Vector2 RenderAngeUnified::get_shadow_receiver_depths(const Ref<RenderSceneBuffers> &p_buffers, RID p_scenario, uint32_t p_layers, const CameraData &p_camera) {
	Ref<RenderSceneBuffersRD> rb = p_buffers;
	if (rb.is_null() || !rb->has_custom_data(RB_SCOPE_ANGE_UNIFIED)) {
		return Vector2();
	}
	Ref<RenderBufferDataAngeUnified> data = rb->get_custom_data(RB_SCOPE_ANGE_UNIFIED);
	auto &state = data->sdsm;
	const uint64_t frame = RSG::rasterizer->get_frame_number();
	const Transform3D &camera = p_camera.main_transform;
	if (state.scenario != p_scenario || state.layers != p_layers || frame > state.last_view_frame + 1 ||
			state.size != rb->get_internal_size() || state.projection != p_camera.main_projection ||
			state.camera.origin.distance_to(camera.origin) > MAX(real_t(1.0), state.depths.x * 0.5) ||
			state.camera.basis.get_column(2).dot(camera.basis.get_column(2)) < 0.94 ||
			state.camera.basis.get_column(0).dot(camera.basis.get_column(0)) < 0.94) {
		state.generation++;
		state.depths = Vector2();
		state.next_sample_frame = frame;
	}
	state.size = rb->get_internal_size();
	state.scenario = p_scenario;
	state.layers = p_layers;
	state.last_view_frame = frame;
	state.camera = camera;
	state.projection = p_camera.main_projection;
	state.requested = true;
	return state.depths;
}

void RenderAngeUnified::_receive_shadow_depths(const PackedByteArray &p_bytes, const Ref<RenderBufferDataAngeUnified> &p_data, uint64_t p_generation) {
	auto &state = p_data->sdsm;
	if (state.pending_generation == p_generation) {
		state.pending = false;
	}
	if (p_generation != state.generation || p_bytes.size() != 32 * sizeof(float)) {
		return;
	}
	float ranges[32];
	memcpy(ranges, p_bytes.ptr(), sizeof(ranges));
	float near_depth = std::numeric_limits<float>::max();
	float far_depth = 0.0f;
	for (int i = 0; i < 16; i++) {
		near_depth = MIN(near_depth, ranges[i * 2]);
		far_depth = MAX(far_depth, ranges[i * 2 + 1]);
	}
	if (!(near_depth > 0.0f && far_depth >= near_depth)) {
		state.depths = Vector2();
		return;
	}

	// Quarter-octave bins with a dead band. Camera motion inside a bin keeps
	// the cascade projection scale fixed, so the existing texel snapping works.
	for (int i = 0; i < 2; i++) {
		const real_t observation = i == 0 ? near_depth : far_depth;
		real_t &held = state.depths[i];
		if (held == 0.0 || observation < held * 0.84 || observation > held * 1.19) {
			held = Math::pow(2.0, Math::round(Math::log2(observation) * 4.0) * 0.25);
		}
	}
}

void RenderAngeUnified::_sample_shadow_depths(const Ref<RenderBufferDataAngeUnified> &p_data, uint64_t p_frame) {
	auto &state = p_data->sdsm;
	if (state.pending || p_frame < state.next_sample_frame || p_data->allocated_views != 1) {
		return;
	}

	RD *rd = RD::get_singleton();
	if (sdsm_version.is_null()) {
		Vector<String> variants;
		variants.push_back("");
		sdsm_shader.initialize(variants);
		sdsm_version = sdsm_shader.version_create();
		sdsm_pipeline = rd->compute_pipeline_create(sdsm_shader.version_get_shader(sdsm_version, 0));
	}
	if (state.buffer.is_null()) {
		state.buffer = rd->storage_buffer_create(32 * sizeof(float));
	}
	const RID sampler = RendererRD::MaterialStorage::get_singleton()->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
	const RID depth = p_data->gbuf_depth[p_data->last_valid_depth_ping];
	const RID set = UniformSetCacheRD::get_singleton()->get_cache(sdsm_shader.version_get_shader(sdsm_version, 0), 0,
			RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0, Vector<RID>({ sampler, depth })),
			RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1, state.buffer));
	const Projection inverse = p_data->screen_history.projection.inverse();
	const float inverse_z[4] = { float(inverse[2][2]), float(inverse[3][2]), float(inverse[2][3]), float(inverse[3][3]) };
	RD::ComputeListID cl = rd->compute_list_begin();
	rd->compute_list_bind_compute_pipeline(cl, sdsm_pipeline);
	rd->compute_list_bind_uniform_set(cl, set, 0);
	rd->compute_list_set_push_constant(cl, inverse_z, sizeof(inverse_z));
	rd->compute_list_dispatch(cl, 4, 4, 1);
	rd->compute_list_end();
	state.next_sample_frame = p_frame + 8;
	state.pending_generation = state.generation;
	state.pending = rd->buffer_get_data_async(state.buffer, callable_mp_static(&RenderAngeUnified::_receive_shadow_depths).bind(p_data, state.generation)) == OK;
}

/* Unified Pre-Opaque Orchestration: D32 Directional PSSM + Local Shadows + Z-Bin Light Grid + Hybrid GI */

AABB RenderAngeUnified::get_world_probe_region(const Ref<RenderSceneBuffers> &p_buffers, RID p_scenario, RID p_environment, uint32_t p_layers, const Vector3 &p_camera) {
	const auto quality = RendererEnvironmentStorage::get_singleton()->environment_get_unified_lighting(p_environment);
	const bool reflections = world_voxels.wants_reflections(quality.world_reflections) &&
			(!is_environment(p_environment) || environment_get_reflection_source(p_environment) != RSE::ENV_REFLECTION_SOURCE_DISABLED);
	if (!quality.voxel_visibility && !quality.world_bounce && !reflections) {
		world_voxels.invalidate_for(p_buffers->get_instance_id());
		return AABB();
	}
	return world_voxels.request_region(p_buffers->get_instance_id(), p_scenario, p_environment, p_layers, p_camera,
			RSG::rasterizer->get_frame_number(), quality.world_rays, quality.world_refresh_frames, reflections);
}

void RenderAngeUnified::_update_directional_shadow_tiles(const RenderDataRD *p_render_data, bool p_directional_reused) {
	auto *light_storage = RendererRD::LightStorage::get_singleton();
	const RID atlas = light_storage->directional_shadow_get_texture();
	RD *rd = RD::get_singleton();
	const uint32_t usage = RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT;
	if (atlas.is_null()) {
		return;
	}
	if (shadow_tiles.version.is_null()) {
		if (!rd->texture_is_format_supported_for_usage(RD::DATA_FORMAT_R32G32_SFLOAT, usage)) {
			return;
		}
		shadow_tiles.shader.initialize({ "", "#define DILATE\n" });
		shadow_tiles.version = shadow_tiles.shader.version_create();
		for (int i = 0; i < 2; i++) {
			RID shader = shadow_tiles.shader.version_get_shader(shadow_tiles.version, i);
			if (shader.is_valid()) {
				shadow_tiles.pipelines[i] = rd->compute_pipeline_create(shader);
			}
		}
	}
	if (shadow_tiles.pipelines[0].is_null() || shadow_tiles.pipelines[1].is_null()) {
		return;
	}

	const Size2i atlas_size = rd->texture_size(atlas);
	const Size2i size((atlas_size.x + 7) / 8, (atlas_size.y + 7) / 8);
	if (shadow_tiles.size != size || shadow_tiles.raw.is_null() || shadow_tiles.dilated.is_null()) {
		shadow_tiles.source_atlas = RID();
		for (RID rid : { shadow_tiles.raw, shadow_tiles.dilated }) {
			if (rid.is_valid()) {
				rd->free_rid(rid);
			}
		}
		RD::TextureFormat format;
		format.format = RD::DATA_FORMAT_R32G32_SFLOAT;
		format.usage_bits = usage;
		format.width = size.x;
		format.height = size.y;
		shadow_tiles.raw = rd->texture_create(format, RD::TextureView());
		shadow_tiles.dilated = rd->texture_create(format, RD::TextureView());
		shadow_tiles.size = size;
	}
	if (shadow_tiles.raw.is_null() || shadow_tiles.dilated.is_null()) {
		return;
	}

	struct {
		Size2i atlas_last;
		Size2i tile_size;
		Size2i quadrant_tiles;
	} pc = { atlas_size - Size2i(1, 1), size, size };
	static_assert(sizeof(pc) == 24);

	// Only isolate exact tile-aligned halves when the sampler also clamps to them.
	// Match its split epsilon even for nearly coincident cascade distances.
	if (p_render_data->directional_light_count == 1 && !active_ubo_cpu.sdsm_active) {
		const RID light = p_render_data->render_shadows[p_render_data->directional_shadows[0]].light;
		const auto mode = light_storage->light_directional_get_shadow_mode(light_storage->light_instance_get_base_light(light));
		if (mode != RSE::LIGHT_DIRECTIONAL_SHADOW_ORTHOGONAL && light_storage->light_instance_get_directional_rect(light) == Rect2(Vector2(), atlas_size)) {
			const bool four = mode == RSE::LIGHT_DIRECTIONAL_SHADOW_PARALLEL_4_SPLITS;
			const float end = light_storage->light_instance_get_directional_shadow_split(light, four ? 3 : 1) - 1e-3f;
			if (atlas_size.y % 16 == 0 && light_storage->light_instance_get_directional_shadow_split(light, 0) < end &&
					(!four || (atlas_size.x % 16 == 0 && light_storage->light_instance_get_directional_shadow_split(light, 1) < end))) {
				pc.quadrant_tiles = Size2i(four ? size.x / 2 : size.x, size.y / 2);
			}
		}
	}

	// The two kernels depend only on atlas contents and these three push constants.
	// The atlas RID fixes its extent. Even on a hit the per-view UBO needs restoring.
	if (!p_directional_reused || shadow_tiles.source_atlas != atlas || shadow_tiles.quadrant_tiles != pc.quadrant_tiles) {
		shadow_tiles.source_atlas = RID();
		const RID sampler = RendererRD::MaterialStorage::get_singleton()->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
		RID sets[2];
		for (int i = 0; i < 2; i++) {
			sets[i] = UniformSetCacheRD::get_singleton()->get_cache(shadow_tiles.shader.version_get_shader(shadow_tiles.version, i), 0,
					RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0, { sampler, i == 0 ? atlas : shadow_tiles.raw }),
					RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 1, i == 0 ? shadow_tiles.raw : shadow_tiles.dilated));
			if (sets[i].is_null()) {
				return;
			}
		}

		RD::ComputeListID cl = rd->compute_list_begin();
		if (cl == RD::INVALID_ID) {
			return;
		}
		rd->compute_list_bind_compute_pipeline(cl, shadow_tiles.pipelines[0]);
		rd->compute_list_set_push_constant(cl, &pc, sizeof(pc));
		rd->compute_list_bind_uniform_set(cl, sets[0], 0);
		rd->compute_list_dispatch(cl, size.x, size.y, 1);
		rd->compute_list_add_barrier(cl);
		rd->compute_list_bind_compute_pipeline(cl, shadow_tiles.pipelines[1]);
		rd->compute_list_set_push_constant(cl, &pc, sizeof(pc));
		rd->compute_list_bind_uniform_set(cl, sets[1], 0);
		rd->compute_list_dispatch_threads(cl, size.x, size.y, 1);
		rd->compute_list_end();
		shadow_tiles.source_atlas = atlas;
		shadow_tiles.quadrant_tiles = pc.quadrant_tiles;
	}
	shadow_tiles.active = true;
	// The per-view zero initialization leaves the fallback indexed at (0, 0).
	active_ubo_cpu.shadow_dimensions[0] = atlas_size.x;
	active_ubo_cpu.shadow_dimensions[1] = atlas_size.y;
	active_ubo_cpu.shadow_dimensions[2] = size.x - 1;
	active_ubo_cpu.shadow_dimensions[3] = size.y - 1;
}

void RenderAngeUnified::_render_scene_shadows(RenderDataRD *p_render_data, RID p_primary_sun, const Vector3 &p_sun_direction) {
	auto *light_storage = RendererRD::LightStorage::get_singleton();
	const Transform3D &cam_xform = p_render_data->scene_data->cam_transform;
	// 3. Partition & Render Frustum-Fitted D32_SFLOAT Directional PSSM Cascades + Local Shadows + 128x128 RSM:
	p_render_data->cube_shadows.clear();
	p_render_data->shadows.clear();
	p_render_data->directional_shadows.clear();

	LocalVector<RenderGeometryInstance *> dir_casters_static;
	const uint64_t visit_tag = ++caster_visit_counter;

	for (int i = 0; i < p_render_data->render_shadow_count; i++) {
		RID li = p_render_data->render_shadows[i].light;
		RID base = light_storage->light_instance_get_base_light(li);
		RSE::LightType ltype = light_storage->light_get_type(base);

		if (ltype == RSE::LIGHT_DIRECTIONAL) {
			p_render_data->directional_shadows.push_back(i);
			if (li == p_primary_sun) {
				const auto &src_arr = p_render_data->render_shadows[i].instances;
				for (uint32_t j = 0; j < src_arr.size(); j++) {
					GeometryInstanceAngeUnified *inst = static_cast<GeometryInstanceAngeUnified *>(src_arr[j]);
					if (inst->pvsc_visit_tag == visit_tag) {
						continue;
					}
					inst->pvsc_visit_tag = visit_tag;
					if (!inst->data->skeleton.is_valid()) {
						dir_casters_static.push_back(inst);
					}
				}
			}
		} else if (ltype == RSE::LIGHT_OMNI && light_storage->light_omni_get_shadow_mode(base) == RSE::LIGHT_OMNI_SHADOW_CUBE) {
			p_render_data->cube_shadows.push_back(i);
		} else {
			p_render_data->shadows.push_back(i);
		}
	}

	const float lod_distance_multiplier = p_render_data->scene_data->cam_projection.get_lod_multiplier();

	for (const int &index : p_render_data->cube_shadows) {
		_render_shadow_pass(p_render_data->render_shadows[index].light, p_render_data->shadow_atlas, p_render_data->render_shadows[index].pass, p_render_data->render_shadows[index].instances, lod_distance_multiplier, p_render_data->scene_data->screen_mesh_lod_threshold, true, true, true, p_render_data->render_info, cam_xform);
	}

	if (!p_render_data->directional_shadows.is_empty()) {
		light_storage->update_directional_shadow_atlas();
	} else {
		directional_shadow_cache.valid = false;
	}

	const bool sun_casts_rsm = p_primary_sun.is_valid() && !dir_casters_static.is_empty();
	if (!sun_casts_rsm && p_render_data->reflection_probe.is_null()) {
		hybrid_gi.invalidate_rsm();
	}
	const bool want_rsm = sun_casts_rsm && hybrid_gi.should_refresh_rsm(cam_xform.origin, p_sun_direction, RSG::rasterizer->get_frame_number());

	if (!p_render_data->directional_shadows.is_empty() || !p_render_data->shadows.is_empty() || want_rsm) {
		_render_shadow_begin();

		for (uint32_t i = 0; i < p_render_data->directional_shadows.size(); i++) {
			int didx = p_render_data->directional_shadows[i];
			_render_shadow_pass(p_render_data->render_shadows[didx].light, p_render_data->shadow_atlas, p_render_data->render_shadows[didx].pass, p_render_data->render_shadows[didx].instances, lod_distance_multiplier, p_render_data->scene_data->screen_mesh_lod_threshold, false, i == p_render_data->directional_shadows.size() - 1, false, p_render_data->render_info, cam_xform);
		}

		for (uint32_t i = 0; i < p_render_data->shadows.size(); i++) {
			int sidx = p_render_data->shadows[i];
			_render_shadow_pass(p_render_data->render_shadows[sidx].light, p_render_data->shadow_atlas, p_render_data->render_shadows[sidx].pass, p_render_data->render_shadows[sidx].instances, lod_distance_multiplier, p_render_data->scene_data->screen_mesh_lod_threshold, i == 0 && p_render_data->directional_shadows.is_empty(), i == p_render_data->shadows.size() - 1 && !want_rsm, true, p_render_data->render_info, cam_xform);
		}

		Projection rsm_proj;
		Transform3D rsm_xform;
		PagedArray<RenderGeometryInstance *> page_instances;
		if (want_rsm) {
			page_instances.set_page_pool(&scratch_page_pool);
			hybrid_gi.prepare_rsm_view(cam_xform.origin, p_sun_direction, rsm_proj, rsm_xform);
			page_instances.clear();
			const AABB rsm_box(cam_xform.origin - Vector3(64, 64, 64), Vector3(128, 128, 128));
			for (uint32_t k = 0; k < dir_casters_static.size(); k++) {
				GeometryInstanceAngeUnified *inst = static_cast<GeometryInstanceAngeUnified *>(dir_casters_static[k]);
				if (rsm_box.intersects(inst->transformed_aabb)) {
					page_instances.push_back(inst);
				}
			}
			_render_shadow_append(
					hybrid_gi.get_rsm_framebuffer(),
					page_instances,
					rsm_proj,
					rsm_xform,
					256.0f,
					0.0f,
					0.0f,
					false,
					false,
					true,
					lod_distance_multiplier * 2.0f,
					MAX(p_render_data->scene_data->screen_mesh_lod_threshold, 0.05f),
					Rect2i(),
					true,
					true,
					true,
					true,
					nullptr,
					cam_xform,
					false,
					0,
					PASS_MODE_RSM);
		}

		if (want_rsm) {
			page_instances.reset();
		}
		_render_shadow_process();
		const bool directional_reused = _render_shadow_end(p_render_data->render_buffers,
				RendererEnvironmentStorage::get_singleton()->environment_get_unified_lighting(p_render_data->environment).far_leaf_cutout,
				p_render_data->directional_shadows.size());

		if (!p_render_data->directional_shadows.is_empty() && p_render_data->directional_light_soft_shadows &&
				light_storage->has_directional_shadows(p_render_data->directional_light_count)) {
			_update_directional_shadow_tiles(p_render_data, directional_reused);
		}

		if (want_rsm) {
			hybrid_gi.mark_rsm_rendered(cam_xform.origin, p_sun_direction, rsm_proj, rsm_xform);
		}
	}
}

RenderAngeUnified::TileLightFeatures RenderAngeUnified::_build_unified_lighting_and_shadows(RenderDataRD *p_render_data, Ref<RenderBufferDataAngeUnified> p_rb_data, bool p_is_reflection_probe, const Color &p_default_bg_color, const Color &p_flat_reflection, bool p_water, bool p_has_water, bool p_time_water) {
	RendererRD::LightStorage *light_storage = RendererRD::LightStorage::get_singleton();
	const uint64_t frame = RSG::rasterizer->get_frame_number();

	const auto quality = RendererEnvironmentStorage::get_singleton()->environment_get_unified_lighting(p_render_data->environment);
	memset(&active_ubo_cpu, 0, sizeof(AngeUnifiedParamsUBO));
	light_storage->fill_directional_soft_cone_radii(p_render_data->directional_light_count, active_ubo_cpu.dir_soft_cone_radius, 8);
	WaterNearSource near_source;
	if (!p_is_reflection_probe && p_render_data->render_buffers.is_valid()) {
		const auto view = get_viewport_water_medium(p_render_data->render_buffers->get_render_target(), &near_source);
		active_ubo_cpu.water_view = view.optics;
		active_ubo_cpu.water_profile = view.profile;
		// The profile projection publishes final viewport bounds in control.yz.
		// Supply the same values for views that do not dispatch that compute pass.
		auto &profile = active_ubo_cpu.water_profile;
		if (view.optics.extinction[3] != 0.0f && (profile.control[0] <= 0.5f || p_rb_data.is_null())) {
			profile.set_distance_bounds(view.optics.waterline);
		}
	}
	const WaterBudgetGovernor budget = !p_is_reflection_probe && p_rb_data.is_valid() ? p_rb_data->draw_budget : WaterBudgetGovernor();
	const int tier = quality.resolved_water_tier();
	const bool rt_active = !p_is_reflection_probe && p_has_water && budget.pyramid.active && water_rt.get_tlas().is_valid();
	active_ubo_cpu.water_budget[0] = rt_active ? 8 : budget.ssr_steps();
	active_ubo_cpu.water_budget[1] = tier == 0 ? -1.0f : float(budget.budget_level);
	active_ubo_cpu.water_budget[2] = budget.budget_level < 2;
	active_ubo_cpu.water_budget[3] = budget.budget_level >= 3 ? 2.0f : 1.0f;
	active_ubo_cpu.water_tier_flags[0] = float(tier);
	// Numeric bit mask: bit 0 enables refraction dispersion, bit 1 enables glints, bit 4 selects a built TLAS for this view.
	active_ubo_cpu.water_tier_flags[1] = float((tier >= 2 && budget.pyramid.active && budget.budget_level < 2 ? 1 : 0) | (budget.budget_level < 3 ? 2 : 0) | (rt_active ? 16 : 0));
	active_ubo_cpu.water_tier_flags[2] = quality.water_reflection_scale;
	current_water_caustics = RID();
	current_water_wave = RID();
	current_water_height = RID();
	current_water_shafts = RID();
	sky.sky_scene_state.water_shafts = RID();
	sky.sky_scene_state.water_caustics = RID();
	const auto &medium = active_ubo_cpu.water_view;
	if (!medium.extinction[3]) active_ubo_cpu.water_reflection_params[3] = medium.scatter[3];
	active_ubo_cpu.flat_reflection[0] = p_flat_reflection.r;
	active_ubo_cpu.flat_reflection[1] = p_flat_reflection.g;
	active_ubo_cpu.flat_reflection[2] = p_flat_reflection.b;
	active_ubo_cpu.sdsm_active = !p_is_reflection_probe && p_rb_data.is_valid() && p_rb_data->sdsm.requested && p_rb_data->sdsm.depths.x > 0.0;
	current_screen_gi = {};
	current_prev_depth_tex = RID();
	shadow_tiles.active = false;

	if (p_is_reflection_probe || p_rb_data.is_null()) {
		if (p_is_reflection_probe && p_render_data->render_shadow_count > 0) {
			_render_scene_shadows(p_render_data, RID(), Vector3());
		}
		// Cubemap faces may read a completed M2 volume from the same scenario.
		// Screen histories and other reflection probes are never sources here.
		if (p_is_reflection_probe && quality.world_bounce && world_voxels.is_valid() && world_voxels.matches_reflection(light_storage->reflection_probe_instance_get_atlas(p_render_data->reflection_probe), p_render_data->environment)) {
			RID probe = light_storage->reflection_probe_instance_get_probe(p_render_data->reflection_probe);
			const uint32_t mask = light_storage->reflection_probe_get_cull_mask(probe);
			if (world_voxels.matches_layers(mask) && world_probe_gain > 0.0f) {
				const Vector3 origin = world_voxels.get_bounds().position;
				for (int k = 0; k < 3; k++) {
					active_ubo_cpu.gi_cascade_origin_inv_step[0][k] = origin[k];
				}
				active_ubo_cpu.gi_cascade_origin_inv_step[0][3] = 1.0f;
				active_ubo_cpu.gi_cascade_scroll_offset[0][0] = 1.0f;
				active_ubo_cpu.gi_params0[0] = world_probe_gain;
			}
		}
		RD::get_singleton()->buffer_update(unified_params_ubo, 0, sizeof(AngeUnifiedParamsUBO), &active_ubo_cpu);
		return {};
	}

	Ref<RenderSceneBuffersRD> rb = p_render_data->render_buffers;
	p_rb_data->ensure_allocated(rb->get_base_data_format());
	current_prev_depth_tex = (p_rb_data->prev_frame_valid && rb->get_view_count() == 1) ? p_rb_data->last_resolved_depth : RID();

	const Transform3D &cam_xform = p_render_data->scene_data->cam_transform;
	const Transform3D view_inv_xform = cam_xform.affine_inverse();
	const Projection &cam_proj = p_render_data->scene_data->cam_projection;

	// 1. Gather primary DirectionalLight (for RSM GI) + up to 128 Z-Binned Local Lights:
	RID primary_sun_instance;
	Vector3 sun_dir_to_light(0.35f, 0.85f, 0.38f);
	sun_dir_to_light.normalize();
	Color sun_illuminance(0, 0, 0, 1);

	TileLightFeatures lights;
	zbin_view = view_inv_xform;
	scratch_zbin_entries.clear();
	Plane sides[4];
	bool have_sides = false;
	for (uint32_t i = 0; i < p_render_data->lights->size(); i++) {
		RID li = (*p_render_data->lights)[i];
		RID base = light_storage->light_instance_get_base_light(li);
		RSE::LightType ltype = light_storage->light_get_type(base);

		if (ltype == RSE::LIGHT_DIRECTIONAL) {
			if (light_storage->light_directional_get_sky_mode(base) != RSE::LIGHT_DIRECTIONAL_SKY_MODE_SKY_ONLY) {
				if (light_storage->light_get_param(base, RSE::LIGHT_PARAM_SIZE) > 0.0f) {
					lights.directional_size = true;
					lights.has_light_size = true;
				}
				if (primary_sun_instance.is_null()) {
					primary_sun_instance = li;
					Transform3D lxform = light_storage->light_instance_get_base_transform(li);
					sun_dir_to_light = lxform.basis.xform(Vector3(0, 0, 1)).normalized();
					Color lcol = light_storage->light_get_color(base).srgb_to_linear();
					float lenergy = light_storage->light_get_param(base, RSE::LIGHT_PARAM_ENERGY);
					if (is_using_physical_light_units()) {
						lenergy *= light_storage->light_get_param(base, RSE::LIGHT_PARAM_INTENSITY);
					} else {
						lenergy *= Math::PI;
					}
					if (p_render_data->camera_attributes.is_valid()) {
						lenergy *= RSG::camera_attributes->camera_attributes_get_exposure_normalization_factor(p_render_data->camera_attributes);
					}
					sun_illuminance = Color(lcol.r * lenergy, lcol.g * lenergy, lcol.b * lenergy, 1.0f);
				}
			}
			continue;
		}

		RendererRD::ForwardIDType fid_type = RendererRD::FORWARD_ID_MAX;
		uint32_t type_code = 0;
		float extra_rad = 0.0f;
		if (ltype == RSE::LIGHT_OMNI) {
			fid_type = RendererRD::FORWARD_ID_TYPE_OMNI_LIGHT;
			type_code = 0u;
		} else if (ltype == RSE::LIGHT_SPOT) {
			fid_type = RendererRD::FORWARD_ID_TYPE_SPOT_LIGHT;
			type_code = 1u;
		} else if (ltype == RSE::LIGHT_AREA) {
			fid_type = RendererRD::FORWARD_ID_TYPE_AREA_LIGHT;
			type_code = 2u;
			extra_rad = light_storage->light_area_get_size(base).length() * 0.5f;
		} else {
			continue;
		}

		RendererRD::ForwardID fid = light_storage->light_instance_get_forward_id(li);
		const auto &alloc = forward_id_storage_unified->forward_id_allocators[fid_type];
		if ((uint32_t)fid >= alloc.last_pass.size() || alloc.last_pass[fid] != frame) {
			continue;
		}
		// Forward draws also use paired lights outside the grid. Atlas availability
		// and distance fade can only reduce the uploaded shadow opacity.
		if (!lights.punctual_shadows && quality.local_shadows && ltype != RSE::LIGHT_AREA &&
				light_storage->light_has_shadow(base) && light_storage->light_get_param(base, RSE::LIGHT_PARAM_SHADOW_OPACITY) > 0.001f) {
			lights.punctual_shadows = true;
		}
		uint32_t buf_idx = alloc.map[fid];
		Transform3D lxform = light_storage->light_instance_get_base_transform(li);
		Vector3 vpos = view_inv_xform.xform(lxform.origin);
		float rad = MAX(0.05f, light_storage->light_get_param(base, RSE::LIGHT_PARAM_RANGE) + extra_rad);
		float vz = -vpos.z;
		if (vz + rad < p_render_data->scene_data->z_near || vz - rad > p_render_data->scene_data->z_far) {
			continue;
		}

		ZBinLightGrid::LightEntry entry;
		entry.packed_type_and_index = (type_code << 30u) | (buf_idx & 0x3FFFFFFFu);
		entry.cull_mask = light_storage->light_instance_get_cull_mask(li);
		entry.view_pos = vpos;
		entry.radius = rad;
		entry.min_view_z = MAX(0.01f, vz - rad);
		entry.max_view_z = vz + rad;
		scratch_zbin_entries.push_back(entry);
		lights.types |= 1u << type_code;
		// Scene culling tests AABBs and allows ignore_all_culling. Refine the tile
		// specialization with the jittered frustum, retaining grid order and the
		// original 128-light selection for custom water shaders.
		if (ltype == RSE::LIGHT_AREA || p_render_data->scene_data->view_count > 1) {
			lights.visible_types |= 1u << type_code;
		} else if (!(lights.visible_types & (1u << type_code))) {
			if (!have_sides) {
				const Projection projection = p_render_data->scene_data->get_cam_projection();
				for (int j = 0; j < 4; j++) {
					sides[j] = projection.get_projection_plane(Projection::Planes(Projection::PLANE_LEFT + j));
				}
				have_sides = true;
			}
			const real_t padded_radius = rad + CMP_EPSILON * MAX(real_t(1), vpos.length());
			if (sides[0].distance_to(vpos) <= padded_radius && sides[1].distance_to(vpos) <= padded_radius &&
					sides[2].distance_to(vpos) <= padded_radius && sides[3].distance_to(vpos) <= padded_radius) {
				lights.visible_types |= 1u << type_code;
			}
		}
		if (light_storage->light_get_param(base, RSE::LIGHT_PARAM_SIZE) > 0.0f) {
			lights.has_light_size = true;
		}
		if (ltype == RSE::LIGHT_AREA && light_storage->light_area_get_texture(base).is_valid()) {
			lights.area_texture = true;
		}
		if (ltype != RSE::LIGHT_AREA && light_storage->light_get_projector(base).is_valid()) {
			lights.projector = true;
		} else if (ltype == RSE::LIGHT_AREA && light_storage->light_has_shadow(base)) {
			lights.area_shadows = true;
			lights.has_light_size = true;
		}
	}

	zbin_light_grid.build(
			rb->get_internal_size(),
			cam_proj,
			view_inv_xform,
			p_render_data->scene_data->z_near,
			p_render_data->scene_data->z_far,
			scratch_zbin_entries.ptr(),
			scratch_zbin_entries.size(),
			active_ubo_cpu);

	// 2. Collect Skinned Character Capsules (<= 16) for Grounded Shoe/Foot Ambient AO:
	uint32_t capsule_count = 0;
	if (quality.capsule_shadows) {
		for (uint32_t i = 0; i < scratch_skinned_instances.size() && capsule_count < ANGE_MAX_CAPSULE_SHADOWS; i++) {
			GeometryInstanceAngeUnified *inst = scratch_skinned_instances[i];
			const AABB &wb = inst->transformed_aabb;
			if (wb.size.length_squared() < 0.01f || wb.size.length_squared() > 400.0f) {
				continue;
			}
			float d2 = wb.get_center().distance_squared_to(cam_xform.origin);
			if (d2 < 2500.0f) {
				float rad = CLAMP(MIN(wb.size.x, wb.size.z) * 0.32f, 0.12f, 0.85f);
				Vector3 bottom(wb.position.x + wb.size.x * 0.5f, wb.position.y + rad, wb.position.z + wb.size.z * 0.5f);
				Vector3 top(bottom.x, MAX(bottom.y + 0.1f, wb.position.y + wb.size.y - rad), bottom.z);
				active_ubo_cpu.capsule_p0_radius[capsule_count][0] = bottom.x;
				active_ubo_cpu.capsule_p0_radius[capsule_count][1] = bottom.y;
				active_ubo_cpu.capsule_p0_radius[capsule_count][2] = bottom.z;
				active_ubo_cpu.capsule_p0_radius[capsule_count][3] = rad;
				active_ubo_cpu.capsule_p1_strength[capsule_count][0] = top.x;
				active_ubo_cpu.capsule_p1_strength[capsule_count][1] = top.y;
				active_ubo_cpu.capsule_p1_strength[capsule_count][2] = top.z;
				active_ubo_cpu.capsule_p1_strength[capsule_count][3] = 0.65f;
				capsule_count++;
			}
		}
	}
	active_ubo_cpu.capsule_and_zbin_counts[0] = capsule_count;

	RENDER_TIMESTAMP("Unified Shadows & RSM");
	_render_scene_shadows(p_render_data, quality.world_bounce ? primary_sun_instance : RID(), sun_dir_to_light);

	if (p_render_data->render_sdfgi_region_count > 0) {
		RENDER_TIMESTAMP("World Voxel Capture");
		uint32_t sun_mask = 0;
		Color indirect_sun = sun_illuminance;
		if (primary_sun_instance.is_valid()) {
			RID base = light_storage->light_instance_get_base_light(primary_sun_instance);
			sun_mask = light_storage->light_get_cull_mask(base);
			indirect_sun *= light_storage->light_get_param(base, RSE::LIGHT_PARAM_INDIRECT_ENERGY) * (light_storage->light_is_negative(base) ? -1.0f : 1.0f);
		}
		world_voxels.begin_capture(p_render_data, sun_dir_to_light, indirect_sun, sun_mask, is_using_physical_light_units());
		const auto &region = p_render_data->render_sdfgi_regions[0].instances;
		const Vector3 center = world_voxels.get_bounds(true).get_center();
		Projection projection;
		projection.set_orthogonal(-16, 16, -16, 16, 0.05, 33.0);
		_render_shadow_begin();
		for (int axis = 0; axis < 3; axis++) {
			Vector3 z;
			z[axis] = 1.0;
			Vector3 up = axis == 1 ? Vector3(0, 0, 1) : Vector3(0, 1, 0);
			Transform3D capture(Basis::looking_at(-z, up), center + 16.5 * z);
			_render_shadow_append(world_voxels.get_framebuffer(), region, projection, capture, 33.0f, 0, 0, false, false, false,
					1.0f, 0.0f, Rect2i(), true, true, true, true, nullptr, cam_xform, false, axis, PASS_MODE_VOXEL);
		}
		_render_shadow_process();
		_render_shadow_end(Ref<RenderSceneBuffersRD>());
	}
	RENDER_TIMESTAMP("World Voxel Integrate");
	world_voxels.integrate(frame);

	// 4. Update Zero-Bake Real-Time Hybrid GI (3-Cascade World Probes + Quarter-Res Screen Probes & Contact AO):
	Color flat_ambient = p_default_bg_color.srgb_to_linear();
	const bool enable_gi = quality.world_bounce;
	const bool world_reflections = world_voxels.wants_reflections(quality.world_reflections) &&
			(!is_environment(p_render_data->environment) || environment_get_reflection_source(p_render_data->environment) != RSE::ENV_REFLECTION_SOURCE_DISABLED);
	float ssao_radius = 1.35f;
	float ssao_intensity = 1.35f;

	if (is_environment(p_render_data->environment)) {
		RSE::EnvironmentBG bg = environment_get_background(p_render_data->environment);
		RSE::EnvironmentAmbientSource amb_src = environment_get_ambient_source(p_render_data->environment);
		// Match scene-data ambient source selection for the outer cascades.
		// The sky octmap has its own visibility integral in the lighting pass.
		flat_ambient = Color(0, 0, 0);
		if (amb_src == RSE::ENV_AMBIENT_SOURCE_BG && (bg == RSE::ENV_BG_COLOR || bg == RSE::ENV_BG_CLEAR_COLOR)) {
			const Color background = bg == RSE::ENV_BG_COLOR ? environment_get_bg_color(p_render_data->environment) : p_default_bg_color;
			flat_ambient = background.srgb_to_linear() * environment_get_bg_energy_multiplier(p_render_data->environment);
		} else if (amb_src == RSE::ENV_AMBIENT_SOURCE_COLOR) {
			flat_ambient = environment_get_ambient_light(p_render_data->environment).srgb_to_linear() * environment_get_ambient_light_energy(p_render_data->environment);
		}

		if (RendererEnvironmentStorage::get_singleton()->environment_get_ssao_enabled(p_render_data->environment)) {
			ssao_radius = CLAMP(RendererEnvironmentStorage::get_singleton()->environment_get_ssao_radius(p_render_data->environment), 0.25f, 4.0f);
			ssao_intensity = CLAMP(RendererEnvironmentStorage::get_singleton()->environment_get_ssao_intensity(p_render_data->environment), 0.2f, 3.0f);
		}
	}

	hybrid_gi.update_world_and_screen_probes(
			rb,
			cam_xform,
			world_voxels.is_valid() ? world_voxels.get_bounds() : AABB(),
			p_rb_data->screen_history,
			sun_dir_to_light,
			sun_illuminance,
			flat_ambient,
			flat_ambient,
			quality,
			world_reflections,
			enable_gi,
			ssao_radius,
			ssao_intensity,
			p_rb_data->last_resolved_color,
			current_prev_depth_tex,
			p_rb_data->prev_frame_valid, p_water,
			active_ubo_cpu,
			current_screen_gi);
	active_ubo_cpu.gi_cascade_scroll_offset[0][0] = world_voxels.is_valid() && (quality.world_bounce || quality.voxel_visibility || world_reflections) ? 1.0f : 0.0f;
	active_ubo_cpu.gi_cascade_scroll_offset[0][1] = world_voxels.is_valid() && world_reflections;
	active_ubo_cpu.gi_cascade_scroll_offset[0][2] = float((!quality.screen_ao ? 1 : 0) |
			(!quality.screen_bounce ? 2 : 0) | (!quality.screen_bent_normal ? 4 : 0) |
			(!quality.world_bounce ? 8 : 0) | (!quality.voxel_visibility ? 16 : 0) | (!quality.contact_shadows ? 32 : 0));
	world_probe_gain = quality.world_bounce ? active_ubo_cpu.gi_params0[0] : 0.0f;

	if (primary_sun_instance.is_valid()) {
		const float *m = active_ubo_cpu.prev_view_proj;
		for (int j = 0; j < 4; j++) {
			active_ubo_cpu.primary_sun_prev_clip_dir[j] =
					m[0 * 4 + j] * sun_dir_to_light.x +
					m[1 * 4 + j] * sun_dir_to_light.y +
					m[2 * 4 + j] * sun_dir_to_light.z;
		}
	}

	const bool shafts = p_has_water && tier >= 1 && medium.extinction[3] && medium.ray_controls[0] > 0 &&
			primary_sun_instance.is_valid() && p_render_data->directional_light_count && sun_dir_to_light.y > 0;
	if (p_has_water && tier >= 1) {
		active_ubo_cpu.water_tier_flags[3] = 1.0f;
		const auto grid = get_viewport_water_height_grid(rb->get_render_target());
		if (grid.texture.is_valid()) {
			current_water_height = RendererRD::TextureStorage::get_singleton()->texture_get_rd_texture(grid.texture);
			auto &bounds = active_ubo_cpu.water_height_grid_bounds;
			bounds[0] = grid.origin.x;
			bounds[1] = grid.origin.y;
			bounds[2] = grid.inv_span;
			if (current_water_height.is_valid()) {
				const auto format = RD::get_singleton()->texture_get_format(current_water_height);
				bounds[3] = float(format.width);
				active_ubo_cpu.gi_cascade_scroll_offset[2][1] = float(format.height);
			}
		}
		const int extent = WaterRenderContract::caustic_extent(tier, shafts ? 0 : budget.budget_level);
		if (primary_sun_instance.is_valid() && sun_dir_to_light.y > 0.0f && extent > 0) {
			float controls[4] = {};
			get_water_ray_controls(rb->get_render_target(), controls);
			const float wave_time = controls[1] > 0 || active_ubo_cpu.water_view.ray_controls[1] > 0 ? 0.0f : time;
			if (p_time_water) RD::get_singleton()->capture_timestamp(SNAME("> Water caustics"));
			auto *textures = RendererRD::TextureStorage::get_singleton();
			if (grid.wave_texture.is_valid() && textures->owns_texture(grid.wave_texture)) {
				current_water_wave = textures->texture_get_rd_texture(grid.wave_texture);
				if (current_water_wave.is_valid()) active_ubo_cpu.water_tier_flags[1] += 4.0f;
			}
			RID normals;
			if (grid.ocean_normals.is_valid() && textures->owns_texture(grid.ocean_normals))
				normals = textures->texture_get_rd_texture(grid.ocean_normals);
			const bool ocean = normals.is_valid();
			if (!ocean) normals = textures->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_2D_ARRAY_NORMAL);
			const Vector2 center(cam_xform.origin.x, cam_xform.origin.z);
			current_water_caustics = hybrid_gi.project_caustics(rb, p_rb_data->water_caustics, extent, water_textures.detail_atlas,
					sun_dir_to_light, wave_time, ocean ? grid.wind : Vector4(), normals, grid.sea_origin, center);
			if (p_time_water) RD::get_singleton()->capture_timestamp(SNAME("< Water caustics"));
			auto &cp = active_ubo_cpu.water_caustic_params;
			cp[0] = 1.0f / (ocean ? 37.f : 15.48f);
			cp[1] = tier == 3 ? 1.35f : (tier == 2 ? 0.72f : 0.0f);
			cp[2] = 0.18f;
			cp[3] = 1.9f;
			active_ubo_cpu.gi_cascade_scroll_offset[2][2] = float(extent);
			active_ubo_cpu.water_view.ray_controls[2] = sun_dir_to_light.x;
			active_ubo_cpu.water_view.ray_controls[3] = sun_dir_to_light.z;
		}
		if (budget.pyramid.active) {
			auto &refl = p_rb_data->water_reflections;
			const Size2i size = rb->get_internal_size();
			const float scale = quality.water_reflection_scale;
			refl.prepare(rb, Size2i(MAX(1, int(Math::ceil(size.x * scale))), MAX(1, int(Math::ceil(size.y * scale)))), tier);
			active_ubo_cpu.water_reflection_params[0] = 1;
			active_ubo_cpu.water_reflection_params[1] = WaterRenderContract::use_history(p_rb_data->prev_frame_valid, refl.frame, frame) &&
					refl.ray_query == rt_active;
		}
	}
	active_ubo_cpu.water_reflection_params[2] = shafts;
	RD::get_singleton()->buffer_update(unified_params_ubo, 0, sizeof(AngeUnifiedParamsUBO), &active_ubo_cpu);
	if (active_ubo_cpu.water_profile.control[0] > 0.5f) {
		RENDER_TIMESTAMP("Water Near Profile");
		RID profile = hybrid_gi.project_water_profile(unified_params_ubo, near_source, Vector2(cam_xform.origin.x, cam_xform.origin.z),
				medium.ray_controls[1] > 0 ? 0 : time);
		auto *rd = RD::get_singleton();
		rd->buffer_copy(profile, unified_params_ubo, 0, WaterRenderContract::profile_offset, sizeof(WaterNearProfile));
		auto &sky_state = sky.sky_scene_state;
		if (sky_state.uniform_buffer.is_valid() && sky_state.ubo.water_view.profile.control[0] > 0.5f) {
			constexpr uint32_t offset = offsetof(decltype(sky_state.ubo), water_view) + offsetof(WaterViewMedium, profile);
			rd->buffer_copy(profile, sky_state.uniform_buffer, 0, offset, sizeof(WaterNearProfile));
		}
	}
	if (shafts) {
		const RID depth = light_storage->directional_shadow_get_texture();
		const RID atlas = depth.is_valid() ? depth :
				RendererRD::TextureStorage::get_singleton()->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_DEPTH);
		const bool frozen = medium.ray_controls[1] > 0;
		if (p_time_water) RD::get_singleton()->capture_timestamp(SNAME("> Water shafts"));
		current_water_shafts = hybrid_gi.project_water_shafts(rb, unified_params_ubo, light_storage->get_directional_light_buffer(),
				atlas, scene_shader.shadow_sampler, current_water_caustics, p_render_data->scene_data->get_cam_projection(),
				cam_xform, frozen ? 0 : time, frozen ? 0 : frame % 64, tier);
		if (p_time_water) RD::get_singleton()->capture_timestamp(SNAME("< Water shafts"));
		sky.sky_scene_state.water_shafts = current_water_shafts;
		sky.sky_scene_state.water_caustics = current_water_caustics;
	}
	return lights;
}

/* Main Scene Render */

// A distance bound is only useful if it can exclude an entire fog path.
real_t RenderAngeUnified::_max_opaque_distance(const Vector3 &p_eye, real_t p_limit) const {
	constexpr real_t margin = 8.0;
	if (!(p_limit > margin) || !p_eye.is_finite()) {
		return Math::INF;
	}
	const real_t limit_sq = (p_limit - margin) * (p_limit - margin);
	real_t max_dist_sq = 0;
	for (const auto *surface : render_list[RENDER_LIST_OPAQUE].elements) {
		const auto *shader = surface->shader;
		const AABB &box = surface->owner->transformed_aabb;
		// uses_camera_dependent_vertex includes skip_vertex_transform and POSITION.
		// Arbitrary vertex displacement can also escape the source bounds.
		if (shader->uses_camera_dependent_vertex() || shader->uses_vertex || shader->writes_depth || !box.is_finite()) {
			return Math::INF;
		}
		const Vector3 farthest = (box.position - p_eye).abs().max((box.get_end() - p_eye).abs());
		const real_t dist_sq = farthest.length_squared();
		if (!(dist_sq <= limit_sq)) {
			return Math::INF;
		}
		max_dist_sq = MAX(max_dist_sq, dist_sq);
	}
	return Math::sqrt(max_dist_sq) + margin;
}

// Clip the box edges against the near plane before perspective division.
static Rect2 add_water_bounds(WaterProjectedArea &area, const AABB &bounds, const Transform3D &view, const Projection &projection) {
	Vector2 lo(1, 1), hi(-1, -1);
	const real_t near_z = -projection.get_z_near();
	for (int edge = 0; edge < 12; ++edge) {
		Vector3 a, b;
		bounds.get_edge(edge, a, b);
		a = view.xform(a);
		b = view.xform(b);
		if (a.z > near_z && b.z > near_z) continue;
		if ((a.z > near_z) != (b.z > near_z)) {
			const Vector3 clipped = a.lerp(b, (near_z - a.z) / (b.z - a.z));
			if (a.z > near_z) a = clipped;
			else b = clipped;
		}
		for (const Vector3 &v : { a, b }) {
			const Vector3 ndc = projection.xform(v);
			lo = lo.min(Vector2(ndc.x, ndc.y));
			hi = hi.max(Vector2(ndc.x, ndc.y));
		}
	}
	area.add(lo.x, lo.y, hi.x, hi.y);
	return Rect2(lo, hi - lo);
}

// Marker names are shared strings. The viewport marker scopes attribution
// across multiple windows/cameras in the same completed RD frame.
static bool read_water_times(WaterBudgetView &view, double &frame_ms, double &water_ms, double &upper_ms) {
	RD *rd = RD::get_singleton();
	const uint64_t frame = rd->get_captured_timestamps_frame();
	if (view.last_readback == frame) return false;
	view.last_readback = frame;
	uint64_t begin = 0, surface = 0, pyramid = 0, caustics = 0, bound = 0;
	double surface_share = 1.0;
	bool own = false, saw_view = false, saw_surface = false;
	for (uint32_t i = 0, n = rd->get_captured_timestamps_count(); i < n; ++i) {
		const String name = rd->get_captured_timestamp_name(i);
		const uint64_t t = rd->get_captured_timestamp_gpu_time(i);
		if (name.begins_with("Water viewport ")) {
			begin = 0;
			own = name == view.marker;
			saw_view |= own;
			surface = pyramid = caustics = bound = 0;
		} else if (own) {
			if (name == "Water budget frame begin") begin = t;
			else if (name == "Water budget frame end") frame_ms = WaterRenderContract::viewport_ms(begin, t);
			else if (name == "> Water containing pass") bound = t;
			else if (name == "< Water containing pass" && bound && t > bound) upper_ms = double(t - bound) / 1e6;
			else if (name == "> Water surface" || name.begins_with("> Water mixed ")) {
				surface = t;
				// Recover the submitted frame's share even if visibility has changed.
				surface_share = name == "> Water surface" ? 1.0 : name.trim_prefix("> Water mixed ").to_float();
			} else if (name == "> Water opaque pyramid") pyramid = t;
			else if (name == "< Water opaque pyramid" && pyramid && t >= pyramid) water_ms += double(t - pyramid) / 1e6;
			else if (name == "> Water caustics" || name == "> Water shafts" || name == "> Water acceleration structures") caustics = t;
			else if ((name == "< Water caustics" || name == "< Water shafts" || name == "< Water acceleration structures") && caustics && t >= caustics) water_ms += double(t - caustics) / 1e6;
			else if (name == "< Water surface" && surface && t > surface) {
				const double pass_ms = double(t - surface) / 1e6;
				upper_ms = water_ms + pass_ms;
				water_ms += pass_ms * surface_share;
				saw_surface = true;
			}
		}
	}
	if (!saw_surface) {
		// The containing pass bounds the surface from above. Include the
		// independently measured pyramid; never use this bound to degrade.
		if (upper_ms > 0) upper_ms += water_ms;
		water_ms = 0;
	}
	return saw_view && frame_ms > 0;
}

void RenderAngeUnified::_render_scene(RenderDataRD *p_render_data, const Color &p_default_bg_color) {
	RendererRD::LightStorage *light_storage = RendererRD::LightStorage::get_singleton();
	RendererRD::TextureStorage *texture_storage = RendererRD::TextureStorage::get_singleton();

	ERR_FAIL_NULL(p_render_data);
	Ref<RenderSceneBuffersRD> rb = p_render_data->render_buffers;
	ERR_FAIL_COND(rb.is_null());

	Ref<RenderBufferDataAngeUnified> rb_data;
	if (rb->has_custom_data(RB_SCOPE_ANGE_UNIFIED)) {
		rb_data = rb->get_custom_data(RB_SCOPE_ANGE_UNIFIED);
	}

	const bool is_reflection_probe = p_render_data->reflection_probe.is_valid();
	const bool is_multiview = rb->get_view_count() > 1;
	const uint64_t frame = RSG::rasterizer->get_frame_number();

	_update_vrs(rb);

	bool has_override_velocity = false;
	RID render_target = rb->get_render_target();
	if (render_target.is_valid()) {
		has_override_velocity = texture_storage->render_target_get_override_velocity(render_target).is_valid();
	}
	const bool using_debug_mvs = get_debug_draw_mode() == RSE::VIEWPORT_DEBUG_DRAW_MOTION_VECTORS;
	const RSE::ViewportScaling3DMode scaling_mode = rb->get_scaling_3d_mode();
	const bool using_engine_taau = !is_reflection_probe && (scaling_mode == RSE::VIEWPORT_SCALING_3D_MODE_TAAU || rb->get_use_taa());
	const bool ce_needs_mvs = _compositor_effects_has_flag(p_render_data, RSE::COMPOSITOR_EFFECT_FLAG_NEEDS_MOTION_VECTORS);
	const bool motion_vectors_required = !is_reflection_probe && (has_override_velocity || using_debug_mvs || using_engine_taau || ce_needs_mvs);
	p_render_data->scene_data->calculate_motion_vectors = motion_vectors_required;

	p_render_data->scene_data->directional_light_count = 0;
	p_render_data->scene_data->opaque_prepass_threshold = 0.0f;

	Size2i screen_size;
	bool reverse_cull = p_render_data->scene_data->cam_transform.basis.determinant() < 0;
	RendererRD::MaterialStorage::Samplers samplers;
	const RSE::ViewportMSAA msaa = rb->get_msaa_3d();
	const bool use_msaa = msaa != RSE::VIEWPORT_MSAA_DISABLED;

	const auto quality = RendererEnvironmentStorage::get_singleton()->environment_get_unified_lighting(p_render_data->environment);
	const uint32_t shadow_types = (uint32_t(quality.directional_shadows) << RSE::LIGHT_DIRECTIONAL) |
			(uint32_t(quality.local_shadows) << RSE::LIGHT_OMNI) | (uint32_t(quality.local_shadows) << RSE::LIGHT_SPOT) |
			(uint32_t(quality.local_shadows && quality.area_shadows) << RSE::LIGHT_AREA);
	bool using_shadows = true;
	if (is_reflection_probe) {
		if (!RSG::light_storage->reflection_probe_renders_shadows(light_storage->reflection_probe_instance_get_probe(p_render_data->reflection_probe))) {
			using_shadows = false;
		}
	} else {
		light_storage->update_reflection_probe_buffer(p_render_data, *p_render_data->reflection_probes, p_render_data->scene_data->cam_transform.affine_inverse(), p_render_data->environment);
	}

	// Pre-populate directional shadow atlas rects before update_light_buffers so even Frame 0 shadow_matrix1..4 are exact:
	for (int i = 0; i < p_render_data->render_shadow_count; i++) {
		RID li = p_render_data->render_shadows[i].light;
		RID base = light_storage->light_instance_get_base_light(li);
		if (light_storage->light_get_type(base) != RSE::LIGHT_DIRECTIONAL) {
			continue;
		}
		int pass = p_render_data->render_shadows[i].pass;
		if (light_storage->light_instance_get_shadow_pass(li) != get_scene_pass()) {
			light_storage->light_instance_set_directional_rect(li, light_storage->get_directional_shadow_rect());
			light_storage->directional_shadow_increase_current_light();
			light_storage->light_instance_set_shadow_pass(li, get_scene_pass());
		}
		Rect2i atlas_rect = light_storage->light_instance_get_directional_rect(li);
		RSE::LightDirectionalShadowMode smode = light_storage->light_directional_get_shadow_mode(base);
		if (smode == RSE::LIGHT_DIRECTIONAL_SHADOW_PARALLEL_4_SPLITS) {
			atlas_rect.size.width /= 2;
			atlas_rect.size.height /= 2;
			if (pass == 1) {
				atlas_rect.position.x += atlas_rect.size.width;
			} else if (pass == 2) {
				atlas_rect.position.y += atlas_rect.size.height;
			} else if (pass == 3) {
				atlas_rect.position += atlas_rect.size;
			}
		} else if (smode == RSE::LIGHT_DIRECTIONAL_SHADOW_PARALLEL_2_SPLITS) {
			atlas_rect.size.height /= 2;
			if (pass != 0) {
				atlas_rect.position.y += atlas_rect.size.height;
			}
		}
		float dir_sz = MAX(1.0f, float(light_storage->directional_shadow_get_size()));
		light_storage->light_instance_set_directional_shadow_atlas_rect(li, pass, Rect2(Vector2(atlas_rect.position) / dir_sz, Vector2(atlas_rect.size) / dir_sz));
	}

	uint32_t directional_light_count = 0;
	uint32_t positional_light_count = 0;
	light_storage->update_light_buffers(p_render_data, *p_render_data->lights, p_render_data->scene_data->cam_transform, p_render_data->shadow_atlas, using_shadows, directional_light_count, positional_light_count, p_render_data->directional_light_soft_shadows, shadow_types);
	texture_storage->update_decal_buffer(*p_render_data->decals, p_render_data->scene_data->cam_transform);
	p_render_data->directional_light_count = directional_light_count;

	_setup_lightmaps(p_render_data, *p_render_data->lightmaps, p_render_data->scene_data->cam_transform);

	if (p_render_data->render_info) {
		p_render_data->render_info->info[RSE::VIEWPORT_RENDER_INFO_TYPE_VISIBLE][RSE::VIEWPORT_RENDER_INFO_DRAW_CALLS_IN_FRAME] = p_render_data->instances->size();
		p_render_data->render_info->info[RSE::VIEWPORT_RENDER_INFO_TYPE_VISIBLE][RSE::VIEWPORT_RENDER_INFO_OBJECTS_IN_FRAME] = p_render_data->instances->size();
	}

	RID reflection_fb;
	if (is_reflection_probe) {
		uint32_t res = light_storage->reflection_probe_instance_get_resolution(p_render_data->reflection_probe);
		screen_size = Size2i(res, res);
		reflection_fb = light_storage->reflection_probe_instance_get_framebuffer(p_render_data->reflection_probe, p_render_data->reflection_probe_pass);
		if (light_storage->reflection_probe_is_interior(light_storage->reflection_probe_instance_get_probe(p_render_data->reflection_probe))) {
			p_render_data->environment = RID();
		}
		reverse_cull = true;
		samplers = RendererRD::MaterialStorage::get_singleton()->samplers_rd_get_default();
		global_pipeline_data_required.use_reflection_probes = true;
	} else if (rb_data.is_valid()) {
		screen_size = rb->get_internal_size();
		rb_data->ensure_allocated(rb->get_base_data_format());
		// Reject discontinuous views before GI, depth reprojection and the local TAAU.
		const auto &camera = p_render_data->scene_data->cam_transform;
		const auto &previous = rb_data->screen_history.camera;
		if (rb_data->prev_frame_valid && (p_render_data->scene_data->cam_projection != p_render_data->scene_data->prev_cam_projection ||
						previous.origin.distance_to(camera.origin) > MAX(real_t(1), rb_data->sdsm.depths.x * 0.5) ||
						previous.basis.get_column(2).dot(camera.basis.get_column(2)) < 0.94 ||
						previous.basis.get_column(0).dot(camera.basis.get_column(0)) < 0.94)) {
			rb_data->prev_frame_valid = false;
			rb_data->screen_history.valid = false;
			rb_data->screen_history.cache.produced_depth = RID();
		}
		rb_data->curr_depth_ping = rb_data->prev_frame_valid ? (1u - rb_data->last_valid_depth_ping) : 0u;
		samplers = rb->get_samplers();
	} else {
		ERR_FAIL();
	}

	if (render_target.is_valid()) {
		texture_storage->render_target_set_subsampled_allowed(render_target, false);
	}
	if (p_render_data->scene_data->view_count > 1) {
		global_pipeline_data_required.use_multiview = true;
	}

	// Mobile TAAU Halton-8 sub-pixel camera jitter (disabled when Viewport's own MobileTAAU / TAA is active so we don't double-jitter):
	const bool run_taau = enable_taau && !using_engine_taau && scaling_mode != RSE::VIEWPORT_SCALING_3D_MODE_FSR2 && scaling_mode != RSE::VIEWPORT_SCALING_3D_MODE_METALFX_TEMPORAL && rb_data.is_valid() && !is_reflection_probe && !use_msaa && !is_multiview && !p_render_data->transparent_bg;
	Vector2 jitter_pixels(0.0f, 0.0f);
	if (run_taau && rb_data->prev_frame_valid) {
		jitter_pixels = AngeTemporalUpscaler::compute_halton_jitter_pixels(frame);
		p_render_data->scene_data->taa_jitter = Vector2(
				(jitter_pixels.x * 2.0f) / float(MAX(1, screen_size.x)),
				(jitter_pixels.y * 2.0f) / float(MAX(1, screen_size.y)));
		p_render_data->scene_data->taa_frame_count = float(frame & 1023u);
	}
	if (rb_data.is_valid() && motion_vectors_required && !has_override_velocity) {
		if (!rb->has_velocity_buffer(false)) {
			rb_data->velocity_static_cleared = false;
		}
		rb->ensure_velocity();
	}

	p_render_data->scene_data->emissive_exposure_normalization = -1.0f;
	_setup_environment(p_render_data, is_reflection_probe, screen_size, screen_size, p_default_bg_color, false);
	_update_render_base_uniform_set();

	// Sky setup & Radiance buffers:
	RID radiance_texture;
	bool draw_sky = false;
	bool draw_sky_fog_only = false;
	const bool camera_in_water = !is_reflection_probe && get_viewport_water_medium(rb->get_render_target()).optics.extinction[3] > 0.0f;
	const float inverse_luminance_multiplier = 1.0f / rb->get_luminance_multiplier();
	const float sky_luminance_multiplier = inverse_luminance_multiplier;
	float sky_brightness_multiplier = 1.0f;

	Color clear_color = p_default_bg_color;
	Color flat_reflection(0, 0, 0);
	bool load_color = false;
	bool copy_canvas = false;
	bool use_ambient_cubemap = false;
	bool use_reflection_cubemap = false;

	if (get_debug_draw_mode() == RSE::VIEWPORT_DEBUG_DRAW_OVERDRAW) {
		clear_color = Color(0, 0, 0, 1);
	} else if (is_environment(p_render_data->environment)) {
		RSE::EnvironmentAmbientSource ambient_source = environment_get_ambient_source(p_render_data->environment);
		RSE::EnvironmentBG bg_mode = environment_get_background(p_render_data->environment);
		float bg_energy_multiplier = environment_get_bg_energy_multiplier(p_render_data->environment) * environment_get_bg_intensity(p_render_data->environment);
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
				if (!p_render_data->transparent_bg && (camera_in_water || environment_get_fog_enabled(p_render_data->environment) || RendererEnvironmentStorage::get_singleton()->environment_get_height_fog_data(p_render_data->environment).control[3] > 0.0f)) {
					draw_sky_fog_only = true;
					RendererRD::MaterialStorage::get_singleton()->material_set_param(sky.sky_scene_state.fog_material, "clear_color", Variant(clear_color));
				}
				clear_color = clear_color.srgb_to_linear();
				clear_color.r *= bg_energy_multiplier;
				clear_color.g *= bg_energy_multiplier;
				clear_color.b *= bg_energy_multiplier;
				if (reflection_source == RSE::ENV_REFLECTION_SOURCE_BG) {
					flat_reflection = clear_color;
				}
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
			default:
				break;
		}

		if (draw_sky || draw_sky_fog_only || RendererEnvironmentStorage::get_singleton()->environment_get_height_fog_data(p_render_data->environment).source[3] > 0.0f || (reflection_source == RSE::ENV_REFLECTION_SOURCE_BG && bg_mode == RSE::ENV_BG_SKY) || reflection_source == RSE::ENV_REFLECTION_SOURCE_SKY || ambient_source == RSE::ENV_AMBIENT_SOURCE_SKY) {
			sky.setup_sky(p_render_data, screen_size);
			sky_brightness_multiplier *= bg_energy_multiplier;
			RID sky_rid = environment_get_sky(p_render_data->environment);
			if (sky_rid.is_valid()) {
				sky.update_radiance_buffers(rb, p_render_data->environment, p_render_data->scene_data->cam_transform.origin, time, sky_luminance_multiplier, sky_brightness_multiplier);
				radiance_texture = sky.sky_get_radiance_texture_rd(sky_rid);
			} else {
				draw_sky = false;
			}
			if (draw_sky || draw_sky_fog_only) {
				sky.update_res_buffers(rb, p_render_data->environment, time, sky_luminance_multiplier, sky_brightness_multiplier);
			}
		}

		if (bg_mode != RSE::ENV_BG_CLEAR_COLOR && bg_mode != RSE::ENV_BG_COLOR) {
			clear_color = clear_color.srgb_to_linear();
		}
	} else {
		clear_color = p_default_bg_color.srgb_to_linear();
		if (!is_reflection_probe) {
			flat_reflection = clear_color;
		}
	}

	aerial_perspective.prepare(p_render_data);
	p_render_data->scene_data->aerial_perspective_parameters = aerial_perspective.get_parameters();
	const bool ce_has_pre_transparent = _has_compositor_effect(RSE::COMPOSITOR_EFFECT_CALLBACK_TYPE_PRE_TRANSPARENT, p_render_data);
	const bool request_fog = !is_reflection_probe && (!copy_canvas || !is_multiview) && ce_has_pre_transparent &&
			_compositor_effects_has_flag(p_render_data, RSE::COMPOSITOR_EFFECT_FLAG_NEEDS_POST_OPAQUE_FOG, RSE::COMPOSITOR_EFFECT_CALLBACK_TYPE_PRE_TRANSPARENT);
	// The inline transport integrates the air interval beyond the water exit.
	// Applying post-opaque air fog would cover the submerged segment a second time.
	const bool prepare_deferred_fog = request_fog && !camera_in_water && RendererRD::MobileFog::can_defer(p_render_data);
	if (prepare_deferred_fog) {
		scene_shader.enable_deferred_fog_shader_group(is_multiview);
	}

	// Fill lists: RENDER_LIST_OPAQUE (Subpass 0 G-Buffer), RENDER_LIST_CUSTOM_FORWARD (Subpass 2), RENDER_LIST_ALPHA (Subpass 2)
	_fill_render_list(RENDER_LIST_OPAQUE, p_render_data, is_reflection_probe || use_msaa ? PASS_MODE_COLOR : PASS_MODE_GBUFFER, false, prepare_deferred_fog);
	render_list[RENDER_LIST_OPAQUE].sort_by_key();
	render_list[RENDER_LIST_CUSTOM_FORWARD].sort_by_key();
	render_list[RENDER_LIST_ALPHA].sort_by_reverse_depth_and_priority();
	auto &alpha_elements = render_list[RENDER_LIST_ALPHA].elements;
	uint32_t water_count = 0;
	LocalVector<WaterDraw> water_draws;
	bool has_early_water = false;
	bool has_shaded_water = false;
	bool full_water_hiz = false;
	bool water_pyramid = false;
	bool lake_found = false, lake_conflict = false;
	float lake_y = 0.0f;
	uint32_t lake_layers = UINT32_MAX;
	RID lake_reflection;
	RID water_reflection_resolved, water_scene_color_full, water_reflection_guide;
	water_area.clear();
	if (!is_reflection_probe && !use_msaa && !is_multiview) {
		const Transform3D view = p_render_data->scene_data->cam_transform.affine_inverse();
		bool has_water = false;
		for (const auto *surface : alpha_elements) {
			// Water and subsequent alpha draws share binding 44. User texelFetch
			// can address any mip regardless of the linear sampler's LOD clamp.
			full_water_hiz |= surface->shader->uses_water_linear_depth;
			if (!surface->shader->single_layer_water) continue;
			has_water = true;
			has_early_water |= surface->shader->water_early_z;
			has_shaded_water |= surface->owner->instance_count != 0 && !surface->shader->unshaded;
			if (surface->material->lake_ppr) {
				const AABB local = RendererRD::MeshStorage::get_singleton()->mesh_surface_get_aabb(surface->surface);
				const AABB bounds = surface->owner->transform.xform(local);
				const float y = bounds.get_center().y;
				lake_conflict |= bounds.size.y > 0.05f || (lake_found && Math::abs(y - lake_y) > 0.05f);
				lake_conflict |= lake_found && lake_layers != surface->material->lake_layers;
				lake_layers = surface->material->lake_layers;
				lake_found = true;
				lake_y = y;
			}
			const Rect2 projected = add_water_bounds(water_area, surface->owner->transformed_aabb, view, p_render_data->scene_data->cam_projection);
			// The stable partition below retains these indices within the water prefix.
			water_draws.push_back({ water_draws.size(), projected, false, false });
		}
		if (has_water) {
			auto *begin = alpha_elements.ptr();
			water_count = std::stable_partition(begin, begin + alpha_elements.size(),
					[](const auto *item) { return item->shader->single_layer_water; }) - begin;
		}
	}

	uint32_t rt_count = 0;
	bool measure_water = false;
	if (!is_reflection_probe && rb_data.is_valid()) {
		auto &view = rb_data->water_budget;
		const double size = double(screen_size.x) * screen_size.y;
		const double pixels = water_area.fraction() * size;
		double frame_ms = 0, water_ms = 0, upper_ms = 0;
		const bool eligible = water_count && !use_msaa && !is_multiview;
		const auto &caps = RD::get_singleton()->get_device_capabilities();
		const bool timestamp_capable = caps.device_family != RDD::DEVICE_VULKAN || caps.draw_timestamps;
		const bool cut = !rb_data->prev_frame_valid;
		const bool timed = timestamp_capable && eligible && !cut && quality.resolved_water_tier() >= 1 && pixels >= 256;
		const bool completed = timed && read_water_times(view, frame_ms, water_ms, upper_ms);
		rb_data->draw_budget = view.update(render_target, pixels, size, eligible, quality.resolved_water_tier(),
				cut, quality.water_budget_frame_ms, quality.water_budget_target_ms, frame_ms, water_ms, upper_ms, completed);
		if (cut && view.last_readback != UINT64_MAX) {
			// Results for this viewport can still be in flight from the previous
			// camera. Only time steady frames tagged with the current view.
			view.marker = "Water viewport " + itos(render_target.get_id()) + "/" + itos(frame);
		}
		water_pyramid = WaterRenderContract::reflect(rb_data->draw_budget.pyramid.active, quality.resolved_water_tier(), water_count);
		if (!water_pyramid && rb->has_texture(SNAME("ange_water_refraction"), SNAME("scene_color_full"))) {
			rb->clear_context(SNAME("ange_water_refraction"));
		}
		// Scope the pair to this viewport. Device presentation and the gap to
		// the next frame (e.g. a 30 Hz Metal drawable) are outside the bracket.
		measure_water = timed;
		if (measure_water || (water_count && RSG::utilities->capturing_timestamps)) RD::get_singleton()->capture_timestamp(view.marker);
		if (measure_water) RD::get_singleton()->capture_timestamp(SNAME("Water budget frame begin"));
		if (water_pyramid && WaterRenderContract::ray_query(hybrid_gi.supports_water_rt(), quality.resolved_water_tier(), quality.water_ray_query, water_count, rb_data->draw_budget.budget_level)) {
			const bool profile = measure_water || RSG::utilities->capturing_timestamps;
			if (profile) RD::get_singleton()->capture_timestamp(SNAME("> Water acceleration structures"));
			rt_count = water_rt.build(p_render_data, frame);
			if (profile) RD::get_singleton()->capture_timestamp(SNAME("< Water acceleration structures"));
		}
		if (!rt_count) water_rt.free();
	}

	_fill_instance_data(RENDER_LIST_OPAQUE, 0, -1, true, !(is_reflection_probe || use_msaa));
	_fill_instance_data(RENDER_LIST_CUSTOM_FORWARD);
	_fill_instance_data(RENDER_LIST_ALPHA);
	if (scene_state.used_lightmap) {
		global_pipeline_data_required.use_lightmaps = true;
	}

	_update_dirty_geometry_pipelines();

	RENDER_TIMESTAMP("Pre-Opaque Compositor");
	_process_compositor_effects(RSE::COMPOSITOR_EFFECT_CALLBACK_TYPE_PRE_OPAQUE, p_render_data);

	// Execute PVSC Virtual Shadows + Local Light Shadows + Z-Bin Light Grid + Hybrid GI Compute!
	if (p_render_data->render_sdfgi_region_count > 0 && !is_reflection_probe) {
		RENDER_TIMESTAMP("World Voxel Boundary");
		RID ambient_map = radiance_texture.is_valid() ? radiance_texture : texture_storage->texture_rd_get_default(is_using_radiance_octmap_array() ? RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_2D_ARRAY_BLACK : RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_BLACK);
		RID next_map;
		if (is_environment(p_render_data->environment) && environment_get_sky(p_render_data->environment).is_valid()) {
			next_map = sky.sky_get_next_radiance_texture_rd(environment_get_sky(p_render_data->environment), false);
		}
		world_voxels.update_boundary(scene_state.uniform_buffers._get(0u), ambient_map, next_map.is_valid() ? next_map : ambient_map);
	}
	// Retain the already allocated full chain while visible water uses the
	// fused route. GI can keep its inputs without reallocating on recovery.
	const bool keep_water_layout = water_count && quality.resolved_water_tier() >= 1 && rb_data.is_valid() &&
			rb_data->screen_history.cache.water_layout;
	const TileLightFeatures tile_lights = _build_unified_lighting_and_shadows(p_render_data, rb_data, is_reflection_probe, p_default_bg_color, quality.sky_reflections ? flat_reflection : Color(), water_pyramid || keep_water_layout,
			!use_msaa && !is_multiview && (water_count > 0 || camera_in_water), measure_water || RSG::utilities->capturing_timestamps);

	SceneShaderAngeUnified::ShaderSpecialization base_specialization = scene_shader.default_specialization;
	{
		base_specialization.use_directional_soft_shadows = p_render_data->directional_light_count > 0 ? p_render_data->directional_light_soft_shadows : false;
		base_specialization.directional_lights = SceneShaderAngeUnified::shader_count_for(p_render_data->directional_light_count);
		base_specialization.at_most_two_shadow_cascades = light_storage->directional_shadows_use_at_most_two_cascades(p_render_data->directional_light_count);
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
			base_specialization.use_depth_fog = environment_get_fog_mode(p_render_data->environment) == RSE::EnvironmentFogMode::ENV_FOG_MODE_DEPTH;
		}

		base_specialization.scene_use_ambient_cubemap = use_ambient_cubemap;
		base_specialization.scene_use_reflection_cubemap = quality.sky_reflections && use_reflection_cubemap;
		base_specialization.scene_roughness_limiter_enabled = rb.is_valid() && screen_space_roughness_limiter_is_active();
		base_specialization.luminance_multiplier = rb.is_valid() ? rb->get_luminance_multiplier() : 1.0f;
	}

	uint32_t base_forward_features = 0u;
	{
		// Probe captures bypass the grid builder, but can still render paired shadows.
		if (tile_lights.punctual_shadows || (using_shadows && quality.local_shadows && (is_reflection_probe || rb_data.is_null()))) {
			base_forward_features |= SceneShaderAngeUnified::FWD_PUNCTUAL_SHADOWS;
		}
		const uint32_t gi_disable_mask_fwd = uint32_t(active_ubo_cpu.gi_cascade_scroll_offset[0][2]);
		if (active_ubo_cpu.water_view.extinction[3] != 0.0f || active_ubo_cpu.water_reflection_params[3] > 0.0f) {
			base_forward_features |= SceneShaderAngeUnified::FWD_CAMERA_WATER;
			if (active_ubo_cpu.water_reflection_params[2] > 0.5f) {
				base_forward_features |= SceneShaderAngeUnified::FWD_WATER_SHAFTS_PRECOMPUTED;
			}
		}
		if (active_ubo_cpu.capsule_and_zbin_counts[0] > 0u) {
			base_forward_features |= SceneShaderAngeUnified::FWD_CAPSULE_AO;
		}
		if (active_ubo_cpu.gi_sky_ambient_top[3] > 0.5f) {
			base_forward_features |= SceneShaderAngeUnified::FWD_WORLD_GI;
		}
		if (active_ubo_cpu.gi_cascade_scroll_offset[0][0] > 0.5f) {
			base_forward_features |= SceneShaderAngeUnified::FWD_VOXEL_LOBE_C0;
		}
		if (active_ubo_cpu.gi_sky_ambient_ground[3] > 0.5f && (gi_disable_mask_fwd & 7u) != 7u) {
			base_forward_features |= SceneShaderAngeUnified::FWD_SCREEN_GI;
		}
		if (active_ubo_cpu.gi_cascade_scroll_offset[0][1] >= 0.5f) {
			base_forward_features |= SceneShaderAngeUnified::FWD_WORLD_REFLECTIONS;
		}
		if (active_ubo_cpu.sdsm_active > 0.5f) {
			base_forward_features |= SceneShaderAngeUnified::FWD_SDSM_ACTIVE;
		}
		if (gi_disable_mask_fwd == 0u) {
			base_forward_features |= SceneShaderAngeUnified::FWD_NO_DEBUG_DISABLED;
		}
		if (active_ubo_cpu.water_caustic_params[0] > 0.0f) {
			base_forward_features |= SceneShaderAngeUnified::FWD_WATER_RECEIVER;
		}
		if (is_reflection_probe && active_ubo_cpu.gi_cascade_scroll_offset[0][0] > 0.5f) {
			base_forward_features |= SceneShaderAngeUnified::FWD_PROBE_VOXEL_FALLBACK;
		}
		if (active_ubo_cpu.water_reflection_params[0] > 0.5f) {
			base_forward_features |= SceneShaderAngeUnified::FWD_WATER_REFLECTION;
		}
		if ((uint32_t(active_ubo_cpu.water_tier_flags[1]) & 4u) != 0u) {
			base_forward_features |= SceneShaderAngeUnified::FWD_WATER_WAVE_FIELD;
		}
		if (active_ubo_cpu.water_caustic_params[1] > 0.0f) {
			base_forward_features |= SceneShaderAngeUnified::FWD_WATER_CAUSTIC_CHROMA;
		}
		if ((uint32_t(active_ubo_cpu.water_tier_flags[1]) & 1u) != 0u) {
			base_forward_features |= SceneShaderAngeUnified::FWD_WATER_REFRACTION_CHROMA;
		}
		if (active_ubo_cpu.water_tier_flags[3] > 0.5f) {
			base_forward_features |= SceneShaderAngeUnified::FWD_WATER_HIGH_TIER;
			if (active_ubo_cpu.water_height_grid_bounds[3] > 0.5f) {
				base_forward_features |= SceneShaderAngeUnified::FWD_WATER_WET;
			}
		}
	}

	p_render_data->scene_data->directional_light_count = p_render_data->directional_light_count;
	_update_render_base_uniform_set();

	_setup_environment(p_render_data, is_reflection_probe, screen_size, screen_size, p_default_bg_color, rb.is_valid());
	RendererEnvironmentStorage::HeightFogData fog;
	if (is_environment(p_render_data->environment)) {
		fog = RendererEnvironmentStorage::get_singleton()->environment_get_height_fog_data(p_render_data->environment);
		if (fog.options[2] > 0.0f) {
			base_forward_features |= SceneShaderAngeUnified::FWD_NATIVE_HEIGHT_FOG;
		}
		float cap_data[4] = {};
		float cap_fallback[4] = {};
		if (sky.sky_get_capture_sampling(environment_get_sky(p_render_data->environment), false, cap_data, cap_fallback) && cap_data[0] != 0.0f) {
			base_forward_features |= SceneShaderAngeUnified::FWD_SKY_CAPTURE_BLEND;
		}
	}
	if (p_render_data->scene_data->aerial_perspective_parameters.x > 0.0f || p_render_data->scene_data->aerial_perspective_parameters.y > 0.0f) {
		base_forward_features |= SceneShaderAngeUnified::FWD_AERIAL_PERSPECTIVE;
	}

	// Shadow and voxel passes can advance the scene UBO ring. Bind the final camera UBO for compositing.
	bool defer_fog = false;
	if (!is_reflection_probe && rb_data.is_valid() && (prepare_deferred_fog || rb->has_texture(SNAME("mobile_fog"), SNAME("mask")))) {
		const RID sky_rid = prepare_deferred_fog && is_environment(p_render_data->environment) ? environment_get_sky(p_render_data->environment) : RID();
		const RID next_radiance = sky_rid.is_valid() ? sky.sky_get_next_radiance_texture_rd(sky_rid, false) : RID();
		defer_fog = mobile_fog.prepare(p_render_data, prepare_deferred_fog, radiance_texture, next_radiance, aerial_perspective.get_texture(0), aerial_perspective.get_texture(1), is_using_radiance_octmap_array(), get_roughness_layers(), rb->get_luminance_multiplier());
	}

	const bool ce_has_post_transparent = _has_compositor_effect(RSE::COMPOSITOR_EFFECT_CALLBACK_TYPE_POST_TRANSPARENT, p_render_data);
	const bool msaa_dof = use_msaa && !is_reflection_probe && !p_render_data->transparent_bg && RSG::camera_attributes->camera_attributes_uses_dof(p_render_data->camera_attributes);
	const bool msaa_gi = use_msaa && !is_reflection_probe && !is_multiview && (quality.screen_ao || quality.screen_bounce || quality.screen_bent_normal || quality.world_bounce || world_voxels.wants_reflections(quality.world_reflections));
	const bool other_split = ce_has_pre_transparent || scene_state.used_screen_texture || scene_state.used_depth_texture || msaa_dof || (msaa_gi && scene_state.has_depth_writing_alpha);
	const bool separate_transparents = !is_reflection_probe && (water_pyramid || other_split);

	const bool override_depth = use_msaa && render_target.is_valid() && texture_storage->render_target_get_override_depth(render_target).is_valid();
	const bool resolve_depth = use_msaa && !is_reflection_probe &&
			(msaa_gi || msaa_dof || scene_state.used_depth_texture || override_depth || _compositor_effects_has_flag(p_render_data, RSE::COMPOSITOR_EFFECT_FLAG_ACCESS_RESOLVED_DEPTH)) &&
			RD::get_singleton()->has_feature(RD::SUPPORTS_FRAMEBUFFER_DEPTH_RESOLVE);
	// GI consumes last frame's depth before the next opaque pass. On native resolve hardware it can
	// reuse the attachment unless pre-transparent effects or transparency can change it or the presentation target is external.
	const bool copy_depth = !is_reflection_probe && (scene_state.used_depth_texture || msaa_dof || (msaa_gi && (!resolve_depth || ce_has_pre_transparent || scene_state.has_depth_writing_alpha || override_depth)));

	const bool use_flora_tile_vis = rb_data.is_valid() && !copy_canvas && RendererRD::FloraTileVis::is_supported(rb, is_reflection_probe, use_msaa);
	const bool flora_desktop_compute = use_flora_tile_vis && rb->is_flora_desktop_tile_compute();
	// The fused pass can read GBufDepth on tile. Custom-forward and Flora write only
	// HardwareDepth; sample their complete depth on the split pyramid path.
	const bool fused_water_layout = water_count && !other_split && !flora_desktop_compute;
	const bool water_input = fused_water_layout && !water_pyramid;
	const bool copy_water_depth = water_pyramid && (use_flora_tile_vis || !render_list[RENDER_LIST_CUSTOM_FORWARD].elements.is_empty());
	// GBufDepth stores gl_FragCoord.z, even if an opaque shader overrides DEPTH.
	// The split pass has a 1e-5 margin, but the exact subpass comparison can
	// reject two distinct R32F depths that tie in a D24 hardware depth test.
	bool water_early_z = false;
	bool water_subpass_early_z = false;
	if (has_early_water && (water_input || water_pyramid)) {
		const RD::DataFormat format = RD::get_singleton()->texture_get_format(rb->get_depth_texture()).format;
		const bool float_depth = format == RD::DATA_FORMAT_D32_SFLOAT_S8_UINT || format == RD::DATA_FORMAT_D32_SFLOAT;
		water_subpass_early_z = fused_water_layout && float_depth && !scene_state.has_custom_gbuffer_depth;
		water_early_z = water_pyramid && (float_depth || format == RD::DATA_FORMAT_D24_UNORM_S8_UINT) &&
				(copy_water_depth || (!scene_state.has_custom_gbuffer_depth && !ce_has_pre_transparent));
		if (water_early_z || water_subpass_early_z) {
			scene_shader.shader.enable_group(scene_shader.use_fp16 ? SceneShaderAngeUnified::SHADER_GROUP_WATER_EARLY_Z_FP16 : SceneShaderAngeUnified::SHADER_GROUP_WATER_EARLY_Z_FP32);
		}
	}
	if (fused_water_layout || water_pyramid || (camera_in_water && water_count && !is_multiview)) {
		scene_shader.shader.enable_group(scene_shader.use_fp16 ? SceneShaderAngeUnified::SHADER_GROUP_WATER_FP16 : SceneShaderAngeUnified::SHADER_GROUP_WATER_FP32);
	}
	const bool flora_has_velocity = use_flora_tile_vis && motion_vectors_required && !has_override_velocity;
	const bool use_raw_color = run_taau && !separate_transparents && !flora_desktop_compute;
	bool velocity_cleared_by_flora_subpass = false;
	bool static_velocity = false;
	const bool has_alpha = !render_list[RENDER_LIST_ALPHA].elements.is_empty();

	RenderPassUsetKey main_rp_base_key;
	_build_base_render_pass_uset_key(main_rp_base_key, scene_shader.default_shader_rd, RENDER_LIST_OPAQUE, p_render_data, is_multiview, radiance_texture, samplers, true, 0u, false);
	const RID main_rp_dsh_tex = main_rp_base_key.dsh_tex;
	const RID main_rp_def_depth = texture_storage->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_DEPTH);
	auto resolve_main_rp_uset = [&](RID p_shader_rd, RenderListType p_list, bool p_use_dir_shadow) -> RID {
		if (scene_state.instance_buffer[p_list].get_size(0u) == 0u) {
			scene_state.instance_buffer[p_list].set_storage_size(0u, INSTANCE_DATA_BUFFER_MIN_SIZE * sizeof(SceneState::InstanceData));
			scene_state.instance_buffer[p_list].prepare_for_upload();
		}
		RenderPassUsetKey key = main_rp_base_key;
		key.shader_rd = p_shader_rd;
		key.inst_buf = scene_state.instance_buffer[p_list]._get(0u);
		key.dsh_tex = p_use_dir_shadow ? main_rp_dsh_tex : main_rp_def_depth;
		uint32_t bh = hash_murmur3_one_64(p_shader_rd.get_id());
		bh = hash_murmur3_one_32((uint32_t(p_list) << 8) | (p_use_dir_shadow ? 0x80u : 0u), bh);
		bh = hash_murmur3_one_64(key.scene_ubo.get_id(), bh);
		const uint32_t bucket = hash_fmix32(bh) & (RP_USET_MEMO_BUCKETS - 1u);
		return _resolve_cached_render_pass_uset(key, bucket, samplers);
	};

	// Vulkan draw queries can both complete during binning on tile GPUs.
	// Bracket the submitted pass so tile shading and stores are included.
	const auto &timing_caps = RD::get_singleton()->get_device_capabilities();
	const bool vulkan_tile = timing_caps.device_family == RDD::DEVICE_VULKAN &&
			RD::get_singleton()->get_device_type() != RenderingDeviceEnums::DEVICE_TYPE_DISCRETE_GPU;
	const bool inline_water_timing = timing_caps.draw_timestamps && !vulkan_tile;
	const bool time_alpha_pass = !inline_water_timing && separate_transparents && water_count &&
			(measure_water || RSG::utilities->capturing_timestamps);
	auto water_timestamp = [&](const String &label) {
		if (measure_water && !RSG::utilities->capturing_timestamps) RD::get_singleton()->capture_timestamp(label);
		RENDER_TIMESTAMP(label);
	};
	RD::FramebufferFormatID fused_format = 0;
	int fused_subpass = -1;
	bool strictly_submerged = false;
	if (camera_in_water && !is_multiview) {
		const float *wl = active_ubo_cpu.water_view.waterline;
		const float wl_min = MIN(MIN(wl[0], wl[1]), MIN(wl[2], wl[3]));
		const float wl_max = MAX(MAX(wl[0], wl[1]), MAX(wl[2], wl[3]));
		const float wl_margin = MAX(0.05f, 0.25f * (wl_max - wl_min));
		const float wl_wave_pad = active_ubo_cpu.water_profile.control[0] > 0.5f ? (Math::abs(active_ubo_cpu.water_profile.control[1]) + 0.05f) : 0.0f;
		strictly_submerged = wl_max + wl_wave_pad < -wl_margin;
	}
	bool wrote_underside_depth = false;
	auto draw_transparents = [&](RD::DrawListID p_list, RD::FramebufferFormatID p_format, uint32_t p_subpass, bool p_refresh_back_buffers = false) {
		if (has_alpha) {
			RID rp_set = p_refresh_back_buffers
					? _setup_render_pass_uniform_set(RENDER_LIST_ALPHA, p_render_data, is_multiview, radiance_texture, samplers, true)
					: resolve_main_rp_uset(scene_shader.default_shader_rd, RENDER_LIST_ALPHA, true);
			RenderListParameters params(render_list[RENDER_LIST_ALPHA].elements.ptr(), render_list[RENDER_LIST_ALPHA].element_info.ptr(), render_list[RENDER_LIST_ALPHA].elements.size(), reverse_cull, PASS_MODE_COLOR_TRANSPARENT, rp_set, base_specialization, get_debug_draw_mode() == RSE::VIEWPORT_DEBUG_DRAW_WIREFRAME, Vector2(), p_render_data->scene_data->lod_distance_multiplier, p_render_data->scene_data->screen_mesh_lod_threshold, p_render_data->scene_data->view_count, 0, !is_reflection_probe);
			params.allow_reflection_probes = quality.local_reflections && !is_reflection_probe;
			params.framebuffer_format = p_format;
			params.subpass = p_subpass;
			params.water_zbin = is_reflection_probe ? nullptr : &tile_lights;
			params.fused_format = fused_format;
			params.fused_subpass = fused_subpass;
			params.forward_features = base_forward_features;
			params.base_specialization.use_light_projector = tile_lights.projector;
			params.base_specialization.use_light_soft_shadows = tile_lights.has_light_size;
			params.base_specialization.omni_lights = SceneShaderAngeUnified::shader_count_for(tile_lights.types & 1u);
			params.base_specialization.spot_lights = SceneShaderAngeUnified::shader_count_for((tile_lights.types >> 1) & 1u);
			params.base_specialization.area_lights = SceneShaderAngeUnified::shader_count_for((tile_lights.types >> 2) & 1u);
			if (water_count) {
				auto water_params = params;
				water_params.water_input = water_input;
				water_params.water_early_z = water_early_z;
				water_params.water_subpass_early_z = water_subpass_early_z;
				water_params.water_quality = water_pyramid ? quality.resolved_water_tier() : 0;
				water_params.water_depth_write = true;
				if (water_pyramid || water_input) {
					const auto *first = alpha_elements[0]->shader;
					const RID shader = water_input ? first->get_shader_variant(first->water_subpass_version(false, water_subpass_early_z), false) : scene_shader.default_shader_rd;
					RenderPassUsetKey key;
					_build_base_render_pass_uset_key(key, shader, RENDER_LIST_ALPHA, p_render_data, false, radiance_texture, samplers, true, 0, false);
					if (water_input) {
						key.water_input = rb_data->gbuf_depth[rb_data->curr_depth_ping];
					} else {
						const auto &cache = rb_data->screen_history.cache;
						if (lake_reflection.is_valid()) {
							key.lake_reflection = lake_reflection;
							water_params.lake_ppr = true;
						}
						key.water_depth = cache.produced_depth;
						key.water_hiz = cache.depth_tex[cache.produced_slot];
						key.water_radiance = cache.radiance_tex[cache.produced_slot];
						if (water_reflection_resolved.is_valid()) {
							key.water_reflection_resolved = water_reflection_resolved;
							key.water_reflection_guide = water_reflection_guide;
						}
						key.water_scene_color_full = water_scene_color_full;
					}
					water_params.render_pass_uniform_set = _resolve_cached_render_pass_uset(key, RP_USET_MEMO_BUCKETS - 1, samplers);
					// Soft waterfall particles can reuse the populated linear depth pyramid.
					if (water_pyramid) params.render_pass_uniform_set = water_params.render_pass_uniform_set;
				}
				if (water_count > 1 && water_params.water_zbin && water_params.water_zbin->visible_types) {
					_group_water_draws(water_draws, water_params, screen_size);
					water_params.water_draws = water_draws.ptr();
				}
				if (inline_water_timing && (measure_water || RSG::utilities->capturing_timestamps)) RD::get_singleton()->capture_draw_timestamp(SNAME("> Water surface"));
				_render_list(p_list, p_format, &water_params, 0, water_count);
				if (camera_in_water && !is_multiview) {
					// Preserve underside depth for next-frame Hi-Z and shadow receiver culling.
					water_params.water_draws = nullptr;
					water_params.water_underside = true;
					water_params.water_depth_write = strictly_submerged;
					wrote_underside_depth = strictly_submerged;
					water_params.reverse_cull = !water_params.reverse_cull;
					water_params.fused_subpass = -1;
					_render_list(p_list, p_format, &water_params, 0, water_count);
				}
				if (inline_water_timing && (measure_water || RSG::utilities->capturing_timestamps)) RD::get_singleton()->capture_draw_timestamp(SNAME("< Water surface"));
			}
			_render_list(p_list, p_format, &params, water_count, params.element_count);
		}
		if (use_flora_tile_vis && rb->has_flora_translucent()) {
			// Flora encodes transparent draws as -2 - subpass. A zero list lets the
			// extension open a pass only if it actually has translucent clusters.
			if (p_list == 0) {
				p_format = RD::get_singleton()->framebuffer_get_format(rb_data->get_single_forward_fb(false));
			}
			rb->get_flora_subpass_resolve_callback().call(int64_t(p_list), int64_t(p_format), -2 - int64_t(p_subpass), p_render_data, false, flora_has_velocity);
		}
	};

	if (is_reflection_probe || use_msaa) {
		// Reflection captures and MSAA viewports use Forward shading.
		RID fb = is_reflection_probe ? reflection_fb : (defer_fog ? mobile_fog.get_framebuffer(rb, resolve_depth) : rb_data->get_single_forward_fb(false, resolve_depth));
		Vector<Color> clears;
		if (!load_color) {
			Color cc = clear_color * inverse_luminance_multiplier;
			if (!is_reflection_probe) {
				cc.a = 0.0f;
			}
			clears.push_back(cc);
			if (use_msaa && !is_reflection_probe) {
				clears.push_back(cc);
			}
		}
		uint32_t clear_flags = load_color ? RD::DRAW_CLEAR_DEPTH : (RD::DRAW_CLEAR_COLOR_0 | RD::DRAW_CLEAR_DEPTH);
		if (defer_fog) {
			clears.resize(3); // Scene color, fog eligibility and color resolve.
			clears.write[1] = Color(0, 0, 0, 0);
			clear_flags |= RD::DRAW_CLEAR_COLOR_1;
		}
		RD::DrawListID dl = RD::get_singleton()->draw_list_begin(fb, clear_flags, clears, 0.0f, 0, p_render_data->render_region);
		RD::FramebufferFormatID fb_fmt = RD::get_singleton()->framebuffer_get_format(fb);

		if (render_list[RENDER_LIST_OPAQUE].elements.size() > 0) {
			RID rp_set = resolve_main_rp_uset(scene_shader.default_shader_rd, RENDER_LIST_OPAQUE, true);
			RenderListParameters params(render_list[RENDER_LIST_OPAQUE].elements.ptr(), render_list[RENDER_LIST_OPAQUE].element_info.ptr(), render_list[RENDER_LIST_OPAQUE].elements.size(), reverse_cull, PASS_MODE_COLOR, rp_set, base_specialization, get_debug_draw_mode() == RSE::VIEWPORT_DEBUG_DRAW_WIREFRAME, Vector2(), p_render_data->scene_data->lod_distance_multiplier, p_render_data->scene_data->screen_mesh_lod_threshold, p_render_data->scene_data->view_count, 0, !is_reflection_probe);
			params.allow_reflection_probes = quality.local_reflections && !is_reflection_probe;
			params.defer_opaque_fog = defer_fog;
			params.forward_features = base_forward_features;
			params.framebuffer_format = fb_fmt;
			params.subpass = 0;
			_render_list(dl, fb_fmt, &params, 0, params.element_count);
		}
		if (render_list[RENDER_LIST_CUSTOM_FORWARD].elements.size() > 0) {
			RID rp_set = resolve_main_rp_uset(scene_shader.default_shader_rd, RENDER_LIST_CUSTOM_FORWARD, true);
			RenderListParameters params(render_list[RENDER_LIST_CUSTOM_FORWARD].elements.ptr(), render_list[RENDER_LIST_CUSTOM_FORWARD].element_info.ptr(), render_list[RENDER_LIST_CUSTOM_FORWARD].elements.size(), reverse_cull, PASS_MODE_COLOR, rp_set, base_specialization, get_debug_draw_mode() == RSE::VIEWPORT_DEBUG_DRAW_WIREFRAME, Vector2(), p_render_data->scene_data->lod_distance_multiplier, p_render_data->scene_data->screen_mesh_lod_threshold, p_render_data->scene_data->view_count, 0, !is_reflection_probe);
			params.allow_reflection_probes = quality.local_reflections && !is_reflection_probe;
			params.defer_opaque_fog = defer_fog;
			params.forward_features = base_forward_features;
			params.framebuffer_format = fb_fmt;
			params.subpass = 0;
			_render_list(dl, fb_fmt, &params, 0, params.element_count);
		}
		if (defer_fog) {
			dl = RD::get_singleton()->draw_list_switch_to_next_pass();
		}
		if (draw_sky || draw_sky_fog_only) {
			sky.draw_sky(dl, rb, p_render_data->environment, fb, time, inverse_luminance_multiplier, sky_brightness_multiplier);
		}
		if (!separate_transparents) {
			draw_transparents(dl, fb_fmt, 0);
		}
		RD::get_singleton()->draw_list_end();
	} else {
		// Primary Unified On-Chip Multi-Subpass Pipeline (with native 5-subpass FloraTileVis fusion when active):

		RID main_fb = rb_data->get_main_multipass_fb(use_raw_color, use_flora_tile_vis, flora_desktop_compute, flora_has_velocity, fused_water_layout);
		RD::FramebufferFormatID main_fb_fmt = RD::get_singleton()->framebuffer_get_format(main_fb);

		Color cc = clear_color * inverse_luminance_multiplier;
		cc.a = 0.0f;
		Vector<Color> clears = {
			cc, // Color 0: SceneColor
			Color(0, 0, 0, 0), // Color 1: GBuf0
			Color(0.5f, 0.5f, 0, 0), // Color 2: GBuf1
			Color(1, 0, 0, 0), // Color 3: GBuf2 (a=0 -> invalid/sky flag!)
			Color(0, 0, 0, 0), // Color 4: GBufDepth (0.0 Reversed-Z far)
		};
		uint32_t clear_flags = (load_color ? 0u : uint32_t(RD::DRAW_CLEAR_COLOR_0)) | RD::DRAW_IGNORE_COLOR_1 | RD::DRAW_IGNORE_COLOR_2 | RD::DRAW_IGNORE_COLOR_3 | RD::DRAW_CLEAR_COLOR_4 | RD::DRAW_CLEAR_DEPTH;
		if (use_flora_tile_vis) {
			clear_flags |= RD::DRAW_CLEAR_STENCIL | (flora_desktop_compute ? uint32_t(RD::DRAW_CLEAR_COLOR_5) : uint32_t(RD::DRAW_IGNORE_COLOR_5));
			clears.push_back(Color(0, 0, 0, 0)); // Color 5: FloraVisID (R32_UINT -> 0u when desktop compute reads full screen)
			if (flora_has_velocity && !flora_desktop_compute) {
				clear_flags |= RD::DRAW_CLEAR_COLOR_6;
				clears.push_back(Color(-1.0f, -1.0f, 0.0f, 0.0f)); // Color 6: Velocity static-camera sentinel
			}
		}

		if (measure_water && !inline_water_timing && water_input) water_timestamp(SNAME("> Water containing pass"));
		RENDER_TIMESTAMP("Main Multipass (GBuf+Flora+Tile+Sky)");
		RD::DrawListID draw_list = RD::get_singleton()->draw_list_begin(main_fb, clear_flags, clears, 0.0f, 0, p_render_data->render_region, RDD::BreadcrumbMarker::OPAQUE_PASS);

		if (copy_canvas && !is_multiview) {
			RID canvas_tex = texture_storage->render_target_get_rd_texture(rb->get_render_target());
			bool hdr_rt = texture_storage->render_target_is_using_hdr(rb->get_render_target());
			copy_effects->copy_to_drawlist(draw_list, main_fb_fmt, canvas_tex, !hdr_rt, rb->get_luminance_multiplier());
		}

		// Subpass 0: Render Opaque & Cutout G-Buffer
		if (render_list[RENDER_LIST_OPAQUE].elements.size() > 0) {
			RID rp_opaque_set = resolve_main_rp_uset(scene_shader.default_shader_rd, RENDER_LIST_OPAQUE, false);
			RenderListParameters params(render_list[RENDER_LIST_OPAQUE].elements.ptr(), render_list[RENDER_LIST_OPAQUE].element_info.ptr(), render_list[RENDER_LIST_OPAQUE].elements.size(), reverse_cull, PASS_MODE_GBUFFER, rp_opaque_set, base_specialization, get_debug_draw_mode() == RSE::VIEWPORT_DEBUG_DRAW_WIREFRAME, Vector2(), p_render_data->scene_data->lod_distance_multiplier, p_render_data->scene_data->screen_mesh_lod_threshold, p_render_data->scene_data->view_count, 0, true);
			params.defer_opaque_fog = defer_fog;
			params.forward_features = base_forward_features;
			params.framebuffer_format = main_fb_fmt;
			params.subpass = 0;
			_render_list(draw_list, main_fb_fmt, &params, 0, params.element_count);
		}

		const bool coverage_resolve = use_flora_tile_vis && !flora_desktop_compute && rb->get_flora_coverage_resolve_callback().is_valid();
		auto draw_flora = [&](const Callable &resolve_callback) {
			// Flora on-chip visibility buffer + Stencil 0x80
			RD::get_singleton()->draw_command_begin_label("Flora Subpass Vis");
			draw_list = RD::get_singleton()->draw_list_switch_to_next_pass();
			rb->get_flora_subpass_vis_callback().call(int64_t(draw_list), int64_t(main_fb_fmt), int64_t(RD::get_singleton()->draw_list_get_current_pass()), p_render_data);
			RD::get_singleton()->draw_command_end_label();

			// Single-sample on-chip Flora resolve (subpassLoad + Early-Stencil == 0x80)
			RD::get_singleton()->draw_command_begin_label("Flora Subpass Resolve");
			draw_list = RD::get_singleton()->draw_list_switch_to_next_pass();
			resolve_callback.call(int64_t(draw_list), int64_t(main_fb_fmt), int64_t(RD::get_singleton()->draw_list_get_current_pass()), p_render_data, false, flora_has_velocity);
			RD::get_singleton()->draw_command_end_label();
			velocity_cleared_by_flora_subpass = flora_has_velocity;
		};
		if (coverage_resolve) {
			draw_flora(rb->get_flora_coverage_resolve_callback());
		}

		// Single-pass on-chip deferred tile lighting
		draw_list = RD::get_singleton()->draw_list_switch_to_next_pass();
		if (render_list[RENDER_LIST_OPAQUE].elements.size() > 0) {
			SceneShaderAngeUnified::ShaderSpecialization tile_spec = base_specialization;
			const uint32_t probe_count = quality.local_reflections ? light_storage->get_reflection_probe_count() : 0;
			tile_spec.reflection_probes = SceneShaderAngeUnified::shader_count_for(probe_count);
			tile_spec.use_light_soft_shadows = tile_lights.has_light_size;
			tile_spec.use_light_projector = tile_lights.projector;
			tile_spec.tile_area_shadows = tile_lights.area_shadows;
			// One tile shader covers every light in the grid. Only the presence of each type matters.
			tile_spec.omni_lights = SceneShaderAngeUnified::shader_count_for(tile_lights.visible_types & 1u);
			tile_spec.spot_lights = SceneShaderAngeUnified::shader_count_for((tile_lights.visible_types >> 1) & 1u);
			tile_spec.area_lights = SceneShaderAngeUnified::shader_count_for((tile_lights.visible_types >> 2) & 1u);

			TilePipelineKey tkey;
			tkey.fb_format = main_fb_fmt;
			tkey.subpass = RD::get_singleton()->draw_list_get_current_pass();
			// These predicates are uniform across the view. Specializing them keeps unused
			// shadow, atlas and ray-tracing code out of the mobile fragment register allocation.
			// Hardware Early-Stencil (TILE_EARLY_STENCIL) culls covered Flora quads without
			// emitting fragment discard (which inhibits early-Z/stencil on Apple Silicon & Adreno).
			if (get_debug_draw_mode() != RSE::VIEWPORT_DEBUG_DRAW_DISABLED) {
				tkey.view_features |= TILE_HAS_FOLIAGE | TILE_HAS_CLEARCOAT | TILE_HAS_CHARACTER;
			} else {
				if (gbuffer_model_mask & SceneShaderAngeUnified::ShaderData::GBUF_MODEL_FOLIAGE) {
					tkey.view_features |= TILE_HAS_FOLIAGE;
				}
				if (gbuffer_model_mask & SceneShaderAngeUnified::ShaderData::GBUF_MODEL_CLEARCOAT) {
					tkey.view_features |= TILE_HAS_CLEARCOAT;
				}
				if (gbuffer_model_mask & SceneShaderAngeUnified::ShaderData::GBUF_MODEL_CHARACTER) {
					tkey.view_features |= TILE_HAS_CHARACTER;
				}
			}
			if (light_storage->has_directional_shadows(p_render_data->directional_light_count)) {
				tkey.view_features |= TILE_DIRECTIONAL_SHADOWS;
			}
			if (tile_lights.punctual_shadows && (tile_spec.omni_lights || tile_spec.spot_lights)) {
				tkey.view_features |= TILE_PUNCTUAL_SHADOWS;
			}
			if (tile_lights.area_texture) {
				tkey.view_features |= TILE_AREA_TEXTURE;
			}
			if (active_ubo_cpu.gi_cascade_scroll_offset[0][1] >= 0.5f) {
				tkey.view_features |= TILE_WORLD_REFLECTIONS;
			}
			const auto *scene = p_render_data->scene_data;
			const bool ortho = scene->cam_projection.is_orthogonal();
			if (ortho) {
				tkey.view_features |= TILE_ORTHO_CAMERA;
			}
			const bool native_height_fog = fog.options[2] > 0.0f;
			const Vector4 &ap = scene->aerial_perspective_parameters;
			const bool aerial = ap.x > 0.0f || ap.y > 0.0f;
			const bool air_debug = ap.z > 0.0f || fog.options[1] > 0.0f;
			if (air_debug) {
				tkey.view_features |= TILE_FOG_DEBUG;
			}
			// Native fog overrides legacy fog even when the native transport is identity.
			if (native_height_fog) {
				tile_spec.disable_fog = true;
			}
			constexpr float ap_start = 100.0f; // native_ap_process_ray
			const float fog_start = native_height_fog ? fog.density[3] : 0.0f;
			const float limit = aerial ? MAX(fog_start, ap_start) : fog_start;
			const real_t max_opaque_dist = !air_debug && !ortho && !is_multiview ? _max_opaque_distance(scene->cam_transform.origin, limit) : Math::INF;
			const bool before_fog = fog_start > 0.0f && max_opaque_dist <= fog_start;
			if (native_height_fog && !before_fog) {
				tkey.view_features |= TILE_NATIVE_HEIGHT_FOG;
			}
			// AP-only composition also converts legacy fog to native transport.
			const bool legacy_fog = aerial && !tile_spec.disable_fog && is_environment(p_render_data->environment) && environment_get_fog_enabled(p_render_data->environment);
			if (aerial && (max_opaque_dist > ap_start || legacy_fog)) {
				tkey.view_features |= TILE_AERIAL_PERSPECTIVE;
			}
			if (quality.contact_shadows && active_ubo_cpu.gi_sky_ambient_ground[3] > 0.5f) {
				tkey.view_features |= TILE_CONTACT_SHADOWS;
			}
			if (active_ubo_cpu.capsule_and_zbin_counts[0] > 0u) {
				tkey.view_features |= TILE_CAPSULE_AO;
			}
			if (coverage_resolve) {
				tkey.view_features |= TILE_EARLY_STENCIL;
			}
			const uint32_t gi_disable_mask = uint32_t(active_ubo_cpu.gi_cascade_scroll_offset[0][2]);
			if (active_ubo_cpu.sdsm_active > 0.5f) {
				tkey.view_features |= TILE_SDSM_ACTIVE;
			}
			if (active_ubo_cpu.gi_sky_ambient_top[3] > 0.5f) {
				tkey.view_features |= TILE_WORLD_GI;
			}
			if (active_ubo_cpu.gi_cascade_scroll_offset[0][0] > 0.5f) {
				tkey.view_features |= TILE_VOXEL_LOBE_C0;
			}
			if (active_ubo_cpu.gi_sky_ambient_ground[3] > 0.5f && (gi_disable_mask & 7u) != 7u) {
				tkey.view_features |= TILE_SCREEN_GI;
			}
			if (gi_disable_mask == 0u) {
				tkey.view_features |= TILE_NO_DEBUG_DISABLED;
			}
			if (is_environment(p_render_data->environment)) {
				float cap_data[4] = {};
				float cap_fallback[4] = {};
				if (sky.sky_get_capture_sampling(environment_get_sky(p_render_data->environment), false, cap_data, cap_fallback) && cap_data[0] != 0.0f) {
					tkey.view_features |= TILE_SKY_CAPTURE_BLEND;
				}
			}
			if (active_ubo_cpu.water_view.extinction[3] != 0.0f || active_ubo_cpu.water_reflection_params[3] > 0.0f) {
				tkey.view_features |= TILE_CAMERA_WATER;
				if (active_ubo_cpu.water_reflection_params[2] > 0.5f) {
					tkey.view_features |= TILE_WATER_SHAFTS_PRECOMPUTED;
				}
				// A live profile is overwritten by the GPU after upload. Its FFT and wake
				// displacements are not bounded by the CPU's Gerstner amplitude.
				if (strictly_submerged && active_ubo_cpu.water_profile.control[0] < 0.5f) {
					tkey.view_features |= TILE_CAMERA_WATER_SUBMERGED;
				}
			}
			if (active_ubo_cpu.water_caustic_params[0] > 0.0f) {
				tkey.view_features |= TILE_WATER_RECEIVER;
				if ((uint32_t(active_ubo_cpu.water_tier_flags[1]) & 4u) != 0u) {
					tkey.view_features |= TILE_WATER_WAVE_FIELD;
				}
				if (active_ubo_cpu.water_caustic_params[1] > 0.0f) {
					tkey.view_features |= TILE_WATER_CAUSTIC_CHROMA;
				}
			}
			tkey.spec_packed_0 = tile_spec.packed_0;
			tkey.spec_packed_1 = tile_spec.packed_1;
			tkey.spec_packed_2 = tile_spec.packed_2;

			uint32_t tile_variant = 0u;
			if (tile_spec.area_lights != SceneShaderAngeUnified::SHADER_COUNT_NONE) {
				tile_variant |= TILE_SHADER_AREA_LIGHTS;
			}
			if ((tkey.view_features & (TILE_NATIVE_HEIGHT_FOG | TILE_AERIAL_PERSPECTIVE)) != 0u) {
				tile_variant |= TILE_SHADER_NATIVE_FOG;
			}
			if ((tkey.view_features & TILE_WORLD_REFLECTIONS) != 0u) {
				tile_variant |= TILE_SHADER_WORLD_REFLECTIONS;
			}
			if ((tkey.view_features & (TILE_HAS_FOLIAGE | TILE_HAS_CLEARCOAT | TILE_HAS_CHARACTER)) != 0u) {
				tile_variant |= TILE_SHADER_EXTENDED_SHADING;
			}
			if (is_multiview) {
				tile_variant |= TILE_SHADER_MULTIVIEW;
			}
			tkey.variant = tile_variant;

			RID tile_shader_rd = _get_tile_lighting_shader(tile_variant);
			RID tile_pipe = _get_tile_lighting_pipeline(tkey, tile_shader_rd);
			RID tile_base_set = _get_tile_base_uniform_set(tile_variant, tile_shader_rd);
			RID tile_rp_set = resolve_main_rp_uset(tile_shader_rd, RENDER_LIST_OPAQUE, p_render_data->directional_light_count > 0);
			RID tile_gbuf_set = rb_data->get_gbuffer_input_uniform_set(tile_shader_rd);

			RD::get_singleton()->draw_list_bind_render_pipeline(draw_list, tile_pipe);
			RD::get_singleton()->draw_list_bind_uniform_set(draw_list, tile_base_set, 0);
			RD::get_singleton()->draw_list_bind_uniform_set(draw_list, tile_rp_set, 1);
			RD::get_singleton()->draw_list_bind_uniform_set(draw_list, tile_gbuf_set, 2);
			tile_lighting_constants.probe_count = probe_count;
			RD::get_singleton()->draw_list_set_push_constant(draw_list, &tile_lighting_constants, sizeof(tile_lighting_constants));
			RD::get_singleton()->draw_list_draw(draw_list, false, 1u, 3u);
		}

		if (use_flora_tile_vis && flora_desktop_compute) {
			// Subpass 2: Flora VisBuffer + Stencil 0x80, then close RenderPass for Desktop 8x8 Tile Compute Resolve:
			RD::get_singleton()->draw_command_begin_label("Flora Subpass Vis");
			draw_list = RD::get_singleton()->draw_list_switch_to_next_pass();
			rb->get_flora_subpass_vis_callback().call(int64_t(draw_list), int64_t(main_fb_fmt), int64_t(RD::get_singleton()->draw_list_get_current_pass()), p_render_data);
			RD::get_singleton()->draw_command_end_label();
			RD::get_singleton()->draw_list_end();

			if (flora_has_velocity) {
				RID mv_fb = rb_data->get_motion_vectors_fb();
				if (mv_fb.is_valid()) {
					Vector<Color> mv_clear = { Color(-1.0f, -1.0f, 0.0f, 0.0f) };
					RD::get_singleton()->draw_list_begin(mv_fb, RD::DRAW_CLEAR_COLOR_0, mv_clear);
					RD::get_singleton()->draw_list_end();
					velocity_cleared_by_flora_subpass = true;
				}
			}

			RD::get_singleton()->draw_command_begin_label("Flora Tile Compute Resolve");
			rb->get_flora_subpass_resolve_callback().call(int64_t(0), int64_t(0), int64_t(-1), p_render_data, false, flora_has_velocity);
			RD::get_singleton()->draw_command_end_label();

			if ((!defer_fog && !render_list[RENDER_LIST_CUSTOM_FORWARD].elements.is_empty()) || draw_sky || draw_sky_fog_only || (!separate_transparents && has_alpha)) {
				RID post_fb = rb_data->get_single_forward_fb(false);
				RD::FramebufferFormatID post_fmt = RD::get_singleton()->framebuffer_get_format(post_fb);
				const bool time_post_water = measure_water && !inline_water_timing && !separate_transparents;
				if (time_post_water) water_timestamp(SNAME("> Water containing pass"));
				RD::DrawListID pdl = RD::get_singleton()->draw_list_begin(post_fb, RD::DRAW_DEFAULT_ALL, Vector<Color>(), 1.0f, 0, p_render_data->render_region);
				if (!defer_fog && !render_list[RENDER_LIST_CUSTOM_FORWARD].elements.is_empty()) {
					RID rp_cf_set = resolve_main_rp_uset(scene_shader.default_shader_rd, RENDER_LIST_CUSTOM_FORWARD, true);
					RenderListParameters params(render_list[RENDER_LIST_CUSTOM_FORWARD].elements.ptr(), render_list[RENDER_LIST_CUSTOM_FORWARD].element_info.ptr(), render_list[RENDER_LIST_CUSTOM_FORWARD].elements.size(), reverse_cull, PASS_MODE_COLOR, rp_cf_set, base_specialization, get_debug_draw_mode() == RSE::VIEWPORT_DEBUG_DRAW_WIREFRAME, Vector2(), p_render_data->scene_data->lod_distance_multiplier, p_render_data->scene_data->screen_mesh_lod_threshold, p_render_data->scene_data->view_count, 0, true);
					params.forward_features = base_forward_features;
					params.framebuffer_format = post_fmt;
					params.subpass = 0;
					_render_list(pdl, post_fmt, &params, 0, params.element_count);
				}
				if (draw_sky || draw_sky_fog_only) {
					sky.draw_sky(pdl, rb, p_render_data->environment, post_fb, time, inverse_luminance_multiplier, sky_brightness_multiplier);
				}
				if (!separate_transparents) {
					draw_transparents(pdl, post_fmt, 0);
				}
				RD::get_singleton()->draw_list_end();
				if (time_post_water) water_timestamp(SNAME("< Water containing pass"));
			} else if (!separate_transparents) {
				draw_transparents(0, 0, 0);
			}
		} else {
			if (use_flora_tile_vis && !coverage_resolve) {
				draw_flora(rb->get_flora_subpass_resolve_callback());
			}

			// Final Subpass (2, or 4 with FloraTileVis): Sky + Custom-Light Forward Escape Hatch + Merged Transparents
			draw_list = RD::get_singleton()->draw_list_switch_to_next_pass();
			const uint32_t forward_subpass = RD::get_singleton()->draw_list_get_current_pass();
			if (fused_water_layout && water_pyramid) {
				fused_format = main_fb_fmt;
				fused_subpass = forward_subpass;
			}

			if (!defer_fog && !render_list[RENDER_LIST_CUSTOM_FORWARD].elements.is_empty()) {
				RID rp_cf_set = resolve_main_rp_uset(scene_shader.default_shader_rd, RENDER_LIST_CUSTOM_FORWARD, true);
				RenderListParameters params(render_list[RENDER_LIST_CUSTOM_FORWARD].elements.ptr(), render_list[RENDER_LIST_CUSTOM_FORWARD].element_info.ptr(), render_list[RENDER_LIST_CUSTOM_FORWARD].elements.size(), reverse_cull, PASS_MODE_COLOR, rp_cf_set, base_specialization, get_debug_draw_mode() == RSE::VIEWPORT_DEBUG_DRAW_WIREFRAME, Vector2(), p_render_data->scene_data->lod_distance_multiplier, p_render_data->scene_data->screen_mesh_lod_threshold, p_render_data->scene_data->view_count, 0, true);
				params.forward_features = base_forward_features;
				params.framebuffer_format = main_fb_fmt;
				params.subpass = forward_subpass;
				_render_list(draw_list, main_fb_fmt, &params, 0, params.element_count);
			}

			if (draw_sky || draw_sky_fog_only) {
				sky.draw_sky(draw_list, rb, p_render_data->environment, main_fb, time, inverse_luminance_multiplier, sky_brightness_multiplier);
			}

			if (!separate_transparents) {
				draw_transparents(draw_list, main_fb_fmt, forward_subpass);
			}

			RD::get_singleton()->draw_list_end();
			if (measure_water && !inline_water_timing && water_input) water_timestamp(SNAME("< Water containing pass"));
		}
	}

	// In the fused pass all G-buffer and Flora pixels are eligible. Only forward
	// materials need to override the mask. Keep the mask out of the tile G-buffer.
	if (defer_fog && !use_msaa) {
		RID mask = rb->get_texture(SNAME("mobile_fog"), SNAME("mask"));
		if (render_list[RENDER_LIST_CUSTOM_FORWARD].elements.is_empty()) {
			RID mask_fb = FramebufferCacheRD::get_singleton()->get_cache_multiview(rb->get_view_count(), mask);
			RD::get_singleton()->draw_list_begin(mask_fb, RD::DRAW_CLEAR_COLOR_0, { Color(1.0f, 0.0f, 0.0f, 1.0f) });
			RD::get_singleton()->draw_list_end();
		} else {
			RID fb = FramebufferCacheRD::get_singleton()->get_cache_multiview(rb->get_view_count(), rb->get_internal_texture(), rb->get_depth_texture(), mask);
			RD::FramebufferFormatID fmt = RD::get_singleton()->framebuffer_get_format(fb);
			RD::DrawListID dl = RD::get_singleton()->draw_list_begin(fb, RD::DRAW_CLEAR_COLOR_1, Vector<Color>({ Color(), Color(1.0f, 0.0f, 0.0f, 1.0f) }), 0, 0, p_render_data->render_region);
			RID set = resolve_main_rp_uset(scene_shader.default_shader_rd, RENDER_LIST_CUSTOM_FORWARD, true);
			RenderListParameters params(render_list[RENDER_LIST_CUSTOM_FORWARD].elements.ptr(), render_list[RENDER_LIST_CUSTOM_FORWARD].element_info.ptr(), render_list[RENDER_LIST_CUSTOM_FORWARD].elements.size(), reverse_cull, PASS_MODE_COLOR, set, base_specialization, get_debug_draw_mode() == RSE::VIEWPORT_DEBUG_DRAW_WIREFRAME, Vector2(), p_render_data->scene_data->lod_distance_multiplier, p_render_data->scene_data->screen_mesh_lod_threshold, p_render_data->scene_data->view_count, 0, true);
			params.defer_opaque_fog = true;
			params.allow_reflection_probes = quality.local_reflections;
			params.forward_features = base_forward_features;
			params.framebuffer_format = fmt;
			_render_list(dl, fmt, &params, 0, params.element_count);
			RD::get_singleton()->draw_list_end();
		}
	}

	// At this point opaque color (including its MSAA resolve) is available to effects and refractive materials.
	if (separate_transparents) {
		if (ce_has_pre_transparent || scene_state.used_screen_texture || global_surface_data.screen_texture_used) {
			RENDER_TIMESTAMP("Pre-Transparent Copies & Effects");
		}
		if (ce_has_pre_transparent) {
			_process_compositor_effects(RSE::COMPOSITOR_EFFECT_CALLBACK_TYPE_PRE_TRANSPARENT, p_render_data);
			if (defer_fog) {
				mobile_fog.finish(rb);
			}
		}
		if (scene_state.used_screen_texture || global_surface_data.screen_texture_used) {
			_render_buffers_ensure_screen_texture(p_render_data);
			if (scene_state.used_screen_texture) {
				_render_buffers_copy_screen_texture(p_render_data);
			}
		}
	}
	// Both destinations are single-view, full-size R32F color attachments.
	const bool copy_depth_pair = copy_depth && copy_water_depth && !use_msaa;
	// DoF and MSAA screen GI share the R32F opaque depth copy with depth-reading materials.
	if (copy_depth || (separate_transparents && global_surface_data.depth_texture_used)) {
		_render_buffers_ensure_depth_texture(p_render_data);
		if (copy_depth) {
			const bool resolve_msaa_depth = use_msaa && (!resolve_depth || (msaa_gi && ce_has_pre_transparent));
			aerial_perspective.record_scene_depth_copy(resolve_msaa_depth);
			if (copy_depth_pair) {
				const RID back = rb->get_texture_slice(RB_SCOPE_BUFFERS, RB_TEX_BACK_DEPTH, 0, 0);
				const RID saved = rb_data->gbuf_depth[rb_data->curr_depth_ping];
				copy_effects->copy_depth_pair(rb->get_depth_texture(0), rb->get_depth_texture(), FramebufferCacheRD::get_singleton()->get_cache(back, saved));
			} else {
				_render_buffers_copy_depth_texture(p_render_data, resolve_msaa_depth, msaa_gi || msaa_dof);
			}
		}
	}
	if (water_pyramid) {
		auto *rd = RD::get_singleton();
		rd->draw_command_begin_label("Water opaque pyramid");
		water_timestamp(SNAME("> Water opaque pyramid"));
		RENDER_TIMESTAMP("Water Scene & Depth Copy");
		// Snapshot the opaque scene in native attachment units, before any transparent draw.
		water_scene_color_full = rb->create_texture(SNAME("ange_water_refraction"), SNAME("scene_color_full"),
				rb->get_base_data_format(), RD::TEXTURE_USAGE_CAN_COPY_TO_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT);
		rd->texture_copy(rb->get_internal_texture(), water_scene_color_full, Vector3(), Vector3(),
				Vector3(screen_size.x, screen_size.y, 1), 0, 0, 0, 0);
		const RID saved_depth = rb_data->gbuf_depth[rb_data->curr_depth_ping];
		if (copy_water_depth && !copy_depth_pair) {
			copy_effects->copy_to_fb_rect(rb->get_depth_texture(), FramebufferCacheRD::get_singleton()->get_cache(saved_depth),
					Rect2i(Point2i(), screen_size), false, false, false, false, RID(), false, false, false, false, Rect2(), 1.f, false);
		}
		RENDER_TIMESTAMP("Water HiZ Pyramid");
		hybrid_gi.produce_water_pyramid(rb, rb_data->screen_history, quality, p_render_data->scene_data->get_cam_projection(),
				p_render_data->scene_data->cam_transform, saved_depth, frame, full_water_hiz, current_screen_gi.linear_depth.is_valid() && current_screen_gi.radiance.is_valid());
	}
	// Submersion alone cannot exclude front faces of displaced or overlapping water.
	// Only an empty or unshaded list guarantees zero prepass coverage and zero history.
	if (water_pyramid && (!strictly_submerged || has_shaded_water)) {
		auto *rd = RD::get_singleton();
		if (lake_found && lake_layers && !lake_conflict && WaterRenderContract::lake_ppr(rb_data->draw_budget.pyramid.active, quality.resolved_water_tier(), rb_data->draw_budget.budget_level)) {
			const Transform3D &camera = p_render_data->scene_data->cam_transform;
			Vector3 up = camera.basis[1];
			LocalVector<float> bounds;
			if (lake_layers != UINT32_MAX) {
				// Preserve main-view occlusion. If two differently masked owners
				// overlap at a depth sample, defer that sample to the reflection cascade.
				HashSet<GeometryInstanceAngeUnified *> seen;
				for (auto list : { RENDER_LIST_OPAQUE, RENDER_LIST_CUSTOM_FORWARD }) {
					for (const auto *surface : render_list[list].elements) {
						auto *owner = surface->owner;
						if (seen.has(owner)) continue;
						seen.insert(owner);
						const AABB &box = owner->transformed_aabb;
						const Vector3 end = box.get_end();
						for (float v : { float(box.position.x), float(box.position.y), float(box.position.z),
									float(bool(owner->layer_mask & lake_layers)), float(end.x), float(end.y), float(end.z), 0.f })
							bounds.push_back(v);
					}
				}
			}
			if (lake_layers == UINT32_MAX || !bounds.is_empty()) {
				RENDER_TIMESTAMP("Water Lake PPR");
				lake_reflection = hybrid_gi.project_lake(rb, rb_data->screen_history,
						Vector4(up.x, up.y, up.z, camera.origin.y - lake_y), bounds);
				rb_data->water_budget.lake_projected();
			}
		}
		RENDER_TIMESTAMP("Water Prepass");
		auto &refl = rb_data->water_reflections;
		const auto &cache = rb_data->screen_history.cache;
		RenderPassUsetKey key;
		_build_base_render_pass_uset_key(key, scene_shader.default_shader_rd, RENDER_LIST_ALPHA, p_render_data, false, radiance_texture, samplers, true, 0, false);
		auto prepass_version = SceneShaderAngeUnified::SHADER_VERSION_WATER_PREPASS;
		if (strictly_submerged && refl.dispatch.is_valid()) {
			// Use the prepass layout so RD tracks the fragment write before indirect reads.
			prepass_version = SceneShaderAngeUnified::SHADER_VERSION_WATER_PREPASS_INDIRECT;
			key.shader_rd = alpha_elements[0]->shader->get_shader_variant(prepass_version, false);
			key.water_dispatch = refl.dispatch;
			const uint32_t args[4] = { 0, uint32_t((refl.size.y + 7) / 8), 1, uint32_t((refl.size.x + 7) / 8) };
			rd->buffer_update(refl.dispatch, 0, sizeof(args), args);
		}
		key.water_hiz = cache.depth_mip[cache.produced_slot][0];
		RID pre_set = _resolve_cached_render_pass_uset(key, RP_USET_MEMO_BUCKETS - 2, samplers);
		RenderListParameters pre(alpha_elements.ptr(), render_list[RENDER_LIST_ALPHA].element_info.ptr(), water_count, reverse_cull,
				PASS_MODE_COLOR_TRANSPARENT, pre_set, base_specialization, false, Vector2(), p_render_data->scene_data->lod_distance_multiplier,
				p_render_data->scene_data->screen_mesh_lod_threshold, 1, 0, true);
		pre.water_prepass_version = prepass_version;
		pre.lake_ppr = lake_reflection.is_valid();
		pre.subpass = 0;
		pre.framebuffer_format = rd->framebuffer_get_format(refl.framebuffer);
		const Color clear_water[2] = { Color(0, 0, 0, 0), Color(0, 0, 0, 0) };
		auto pre_list = rd->draw_list_begin(refl.framebuffer, RD::DRAW_CLEAR_COLOR_0 | RD::DRAW_CLEAR_COLOR_1 | RD::DRAW_CLEAR_DEPTH,
				{ clear_water, 2 }, 0.0f);
		_render_list(pre_list, pre.framebuffer_format, &pre, 0, water_count);
		rd->draw_list_end();
		RealtimeHybridGI::WaterRayInputs rt;
		if (rt_count) {
			rt = { water_rt.get_tlas(), water_rt.get_materials(), key.scene_ubo, key.rad, key.next_rad,
				light_storage->get_directional_light_buffer(), key.dsh_tex, scene_shader.shadow_sampler, key.voxel_probes };
		}
		water_reflection_guide = refl.water_pre_normal_rough;
		RID lake_for_trace = lake_reflection.is_valid() ? lake_reflection : texture_storage->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_BLACK);
		water_reflection_resolved = hybrid_gi.reflect_water(refl, cache, water_scene_color_full, lake_for_trace, unified_params_ubo,
				key.voxel_geom, key.voxel_params, current_screen_gi, rt, key.water_dispatch);
		if (rt_count) rb_data->water_budget.traced_water(rt_count);
	}
	if (water_pyramid) {
		water_timestamp(SNAME("< Water opaque pyramid"));
		RD::get_singleton()->draw_command_end_label();
	}
	if (separate_transparents) {
		if (has_alpha) {
			if (time_alpha_pass) {
				const bool flora = use_flora_tile_vis && rb->has_flora_translucent();
				if (water_count == alpha_elements.size() && !flora) {
					water_timestamp(SNAME("> Water surface"));
				} else {
					// Reuse the projection scratch after routing. Account for the
					// external translucent Flora list as one draw group without bounds.
					water_area.clear();
					const Transform3D view = p_render_data->scene_data->cam_transform.affine_inverse();
					for (uint32_t i = water_count; i < alpha_elements.size(); ++i) {
						(void)add_water_bounds(water_area, alpha_elements[i]->owner->transformed_aabb, view, p_render_data->scene_data->cam_projection);
					}
					const double area = rb_data->draw_budget.coverage;
					const double other = water_area.fraction() + (flora ? area / water_count : 0.0);
					water_timestamp("> Water mixed " + String::num(area > 0 ? area / (area + other) : 0.0, 8));
				}
			}
			RID fb = rb_data->get_single_forward_fb(false, resolve_depth);
			RENDER_TIMESTAMP("Transparent & Water Surface");
			RD::DrawListID dl = RD::get_singleton()->draw_list_begin(fb, RD::DRAW_DEFAULT_ALL, Vector<Color>(), 1.0f, 0, p_render_data->render_region);
			draw_transparents(dl, RD::get_singleton()->framebuffer_get_format(fb), 0, true);
			RD::get_singleton()->draw_list_end();
			if (time_alpha_pass) water_timestamp(SNAME("< Water surface"));
		} else if (use_flora_tile_vis && rb->has_flora_translucent()) {
			draw_transparents(0, 0, 0, true);
		}
	}

	// Flora Pre-Hi-Z reads previous-frame depth. On above-water water_pyramid frames, gbuf_depth[curr_depth_ping]
	// already holds full Opaque+Flora depth (non-discardable R32_SFLOAT) so Transparent & Water Surface keeps
	// depth store_op = DONT_CARE (saves +1.3..2.5 ms TBDR depth flush on Adreno 730 while preventing UB on Adreno 830).
	// Only preserve hardware RB_TEX_DEPTH when water_underside wrote depth or water_pyramid did not run.
	const bool saved_opaque_valid = water_pyramid && !is_multiview && rb_data->gbuf_depth[rb_data->curr_depth_ping].is_valid();
	if (!is_reflection_probe && !use_msaa && use_flora_tile_vis && rb->has_depth_texture() &&
			(wrote_underside_depth || !saved_opaque_valid)) {
		RD::get_singleton()->preserve_attachment_depth(rb->get_depth_texture());
	}

	// Publish zero-copy depth source mode for next frame's FloraPreHiz:
	//   0|1: above-water water_pyramid -> sample non-discardable gbuf_depth[0|1] directly as u_prev_depth
	//   2|3: underwater water_underside -> sample preserved RB_TEX_DEPTH + gbuf_depth[0|1] for shadow exclusion
	//    -1: no water_pyramid -> sample preserved RB_TEX_DEPTH directly
	if (!is_reflection_probe && !is_multiview) {
		const StringName kFloraDepthModeMeta = SNAME("ange_flora_depth_mode");
		int mode = -1;
		if (saved_opaque_valid) {
			mode = (wrote_underside_depth ? 2 : 0) + int(rb_data->curr_depth_ping & 1u);
		}
		if (!rb->has_meta(kFloraDepthModeMeta) || int(rb->get_meta(kFloraDepthModeMeta)) != mode) {
			rb->set_meta(kFloraDepthModeMeta, mode);
		}
	}

	if (!is_reflection_probe && (!use_msaa || msaa_gi)) {
		RENDER_TIMESTAMP("Motion Vectors & TAAU");
		if (run_taau && !use_raw_color) {
			copy_effects->copy_to_fb_rect(rb->get_internal_texture(), FramebufferCacheRD::get_singleton()->get_cache(rb_data->ensure_raw_scene_color()), Rect2i(Point2i(), screen_size));
		}

		// Sparse dynamic motion vectors (0 cost for static terrain/buildings; (-1, -1) sentinel derived inline by MobileTAAU):
		if (rb_data.is_valid() && motion_vectors_required) {
			if (has_override_velocity || use_msaa) {
				rb_data->velocity_static_cleared = false;
			} else {
				const bool flora_populated = flora_has_velocity || velocity_cleared_by_flora_subpass;
				const bool need_draw = scene_state.has_dynamic_opaque_motion;
				const bool need_clear = !flora_populated && (need_draw || !rb_data->velocity_static_cleared);
				if (need_clear || need_draw) {
					RID mv_fb = rb_data->get_motion_vectors_fb();
					if (mv_fb.is_valid()) {
						RD::get_singleton()->draw_command_begin_label("Render Dynamic Motion Vectors");
						Vector<Color> mv_clear = need_clear ? Vector<Color>({ Color(-1.0f, -1.0f, 0.0f, 0.0f) }) : Vector<Color>();
						BitField<RD::DrawFlags> mv_flags = need_clear ? BitField<RD::DrawFlags>(RD::DRAW_CLEAR_COLOR_0) : BitField<RD::DrawFlags>(RD::DRAW_DEFAULT_ALL);
						if (need_draw) {
							auto fmt = RD::get_singleton()->framebuffer_get_format(mv_fb);
							auto list = RD::get_singleton()->draw_list_begin(mv_fb, mv_flags, mv_clear, 0.0f, 0u, p_render_data->render_region);
							auto draw_motion = [&](RenderListType p_list) {
								RenderList &surfaces = render_list[p_list];
								RID set = _setup_render_pass_uniform_set(p_list, nullptr, is_multiview, RID(), samplers);
								RenderListParameters params(surfaces.elements.ptr(), surfaces.element_info.ptr(), surfaces.elements.size(), reverse_cull, PASS_MODE_MOTION_VECTORS, set, base_specialization, false, Vector2(), p_render_data->scene_data->lod_distance_multiplier, p_render_data->scene_data->screen_mesh_lod_threshold, p_render_data->scene_data->view_count);
								params.dynamic_motion_only = true;
								params.framebuffer_format = fmt;
								_render_list(list, fmt, &params, 0, params.element_count);
							};
							draw_motion(RENDER_LIST_OPAQUE);
							if (defer_fog && !render_list[RENDER_LIST_CUSTOM_FORWARD].elements.is_empty()) {
								draw_motion(RENDER_LIST_CUSTOM_FORWARD);
							}
							RD::get_singleton()->draw_list_end();
							rb_data->velocity_static_cleared = false;
						} else {
							RD::get_singleton()->draw_list_begin(mv_fb, mv_flags, mv_clear, 0.0f, 0u, p_render_data->render_region);
							RD::get_singleton()->draw_list_end();
							const bool full_region = (p_render_data->render_region == Rect2i()) || (p_render_data->render_region == Rect2i(Point2i(), screen_size));
							rb_data->velocity_static_cleared = full_region;
						}
						RD::get_singleton()->draw_command_end_label();
					}
				}
				if (flora_populated) {
					rb_data->velocity_static_cleared = false;
					static_velocity = false;
				} else {
					static_velocity = !need_draw;
				}
			}
		} else if (rb_data.is_valid()) {
			rb_data->velocity_static_cleared = false;
		}

		// Mobile TAAU Resolve + History Update:
		Projection unjittered_corr;
		unjittered_corr.set_depth_correction(true);
		const Projection curr_view_proj = unjittered_corr * p_render_data->scene_data->cam_projection * Projection(p_render_data->scene_data->cam_transform.affine_inverse());

		if (run_taau) {
			RID resolved_tex = temporal_upscaler.resolve(
					frame,
					rb,
					rb_data->ensure_raw_scene_color(),
					rb->get_depth_texture(0),
					curr_view_proj,
					rb_data->prev_view_proj,
					jitter_pixels,
					rb_data->prev_frame_valid);
			copy_effects->copy_to_fb_rect(resolved_tex, FramebufferCacheRD::get_singleton()->get_cache(rb->get_internal_texture()), Rect2i(Point2i(), screen_size));
			rb_data->last_resolved_color = resolved_tex;
		} else {
			rb_data->last_resolved_color = rb->get_internal_texture();
		}

		if (water_pyramid) {
			const auto &cache = rb_data->screen_history.cache;
			rb_data->last_resolved_color = cache.radiance_tex[cache.produced_slot];
		}
		rb_data->screen_history.input_frame = frame;
		rb_data->screen_history.projection = p_render_data->scene_data->get_cam_projection();
		rb_data->screen_history.camera = p_render_data->scene_data->cam_transform;
		rb_data->screen_history.color_uv_offset = run_taau && !water_pyramid ? jitter_pixels / Vector2(screen_size) : Vector2();
		// Water mip zero has already applied the exposure multiplier.
		rb_data->screen_history.luminance_multiplier = water_pyramid ? 1.0f : rb->get_luminance_multiplier();
		rb_data->prev_view_proj = curr_view_proj;
		rb_data->last_valid_depth_ping = rb_data->curr_depth_ping;
		rb_data->last_resolved_depth = rb_data->gbuf_depth[rb_data->curr_depth_ping];
		if (use_msaa) {
			rb_data->last_resolved_depth = copy_depth ? rb->get_texture_slice(RB_SCOPE_BUFFERS, RB_TEX_BACK_DEPTH, 0, 0) : rb->get_depth_texture(0);
		}
		rb_data->prev_frame_valid = true;
		if (!use_msaa && rb_data->sdsm.requested) {
			rb_data->sdsm.requested = false;
			if (rb_data->sdsm.last_view_frame == frame) {
				_sample_shadow_depths(rb_data, frame);
			}
		}
	}

	if (use_msaa && !msaa_gi && rb_data.is_valid()) {
		rb_data->prev_frame_valid = false;
		rb_data->velocity_static_cleared = false;
		rb_data->last_resolved_depth = RID();
		rb_data->screen_history.valid = false;
	}

	if (!is_reflection_probe && rb_data.is_valid()) {
		RENDER_TIMESTAMP("PostProcess & Tonemap");
		if (ce_has_post_transparent) {
			_process_compositor_effects(RSE::COMPOSITOR_EFFECT_CALLBACK_TYPE_POST_TRANSPARENT, p_render_data);
		}
		if (using_engine_taau && mobile_taau) {
			RD::get_singleton()->draw_command_begin_label("Mobile TAAU");
			mobile_taau->process(rb,
					p_render_data->scene_data->cam_projection, p_render_data->scene_data->cam_transform,
					p_render_data->scene_data->prev_cam_projection, p_render_data->scene_data->prev_cam_transform,
					p_render_data->scene_data->taa_jitter, static_velocity);
			RD::get_singleton()->draw_command_end_label();
		}
		_render_buffers_post_process_and_tonemap(p_render_data, use_msaa);
		_disable_clear_request(p_render_data);
	}

	_render_buffers_debug_draw(p_render_data);
	RENDER_TIMESTAMP("Unified Scene End");
	if (measure_water) RD::get_singleton()->capture_timestamp(SNAME("Water budget frame end"));
}

/* Shadow & Secondary Pass Helpers */

void RenderAngeUnified::_render_shadow_pass(RID p_light, RID p_shadow_atlas, int p_pass, const PagedArray<RenderGeometryInstance *> &p_instances, float p_lod_distance_multiplier, float p_screen_mesh_lod_threshold, bool p_open_pass, bool p_close_pass, bool p_clear_region, RenderingServerTypes::RenderInfo *p_render_info, const Transform3D &p_main_cam_transform) {
	RendererRD::LightStorage *light_storage = RendererRD::LightStorage::get_singleton();
	ERR_FAIL_COND(!light_storage->owns_light_instance(p_light));
	RID base = light_storage->light_instance_get_base_light(p_light);

	Rect2i atlas_rect;
	uint32_t shadow_atlas_size = 1;
	RID atlas_fb;
	float zfar = 0.0f;
	float split_far = 0.0f;
	bool using_dp = false;
	bool using_dp_flip = false;
	bool use_pancake = false;
	bool render_cubemap = false;
	bool finalize_cubemap = false;
	Vector2i dp_offset;
	RID render_fb;
	RID render_texture;
	Projection light_projection;
	Transform3D light_transform;
	bool flip_y = false;
	const bool is_directional_light = (light_storage->light_get_type(base) == RSE::LIGHT_DIRECTIONAL);

	if (is_directional_light) {
		if (light_storage->light_instance_get_shadow_pass(p_light) != get_scene_pass()) {
			light_storage->light_instance_set_directional_rect(p_light, light_storage->get_directional_shadow_rect());
			light_storage->directional_shadow_increase_current_light();
			light_storage->light_instance_set_shadow_pass(p_light, get_scene_pass());
		}

		use_pancake = light_storage->light_get_param(base, RSE::LIGHT_PARAM_SHADOW_PANCAKE_SIZE) > 0.0f;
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
			if (p_pass != 0) {
				atlas_rect.position.y += atlas_rect.size.height;
			}
		}

		float directional_shadow_size = MAX(1.0f, float(light_storage->directional_shadow_get_size()));
		Rect2 atlas_rect_norm = atlas_rect;
		atlas_rect_norm.position /= directional_shadow_size;
		atlas_rect_norm.size /= directional_shadow_size;
		light_storage->light_instance_set_directional_shadow_atlas_rect(p_light, p_pass, atlas_rect_norm);

		zfar = RSG::light_storage->light_get_param(base, RSE::LIGHT_PARAM_RANGE);
		split_far = light_storage->light_instance_get_directional_shadow_split(p_light, p_pass);
		render_fb = light_storage->direction_shadow_get_fb();
		flip_y = true;
	} else {
		ERR_FAIL_COND(!light_storage->owns_shadow_atlas(p_shadow_atlas));
		ERR_FAIL_COND(!light_storage->shadow_atlas_owns_light_instance(p_shadow_atlas, p_light));
		RSG::light_storage->shadow_atlas_update(p_shadow_atlas);

		uint32_t key = light_storage->shadow_atlas_get_light_instance_key(p_shadow_atlas, p_light);
		uint32_t quadrant = (key >> RendererRD::LightStorage::QUADRANT_SHIFT) & 0x3;
		uint32_t shadow = key & RendererRD::LightStorage::SHADOW_INDEX_MASK;
		uint32_t subdivision = light_storage->shadow_atlas_get_quadrant_subdivision(p_shadow_atlas, quadrant);
		ERR_FAIL_INDEX((int)shadow, light_storage->shadow_atlas_get_quadrant_shadow_size(p_shadow_atlas, quadrant));

		shadow_atlas_size = light_storage->shadow_atlas_get_size(p_shadow_atlas);
		uint32_t quadrant_size = shadow_atlas_size >> 1;
		uint32_t shadow_size = quadrant_size / subdivision;

		atlas_rect = Rect2i(
				(quadrant & 1) * quadrant_size + (shadow % subdivision) * shadow_size,
				(quadrant >> 1) * quadrant_size + (shadow / subdivision) * shadow_size,
				shadow_size,
				shadow_size);

		zfar = light_storage->light_get_param(base, RSE::LIGHT_PARAM_RANGE);

		if (light_storage->light_get_type(base) == RSE::LIGHT_OMNI) {
			bool wrap = (shadow + 1) % subdivision == 0;
			dp_offset = wrap ? Vector2i(1 - subdivision, 1) : Vector2i(1, 0);
			if (light_storage->light_omni_get_shadow_mode(base) == RSE::LIGHT_OMNI_SHADOW_CUBE) {
				render_texture = light_storage->get_cubemap(shadow_size / 2);
				render_fb = light_storage->get_cubemap_fb(shadow_size / 2, p_pass);
				light_projection = light_storage->light_instance_get_shadow_camera(p_light, p_pass);
				light_transform = light_storage->light_instance_get_shadow_transform(p_light, p_pass);
				render_cubemap = true;
				finalize_cubemap = (p_pass == 5);
				atlas_fb = light_storage->shadow_atlas_get_fb(p_shadow_atlas);
				if (p_pass == 0) {
					_render_shadow_begin();
				}
			} else {
				atlas_rect.position += Vector2i(1, 1);
				atlas_rect.size -= Vector2i(2, 2);
				atlas_rect.position += p_pass * atlas_rect.size * dp_offset;
				light_projection = light_storage->light_instance_get_shadow_camera(p_light, 0);
				light_transform = light_storage->light_instance_get_shadow_transform(p_light, 0);
				using_dp = true;
				using_dp_flip = (p_pass == 1);
				render_fb = light_storage->shadow_atlas_get_fb(p_shadow_atlas);
				flip_y = true;
			}
		} else if (light_storage->light_get_type(base) == RSE::LIGHT_SPOT) {
			light_projection = light_storage->light_instance_get_shadow_camera(p_light, 0);
			light_transform = light_storage->light_instance_get_shadow_transform(p_light, 0);
			render_fb = light_storage->shadow_atlas_get_fb(p_shadow_atlas);
			flip_y = true;
		} else if (light_storage->light_get_type(base) == RSE::LIGHT_AREA) {
			Vector2 area_sz = light_storage->light_area_get_size(base);
			zfar += area_sz.length() * 0.5f;
			light_transform = light_storage->light_instance_get_shadow_transform(p_light, 0);
			light_projection = light_storage->light_instance_get_shadow_camera(p_light, 0);
			render_fb = light_storage->shadow_atlas_get_fb(p_shadow_atlas);
			flip_y = true;
			using_dp = true;
		}
	}

	if (render_cubemap) {
		_render_shadow_append(render_fb, p_instances, light_projection, light_transform, zfar, 0, 0, false, false, use_pancake, p_lod_distance_multiplier, p_screen_mesh_lod_threshold, Rect2i(), false, true, true, true, p_render_info, p_main_cam_transform, false, 0);
		if (finalize_cubemap) {
			_render_shadow_process();
			_render_shadow_end();
			Rect2 norm = atlas_rect;
			norm.position /= float(shadow_atlas_size);
			norm.size /= float(shadow_atlas_size);
			copy_effects->copy_cubemap_to_dp(render_texture, atlas_fb, norm, atlas_rect.size, light_projection.get_z_near(), zfar, false);
			norm.position += Vector2(dp_offset) * norm.size;
			copy_effects->copy_cubemap_to_dp(render_texture, atlas_fb, norm, atlas_rect.size, light_projection.get_z_near(), zfar, true);
			light_storage->light_instance_set_shadow_transform(p_light, Projection(), light_storage->light_instance_get_base_transform(p_light), zfar, 0, 0, 0);
		}
	} else {
		_render_shadow_append(render_fb, p_instances, light_projection, light_transform, zfar, 0, 0, using_dp, using_dp_flip, use_pancake, p_lod_distance_multiplier, p_screen_mesh_lod_threshold, atlas_rect, flip_y, p_clear_region, p_open_pass, p_close_pass, p_render_info, p_main_cam_transform, is_directional_light, p_pass, PASS_MODE_SHADOW, split_far);
		if (is_directional_light) {
			auto &pass = scene_state.shadow_passes[scene_state.shadow_passes.size() - 1];
			pass.light = p_light;
			pass.light_version = light_storage->light_get_version(base);
			pass.pancake = use_pancake;
		}
	}
}

void RenderAngeUnified::_render_shadow_begin() {
	scene_state.shadow_passes.clear();
	_update_render_base_uniform_set();
	render_list[RENDER_LIST_SECONDARY].clear();
}

void RenderAngeUnified::_render_shadow_append(RID p_framebuffer, const PagedArray<RenderGeometryInstance *> &p_instances, const Projection &p_projection, const Transform3D &p_transform, float p_zfar, float p_bias, float p_normal_bias, bool p_use_dp, bool p_use_dp_flip, bool p_use_pancake, float p_lod_distance_multiplier, float p_screen_mesh_lod_threshold, const Rect2i &p_rect, bool p_flip_y, bool p_clear_region, bool p_begin, bool p_end, RenderingServerTypes::RenderInfo *p_render_info, const Transform3D &p_main_cam_transform, bool p_is_directional, int32_t p_cascade_index, PassMode p_override_mode, float p_split_far) {
	if (p_render_info) {
		p_render_info->info[RSE::VIEWPORT_RENDER_INFO_TYPE_SHADOW][RSE::VIEWPORT_RENDER_INFO_DRAW_CALLS_IN_FRAME] += p_instances.size();
		p_render_info->info[RSE::VIEWPORT_RENDER_INFO_TYPE_SHADOW][RSE::VIEWPORT_RENDER_INFO_OBJECTS_IN_FRAME] += p_instances.size();
	}

	RenderSceneDataRD scene_data;
	scene_data.flip_y = !p_flip_y;
	scene_data.cam_projection = p_projection;
	scene_data.cam_transform = p_transform;
	scene_data.view_projection[0] = p_projection;
	scene_data.z_near = 0.0f;
	scene_data.z_far = p_zfar;
	scene_data.lod_distance_multiplier = p_lod_distance_multiplier;
	scene_data.dual_paraboloid_side = p_use_dp_flip ? -1 : 1;
	scene_data.opaque_prepass_threshold = 0.1f;
	scene_data.time = time;
	scene_data.time_step = time_step;
	scene_data.main_cam_transform = p_main_cam_transform;
	scene_data.shadow_pass = p_override_mode != PASS_MODE_RSM && p_override_mode != PASS_MODE_VOXEL;

	RenderDataRD render_data;
	render_data.scene_data = &scene_data;
	render_data.instances = &p_instances;
	render_data.render_info = p_render_info;

	Size2i screen_size = RD::get_singleton()->framebuffer_get_size(p_framebuffer);
	Size2i viewport_size = p_rect.size == Size2i() ? screen_size : p_rect.size;
	_setup_environment(&render_data, true, screen_size, viewport_size, Color(), false, p_use_pancake);

	scene_data.screen_mesh_lod_threshold = (get_debug_draw_mode() == RSE::VIEWPORT_DEBUG_DRAW_DISABLE_LOD) ? 0.0f : p_screen_mesh_lod_threshold;

	PassMode pass_mode = (p_override_mode == PASS_MODE_RSM || p_override_mode == PASS_MODE_VOXEL) ? p_override_mode : (p_use_dp ? PASS_MODE_SHADOW_DP : PASS_MODE_SHADOW);

	uint32_t from = render_list[RENDER_LIST_SECONDARY].elements.size();
	_fill_render_list(RENDER_LIST_SECONDARY, &render_data, pass_mode, true);
	uint32_t count = render_list[RENDER_LIST_SECONDARY].elements.size() - from;
	render_list[RENDER_LIST_SECONDARY].sort_by_key_range(from, count);
	_fill_instance_data(RENDER_LIST_SECONDARY, from, count, false);

	bool flip_cull = p_use_dp_flip;
	if (p_flip_y) {
		flip_cull = !flip_cull;
	}

	SceneState::ShadowPass sp;
	sp.element_from = from;
	sp.element_count = count;
	sp.flip_cull = flip_cull;
	sp.flip_y = p_flip_y;
	sp.pass_mode = pass_mode;
	sp.screen_mesh_lod_threshold = scene_data.screen_mesh_lod_threshold;
	sp.lod_distance_multiplier = scene_data.lod_distance_multiplier;
	sp.framebuffer = p_framebuffer;
	sp.clear_depth = p_begin || p_clear_region;
	sp.rect = p_rect;
	sp.is_directional = p_is_directional;
	sp.cascade_index = p_cascade_index;
	sp.projection = p_projection;
	sp.transform = p_transform;
	sp.zfar = p_zfar;
	sp.split_far = p_split_far;
	scene_state.shadow_passes.push_back(sp);
}

void RenderAngeUnified::_render_shadow_process() {
	RD *rd = RD::get_singleton();
	if (scene_state.instance_buffer[RENDER_LIST_SECONDARY].get_size(0u) > 0u) {
		rd->buffer_flush(scene_state.instance_buffer[RENDER_LIST_SECONDARY]._get(0u));
	}
	if (scene_state.shadow_passes.is_empty()) {
		return;
	}
	const RendererRD::MaterialStorage::Samplers &default_samplers = RendererRD::MaterialStorage::get_singleton()->samplers_rd_get_default();
	RenderPassUsetKey base_key;
	_build_base_render_pass_uset_key(base_key, scene_shader.default_shader_rd, RENDER_LIST_SECONDARY, nullptr, false, RID(), default_samplers, false, 0u, false);
	const RID non_voxel_geom = base_key.voxel_geom;
	const RID non_voxel_params = base_key.voxel_params;
	RID voxel_shader;
	RID voxel_geom;
	RID voxel_params;

	const uint32_t pass_count = scene_state.shadow_passes.size();
	for (uint32_t i = 0; i < pass_count; i++) {
		SceneState::ShadowPass &sp = scene_state.shadow_passes[i];
		const uint32_t pass_offset = pass_count - 1u - i;
		const bool is_voxel = (sp.pass_mode == PASS_MODE_VOXEL);
		RenderPassUsetKey key = base_key;
		key.scene_ubo = scene_state.uniform_buffers._get(uint32_t(0u - pass_offset));
		if (is_voxel) {
			if (voxel_shader.is_null()) {
				voxel_shader = scene_shader.default_material_shader_ptr->get_shader_variant(SceneShaderAngeUnified::SHADER_VERSION_VOXEL_PASS, false);
				voxel_geom = world_voxels.get_geometry(true);
				voxel_params = world_voxels.get_params(true);
			}
			key.shader_rd = voxel_shader;
			key.voxel_geom = voxel_geom;
			key.voxel_params = voxel_params;
		} else {
			key.voxel_geom = non_voxel_geom;
			key.voxel_params = non_voxel_params;
		}
		uint32_t bh = hash_murmur3_one_64(key.shader_rd.get_id());
		bh = hash_murmur3_one_32((uint32_t(RENDER_LIST_SECONDARY) << 8) | (pass_offset & 0x3Fu) | (is_voxel ? 0x40u : 0u), bh);
		bh = hash_murmur3_one_64(key.scene_ubo.get_id(), bh);
		const uint32_t bucket = hash_fmix32(bh) & (RP_USET_MEMO_BUCKETS - 1u);
		sp.rp_uniform_set = _resolve_cached_render_pass_uset(key, bucket, default_samplers);
	}
}

bool RenderAngeUnified::_reuse_directional_shadow_atlas(uint32_t p_end, RID p_atlas, Size2i p_size, bool p_far_leaf_cutout, const DirectionalShadowCache::Flora &p_flora) {
	auto &cache = directional_shadow_cache;
	const uint64_t frame = RSG::rasterizer->get_frame_number();
	const uint64_t epoch = RendererUtilities::get_gi_scene_mutation_epoch();
	bool match = cache.valid && cache.atlas == p_atlas && cache.flora == p_flora && frame == cache.frame + 1 && cache.epoch == epoch && cache.size == p_size &&
			cache.far_leaf_cutout == p_far_leaf_cutout && cache.cascades.size() == p_end;
	cache.valid = false;
	const auto &samplers = RendererRD::MaterialStorage::get_singleton()->samplers_rd_get_default();
	match = match && memcmp(cache.samplers.rids, samplers.rids, sizeof(samplers.rids)) == 0;
	cache.samplers = samplers;
	cache.cascades.resize(p_end);
	const auto &list = render_list[RENDER_LIST_SECONDARY];
	const auto *meshes = RendererRD::MeshStorage::get_singleton();
	const SceneShaderAngeUnified::MaterialData *checked_material = nullptr;
	bool request_redraw = false;
	uint32_t caster = 0;
	for (uint32_t i = 0; i < p_end; ++i) {
		const auto &pass = scene_state.shadow_passes[i];
		if (!pass.is_directional || pass.pass_mode != PASS_MODE_SHADOW || pass.cascade_index < 0 || pass.light.is_null() ||
				pass.element_from != caster || pass.element_from > list.elements.size() || pass.element_count > list.elements.size() - pass.element_from ||
				(pass.element_count && (pass.rp_uniform_set.is_null() || !RD::get_singleton()->uniform_set_is_valid(pass.rp_uniform_set)))) {
			return false;
		}
		auto &prev = cache.cascades[i];
		match = match && prev.framebuffer == pass.framebuffer && prev.light == pass.light && prev.light_version == pass.light_version &&
				prev.cascade_index == pass.cascade_index && prev.rect == pass.rect && prev.projection == pass.projection &&
				prev.transform == pass.transform && prev.zfar == pass.zfar && prev.split_far == pass.split_far &&
				prev.lod_distance_multiplier == pass.lod_distance_multiplier && prev.screen_mesh_lod_threshold == pass.screen_mesh_lod_threshold &&
				prev.flip_cull == pass.flip_cull && prev.flip_y == pass.flip_y && prev.pancake == pass.pancake && prev.element_count == pass.element_count;
		prev = pass;

		for (uint32_t j = pass.element_from; j < pass.element_from + pass.element_count; ++j) {
			const auto *surface = list.elements[j];
			const auto *owner = surface->owner;
			const bool shared = surface->flags & GeometryInstanceSurfaceDataCache::FLAG_USES_SHARED_SHADOW_MATERIAL;
			const auto *shader = surface->shader_shadow;
			const auto *material = shared ? nullptr : surface->material;
			void *shadow_surface = shared ? surface->surface_shadow : surface->surface;
			if (owner->data->base_type != RSE::INSTANCE_MESH || owner->data->skeleton.is_valid() || owner->mesh_instance.is_valid() ||
					owner->instance_count != 1 || owner->prev_transform_dirty || !surface->surface || !shadow_surface ||
					!shader || shader->version.is_null()) {
				return false;
			}
			if (!shared) {
				if (owner->shader_uniforms_offset >= 0 || !material || material->shader_data != shader ||
						(surface->surface_shadow && surface->surface_shadow != shadow_surface) ||
						material->uniform_set != surface->material_uniform_set || material->uniform_set != surface->material_uniform_set_shadow) {
					return false;
				}
				if (material != checked_material) {
					if (!material->has_static_shadow_inputs()) {
						return false;
					}
					checked_material = material;
				}
			}
			request_redraw |= shader->uses_time;
			const DirectionalShadowCache::Caster current = {
				meshes->mesh_surface_get_vertex_buffer(surface->surface), meshes->mesh_surface_get_vertex_buffer(shadow_surface),
				shadow_surface, shader->version, material ? material->get_material_rid() : RID(), surface->material_uniform_set_shadow,
				shader->code_revision, material ? material->param_revision : 0, owner->transform, list.element_info[j].lod_index,
				bool(surface->flags & GeometryInstanceSurfaceDataCache::FLAG_USES_DOUBLE_SIDED_SHADOWS), owner->mirror, owner->non_uniform_scale, shared
			};
			if (current.vertices.is_null() || current.shadow_vertices.is_null()) {
				return false;
			}
			if (caster < cache.casters.size()) {
				auto &old = cache.casters[caster];
				match = match && old == current;
				old = current;
			} else {
				cache.casters.push_back(current);
				match = false;
			}
			++caster;
		}
	}
	cache.casters.resize(caster);
	cache.atlas = p_atlas;
	cache.flora = p_flora;
	cache.size = p_size;
	cache.epoch = epoch;
	cache.frame = frame;
	cache.far_leaf_cutout = p_far_leaf_cutout;
	cache.valid = true;
	if (match && request_redraw) {
		// Preserve _render_list's redraw request for color-only TIME users.
		RenderingServerDefault::redraw_request();
	}
	return match;
}

bool RenderAngeUnified::_render_shadow_end(Ref<RenderSceneBuffersRD> p_rb, bool p_far_leaf_cutout, uint32_t p_directional_count) {
	auto *light_storage = RendererRD::LightStorage::get_singleton();
	const RID atlas = light_storage->directional_shadow_get_texture();
	const RID atlas_fb = light_storage->direction_shadow_get_fb();
	bool directional_reused = false;
	RD *rd = RD::get_singleton();
	const bool valid_atlas = p_directional_count > 0 && p_directional_count <= scene_state.shadow_passes.size() &&
			rd->texture_is_valid(atlas) && rd->framebuffer_is_valid(atlas_fb);
	if (!valid_atlas) {
		directional_shadow_cache.valid = false;
	}
	const bool has_flora_shadow = p_rb.is_valid() && p_rb->is_flora_tile_vis_active() && p_rb->get_flora_shadow_callback().is_valid();
	DirectionalShadowCache::Flora flora;
	if (has_flora_shadow) {
		flora.has_shadow = true;
		flora.rb_id = uint64_t(p_rb->get_instance_id());
		const Callable &callback = p_rb->get_flora_shadow_callback();
		// Only a producer opting in to the static draw and metadata-only callback
		// contract can skip rasterization. Older extensions always redraw.
		if (!callback.is_custom() && p_rb->has_meta(SNAME("_ange_flora_shadow_key"))) {
			const Variant key = p_rb->get_meta(SNAME("_ange_flora_shadow_key"), int64_t(0));
			if (key.get_type() == Variant::INT) {
				flora.shadow_key = uint64_t(int64_t(key));
				flora.callback_id = callback.get_object_id();
				flora.method = callback.get_method();
			}
		}
	}
	if (has_flora_shadow && !p_far_leaf_cutout) {
		const Callable &callback = p_rb->get_flora_shadow_callback();
		int cb_argc = 0;
		if (!callback.is_custom()) {
			const ObjectID oid = callback.get_object_id();
			const StringName method = callback.get_method();
			if (oid == cached_flora_shadow_obj && method == cached_flora_shadow_method && cached_flora_shadow_argc >= 0) {
				cb_argc = cached_flora_shadow_argc;
			} else {
				cb_argc = callback.get_argument_count();
				cached_flora_shadow_obj = oid;
				cached_flora_shadow_method = method;
				cached_flora_shadow_argc = cb_argc;
			}
		} else {
			cb_argc = callback.get_argument_count();
		}
		flora.accepts_cutout = (cb_argc == 8);
	}

	for (uint32_t pass_idx = 0; pass_idx < scene_state.shadow_passes.size();) {
		SceneState::ShadowPass &sp = scene_state.shadow_passes[pass_idx];
		if (sp.is_directional && sp.pass_mode == PASS_MODE_SHADOW) {
			// Consolidate all directional cascades sharing the directional shadow atlas
			// into a single DRAW_CLEAR_DEPTH render pass with dynamic viewport+scissor
			// per cascade (1 clear + 1 store instead of 1 empty clear + 4 load/store passes).
			const RID dir_fb = sp.framebuffer;
			const RD::FramebufferFormatID fb_format = rd->framebuffer_get_format(dir_fb);
			const Size2i fb_size = rd->framebuffer_get_size(dir_fb);
			uint32_t end = pass_idx + 1;
			while (end < scene_state.shadow_passes.size()) {
				const auto &next = scene_state.shadow_passes[end];
				if (!next.is_directional || next.pass_mode != PASS_MODE_SHADOW || next.framebuffer != dir_fb) {
					break;
				}
				++end;
			}
			// Only a complete directional prefix can own the persistent atlas. Local
			// shadows and the RSM may follow in the same batch on other framebuffers.
			if (!valid_atlas || pass_idx != 0 || end != p_directional_count || dir_fb != atlas_fb ||
					(has_flora_shadow && flora.shadow_key == 0)) {
				directional_shadow_cache.valid = false;
				directional_reused = false;
			} else {
				directional_reused = _reuse_directional_shadow_atlas(end, atlas, fb_size, p_far_leaf_cutout, flora);
			}
			// A negative draw list with a real cascade records its transform and
			// pending mask for the final resolve callback without issuing draws.
			const auto submit_flora = [&](const SceneState::ShadowPass &p_pass, int64_t p_list) {
				const Callable &callback = p_rb->get_flora_shadow_callback();
				const float zfar = p_pass.split_far > 0.0f ? p_pass.split_far : p_pass.zfar;
				if (flora.accepts_cutout && p_pass.cascade_index > 0) {
					callback.call(p_list, int64_t(fb_format), p_pass.cascade_index, p_pass.rect, p_pass.projection, p_pass.transform, zfar, false);
				} else {
					callback.call(p_list, int64_t(fb_format), p_pass.cascade_index, p_pass.rect, p_pass.projection, p_pass.transform, zfar);
				}
			};
			if (directional_reused) {
				if (has_flora_shadow) {
					for (uint32_t i = pass_idx; i < end; ++i) {
						submit_flora(scene_state.shadow_passes[i], -1);
					}
				}
				pass_idx = end;
				continue;
			}
			shadow_tiles.source_atlas = RID();
			const RD::DrawListID dl = rd->draw_list_begin(dir_fb, RD::DRAW_CLEAR_DEPTH, Vector<Color>(), 0.0f);
			if (dl == RD::INVALID_ID) {
				directional_shadow_cache.valid = false;
				pass_idx = end;
				continue;
			}
			while (pass_idx < end) {
				SceneState::ShadowPass &csp = scene_state.shadow_passes[pass_idx];
				const Rect2 cascade_rect = (csp.rect.size == Size2i()) ? Rect2(Vector2(), fb_size) : Rect2(csp.rect);
				rd->draw_list_set_viewport(dl, cascade_rect);
				rd->draw_list_disable_scissor(dl);
				if (csp.element_count > 0) {
					RenderListParameters params(render_list[RENDER_LIST_SECONDARY].elements.ptr() + csp.element_from, render_list[RENDER_LIST_SECONDARY].element_info.ptr() + csp.element_from, csp.element_count, csp.flip_cull, csp.pass_mode, csp.rp_uniform_set, scene_shader.default_specialization, false, Vector2(), csp.lod_distance_multiplier, csp.screen_mesh_lod_threshold, 1, csp.element_from);
					params.framebuffer_format = fb_format;
					_render_list(dl, fb_format, &params, 0, params.element_count);
					directional_shadow_cache.valid &= params.shadow_pipelines_ready;
				}
				if (has_flora_shadow) {
					submit_flora(csp, int64_t(dl));
				}
				pass_idx++;
			}
			rd->draw_list_end();
			continue;
		}
		if (pass_idx < p_directional_count || sp.framebuffer == atlas_fb) {
			directional_shadow_cache.valid = false;
			directional_reused = false;
			shadow_tiles.source_atlas = RID();
		}
		if (sp.pass_mode == PASS_MODE_VOXEL) {
			// Consolidate all 3 voxelization axes sharing the same dummy 128x128 framebuffer into
			// a single render pass with DRAW_IGNORE_COLOR_0 (voxel_dummy is never read).
			const RID voxel_fb = sp.framebuffer;
			const RD::FramebufferFormatID fb_format = rd->framebuffer_get_format(voxel_fb);
			bool has_any = false;
			uint32_t end_idx = pass_idx;
			while (end_idx < scene_state.shadow_passes.size()) {
				const SceneState::ShadowPass &vsp = scene_state.shadow_passes[end_idx];
				if (vsp.pass_mode != PASS_MODE_VOXEL || vsp.framebuffer != voxel_fb) {
					break;
				}
				has_any = has_any || (vsp.element_count > 0);
				end_idx++;
			}
			if (has_any) {
				const RD::DrawListID dl = rd->draw_list_begin(voxel_fb, RD::DRAW_IGNORE_COLOR_0);
				for (uint32_t vi = pass_idx; vi < end_idx; vi++) {
					SceneState::ShadowPass &vsp = scene_state.shadow_passes[vi];
					if (vsp.element_count == 0) {
						continue;
					}
					if (vsp.cascade_index != 1) {
						// X/Z orthographic views cover 32m vertically while the voxel grid spans only 16m (+/-8m -> y in [32, 96)); keep +/-2px guard.
						rd->draw_list_enable_scissor(dl, Rect2(0, 30, 128, 68));
					} else {
						rd->draw_list_disable_scissor(dl);
					}
					RenderListParameters params(render_list[RENDER_LIST_SECONDARY].elements.ptr() + vsp.element_from, render_list[RENDER_LIST_SECONDARY].element_info.ptr() + vsp.element_from, vsp.element_count, vsp.flip_cull, vsp.pass_mode, vsp.rp_uniform_set, scene_shader.default_specialization, false, Vector2(), vsp.lod_distance_multiplier, vsp.screen_mesh_lod_threshold, 1, vsp.element_from);
					params.framebuffer_format = fb_format;
					_render_list(dl, fb_format, &params, 0, params.element_count);
				}
				rd->draw_list_end();
			}
			pass_idx = end_idx;
			continue;
		}
		pass_idx++;
		RenderListParameters params(render_list[RENDER_LIST_SECONDARY].elements.ptr() + sp.element_from, render_list[RENDER_LIST_SECONDARY].element_info.ptr() + sp.element_from, sp.element_count, sp.flip_cull, sp.pass_mode, sp.rp_uniform_set, scene_shader.default_specialization, false, Vector2(), sp.lod_distance_multiplier, sp.screen_mesh_lod_threshold, 1, sp.element_from);
		if (sp.pass_mode == PASS_MODE_RSM) {
			Vector<Color> rsm_clear = { Color(0, 0, 0, 0), Color(0.5f, 0.5f, 0.5f, 0) };
			_render_list_with_draw_list(&params, sp.framebuffer, RD::DRAW_CLEAR_ALL, rsm_clear, 0.0f, 0, sp.rect);
		} else {
			_render_list_with_draw_list(&params, sp.framebuffer, sp.clear_depth ? RD::DRAW_CLEAR_DEPTH : RD::DRAW_DEFAULT_ALL, Vector<Color>(), 0.0f, 0, sp.rect);
		}
	}

	if (has_flora_shadow) {
		p_rb->get_flora_shadow_callback().call(int64_t(-1), int64_t(0), int32_t(-1), Rect2i(), Projection(), Transform3D(), 0.0);
	}
	return directional_reused;
}

void RenderAngeUnified::_render_material(const Transform3D &p_cam_transform, const Projection &p_cam_projection, bool p_cam_orthogonal, const PagedArray<RenderGeometryInstance *> &p_instances, RID p_framebuffer, const Rect2i &p_region, float p_exposure_normalization) {
	_update_render_base_uniform_set();

	RenderSceneDataRD scene_data;
	scene_data.cam_projection = p_cam_projection;
	scene_data.cam_transform = p_cam_transform;
	scene_data.view_projection[0] = p_cam_projection;
	scene_data.emissive_exposure_normalization = p_exposure_normalization;
	scene_data.time = time;
	scene_data.time_step = time_step;
	scene_data.main_cam_transform = p_cam_transform;

	RenderDataRD render_data;
	render_data.scene_data = &scene_data;
	render_data.instances = &p_instances;

	Size2i screen_size = RD::get_singleton()->framebuffer_get_size(p_framebuffer);
	Size2i viewport_size = p_region.size == Size2i() ? screen_size : p_region.size;
	_setup_environment(&render_data, true, screen_size, viewport_size, Color());

	_fill_render_list(RENDER_LIST_SECONDARY, &render_data, PASS_MODE_DEPTH_MATERIAL);
	render_list[RENDER_LIST_SECONDARY].sort_by_key();
	_fill_instance_data(RENDER_LIST_SECONDARY);

	RID rp_set = _setup_render_pass_uniform_set(RENDER_LIST_SECONDARY, nullptr, false, RID(), RendererRD::MaterialStorage::get_singleton()->samplers_rd_get_default());
	RenderListParameters params(render_list[RENDER_LIST_SECONDARY].elements.ptr(), render_list[RENDER_LIST_SECONDARY].element_info.ptr(), render_list[RENDER_LIST_SECONDARY].elements.size(), true, PASS_MODE_DEPTH_MATERIAL, rp_set, scene_shader.default_specialization);
	Vector<Color> clear = { Color(0, 0, 0, 0), Color(0, 0, 0, 0), Color(0, 0, 0, 0), Color(0, 0, 0, 0), Color(0, 0, 0, 0) };
	RD::DrawListID dl = RD::get_singleton()->draw_list_begin(p_framebuffer, RD::DRAW_CLEAR_ALL, clear, 0.0f, 0, p_region);
	_render_list(dl, RD::get_singleton()->framebuffer_get_format(p_framebuffer), &params, 0, params.element_count);
	RD::get_singleton()->draw_list_end();
}

void RenderAngeUnified::_render_uv2(const PagedArray<RenderGeometryInstance *> &p_instances, RID p_framebuffer, const Rect2i &p_region) {
	_update_render_base_uniform_set();

	RenderSceneDataRD scene_data;
	scene_data.material_uv2_mode = true;
	scene_data.emissive_exposure_normalization = -1.0f;

	RenderDataRD render_data;
	render_data.scene_data = &scene_data;
	render_data.instances = &p_instances;

	Size2i screen_size = RD::get_singleton()->framebuffer_get_size(p_framebuffer);
	Size2i viewport_size = p_region.size == Size2i() ? screen_size : p_region.size;
	_setup_environment(&render_data, true, screen_size, viewport_size, Color());

	_fill_render_list(RENDER_LIST_SECONDARY, &render_data, PASS_MODE_DEPTH_MATERIAL);
	render_list[RENDER_LIST_SECONDARY].sort_by_key();
	_fill_instance_data(RENDER_LIST_SECONDARY);

	RID rp_set = _setup_render_pass_uniform_set(RENDER_LIST_SECONDARY, nullptr, false, RID(), RendererRD::MaterialStorage::get_singleton()->samplers_rd_get_default());
	RenderListParameters params(render_list[RENDER_LIST_SECONDARY].elements.ptr(), render_list[RENDER_LIST_SECONDARY].element_info.ptr(), render_list[RENDER_LIST_SECONDARY].elements.size(), true, PASS_MODE_DEPTH_MATERIAL, rp_set, scene_shader.default_specialization, false);
	Vector<Color> clear = { Color(0, 0, 0, 0), Color(0, 0, 0, 0), Color(0, 0, 0, 0), Color(0, 0, 0, 0), Color(0, 0, 0, 0) };
	RD::DrawListID dl = RD::get_singleton()->draw_list_begin(p_framebuffer, RD::DRAW_CLEAR_ALL, clear, 0.0f, 0, p_region);

	static const Vector2 uv_offsets[9] = {
		Vector2(-1, 1), Vector2(1, 1), Vector2(1, -1), Vector2(-1, -1),
		Vector2(-1, 0), Vector2(1, 0), Vector2(0, -1), Vector2(0, 1), Vector2(0, 0)
	};
	for (int i = 0; i < 9; i++) {
		params.uv_offset = Vector2(uv_offsets[i].x / MAX(1, p_region.size.width), uv_offsets[i].y / MAX(1, p_region.size.height));
		_render_list(dl, RD::get_singleton()->framebuffer_get_format(p_framebuffer), &params, 0, params.element_count);
	}
	params.uv_offset = Vector2();
	_render_list(dl, RD::get_singleton()->framebuffer_get_format(p_framebuffer), &params, 0, params.element_count);
	RD::get_singleton()->draw_list_end();
}

void RenderAngeUnified::_render_sdfgi(Ref<RenderSceneBuffersRD> p_render_buffers, const Vector3i &p_from, const Vector3i &p_size, const AABB &p_bounds, const PagedArray<RenderGeometryInstance *> &p_instances, const RID &p_albedo_texture, const RID &p_emission_texture, const RID &p_emission_aniso_texture, const RID &p_geom_facing_texture, float p_exposure_normalization) {
}

void RenderAngeUnified::_render_particle_collider_heightfield(RID p_fb, const Transform3D &p_cam_transform, const Projection &p_cam_projection, const PagedArray<RenderGeometryInstance *> &p_instances) {
	_update_render_base_uniform_set();

	RenderSceneDataRD scene_data;
	scene_data.flip_y = true;
	scene_data.cam_projection = p_cam_projection;
	scene_data.cam_transform = p_cam_transform;
	scene_data.view_projection[0] = p_cam_projection;
	scene_data.z_far = p_cam_projection.get_z_far();
	scene_data.time = time;
	scene_data.time_step = time_step;
	scene_data.main_cam_transform = p_cam_transform;

	RenderDataRD render_data;
	render_data.scene_data = &scene_data;
	render_data.instances = &p_instances;

	Size2i screen_size = RD::get_singleton()->framebuffer_get_size(p_fb);
	_setup_environment(&render_data, true, screen_size, screen_size, Color(), false, false);

	_fill_render_list(RENDER_LIST_SECONDARY, &render_data, PASS_MODE_SHADOW);
	render_list[RENDER_LIST_SECONDARY].sort_by_key();
	_fill_instance_data(RENDER_LIST_SECONDARY);

	RID rp_set = _setup_render_pass_uniform_set(RENDER_LIST_SECONDARY, nullptr, false, RID(), RendererRD::MaterialStorage::get_singleton()->samplers_rd_get_default());
	RenderListParameters params(render_list[RENDER_LIST_SECONDARY].elements.ptr(), render_list[RENDER_LIST_SECONDARY].element_info.ptr(), render_list[RENDER_LIST_SECONDARY].elements.size(), false, PASS_MODE_SHADOW, rp_set, scene_shader.default_specialization);
	_render_list_with_draw_list(&params, p_fb);
}

/* Instance Buffer & Render List */

void RenderAngeUnified::SceneState::grow_instance_buffer(RenderListType p_render_list, uint32_t p_req_element_count, bool p_append) {
	if (p_req_element_count > 0) {
		if (instance_buffer[p_render_list].get_size(0u) < p_req_element_count * sizeof(SceneState::InstanceData)) {
			instance_buffer[p_render_list].uninit();
			uint32_t new_size = Math::nearest_power_of_2_templated(MAX(uint64_t(INSTANCE_DATA_BUFFER_MIN_SIZE), p_req_element_count));
			instance_buffer[p_render_list].set_storage_size(0u, new_size * sizeof(SceneState::InstanceData));
			curr_gpu_ptr[p_render_list] = nullptr;
		}
		if (instance_buffer[p_render_list].prepare_for_map(p_append)) {
			curr_gpu_ptr[p_render_list] = nullptr;
		}
	}
}

void RenderAngeUnified::_fill_instance_data(RenderListType p_render_list, uint32_t p_offset, int32_t p_max_elements, bool p_update_buffer, bool p_gbuffer_only) {
	RenderList *rl = &render_list[p_render_list];
	uint32_t element_total = p_max_elements >= 0 ? uint32_t(p_max_elements) : rl->elements.size();
	rl->element_info.resize(p_offset + element_total);

	uint64_t frame = RSG::rasterizer->get_frame_number();
	scene_state.grow_instance_buffer(p_render_list, p_offset + element_total, p_offset != 0u);
	if (!scene_state.curr_gpu_ptr[p_render_list] && element_total > 0u) {
		element_total += p_offset;
		p_offset = 0u;
		scene_state.curr_gpu_ptr[p_render_list] = reinterpret_cast<SceneState::InstanceData *>(scene_state.instance_buffer[p_render_list].map_raw_for_upload(0u));
	}

#ifdef MODULE_TEXTURE_STREAMING_ENABLED
	TextureStreaming *texture_streaming = TextureStreaming::get_singleton();
#endif
	SceneState::InstanceData *gpu_base = scene_state.curr_gpu_ptr[p_render_list];
	for (uint32_t i = 0; i < element_total; i++) {
		GeometryInstanceSurfaceDataCache *surface = rl->elements[i + p_offset];
		GeometryInstanceAngeUnified *inst = surface->owner;

		SceneState::InstanceData &instance_data = gpu_base[i + p_offset];
		static constexpr float kIdentity3x4[12] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0 };
		if (inst->prev_transform_dirty && frame > inst->prev_transform_change_frame && inst->prev_transform_change_frame) {
			inst->prev_transform = inst->transform;
			memcpy(inst->prev_transform_3x4, inst->transform_3x4, sizeof(inst->prev_transform_3x4));
			inst->prev_transform_dirty = false;
		}

		if (inst->store_transform_cache) {
			memcpy(instance_data.transform, inst->transform_3x4, sizeof(inst->transform_3x4));
			memcpy(instance_data.prev_transform, inst->prev_transform_3x4, sizeof(inst->prev_transform_3x4));
#ifdef REAL_T_IS_DOUBLE
			RendererRD::MaterialStorage::split_double(inst->transform.origin.x, &instance_data.transform[3], &instance_data.model_precision[0]);
			RendererRD::MaterialStorage::split_double(inst->transform.origin.y, &instance_data.transform[7], &instance_data.model_precision[1]);
			RendererRD::MaterialStorage::split_double(inst->transform.origin.z, &instance_data.transform[11], &instance_data.model_precision[2]);
			RendererRD::MaterialStorage::split_double(inst->prev_transform.origin.x, &instance_data.prev_transform[3], &instance_data.prev_model_precision[0]);
			RendererRD::MaterialStorage::split_double(inst->prev_transform.origin.y, &instance_data.prev_transform[7], &instance_data.prev_model_precision[1]);
			RendererRD::MaterialStorage::split_double(inst->prev_transform.origin.z, &instance_data.prev_transform[11], &instance_data.prev_model_precision[2]);
#endif
		} else {
			memcpy(instance_data.transform, kIdentity3x4, sizeof(kIdentity3x4));
			memcpy(instance_data.prev_transform, kIdentity3x4, sizeof(kIdentity3x4));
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

		RenderElementInfo &info = rl->element_info[p_offset + i];
		info.value = uint32_t(surface->sort.sort_key1 & 0x1FF);
		if (p_render_list != RENDER_LIST_SECONDARY) {
			info.has_local_lights = fill_push_constant_instance_indices(&instance_data, inst, frame, p_gbuffer_only);
		} else {
			// Shadow / depth-only / RSM secondary passes never sample local lights, decals, or reflection probes.
			instance_data.omni_lights[0] = 0xFFFFFFFFu;
			instance_data.omni_lights[1] = 0xFFFFFFFFu;
			instance_data.spot_lights[0] = 0xFFFFFFFFu;
			instance_data.spot_lights[1] = 0xFFFFFFFFu;
			instance_data.area_lights[0] = 0xFFFFFFFFu;
			instance_data.area_lights[1] = 0xFFFFFFFFu;
			instance_data.decals[0] = 0xFFFFFFFFu;
			instance_data.decals[1] = 0xFFFFFFFFu;
			instance_data.reflection_probes[0] = 0xFFFFFFFFu;
			instance_data.reflection_probes[1] = 0xFFFFFFFFu;
		}

		uint32_t material_feedback_index = UINT32_MAX;
#ifdef MODULE_TEXTURE_STREAMING_ENABLED
		if (surface->material->material_feedback_rid.is_valid()) {
			material_feedback_index = texture_streaming->feedback_buffer_material_index(surface->material->material_feedback_rid);
		}
#endif
		instance_data.set_compressed_aabb(surface->compressed_aabb);
		instance_data.material_feedback_index = material_feedback_index;
		instance_data.set_uv_scale(surface->compressed_uv_scale);
	}

	if (p_update_buffer && element_total > 0u) {
		RD::get_singleton()->buffer_flush(scene_state.instance_buffer[p_render_list]._get(0u));
	}
}

_FORCE_INLINE_ static uint32_t _ange_indices_to_primitives(RSE::PrimitiveType p_primitive, uint32_t p_indices) {
	static const uint32_t divisor[RSE::PRIMITIVE_MAX] = { 1, 2, 1, 3, 1 };
	static const uint32_t subtractor[RSE::PRIMITIVE_MAX] = { 0, 0, 1, 0, 2 };
	return (p_indices - subtractor[p_primitive]) / divisor[p_primitive];
}

void RenderAngeUnified::_fill_render_list(RenderListType p_render_list, const RenderDataRD *p_render_data, PassMode p_pass_mode, bool p_append, bool p_defer_fog) {
	RendererRD::MeshStorage *mesh_storage = RendererRD::MeshStorage::get_singleton();

	if (p_render_list == RENDER_LIST_OPAQUE) {
		receiver_mask_count = 0;
		scene_state.used_screen_texture = false;
		scene_state.used_depth_texture = false;
		scene_state.used_lightmap = false;
		scene_state.used_opaque_stencil = false;
		scene_state.has_dynamic_opaque_motion = false;
		scene_state.has_depth_writing_alpha = false;
		scene_state.has_custom_gbuffer_depth = false;
	}
	uint32_t lightmap_captures_used = 0;

	Plane near_plane(-p_render_data->scene_data->cam_transform.basis.get_column(Vector3::AXIS_Z), p_render_data->scene_data->cam_transform.origin);
	near_plane.d += p_render_data->scene_data->cam_projection.get_z_near();
	float z_max = MAX(1.0f, p_render_data->scene_data->cam_projection.get_z_far() - p_render_data->scene_data->cam_projection.get_z_near());

	if (p_pass_mode == PASS_MODE_GBUFFER && !p_append) {
		gbuffer_model_mask = 0;
	}
	RenderList *rl = &render_list[p_render_list];
	_update_dirty_geometry_instances();

	if (!p_append) {
		rl->clear();
		if (p_render_list == RENDER_LIST_OPAQUE) {
			render_list[RENDER_LIST_CUSTOM_FORWARD].clear();
			render_list[RENDER_LIST_ALPHA].clear();
			scratch_skinned_instances.clear();
		}
	}

	for (int i = 0; i < (int)p_render_data->instances->size(); i++) {
		GeometryInstanceAngeUnified *inst = static_cast<GeometryInstanceAngeUnified *>((*p_render_data->instances)[i]);

		Vector3 center = inst->transform.origin;
		if (p_render_data->scene_data->cam_orthogonal) {
			if (inst->use_aabb_center) {
				center = inst->transformed_aabb.get_support(-near_plane.normal);
			}
			inst->depth = near_plane.distance_to(center) - inst->sorting_offset;
		} else {
			if (inst->use_aabb_center) {
				center = inst->transformed_aabb.position + (inst->transformed_aabb.size * 0.5f);
			}
			inst->depth = p_render_data->scene_data->cam_transform.origin.distance_to(center) - inst->sorting_offset;
		}
		uint32_t depth_layer = CLAMP(int(inst->depth * 16.0f / z_max), 0, 15);

		uint32_t flags = inst->base_flags;
		if (inst->non_uniform_scale) {
			flags |= INSTANCE_DATA_FLAGS_NON_UNIFORM_SCALE;
		}
		if (inst->data->skeleton.is_valid()) {
			flags |= INSTANCE_DATA_FLAGS_DYNAMIC;
			if (p_render_list == RENDER_LIST_OPAQUE) {
				scratch_skinned_instances.push_back(inst);
			}
		}

		bool uses_lightmap = false;
		if (p_render_list == RENDER_LIST_OPAQUE) {
			if (inst->lightmap_instance.is_valid()) {
				int32_t lm_idx = -1;
				for (uint32_t j = 0; j < scene_state.lightmaps_used; j++) {
					if (scene_state.lightmap_ids[j] == inst->lightmap_instance) {
						lm_idx = j;
						break;
					}
				}
				if (lm_idx >= 0) {
					inst->gi_offset_cache = (inst->lightmap_slice_index << 16) | uint32_t(lm_idx);
					flags |= INSTANCE_DATA_FLAG_USE_LIGHTMAP;
					if (scene_state.lightmap_has_sh[lm_idx]) {
						flags |= INSTANCE_DATA_FLAG_USE_SH_LIGHTMAP;
					}
					uses_lightmap = true;
				} else {
					inst->gi_offset_cache = 0xFFFFFFFFu;
				}
			} else if (inst->lightmap_sh && lightmap_captures_used < scene_state.max_lightmap_captures) {
				const Color *src_cap = inst->lightmap_sh->sh;
				LightmapCaptureData &lcd = scene_state.lightmap_captures[lightmap_captures_used];
				for (int j = 0; j < 9; j++) {
					lcd.sh[j * 4 + 0] = src_cap[j].r;
					lcd.sh[j * 4 + 1] = src_cap[j].g;
					lcd.sh[j * 4 + 2] = src_cap[j].b;
					lcd.sh[j * 4 + 3] = src_cap[j].a;
				}
				flags |= INSTANCE_DATA_FLAG_USE_LIGHTMAP_CAPTURE;
				inst->gi_offset_cache = lightmap_captures_used++;
				uses_lightmap = true;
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

		float lod_distance = p_render_data->scene_data->cam_orthogonal ? 1.0f : -1.0f;

		bool receiver_slot_assigned = false;
		GeometryInstanceSurfaceDataCache *surf = inst->surface_caches;
		while (surf) {
			surf->sort.uses_lightmap = 0;

			if (p_render_data->scene_data->screen_mesh_lod_threshold > 0.0f && mesh_storage->mesh_surface_has_lod(surf->surface)) {
				if (lod_distance < 0.0f) {
					Vector3 aabb_min = inst->transformed_aabb.position;
					Vector3 aabb_max = inst->transformed_aabb.position + inst->transformed_aabb.size;
					Vector3 cam_pos = p_render_data->scene_data->main_cam_transform.origin;
					lod_distance = Vector3(0, 0, 0).max(aabb_min - cam_pos).max(cam_pos - aabb_max).length();
				}
				uint32_t indices = 0;
				surf->sort.lod_index = mesh_storage->mesh_surface_get_lod(surf->surface, inst->lod_model_scale * inst->lod_bias, lod_distance * p_render_data->scene_data->lod_distance_multiplier, p_render_data->scene_data->screen_mesh_lod_threshold, indices);
				if (p_render_data->render_info) {
					indices = _ange_indices_to_primitives(surf->primitive, indices);
					if (p_render_list == RENDER_LIST_OPAQUE) {
						p_render_data->render_info->info[RSE::VIEWPORT_RENDER_INFO_TYPE_VISIBLE][RSE::VIEWPORT_RENDER_INFO_PRIMITIVES_IN_FRAME] += indices;
					} else if (p_render_list == RENDER_LIST_SECONDARY) {
						p_render_data->render_info->info[RSE::VIEWPORT_RENDER_INFO_TYPE_SHADOW][RSE::VIEWPORT_RENDER_INFO_PRIMITIVES_IN_FRAME] += indices;
					}
				}
			} else {
				surf->sort.lod_index = 0;
				if (p_render_data->render_info) {
					uint32_t to_draw = _ange_indices_to_primitives(surf->primitive, mesh_storage->mesh_surface_get_vertices_drawn_count(surf->surface)) * inst->instance_count;
					if (p_render_list == RENDER_LIST_OPAQUE) {
						p_render_data->render_info->info[RSE::VIEWPORT_RENDER_INFO_TYPE_VISIBLE][RSE::VIEWPORT_RENDER_INFO_PRIMITIVES_IN_FRAME] += to_draw;
					} else if (p_render_list == RENDER_LIST_SECONDARY) {
						p_render_data->render_info->info[RSE::VIEWPORT_RENDER_INFO_TYPE_SHADOW][RSE::VIEWPORT_RENDER_INFO_PRIMITIVES_IN_FRAME] += to_draw;
					}
				}
			}

			if (p_pass_mode == PASS_MODE_GBUFFER || p_pass_mode == PASS_MODE_COLOR || p_pass_mode == PASS_MODE_COLOR_TRANSPARENT || p_pass_mode == PASS_MODE_MOTION_VECTORS) {
#ifdef DEBUG_ENABLED
				bool force_alpha = unlikely(get_debug_draw_mode() == RSE::VIEWPORT_DEBUG_DRAW_OVERDRAW);
#else
				bool force_alpha = false;
#endif
				if (!force_alpha && (surf->flags & GeometryInstanceSurfaceDataCache::FLAG_PASS_OPAQUE)) {
					// Geometry with custom depth/position or per-material fog writes its eligibility in Forward.
					bool use_forward = (surf->flags & GeometryInstanceSurfaceDataCache::FLAG_PASS_CUSTOM_FORWARD) || uses_lightmap || (p_defer_fog && surf->shader->uses_inline_fog);
					if (p_pass_mode == PASS_MODE_GBUFFER && !use_forward) {
						if (!receiver_slot_assigned) {
							// Three flag bits select the complete mask. Forward-only surfaces need no slot.
							uint32_t slot = 0;
							while (slot < receiver_mask_count && tile_lighting_constants.receiver_masks[slot] != inst->layer_mask) {
								++slot;
							}
							if (slot == receiver_mask_count && slot < MAX_TILE_RECEIVER_MASKS) {
								tile_lighting_constants.receiver_masks[receiver_mask_count++] = inst->layer_mask;
							}
							inst->receiver_mask_slot = slot;
							receiver_slot_assigned = true;
						}
						use_forward = inst->receiver_mask_slot >= MAX_TILE_RECEIVER_MASKS;
					}
					if (p_pass_mode == PASS_MODE_GBUFFER && use_forward) {
						render_list[RENDER_LIST_CUSTOM_FORWARD].add_element(surf);
					} else {
						rl->add_element(surf);
						if (p_pass_mode == PASS_MODE_GBUFFER) {
							scene_state.has_custom_gbuffer_depth |= surf->shader->writes_depth;
							if (!surf->shader->unshaded) {
								gbuffer_model_mask |= surf->shader->gbuffer_model_mask;
							}
						}
					}
					if ((inst->flags_cache & INSTANCE_DATA_FLAGS_DYNAMIC) || (surf->shader && surf->shader->uses_camera_dependent_vertex())) {
						scene_state.has_dynamic_opaque_motion = true;
					}
				}
				if (force_alpha || (surf->flags & GeometryInstanceSurfaceDataCache::FLAG_PASS_ALPHA)) {
					render_list[RENDER_LIST_ALPHA].add_element(surf);
					scene_state.has_depth_writing_alpha |= surf->shader->depth_draw == SceneShaderAngeUnified::ShaderData::DEPTH_DRAW_ALWAYS;
				}

				if (uses_lightmap) {
					surf->sort.uses_lightmap = 1;
					scene_state.used_lightmap = true;
				}
				if (surf->flags & GeometryInstanceSurfaceDataCache::FLAG_USES_SCREEN_TEXTURE) {
					scene_state.used_screen_texture = true;
				}
				if (surf->flags & GeometryInstanceSurfaceDataCache::FLAG_USES_DEPTH_TEXTURE) {
					scene_state.used_depth_texture = true;
				}
			} else if (p_pass_mode == PASS_MODE_SHADOW || p_pass_mode == PASS_MODE_SHADOW_DP) {
				if (surf->flags & GeometryInstanceSurfaceDataCache::FLAG_PASS_SHADOW) {
					rl->add_element(surf);
				}
			} else if (p_pass_mode == PASS_MODE_RSM || p_pass_mode == PASS_MODE_VOXEL) {
				if ((surf->flags & GeometryInstanceSurfaceDataCache::FLAG_PASS_OPAQUE) && (!surf->shader->unshaded || p_pass_mode == PASS_MODE_VOXEL)) {
					rl->add_element(surf);
				}
			} else if (p_pass_mode == PASS_MODE_DEPTH_MATERIAL) {
				if (surf->flags & (GeometryInstanceSurfaceDataCache::FLAG_PASS_DEPTH | GeometryInstanceSurfaceDataCache::FLAG_PASS_OPAQUE | GeometryInstanceSurfaceDataCache::FLAG_PASS_ALPHA)) {
					rl->add_element(surf);
				}
			}

			surf->sort.depth_layer = depth_layer;
			surf = surf->next;
		}
	}

	if (p_render_list == RENDER_LIST_OPAQUE && lightmap_captures_used > 0) {
		RD::get_singleton()->buffer_update(scene_state.lightmap_capture_buffer, 0, sizeof(LightmapCaptureData) * lightmap_captures_used, scene_state.lightmap_captures);
	}
}

void RenderAngeUnified::_setup_environment(const RenderDataRD *p_render_data, bool p_no_fog, const Size2i &p_screen_size, const Size2 &p_viewport_size, const Color &p_default_bg_color, bool p_opaque_render_buffers, bool p_pancake_shadows) {
	RID env = is_environment(p_render_data->environment) ? p_render_data->environment : RID();
	RID ref_probe = p_render_data->reflection_probe.is_valid() ? RendererRD::LightStorage::get_singleton()->reflection_probe_instance_get_probe(p_render_data->reflection_probe) : RID();

	if (scene_state.uniform_buffers.get_size(0u) == 0u) {
		scene_state.uniform_buffers.set_uniform_size(0u, p_render_data->scene_data->get_uniform_buffer_size_bytes());
	}

	float lum_mult = p_render_data->render_buffers.is_valid() ? p_render_data->render_buffers->get_luminance_multiplier() : 1.0f;
	scene_state.uniform_buffers.prepare_for_upload();
	p_render_data->scene_data->update_ubo(scene_state.uniform_buffers.get_for_upload(0u), get_debug_draw_mode(), env, ref_probe, p_render_data->camera_attributes, p_pancake_shadows, p_screen_size, p_viewport_size, p_default_bg_color, lum_mult, p_opaque_render_buffers, false);
}

void RenderAngeUnified::_render_list(RenderingDevice::DrawListID p_draw_list, RenderingDevice::FramebufferFormatID p_framebuffer_format, RenderListParameters *p_params, uint32_t p_from_element, uint32_t p_to_element) {
	switch (p_params->pass_mode) {
		case PASS_MODE_GBUFFER:
			_render_list_template<PASS_MODE_GBUFFER>(p_draw_list, p_framebuffer_format, p_params, p_from_element, p_to_element);
			break;
		case PASS_MODE_COLOR:
			_render_list_template<PASS_MODE_COLOR>(p_draw_list, p_framebuffer_format, p_params, p_from_element, p_to_element);
			break;
		case PASS_MODE_COLOR_TRANSPARENT:
			_render_list_template<PASS_MODE_COLOR_TRANSPARENT>(p_draw_list, p_framebuffer_format, p_params, p_from_element, p_to_element);
			break;
		case PASS_MODE_SHADOW:
			_render_list_template<PASS_MODE_SHADOW>(p_draw_list, p_framebuffer_format, p_params, p_from_element, p_to_element);
			break;
		case PASS_MODE_SHADOW_DP:
			_render_list_template<PASS_MODE_SHADOW_DP>(p_draw_list, p_framebuffer_format, p_params, p_from_element, p_to_element);
			break;
		case PASS_MODE_DEPTH_MATERIAL:
			_render_list_template<PASS_MODE_DEPTH_MATERIAL>(p_draw_list, p_framebuffer_format, p_params, p_from_element, p_to_element);
			break;
		case PASS_MODE_VOXEL:
			_render_list_template<PASS_MODE_VOXEL>(p_draw_list, p_framebuffer_format, p_params, p_from_element, p_to_element);
			break;
		case PASS_MODE_RSM:
			_render_list_template<PASS_MODE_RSM>(p_draw_list, p_framebuffer_format, p_params, p_from_element, p_to_element);
			break;
		case PASS_MODE_MOTION_VECTORS:
			_render_list_template<PASS_MODE_MOTION_VECTORS>(p_draw_list, p_framebuffer_format, p_params, p_from_element, p_to_element);
			break;
	}
}

void RenderAngeUnified::_render_list_with_draw_list(RenderListParameters *p_params, RID p_framebuffer, BitField<RD::DrawFlags> p_draw_flags, const Vector<Color> &p_clear_color_values, float p_clear_depth_value, uint32_t p_clear_stencil_value, const Rect2 &p_region) {
	RD::FramebufferFormatID fb_format = RD::get_singleton()->framebuffer_get_format(p_framebuffer);
	p_params->framebuffer_format = fb_format;
	RD::DrawListID dl = RD::get_singleton()->draw_list_begin(p_framebuffer, p_draw_flags, p_clear_color_values, p_clear_depth_value, p_clear_stencil_value, p_region);
	_render_list(dl, fb_format, p_params, 0, p_params->element_count);
	RD::get_singleton()->draw_list_end();
}

void RenderAngeUnified::_group_water_draws(LocalVector<WaterDraw> &r_draws, const RenderListParameters &p_params, Size2i p_size) const {
	// The instance buffer and element_info are in alpha order. Permute only
	// indices into those arrays, leaving the prepass and underside untouched.
	for (WaterDraw &draw : r_draws) {
		draw.has_local_lights = _water_has_local_lights(p_params.elements[draw.index], &p_params);
	}
	const float pad = 4.0f / MAX(1, MIN(p_size.x, p_size.y));
	const bool can_share = !p_params.water_zbin->projector && p_params.water_zbin->directional_size == p_params.water_zbin->has_light_size;
	uint32_t end = 0;
	while (end < r_draws.size()) {
		const uint32_t first = end++;
		const auto *head = p_params.elements[first];
		const auto *shader = head->shader;
		if (!shader->water_bounded_lights || shader->blend_mode != SceneShaderAngeUnified::ShaderData::BLEND_MODE_PREMULTIPLIED_ALPHA) {
			continue;
		}
		while (end < r_draws.size() && p_params.elements[end]->material == head->material && p_params.elements[end]->shader == shader) {
			++end;
		}
		// Disjoint water geometry can still overlap on screen. Do not move an
		// unlit surface ahead of a lit one if that could change premultiplied blending.
		Rect2 lit_bounds;
		bool have_lit = false;
		bool reorder = false;
		bool safe = true;
		for (uint32_t i = first; i < end; ++i) {
			const WaterDraw &draw = r_draws[i];
			const auto *instance = p_params.elements[draw.index]->owner;
			if (!draw.projected.is_finite() || !draw.projected.has_area() || !instance->transformed_aabb.is_finite() ||
					instance->mesh_instance.is_valid() || (instance->flags_cache & INSTANCE_DATA_FLAG_MULTIMESH)) {
				safe = false;
				break;
			}
			if (draw.has_local_lights) {
				lit_bounds = have_lit ? lit_bounds.merge(draw.projected) : draw.projected;
				have_lit = true;
			} else if (have_lit) {
				if (lit_bounds.grow(pad).intersects(draw.projected, true)) {
					safe = false;
					break;
				}
				reorder = true;
			}
		}
		if (safe && reorder) {
			std::stable_partition(r_draws.ptr() + first, r_draws.ptr() + end,
					[](const WaterDraw &draw) { return !draw.has_local_lights; });
		} else if (!safe && can_share) {
			// Preserve order across overlaps. Bridge gaps between lit draws using
			// the same pipeline, but skip the entire grid loop via a draw-uniform bit.
			uint32_t begin_lit = first;
			uint32_t end_lit = end;
			while (begin_lit < end_lit && !r_draws[begin_lit].has_local_lights) {
				++begin_lit;
			}
			while (end_lit > begin_lit && !r_draws[end_lit - 1].has_local_lights) {
				--end_lit;
			}
			for (uint32_t i = begin_lit; i < end_lit; ++i) {
				r_draws[i].skip_grid = !r_draws[i].has_local_lights;
			}
		}
	}
}

bool RenderAngeUnified::_water_has_local_lights(const GeometryInstanceSurfaceDataCache *p_surface, const RenderListParameters *p_params) const {
	// The paired forward list is capped and can exclude lights that the grid includes.
	if (!p_surface->shader->can_cull_water_lights || p_params->view_count > 1) {
		return true;
	}
	if (!p_params->water_zbin->visible_types) {
		return false;
	}
	// Vertex displacement, skinning and GPU instances can exceed the source mesh bounds.
	const GeometryInstanceAngeUnified *inst = p_surface->owner;
	const AABB &bounds = inst->transformed_aabb;
	const bool test_bounds = (!p_surface->shader->uses_vertex || p_surface->shader->water_bounded_lights) && inst->mesh_instance.is_null() &&
			!(inst->flags_cache & INSTANCE_DATA_FLAG_MULTIMESH) && bounds.is_finite() && bounds.has_surface();
	const AABB box = test_bounds ? zbin_view.xform(bounds) : AABB();
	const Vector3 end = box.get_end();
	const uint32_t count = MIN(scratch_zbin_entries.size(), ANGE_ZBIN_MAX_LIGHTS);
	for (uint32_t i = 0; i < count; i++) {
		const ZBinLightGrid::LightEntry &entry = scratch_zbin_entries[i];
		if (!(entry.cull_mask & inst->layer_mask)) {
			continue;
		}
		// Area lights use a half-precision closest point on the emitter.
		if (!test_bounds || (entry.packed_type_and_index >> 30) == 2u) {
			return true;
		}
		const Vector3 closest = entry.view_pos.clamp(box.position, end);
		const real_t radius = entry.radius + CMP_EPSILON * MAX(real_t(1), entry.view_pos.length());
		if (closest.distance_squared_to(entry.view_pos) <= radius * radius) {
			return true;
		}
	}
	return false;
}

template <RenderAngeUnified::PassMode p_pass_mode>
void RenderAngeUnified::_render_list_template(RenderingDevice::DrawListID p_draw_list, RenderingDevice::FramebufferFormatID p_framebuffer_format, RenderListParameters *p_params, uint32_t p_from_element, uint32_t p_to_element) {
	RD *rd = RD::get_singleton();
	RendererRD::MeshStorage *mesh_storage = RendererRD::MeshStorage::get_singleton();
	RendererRD::ParticlesStorage *particles_storage = RendererRD::ParticlesStorage::get_singleton();

	rd->draw_list_bind_uniform_set(p_draw_list, render_base_uniform_set, SCENE_UNIFORM_SET);
	rd->draw_list_bind_uniform_set(p_draw_list, p_params->render_pass_uniform_set, RENDER_PASS_UNIFORM_SET);
	rd->draw_list_bind_uniform_set(p_draw_list, scene_shader.default_vec4_xform_uniform_set, TRANSFORMS_UNIFORM_SET);

	RID prev_material_uniform_set;
	RID prev_vertex_array_rd;
	RID prev_index_array_rd;
	RID prev_xforms_uniform_set;
	bool should_request_redraw = false;

	SceneShaderAngeUnified::ShaderData *prev_shader = nullptr;
	SceneShaderAngeUnified::ShaderData::PipelineKey pipeline_key = {};
	SceneShaderAngeUnified::ShaderData::PipelineKey prev_pipeline_key = {};
	bool prev_pipeline_valid = false;
	uint32_t prev_pipeline_hash = 0;

	const bool shadow_pass = (p_pass_mode == PASS_MODE_SHADOW) || (p_pass_mode == PASS_MODE_SHADOW_DP);

	for (uint32_t i = p_from_element; i < p_to_element; i++) {
		const WaterDraw *water_draw = p_pass_mode == PASS_MODE_COLOR_TRANSPARENT && p_params->water_draws ? &p_params->water_draws[i] : nullptr;
		const uint32_t index = water_draw ? water_draw->index : i;
		const GeometryInstanceSurfaceDataCache *surf = p_params->elements[index];
		const RenderElementInfo &element_info = p_params->element_info[index];
		const GeometryInstanceAngeUnified *inst = surf->owner;
		if (inst->instance_count == 0) {
			continue;
		}
		if constexpr (p_pass_mode == PASS_MODE_MOTION_VECTORS) {
			if (p_params->dynamic_motion_only && !(inst->flags_cache & INSTANCE_DATA_FLAGS_DYNAMIC) && !(surf->shader && surf->shader->uses_camera_dependent_vertex())) {
				continue;
			}
		}

		SceneShaderAngeUnified::ShaderSpecialization pipeline_specialization = p_params->base_specialization;
		pipeline_specialization.multimesh = bool(inst->flags_cache & INSTANCE_DATA_FLAG_MULTIMESH);
		pipeline_specialization.multimesh_format_2d = bool(inst->flags_cache & INSTANCE_DATA_FLAG_MULTIMESH_FORMAT_2D);
		pipeline_specialization.multimesh_has_color = bool(inst->flags_cache & INSTANCE_DATA_FLAG_MULTIMESH_HAS_COLOR);
		pipeline_specialization.multimesh_has_custom_data = bool(inst->flags_cache & INSTANCE_DATA_FLAG_MULTIMESH_HAS_CUSTOM_DATA);

		const bool water_zbin = p_params->water_zbin && surf->shader->single_layer_water;
		SceneState::PushConstant push_constant;
		push_constant.base_index = index + p_params->element_offset;
		if constexpr (p_pass_mode == PASS_MODE_GBUFFER) {
			push_constant.uv_offset_or_receiver_slot = surf->owner->receiver_mask_slot;
		} else if constexpr (p_pass_mode == PASS_MODE_DEPTH_MATERIAL) {
			push_constant.uv_offset_or_receiver_slot = (Math::make_half_float(p_params->uv_offset.y) << 16) | Math::make_half_float(p_params->uv_offset.x);
		} else {
			push_constant.uv_offset_or_receiver_slot = (p_pass_mode == PASS_MODE_COLOR ? 16u : 0u) | p_params->water_quality | (water_zbin ? 4u : 0u) | (p_params->lake_ppr && surf->material->lake_ppr ? 8u : 0u);
		}

		RID material_uniform_set;
		SceneShaderAngeUnified::ShaderData *shader = nullptr;
		void *mesh_surface = nullptr;

		if (shadow_pass) {
			material_uniform_set = surf->material_uniform_set_shadow;
			shader = surf->shader_shadow;
			mesh_surface = surf->surface_shadow ? surf->surface_shadow : surf->surface;
		} else {
			// Both color passes shade forward lights and reflection probes.
			if constexpr (p_pass_mode == PASS_MODE_COLOR || p_pass_mode == PASS_MODE_COLOR_TRANSPARENT) {
				bool has_local_lights = element_info.has_local_lights;
				if (water_draw) {
					has_local_lights = water_draw->has_local_lights;
				} else if (water_zbin) {
					has_local_lights = p_params->water_underside || _water_has_local_lights(surf, p_params);
				}
				if (water_draw && water_draw->skip_grid) {
					push_constant.uv_offset_or_receiver_slot |= 32u; // SINGLE_LAYER_WATER skips the local-light loop.
				} else if (!has_local_lights) {
					pipeline_specialization.use_light_projector = false;
					pipeline_specialization.use_light_soft_shadows = water_zbin ? p_params->water_zbin->directional_size : inst->use_soft_shadow;
					pipeline_specialization.omni_lights = 0;
					pipeline_specialization.spot_lights = 0;
					pipeline_specialization.area_lights = 0;
				} else if (!water_zbin) {
					pipeline_specialization.use_light_projector = inst->use_projector;
					pipeline_specialization.use_light_soft_shadows = inst->use_soft_shadow;
					pipeline_specialization.omni_lights = SceneShaderAngeUnified::shader_count_for(inst->omni_light_count);
					pipeline_specialization.spot_lights = SceneShaderAngeUnified::shader_count_for(inst->spot_light_count);
					pipeline_specialization.area_lights = SceneShaderAngeUnified::shader_count_for(inst->area_light_count);
				}
				pipeline_specialization.reflection_probes = SceneShaderAngeUnified::shader_count_for(p_params->allow_reflection_probes ? inst->reflection_probe_count : 0);
				pipeline_specialization.decals = inst->decals_count > 0;
			} else if constexpr (p_pass_mode == PASS_MODE_GBUFFER) {
				pipeline_specialization.use_light_projector = false;
				pipeline_specialization.use_light_soft_shadows = false;
				pipeline_specialization.omni_lights = 0;
				pipeline_specialization.spot_lights = 0;
				pipeline_specialization.area_lights = 0;
				pipeline_specialization.reflection_probes = 0;
				pipeline_specialization.decals = inst->decals_count > 0;
			} else {
				pipeline_specialization.use_light_projector = false;
				pipeline_specialization.use_light_soft_shadows = false;
				pipeline_specialization.omni_lights = 0;
				pipeline_specialization.spot_lights = 0;
				pipeline_specialization.area_lights = 0;
				pipeline_specialization.reflection_probes = 0;
				pipeline_specialization.decals = false;
			}

#ifdef DEBUG_ENABLED
			if (unlikely(get_debug_draw_mode() == RSE::VIEWPORT_DEBUG_DRAW_LIGHTING)) {
				material_uniform_set = scene_shader.default_material_uniform_set;
				shader = scene_shader.default_material_shader_ptr;
			} else if (unlikely(get_debug_draw_mode() == RSE::VIEWPORT_DEBUG_DRAW_OVERDRAW)) {
				material_uniform_set = scene_shader.overdraw_material_uniform_set;
				shader = scene_shader.overdraw_material_shader_ptr;
			} else {
#endif
				material_uniform_set = surf->material_uniform_set;
				shader = surf->shader;
				surf->material->set_as_used();
#ifdef DEBUG_ENABLED
			}
#endif
			mesh_surface = surf->surface;
		}

		if (!mesh_surface) {
			continue;
		}
		if (shader->uses_time) {
			should_request_redraw = true;
		}

		SceneShaderAngeUnified::ShaderData::CullVariant cull_variant;
		if (p_pass_mode == PASS_MODE_DEPTH_MATERIAL || p_pass_mode == PASS_MODE_RSM || p_pass_mode == PASS_MODE_VOXEL || (shadow_pass && (surf->flags & GeometryInstanceSurfaceDataCache::FLAG_USES_DOUBLE_SIDED_SHADOWS))) {
			cull_variant = SceneShaderAngeUnified::ShaderData::CULL_VARIANT_DOUBLE_SIDED;
		} else {
			bool mirror = surf->owner->mirror;
			if (p_params->reverse_cull) {
				mirror = !mirror;
			}
			cull_variant = mirror ? SceneShaderAngeUnified::ShaderData::CULL_VARIANT_REVERSED : SceneShaderAngeUnified::ShaderData::CULL_VARIANT_NORMAL;
		}

		pipeline_key.water_depth_write = p_params->water_depth_write;
		pipeline_key.primitive_type = surf->primitive;
		uint32_t draw_forward_features = 0u;
		if constexpr (p_pass_mode == PASS_MODE_GBUFFER) {
			constexpr uint32_t kGBufferMask = SceneShaderAngeUnified::FWD_CAMERA_WATER |
					SceneShaderAngeUnified::FWD_NATIVE_HEIGHT_FOG |
					SceneShaderAngeUnified::FWD_AERIAL_PERSPECTIVE |
					SceneShaderAngeUnified::FWD_SKY_CAPTURE_BLEND |
					SceneShaderAngeUnified::FWD_WATER_WET;
			draw_forward_features = p_params->forward_features & kGBufferMask;
		} else if constexpr (p_pass_mode == PASS_MODE_COLOR || p_pass_mode == PASS_MODE_COLOR_TRANSPARENT) {
			if (p_params->water_prepass_version == SceneShaderAngeUnified::SHADER_VERSION_MAX && !p_params->water_underside) {
				if (shader->single_layer_water) {
					constexpr uint32_t kWaterBaseMask = SceneShaderAngeUnified::FWD_CAMERA_WATER |
							SceneShaderAngeUnified::FWD_CAPSULE_AO |
							SceneShaderAngeUnified::FWD_WORLD_GI |
							SceneShaderAngeUnified::FWD_VOXEL_LOBE_C0 |
							SceneShaderAngeUnified::FWD_SDSM_ACTIVE |
							SceneShaderAngeUnified::FWD_NO_DEBUG_DISABLED |
							SceneShaderAngeUnified::FWD_PROBE_VOXEL_FALLBACK |
							SceneShaderAngeUnified::FWD_NATIVE_HEIGHT_FOG |
							SceneShaderAngeUnified::FWD_AERIAL_PERSPECTIVE |
							SceneShaderAngeUnified::FWD_SKY_CAPTURE_BLEND |
							SceneShaderAngeUnified::FWD_WATER_HIGH_TIER;
					draw_forward_features = p_params->forward_features & kWaterBaseMask;
					if (!p_params->water_input && (p_params->forward_features & SceneShaderAngeUnified::FWD_WATER_REFLECTION) != 0u) {
						draw_forward_features |= SceneShaderAngeUnified::FWD_WATER_REFLECTION;
						draw_forward_features |= p_params->forward_features & SceneShaderAngeUnified::FWD_WATER_REFRACTION_CHROMA;
						if (p_params->lake_ppr && surf->material->lake_ppr) {
							draw_forward_features |= SceneShaderAngeUnified::FWD_WATER_LAKE_PPR;
						}
						if (p_params->water_quality >= 2u) {
							draw_forward_features |= SceneShaderAngeUnified::FWD_WATER_HIGH_REFL;
						}
					}
				} else {
					constexpr uint32_t kNonWaterMask = SceneShaderAngeUnified::FWD_CAMERA_WATER |
							SceneShaderAngeUnified::FWD_CAPSULE_AO |
							SceneShaderAngeUnified::FWD_WORLD_GI |
							SceneShaderAngeUnified::FWD_VOXEL_LOBE_C0 |
							SceneShaderAngeUnified::FWD_SCREEN_GI |
							SceneShaderAngeUnified::FWD_WORLD_REFLECTIONS |
							SceneShaderAngeUnified::FWD_SDSM_ACTIVE |
							SceneShaderAngeUnified::FWD_NO_DEBUG_DISABLED |
							SceneShaderAngeUnified::FWD_PROBE_VOXEL_FALLBACK |
							SceneShaderAngeUnified::FWD_NATIVE_HEIGHT_FOG |
							SceneShaderAngeUnified::FWD_AERIAL_PERSPECTIVE |
							SceneShaderAngeUnified::FWD_SKY_CAPTURE_BLEND |
							(p_pass_mode == PASS_MODE_COLOR ? (SceneShaderAngeUnified::FWD_WATER_RECEIVER | SceneShaderAngeUnified::FWD_WATER_WAVE_FIELD | SceneShaderAngeUnified::FWD_WATER_CAUSTIC_CHROMA) : 0u);
					draw_forward_features = p_params->forward_features & kNonWaterMask;
				}
				if (pipeline_specialization.omni_lights || pipeline_specialization.spot_lights) {
					draw_forward_features |= p_params->forward_features & SceneShaderAngeUnified::FWD_PUNCTUAL_SHADOWS;
				}
			}
		}
		// The underside also calls camera_water_transport_ray, independently of FWD_CAMERA_WATER.
		if (p_params->water_underside || (draw_forward_features & SceneShaderAngeUnified::FWD_CAMERA_WATER)) {
			draw_forward_features |= p_params->forward_features & SceneShaderAngeUnified::FWD_WATER_SHAFTS_PRECOMPUTED;
		}
		RID xforms_uniform_set = surf->owner->transforms_uniform_set;

		switch (p_pass_mode) {
			case PASS_MODE_GBUFFER: {
				if (p_params->defer_opaque_fog) {
					pipeline_key.version = p_params->view_count > 1 ? SceneShaderAngeUnified::SHADER_VERSION_GBUFFER_DEFER_FOG_MULTIVIEW : SceneShaderAngeUnified::SHADER_VERSION_GBUFFER_DEFER_FOG;
				} else {
					pipeline_key.version = p_params->view_count > 1 ? SceneShaderAngeUnified::SHADER_VERSION_GBUFFER_PASS_MULTIVIEW : SceneShaderAngeUnified::SHADER_VERSION_GBUFFER_PASS;
				}
			} break;
			case PASS_MODE_COLOR:
			case PASS_MODE_COLOR_TRANSPARENT: {
				if (p_params->water_underside) {
					pipeline_key.version = p_params->water_input ? SceneShaderAngeUnified::SHADER_VERSION_WATER_UNDERSIDE_SUBPASS : SceneShaderAngeUnified::SHADER_VERSION_WATER_UNDERSIDE;
				} else if (p_params->water_prepass_version != SceneShaderAngeUnified::SHADER_VERSION_MAX) {
					pipeline_key.version = p_params->water_prepass_version;
				} else if (p_params->water_input) {
					pipeline_key.version = shader->water_subpass_version(element_info.uses_lightmap, p_params->water_subpass_early_z);
				} else if (p_params->water_early_z && shader->water_early_z) {
					pipeline_key.version = element_info.uses_lightmap ? SceneShaderAngeUnified::SHADER_VERSION_LIGHTMAP_WATER_EARLY_Z : SceneShaderAngeUnified::SHADER_VERSION_WATER_EARLY_Z;
				} else if (p_params->defer_opaque_fog) {
					if (element_info.uses_lightmap) {
						pipeline_key.version = p_params->view_count > 1 ? SceneShaderAngeUnified::SHADER_VERSION_LIGHTMAP_FOG_MASK_MULTIVIEW : SceneShaderAngeUnified::SHADER_VERSION_LIGHTMAP_FOG_MASK;
					} else {
						pipeline_key.version = p_params->view_count > 1 ? SceneShaderAngeUnified::SHADER_VERSION_COLOR_FOG_MASK_MULTIVIEW : SceneShaderAngeUnified::SHADER_VERSION_COLOR_FOG_MASK;
					}
				} else if (element_info.uses_lightmap) {
					pipeline_key.version = p_params->view_count > 1 ? SceneShaderAngeUnified::SHADER_VERSION_LIGHTMAP_COLOR_PASS_MULTIVIEW : SceneShaderAngeUnified::SHADER_VERSION_LIGHTMAP_COLOR_PASS;
				} else {
					pipeline_key.version = p_params->view_count > 1 ? SceneShaderAngeUnified::SHADER_VERSION_COLOR_PASS_MULTIVIEW : SceneShaderAngeUnified::SHADER_VERSION_COLOR_PASS;
				}
			} break;
			case PASS_MODE_SHADOW: {
				pipeline_key.version = p_params->view_count > 1 ? SceneShaderAngeUnified::SHADER_VERSION_SHADOW_PASS_MULTIVIEW : SceneShaderAngeUnified::SHADER_VERSION_SHADOW_PASS;
			} break;
			case PASS_MODE_SHADOW_DP: {
				pipeline_key.version = SceneShaderAngeUnified::SHADER_VERSION_SHADOW_PASS_DP;
			} break;
			case PASS_MODE_DEPTH_MATERIAL: {
				pipeline_key.version = SceneShaderAngeUnified::SHADER_VERSION_DEPTH_PASS_WITH_MATERIAL;
			} break;
			case PASS_MODE_VOXEL: {
				pipeline_key.version = SceneShaderAngeUnified::SHADER_VERSION_VOXEL_PASS;
			} break;
			case PASS_MODE_RSM: {
				pipeline_key.version = SceneShaderAngeUnified::SHADER_VERSION_RSM_PASS;
			} break;
			case PASS_MODE_MOTION_VECTORS: {
				pipeline_key.version = p_params->view_count > 1 ? SceneShaderAngeUnified::SHADER_VERSION_MOTION_VECTORS_MULTIVIEW : SceneShaderAngeUnified::SHADER_VERSION_MOTION_VECTORS;
			} break;
		}

		pipeline_key.framebuffer_format_id = p_framebuffer_format;
		pipeline_key.wireframe = p_params->force_wireframe;
		pipeline_key.render_pass = p_params->subpass;
		pipeline_key.ubershader = 0;

		const bool emulate_point_size = shader->uses_point_size && scene_shader.emulate_point_size;
		const RD::PolygonCullMode cull_mode = shader->get_cull_mode_from_cull_variant(cull_variant);
		RD::VertexFormatID vertex_format = -1;
		RID pipeline_rd;
		RID vertex_array_rd;
		RID index_array_rd;
		uint32_t ubershader_iterations = disable_ubershaders ? 1 : 2;
		bool pipeline_valid = false;

		while (pipeline_key.ubershader < ubershader_iterations) {
			uint64_t input_mask = shader->get_vertex_input_mask(pipeline_key.version, pipeline_key.ubershader);
			if (surf->owner->mesh_instance.is_valid()) {
				mesh_storage->mesh_instance_surface_get_vertex_arrays_and_format(surf->owner->mesh_instance, surf->surface_index, input_mask, p_pass_mode == PASS_MODE_MOTION_VECTORS, emulate_point_size, vertex_array_rd, vertex_format);
			} else {
				const uint8_t va_flags = 1u | ((p_pass_mode == PASS_MODE_MOTION_VECTORS) ? 2u : 0u) | (emulate_point_size ? 4u : 0u);
				GeometryInstanceSurfaceDataCache::VertexArrayCache &vac = surf->va_cache[shadow_pass ? 1 : 0];
				if (likely(vac.flags == va_flags && vac.input_mask == input_mask)) {
					vertex_array_rd = vac.vertex_array_rd;
					vertex_format = vac.vertex_format;
				} else {
					mesh_storage->mesh_surface_get_vertex_arrays_and_format(mesh_surface, input_mask, p_pass_mode == PASS_MODE_MOTION_VECTORS, emulate_point_size, vertex_array_rd, vertex_format);
					vac.input_mask = input_mask;
					vac.flags = va_flags;
					vac.vertex_array_rd = vertex_array_rd;
					vac.vertex_format = vertex_format;
				}
			}

			pipeline_key.vertex_format_id = vertex_format;
			if (pipeline_key.ubershader) {
				pipeline_key.shader_specialization = {};
				pipeline_key.forward_features = 0u;
				pipeline_key.cull_mode = RD::POLYGON_CULL_DISABLED;
			} else {
				pipeline_key.shader_specialization = pipeline_specialization;
				pipeline_key.forward_features = draw_forward_features;
				pipeline_key.cull_mode = cull_mode;
			}

			// Queue the existing fused PSO during the full-quality draw. Its
			// specialization and vertex inputs match the split pass; only the
			// framebuffer/subpass and water's depth input change.
			if (p_params->fused_subpass >= 0 && !pipeline_key.ubershader) {
				auto fused = pipeline_key;
				fused.framebuffer_format_id = p_params->fused_format;
				fused.render_pass = p_params->fused_subpass;
				if (p_params->water_depth_write) {
					fused.version = shader->water_subpass_version(element_info.uses_lightmap, p_params->water_subpass_early_z);
					fused.forward_features &= ~(SceneShaderAngeUnified::FWD_WATER_REFLECTION | SceneShaderAngeUnified::FWD_WATER_LAKE_PPR | SceneShaderAngeUnified::FWD_WATER_HIGH_REFL | SceneShaderAngeUnified::FWD_WATER_REFRACTION_CHROMA);
				}
				const uint32_t hash = fused.hash();
				const uint32_t generation = shader->pipeline_hash_map.get_clear_generation();
				if (surf->fused_hash != hash || surf->fused_generation != generation) {
					shader->pipeline_hash_map.compile_pipeline(fused, hash, RSE::PIPELINE_SOURCE_SURFACE, false);
					surf->fused_hash = hash;
					surf->fused_generation = generation;
				}
			}

			if (likely(prev_pipeline_valid && shader == prev_shader &&
						pipeline_key.vertex_format_id == prev_pipeline_key.vertex_format_id &&
						pipeline_key.cull_mode == prev_pipeline_key.cull_mode &&
						pipeline_key.primitive_type == prev_pipeline_key.primitive_type &&
						pipeline_key.version == prev_pipeline_key.version &&
						pipeline_key.ubershader == prev_pipeline_key.ubershader &&
						pipeline_key.forward_features == prev_pipeline_key.forward_features &&
						pipeline_key.shader_specialization.packed_0 == prev_pipeline_key.shader_specialization.packed_0 &&
						pipeline_key.shader_specialization.packed_1 == prev_pipeline_key.shader_specialization.packed_1 &&
						pipeline_key.shader_specialization.packed_2 == prev_pipeline_key.shader_specialization.packed_2)) {
				pipeline_valid = true;
				break;
			}

			if (likely(pipeline_key.ubershader == 0)) {
				GeometryInstanceSurfaceDataCache::PsoCache &pc = surf->pso_cache[shadow_pass ? 1 : 0];
				if (likely(pc.valid && pc.shader == shader && pc.pipeline_version == shader->pipeline_hash_map.get_clear_generation() && pc.key == pipeline_key)) {
					pipeline_rd = pc.pipeline;
					pipeline_valid = true;
					prev_shader = shader;
					prev_pipeline_key = pipeline_key;
					prev_pipeline_valid = true;
					prev_pipeline_hash = 0;
					break;
				}
			}

			uint32_t pipeline_hash = pipeline_key.hash();
			if (shader != prev_shader || pipeline_hash != prev_pipeline_hash || prev_pipeline_hash == 0) {
				RSE::PipelineSource src = pipeline_key.ubershader ? RSE::PIPELINE_SOURCE_DRAW : RSE::PIPELINE_SOURCE_SPECIALIZATION;
				pipeline_rd = shader->pipeline_hash_map.get_pipeline(pipeline_key, pipeline_hash, pipeline_key.ubershader == (ubershader_iterations - 1), src);
				if (pipeline_rd.is_valid()) {
					if (likely(pipeline_key.ubershader == 0)) {
						GeometryInstanceSurfaceDataCache::PsoCache &pc = surf->pso_cache[shadow_pass ? 1 : 0];
						pc.pipeline_version = shader->pipeline_hash_map.get_clear_generation();
						pc.shader = shader;
						pc.key = pipeline_key;
						pc.pipeline = pipeline_rd;
						pc.valid = true;
					}
					pipeline_valid = true;
					prev_shader = shader;
					prev_pipeline_key = pipeline_key;
					prev_pipeline_valid = true;
					prev_pipeline_hash = pipeline_hash;
					break;
				} else if (pipeline_key.ubershader == 1) {
					pipeline_key.ubershader = 0;
					ubershader_iterations = 1;
				} else {
					pipeline_key.ubershader++;
				}
			} else {
				pipeline_valid = true;
				prev_pipeline_key = pipeline_key;
				prev_pipeline_valid = true;
				break;
			}
		}

		if constexpr (p_pass_mode == PASS_MODE_SHADOW) {
			p_params->shadow_pipelines_ready &= pipeline_valid && !pipeline_key.ubershader;
		}
		if (pipeline_valid) {
			index_array_rd = emulate_point_size ? RID() : mesh_storage->mesh_surface_get_index_array(mesh_surface, element_info.lod_index);
			if (prev_vertex_array_rd != vertex_array_rd) {
				rd->draw_list_bind_vertex_array(p_draw_list, vertex_array_rd);
				prev_vertex_array_rd = vertex_array_rd;
			}
			if (prev_index_array_rd != index_array_rd) {
				if (index_array_rd.is_valid()) {
					rd->draw_list_bind_index_array(p_draw_list, index_array_rd);
				}
				prev_index_array_rd = index_array_rd;
			}
			if (pipeline_rd.is_valid()) {
				rd->draw_list_bind_render_pipeline(p_draw_list, pipeline_rd);
			}
			if (xforms_uniform_set.is_valid() && prev_xforms_uniform_set != xforms_uniform_set) {
				rd->draw_list_bind_uniform_set(p_draw_list, xforms_uniform_set, TRANSFORMS_UNIFORM_SET);
				prev_xforms_uniform_set = xforms_uniform_set;
			}
			if (material_uniform_set != prev_material_uniform_set) {
				if (material_uniform_set.is_valid() && rd->uniform_set_is_valid(material_uniform_set)) {
					rd->draw_list_bind_uniform_set(p_draw_list, material_uniform_set, MATERIAL_UNIFORM_SET);
				}
				prev_material_uniform_set = material_uniform_set;
			}

			if (surf->owner->base_flags & INSTANCE_DATA_FLAG_PARTICLES) {
				particles_storage->particles_get_instance_buffer_motion_vectors_offsets(surf->owner->data->base, push_constant.multimesh_motion_vectors_current_offset, push_constant.multimesh_motion_vectors_previous_offset);
			} else if (surf->owner->base_flags & INSTANCE_DATA_FLAG_MULTIMESH) {
				mesh_storage->_multimesh_get_motion_vectors_offsets(surf->owner->data->base, push_constant.multimesh_motion_vectors_current_offset, push_constant.multimesh_motion_vectors_previous_offset);
			} else {
				push_constant.multimesh_motion_vectors_current_offset = 0;
				push_constant.multimesh_motion_vectors_previous_offset = 0;
			}

			size_t pc_size = 0;
			if (pipeline_key.ubershader) {
				pc_size = sizeof(SceneState::PushConstant);
				push_constant.ubershader.specialization = pipeline_specialization;
				push_constant.ubershader.constants = {};
				push_constant.ubershader.constants.cull_mode = cull_mode;
			} else {
				pc_size = sizeof(SceneState::PushConstant) - sizeof(SceneState::PushConstantUbershader);
			}
			rd->draw_list_set_push_constant(p_draw_list, &push_constant, pc_size);

			uint32_t instance_count = surf->owner->instance_count > 1 ? surf->owner->instance_count : 1;
			if (surf->flags & GeometryInstanceSurfaceDataCache::FLAG_USES_PARTICLE_TRAILS) {
				instance_count /= MAX(1u, surf->owner->trail_steps);
			}

			bool indirect = bool(surf->owner->base_flags & INSTANCE_DATA_FLAG_MULTIMESH_INDIRECT);
			if (emulate_point_size) {
				rd->draw_list_draw(p_draw_list, false, mesh_storage->mesh_surface_get_vertex_count(mesh_surface), instance_count * 6);
			} else if (indirect) {
				rd->draw_list_draw_indirect(p_draw_list, index_array_rd.is_valid(), mesh_storage->_multimesh_get_command_buffer_rd_rid(surf->owner->data->base), surf->surface_index * sizeof(uint32_t) * mesh_storage->INDIRECT_MULTIMESH_COMMAND_STRIDE, 1, 0);
			} else {
				rd->draw_list_draw(p_draw_list, index_array_rd.is_valid(), instance_count);
			}
		}
	}

	if (should_request_redraw) {
		RenderingServerDefault::redraw_request();
	}
}

/* Geometry Instance & Surface Pipeline Compilation */

RenderGeometryInstance *RenderAngeUnified::geometry_instance_create(RID p_base) {
	RSE::InstanceType type = RSG::utilities->get_base_type(p_base);
	ERR_FAIL_COND_V(!((1 << type) & RSE::INSTANCE_GEOMETRY_MASK), nullptr);

	GeometryInstanceAngeUnified *ginstance = geometry_instance_alloc.alloc();
	ginstance->data = memnew(GeometryInstanceAngeUnified::Data);
	ginstance->data->base = p_base;
	ginstance->data->base_type = type;
	ginstance->data->dependency_tracker.userdata = ginstance;
	ginstance->data->dependency_tracker.changed_callback = _geometry_instance_dependency_changed;
	ginstance->data->dependency_tracker.deleted_callback = _geometry_instance_dependency_deleted;
	ginstance->_mark_dirty();
	return ginstance;
}

void RenderAngeUnified::GeometryInstanceAngeUnified::set_transform(const Transform3D &p_transform, const AABB &p_aabb, const AABB &p_transformed_aabb) {
	uint64_t frame = RSG::rasterizer->get_frame_number();
	if (frame != prev_transform_change_frame) {
		prev_transform = transform;
		memcpy(prev_transform_3x4, transform_3x4, sizeof(prev_transform_3x4));
		prev_transform_change_frame = frame;
		prev_transform_dirty = true;
	}
	RenderGeometryInstanceBase::set_transform(p_transform, p_aabb, p_transformed_aabb);
	RendererRD::MaterialStorage::store_transform_transposed_3x4(transform, transform_3x4);
}

void RenderAngeUnified::GeometryInstanceAngeUnified::set_use_lightmap(RID p_lightmap_instance, const Rect2 &p_lightmap_uv_scale, int p_lightmap_slice_index) {
	lightmap_instance = p_lightmap_instance;
	lightmap_uv_scale = p_lightmap_uv_scale;
	lightmap_slice_index = p_lightmap_slice_index;
	_mark_dirty();
}

void RenderAngeUnified::GeometryInstanceAngeUnified::set_lightmap_capture(const Color *p_sh9) {
	if (p_sh9) {
		if (lightmap_sh == nullptr) {
			lightmap_sh = RenderAngeUnified::get_singleton()->geometry_instance_lightmap_sh.alloc();
		}
		memcpy(lightmap_sh->sh, p_sh9, sizeof(Color) * 9);
	} else if (lightmap_sh != nullptr) {
		RenderAngeUnified::get_singleton()->geometry_instance_lightmap_sh.free(lightmap_sh);
		lightmap_sh = nullptr;
	}
	_mark_dirty();
}

void RenderAngeUnified::geometry_instance_free(RenderGeometryInstance *p_geometry_instance) {
	GeometryInstanceAngeUnified *ginstance = static_cast<GeometryInstanceAngeUnified *>(p_geometry_instance);
	ERR_FAIL_NULL(ginstance);
	if (ginstance->lightmap_sh != nullptr) {
		geometry_instance_lightmap_sh.free(ginstance->lightmap_sh);
	}
	GeometryInstanceSurfaceDataCache *surf = ginstance->surface_caches;
	while (surf) {
		GeometryInstanceSurfaceDataCache *next = surf->next;
		geometry_instance_surface_alloc.free(surf);
		surf = next;
	}
	memdelete(ginstance->data);
	geometry_instance_alloc.free(ginstance);
}

uint32_t RenderAngeUnified::geometry_instance_get_pair_mask() {
	return ((1 << RSE::INSTANCE_LIGHT) + (1 << RSE::INSTANCE_REFLECTION_PROBE) + (1 << RSE::INSTANCE_DECAL));
}

uint32_t RenderAngeUnified::get_max_lights_total() {
	return ANGE_ZBIN_MAX_LIGHTS;
}

uint32_t RenderAngeUnified::get_max_lights_per_mesh() {
	return ANGE_ZBIN_MAX_LIGHTS;
}

void RenderAngeUnified::GeometryInstanceAngeUnified::clear_light_instances() {
	omni_light_count = 0;
	spot_light_count = 0;
	area_light_count = 0;
}

void RenderAngeUnified::GeometryInstanceAngeUnified::pair_light_instance(const RID p_light_instance, RSE::LightType light_type, uint32_t placement_idx) {
	if (placement_idx < (uint32_t)MAX_RDL_CULL) {
		RendererRD::ForwardID light_id = RendererRD::LightStorage::get_singleton()->light_instance_get_forward_id(p_light_instance);
		switch (light_type) {
			case RSE::LIGHT_OMNI:
				omni_lights[placement_idx] = light_id;
				if (placement_idx >= omni_light_count) {
					omni_light_count = placement_idx + 1;
				}
				break;
			case RSE::LIGHT_SPOT:
				spot_lights[placement_idx] = light_id;
				if (placement_idx >= spot_light_count) {
					spot_light_count = placement_idx + 1;
				}
				break;
			case RSE::LIGHT_AREA:
				area_lights[placement_idx] = light_id;
				if (placement_idx >= area_light_count) {
					area_light_count = placement_idx + 1;
				}
				break;
			default:
				break;
		}
	}
}

void RenderAngeUnified::GeometryInstanceAngeUnified::pair_reflection_probe_instances(const RID *p_reflection_probe_instances, uint32_t p_reflection_probe_instance_count) {
	reflection_probe_count = MIN(p_reflection_probe_instance_count, (uint32_t)MAX_RDL_CULL);
	for (uint32_t i = 0; i < reflection_probe_count; i++) {
		reflection_probes[i] = RendererRD::LightStorage::get_singleton()->reflection_probe_instance_get_forward_id(p_reflection_probe_instances[i]);
	}
}

void RenderAngeUnified::GeometryInstanceAngeUnified::pair_decal_instances(const RID *p_decal_instances, uint32_t p_decal_instance_count) {
	decals_count = MIN(p_decal_instance_count, (uint32_t)MAX_RDL_CULL);
	for (uint32_t i = 0; i < decals_count; i++) {
		decals[i] = RendererRD::TextureStorage::get_singleton()->decal_instance_get_forward_id(p_decal_instances[i]);
	}
}

void RenderAngeUnified::GeometryInstanceAngeUnified::set_softshadow_projector_pairing(bool p_softshadow, bool p_projector) {
	use_projector = p_projector;
	use_soft_shadow = p_softshadow;
}

void RenderAngeUnified::GeometryInstanceAngeUnified::_mark_dirty() {
	if (dirty_list_element.in_list()) {
		return;
	}
	GeometryInstanceSurfaceDataCache *surf = surface_caches;
	while (surf) {
		GeometryInstanceSurfaceDataCache *next = surf->next;
		RenderAngeUnified::get_singleton()->geometry_instance_surface_alloc.free(surf);
		surf = next;
	}
	surface_caches = nullptr;
	RenderAngeUnified::get_singleton()->geometry_instance_dirty_list.add(&dirty_list_element);
}

void RenderAngeUnified::_update_global_pipeline_data_requirements_from_project() {
	const int msaa_2d_mode = GLOBAL_GET("rendering/anti_aliasing/quality/msaa_2d");
	const int msaa_3d_mode = GLOBAL_GET("rendering/anti_aliasing/quality/msaa_3d");
	const bool directional_shadow_16_bits = GLOBAL_GET("rendering/lights_and_shadows/directional_shadow/16_bits");
	const bool positional_shadow_16_bits = GLOBAL_GET("rendering/lights_and_shadows/positional_shadow/atlas_16_bits");
	global_pipeline_data_required.use_16_bit_shadows = directional_shadow_16_bits || positional_shadow_16_bits;
	global_pipeline_data_required.use_32_bit_shadows = !directional_shadow_16_bits || !positional_shadow_16_bits;
	global_pipeline_data_required.target_samples = RenderSceneBuffersRD::msaa_to_samples(RSE::ViewportMSAA(msaa_2d_mode));
	global_pipeline_data_required.texture_samples = RenderSceneBuffersRD::msaa_to_samples(RSE::ViewportMSAA(msaa_3d_mode));
}

void RenderAngeUnified::_update_global_pipeline_data_requirements_from_light_storage() {
	RendererRD::LightStorage *light_storage = RendererRD::LightStorage::get_singleton();
	global_pipeline_data_required.use_shadow_cubemaps = light_storage->get_shadow_cubemaps_used();
	global_pipeline_data_required.use_shadow_dual_paraboloid = light_storage->get_shadow_dual_paraboloid_used();
}

void RenderAngeUnified::_geometry_instance_add_surface_with_material(GeometryInstanceAngeUnified *ginstance, uint32_t p_surface, SceneShaderAngeUnified::MaterialData *p_material, uint32_t p_material_id, uint32_t p_shader_id, RID p_mesh) {
	RendererRD::MeshStorage *mesh_storage = RendererRD::MeshStorage::get_singleton();
	uint32_t flags = 0;

	if (p_material->shader_data->uses_sss) {
		flags |= GeometryInstanceSurfaceDataCache::FLAG_USES_SUBSURFACE_SCATTERING;
	}
	if (p_material->shader_data->uses_screen_texture) {
		flags |= GeometryInstanceSurfaceDataCache::FLAG_USES_SCREEN_TEXTURE;
		global_surface_data.screen_texture_used = true;
	}
	if (p_material->shader_data->uses_depth_texture) {
		flags |= GeometryInstanceSurfaceDataCache::FLAG_USES_DEPTH_TEXTURE;
		global_surface_data.depth_texture_used = true;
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
	if (p_material->shader_data->requires_forward_pass()) {
		flags |= GeometryInstanceSurfaceDataCache::FLAG_PASS_CUSTOM_FORWARD;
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

	SceneShaderAngeUnified::MaterialData *material_shadow = nullptr;
	void *surface_shadow = nullptr;
	if (p_material->shader_data->uses_shared_shadow_material()) {
		flags |= GeometryInstanceSurfaceDataCache::FLAG_USES_SHARED_SHADOW_MATERIAL;
		material_shadow = static_cast<SceneShaderAngeUnified::MaterialData *>(RendererRD::MaterialStorage::get_singleton()->material_get_data(scene_shader.default_material, RendererRD::MaterialStorage::SHADER_TYPE_3D));
		RID shadow_mesh = mesh_storage->mesh_get_shadow_mesh(p_mesh);
		if (shadow_mesh.is_valid()) {
			surface_shadow = mesh_storage->mesh_get_surface(shadow_mesh, p_surface);
		}
	} else {
		material_shadow = p_material;
	}

	GeometryInstanceSurfaceDataCache *sdcache = geometry_instance_surface_alloc.alloc();
	sdcache->flags = flags;
	sdcache->shader = p_material->shader_data;
	sdcache->material = p_material;
	sdcache->material_uniform_set = p_material->uniform_set;
	sdcache->surface = mesh_storage->mesh_get_surface(p_mesh, p_surface);
	sdcache->primitive = mesh_storage->mesh_surface_get_primitive(sdcache->surface);
	sdcache->surface_index = p_surface;
	{
		const uint64_t surf_format = mesh_storage->mesh_surface_get_format(sdcache->surface);
		if (surf_format & RSE::ARRAY_FLAG_COMPRESS_ATTRIBUTES) {
			sdcache->compressed_aabb = mesh_storage->mesh_surface_get_aabb(sdcache->surface);
			sdcache->compressed_uv_scale = mesh_storage->mesh_surface_get_uv_scale(sdcache->surface);
		} else {
			sdcache->compressed_aabb = AABB(Vector3(0, 0, 0), Vector3(1, 1, 1));
			sdcache->compressed_uv_scale = Vector4();
		}
		sdcache->va_cache[0] = GeometryInstanceSurfaceDataCache::VertexArrayCache();
		sdcache->va_cache[1] = GeometryInstanceSurfaceDataCache::VertexArrayCache();
	}

	if (ginstance->data->dirty_dependencies) {
		RSG::utilities->base_update_dependency(p_mesh, &ginstance->data->dependency_tracker);
	}

	sdcache->shader_shadow = material_shadow->shader_data;
	sdcache->material_uniform_set_shadow = material_shadow->uniform_set;
	sdcache->surface_shadow = surface_shadow ? surface_shadow : sdcache->surface;
	sdcache->owner = ginstance;
	sdcache->next = ginstance->surface_caches;
	ginstance->surface_caches = sdcache;

	sdcache->sort.sort_key1 = 0;
	sdcache->sort.sort_key2 = 0;
	sdcache->sort.surface_index = p_surface;
	sdcache->sort.material_id_hi = (p_material_id & 0xFF000000) >> 24;
	sdcache->sort.material_id_lo = (p_material_id & 0x00FFFFFF);
	sdcache->sort.shader_id = p_shader_id;
	sdcache->sort.geometry_id = p_mesh.get_local_index();
	sdcache->sort.priority = p_material->priority;

#if PRELOAD_PIPELINES_ON_SURFACE_CACHE_CONSTRUCTION
	if (!sdcache->compilation_dirty_element.in_list()) {
		geometry_surface_compilation_dirty_list.add(&sdcache->compilation_dirty_element);
	}
	if (!sdcache->compilation_all_element.in_list()) {
		geometry_surface_compilation_all_list.add(&sdcache->compilation_all_element);
	}
#endif
}

void RenderAngeUnified::_geometry_instance_add_surface_with_material_chain(GeometryInstanceAngeUnified *ginstance, uint32_t p_surface, SceneShaderAngeUnified::MaterialData *p_material, RID p_mat_src, RID p_mesh) {
	SceneShaderAngeUnified::MaterialData *material = p_material;
	RendererRD::MaterialStorage *material_storage = RendererRD::MaterialStorage::get_singleton();

	_geometry_instance_add_surface_with_material(ginstance, p_surface, material, p_mat_src.get_local_index(), material_storage->material_get_shader_id(p_mat_src), p_mesh);

	while (material->next_pass.is_valid()) {
		RID next_pass = material->next_pass;
		material = static_cast<SceneShaderAngeUnified::MaterialData *>(material_storage->material_get_data(next_pass, RendererRD::MaterialStorage::SHADER_TYPE_3D));
		if (!material || !material->shader_data->is_valid()) {
			break;
		}
		if (ginstance->data->dirty_dependencies) {
			material_storage->material_update_dependency(next_pass, &ginstance->data->dependency_tracker);
		}
		_geometry_instance_add_surface_with_material(ginstance, p_surface, material, next_pass.get_local_index(), material_storage->material_get_shader_id(next_pass), p_mesh);
	}
}

void RenderAngeUnified::_geometry_instance_add_surface(GeometryInstanceAngeUnified *ginstance, uint32_t p_surface, RID p_material, RID p_mesh) {
	RendererRD::MaterialStorage *material_storage = RendererRD::MaterialStorage::get_singleton();
	RID m_src = ginstance->data->material_override.is_valid() ? ginstance->data->material_override : p_material;

	SceneShaderAngeUnified::MaterialData *material = nullptr;
	if (m_src.is_valid()) {
		material = static_cast<SceneShaderAngeUnified::MaterialData *>(material_storage->material_get_data(m_src, RendererRD::MaterialStorage::SHADER_TYPE_3D));
		if (!material || !material->shader_data->is_valid()) {
			material = nullptr;
		}
	}
	if (material) {
		if (ginstance->data->dirty_dependencies) {
			material_storage->material_update_dependency(m_src, &ginstance->data->dependency_tracker);
		}
	} else {
		material = static_cast<SceneShaderAngeUnified::MaterialData *>(material_storage->material_get_data(scene_shader.default_material, RendererRD::MaterialStorage::SHADER_TYPE_3D));
		m_src = scene_shader.default_material;
	}
	ERR_FAIL_NULL(material);

	_geometry_instance_add_surface_with_material_chain(ginstance, p_surface, material, m_src, p_mesh);

	if (ginstance->data->material_overlay.is_valid()) {
		m_src = ginstance->data->material_overlay;
		material = static_cast<SceneShaderAngeUnified::MaterialData *>(material_storage->material_get_data(m_src, RendererRD::MaterialStorage::SHADER_TYPE_3D));
		if (material && material->shader_data->is_valid()) {
			if (ginstance->data->dirty_dependencies) {
				material_storage->material_update_dependency(m_src, &ginstance->data->dependency_tracker);
			}
			_geometry_instance_add_surface_with_material_chain(ginstance, p_surface, material, m_src, p_mesh);
		}
	}
}

void RenderAngeUnified::_geometry_instance_update(RenderGeometryInstance *p_geometry_instance) {
	RendererRD::MeshStorage *mesh_storage = RendererRD::MeshStorage::get_singleton();
	RendererRD::ParticlesStorage *particles_storage = RendererRD::ParticlesStorage::get_singleton();
	GeometryInstanceAngeUnified *ginstance = static_cast<GeometryInstanceAngeUnified *>(p_geometry_instance);

	if (ginstance->data->dirty_dependencies) {
		ginstance->data->dependency_tracker.update_begin();
	}

	switch (ginstance->data->base_type) {
		case RSE::INSTANCE_MESH: {
			uint32_t surface_count = 0;
			RID mesh = ginstance->data->base;
			const RID *materials = mesh_storage->mesh_get_surface_count_and_materials(mesh, surface_count);
			if (materials) {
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
			RID mesh = mesh_storage->multimesh_get_mesh(ginstance->data->base);
			if (mesh.is_valid()) {
				uint32_t surface_count = 0;
				const RID *materials = mesh_storage->mesh_get_surface_count_and_materials(mesh, surface_count);
				if (materials) {
					for (uint32_t j = 0; j < surface_count; j++) {
						_geometry_instance_add_surface(ginstance, j, materials[j], mesh);
					}
				}
				ginstance->instance_count = mesh_storage->multimesh_get_instances_to_draw(ginstance->data->base);
			}
		} break;
		case RSE::INSTANCE_PARTICLES: {
			int draw_passes = particles_storage->particles_get_draw_passes(ginstance->data->base);
			for (int j = 0; j < draw_passes; j++) {
				RID mesh = particles_storage->particles_get_draw_pass_mesh(ginstance->data->base, j);
				if (!mesh.is_valid()) {
					continue;
				}
				uint32_t surface_count = 0;
				const RID *materials = mesh_storage->mesh_get_surface_count_and_materials(mesh, surface_count);
				if (materials) {
					for (uint32_t k = 0; k < surface_count; k++) {
						_geometry_instance_add_surface(ginstance, k, materials[k], mesh);
					}
				}
			}
			ginstance->instance_count = particles_storage->particles_get_amount(ginstance->data->base, ginstance->trail_steps);
		} break;
		default:
			break;
	}

	bool store_transform = true;
	ginstance->base_flags = 0;

	if (ginstance->data->base_type == RSE::INSTANCE_MULTIMESH) {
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
		ginstance->transforms_uniform_set = mesh_storage->multimesh_get_3d_uniform_set(ginstance->data->base, scene_shader.default_shader_rd, TRANSFORMS_UNIFORM_SET);
	} else if (ginstance->data->base_type == RSE::INSTANCE_PARTICLES) {
		ginstance->base_flags |= INSTANCE_DATA_FLAG_PARTICLES | INSTANCE_DATA_FLAG_MULTIMESH | INSTANCE_DATA_FLAG_MULTIMESH_HAS_COLOR | INSTANCE_DATA_FLAG_MULTIMESH_HAS_CUSTOM_DATA;
		ginstance->base_flags |= (ginstance->trail_steps << INSTANCE_DATA_FLAGS_PARTICLE_TRAIL_SHIFT);
		if (!particles_storage->particles_is_using_local_coords(ginstance->data->base)) {
			store_transform = false;
		}
		if (particles_storage->particles_get_frame_counter(ginstance->data->base) == 0) {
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

static RD::FramebufferFormatID _get_ange_main_multipass_fb_format_for_pipeline(RD::DataFormat p_color_format, uint32_t p_view_count) {
	// Keep SAMPLING_BIT off GBuf0/1/2 so Metal promotes them to MTL::StorageModeMemoryless
	// and fuses all 5 TBDR subpasses inside a single hardware RenderCommandEncoder!
	const uint32_t gbuf_transient_usage = RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_INPUT_ATTACHMENT_BIT | RD::TEXTURE_USAGE_TRANSIENT_BIT;
	const uint32_t gbuf_depth_usage = RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_INPUT_ATTACHMENT_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT;

	Vector<RD::AttachmentFormat> attachments;
	RD::AttachmentFormat att;

	att.format = p_color_format;
	att.usage_flags = RenderSceneBuffersRD::get_color_usage_bits(false, false, false);
	attachments.push_back(att); // 0

	att.format = RD::DATA_FORMAT_R8G8B8A8_UNORM;
	att.usage_flags = gbuf_transient_usage;
	attachments.push_back(att); // 1

	att.format = RD::DATA_FORMAT_A2B10G10R10_UNORM_PACK32;
	att.usage_flags = gbuf_transient_usage;
	attachments.push_back(att); // 2

	att.format = RD::DATA_FORMAT_R8G8B8A8_UNORM;
	att.usage_flags = gbuf_transient_usage;
	attachments.push_back(att); // 3

	att.format = RD::DATA_FORMAT_R32_SFLOAT;
	att.usage_flags = gbuf_depth_usage;
	attachments.push_back(att); // 4

	att.format = RenderSceneBuffersRD::get_depth_format(false, false, false);
	att.usage_flags = RenderSceneBuffersRD::get_depth_usage_bits(false, false, false);
	attachments.push_back(att); // 5

	Vector<RD::FramebufferPass> passes;
	RD::FramebufferPass p0;
	p0.color_attachments = { 0, 1, 2, 3, 4 };
	p0.depth_attachment = 5;
	passes.push_back(p0);

	RD::FramebufferPass p1;
	p1.input_attachments = { 1, 2, 3, 4 };
	p1.color_attachments = { 0 };
	p1.depth_attachment = 5;
	passes.push_back(p1);

	RD::FramebufferPass p2;
	p2.color_attachments = { 0 };
	p2.depth_attachment = 5;
	passes.push_back(p2);

	return RD::get_singleton()->framebuffer_format_create_multipass(attachments, passes, p_view_count);
}

static RD::FramebufferFormatID _get_ange_single_forward_fb_format_for_pipeline(RD::DataFormat p_color_format, RD::TextureSamples p_samples, uint32_t p_view_count) {
	const bool msaa = p_samples > RD::TEXTURE_SAMPLES_1;
	Vector<RD::AttachmentFormat> attachments;
	RD::AttachmentFormat att;
	att.samples = p_samples;
	att.format = p_color_format;
	att.usage_flags = RenderSceneBuffersRD::get_color_usage_bits(false, msaa, false);
	attachments.push_back(att);

	att.format = RenderSceneBuffersRD::get_depth_format(false, msaa, false);
	att.usage_flags = RenderSceneBuffersRD::get_depth_usage_bits(false, msaa, false);
	attachments.push_back(att);

	if (msaa) {
		att.samples = RD::TEXTURE_SAMPLES_1;
		att.format = p_color_format;
		att.usage_flags = RenderSceneBuffersRD::get_color_usage_bits(true, false, false);
		attachments.push_back(att);
	}

	Vector<RD::FramebufferPass> passes;
	RD::FramebufferPass pass;
	pass.color_attachments.push_back(0);
	pass.depth_attachment = 1;
	if (msaa) {
		pass.resolve_attachments.push_back(2);
	}
	passes.push_back(pass);

	return RD::get_singleton()->framebuffer_format_create_multipass(attachments, passes, p_view_count);
}

static RD::FramebufferFormatID _get_ange_reflection_probe_fb_format(bool p_storage) {
	Vector<RD::AttachmentFormat> attachments;
	RD::AttachmentFormat att;
	att.format = RendererRD::LightStorage::get_reflection_probe_color_format();
	att.usage_flags = RendererRD::LightStorage::get_reflection_probe_color_usage_bits(p_storage);
	attachments.push_back(att);
	att.format = RendererRD::LightStorage::get_reflection_probe_depth_format();
	att.usage_flags = RendererRD::LightStorage::get_reflection_probe_depth_usage_bits();
	attachments.push_back(att);
	return RD::get_singleton()->framebuffer_format_create(attachments);
}

static RD::FramebufferFormatID _get_ange_shadow_atlas_fb_format(bool p_use_16_bits) {
	Vector<RD::AttachmentFormat> attachments;
	RD::AttachmentFormat att;
	att.format = RendererRD::LightStorage::get_shadow_atlas_depth_format(p_use_16_bits);
	att.usage_flags = RendererRD::LightStorage::get_shadow_atlas_depth_usage_bits();
	attachments.push_back(att);
	return RD::get_singleton()->framebuffer_format_create(attachments);
}

void RenderAngeUnified::_mesh_compile_pipeline_for_surface(SceneShaderAngeUnified::ShaderData *p_shader, void *p_mesh_surface, bool p_instanced_surface, RSE::PipelineSource p_source, SceneShaderAngeUnified::ShaderData::PipelineKey &r_pipeline_key, Vector<ShaderPipelinePair> *r_pipeline_pairs) {
	if (disable_ubershaders) {
		return;
	}
	RendererRD::MeshStorage *mesh_storage = RendererRD::MeshStorage::get_singleton();
	uint64_t input_mask = p_shader->get_vertex_input_mask(r_pipeline_key.version, true);
	bool emulate_point_size = p_shader->uses_point_size && scene_shader.emulate_point_size;
	r_pipeline_key.vertex_format_id = mesh_storage->mesh_surface_get_vertex_format(p_mesh_surface, input_mask, p_instanced_surface, false, emulate_point_size);
	r_pipeline_key.ubershader = true;
	p_shader->pipeline_hash_map.compile_pipeline(r_pipeline_key, r_pipeline_key.hash(), p_source, r_pipeline_key.ubershader);

	if (r_pipeline_pairs != nullptr) {
		r_pipeline_pairs->push_back({ p_shader, r_pipeline_key });
	}
}

void RenderAngeUnified::_mesh_compile_pipelines_for_surface(const SurfacePipelineData &p_surface, const GlobalPipelineData &p_global, RSE::PipelineSource p_source, Vector<ShaderPipelinePair> *r_pipeline_pairs) {
	RendererRD::MeshStorage *mesh_storage = RendererRD::MeshStorage::get_singleton();
	bool octmap_use_storage = !copy_effects->get_raster_effects().has_flag(RendererRD::CopyEffects::RASTER_EFFECT_OCTMAP);

	SceneShaderAngeUnified::ShaderData::PipelineKey pipeline_key;
	pipeline_key.cull_mode = RD::POLYGON_CULL_DISABLED;
	pipeline_key.primitive_type = mesh_storage->mesh_surface_get_primitive(p_surface.mesh_surface);
	pipeline_key.wireframe = false;

	const RD::DataFormat color_fmt = _render_buffers_get_preferred_color_format();
	const RD::FramebufferFormatID main_mp_fmt = _get_ange_main_multipass_fb_format_for_pipeline(color_fmt, 1);

	if (p_surface.uses_opaque && !p_surface.uses_custom_forward) {
		pipeline_key.version = SceneShaderAngeUnified::SHADER_VERSION_GBUFFER_PASS;
		pipeline_key.framebuffer_format_id = main_mp_fmt;
		pipeline_key.render_pass = 0;
		_mesh_compile_pipeline_for_surface(p_surface.shader, p_surface.mesh_surface, p_surface.instanced, p_source, pipeline_key, r_pipeline_pairs);
	}

	if (p_surface.uses_custom_forward || p_surface.uses_transparent || p_surface.can_use_lightmap) {
		pipeline_key.version = SceneShaderAngeUnified::SHADER_VERSION_COLOR_PASS;
		pipeline_key.framebuffer_format_id = main_mp_fmt;
		pipeline_key.render_pass = 2;
		_mesh_compile_pipeline_for_surface(p_surface.shader, p_surface.mesh_surface, p_surface.instanced, p_source, pipeline_key, r_pipeline_pairs);

		pipeline_key.framebuffer_format_id = _get_ange_single_forward_fb_format_for_pipeline(color_fmt, RD::TextureSamples(p_global.texture_samples), 1);
		pipeline_key.render_pass = 0;
		_mesh_compile_pipeline_for_surface(p_surface.shader, p_surface.mesh_surface, p_surface.instanced, p_source, pipeline_key, r_pipeline_pairs);
	}

	if (p_global.use_reflection_probes) {
		pipeline_key.version = SceneShaderAngeUnified::SHADER_VERSION_COLOR_PASS;
		pipeline_key.framebuffer_format_id = _get_ange_reflection_probe_fb_format(octmap_use_storage);
		pipeline_key.render_pass = 0;
		_mesh_compile_pipeline_for_surface(p_surface.shader, p_surface.mesh_surface, p_surface.instanced, p_source, pipeline_key, r_pipeline_pairs);
	}

	if (p_surface.uses_opaque && world_voxels.get_framebuffer().is_valid()) {
		pipeline_key.version = SceneShaderAngeUnified::SHADER_VERSION_VOXEL_PASS;
		pipeline_key.framebuffer_format_id = RD::get_singleton()->framebuffer_get_format(world_voxels.get_framebuffer());
		pipeline_key.render_pass = 0;
		_mesh_compile_pipeline_for_surface(p_surface.shader, p_surface.mesh_surface, p_surface.instanced, p_source, pipeline_key, r_pipeline_pairs);
	}

	if (!p_surface.uses_depth) {
		return;
	}

	// Directional D32_SFLOAT PSSM shadow pipeline:
	pipeline_key.version = SceneShaderAngeUnified::SHADER_VERSION_SHADOW_PASS;
	pipeline_key.framebuffer_format_id = _get_ange_shadow_atlas_fb_format(false);
	pipeline_key.render_pass = 0;
	_mesh_compile_pipeline_for_surface(p_surface.shader_shadow, p_surface.mesh_surface_shadow, p_surface.instanced, p_source, pipeline_key, r_pipeline_pairs);

	// RSM 2-MRT GI capture pipeline:
	if (p_surface.uses_opaque && !p_surface.shader->unshaded && hybrid_gi.get_rsm_framebuffer().is_valid()) {
		pipeline_key.version = SceneShaderAngeUnified::SHADER_VERSION_RSM_PASS;
		pipeline_key.framebuffer_format_id = RD::get_singleton()->framebuffer_get_format(hybrid_gi.get_rsm_framebuffer());
		pipeline_key.render_pass = 0;
		_mesh_compile_pipeline_for_surface(p_surface.shader, p_surface.mesh_surface, p_surface.instanced, p_source, pipeline_key, r_pipeline_pairs);
	}

	// Local light shadow atlas pipelines:
	const uint32_t use_16_start = p_global.use_32_bit_shadows ? 0 : 1;
	const uint32_t use_16_iters = p_global.use_16_bit_shadows ? 2 : 1;
	for (uint32_t u16 = use_16_start; u16 < use_16_iters; u16++) {
		pipeline_key.version = SceneShaderAngeUnified::SHADER_VERSION_SHADOW_PASS;
		pipeline_key.framebuffer_format_id = _get_ange_shadow_atlas_fb_format(u16);
		pipeline_key.render_pass = 0;
		_mesh_compile_pipeline_for_surface(p_surface.shader_shadow, p_surface.mesh_surface_shadow, p_surface.instanced, p_source, pipeline_key, r_pipeline_pairs);

		if (p_global.use_shadow_dual_paraboloid) {
			pipeline_key.version = SceneShaderAngeUnified::SHADER_VERSION_SHADOW_PASS_DP;
			_mesh_compile_pipeline_for_surface(p_surface.shader_shadow, p_surface.mesh_surface_shadow, p_surface.instanced, p_source, pipeline_key, r_pipeline_pairs);
		}
	}
}

void RenderAngeUnified::_mesh_generate_all_pipelines_for_surface_cache(GeometryInstanceSurfaceDataCache *p_surface_cache, const GlobalPipelineData &p_global) {
	bool uses_alpha = (p_surface_cache->flags & GeometryInstanceSurfaceDataCache::FLAG_PASS_ALPHA) != 0;
	SurfacePipelineData surface;
	surface.mesh_surface = p_surface_cache->surface;
	surface.mesh_surface_shadow = p_surface_cache->surface_shadow;
	surface.shader = p_surface_cache->shader;
	surface.shader_shadow = p_surface_cache->shader_shadow;
	surface.instanced = p_surface_cache->owner->mesh_instance.is_valid();
	surface.uses_opaque = !uses_alpha;
	surface.uses_custom_forward = (p_surface_cache->flags & GeometryInstanceSurfaceDataCache::FLAG_PASS_CUSTOM_FORWARD) != 0;
	surface.uses_transparent = uses_alpha;
	surface.uses_depth = (p_surface_cache->flags & (GeometryInstanceSurfaceDataCache::FLAG_PASS_DEPTH | GeometryInstanceSurfaceDataCache::FLAG_PASS_OPAQUE | GeometryInstanceSurfaceDataCache::FLAG_PASS_SHADOW)) != 0;
	surface.can_use_lightmap = p_surface_cache->owner->lightmap_instance.is_valid() || p_surface_cache->owner->lightmap_sh;
	_mesh_compile_pipelines_for_surface(surface, p_global, RSE::PIPELINE_SOURCE_SURFACE);
}

void RenderAngeUnified::mesh_generate_pipelines(RID p_mesh, bool p_background_compilation) {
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
		SceneShaderAngeUnified::MaterialData *material = static_cast<SceneShaderAngeUnified::MaterialData *>(material_storage->material_get_data(materials[i], RendererRD::MaterialStorage::SHADER_TYPE_3D));
		if (material == nullptr || !material->shader_data->is_valid()) {
			continue;
		}

		SceneShaderAngeUnified::ShaderData *shader = material->shader_data;
		SceneShaderAngeUnified::ShaderData *shader_shadow = shader;
		if (shader->uses_shared_shadow_material()) {
			SceneShaderAngeUnified::MaterialData *mat_sh = static_cast<SceneShaderAngeUnified::MaterialData *>(material_storage->material_get_data(scene_shader.default_material, RendererRD::MaterialStorage::SHADER_TYPE_3D));
			if (mat_sh != nullptr) {
				shader_shadow = mat_sh->shader_data;
				if (shadow_mesh.is_valid()) {
					mesh_surface_shadow = mesh_storage->mesh_get_surface(shadow_mesh, i);
				}
			}
		}

		SurfacePipelineData surface;
		surface.mesh_surface = mesh_surface;
		surface.mesh_surface_shadow = mesh_surface_shadow;
		surface.shader = shader;
		surface.shader_shadow = shader_shadow;
		surface.instanced = mesh_storage->mesh_needs_instance(p_mesh, true);
		surface.uses_opaque = !shader->uses_alpha_pass();
		surface.uses_custom_forward = shader->requires_forward_pass();
		surface.uses_transparent = shader->uses_alpha_pass();
		surface.uses_depth = surface.uses_opaque || (surface.uses_transparent && shader->uses_depth_in_alpha_pass());
		surface.can_use_lightmap = mesh_storage->mesh_surface_get_format(mesh_surface) & RSE::ARRAY_FORMAT_TEX_UV2;
		_mesh_compile_pipelines_for_surface(surface, global_pipeline_data_required, RSE::PIPELINE_SOURCE_MESH, &pipeline_pairs);
	}

	if (!p_background_compilation && !pipeline_pairs.is_empty()) {
		for (ShaderPipelinePair pair : pipeline_pairs) {
			pair.first->pipeline_hash_map.wait_for_pipeline(pair.second.hash());
		}
	}
}

uint32_t RenderAngeUnified::get_pipeline_compilations(RSE::PipelineSource p_source) {
	return scene_shader.get_pipeline_compilations(p_source);
}

void RenderAngeUnified::_update_dirty_geometry_instances() {
	while (geometry_instance_dirty_list.first()) {
		_geometry_instance_update(geometry_instance_dirty_list.first()->self());
	}
	_update_dirty_geometry_pipelines();
}

void RenderAngeUnified::_update_dirty_geometry_pipelines() {
	if (global_pipeline_data_required.key != global_pipeline_data_compiled.key) {
		SelfList<GeometryInstanceSurfaceDataCache> *list = geometry_surface_compilation_all_list.first();
		while (list != nullptr) {
			GeometryInstanceSurfaceDataCache *sc = list->self();
			_mesh_generate_all_pipelines_for_surface_cache(sc, global_pipeline_data_required);
			if (sc->compilation_dirty_element.in_list()) {
				geometry_surface_compilation_dirty_list.remove(&sc->compilation_dirty_element);
			}
			list = list->next();
		}
		global_pipeline_data_compiled.key = global_pipeline_data_required.key;
	} else {
		while (geometry_surface_compilation_dirty_list.first() != nullptr) {
			GeometryInstanceSurfaceDataCache *sc = geometry_surface_compilation_dirty_list.first()->self();
			_mesh_generate_all_pipelines_for_surface_cache(sc, global_pipeline_data_compiled);
			sc->compilation_dirty_element.remove_from_list();
		}
	}
}

void RenderAngeUnified::_geometry_instance_dependency_changed(Dependency::DependencyChangedNotification p_notification, DependencyTracker *p_tracker) {
	switch (p_notification) {
		case Dependency::DEPENDENCY_CHANGED_MATERIAL:
		case Dependency::DEPENDENCY_CHANGED_MESH:
		case Dependency::DEPENDENCY_CHANGED_PARTICLES:
		case Dependency::DEPENDENCY_CHANGED_MULTIMESH:
		case Dependency::DEPENDENCY_CHANGED_SKELETON_DATA: {
			static_cast<RenderGeometryInstance *>(p_tracker->userdata)->_mark_dirty();
			static_cast<GeometryInstanceAngeUnified *>(p_tracker->userdata)->data->dirty_dependencies = true;
		} break;
		case Dependency::DEPENDENCY_CHANGED_MULTIMESH_VISIBLE_INSTANCES: {
			GeometryInstanceAngeUnified *gi = static_cast<GeometryInstanceAngeUnified *>(p_tracker->userdata);
			if (gi->data->base_type == RSE::INSTANCE_MULTIMESH) {
				gi->instance_count = RendererRD::MeshStorage::get_singleton()->multimesh_get_instances_to_draw(gi->data->base);
			}
		} break;
		default:
			break;
	}
}

void RenderAngeUnified::_geometry_instance_dependency_deleted(const RID &p_dependency, DependencyTracker *p_tracker) {
	static_cast<RenderGeometryInstance *>(p_tracker->userdata)->_mark_dirty();
	static_cast<GeometryInstanceAngeUnified *>(p_tracker->userdata)->data->dirty_dependencies = true;
}

void RenderAngeUnified::enable_features(BitField<FeatureBits> p_feature_bits) {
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

String RenderAngeUnified::get_name() const {
	return "ange_unified";
}

bool RenderAngeUnified::free(RID p_rid) {
	return RendererSceneRenderRD::free(p_rid);
}

void RenderAngeUnified::update() {
	RendererSceneRenderRD::update();
	_update_global_pipeline_data_requirements_from_project();
	_update_global_pipeline_data_requirements_from_light_storage();
}

bool RenderAngeUnified::is_dynamic_gi_supported() const {
	return true;
}

bool RenderAngeUnified::is_volumetric_supported() const {
	return false;
}

uint32_t RenderAngeUnified::get_max_elements() const {
	return ANGE_ZBIN_MAX_LIGHTS;
}

RenderAngeUnified *RenderAngeUnified::singleton = nullptr;

void RenderAngeUnified::_update_shader_quality_settings() {
	SceneShaderAngeUnified::ShaderSpecialization specialization = {};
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
	specialization.luminance_multiplier = 1.0f;
	scene_shader.set_default_specialization(specialization);

	for (KeyValue<TilePipelineKey, RID> &E : tile_lighting_pipelines) {
		if (E.value.is_valid()) {
			RD::get_singleton()->free_rid(E.value);
		}
	}
	tile_lighting_pipelines.clear();

	base_uniforms_changed();
}

RenderAngeUnified::RenderAngeUnified() {
	singleton = this;

	// Adreno 740 QCC rejects large unified color and water ubershaders with
	// VK_ERROR_UNKNOWN. Skip their preloads and wait for specialized PSOs on first use.
	RD *rd = RD::get_singleton();
	disable_ubershaders = rd->get_driver_workarounds().disable_ubershaders ||
			(rd->get_device_api_name() == "Vulkan" && rd->get_device_vendor_name() == "Qualcomm" && rd->get_device_name() == "Adreno (TM) 740");
	enable_taau = (OS::get_singleton()->get_environment("ANGE_UNIFIED_INTERNAL_TAA") == "1");

	RendererRD::LightStorage::get_singleton()->directional_shadow_atlas_set_size(MAX(int(GLOBAL_GET("rendering/lights_and_shadows/directional_shadow/size")), 2048), false);

	sky.set_texture_format(_render_buffers_get_preferred_color_format());

	String defines;
	defines += "\n#define MAX_ROUGHNESS_LOD " + itos(get_roughness_layers() - 1) + ".0\n";
	if (is_using_radiance_octmap_array()) {
		defines += "\n#define USE_RADIANCE_OCTMAP_ARRAY\n";
	}
	defines += "\n#define MAX_DIRECTIONAL_LIGHT_DATA_STRUCTS " + itos(MAX_DIRECTIONAL_LIGHTS) + "\n";

	bool force_vertex_shading = GLOBAL_GET("rendering/shading/overrides/force_vertex_shading");
	if (force_vertex_shading) {
		defines += "\n#define USE_VERTEX_LIGHTING\n";
	}
	bool specular_occlusion = GLOBAL_GET("rendering/reflections/specular_occlusion/enabled");
	if (!specular_occlusion) {
		defines += "\n#define SPECULAR_OCCLUSION_DISABLED\n";
	}

	scene_state.max_lightmaps = MAX_LIGHTMAPS;
	defines += "\n#define MAX_LIGHTMAP_TEXTURES " + itos(scene_state.max_lightmaps) + "\n";
	defines += "\n#define MAX_LIGHTMAPS " + itos(scene_state.max_lightmaps) + "\n";
	scene_state.lightmap_buffer = RD::get_singleton()->storage_buffer_create(sizeof(LightmapData) * scene_state.max_lightmaps);

	scene_state.max_lightmap_captures = 2048;
	scene_state.lightmap_captures = memnew_arr(LightmapCaptureData, scene_state.max_lightmap_captures);
	scene_state.lightmap_capture_buffer = RD::get_singleton()->storage_buffer_create(sizeof(LightmapCaptureData) * scene_state.max_lightmap_captures);

	defines += "\n#define MATERIAL_UNIFORM_SET " + itos(MATERIAL_UNIFORM_SET) + "\n";
#ifdef REAL_T_IS_DOUBLE
	defines += "\n#define USE_DOUBLE_PRECISION\n";
#endif
#ifdef MODULE_TEXTURE_STREAMING_ENABLED
	if (bool(GLOBAL_GET("rendering/textures/streaming/enabled"))) {
		defines += "\n#define TEXTURE_STREAMING\n";
	}
#endif

	// Initialize unified lighting & GI GPU subsystems:
	kulla_conty_lut.initialize();
	// The full depth interval forces the original PCSS path until the map is ready.
	RD::TextureFormat neutral_bounds;
	neutral_bounds.format = RD::DATA_FORMAT_R8G8_UNORM;
	neutral_bounds.usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT;
	shadow_tiles.fallback = RD::get_singleton()->texture_create(neutral_bounds, RD::TextureView(), { Vector<uint8_t>{ 0, 255 } });

	// Encode the fourth root so even the last transmission sample is a normal half.
	Vector<uint8_t> water_bytes;
	water_bytes.resize(WaterAbsorption::width * 2 * sizeof(uint16_t));
	auto *samples = reinterpret_cast<uint16_t *>(water_bytes.ptrw());
	for (int i = 0; i < WaterAbsorption::width; ++i) {
		auto pair = WaterAbsorption::sample(i);
		samples[2 * i] = Math::make_half_float(pair[0]);
		samples[2 * i + 1] = Math::make_half_float(pair[1]);
	}
	RD::TextureFormat water_format;
	water_format.width = WaterAbsorption::width;
	water_format.format = RD::DATA_FORMAT_R16G16_SFLOAT;
	water_format.usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT;
	water_absorption_lut = RD::get_singleton()->texture_create(water_format, RD::TextureView(), { water_bytes });
	water_textures.initialize();
	zbin_light_grid.initialize();
	hybrid_gi.initialize();
	world_voxels.initialize(is_using_radiance_octmap_array());
	if (enable_taau) {
		temporal_upscaler.initialize();
	}

	Vector<uint8_t> ubo_zero;
	ubo_zero.resize(sizeof(AngeUnifiedParamsUBO));
	memset(ubo_zero.ptrw(), 0, ubo_zero.size());
	unified_params_ubo = RD::get_singleton()->uniform_buffer_create(sizeof(AngeUnifiedParamsUBO), ubo_zero);

	scene_shader.init(defines);

	// Initialize Subpass 1 TileLightingPassShaderRD with lazy per-feature shader groups:
	{
		Vector<ShaderRD::VariantDefine> tile_variants;
		String fp16_def = scene_shader.use_fp16 ? "\n#define EXPLICIT_FP16\n" : "";
		for (uint32_t v = 0; v < TILE_SHADER_VARIANT_MAX; v++) {
			String vdef = fp16_def;
			if (v & TILE_SHADER_AREA_LIGHTS) {
				vdef += "\n#define TILE_AREA_LIGHTS\n";
			}
			if (v & TILE_SHADER_NATIVE_FOG) {
				vdef += "\n#define TILE_NATIVE_FOG\n";
			}
			if (v & TILE_SHADER_WORLD_REFLECTIONS) {
				vdef += "\n#define TILE_WORLD_REFLECTIONS_ENABLED\n";
			}
			if (v & TILE_SHADER_EXTENDED_SHADING) {
				vdef += "\n#define TILE_EXTENDED_SHADING\n";
			}
			if (v & TILE_SHADER_MULTIVIEW) {
				vdef += "\n#define USE_MULTIVIEW\n";
			}
			tile_variants.push_back(ShaderRD::VariantDefine(int(v), vdef, v == 0u));
		}

		Vector<RD::PipelineImmutableSampler> imm;
		RD::PipelineImmutableSampler imm_sh;
		imm_sh.binding = 2;
		imm_sh.append_id(scene_shader.shadow_sampler);
		imm_sh.uniform_type = RenderingDeviceCommons::UNIFORM_TYPE_SAMPLER;
		imm.push_back(imm_sh);

		Vector<uint64_t> dyn_bufs;
		dyn_bufs.push_back(ShaderRD::DynamicBuffer::encode(RENDER_PASS_UNIFORM_SET, 0));
		dyn_bufs.push_back(ShaderRD::DynamicBuffer::encode(RENDER_PASS_UNIFORM_SET, 1));
		tile_lighting_shader.initialize(tile_variants, defines, imm, dyn_bufs);
		tile_lighting_version = tile_lighting_shader.version_create();
		// Initialize variant storage/placeholders before any lazy enable_group() call.
		tile_lighting_shader.version_get_shader(tile_lighting_version, 0);
	}

	_update_shader_quality_settings();
	_update_global_pipeline_data_requirements_from_project();
}

RenderAngeUnified::~RenderAngeUnified() {
	if (RendererRD::LightStorage::get_singleton()) {
		RendererRD::LightStorage::get_singleton()->directional_shadow_atlas_set_size(0);
	}
	RD *rd = RD::get_singleton();

	for (KeyValue<TilePipelineKey, RID> &E : tile_lighting_pipelines) {
		if (E.value.is_valid()) {
			rd->free_rid(E.value);
		}
	}
	tile_lighting_pipelines.clear();

	for (RID rid : { shadow_tiles.raw, shadow_tiles.dilated, shadow_tiles.fallback, shadow_tiles.pipelines[0], shadow_tiles.pipelines[1] }) {
		if (rid.is_valid()) {
			rd->free_rid(rid);
		}
	}
	if (shadow_tiles.version.is_valid()) {
		shadow_tiles.shader.version_free(shadow_tiles.version);
	}

	if (sdsm_version.is_valid()) {
		rd->free_rid(sdsm_pipeline);
		sdsm_shader.version_free(sdsm_version);
	}

	if (tile_lighting_version.is_valid()) {
		tile_lighting_shader.version_free(tile_lighting_version);
		tile_lighting_version = RID();
	}

	if (unified_params_ubo.is_valid()) {
		rd->free_rid(unified_params_ubo);
		unified_params_ubo = RID();
	}

	temporal_upscaler.free();
	world_voxels.free();
	water_rt.free();
	hybrid_gi.free();
	zbin_light_grid.free();
	RD::get_singleton()->free_rid(water_absorption_lut);
	water_textures.free();
	kulla_conty_lut.free();

	if (ltc.lut1_texture.is_valid()) {
		RS::get_singleton()->free_rid(ltc.lut1_texture);
	}
	if (ltc.lut2_texture.is_valid()) {
		RS::get_singleton()->free_rid(ltc.lut2_texture);
	}

	scene_state.uniform_buffers.uninit();
	for (uint32_t i = 0; i < RENDER_LIST_MAX; i++) {
		scene_state.instance_buffer[i].uninit();
	}
	if (scene_state.lightmap_buffer.is_valid()) {
		rd->free_rid(scene_state.lightmap_buffer);
	}
	if (scene_state.lightmap_capture_buffer.is_valid()) {
		rd->free_rid(scene_state.lightmap_capture_buffer);
	}
	memdelete_arr(scene_state.lightmap_captures);
}
