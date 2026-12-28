/**************************************************************************/
/*  render_scene_buffers_rd.h                                             */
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

#pragma once

#include "core/templates/hash_map.h"
#include "servers/rendering/renderer_rd/effects/vrs.h"
#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/render_buffer_custom_data_rd.h"
#include "servers/rendering/rendering_device.h"
#include "servers/rendering/storage/render_scene_buffers.h"

#ifdef METAL_ENABLED
#include "servers/rendering/renderer_rd/effects/metal_fx.h"
#endif

#define RB_SCOPE_BUFFERS SNAME("render_buffers")
#define RB_SCOPE_GLOW SNAME("raster_glow")
#define RB_TEX_GLOW_DOWN SNAME("down")
#define RB_TEX_GLOW_UP SNAME("up")
#define RB_SCOPE_VRS SNAME("VRS")

#define RB_TEXTURE SNAME("texture")
#define RB_TEX_COLOR SNAME("color")
#define RB_TEX_COLOR_MSAA SNAME("color_msaa")
#define RB_TEX_COLOR_UPSCALED SNAME("color_upscaled")
#define RB_TEX_COLOR_SUBSAMPLED SNAME("color_subsampled")
#define RB_TEX_COLOR_MSAA_SUBSAMPLED SNAME("color_msaa_subsampled")
#define RB_TEX_DEPTH SNAME("depth")
#define RB_TEX_DEPTH_MSAA SNAME("depth_msaa")
#define RB_TEX_DEPTH_SUBSAMPLED SNAME("depth_subsampled")
#define RB_TEX_DEPTH_MSAA_SUBSAMPLED SNAME("depth_msaa_subsampled")
#define RB_TEX_VELOCITY SNAME("velocity")
#define RB_TEX_VELOCITY_MSAA SNAME("velocity_msaa")

#define RB_TEX_BLUR_0 SNAME("blur_0")
#define RB_TEX_BLUR_1 SNAME("blur_1")

#define RB_TEX_BACK_COLOR SNAME("back_color")
#define RB_TEX_BACK_DEPTH SNAME("back_depth")

class RenderSceneBuffersRD : public RenderSceneBuffers {
	GDCLASS(RenderSceneBuffersRD, RenderSceneBuffers);

private:
	bool can_be_storage = true;
	bool glow_used = false;
	bool blur_used = false;
	bool dof_used = false;
	bool back_color_used = false;
	bool back_depth_used = false;
	uint32_t back_depth_idle_frames = 0;
	bool separate_translucency_active = false;
	Rect2i sep_trans_rect;
	bool taau_history_direct = false;
	bool velocity_static_cleared = false;
	bool reactive_mask_empty = false;

public:
	enum TransientGroup {
		TRANSIENT_GROUP_DOF = 0,
		TRANSIENT_GROUP_TAAU = 1,
		TRANSIENT_GROUP_POST_OPTICS = 2,
		TRANSIENT_GROUP_GI = 3,
		TRANSIENT_GROUP_COUNT = 4,
	};

private:
	struct TransientAlloc {
		RID texture;
		uint64_t offset = 0;
		uint64_t size = 0;
	};
	RID transient_alias_pool;
	uint64_t transient_pool_capacity = 0;
	uint32_t transient_pool_mem_bits = 0;
	Vector<TransientAlloc> transient_group_allocs[TRANSIENT_GROUP_COUNT];
	Vector<RID> transient_group_textures[TRANSIENT_GROUP_COUNT];
	int active_transient_group = -1;
	bool transient_barrier_pending = false;
	void free_buffer(const StringName &p_name);
	ViewportPostFX postfx;
	bool force_hdr = false;
	uint32_t max_cluster_elements = 512;
	RD::DataFormat preferred_data_format = RD::DATA_FORMAT_MAX;
	RD::DataFormat base_data_format = RD::DATA_FORMAT_R16G16B16A16_SFLOAT;
	RendererRD::VRS *vrs = nullptr;
	uint64_t auto_exposure_version = 1;
	RSE::ViewportVRSMode vrs_mode = RSE::VIEWPORT_VRS_DISABLED;
	StringName taau_output;
	RID atmosphere_terrain;
	Vector4 atmosphere_terrain_rect;
	Vector2 atmosphere_height_range;
	bool flora_tile_vis_active = false;
	bool flora_desktop_tile_compute = false;
	bool flora_has_translucent = true;
	Callable flora_shadow_cb;
	Callable flora_air_cb;
	Callable flora_prepare_cb;
	Callable flora_subpass_vis_cb;
	Callable flora_subpass_resolve_cb;
	Callable flora_coverage_resolve_cb;

	// Our render target represents our final destination that we display on screen.
	RID render_target;
	Size2i target_size = Size2i(0, 0);
	uint32_t view_count = 1;

	// The internal size of the textures we render 3D to in case we render at a lower resolution and upscale.
	// When DRS is active, internal_size is the fixed maximum allocation while effective_internal_size scales per-frame with zero reallocation.
	Size2i internal_size = Size2i(0, 0);
	Size2i effective_internal_size = Size2i(0, 0);
	Size2i prev_effective_internal_size = Size2i(0, 0);
	float last_sampler_mipmap_bias = 999.0f;
	bool last_sampler_upscaling = false;
	RSE::ViewportScaling3DMode scaling_3d_mode = RSE::VIEWPORT_SCALING_3D_MODE_OFF;
	float fsr_sharpness = 0.2f;
	float texture_mipmap_bias = 0.0f;
	RSE::ViewportAnisotropicFiltering anisotropic_filtering_level = RSE::VIEWPORT_ANISOTROPY_4X;

#ifdef METAL_ENABLED
	RendererRD::MFXSpatialContext *mfx_spatial_context = nullptr;
#endif

	// Aliasing settings
	RSE::ViewportMSAA msaa_3d = RSE::VIEWPORT_MSAA_DISABLED;
	RSE::ViewportScreenSpaceAA screen_space_aa = RSE::VIEWPORT_SCREEN_SPACE_AA_DISABLED;
	bool use_taa = false;
	bool use_debanding = false;
	RD::TextureSamples texture_samples = RD::TEXTURE_SAMPLES_1;

	// Named Textures

	struct NTKey {
		StringName context;
		StringName buffer_name;

		bool operator==(const NTKey &p_val) const {
			return (context == p_val.context) && (buffer_name == p_val.buffer_name);
		}

		static uint32_t hash(const NTKey &p_val) {
			uint32_t h = p_val.context.hash();
			h = hash_murmur3_one_32(p_val.buffer_name.hash(), h);
			return hash_fmix32(h);
		}

		NTKey() {}
		NTKey(const StringName &p_context, const StringName &p_texture_name) {
			context = p_context;
			buffer_name = p_texture_name;
		}
	};

	struct NTSliceKey {
		uint32_t layer;
		uint32_t layers;
		uint32_t mipmap;
		uint32_t mipmaps;
		RD::TextureView texture_view;

		bool operator==(const NTSliceKey &p_val) const {
			return (layer == p_val.layer) && (layers == p_val.layers) && (mipmap == p_val.mipmap) && (mipmaps == p_val.mipmaps) && (texture_view == p_val.texture_view);
		}

		static uint32_t hash(const NTSliceKey &p_val) {
			uint32_t h = hash_murmur3_one_32(p_val.layer);
			h = hash_murmur3_one_32(p_val.layers, h);
			h = hash_murmur3_one_32(p_val.mipmap, h);
			h = hash_murmur3_one_32(p_val.mipmaps, h);
			h = hash_murmur3_one_32(p_val.texture_view.format_override, h);
			h = hash_murmur3_one_32(p_val.texture_view.swizzle_r, h);
			h = hash_murmur3_one_32(p_val.texture_view.swizzle_g, h);
			h = hash_murmur3_one_32(p_val.texture_view.swizzle_b, h);
			h = hash_murmur3_one_32(p_val.texture_view.swizzle_a, h);
			return hash_fmix32(h);
		}

		NTSliceKey() {}
		NTSliceKey(uint32_t p_layer, uint32_t p_layers, uint32_t p_mipmap, uint32_t p_mipmaps, RD::TextureView p_texture_view) {
			layer = p_layer;
			layers = p_layers;
			mipmap = p_mipmap;
			mipmaps = p_mipmaps;
			texture_view = p_texture_view;
		}
	};

	struct NamedTexture {
		// Cache the data used to create our texture
		RD::TextureFormat format;
		bool is_unique; // If marked as unique, we return it into our pool
		int transient_group = -1; // -1 = persistent, 0..TRANSIENT_GROUP_COUNT-1 = aliased transient group

		// Our texture objects, slices are lazy (i.e. only created when requested).
		RID texture;
		mutable HashMap<NTSliceKey, RID, NTSliceKey> slices;
		Vector<Size2i> sizes;
	};

	mutable HashMap<NTKey, NamedTexture, NTKey> named_textures;
	void update_sizes(NamedTexture &p_named_texture);
	void free_named_texture(NamedTexture &p_named_texture);

	// Data buffers
	mutable HashMap<StringName, Ref<RenderBufferCustomDataRD>> data_buffers;

	// Samplers.
	RendererRD::MaterialStorage::Samplers samplers;

	void update_samplers(bool p_force = true);

protected:
	static void _bind_methods();

public:
	bool composite_mobile_ao(RID p_ao, RID p_guide, int p_algorithm, int p_view, float p_radius, float p_intensity, float p_max_distance);
	RenderSceneBuffersRD();
	virtual ~RenderSceneBuffersRD();

	// info from our renderer
	void set_can_be_storage(const bool p_can_be_storage) { can_be_storage = p_can_be_storage; }
	bool get_can_be_storage() const { return can_be_storage; }
	void set_max_cluster_elements(const uint32_t p_max_elements) { max_cluster_elements = p_max_elements; }
	uint32_t get_max_cluster_elements() { return max_cluster_elements; }
	void set_preferred_data_format(const RD::DataFormat p_preferred_data_format) {
		preferred_data_format = p_preferred_data_format;
		base_data_format = force_hdr ? RD::DATA_FORMAT_R16G16B16A16_SFLOAT : preferred_data_format;
	}
	RD::DataFormat get_preferred_data_format() const { return preferred_data_format; }
	bool uses_mobile_temporal_upscaler() const {
		return scaling_3d_mode == RSE::VIEWPORT_SCALING_3D_MODE_TAAU || scaling_3d_mode == RSE::VIEWPORT_SCALING_3D_MODE_METALFX_TEMPORAL;
	}
	const ViewportPostFX &get_postfx() const { return postfx; }
	RD::DataFormat get_base_data_format() const { return base_data_format; }
	float get_luminance_multiplier() const;
	void set_vrs(RendererRD::VRS *p_vrs) { vrs = p_vrs; }
	RSE::ViewportVRSMode get_vrs_mode() { return vrs_mode; }

	void cleanup();
	virtual void configure(const RenderSceneBuffersConfiguration *p_config) override;
	void configure_for_reflections(const Size2i p_reflection_size);
	virtual void set_fsr_sharpness(float p_fsr_sharpness) override;
	virtual void set_texture_mipmap_bias(float p_texture_mipmap_bias) override;
	virtual void set_anisotropic_filtering_level(RSE::ViewportAnisotropicFiltering p_anisotropic_filtering_level) override;
	virtual void set_use_debanding(bool p_use_debanding) override;
	virtual void set_effective_internal_size(const Size2i &p_size) override;
	virtual Size2i get_effective_internal_size() const override {
		return (effective_internal_size.x > 0 && effective_internal_size.y > 0) ? effective_internal_size : internal_size;
	}
	_FORCE_INLINE_ Size2i get_prev_effective_internal_size() const {
		return (prev_effective_internal_size.x > 0 && prev_effective_internal_size.y > 0) ? prev_effective_internal_size : get_effective_internal_size();
	}
	_FORCE_INLINE_ Vector2 get_dynamic_uv_scale() const {
		const Size2i eff = get_effective_internal_size();
		return Vector2(float(eff.x) / float(MAX(internal_size.x, 1)), float(eff.y) / float(MAX(internal_size.y, 1)));
	}
	_FORCE_INLINE_ Vector2 get_prev_dynamic_uv_scale() const {
		const Size2i eff = get_prev_effective_internal_size();
		return Vector2(float(eff.x) / float(MAX(internal_size.x, 1)), float(eff.y) / float(MAX(internal_size.y, 1)));
	}
	_FORCE_INLINE_ bool is_dynamic_resolution_active() const {
		const Size2i eff = get_effective_internal_size();
		return eff.x > 0 && eff.y > 0 && eff != internal_size;
	}

#ifdef METAL_ENABLED
	void ensure_mfx(RendererRD::MFXSpatialEffect *p_effect, RID p_destination);
	_FORCE_INLINE_ RendererRD::MFXSpatialContext *get_mfx_spatial_context() const { return mfx_spatial_context; }
#endif

	// Named Textures

	bool has_texture(const StringName &p_context, const StringName &p_texture_name) const;
	RID create_texture(const StringName &p_context, const StringName &p_texture_name, const RD::DataFormat p_data_format, const uint32_t p_usage_bits, const RD::TextureSamples p_texture_samples = RD::TEXTURE_SAMPLES_1, const Size2i p_size = Size2i(0, 0), const uint32_t p_layers = 0, const uint32_t p_mipmaps = 1, bool p_unique = true, bool p_discardable = false);
	RID create_transient_texture(const StringName &p_context, const StringName &p_texture_name, TransientGroup p_group, const RD::DataFormat p_data_format, const uint32_t p_usage_bits, const RD::TextureSamples p_texture_samples = RD::TEXTURE_SAMPLES_1, const Size2i p_size = Size2i(0, 0), const uint32_t p_layers = 0, const uint32_t p_mipmaps = 1, bool p_unique = true);
	void begin_transient_group(TransientGroup p_group);
	void end_transient_frame();
	RID create_texture_from_format(const StringName &p_context, const StringName &p_texture_name, const RD::TextureFormat &p_texture_format, RD::TextureView p_view = RD::TextureView(), bool p_unique = true);
	RID create_texture_view(const StringName &p_context, const StringName &p_texture_name, const StringName &p_view_name, RD::TextureView p_view = RD::TextureView());
	RID get_texture(const StringName &p_context, const StringName &p_texture_name) const;
	const RD::TextureFormat get_texture_format(const StringName &p_context, const StringName &p_texture_name) const;
	RID get_texture_slice(const StringName &p_context, const StringName &p_texture_name, const uint32_t p_layer, const uint32_t p_mipmap, const uint32_t p_layers = 1, const uint32_t p_mipmaps = 1);
	RID get_texture_slice_view(const StringName &p_context, const StringName &p_texture_name, const uint32_t p_layer, const uint32_t p_mipmap, const uint32_t p_layers = 1, const uint32_t p_mipmaps = 1, RD::TextureView p_view = RD::TextureView());
	Size2i get_texture_slice_size(const StringName &p_context, const StringName &p_texture_name, const uint32_t p_mipmap);

	void swap_named_textures(const StringName &p_context_a, const StringName &p_name_a, const StringName &p_context_b, const StringName &p_name_b);
	void clear_context(const StringName &p_context);
	void clear_texture(const StringName &p_context, const StringName &p_texture_name);

	// Allocate shared buffers
	void allocate_blur_textures();
	int allocate_glow_textures(Size2i p_source_size, int p_levels, bool p_physical);
	void mark_back_color_used() { back_color_used = true; }
	void mark_back_depth_used() {
		back_depth_used = true;
		back_depth_idle_frames = 0;
	}
	void release_unused_raster_buffers();
	void mark_dof_used() { dof_used = true; }
	void set_separate_translucency_active(bool p_active) {
		separate_translucency_active = p_active;
		if (!p_active) {
			sep_trans_rect = Rect2i(Point2i(), internal_size);
		}
	}
	void set_sep_trans_rect(const Rect2i &p_rect) { sep_trans_rect = p_rect; }
	const Rect2i &get_sep_trans_rect() const { return sep_trans_rect; }
	bool has_separate_translucency() const { return separate_translucency_active; }
	RID get_dof_coc(uint32_t p_eye) {
		if (dof_used && has_texture(SNAME("bokeh_dof"), SNAME("full_coc"))) {
			return get_texture_slice(SNAME("bokeh_dof"), SNAME("full_coc"), p_eye, 0);
		}
		return RID();
	}
	RID get_dof_coc_texture() const {
		if (dof_used && has_texture(SNAME("bokeh_dof"), SNAME("full_coc"))) {
			return get_texture(SNAME("bokeh_dof"), SNAME("full_coc"));
		}
		return RID();
	}

	// Custom data
	bool has_custom_data(const StringName &p_name);
	void set_custom_data(const StringName &p_name, Ref<RenderBufferCustomDataRD> p_data);
	Ref<RenderBufferCustomDataRD> get_custom_data(const StringName &p_name) const;

	// Getters

	_FORCE_INLINE_ RID get_render_target() const { return render_target; }
	_FORCE_INLINE_ uint32_t get_view_count() const { return view_count; }
	_FORCE_INLINE_ Size2i get_internal_size() const { return internal_size; }
	_FORCE_INLINE_ Size2i get_target_size() const { return target_size; }
	_FORCE_INLINE_ RSE::ViewportScaling3DMode get_scaling_3d_mode() const { return scaling_3d_mode; }
	_FORCE_INLINE_ float get_fsr_sharpness() const { return fsr_sharpness; }
	_FORCE_INLINE_ RSE::ViewportMSAA get_msaa_3d() const { return msaa_3d; }
	_FORCE_INLINE_ RD::TextureSamples get_texture_samples() const { return texture_samples; }
	_FORCE_INLINE_ RSE::ViewportScreenSpaceAA get_screen_space_aa() const { return screen_space_aa; }
	_FORCE_INLINE_ bool get_use_taa() const { return use_taa; }
	_FORCE_INLINE_ bool get_use_debanding() const { return use_debanding; }

	uint64_t get_auto_exposure_version() const { return auto_exposure_version; }
	void set_auto_exposure_version(const uint64_t p_auto_exposure_version) { auto_exposure_version = p_auto_exposure_version; }

	// For our internal textures we provide some easy access methods.

	_FORCE_INLINE_ bool has_internal_texture() const {
		return has_texture(RB_SCOPE_BUFFERS, RB_TEX_COLOR);
	}
	_FORCE_INLINE_ RID get_internal_texture() const {
		return get_texture(RB_SCOPE_BUFFERS, RB_TEX_COLOR);
	}
	_FORCE_INLINE_ RID get_internal_texture(const uint32_t p_layer) {
		return get_texture_slice(RB_SCOPE_BUFFERS, RB_TEX_COLOR, p_layer, 0);
	}
	_FORCE_INLINE_ RID get_internal_texture_reactive(const uint32_t p_layer) {
		RD::TextureView alpha_only_view;
		const RD::TextureSwizzle swz = (base_data_format == RD::DATA_FORMAT_B10G11R11_UFLOAT_PACK32) ? RD::TEXTURE_SWIZZLE_ZERO : RD::TEXTURE_SWIZZLE_A;
		alpha_only_view.swizzle_r = swz;
		alpha_only_view.swizzle_g = swz;
		alpha_only_view.swizzle_b = swz;
		alpha_only_view.swizzle_a = swz;
		return get_texture_slice_view(RB_SCOPE_BUFFERS, RB_TEX_COLOR, p_layer, 0, 1, 1, alpha_only_view);
	}
	_FORCE_INLINE_ RID get_color_msaa() const {
		return get_texture(RB_SCOPE_BUFFERS, RB_TEX_COLOR_MSAA);
	}
	_FORCE_INLINE_ RID get_color_msaa(uint32_t p_layer) {
		return get_texture_slice(RB_SCOPE_BUFFERS, RB_TEX_COLOR_MSAA, p_layer, 0);
	}

	bool has_depth_texture();
	RID get_depth_texture();
	RID get_depth_texture(const uint32_t p_layer);

	RID get_depth_msaa() const {
		return get_texture(RB_SCOPE_BUFFERS, RB_TEX_DEPTH_MSAA);
	}
	RID get_depth_msaa(uint32_t p_layer) {
		return get_texture_slice(RB_SCOPE_BUFFERS, RB_TEX_DEPTH_MSAA, p_layer, 0);
	}

	RID get_color_subsampled();
	RID get_color_msaa_subsampled();
	RID get_depth_subsampled();
	RID get_depth_msaa_subsampled();

	// back buffer (color)
	bool can_reuse_blur_for_screen() const {
		// Screen readers sample at the internal resolution. Temporal blur scratch can be larger.
		return internal_size == target_size || (!has_upscaled_texture() && RSE::scaling_3d_mode_type(scaling_3d_mode) != RSE::VIEWPORT_SCALING_3D_TYPE_TEMPORAL);
	}
	RID get_back_buffer_texture() const {
		const StringName name = can_reuse_blur_for_screen() ? RB_TEX_BLUR_0 : RB_TEX_BACK_COLOR;
		return has_texture(RB_SCOPE_BUFFERS, name) ? get_texture(RB_SCOPE_BUFFERS, name) : RID();
	}

	// Upscaled & TAAU.
	void ensure_upscaled();

	_FORCE_INLINE_ bool has_upscaled_texture() const {
		return has_texture(RB_SCOPE_BUFFERS, RB_TEX_COLOR_UPSCALED);
	}
	_FORCE_INLINE_ RID get_upscaled_texture() const {
		return get_texture(RB_SCOPE_BUFFERS, RB_TEX_COLOR_UPSCALED);
	}
	_FORCE_INLINE_ RID get_upscaled_texture(const uint32_t p_layer) {
		return get_texture_slice(RB_SCOPE_BUFFERS, RB_TEX_COLOR_UPSCALED, p_layer, 0);
	}

	void set_taau_output(const StringName &p_name);
	bool has_taau_output() const { return !taau_output.is_empty() && has_texture(SNAME("taau"), taau_output); }
	RID get_taau_output_texture() const { return get_texture(SNAME("taau"), taau_output); }
	RID get_taau_output_texture(uint32_t p_layer) { return get_texture_slice(SNAME("taau"), taau_output, p_layer, 0); }
	void set_taau_history_direct(bool p_direct) { taau_history_direct = p_direct; }
	bool is_taau_history_direct() const { return taau_history_direct && has_taau_output(); }

	// FloraTileVis single-RenderPass multi-subpass visibility buffer API.
	void set_atmosphere_terrain(RID p_texture, const Vector4 &p_rect, const Vector2 &p_heights) {
		atmosphere_terrain = p_texture;
		atmosphere_terrain_rect = p_rect;
		atmosphere_height_range = p_heights;
	}
	RID get_atmosphere_terrain() const { return atmosphere_terrain; }
	const Vector4 &get_atmosphere_terrain_rect() const { return atmosphere_terrain_rect; }
	const Vector2 &get_atmosphere_height_range() const { return atmosphere_height_range; }
	void set_flora_tile_vis_active(bool p_active, bool p_desktop_tile_compute = false);
	_FORCE_INLINE_ bool is_flora_tile_vis_active() const { return flora_tile_vis_active; }
	_FORCE_INLINE_ bool is_flora_desktop_tile_compute() const { return flora_desktop_tile_compute; }
	void set_flora_has_translucent(bool p_has_translucent) { flora_has_translucent = p_has_translucent; }
	_FORCE_INLINE_ bool has_flora_translucent() const { return flora_has_translucent; }
	static String get_flora_air_shader_source();
	void set_flora_prepare_callback(const Callable &p_callback) { flora_prepare_cb = p_callback; }
	_FORCE_INLINE_ const Callable &get_flora_prepare_callback() const { return flora_prepare_cb; }
	void set_flora_air_callback(const Callable &p_callback) { flora_air_cb = p_callback; }
	const Callable &get_flora_air_callback() const { return flora_air_cb; }
	void set_flora_pass_callbacks(const Callable &p_shadow_cb, const Callable &p_subpass_vis_cb, const Callable &p_subpass_resolve_cb);
	_FORCE_INLINE_ const Callable &get_flora_shadow_callback() const { return flora_shadow_cb; }
	_FORCE_INLINE_ const Callable &get_flora_subpass_vis_callback() const { return flora_subpass_vis_cb; }
	_FORCE_INLINE_ const Callable &get_flora_subpass_resolve_callback() const { return flora_subpass_resolve_cb; }
	// Optional opaque resolve ABI. Its final color output clears the material flags
	// of samples that actually replace the scene color (after any shader discard).
	void set_flora_coverage_resolve_callback(const Callable &p_callback) { flora_coverage_resolve_cb = p_callback; }
	const Callable &get_flora_coverage_resolve_callback() const { return flora_coverage_resolve_cb; }
	RID ensure_flora_vis_texture();
	RID get_flora_vis_texture() const;
	RID get_flora_vis_layer(uint32_t p_layer);
	RID get_directional_shadow_texture() const;

	// Velocity, currently only used by TAA (Clustered) but we'll be using this in other places soon too.

	// Whole-attachment guarantees for this frame. Renderers must opt in after all writers.
	void set_velocity_static_cleared(bool p_cleared) { velocity_static_cleared = p_cleared; }
	bool is_velocity_static_cleared() const { return velocity_static_cleared; }
	void set_reactive_mask_empty(bool p_empty) { reactive_mask_empty = p_empty; }
	bool is_reactive_mask_empty() const { return reactive_mask_empty; }

	void ensure_velocity();
	bool uses_multisample_motion() const;
	bool has_velocity_buffer(bool p_has_msaa);
	RID get_velocity_buffer(bool p_get_msaa);
	RID get_velocity_buffer(bool p_get_msaa, uint32_t p_layer);

	RID get_velocity_depth_buffer();

	// Samplers adjusted with the mipmap bias that is best fit for the configuration of these render buffers.

	_FORCE_INLINE_ RendererRD::MaterialStorage::Samplers get_samplers() const {
		return samplers;
	}

	_FORCE_INLINE_ static RD::TextureSamples msaa_to_samples(RSE::ViewportMSAA p_msaa) {
		switch (p_msaa) {
			case RSE::VIEWPORT_MSAA_DISABLED:
				return RD::TEXTURE_SAMPLES_1;
			case RSE::VIEWPORT_MSAA_2X:
				return RD::TEXTURE_SAMPLES_2;
			case RSE::VIEWPORT_MSAA_4X:
				return RD::TEXTURE_SAMPLES_4;
			case RSE::VIEWPORT_MSAA_8X:
				return RD::TEXTURE_SAMPLES_8;
			default:
				DEV_ASSERT(false && "Unknown MSAA option.");
				return RD::TEXTURE_SAMPLES_1;
		}
	}

	_FORCE_INLINE_ static RSE::ViewportMSAA samples_to_msaa(RD::TextureSamples p_samples) {
		switch (p_samples) {
			case RD::TEXTURE_SAMPLES_1:
				return RSE::VIEWPORT_MSAA_DISABLED;
			case RD::TEXTURE_SAMPLES_2:
				return RSE::VIEWPORT_MSAA_2X;
			case RD::TEXTURE_SAMPLES_4:
				return RSE::VIEWPORT_MSAA_4X;
			case RD::TEXTURE_SAMPLES_8:
				return RSE::VIEWPORT_MSAA_8X;
			default:
				DEV_ASSERT(false && "Unknown sample count.");
				return RSE::VIEWPORT_MSAA_DISABLED;
		}
	}

	static uint32_t get_color_usage_bits(bool p_resolve, bool p_msaa, bool p_storage);
	static RD::DataFormat get_depth_format(bool p_resolve, bool p_msaa, bool p_storage);
	static RSE::ViewportMSAA get_nearest_supported_msaa(RSE::ViewportMSAA p_msaa, RD::DataFormat p_format, uint32_t p_usage_bits);
	static RSE::ViewportMSAA get_nearest_supported_msaa_3d(RSE::ViewportMSAA p_msaa, bool p_storage);
	static uint32_t get_depth_usage_bits(bool p_resolve, bool p_msaa, bool p_storage);
	static RD::DataFormat get_velocity_format();
	static uint32_t get_velocity_usage_bits(bool p_resolve, bool p_msaa, bool p_storage);
	static RD::DataFormat get_vrs_format();
	static uint32_t get_vrs_usage_bits();

private:
	////////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Our classDB doesn't support calling our normal exposed functions

	RID _create_texture_from_format(const StringName &p_context, const StringName &p_texture_name, const Ref<RDTextureFormat> &p_texture_format, const Ref<RDTextureView> &p_view = Ref<RDTextureView>(), bool p_unique = true);
	RID _create_texture_view(const StringName &p_context, const StringName &p_texture_name, const StringName &p_view_name, const Ref<RDTextureView> p_view = Ref<RDTextureView>());
	Ref<RDTextureFormat> _get_texture_format(const StringName &p_context, const StringName &p_texture_name) const;
	RID _get_texture_slice_view(const StringName &p_context, const StringName &p_texture_name, const uint32_t p_layer, const uint32_t p_mipmap, const uint32_t p_layers = 1, const uint32_t p_mipmaps = 1, const Ref<RDTextureView> p_view = Ref<RDTextureView>());

	// For color and depth as exposed to extensions:
	// - we need separately named functions to access the layer,
	// - we don't output an error for missing buffers but just return an empty RID.
	RID _get_color_texture(bool p_msaa = false) {
		if (p_msaa) {
			if (has_texture(RB_SCOPE_BUFFERS, RB_TEX_COLOR_MSAA)) {
				return get_texture(RB_SCOPE_BUFFERS, RB_TEX_COLOR_MSAA);
			} else {
				return RID();
			}
		} else if (has_internal_texture()) {
			return get_internal_texture();
		} else {
			return RID();
		}
	}

	RID _get_color_layer(const uint32_t p_layer, bool p_msaa = false) {
		if (p_msaa) {
			if (has_texture(RB_SCOPE_BUFFERS, RB_TEX_COLOR_MSAA)) {
				return get_texture_slice(RB_SCOPE_BUFFERS, RB_TEX_COLOR_MSAA, p_layer, 0);
			} else {
				return RID();
			}
		} else if (has_internal_texture()) {
			return get_internal_texture(p_layer);
		} else {
			return RID();
		}
	}

	RID _get_depth_texture(bool p_msaa = false) {
		if (p_msaa) {
			if (has_texture(RB_SCOPE_BUFFERS, RB_TEX_DEPTH_MSAA)) {
				return get_texture(RB_SCOPE_BUFFERS, RB_TEX_DEPTH_MSAA);
			} else {
				return RID();
			}
		} else if (has_depth_texture()) {
			return get_depth_texture();
		} else {
			return RID();
		}
	}

	RID _get_depth_layer(const uint32_t p_layer, bool p_msaa = false) {
		if (p_msaa) {
			if (has_texture(RB_SCOPE_BUFFERS, RB_TEX_DEPTH_MSAA)) {
				return get_texture_slice(RB_SCOPE_BUFFERS, RB_TEX_DEPTH_MSAA, p_layer, 0);
			} else {
				return RID();
			}
		} else if (has_depth_texture()) {
			return get_depth_texture(p_layer);
		} else {
			return RID();
		}
	}

	RID _get_velocity_texture(bool p_msaa = false) {
		if (has_velocity_buffer(p_msaa)) {
			return get_velocity_buffer(p_msaa);
		} else {
			return RID();
		}
	}

	RID _get_velocity_layer(const uint32_t p_layer, bool p_msaa = false) {
		if (has_velocity_buffer(p_msaa)) {
			return get_velocity_buffer(p_msaa, p_layer);
		} else {
			return RID();
		}
	}

#ifndef DISABLE_DEPRECATED

	RID _get_color_texture_compat_80214();
	RID _get_color_layer_compat_80214(const uint32_t p_layer);
	RID _get_depth_texture_compat_80214();
	RID _get_depth_layer_compat_80214(const uint32_t p_layer);
	RID _get_velocity_texture_compat_80214();
	RID _get_velocity_layer_compat_80214(const uint32_t p_layer);

	RID _create_texture_bind_compat_98670(const StringName &p_context, const StringName &p_texture_name, const RD::DataFormat p_data_format, const uint32_t p_usage_bits, const RD::TextureSamples p_texture_samples, const Size2i p_size, const uint32_t p_layers, const uint32_t p_mipmaps, bool p_unique);

	static void _bind_compatibility_methods();

#endif // DISABLE_DEPRECATED

	////////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Everything after this needs to be re-evaluated, this is all old implementation
};
