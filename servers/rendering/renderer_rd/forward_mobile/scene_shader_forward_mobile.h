/**************************************************************************/
/*  scene_shader_forward_mobile.h                                         */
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

#include "servers/rendering/renderer_rd/native_pipeline_factory_rd.h"
#include "servers/rendering/renderer_rd/pipeline_hash_map_rd.h"
#include "servers/rendering/renderer_rd/shaders/forward_mobile/scene_forward_mobile.glsl.gen.h"
#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/mesh_storage.h"
#include "servers/rendering/rendering_server_types.h"

namespace RendererRD {
class ExternalPipelinePreparation;
struct ExternalPacketPipelineRequest;
} //namespace RendererRD

namespace RendererSceneRenderImplementation {

class SceneShaderForwardMobile {
private:
	static SceneShaderForwardMobile *singleton;
	static Mutex singleton_mutex;

public:
	enum ShaderVersion {
		SHADER_VERSION_COLOR_PASS,
		SHADER_VERSION_LIGHTMAP_COLOR_PASS,
		SHADER_VERSION_SHADOW_PASS,
		SHADER_VERSION_SHADOW_PASS_DP,
		SHADER_VERSION_DEPTH_PASS_WITH_MATERIAL,
		SHADER_VERSION_MOTION_VECTORS,

		SHADER_VERSION_COLOR_PASS_MULTIVIEW,
		SHADER_VERSION_LIGHTMAP_COLOR_PASS_MULTIVIEW,
		SHADER_VERSION_SHADOW_PASS_MULTIVIEW,
		SHADER_VERSION_MOTION_VECTORS_MULTIVIEW,

		SHADER_VERSION_COLOR_FOG_MASK,
		SHADER_VERSION_LIGHTMAP_FOG_MASK,
		SHADER_VERSION_COLOR_FOG_MASK_MULTIVIEW,
		SHADER_VERSION_LIGHTMAP_FOG_MASK_MULTIVIEW,
		SHADER_VERSION_REACTIVE,
		SHADER_VERSION_REACTIVE_LIGHTMAP,
		SHADER_VERSION_REACTIVE_MULTIVIEW,
		SHADER_VERSION_REACTIVE_LIGHTMAP_MULTIVIEW,
		SHADER_VERSION_SEPARATE_TRANSLUCENCY,
		SHADER_VERSION_SEPARATE_TRANSLUCENCY_LIGHTMAP,
		SHADER_VERSION_SEPARATE_TRANSLUCENCY_MULTIVIEW,
		SHADER_VERSION_SEPARATE_TRANSLUCENCY_LIGHTMAP_MULTIVIEW,
		SHADER_VERSION_MAX
	};

	enum ShaderCount {
		SHADER_COUNT_NONE,
		SHADER_COUNT_SINGLE,
		SHADER_COUNT_MULTIPLE,
		SHADER_COUNT_MULTIPLE_NO_SHADOW
	};

	_FORCE_INLINE_ static ShaderCount shader_count_for(uint32_t p_count) {
		if (p_count == 0) {
			return SHADER_COUNT_NONE;
		} else if (p_count == 1) {
			return SHADER_COUNT_SINGLE;
		} else {
			return SHADER_COUNT_MULTIPLE;
		}
	}

	enum ShaderGroup {
		SHADER_GROUP_FP32,
		SHADER_GROUP_FP32_MULTIVIEW,
		SHADER_GROUP_FP16,
		SHADER_GROUP_FP16_MULTIVIEW,
		SHADER_GROUP_MAX,
	};

	struct ShaderSpecialization {
		union {
			uint32_t packed_0;

			struct {
				uint32_t use_light_projector : 1;
				uint32_t use_light_soft_shadows : 1;
				uint32_t use_directional_soft_shadows : 1;
				uint32_t decal_use_mipmaps : 1;

				uint32_t projector_use_mipmaps : 1;
				uint32_t disable_fog : 1;
				uint32_t use_depth_fog : 1;
				uint32_t use_fog_aerial_perspective : 1;

				uint32_t use_fog_sun_scatter : 1;
				uint32_t use_fog_height_density : 1;
				uint32_t use_lightmap_bicubic_filter : 1;
				uint32_t use_material_debanding : 1;

				uint32_t multimesh : 1;
				uint32_t multimesh_format_2d : 1;
				uint32_t multimesh_has_color : 1;
				uint32_t multimesh_has_custom_data : 1;

				uint32_t scene_use_ambient_cubemap : 1;
				uint32_t scene_use_reflection_cubemap : 1;
				uint32_t scene_roughness_limiter_enabled : 1;
				uint32_t padding_0 : 1;

				uint32_t soft_shadow_samples : 6;
				uint32_t penumbra_shadow_samples : 6;
			};
		};

		union {
			uint32_t packed_1;

			struct {
				uint32_t directional_soft_shadow_samples : 6;
				uint32_t directional_penumbra_shadow_samples : 6;
				uint32_t omni_lights : 2;
				uint32_t spot_lights : 2;
				uint32_t area_lights : 2;
				uint32_t reflection_probes : 2;
				uint32_t directional_lights : 2;
				uint32_t decals : 1;
				uint32_t directional_light_blend_splits : 8;
				uint32_t padding_1 : 1;
			};
		};

		union {
			float packed_2;
			float luminance_multiplier;
		};
	};

	struct UbershaderConstants {
		union {
			uint32_t packed_0;

			struct {
				uint32_t cull_mode : 2;
			};
		};
	};

	struct ShaderData : public RendererRD::MaterialStorage::ShaderData {
		enum DepthDraw {
			DEPTH_DRAW_DISABLED,
			DEPTH_DRAW_OPAQUE,
			DEPTH_DRAW_ALWAYS
		};

		enum DepthTest {
			DEPTH_TEST_DISABLED,
			DEPTH_TEST_ENABLED,
			DEPTH_TEST_ENABLED_INVERTED,
		};

		enum CullVariant {
			CULL_VARIANT_NORMAL,
			CULL_VARIANT_REVERSED,
			CULL_VARIANT_DOUBLE_SIDED,
			CULL_VARIANT_MAX

		};

		enum AlphaAntiAliasing {
			ALPHA_ANTIALIASING_OFF,
			ALPHA_ANTIALIASING_ALPHA_TO_COVERAGE,
			ALPHA_ANTIALIASING_ALPHA_TO_COVERAGE_AND_TO_ONE
		};

		enum StencilFlags {
			STENCIL_FLAG_READ = 1,
			STENCIL_FLAG_WRITE = 2,
			STENCIL_FLAG_WRITE_DEPTH_FAIL = 4,
		};

		enum StencilCompare {
			STENCIL_COMPARE_LESS,
			STENCIL_COMPARE_EQUAL,
			STENCIL_COMPARE_LESS_OR_EQUAL,
			STENCIL_COMPARE_GREATER,
			STENCIL_COMPARE_NOT_EQUAL,
			STENCIL_COMPARE_GREATER_OR_EQUAL,
			STENCIL_COMPARE_ALWAYS,
			STENCIL_COMPARE_MAX // Not an actual operator, just the amount of operators.
		};

		struct PipelineKey {
			RD::VertexFormatID vertex_format_id;
			RD::FramebufferFormatID framebuffer_format_id;
			RD::PolygonCullMode cull_mode = RD::POLYGON_CULL_MAX;
			RSE::PrimitiveType primitive_type = RSE::PRIMITIVE_MAX;
			ShaderSpecialization shader_specialization = {};
			ShaderVersion version = SHADER_VERSION_MAX;
			uint32_t render_pass = 0;
			uint32_t wireframe = false;
			uint32_t ubershader = false;
			bool indexed144 = false;
			bool instance192 = false;
			bool instance64 = false;
			bool half_res_add_zero_alpha = false;

			uint32_t hash() const {
				uint32_t h = hash_murmur3_one_32(vertex_format_id);
				h = hash_murmur3_one_32(framebuffer_format_id, h);
				h = hash_murmur3_one_32(cull_mode, h);
				h = hash_murmur3_one_32(primitive_type, h);
				h = hash_murmur3_one_32(shader_specialization.packed_0, h);
				h = hash_murmur3_one_32(shader_specialization.packed_1, h);
				h = hash_murmur3_one_float(shader_specialization.packed_2, h);
				h = hash_murmur3_one_32(version, h);
				h = hash_murmur3_one_32(render_pass, h);
				h = hash_murmur3_one_32(wireframe, h);
				h = hash_murmur3_one_32(ubershader, h);
				if (indexed144) {
					h = hash_murmur3_one_32(1, h);
				}
				if (instance192) {
					h = hash_murmur3_one_32(2, h);
				}
				if (half_res_add_zero_alpha) {
					h = hash_murmur3_one_32(4, h);
				}
				if (instance64) {
					h = hash_murmur3_one_32(8, h);
				}
				return hash_fmix32(h);
			}
		};

		struct NativePipelineValueState {
			RD::RenderPrimitive primitive = RD::RENDER_PRIMITIVE_MAX;
			RD::PipelineRasterizationState raster;
			RD::PipelineMultisampleState multisample;
			RD::PipelineDepthStencilState depth_stencil;
			RD::PipelineColorBlendState blend;
			Vector<RD::PipelineSpecializationConstant> specialization;
		};
		struct NativePipelineValuePlan {
			PipelineKey key = {};
			RID native_shader;
			uint64_t input_mask = 0;
			RendererRD::MeshStorage::NativeVertexArrayPlan geometry;
			NativePipelineValueState state;
		};
		// Same value construction used by original external preparation. Caller
		// retains the original material/profile/pass selection; this grants none.
		Error get_external_pipeline_key(const RendererRD::ExternalPacketPipelineRequest &, RSE::PrimitiveType,
				bool p_instance192, bool p_indexed144, bool p_transparent, PipelineKey &r_key, bool p_instance64 = false);
		// Observation under retained original owners, not a pipeline permit.
		// Exact shader must already be ready. Missing VF stays zero with actual
		// attributes; never synthesize an ID or execute a factory to fill it.
		// Failure leaves output untouched. Recompute before admitted execution.
		Error get_external_pipeline_value_plan(const RendererRD::ExternalPacketPipelineRequest &, RSE::PrimitiveType,
				bool p_instance192, bool p_indexed144, RID p_expected_ready_shader,
				const RendererRD::MeshStorage::NativeSurfaceHold &, NativePipelineValuePlan &r_plan, bool p_recipe_static_set1 = false, bool p_instance64 = false);

	private:
		friend class RenderForwardMobile;
		// Deterministic values only. Context is sampled from original owners by
		// the caller. Both actual factory and prospective observation use it.
		NativePipelineValueState _build_native_pipeline_value_state(PipelineKey, RD::TextureSamples,
				bool p_emulate_point_size, bool p_depth_prepass) const;
#ifdef TESTS_ENABLED
		friend class TestBackendPipelineValuePlanAccess;
#endif
	public:
#ifdef TESTS_ENABLED
		struct NativeValuePlanTestTag {};
		explicit ShaderData(NativeValuePlanTestTag) : shader_list_element(this) {}
#endif
		void _create_pipeline(PipelineKey p_pipeline_key);
		// Exact uncached pipeline; caller owns the original RD retirement root.
		RID create_native_pipeline(PipelineKey p_pipeline_key, RendererRD::ExternalPipelinePreparation *p_output = nullptr, const NativePipelineValuePlan *p_observed = nullptr);
		// Exact observed leaf only. The sink's original owner supplies admission,
		// stable-root custody and RT return; this method grants none.
		RID create_native_pipeline_checked(PipelineKey, const NativePipelineValuePlan &, const RendererRD::NativePipelineFactorySink &, Error &r_factory_error);
		// Shared by all external color-pass preparation, including probes.
		// Fog-mask variants force disabled blending in the original builder;
		// separate-translucency variants target the transparent after-DOF pass.
		static bool external_color_version_supported(ShaderVersion p_version, bool p_transparent) {
			switch (p_version) {
				case SHADER_VERSION_COLOR_PASS:
				case SHADER_VERSION_LIGHTMAP_COLOR_PASS:
				case SHADER_VERSION_REACTIVE:
				case SHADER_VERSION_REACTIVE_LIGHTMAP:
					return true;
				case SHADER_VERSION_COLOR_FOG_MASK:
				case SHADER_VERSION_LIGHTMAP_FOG_MASK:
					return !p_transparent;
				case SHADER_VERSION_SEPARATE_TRANSLUCENCY:
				case SHADER_VERSION_SEPARATE_TRANSLUCENCY_LIGHTMAP:
					return p_transparent;
				default:
					return false;
			}
		}
		PipelineHashMapRD<PipelineKey, ShaderData, void (ShaderData::*)(PipelineKey)> pipeline_hash_map;

		RID version;

	private:
		RID native_features_version;
		bool native_features_need_inverse = false;
		uint32_t native_material_recipe_rejections = UINT32_MAX;
		bool native_writes_depth = false;
		bool native_writes_clip_scale = false;

	public:
		static const uint32_t VERTEX_INPUT_MASKS_SIZE = SHADER_VERSION_MAX * 6;
		std::atomic<uint64_t> vertex_input_masks[VERTEX_INPUT_MASKS_SIZE] = {};

		Vector<ShaderCompiler::GeneratedCode::Texture> texture_uniforms;

		Vector<uint32_t> ubo_offsets;
		uint32_t ubo_size = 0;

		String code;

		DepthDraw depth_draw;
		DepthTest depth_test;

		int blend_mode = BLEND_MODE_MIX;
		int depth_test_disabledi = 0;
		int depth_test_invertedi = 0;
		int alpha_antialiasing_mode = ALPHA_ANTIALIASING_OFF;
		int cull_mode = RSE::CULL_MODE_BACK;

		bool uses_point_size = false;
		bool uses_alpha = false;
		bool uses_blend_alpha = false;
		bool uses_alpha_clip = false;
		bool prefer_color_ubershader = false;
		bool uses_alpha_antialiasing = false;
		bool uses_depth_prepass_alpha = false;
		bool uses_discard = false;
		bool uses_roughness = false;
		bool uses_normal = false;
		bool uses_tangent = false;
		bool writes_tangent = false;
		bool uses_particle_trails = false;
		bool instance192_unqualified_vertex_modes = false;
		bool uses_normal_map = false;
		bool uses_bent_normal_map = false;
		bool wireframe = false;

		bool unshaded = false;
		bool shadows_disabled = false;
		bool uses_vertex = false;
		bool uses_sss = false;
		bool uses_transmittance = false;
		bool uses_screen_texture = false;
		bool uses_depth_texture = false;
		bool uses_normal_texture = false;
		bool uses_screen_texture_mipmaps = false;
		bool uses_time = false;
		bool uses_vertex_time = false;
		bool uses_fragment_time = false;
		bool uses_vertex_view_or_projection = false;
		bool uses_override_position = false;
		bool uses_z_clip_scale = false;
		bool uses_skip_vertex_transform = false;
		bool writes_modelview_or_projection = false;
		bool uses_world_coordinates = false;

		bool stencil_enabled = false;
		uint32_t stencil_flags = 0;
		StencilCompare stencil_compare = STENCIL_COMPARE_LESS;
		uint32_t stencil_reference = 0;

		uint64_t last_pass = 0;
		uint32_t index = 0;

		virtual bool uses_screen_texture_backbuffer() const override { return uses_screen_texture; }
		virtual bool uses_depth_texture_backbuffer() const override { return uses_depth_texture; }

		_FORCE_INLINE_ bool uses_alpha_pass() const {
			bool has_read_screen_alpha = uses_screen_texture || uses_depth_texture || uses_normal_texture;
			bool has_base_alpha = (uses_alpha && (!uses_alpha_clip || uses_alpha_antialiasing));
			bool has_blend_alpha = uses_blend_alpha;
			bool has_alpha = has_base_alpha || has_blend_alpha;
			bool no_depth_draw = depth_draw == DEPTH_DRAW_DISABLED;
			bool no_depth_test = depth_test != DEPTH_TEST_ENABLED;
			return has_alpha || has_read_screen_alpha || no_depth_draw || no_depth_test;
		}

		_FORCE_INLINE_ bool uses_depth_in_alpha_pass() const {
			bool no_depth_draw = depth_draw == DEPTH_DRAW_DISABLED;
			bool no_depth_test = depth_test != DEPTH_TEST_ENABLED;
			return (uses_depth_prepass_alpha || uses_alpha_antialiasing) && !(no_depth_draw || no_depth_test);
		}

		_FORCE_INLINE_ bool uses_camera_dependent_vertex() const {
			return writes_modelview_or_projection || uses_override_position || uses_z_clip_scale || uses_skip_vertex_transform || (uses_vertex && uses_vertex_view_or_projection);
		}

		_FORCE_INLINE_ bool uses_shared_shadow_material() const {
			bool backface_culling = cull_mode == RSE::CULL_MODE_BACK;
			return !uses_particle_trails && !writes_modelview_or_projection && !uses_vertex && !uses_discard && !uses_depth_prepass_alpha && !uses_alpha_clip && !uses_alpha_antialiasing && !uses_point_size && !uses_world_coordinates && !wireframe && !stencil_enabled && backface_culling;
		}

		virtual void set_code(const String &p_Code) override;
		virtual bool is_animated() const override;
		virtual bool casts_shadows() const override;
		virtual RenderingServerTypes::ShaderNativeSourceCode get_native_source_code() const override;
		// Structural support only: caller must still pin a qualified material,
		// bounds/source/history proof and backend mirror-cull calibration.
		bool instance192_shader_supported() const;
		virtual Pair<ShaderRD *, RID> get_native_shader_and_version() const override;
		Error get_native_instance192_shader_features(NativeInstance192ShaderFeatures &r_features) const override;
		RD::PolygonCullMode get_cull_mode_from_cull_variant(CullVariant p_cull_variant);
		void _clear_vertex_input_mask_cache();
		// Read-only exact variant lookup; outputs are unchanged on refusal.
		Error get_native_shader_if_ready(ShaderVersion p_shader_version, bool p_ubershader, bool p_indexed144, bool p_instance192, RID &r_shader, uint64_t &r_input_mask) const;
		Error get_native_recipe_shader_variant_if_ready(RID &r_shader, uint64_t &r_input_mask) const;
		RID warm_native_recipe_shader_variant() const;
		void kick_shader_variant(ShaderVersion p_shader_version, bool p_ubershader, bool p_indexed144 = false, bool p_instance192 = false) const;
		RID get_shader_variant(ShaderVersion p_shader_version, bool p_ubershader, bool p_indexed144 = false, bool p_instance192 = false) const;
		uint64_t get_vertex_input_mask(ShaderVersion p_shader_version, bool p_ubershader, bool p_indexed144 = false, bool p_instance192 = false);
		bool is_valid() const;

		SelfList<ShaderData> shader_list_element;

		ShaderData();
		virtual ~ShaderData();
	};

	RendererRD::MaterialStorage::ShaderData *_create_shader_func();
	static RendererRD::MaterialStorage::ShaderData *_create_shader_funcs() {
		return static_cast<SceneShaderForwardMobile *>(singleton)->_create_shader_func();
	}

	struct MaterialData : public RendererRD::MaterialStorage::MaterialData {
		uint32_t get_native_recipe_backend() const override { return 1; }
		Error get_native_recipe_shader_if_ready(RID &r_shader, uint64_t &r_mask, RID &r_set, uint32_t p_allowed_rejections = 0) const override;
		ShaderData *shader_data = nullptr;
		RID uniform_set;
		uint64_t last_pass = 0;
		uint32_t index = 0;
		RID next_pass;
		uint8_t priority;
		virtual void set_render_priority(int p_priority) override;
		virtual void set_next_pass(RID p_pass) override;
		virtual bool update_parameters(const HashMap<StringName, Variant> &p_parameters, bool p_uniform_dirty, bool p_textures_dirty) override;
		virtual bool update_retained_env_ubo(const HashMap<StringName, Variant> &p_parameters) override;
		virtual ~MaterialData();
	};

	SelfList<ShaderData>::List shader_list;

	RendererRD::MaterialStorage::MaterialData *_create_material_func(ShaderData *p_shader);
	static RendererRD::MaterialStorage::MaterialData *_create_material_funcs(RendererRD::MaterialStorage::ShaderData *p_shader) {
		return static_cast<SceneShaderForwardMobile *>(singleton)->_create_material_func(static_cast<ShaderData *>(p_shader));
	}

	SceneForwardMobileShaderRD shader;
	static constexpr uint32_t EXTERNAL_COLOR_FLAG_UBERSHADER = 1u;
	static constexpr uint32_t EXTERNAL_COLOR_FLAG_HALF_RES_ADD_ZERO_ALPHA = 2u;
	static constexpr uint32_t INDEXED144_VARIANT_OFFSET = SHADER_VERSION_MAX * 4;
	static constexpr uint32_t INSTANCE192_VARIANT_OFFSET = INDEXED144_VARIANT_OFFSET * 2;
	Vector<int> ordinary_shader_groups;
	Vector<int> indexed144_shader_groups;
	Vector<int> instance192_shader_groups;
	int native_recipe_shader_groups[2] = { -1, -1 };
	int native_recipe_shader_variants[2] = { -1, -1 };
	ShaderCompiler compiler;
	bool use_fp16 = false;
	bool emulate_point_size = false;

	RID default_shader;
	RID default_material;
	RID overdraw_material_shader;
	RID overdraw_material;
	RID debug_shadow_splits_material_shader;
	RID debug_shadow_splits_material;
	RID default_shader_rd;

	RID default_vec4_xform_buffer;
	RID default_vec4_xform_uniform_set;

	RID shadow_sampler;

	RID default_material_uniform_set;
	ShaderData *default_material_shader_ptr = nullptr;

	RID overdraw_material_uniform_set;
	ShaderData *overdraw_material_shader_ptr = nullptr;

	RID debug_shadow_splits_material_uniform_set;
	ShaderData *debug_shadow_splits_material_shader_ptr = nullptr;

	SceneShaderForwardMobile();
	~SceneShaderForwardMobile();

	ShaderSpecialization default_specialization = {};

	uint32_t pipeline_compilations[RSE::PIPELINE_SOURCE_MAX] = {};

	void init(const String p_defines);
	void set_default_specialization(const ShaderSpecialization &p_specialization);
	uint32_t get_pipeline_compilations(RSE::PipelineSource p_source);
	void enable_fp32_shader_group();
	void enable_fp16_shader_group();
	void enable_multiview_shader_group();
	bool is_multiview_shader_group_enabled() const;
};

} // namespace RendererSceneRenderImplementation
