/**************************************************************************/
/*  render_scene_buffers_rd.cpp                                           */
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

#include "render_scene_buffers_rd.h"
#include "render_scene_buffers_rd.compat.inc"

#include "core/object/class_db.h"
#include "core/os/os.h"
#include "servers/rendering/renderer_rd/renderer_scene_render_rd.h"
#include "servers/rendering/renderer_rd/shaders/environment/flora_air_transport_inc.glsl.gen.h"
#include "servers/rendering/renderer_rd/storage_rd/light_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/particles_collision_scene_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/particles_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/texture_storage.h"
#include "servers/rendering/rendering_device_binds.h"
#include "servers/rendering/rendering_server.h" // IWYU pragma: keep // Needed to bind RSE enums.
#include "servers/rendering/rendering_server_enums.h"

RenderSceneBuffersRD::RenderSceneBuffersRD() {
}

RenderSceneBuffersRD::~RenderSceneBuffersRD() {
	if (render_target.is_valid()) {
		if (RendererRD::ParticlesStorage *ps = RendererRD::ParticlesStorage::get_singleton()) {
			if (RendererRD::ParticlesCollisionSceneRD *cs = ps->get_collision_scene_rd()) {
				cs->invalidate_render_target_depth_snapshot(render_target, false);
			}
		}
	}

	cleanup();

	data_buffers.clear();

	RendererRD::MaterialStorage::get_singleton()->samplers_rd_free(samplers);
}

bool RenderSceneBuffersRD::composite_mobile_ao(RID p_ao, RID p_guide, int p_algorithm, int p_view, float p_radius, float p_intensity, float p_max_distance) {
	if (!has_custom_data(SNAME("mobile_fog"))) {
		return false;
	}
	return get_custom_data(SNAME("mobile_fog"))->composite_mobile_ao(p_ao, p_guide, p_algorithm, p_view, p_radius, p_intensity, p_max_distance);
}
String RenderSceneBuffersRD::get_flora_air_shader_source() {
	String defines;
	if (RendererSceneRenderRD::get_singleton()->is_using_radiance_octmap_array()) {
		defines = "#define USE_RADIANCE_OCTMAP_ARRAY\n";
	}
	return defines + flora_air_transport_inc_shader_glsl;
}

void RenderSceneBuffersRD::_bind_methods() {
	ClassDB::bind_static_method("RenderSceneBuffersRD", D_METHOD("get_flora_air_shader_source"), &RenderSceneBuffersRD::get_flora_air_shader_source);
	ClassDB::bind_method(D_METHOD("set_flora_prepare_callback", "callback"), &RenderSceneBuffersRD::set_flora_prepare_callback);
	ClassDB::bind_method(D_METHOD("set_flora_air_callback", "callback"), &RenderSceneBuffersRD::set_flora_air_callback);
	ClassDB::bind_method(D_METHOD("set_atmosphere_terrain", "texture", "rect", "heights"), &RenderSceneBuffersRD::set_atmosphere_terrain);
	ClassDB::bind_method(D_METHOD("composite_mobile_ao", "ao", "guide", "algorithm", "view", "radius", "intensity", "max_distance"), &RenderSceneBuffersRD::composite_mobile_ao);
	ClassDB::bind_method(D_METHOD("set_flora_tile_vis_active", "active", "desktop_tile_compute"), &RenderSceneBuffersRD::set_flora_tile_vis_active, DEFVAL(false));
	ClassDB::bind_method(D_METHOD("is_flora_tile_vis_active"), &RenderSceneBuffersRD::is_flora_tile_vis_active);
	ClassDB::bind_method(D_METHOD("is_flora_desktop_tile_compute"), &RenderSceneBuffersRD::is_flora_desktop_tile_compute);
	ClassDB::bind_method(D_METHOD("set_flora_has_translucent", "has_translucent"), &RenderSceneBuffersRD::set_flora_has_translucent);
	ClassDB::bind_method(D_METHOD("set_flora_coverage_resolve_callback", "callback"), &RenderSceneBuffersRD::set_flora_coverage_resolve_callback);
	ClassDB::bind_method(D_METHOD("set_flora_pass_callbacks", "shadow_cb", "subpass_vis_cb", "subpass_resolve_cb"), &RenderSceneBuffersRD::set_flora_pass_callbacks);
	ClassDB::bind_method(D_METHOD("get_flora_vis_texture"), &RenderSceneBuffersRD::get_flora_vis_texture);
	ClassDB::bind_method(D_METHOD("get_flora_vis_layer", "layer"), &RenderSceneBuffersRD::get_flora_vis_layer);
	ClassDB::bind_method(D_METHOD("get_directional_shadow_texture"), &RenderSceneBuffersRD::get_directional_shadow_texture);
	ClassDB::bind_method(D_METHOD("has_texture", "context", "name"), &RenderSceneBuffersRD::has_texture);
	ClassDB::bind_method(D_METHOD("create_texture", "context", "name", "data_format", "usage_bits", "texture_samples", "size", "layers", "mipmaps", "unique", "discardable"), &RenderSceneBuffersRD::create_texture);
	ClassDB::bind_method(D_METHOD("create_texture_from_format", "context", "name", "format", "view", "unique"), &RenderSceneBuffersRD::_create_texture_from_format);
	ClassDB::bind_method(D_METHOD("create_texture_view", "context", "name", "view_name", "view"), &RenderSceneBuffersRD::_create_texture_view);
	ClassDB::bind_method(D_METHOD("get_texture", "context", "name"), &RenderSceneBuffersRD::get_texture);
	ClassDB::bind_method(D_METHOD("get_texture_format", "context", "name"), &RenderSceneBuffersRD::_get_texture_format);
	ClassDB::bind_method(D_METHOD("get_texture_slice", "context", "name", "layer", "mipmap", "layers", "mipmaps"), &RenderSceneBuffersRD::get_texture_slice);
	ClassDB::bind_method(D_METHOD("get_texture_slice_view", "context", "name", "layer", "mipmap", "layers", "mipmaps", "view"), &RenderSceneBuffersRD::_get_texture_slice_view);
	ClassDB::bind_method(D_METHOD("get_texture_slice_size", "context", "name", "mipmap"), &RenderSceneBuffersRD::get_texture_slice_size);
	ClassDB::bind_method(D_METHOD("clear_context", "context"), &RenderSceneBuffersRD::clear_context);

	// Access to some core buffers so users don't need to know their names.
	ClassDB::bind_method(D_METHOD("get_color_texture", "msaa"), &RenderSceneBuffersRD::_get_color_texture, DEFVAL(false));
	ClassDB::bind_method(D_METHOD("get_color_layer", "layer", "msaa"), &RenderSceneBuffersRD::_get_color_layer, DEFVAL(false));
	ClassDB::bind_method(D_METHOD("get_depth_texture", "msaa"), &RenderSceneBuffersRD::_get_depth_texture, DEFVAL(false));
	ClassDB::bind_method(D_METHOD("get_depth_layer", "layer", "msaa"), &RenderSceneBuffersRD::_get_depth_layer, DEFVAL(false));
	ClassDB::bind_method(D_METHOD("get_velocity_texture", "msaa"), &RenderSceneBuffersRD::_get_velocity_texture, DEFVAL(false));
	ClassDB::bind_method(D_METHOD("get_velocity_layer", "layer", "msaa"), &RenderSceneBuffersRD::_get_velocity_layer, DEFVAL(false));

	// Expose a few properties we're likely to use externally
	ClassDB::bind_method(D_METHOD("get_render_target"), &RenderSceneBuffersRD::get_render_target);
	ClassDB::bind_method(D_METHOD("get_view_count"), &RenderSceneBuffersRD::get_view_count);
	ClassDB::bind_method(D_METHOD("get_internal_size"), &RenderSceneBuffersRD::get_internal_size);
	ClassDB::bind_method(D_METHOD("get_target_size"), &RenderSceneBuffersRD::get_target_size);
	ClassDB::bind_method(D_METHOD("get_scaling_3d_mode"), &RenderSceneBuffersRD::get_scaling_3d_mode);
	ClassDB::bind_method(D_METHOD("get_fsr_sharpness"), &RenderSceneBuffersRD::get_fsr_sharpness);
	ClassDB::bind_method(D_METHOD("get_msaa_3d"), &RenderSceneBuffersRD::get_msaa_3d);
	ClassDB::bind_method(D_METHOD("get_texture_samples"), &RenderSceneBuffersRD::get_texture_samples);
	ClassDB::bind_method(D_METHOD("get_screen_space_aa"), &RenderSceneBuffersRD::get_screen_space_aa);
	ClassDB::bind_method(D_METHOD("get_use_taa"), &RenderSceneBuffersRD::get_use_taa);
	ClassDB::bind_method(D_METHOD("get_use_debanding"), &RenderSceneBuffersRD::get_use_debanding);
}

void RenderSceneBuffersRD::update_sizes(NamedTexture &p_named_texture) {
	ERR_FAIL_COND(p_named_texture.texture.is_null());

	p_named_texture.sizes.resize(p_named_texture.format.mipmaps);

	Size2i mipmap_size = Size2i(p_named_texture.format.width, p_named_texture.format.height);
	for (uint32_t mipmap = 0; mipmap < p_named_texture.format.mipmaps; mipmap++) {
		p_named_texture.sizes.ptrw()[mipmap] = mipmap_size;

		mipmap_size = Size2i(mipmap_size.width >> 1, mipmap_size.height >> 1).maxi(1);
	}
}

void RenderSceneBuffersRD::free_named_texture(NamedTexture &p_named_texture) {
	if (p_named_texture.texture.is_valid()) {
		if (p_named_texture.transient_group >= 0 && p_named_texture.transient_group < TRANSIENT_GROUP_COUNT) {
			Vector<RID> &group_list = transient_group_textures[p_named_texture.transient_group];
			int64_t idx = group_list.find(p_named_texture.texture);
			if (idx >= 0) {
				group_list.remove_at(idx);
			}
			Vector<TransientAlloc> &allocs = transient_group_allocs[p_named_texture.transient_group];
			for (int i = 0; i < allocs.size(); ++i) {
				if (allocs[i].texture == p_named_texture.texture) {
					allocs.remove_at(i);
					break;
				}
			}
		}
		RD::get_singleton()->free_rid(p_named_texture.texture);
	}
	p_named_texture.texture = RID();
	p_named_texture.transient_group = -1;
	p_named_texture.slices.clear(); // slices should be freed automatically as dependents...
}

void RenderSceneBuffersRD::update_samplers(bool p_force) {
	// The viewport already folds scaling into texture_mipmap_bias. Recompute from
	// the effective render size for temporal scaling instead of stacking generic AA offsets.
	float computed_mipmap_bias = 0.0f;
	auto aniso = anisotropic_filtering_level;
	const Size2i active_size = get_effective_internal_size();
	const bool upscaling = (uses_mobile_temporal_upscaler() || use_taa) && active_size.x < target_size.x;
	if (upscaling) {
		computed_mipmap_bias = CLAMP(std::log2(float(active_size.x) / float(target_size.x)) + postfx.mip_lod_bias_offset, -3.0f, 0.0f);
		aniso = postfx.profile == ViewportPostFX::AAA ? RSE::VIEWPORT_ANISOTROPY_16X : MAX(aniso, RSE::VIEWPORT_ANISOTROPY_8X);
	} else if (!uses_mobile_temporal_upscaler() && postfx.profile == ViewportPostFX::MOBILE && postfx.upscaler == ViewportPostFX::AUTO) {
		// Preserve project mip settings, native TAA, FXAA and other renderer paths.
		computed_mipmap_bias = texture_mipmap_bias;
		if (use_taa || RSE::scaling_3d_mode_type(scaling_3d_mode) == RSE::VIEWPORT_SCALING_3D_TYPE_TEMPORAL) {
			computed_mipmap_bias -= 0.5f;
		}
		if (screen_space_aa == RSE::VIEWPORT_SCREEN_SPACE_AA_FXAA) {
			computed_mipmap_bias -= 0.25f;
		}
	}

	if (!p_force && upscaling == last_sampler_upscaling && Math::abs(computed_mipmap_bias - last_sampler_mipmap_bias) < 0.04f) {
		return;
	}
	last_sampler_mipmap_bias = computed_mipmap_bias;
	last_sampler_upscaling = upscaling;

	RendererRD::MaterialStorage *material_storage = RendererRD::MaterialStorage::get_singleton();
	material_storage->samplers_rd_free(samplers);
	samplers = material_storage->samplers_rd_allocate(computed_mipmap_bias, aniso, upscaling);
}

void RenderSceneBuffersRD::set_effective_internal_size(const Size2i &p_size) {
	if (internal_size.x <= 0 || internal_size.y <= 0) {
		return;
	}
	Size2i clamped;
	if (p_size.x <= 0 || p_size.y <= 0) {
		clamped = internal_size;
	} else {
		clamped.x = CLAMP(p_size.x, 16, internal_size.x);
		clamped.y = CLAMP(p_size.y, 16, internal_size.y);
	}
	prev_effective_internal_size = (effective_internal_size.x > 0 && effective_internal_size.y > 0) ? effective_internal_size : internal_size;
	if (effective_internal_size != clamped) {
		effective_internal_size = clamped;
		update_samplers(false);
	}
}

void RenderSceneBuffersRD::set_taau_output(const StringName &p_name) {
	taau_output = p_name;
	if (p_name.is_empty()) {
		taau_history_direct = false;
	}
	if (p_name.is_empty() && has_meta(SNAME("_ange_temporal_output"))) {
		remove_meta(SNAME("_ange_temporal_output"));
		remove_meta(SNAME("_ange_temporal_reset"));
	}
}

void RenderSceneBuffersRD::cleanup() {
	set_separate_translucency_active(false);
	velocity_static_cleared = false;
	reactive_mask_empty = false;
	if (render_target.is_valid()) {
		if (RendererRD::ParticlesStorage *ps = RendererRD::ParticlesStorage::get_singleton()) {
			if (RendererRD::ParticlesCollisionSceneRD *cs = ps->get_collision_scene_rd()) {
				cs->invalidate_render_target_depth_snapshot(render_target, true);
			}
		}
	}

	// Free our data buffers (but don't destroy them)
	for (KeyValue<StringName, Ref<RenderBufferCustomDataRD>> &E : data_buffers) {
		E.value->free_data();
	}

	// Clear our named textures
	for (KeyValue<NTKey, NamedTexture> &E : named_textures) {
		free_named_texture(E.value);
	}
	named_textures.clear();
	for (int g = 0; g < TRANSIENT_GROUP_COUNT; ++g) {
		transient_group_textures[g].clear();
		transient_group_allocs[g].clear();
	}
	active_transient_group = -1;
	transient_barrier_pending = false;
	if (transient_alias_pool.is_valid()) {
		RD::get_singleton()->free_rid(transient_alias_pool);
		transient_alias_pool = RID();
		transient_pool_capacity = 0;
		transient_pool_mem_bits = 0;
	}
	set_taau_output(StringName());
	taau_history_direct = false;

	glow_used = blur_used = dof_used = back_color_used = back_depth_used = false;
	back_depth_idle_frames = 0;

#ifdef METAL_ENABLED
	if (mfx_spatial_context) {
		memdelete(mfx_spatial_context);
		mfx_spatial_context = nullptr;
	}
#endif
}

void RenderSceneBuffersRD::configure(const RenderSceneBuffersConfiguration *p_config) {
	RendererRD::TextureStorage *texture_storage = RendererRD::TextureStorage::get_singleton();

	render_target = p_config->get_render_target();
	postfx = p_config->get_postfx();
	force_hdr = postfx.motion_blur || postfx.physical_dof || postfx.profile == ViewportPostFX::AAA || texture_storage->render_target_get_scene_hdr(render_target) || (preferred_data_format == RD::DATA_FORMAT_B10G11R11_UFLOAT_PACK32 && texture_storage->render_target_get_transparent(render_target));

	target_size = p_config->get_target_size();
	internal_size = p_config->get_internal_size();
	effective_internal_size = internal_size;
	prev_effective_internal_size = internal_size;
	view_count = p_config->get_view_count();

	scaling_3d_mode = p_config->get_scaling_3d_mode();
	msaa_3d = get_nearest_supported_msaa_3d(p_config->get_msaa_3d(), can_be_storage);
	screen_space_aa = p_config->get_screen_space_aa();

	fsr_sharpness = p_config->get_fsr_sharpness();
	texture_mipmap_bias = p_config->get_texture_mipmap_bias();
	anisotropic_filtering_level = p_config->get_anisotropic_filtering_level();
	use_taa = p_config->get_use_taa();
	use_debanding = p_config->get_use_debanding();

	ERR_FAIL_COND_MSG(view_count == 0, "Must have at least 1 view");

	vrs_mode = texture_storage->render_target_get_vrs_mode(render_target);

	update_samplers();

	// cleanout any old buffers we had.
	cleanup();

	// Create our color buffer.
	const bool resolve_target = msaa_3d != RSE::VIEWPORT_MSAA_DISABLED;
	const bool transparent_bg = render_target.is_valid() && texture_storage->render_target_get_transparent(render_target);
	if (postfx.profile == ViewportPostFX::MOBILE && !postfx.motion_blur && !postfx.physical_dof && !transparent_bg && !can_be_storage) {
		// Non-transparent Mobile 3D viewports use 32-bit packed float HDR (B10G11R11_UFLOAT_PACK32),
		// enabling full linear HDR range (luminance_multiplier = 1.0) at 32bpp with hardware AFBC/UBWC.
		const uint32_t probe_usage = get_color_usage_bits(resolve_target, false, can_be_storage);
		if (RD::get_singleton()->texture_is_format_supported_for_usage(RD::DATA_FORMAT_B10G11R11_UFLOAT_PACK32, probe_usage)) {
			base_data_format = RD::DATA_FORMAT_B10G11R11_UFLOAT_PACK32;
		} else {
			base_data_format = force_hdr ? RD::DATA_FORMAT_R16G16B16A16_SFLOAT : preferred_data_format;
		}
	} else {
		base_data_format = force_hdr ? RD::DATA_FORMAT_R16G16B16A16_SFLOAT : preferred_data_format;
	}
	// Mark RB_TEX_COLOR discardable so merged subpass post-process skips full-res HDR DRAM writeback
	// on TBDR GPUs (RDG _check_discardable_attachment_dependency auto-promotes back to STORE whenever
	// used_screen_texture or a separate post-process/composite pass reads it).
	create_texture(RB_SCOPE_BUFFERS, RB_TEX_COLOR, get_base_data_format(), get_color_usage_bits(resolve_target, false, can_be_storage), RD::TEXTURE_SAMPLES_1, Size2i(), 0, 1, true, true);

	// TODO: Detect when it is safe to use RD::TEXTURE_USAGE_TRANSIENT_BIT for RB_TEX_DEPTH, RB_TEX_COLOR_MSAA and/or RB_TEX_DEPTH_MSAA.
	// (it means we cannot sample from it, we cannot copy from/to it) to save VRAM (and maybe performance too).

	// Create our depth buffer. Non-MSAA depth is per-frame discardable so TBDR skips depth/stencil writeback when unread (and keeps stencilStoreOp=DONT_CARE even when depth is sampled by TAAU).
	uint32_t depth_usage = get_depth_usage_bits(resolve_target, false, can_be_storage);
	if (postfx.motion_blur && (depth_usage & RD::TEXTURE_USAGE_DEPTH_RESOLVE_ATTACHMENT_BIT)) {
		// The sparse velocity pass depth-tests against this resolve attachment.
		depth_usage |= RD::TEXTURE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
	}
	// Use float depth for shutter reprojection, retaining the scene stencil plane.
	const bool shutter_depth = postfx.motion_blur && !can_be_storage;
	const RD::DataFormat depth_format = shutter_depth && (depth_usage & RD::TEXTURE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) ? RD::DATA_FORMAT_D32_SFLOAT_S8_UINT : get_depth_format(resolve_target, false, can_be_storage);
	create_texture(RB_SCOPE_BUFFERS, RB_TEX_DEPTH, depth_format, depth_usage, RD::TEXTURE_SAMPLES_1, Size2i(), 0, 1, true, !resolve_target);

	// Create our MSAA buffers.
	if (msaa_3d == RSE::VIEWPORT_MSAA_DISABLED) {
		texture_samples = RD::TEXTURE_SAMPLES_1;
	} else {
		texture_samples = msaa_to_samples(msaa_3d);
		create_texture(RB_SCOPE_BUFFERS, RB_TEX_COLOR_MSAA, get_base_data_format(), get_color_usage_bits(false, true, can_be_storage), texture_samples, Size2i(), 0, 1, true, true);
		create_texture(RB_SCOPE_BUFFERS, RB_TEX_DEPTH_MSAA, shutter_depth ? RD::DATA_FORMAT_D32_SFLOAT_S8_UINT : get_depth_format(false, true, can_be_storage), get_depth_usage_bits(false, true, can_be_storage), texture_samples, Size2i(), 0, 1, true, true);
	}

	// VRS (note, our vrs object will only be set if VRS is supported)
	RID vrs_texture;
	if (vrs && vrs_mode != RSE::VIEWPORT_VRS_DISABLED) {
		vrs_texture = create_texture(RB_SCOPE_VRS, RB_TEXTURE, get_vrs_format(), get_vrs_usage_bits(), RD::TEXTURE_SAMPLES_1, vrs->get_vrs_texture_size(internal_size));
	}

	// (re-)configure any named buffers
	for (KeyValue<StringName, Ref<RenderBufferCustomDataRD>> &E : data_buffers) {
		E.value->configure(this);
	}
}

void RenderSceneBuffersRD::configure_for_reflections(const Size2i p_reflection_size) {
	// For now our render buffers for reflections are only used for effects/environment (Sky/Fog/Etc)
	// Possibly at some point move our entire reflection atlas buffer management into this class

	target_size = p_reflection_size;
	internal_size = p_reflection_size;
	effective_internal_size = p_reflection_size;
	prev_effective_internal_size = p_reflection_size;
	render_target = RID();
	scaling_3d_mode = RSE::VIEWPORT_SCALING_3D_MODE_OFF;
	fsr_sharpness = 0.0;
	msaa_3d = RSE::VIEWPORT_MSAA_DISABLED;
	screen_space_aa = RSE::VIEWPORT_SCREEN_SPACE_AA_DISABLED;
	use_taa = false;
	use_debanding = false;
	view_count = 1;

	// cleanout any old buffers we had.
	cleanup();

	// (re-)configure any named buffers
	for (KeyValue<StringName, Ref<RenderBufferCustomDataRD>> &E : data_buffers) {
		E.value->configure(this);
	}
}

void RenderSceneBuffersRD::set_fsr_sharpness(float p_fsr_sharpness) {
	fsr_sharpness = p_fsr_sharpness;
}

void RenderSceneBuffersRD::set_texture_mipmap_bias(float p_texture_mipmap_bias) {
	texture_mipmap_bias = p_texture_mipmap_bias;

	update_samplers();
}

void RenderSceneBuffersRD::set_anisotropic_filtering_level(RSE::ViewportAnisotropicFiltering p_anisotropic_filtering_level) {
	anisotropic_filtering_level = p_anisotropic_filtering_level;

	update_samplers();
}

void RenderSceneBuffersRD::set_use_debanding(bool p_use_debanding) {
	use_debanding = p_use_debanding;
}

#ifdef METAL_ENABLED
void RenderSceneBuffersRD::ensure_mfx(RendererRD::MFXSpatialEffect *p_effect, RID p_destination) {
	const RD::DataFormat output_format = RD::get_singleton()->texture_get_format(p_destination).format;
	if (mfx_spatial_context) {
		if (mfx_spatial_context->output_format == output_format) {
			return;
		}
		memdelete(mfx_spatial_context);
	}

	RendererRD::MFXSpatialEffect::CreateParams params = {
		.input_size = internal_size,
		.output_size = target_size,
		.input_format = get_base_data_format(),
		.output_format = output_format,
	};

	mfx_spatial_context = p_effect->create_context(params);
}
#endif

// Named textures

bool RenderSceneBuffersRD::has_texture(const StringName &p_context, const StringName &p_texture_name) const {
	NTKey key(p_context, p_texture_name);

	return named_textures.has(key);
}

RID RenderSceneBuffersRD::create_texture(const StringName &p_context, const StringName &p_texture_name, const RD::DataFormat p_data_format, const uint32_t p_usage_bits, const RD::TextureSamples p_texture_samples, const Size2i p_size, const uint32_t p_layers, const uint32_t p_mipmaps, bool p_unique, bool p_discardable) {
	// Keep some useful data, we use default values when these are 0.
	Size2i size = p_size == Size2i(0, 0) ? internal_size : p_size;
	uint32_t layers = p_layers == 0 ? view_count : p_layers;
	uint32_t mipmaps = p_mipmaps == 0 ? 1 : p_mipmaps;

	// Create our texture
	RD::TextureFormat tf;
	tf.format = p_data_format;
	if (layers > 1) {
		tf.texture_type = RD::TEXTURE_TYPE_2D_ARRAY;
	}

	tf.width = size.x;
	tf.height = size.y;
	tf.depth = 1;
	tf.array_layers = layers;
	tf.mipmaps = mipmaps;
	tf.usage_bits = p_usage_bits;
	tf.samples = p_texture_samples;
	tf.is_discardable = p_discardable;

	return create_texture_from_format(p_context, p_texture_name, tf, RD::TextureView(), p_unique);
}

RID RenderSceneBuffersRD::create_transient_texture(const StringName &p_context, const StringName &p_texture_name, TransientGroup p_group, const RD::DataFormat p_data_format, const uint32_t p_usage_bits, const RD::TextureSamples p_texture_samples, const Size2i p_size, const uint32_t p_layers, const uint32_t p_mipmaps, bool p_unique) {
	NTKey key(p_context, p_texture_name);
	if (named_textures.has(key)) {
		return named_textures[key].texture;
	}

	Size2i size = p_size == Size2i(0, 0) ? internal_size : p_size;
	uint32_t layers = p_layers == 0 ? view_count : p_layers;
	uint32_t mipmaps = p_mipmaps == 0 ? 1 : p_mipmaps;

	RD::TextureFormat tf;
	tf.format = p_data_format;
	if (layers > 1) {
		tf.texture_type = RD::TEXTURE_TYPE_2D_ARRAY;
	}
	tf.width = size.x;
	tf.height = size.y;
	tf.depth = 1;
	tf.array_layers = layers;
	tf.mipmaps = mipmaps;
	tf.usage_bits = p_usage_bits;
	tf.samples = p_texture_samples;
	tf.is_discardable = false;

	RD *rd = RD::get_singleton();
	uint64_t req_size = 0;
	uint64_t req_align = 1;
	uint32_t mem_bits = 0;
	if (p_group >= 0 && p_group < TRANSIENT_GROUP_COUNT && rd->texture_get_aliasing_requirements(tf, req_size, req_align, mem_bits)) {
		if (!transient_alias_pool.is_valid()) {
			const uint64_t full_w = MAX(internal_size.x, target_size.x);
			const uint64_t full_h = MAX(internal_size.y, target_size.y);
			const uint64_t px_full = full_w * full_h * MAX(view_count, 1u);
			const uint64_t px_half = uint64_t((internal_size.x + 1) / 2) * uint64_t((internal_size.y + 1) / 2) * MAX(view_count, 1u);
			// Size once proportionally to viewport so Group 0 (DoF), Group 1 (TAAU), and Group 2 (MB+Optics+Glow)
			// share a single backing allocation with zero reallocation churn.
			uint64_t budget = MAX(px_half * 56ull, px_full * 14ull) + (2ull * 1024ull * 1024ull);
			budget = MAX(budget, ((req_size + 65535ull) & ~65535ull));
			transient_alias_pool = rd->aliasing_pool_create(budget, mem_bits);
			if (transient_alias_pool.is_valid()) {
				transient_pool_capacity = budget;
				transient_pool_mem_bits = mem_bits;
			}
		}

		if (transient_alias_pool.is_valid() && (transient_pool_mem_bits & mem_bits) != 0) {
			const uint64_t mask = MAX(req_align, uint64_t(1)) - 1ull;
			// Exact first-fit non-overlapping interval placement within this group (reclaims freed holes on effect toggles).
			const Vector<TransientAlloc> &allocs = transient_group_allocs[p_group];
			uint64_t candidate = 0;
			bool moved = true;
			while (moved) {
				moved = false;
				candidate = (candidate + mask) & ~mask;
				for (int i = 0; i < allocs.size(); ++i) {
					const uint64_t a0 = allocs[i].offset;
					const uint64_t a1 = a0 + allocs[i].size;
					if (candidate < a1 && candidate + req_size > a0) {
						candidate = a1;
						moved = true;
					}
				}
			}
			if (candidate + req_size <= transient_pool_capacity) {
				RID tex = rd->texture_create_aliased(tf, RD::TextureView(), transient_alias_pool, candidate);
				if (tex.is_valid()) {
					NamedTexture &named_texture = named_textures[key];
					named_texture.format = tf;
					named_texture.is_unique = p_unique;
					named_texture.transient_group = int(p_group);
					named_texture.texture = tex;
					Array arr = { p_context, p_texture_name };
					rd->set_resource_name(named_texture.texture, String("RenderBuffer Transient {0}/{1}").format(arr));
					update_sizes(named_texture);
					transient_group_allocs[p_group].push_back({ tex, candidate, req_size });
					transient_group_textures[p_group].push_back(tex);
					// A group can allocate its first alias after begin_transient_group().
					if (active_transient_group == int(p_group) && transient_barrier_pending) {
						rd->texture_discard_aliased(transient_group_textures[p_group]);
						transient_barrier_pending = false;
					}
					return tex;
				}
			}
		}
	}

	return create_texture_from_format(p_context, p_texture_name, tf, RD::TextureView(), p_unique);
}

void RenderSceneBuffersRD::begin_transient_group(TransientGroup p_group) {
	if (p_group < 0 || p_group >= TRANSIENT_GROUP_COUNT) {
		return;
	}
	if (active_transient_group == int(p_group)) {
		return;
	}
	transient_barrier_pending = active_transient_group >= 0 && transient_alias_pool.is_valid();
	if (transient_barrier_pending && !transient_group_textures[p_group].is_empty()) {
		RD::get_singleton()->texture_discard_aliased(transient_group_textures[p_group]);
		transient_barrier_pending = false;
	}
	active_transient_group = int(p_group);
}

void RenderSceneBuffersRD::end_transient_frame() {
	// Keep active_transient_group across frame boundary so Frame N+1's first group
	// still emits a clean aliasing barrier if Frame N ended in a different group.
}

RID RenderSceneBuffersRD::_create_texture_from_format(const StringName &p_context, const StringName &p_texture_name, const Ref<RDTextureFormat> &p_texture_format, const Ref<RDTextureView> &p_view, bool p_unique) {
	ERR_FAIL_COND_V(p_texture_format.is_null(), RID());

	RD::TextureView texture_view;
	if (p_view.is_valid()) { // only use when supplied, else default.
		texture_view = p_view->base;
	}

	return create_texture_from_format(p_context, p_texture_name, p_texture_format->base, texture_view, p_unique);
}

RID RenderSceneBuffersRD::create_texture_from_format(const StringName &p_context, const StringName &p_texture_name, const RD::TextureFormat &p_texture_format, RD::TextureView p_view, bool p_unique) {
	// TODO p_unique, if p_unique is true, this is a texture that can be shared. This will be implemented later as an optimization.

	NTKey key(p_context, p_texture_name);

	// check if this is a known texture
	if (named_textures.has(key)) {
		return named_textures[key].texture;
	}

	// Add a new entry..
	NamedTexture &named_texture = named_textures[key];
	named_texture.format = p_texture_format;
	named_texture.is_unique = p_unique;
	named_texture.texture = RD::get_singleton()->texture_create(p_texture_format, p_view);

	Array arr = { p_context, p_texture_name };
	RD::get_singleton()->set_resource_name(named_texture.texture, String("RenderBuffer {0}/{1}").format(arr));

	update_sizes(named_texture);

	// The rest is lazy created..

	return named_texture.texture;
}

RID RenderSceneBuffersRD::_create_texture_view(const StringName &p_context, const StringName &p_texture_name, const StringName &p_view_name, const Ref<RDTextureView> p_view) {
	RD::TextureView texture_view;
	if (p_view.is_valid()) { // only use when supplied, else default.
		texture_view = p_view->base;
	}

	return create_texture_view(p_context, p_texture_name, p_view_name, texture_view);
}

RID RenderSceneBuffersRD::create_texture_view(const StringName &p_context, const StringName &p_texture_name, const StringName &p_view_name, RD::TextureView p_view) {
	NTKey view_key(p_context, p_view_name);

	// check if this is a known texture
	if (named_textures.has(view_key)) {
		return named_textures[view_key].texture;
	}

	NTKey key(p_context, p_texture_name);

	ERR_FAIL_COND_V(!named_textures.has(key), RID());

	NamedTexture &named_texture = named_textures[key];
	NamedTexture &view_texture = named_textures[view_key];

	view_texture.format = named_texture.format;
	view_texture.is_unique = named_texture.is_unique;

	view_texture.texture = RD::get_singleton()->texture_create_shared(p_view, named_texture.texture);

	Array arr = { p_context, p_view_name };
	RD::get_singleton()->set_resource_name(view_texture.texture, String("RenderBuffer View {0}/{1}").format(arr));

	update_sizes(named_texture);

	return view_texture.texture;
}

RID RenderSceneBuffersRD::get_texture(const StringName &p_context, const StringName &p_texture_name) const {
	NTKey key(p_context, p_texture_name);

	ERR_FAIL_COND_V(!named_textures.has(key), RID());

	return named_textures[key].texture;
}

Ref<RDTextureFormat> RenderSceneBuffersRD::_get_texture_format(const StringName &p_context, const StringName &p_texture_name) const {
	Ref<RDTextureFormat> tf;
	tf.instantiate();

	tf->base = get_texture_format(p_context, p_texture_name);

	return tf;
}

RID RenderSceneBuffersRD::_get_texture_slice_view(const StringName &p_context, const StringName &p_texture_name, const uint32_t p_layer, const uint32_t p_mipmap, const uint32_t p_layers, const uint32_t p_mipmaps, const Ref<RDTextureView> p_view) {
	RD::TextureView texture_view;
	if (p_view.is_valid()) {
		texture_view = p_view->base;
	}

	return get_texture_slice_view(p_context, p_texture_name, p_layer, p_mipmap, p_layers, p_mipmaps, texture_view);
}

const RD::TextureFormat RenderSceneBuffersRD::get_texture_format(const StringName &p_context, const StringName &p_texture_name) const {
	NTKey key(p_context, p_texture_name);

	ERR_FAIL_COND_V(!named_textures.has(key), RD::TextureFormat());

	return named_textures[key].format;
}

RID RenderSceneBuffersRD::get_texture_slice(const StringName &p_context, const StringName &p_texture_name, const uint32_t p_layer, const uint32_t p_mipmap, const uint32_t p_layers, const uint32_t p_mipmaps) {
	return get_texture_slice_view(p_context, p_texture_name, p_layer, p_mipmap, p_layers, p_mipmaps, RD::TextureView());
}

RID RenderSceneBuffersRD::get_texture_slice_view(const StringName &p_context, const StringName &p_texture_name, const uint32_t p_layer, const uint32_t p_mipmap, const uint32_t p_layers, const uint32_t p_mipmaps, RD::TextureView p_view) {
	NTKey key(p_context, p_texture_name);

	// check if this is a known texture
	ERR_FAIL_COND_V(!named_textures.has(key), RID());
	NamedTexture &named_texture = named_textures[key];
	ERR_FAIL_COND_V(named_texture.texture.is_null(), RID());

	// check if we're in bounds
	ERR_FAIL_UNSIGNED_INDEX_V(p_layer, named_texture.format.array_layers, RID());
	ERR_FAIL_COND_V(p_layers == 0, RID());
	ERR_FAIL_COND_V(p_layer + p_layers > named_texture.format.array_layers, RID());
	ERR_FAIL_UNSIGNED_INDEX_V(p_mipmap, named_texture.format.mipmaps, RID());
	ERR_FAIL_COND_V(p_mipmaps == 0, RID());
	ERR_FAIL_COND_V(p_mipmap + p_mipmaps > named_texture.format.mipmaps, RID());

	// asking the whole thing? just return the original
	RD::TextureView default_view = RD::TextureView();
	if (p_layer == 0 && p_mipmap == 0 && named_texture.format.array_layers == p_layers && named_texture.format.mipmaps == p_mipmaps && p_view == default_view) {
		return named_texture.texture;
	}

	// see if we have this
	NTSliceKey slice_key(p_layer, p_layers, p_mipmap, p_mipmaps, p_view);
	if (named_texture.slices.has(slice_key)) {
		return named_texture.slices[slice_key];
	}

	// create our slice
	RID &slice = named_texture.slices[slice_key];
	slice = RD::get_singleton()->texture_create_shared_from_slice(p_view, named_texture.texture, p_layer, p_mipmap, p_mipmaps, p_layers > 1 ? RD::TEXTURE_SLICE_2D_ARRAY : RD::TEXTURE_SLICE_2D, p_layers);

	Array arr = {
		p_context,
		p_texture_name,
		itos(p_layer),
		itos(p_layers),
		itos(p_mipmap),
		itos(p_mipmaps),
		itos(p_view.format_override),
		itos(p_view.swizzle_r),
		itos(p_view.swizzle_g),
		itos(p_view.swizzle_b),
		itos(p_view.swizzle_a)
	};
	RD::get_singleton()->set_resource_name(slice, String("RenderBuffer {0}/{1}, layer {2}/{3}, mipmap {4}/{5}, view {6}/{7}/{8}/{9}/{10}").format(arr));

	// and return our slice
	return slice;
}

Size2i RenderSceneBuffersRD::get_texture_slice_size(const StringName &p_context, const StringName &p_texture_name, const uint32_t p_mipmap) {
	NTKey key(p_context, p_texture_name);

	// check if this is a known texture
	ERR_FAIL_COND_V(!named_textures.has(key), Size2i());
	NamedTexture &named_texture = named_textures[key];
	ERR_FAIL_COND_V(named_texture.texture.is_null(), Size2i());

	// check if we're in bounds
	ERR_FAIL_UNSIGNED_INDEX_V(p_mipmap, named_texture.format.mipmaps, Size2i());

	// return our size
	return named_texture.sizes[p_mipmap];
}

void RenderSceneBuffersRD::swap_named_textures(const StringName &p_context_a, const StringName &p_name_a, const StringName &p_context_b, const StringName &p_name_b) {
	NamedTexture *a = named_textures.getptr(NTKey(p_context_a, p_name_a));
	NamedTexture *b = named_textures.getptr(NTKey(p_context_b, p_name_b));
	ERR_FAIL_COND(!a || !b);
	SWAP(*a, *b);
}

void RenderSceneBuffersRD::clear_context(const StringName &p_context) {
	Vector<NTKey> to_free; // free these

	// Find all entries for our context, we don't want to free them yet or our loop fails.
	for (KeyValue<NTKey, NamedTexture> &E : named_textures) {
		if (E.key.context == p_context) {
			to_free.push_back(E.key);
		}
	}

	// Now free these and remove them from our textures
	for (NTKey &key : to_free) {
		free_named_texture(named_textures[key]);
		named_textures.erase(key);
	}
}

void RenderSceneBuffersRD::clear_texture(const StringName &p_context, const StringName &p_texture_name) {
	NTKey key(p_context, p_texture_name);
	if (named_textures.has(key)) {
		free_named_texture(named_textures[key]);
		named_textures.erase(key);
	}
}

int RenderSceneBuffersRD::allocate_glow_textures(Size2i p_source_size, int p_levels, bool p_physical) {
	glow_used = true;
	const uint32_t usage = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT;
	const bool supports_packed = RD::get_singleton()->texture_is_format_supported_for_usage(RD::DATA_FORMAT_B10G11R11_UFLOAT_PACK32, usage);
	const RD::DataFormat glow_format = supports_packed ? RD::DATA_FORMAT_B10G11R11_UFLOAT_PACK32 : (p_physical ? RD::DATA_FORMAT_R16G16B16A16_SFLOAT : get_base_data_format());
	const Size2i size((p_source_size.x + 3) / 4, (p_source_size.y + 3) / 4);
	const int mips = MIN(p_levels, Image::get_image_required_mipmaps(size.x, size.y, Image::FORMAT_RGBAH) + 1);
	if (has_texture(RB_SCOPE_GLOW, RB_TEX_GLOW_DOWN)) {
		const RD::TextureFormat format = get_texture_format(RB_SCOPE_GLOW, RB_TEX_GLOW_DOWN);
		if (format.width == uint32_t(size.x) && format.height == uint32_t(size.y) && format.mipmaps == uint32_t(mips) && format.format == glow_format) {
			return mips;
		}
		clear_context(RB_SCOPE_GLOW);
	}

	create_transient_texture(RB_SCOPE_GLOW, RB_TEX_GLOW_DOWN, TRANSIENT_GROUP_POST_OPTICS, glow_format, usage, RD::TEXTURE_SAMPLES_1, size, view_count, mips);
	create_transient_texture(RB_SCOPE_GLOW, RB_TEX_GLOW_UP, TRANSIENT_GROUP_POST_OPTICS, glow_format, usage, RD::TEXTURE_SAMPLES_1, size, view_count, MAX(1, mips - 1));
	return mips;
}

void RenderSceneBuffersRD::free_buffer(const StringName &p_name) {
	const NTKey key(RB_SCOPE_BUFFERS, p_name);
	NamedTexture *texture = named_textures.getptr(key);
	if (texture) {
		free_named_texture(*texture);
		named_textures.erase(key);
	}
}

// Called after all draws, including a viewport that switched back to a subpass.
void RenderSceneBuffersRD::release_unused_raster_buffers() {
	if (!glow_used && has_texture(RB_SCOPE_GLOW, RB_TEX_GLOW_DOWN)) {
		clear_context(RB_SCOPE_GLOW);
	}
	if (!dof_used && has_texture(SNAME("bokeh_dof"), SNAME("prefilter"))) {
		clear_context(SNAME("bokeh_dof"));
	}
	if (!blur_used && has_texture(RB_SCOPE_BUFFERS, RB_TEX_BLUR_0)) {
		free_buffer(RB_TEX_BLUR_0);
		free_buffer(RB_TEX_BLUR_1);
	}
	if (!back_color_used && has_texture(RB_SCOPE_BUFFERS, RB_TEX_BACK_COLOR)) {
		free_buffer(RB_TEX_BACK_COLOR);
	}
	if (back_depth_used) {
		back_depth_used = false;
		back_depth_idle_frames = 0;
	} else if (has_texture(RB_SCOPE_BUFFERS, RB_TEX_BACK_DEPTH)) {
		constexpr uint32_t kBackDepthIdleReleaseFrames = 120u;
		if (++back_depth_idle_frames >= kBackDepthIdleReleaseFrames) {
			free_buffer(RB_TEX_BACK_DEPTH);
			back_depth_idle_frames = 0;
		}
	}
	glow_used = blur_used = dof_used = back_color_used = false;
}

// Allocate shared buffers
void RenderSceneBuffersRD::allocate_blur_textures() {
	blur_used = true;
	if (has_texture(RB_SCOPE_BUFFERS, RB_TEX_BLUR_0)) {
		// already allocated...
		return;
	}

	Size2i blur_size = internal_size;
	if (RSE::scaling_3d_mode_type(scaling_3d_mode) == RSE::VIEWPORT_SCALING_3D_TYPE_TEMPORAL) {
		// The blur texture should be as big as the target size when using an upscaler.
		blur_size = target_size;
	}

	uint32_t mipmaps_required = Image::get_image_required_mipmaps(blur_size.x, blur_size.y, Image::FORMAT_RGBAH);
	uint32_t blur0_mipmaps = MAX(1u, mipmaps_required);
	uint32_t blur1_mipmaps = MAX(1u, blur0_mipmaps - 1u);
	Size2i blur1_size = Size2i(MAX(1, blur_size.x >> 1), MAX(1, blur_size.y >> 1));

	uint32_t usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_CAN_COPY_TO_BIT;
	if (can_be_storage) {
		usage_bits += RD::TEXTURE_USAGE_STORAGE_BIT;
	} else {
		usage_bits += RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT;
	}

	create_texture(RB_SCOPE_BUFFERS, RB_TEX_BLUR_0, get_base_data_format(), usage_bits, RD::TEXTURE_SAMPLES_1, blur_size, view_count, blur0_mipmaps);
	create_texture(RB_SCOPE_BUFFERS, RB_TEX_BLUR_1, get_base_data_format(), usage_bits, RD::TEXTURE_SAMPLES_1, blur1_size, view_count, blur1_mipmaps);
}

// Data buffers

bool RenderSceneBuffersRD::has_custom_data(const StringName &p_name) {
	return data_buffers.has(p_name);
}

void RenderSceneBuffersRD::set_custom_data(const StringName &p_name, Ref<RenderBufferCustomDataRD> p_data) {
	if (p_data.is_valid()) {
		data_buffers[p_name] = p_data;
	} else if (has_custom_data(p_name)) {
		data_buffers.erase(p_name);
	}
}

Ref<RenderBufferCustomDataRD> RenderSceneBuffersRD::get_custom_data(const StringName &p_name) const {
	ERR_FAIL_COND_V(!data_buffers.has(p_name), Ref<RenderBufferCustomDataRD>());

	Ref<RenderBufferCustomDataRD> ret = data_buffers[p_name];

	return ret;
}

// Depth texture

bool RenderSceneBuffersRD::has_depth_texture() {
	if (render_target.is_null()) {
		// not applicable when there is no render target (likely this is for a reflection probe)
		return false;
	}

	RendererRD::TextureStorage *texture_storage = RendererRD::TextureStorage::get_singleton();
	RID depth = texture_storage->render_target_get_override_depth(render_target);
	if (depth.is_valid()) {
		return true;
	} else {
		return has_texture(RB_SCOPE_BUFFERS, RB_TEX_DEPTH);
	}
}

RID RenderSceneBuffersRD::get_depth_texture() {
	if (render_target.is_null()) {
		// not applicable when there is no render target (likely this is for a reflection probe)
		return RID();
	}

	RendererRD::TextureStorage *texture_storage = RendererRD::TextureStorage::get_singleton();
	RID depth = texture_storage->render_target_get_override_depth(render_target);
	if (depth.is_valid()) {
		return depth;
	} else {
		return get_texture(RB_SCOPE_BUFFERS, RB_TEX_DEPTH);
	}
}

RID RenderSceneBuffersRD::get_depth_texture(const uint32_t p_layer) {
	RendererRD::TextureStorage *texture_storage = RendererRD::TextureStorage::get_singleton();
	RID depth_slice = texture_storage->render_target_get_override_depth_slice(render_target, p_layer);
	if (depth_slice.is_valid()) {
		return depth_slice;
	} else {
		return get_texture_slice(RB_SCOPE_BUFFERS, RB_TEX_DEPTH, p_layer, 0);
	}
}

// Subsampled textures.

RID RenderSceneBuffersRD::get_color_subsampled() {
	const bool use_msaa = (msaa_3d != RSE::VIEWPORT_MSAA_DISABLED);

	RD::TextureFormat tf;
	tf.format = get_base_data_format();
	if (view_count > 1) {
		tf.texture_type = RD::TEXTURE_TYPE_2D_ARRAY;
	}
	tf.width = internal_size.x;
	tf.height = internal_size.y;
	tf.array_layers = view_count;
	tf.usage_bits = get_color_usage_bits(use_msaa, false, can_be_storage);
	tf.is_subsampled = true;

	return create_texture_from_format(RB_SCOPE_BUFFERS, RB_TEX_COLOR_SUBSAMPLED, tf);
}

RID RenderSceneBuffersRD::get_color_msaa_subsampled() {
	ERR_FAIL_COND_V(msaa_3d == RSE::VIEWPORT_MSAA_DISABLED, RID());

	RD::TextureFormat tf;
	tf.format = get_base_data_format();
	if (view_count > 1) {
		tf.texture_type = RD::TEXTURE_TYPE_2D_ARRAY;
	}
	tf.width = internal_size.x;
	tf.height = internal_size.y;
	tf.array_layers = view_count;
	tf.samples = msaa_to_samples(msaa_3d);
	tf.usage_bits = get_color_usage_bits(false, true, can_be_storage);
	tf.is_discardable = true;
	tf.is_subsampled = true;

	return create_texture_from_format(RB_SCOPE_BUFFERS, RB_TEX_COLOR_MSAA_SUBSAMPLED, tf);
}

RID RenderSceneBuffersRD::get_depth_subsampled() {
	const bool use_msaa = (msaa_3d != RSE::VIEWPORT_MSAA_DISABLED);

	RD::TextureFormat tf;
	tf.format = get_depth_format(use_msaa, false, can_be_storage);
	if (view_count > 1) {
		tf.texture_type = RD::TEXTURE_TYPE_2D_ARRAY;
	}
	tf.width = internal_size.x;
	tf.height = internal_size.y;
	tf.array_layers = view_count;
	tf.usage_bits = get_depth_usage_bits(use_msaa, false, can_be_storage);
	tf.is_subsampled = true;

	return create_texture_from_format(RB_SCOPE_BUFFERS, RB_TEX_DEPTH_SUBSAMPLED, tf);
}

RID RenderSceneBuffersRD::get_depth_msaa_subsampled() {
	ERR_FAIL_COND_V(msaa_3d == RSE::VIEWPORT_MSAA_DISABLED, RID());

	RD::TextureFormat tf;
	tf.format = get_depth_format(false, true, can_be_storage);
	if (view_count > 1) {
		tf.texture_type = RD::TEXTURE_TYPE_2D_ARRAY;
	}
	tf.width = internal_size.x;
	tf.height = internal_size.y;
	tf.array_layers = view_count;
	tf.samples = msaa_to_samples(msaa_3d);
#if defined(ANDROID_ENABLED)
	if (!can_be_storage && RD::get_singleton()->has_feature(RD::SUPPORTS_FRAMEBUFFER_DEPTH_RESOLVE)) {
		// Subsampled MSAA depth is only bound inside FB_CONFIG_RENDER_AND_POST_PASS
		// (never sampled by MobileFog or resolve_depth_raster), so LAZILY_ALLOCATED
		// TRANSIENT_BIT avoids physical DRAM backing while staying VUID-00963 clean.
		tf.usage_bits = RD::TEXTURE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | RD::TEXTURE_USAGE_TRANSIENT_BIT;
	} else
#endif
	{
		tf.usage_bits = get_depth_usage_bits(false, true, can_be_storage);
	}
	tf.is_discardable = true;
	tf.is_subsampled = true;

	return create_texture_from_format(RB_SCOPE_BUFFERS, RB_TEX_DEPTH_MSAA_SUBSAMPLED, tf);
}

// Upscaled texture.

void RenderSceneBuffersRD::ensure_upscaled() {
	if (!has_upscaled_texture()) {
		// Only set STORAGE_BIT when Forward+ or a compute/MetalFX temporal upscaler writes
		// RB_TEX_COLOR_UPSCALED via storage image; omitting STORAGE_BIT on ForwardMobile
		// preserves Mali AFBC and Adreno UBWC lossless framebuffer compression.
		const bool needs_storage = can_be_storage ||
				scaling_3d_mode == RSE::VIEWPORT_SCALING_3D_MODE_FSR2 ||
				scaling_3d_mode == RSE::VIEWPORT_SCALING_3D_MODE_METALFX_TEMPORAL;
		uint32_t usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_INPUT_ATTACHMENT_BIT;
		if (needs_storage) {
			usage_bits |= RD::TEXTURE_USAGE_STORAGE_BIT;
		}
		RD::DataFormat upscaled_fmt = get_base_data_format();
		if (!RD::get_singleton()->texture_is_format_supported_for_usage(upscaled_fmt, usage_bits)) {
			upscaled_fmt = RD::DATA_FORMAT_R16G16B16A16_SFLOAT;
		}
		create_texture(RB_SCOPE_BUFFERS, RB_TEX_COLOR_UPSCALED, upscaled_fmt, usage_bits, RD::TEXTURE_SAMPLES_1, target_size);
	}
}

void RenderSceneBuffersRD::set_flora_tile_vis_active(bool p_active, bool p_desktop_tile_compute) {
	if (flora_tile_vis_active == p_active && flora_desktop_tile_compute == p_desktop_tile_compute) {
		return;
	}
	const bool compute_changed = flora_desktop_tile_compute != p_desktop_tile_compute;
	flora_tile_vis_active = p_active;
	flora_desktop_tile_compute = p_desktop_tile_compute;
	clear_context(SNAME("flora_vis"));
	if (compute_changed && internal_size.x > 0 && internal_size.y > 0 && has_texture(RB_SCOPE_BUFFERS, RB_TEX_COLOR)) {
		if (has_texture(RB_SCOPE_BUFFERS, RB_TEX_VELOCITY)) {
			free_named_texture(named_textures[NTKey(RB_SCOPE_BUFFERS, RB_TEX_VELOCITY)]);
			named_textures.erase(NTKey(RB_SCOPE_BUFFERS, RB_TEX_VELOCITY));
		}
	}
}

void RenderSceneBuffersRD::set_flora_pass_callbacks(const Callable &p_shadow_cb, const Callable &p_subpass_vis_cb, const Callable &p_subpass_resolve_cb) {
	flora_shadow_cb = p_shadow_cb;
	flora_prepare_cb = Callable();
	flora_subpass_vis_cb = p_subpass_vis_cb;
	flora_subpass_resolve_cb = p_subpass_resolve_cb;
	flora_coverage_resolve_cb = Callable();
}

RID RenderSceneBuffersRD::ensure_flora_vis_texture() {
	if (has_texture(SNAME("flora_vis"), SNAME("vis_id"))) {
		return get_texture(SNAME("flora_vis"), SNAME("vis_id"));
	}
	uint32_t usage_bits = RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_INPUT_ATTACHMENT_BIT;
	const String driver_name = OS::get_singleton() ? OS::get_singleton()->get_current_rendering_driver_name() : String();
	const bool is_tbdr_subpass_driver = (driver_name == "vulkan" || driver_name == "metal");
	if (is_tbdr_subpass_driver && !flora_desktop_tile_compute) {
		if (RD::get_singleton()->texture_is_format_supported_for_usage(RD::DATA_FORMAT_R32_UINT, usage_bits | RD::TEXTURE_USAGE_TRANSIENT_BIT)) {
			usage_bits |= RD::TEXTURE_USAGE_TRANSIENT_BIT;
		} else {
			usage_bits |= RD::TEXTURE_USAGE_SAMPLING_BIT;
		}
	} else {
		usage_bits |= RD::TEXTURE_USAGE_SAMPLING_BIT;
	}
	return create_texture(SNAME("flora_vis"), SNAME("vis_id"), RD::DATA_FORMAT_R32_UINT, usage_bits, RD::TEXTURE_SAMPLES_1, Size2i(), 0, 1, true, !flora_desktop_tile_compute);
}

RID RenderSceneBuffersRD::get_flora_vis_texture() const {
	if (!has_texture(SNAME("flora_vis"), SNAME("vis_id"))) {
		return RID();
	}
	return get_texture(SNAME("flora_vis"), SNAME("vis_id"));
}

RID RenderSceneBuffersRD::get_flora_vis_layer(uint32_t p_layer) {
	if (!has_texture(SNAME("flora_vis"), SNAME("vis_id"))) {
		return RID();
	}
	return get_texture_slice(SNAME("flora_vis"), SNAME("vis_id"), p_layer, 0);
}

RID RenderSceneBuffersRD::get_directional_shadow_texture() const {
	RendererRD::LightStorage *light_storage = RendererRD::LightStorage::get_singleton();
	return light_storage ? light_storage->directional_shadow_export_texture() : RID();
}

// Velocity texture.

void RenderSceneBuffersRD::ensure_velocity() {
	if (!has_texture(RB_SCOPE_BUFFERS, RB_TEX_VELOCITY)) {
		const bool msaa = msaa_3d != RSE::VIEWPORT_MSAA_DISABLED;
		const bool need_storage = can_be_storage || flora_desktop_tile_compute;
		create_texture(RB_SCOPE_BUFFERS, RB_TEX_VELOCITY, get_velocity_format(), get_velocity_usage_bits(msaa, false, need_storage));

		if (msaa) {
			create_texture(RB_SCOPE_BUFFERS, RB_TEX_VELOCITY_MSAA, get_velocity_format(), get_velocity_usage_bits(false, msaa, need_storage), texture_samples, Size2i(), 0, 1, true, true);
		}
	}
}

bool RenderSceneBuffersRD::uses_multisample_motion() const {
	// Without hardware depth resolve the single-sample copy is R32F, not a depth attachment.
	return postfx.motion_blur && msaa_3d != RSE::VIEWPORT_MSAA_DISABLED &&
			!RD::get_singleton()->has_feature(RD::SUPPORTS_FRAMEBUFFER_DEPTH_RESOLVE) &&
			RendererRD::TextureStorage::get_singleton()->render_target_get_override_velocity(render_target).is_null();
}

bool RenderSceneBuffersRD::has_velocity_buffer(bool p_has_msaa) {
	if (p_has_msaa) {
		return has_texture(RB_SCOPE_BUFFERS, RB_TEX_VELOCITY_MSAA);
	} else {
		RendererRD::TextureStorage *texture_storage = RendererRD::TextureStorage::get_singleton();
		RID velocity = texture_storage->render_target_get_override_velocity(render_target);
		if (velocity.is_valid()) {
			return true;
		} else {
			return has_texture(RB_SCOPE_BUFFERS, RB_TEX_VELOCITY);
		}
	}
}

RID RenderSceneBuffersRD::get_velocity_buffer(bool p_get_msaa) {
	if (p_get_msaa) {
		if (!has_texture(RB_SCOPE_BUFFERS, RB_TEX_VELOCITY_MSAA)) {
			return RID();
		} else {
			return get_texture(RB_SCOPE_BUFFERS, RB_TEX_VELOCITY_MSAA);
		}
	} else {
		RendererRD::TextureStorage *texture_storage = RendererRD::TextureStorage::get_singleton();
		RID velocity = texture_storage->render_target_get_override_velocity(render_target);
		if (velocity.is_valid()) {
			return velocity;
		} else if (!has_texture(RB_SCOPE_BUFFERS, RB_TEX_VELOCITY)) {
			return RID();
		} else {
			return get_texture(RB_SCOPE_BUFFERS, RB_TEX_VELOCITY);
		}
	}
}

RID RenderSceneBuffersRD::get_velocity_buffer(bool p_get_msaa, uint32_t p_layer) {
	if (p_get_msaa) {
		return get_texture_slice(RB_SCOPE_BUFFERS, RB_TEX_VELOCITY_MSAA, p_layer, 0);
	} else {
		RendererRD::TextureStorage *texture_storage = RendererRD::TextureStorage::get_singleton();
		RID velocity_slice = texture_storage->render_target_get_override_velocity_slice(render_target, p_layer);
		if (velocity_slice.is_valid()) {
			return velocity_slice;
		} else {
			return get_texture_slice(RB_SCOPE_BUFFERS, RB_TEX_VELOCITY, p_layer, 0);
		}
	}
}

RID RenderSceneBuffersRD::get_velocity_depth_buffer() {
	RendererRD::TextureStorage *texture_storage = RendererRD::TextureStorage::get_singleton();
	RID velocity_depth = texture_storage->render_target_get_override_velocity_depth(render_target);
	return velocity_depth;
}

uint32_t RenderSceneBuffersRD::get_color_usage_bits(bool p_resolve, bool p_msaa, bool p_storage) {
	DEV_ASSERT((!p_resolve && !p_msaa) || (p_resolve != p_msaa));

	if (p_msaa) {
#if defined(ANDROID_ENABLED) || defined(IOS_ENABLED)
		if (!p_storage) {
			// On ForwardMobile, MSAA color is resolved in-pass via resolve_attachments and never
			// sampled or copied via texture_resolve_multisample. On Vulkan (Android), LAZILY_ALLOCATED
			// TRANSIENT_BIT avoids physical DRAM on single-pass frames while lazily backing pages if a
			// split pass requires STORE+LOAD. On Metal (iOS), omit TRANSIENT_BIT so split opaque->alpha
			// or MobileFog passes never hit StorageModeMemoryless LoadActionDontCare (is_discardable=true
			// already elides writeback on single-pass frames).
#if defined(ANDROID_ENABLED)
			return RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_INPUT_ATTACHMENT_BIT | RD::TEXTURE_USAGE_TRANSIENT_BIT;
#else
			return RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_INPUT_ATTACHMENT_BIT;
#endif
		}
#endif
		return RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_INPUT_ATTACHMENT_BIT | RD::TEXTURE_USAGE_CAN_COPY_FROM_BIT;
	}

	uint32_t usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_INPUT_ATTACHMENT_BIT;
	if (p_resolve) {
		usage_bits |= RD::TEXTURE_USAGE_CAN_COPY_TO_BIT | (p_storage ? RD::TEXTURE_USAGE_STORAGE_BIT : 0);
	} else {
		// Single-sample opaque color can be copied directly for water refraction.
		usage_bits |= RD::TEXTURE_USAGE_CAN_COPY_FROM_BIT | (p_storage ? RD::TEXTURE_USAGE_STORAGE_BIT : 0);
	}

	return usage_bits;
}

RD::DataFormat RenderSceneBuffersRD::get_depth_format(bool p_resolve, bool p_msaa, bool p_storage) {
	if (p_resolve && (p_storage || !RenderingDevice::get_singleton()->has_feature(RD::SUPPORTS_FRAMEBUFFER_DEPTH_RESOLVE))) {
		// Use R32 for resolve on Forward+ (p_storage == true), or if we don't support depth resolve.
		return RD::DATA_FORMAT_R32_SFLOAT;
	} else {
		const uint32_t usage = get_depth_usage_bits(p_resolve, p_msaa, p_storage);
		// Match the R32F G-buffer history in both render buffers and precompiled framebuffer formats.
		const bool prefer_float = p_storage || (usage & RD::TEXTURE_USAGE_INPUT_ATTACHMENT_BIT);
		const RenderingDeviceCommons::DataFormat preferred_formats[2] = {
			prefer_float ? RD::DATA_FORMAT_D32_SFLOAT_S8_UINT : RD::DATA_FORMAT_D24_UNORM_S8_UINT,
			prefer_float ? RD::DATA_FORMAT_D24_UNORM_S8_UINT : RD::DATA_FORMAT_D32_SFLOAT_S8_UINT
		};

		return RD::get_singleton()->texture_is_format_supported_for_usage(preferred_formats[0], usage) ? preferred_formats[0] : preferred_formats[1];
	}
}

RSE::ViewportMSAA RenderSceneBuffersRD::get_nearest_supported_msaa(RSE::ViewportMSAA p_msaa, RD::DataFormat p_format, uint32_t p_usage_bits) {
	if (p_msaa == RSE::VIEWPORT_MSAA_DISABLED) {
		return p_msaa;
	}

	RD::TextureFormat tf;
	tf.format = p_format;
	tf.usage_bits = p_usage_bits;
	tf.samples = msaa_to_samples(p_msaa);
	RD *rd = RD::get_singleton();
	RD::TextureSamples samples = rd->texture_get_nearest_supported_samples(tf);
	if (samples != tf.samples) {
		// On Mali-G615 MC6, falling back to single-sample depth loses the
		// Vulkan queue in dense foliage. Leave explicit 1x and 2D targets alone.
		if (tf.samples == RD::TEXTURE_SAMPLES_2 && samples == RD::TEXTURE_SAMPLES_1 &&
				(p_usage_bits & RD::TEXTURE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) &&
				rd->get_device_api_name() == "Vulkan" && rd->get_device_name() == "Mali-G615 MC6") {
			RD::TextureFormat candidate = tf;
			candidate.samples = RD::TEXTURE_SAMPLES_4;
			if (rd->texture_get_nearest_supported_samples(candidate) == candidate.samples) {
				samples = candidate.samples;
			}
		}
		WARN_PRINT_ONCE(vformat("MSAA %dx unsupported on %s. Using %dx.", 1 << tf.samples, rd->get_device_name(), 1 << samples));
	}
	return samples_to_msaa(samples);
}

RSE::ViewportMSAA RenderSceneBuffersRD::get_nearest_supported_msaa_3d(RSE::ViewportMSAA p_msaa, bool p_storage) {
	return get_nearest_supported_msaa(p_msaa, get_depth_format(false, true, p_storage), get_depth_usage_bits(false, true, p_storage));
}

uint32_t RenderSceneBuffersRD::get_depth_usage_bits(bool p_resolve, bool p_msaa, bool p_storage) {
	DEV_ASSERT((!p_resolve && !p_msaa) || (p_resolve != p_msaa));

	uint32_t usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT;
	if (p_msaa) {
		// Note: RB_TEX_DEPTH_MSAA intentionally keeps SAMPLING_BIT (omitting TRANSIENT_BIT)
		// because MobileFog::composite() samples get_depth_msaa() via sampler2DMS (and
		// CompositorEffects can query get_depth_texture(true)); VUID-VkImageCreateInfo-usage-00963
		// forbids combining TRANSIENT_ATTACHMENT_BIT with SAMPLED_BIT. is_discardable=true on
		// RB_TEX_DEPTH_MSAA already elides DRAM writeback via storeOp=DONT_CARE when unread.
		usage_bits |= RD::TEXTURE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | RD::TEXTURE_USAGE_CAN_COPY_FROM_BIT;
	} else if (p_resolve) {
		usage_bits |= RD::TEXTURE_USAGE_CAN_COPY_TO_BIT;
		if (p_storage) {
			usage_bits |= RD::TEXTURE_USAGE_STORAGE_BIT;
		} else if (RenderingDevice::get_singleton()->has_feature(RD::SUPPORTS_FRAMEBUFFER_DEPTH_RESOLVE)) {
			// We're able to resolve depth in (sub)passes and we make use of this in our mobile renderer.
			usage_bits |= RD::TEXTURE_USAGE_DEPTH_RESOLVE_ATTACHMENT_BIT;
		}
	} else {
		usage_bits |= RD::TEXTURE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
		if (!p_storage && RD::get_singleton()->has_feature(RD::SUPPORTS_DEPTH_INPUT_ATTACHMENT)) {
			usage_bits |= RD::TEXTURE_USAGE_INPUT_ATTACHMENT_BIT;
		}
	}

	return usage_bits;
}

RD::DataFormat RenderSceneBuffersRD::get_velocity_format() {
	return RD::DATA_FORMAT_R16G16_SFLOAT;
}

uint32_t RenderSceneBuffersRD::get_velocity_usage_bits(bool p_resolve, bool p_msaa, bool p_storage) {
	return get_color_usage_bits(p_resolve, p_msaa, p_storage);
}

RD::DataFormat RenderSceneBuffersRD::get_vrs_format() {
	return RD::get_singleton()->vrs_get_format();
}

uint32_t RenderSceneBuffersRD::get_vrs_usage_bits() {
	return RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_VRS_ATTACHMENT_BIT;
}

float RenderSceneBuffersRD::get_luminance_multiplier() const {
	// Only scale by 2.0 when rendering into [0..1] UNORM RGB10A2 buffers.
	// Packed float HDR (B10G11R11_UFLOAT_PACK32) and RGBA16F operate directly in 1.0x linear HDR.
	return (force_hdr || can_be_storage || base_data_format != RD::DATA_FORMAT_A2B10G10R10_UNORM_PACK32) ? 1.0 : 2.0;
}
