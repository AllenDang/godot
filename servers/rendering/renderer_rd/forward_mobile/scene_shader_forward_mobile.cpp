/**************************************************************************/
/*  scene_shader_forward_mobile.cpp                                       */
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

#include "scene_shader_forward_mobile.h"

#include "core/config/project_settings.h"
#include "core/math/math_defs.h"
#include "servers/rendering/renderer_rd/forward_mobile/render_forward_mobile.h"
#include "servers/rendering/renderer_rd/renderer_compositor_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/external_output_config.h"
#include "servers/rendering/renderer_rd/storage_rd/external_output_packet.h"
#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"

using namespace RendererSceneRenderImplementation;

/* ShaderData */

void SceneShaderForwardMobile::ShaderData::set_code(const String &p_code) {
	// Invalidate before every early exit; an old successful source is not this one.
	native_features_version = RID();
	native_features_need_inverse = false;
	native_material_recipe_rejections = UINT32_MAX;
	native_writes_depth = false;
	native_writes_clip_scale = false;
	// Accepted original workers read this ShaderData until their task returns.
	// Join and retire their cache before changing inputs, including early exits.
	pipeline_hash_map.clear_pipelines();

	//compile

	code = p_code;
	ubo_size = 0;
	uniforms.clear();
	_clear_vertex_input_mask_cache();

	if (code.is_empty()) {
		return; //just invalid, but no error
	}

	ShaderCompiler::GeneratedCode gen_code;
	bool uses_inverse_model_matrix = false;
	bool uses_alpha_hash = false;

	blend_mode = BLEND_MODE_MIX;
	depth_test_disabledi = 0;
	depth_test_invertedi = 0;
	alpha_antialiasing_mode = ALPHA_ANTIALIASING_OFF;
	cull_mode = RSE::CULL_MODE_BACK;

	uses_point_size = false;
	uses_alpha = false;
	uses_alpha_clip = false;
	uses_alpha_antialiasing = false;
	uses_blend_alpha = false;
	uses_depth_prepass_alpha = false;
	uses_discard = false;
	uses_roughness = false;
	uses_normal = false;
	uses_tangent = false;
	writes_tangent = false;
	uses_normal_map = false;
	uses_bent_normal_map = false;
	wireframe = false;

	unshaded = false;
	shadows_disabled = false;
	uses_vertex = false;
	uses_sss = false;
	uses_transmittance = false;
	uses_time = false;
	uses_vertex_view_or_projection = false;
	uses_override_position = false;
	uses_z_clip_scale = false;
	uses_skip_vertex_transform = false;
	writes_modelview_or_projection = false;
	uses_world_coordinates = false;
	uses_particle_trails = false;
	instance192_unqualified_vertex_modes = false;

	int depth_drawi = DEPTH_DRAW_OPAQUE;

	int stencil_readi = 0;
	int stencil_writei = 0;
	int stencil_write_depth_faili = 0;
	int stencil_comparei = STENCIL_COMPARE_ALWAYS;
	int stencil_referencei = -1;

	ShaderCompiler::IdentifierActions actions;
	actions.entry_point_stages["vertex"] = ShaderCompiler::STAGE_VERTEX;
	actions.entry_point_stages["fragment"] = ShaderCompiler::STAGE_FRAGMENT;
	actions.entry_point_stages["light"] = ShaderCompiler::STAGE_FRAGMENT;

	actions.render_mode_values["blend_add"] = Pair<int *, int>(&blend_mode, BLEND_MODE_ADD);
	actions.render_mode_values["blend_mix"] = Pair<int *, int>(&blend_mode, BLEND_MODE_MIX);
	actions.render_mode_values["blend_sub"] = Pair<int *, int>(&blend_mode, BLEND_MODE_SUB);
	actions.render_mode_values["blend_mul"] = Pair<int *, int>(&blend_mode, BLEND_MODE_MUL);
	actions.render_mode_values["blend_premul_alpha"] = Pair<int *, int>(&blend_mode, BLEND_MODE_PREMULTIPLIED_ALPHA);

	actions.render_mode_values["alpha_to_coverage"] = Pair<int *, int>(&alpha_antialiasing_mode, ALPHA_ANTIALIASING_ALPHA_TO_COVERAGE);
	actions.render_mode_values["alpha_to_coverage_and_one"] = Pair<int *, int>(&alpha_antialiasing_mode, ALPHA_ANTIALIASING_ALPHA_TO_COVERAGE_AND_TO_ONE);

	actions.render_mode_values["depth_draw_never"] = Pair<int *, int>(&depth_drawi, DEPTH_DRAW_DISABLED);
	actions.render_mode_values["depth_draw_opaque"] = Pair<int *, int>(&depth_drawi, DEPTH_DRAW_OPAQUE);
	actions.render_mode_values["depth_draw_always"] = Pair<int *, int>(&depth_drawi, DEPTH_DRAW_ALWAYS);

	actions.render_mode_values["depth_test_disabled"] = Pair<int *, int>(&depth_test_disabledi, 1);
	actions.render_mode_values["depth_test_inverted"] = Pair<int *, int>(&depth_test_invertedi, 1);

	actions.render_mode_values["cull_disabled"] = Pair<int *, int>(&cull_mode, RSE::CULL_MODE_DISABLED);
	actions.render_mode_values["cull_front"] = Pair<int *, int>(&cull_mode, RSE::CULL_MODE_FRONT);
	actions.render_mode_values["cull_back"] = Pair<int *, int>(&cull_mode, RSE::CULL_MODE_BACK);

	actions.render_mode_flags["unshaded"] = &unshaded;
	actions.render_mode_flags["shadows_disabled"] = &shadows_disabled;
	actions.render_mode_flags["wireframe"] = &wireframe;
	actions.render_mode_flags["particle_trails"] = &uses_particle_trails;
	actions.render_mode_flags["skip_vertex_transform"] = &instance192_unqualified_vertex_modes;
	actions.write_flag_pointers["MODEL_MATRIX"] = &instance192_unqualified_vertex_modes;
	actions.write_flag_pointers["POSITION"] = &instance192_unqualified_vertex_modes;
	actions.render_mode_flags["world_vertex_coords"] = &uses_world_coordinates;

	actions.usage_flag_pointers["ALPHA"] = &uses_alpha;
	actions.usage_flag_pointers["ALPHA_SCISSOR_THRESHOLD"] = &uses_alpha_clip;
	actions.usage_flag_pointers["ALPHA_HASH_SCALE"] = &uses_alpha_hash;
	actions.usage_flag_pointers["INV_MODEL_MATRIX"] = &uses_inverse_model_matrix;
	actions.usage_flag_pointers["ALPHA_ANTIALIASING_EDGE"] = &uses_alpha_antialiasing;
	actions.usage_flag_pointers["ALPHA_TEXTURE_COORDINATE"] = &uses_alpha_antialiasing;
	actions.render_mode_flags["depth_prepass_alpha"] = &uses_depth_prepass_alpha;

	actions.usage_flag_pointers["SSS_STRENGTH"] = &uses_sss;
	actions.usage_flag_pointers["SSS_TRANSMITTANCE_DEPTH"] = &uses_transmittance;

	actions.usage_flag_pointers["DISCARD"] = &uses_discard;
	actions.usage_flag_pointers["TIME"] = &uses_time;
	actions.usage_flag_pointers["ROUGHNESS"] = &uses_roughness;
	actions.usage_flag_pointers["NORMAL"] = &uses_normal;
	actions.usage_flag_pointers["NORMAL_MAP"] = &uses_normal_map;
	actions.usage_flag_pointers["BENT_NORMAL_MAP"] = &uses_bent_normal_map;

	actions.usage_flag_pointers["TANGENT"] = &uses_tangent;
	actions.usage_flag_pointers["BINORMAL"] = &uses_tangent;
	actions.usage_flag_pointers["ANISOTROPY"] = &uses_tangent;
	actions.usage_flag_pointers["ANISOTROPY_FLOW"] = &uses_tangent;

	actions.usage_flag_pointers["POINT_SIZE"] = &uses_point_size;
	actions.usage_flag_pointers["POINT_COORD"] = &uses_point_size;

	actions.write_flag_pointers["MODELVIEW_MATRIX"] = &writes_modelview_or_projection;
	actions.write_flag_pointers["PROJECTION_MATRIX"] = &writes_modelview_or_projection;
	actions.write_flag_pointers["VERTEX"] = &uses_vertex;
	actions.write_flag_pointers["DEPTH"] = &native_writes_depth;
	actions.write_flag_pointers["Z_CLIP_SCALE"] = &native_writes_clip_scale;
	actions.write_flag_pointers["TANGENT"] = &writes_tangent;
	actions.write_flag_pointers["BINORMAL"] = &writes_tangent;

	actions.stencil_mode_values["read"] = Pair<int *, int>(&stencil_readi, STENCIL_FLAG_READ);
	actions.stencil_mode_values["write"] = Pair<int *, int>(&stencil_writei, STENCIL_FLAG_WRITE);
	actions.stencil_mode_values["write_depth_fail"] = Pair<int *, int>(&stencil_write_depth_faili, STENCIL_FLAG_WRITE_DEPTH_FAIL);

	actions.stencil_mode_values["compare_less"] = Pair<int *, int>(&stencil_comparei, STENCIL_COMPARE_LESS);
	actions.stencil_mode_values["compare_equal"] = Pair<int *, int>(&stencil_comparei, STENCIL_COMPARE_EQUAL);
	actions.stencil_mode_values["compare_less_or_equal"] = Pair<int *, int>(&stencil_comparei, STENCIL_COMPARE_LESS_OR_EQUAL);
	actions.stencil_mode_values["compare_greater"] = Pair<int *, int>(&stencil_comparei, STENCIL_COMPARE_GREATER);
	actions.stencil_mode_values["compare_not_equal"] = Pair<int *, int>(&stencil_comparei, STENCIL_COMPARE_NOT_EQUAL);
	actions.stencil_mode_values["compare_greater_or_equal"] = Pair<int *, int>(&stencil_comparei, STENCIL_COMPARE_GREATER_OR_EQUAL);
	actions.stencil_mode_values["compare_always"] = Pair<int *, int>(&stencil_comparei, STENCIL_COMPARE_ALWAYS);

	actions.stencil_reference = &stencil_referencei;

	actions.uniforms = &uniforms;

	Error err = OK;
	{
		MutexLock lock(SceneShaderForwardMobile::singleton_mutex);
		ERR_FAIL_NULL(SceneShaderForwardMobile::singleton);
		err = SceneShaderForwardMobile::singleton->compiler.compile(RSE::SHADER_SPATIAL, code, &actions, path, gen_code);
	}

	if (err != OK) {
		if (version.is_valid()) {
			SceneShaderForwardMobile::singleton->shader.version_free(version);
			version = RID();
		}
		ERR_FAIL_MSG("Shader compilation failed.");
	}

	// Preserve the original alpha-clip union while tracking hash exactly.
	uses_alpha_clip |= uses_alpha_hash;

	if (version.is_null()) {
		version = SceneShaderForwardMobile::singleton->shader.version_create(false);
	}

	depth_draw = DepthDraw(depth_drawi);
	if (depth_test_disabledi) {
		depth_test = DEPTH_TEST_DISABLED;
	} else if (depth_test_invertedi) {
		depth_test = DEPTH_TEST_ENABLED_INVERTED;
	} else {
		depth_test = DEPTH_TEST_ENABLED;
	}
	// Adreno 730 can fail to link specialized color pipelines for alpha-clipped
	// materials with custom light() code, in both FP16 and FP32. The equivalent
	// ubershader passes the lighting options as push constants and links correctly.
	RenderingDevice *rd = RD::get_singleton();
	prefer_color_ubershader = uses_alpha_clip && gen_code.code.has("light") &&
			rd->get_device_api_name() == "Vulkan" && rd->get_device_vendor_name() == "Qualcomm" &&
			rd->get_device_name() == "Adreno (TM) 730";

	uses_vertex_time = gen_code.uses_vertex_time;
	uses_fragment_time = gen_code.uses_fragment_time;
	uses_vertex_view_or_projection = gen_code.uses_vertex_view_or_projection;
	uses_override_position = gen_code.defines.has("#define OVERRIDE_POSITION\n");
	uses_z_clip_scale = gen_code.defines.has("#define Z_CLIP_SCALE_USED\n");
	uses_skip_vertex_transform = gen_code.defines.has("#define SKIP_TRANSFORM_USED\n");
	uses_screen_texture_mipmaps = gen_code.uses_screen_texture_mipmaps;
	uses_screen_texture = gen_code.uses_screen_texture;
	uses_depth_texture = gen_code.uses_depth_texture;
	uses_normal_texture = gen_code.uses_normal_roughness_texture;
	uses_normal |= uses_normal_map;
	uses_normal |= uses_bent_normal_map;
	uses_tangent |= uses_normal_map;
	uses_tangent |= uses_bent_normal_map;

	stencil_enabled = stencil_referencei != -1;
	stencil_flags = stencil_readi | stencil_writei | stencil_write_depth_faili;
	stencil_compare = StencilCompare(stencil_comparei);
	stencil_reference = stencil_referencei;

#ifdef DEBUG_ENABLED
	if (uses_sss) {
		WARN_PRINT_ONCE_ED("Subsurface scattering is only available when using the Forward+ renderer.");
	}

	if (uses_transmittance) {
		WARN_PRINT_ONCE_ED("Transmittance is only available when using the Forward+ renderer.");
	}
#endif

#if 0
	print_line("**compiling shader:");
	print_line("**defines:\n");
	for (int i = 0; i < gen_code.defines.size(); i++) {
		print_line(gen_code.defines[i]);
	}

	HashMap<String, String>::Iterator el = gen_code.code.begin();
	while (el) {
		print_line("\n**code " + el->key + ":\n" + el->value);
		++el;
	}

	print_line("\n**uniforms:\n" + gen_code.uniforms);
	print_line("\n**vertex_globals:\n" + gen_code.stage_globals[ShaderCompiler::STAGE_VERTEX]);
	print_line("\n**fragment_globals:\n" + gen_code.stage_globals[ShaderCompiler::STAGE_FRAGMENT]);
#endif

	if (blend_mode == BLEND_MODE_ADD || blend_mode == BLEND_MODE_SUB) {
		gen_code.defines.push_back("\n#define HEIGHT_FOG_BLEND_ADD_SUB\n");
	} else if (blend_mode == BLEND_MODE_MUL) {
		gen_code.defines.push_back("\n#define HEIGHT_FOG_BLEND_MUL\n");
	} else if (blend_mode == BLEND_MODE_PREMULTIPLIED_ALPHA) {
		gen_code.defines.push_back("\n#define HEIGHT_FOG_BLEND_PREMULTIPLIED\n");
	}
	if (gen_code.uses_fragment_model_matrix) {
		gen_code.defines.push_back("\n#define FRAGMENT_MODEL_MATRIX_USED\n");
	}
	if (gen_code.uses_fragment_inv_model_matrix) {
		gen_code.defines.push_back("\n#define FRAGMENT_INV_MODEL_MATRIX_USED\n");
	}
	if (gen_code.uses_fragment_model_normal_matrix) {
		gen_code.defines.push_back("\n#define FRAGMENT_MODEL_NORMAL_MATRIX_USED\n");
	}
	SceneShaderForwardMobile::singleton->shader.version_set_code(version, gen_code.code, gen_code.uniforms, gen_code.stage_globals[ShaderCompiler::STAGE_VERTEX], gen_code.stage_globals[ShaderCompiler::STAGE_FRAGMENT], gen_code.defines);

	ubo_size = gen_code.uniform_total_size;
	ubo_offsets = gen_code.uniform_offsets;
	texture_uniforms = gen_code.texture_uniforms;

	// If any form of Alpha Antialiasing is enabled, set the blend mode to alpha to coverage.
	if (alpha_antialiasing_mode != ALPHA_ANTIALIASING_OFF) {
		blend_mode = BLEND_MODE_ALPHA_TO_COVERAGE;
	}

	uses_blend_alpha = blend_mode_uses_blend_alpha(BlendMode(blend_mode));
	if (version.is_valid()) {
		native_features_need_inverse = uses_inverse_model_matrix || uses_alpha_hash;
		native_material_recipe_rejections = 0;
		auto reject = [&](bool condition, NativeMaterialRecipeRejection reason) {
			if (condition) {
				native_material_recipe_rejections |= reason;
			}
		};
		reject(uses_vertex, MATERIAL_RECIPE_VERTEX_WRITE);
		reject(!instance192_shader_supported(), MATERIAL_RECIPE_VERTEX_MODE);
		reject(uses_alpha || uses_blend_alpha || uses_alpha_clip || uses_alpha_hash || uses_alpha_antialiasing || uses_depth_prepass_alpha || alpha_antialiasing_mode != ALPHA_ANTIALIASING_OFF, MATERIAL_RECIPE_ALPHA);
		reject(uses_discard, MATERIAL_RECIPE_DISCARD);
		reject(uses_time || uses_vertex_time || uses_fragment_time, MATERIAL_RECIPE_TIME);
		reject(native_writes_depth || depth_test == DEPTH_TEST_ENABLED_INVERTED, MATERIAL_RECIPE_DEPTH_WRITE);
		reject(native_writes_clip_scale, MATERIAL_RECIPE_CLIP_WRITE);
		reject(depth_draw != DEPTH_DRAW_OPAQUE || depth_test != DEPTH_TEST_ENABLED, MATERIAL_RECIPE_DEPTH_MODE);
		reject(uses_screen_texture || uses_depth_texture || uses_normal_texture, MATERIAL_RECIPE_FRAMEBUFFER_READ);
		reject(stencil_enabled, MATERIAL_RECIPE_STENCIL);
		reject(wireframe, MATERIAL_RECIPE_WIREFRAME);
		reject(cull_mode != RSE::CULL_MODE_BACK && cull_mode != RSE::CULL_MODE_DISABLED, MATERIAL_RECIPE_CULL_SCOPE);
		native_features_version = version;
	}
}

Error SceneShaderForwardMobile::ShaderData::get_native_instance192_shader_features(NativeInstance192ShaderFeatures &r_features) const {
	if (native_features_version.is_null() || native_features_version != version) {
		return ERR_UNAVAILABLE;
	}
	NativeInstance192ShaderFeatures features;
	features.shader = &SceneShaderForwardMobile::singleton->shader;
	features.version = native_features_version;
	features.needs_inverse = native_features_need_inverse;
	features.zero_displacement = instance192_shader_supported() && !uses_vertex;
	features.material_recipe_rejections = native_material_recipe_rejections;
	// Exact same native classifier as external packet selection. Explicit wire
	// constants, never renderer pass-enum casts or Early/Late phase guesses.
	using Output = RendererRD::ExternalOutputConfig;
	const bool transparent = uses_alpha_pass();
	features.output_pass_mask = transparent ? Output::PASS_TRANSPARENT : Output::PASS_OPAQUE;
	if (!transparent || uses_depth_in_alpha_pass()) {
		features.output_pass_mask |= Output::PASS_DEPTH | Output::PASS_SHADOW;
	}
	features.output_pass_mask |= Output::PASS_PROBE;
	r_features = features;
	return OK;
}

bool SceneShaderForwardMobile::ShaderData::is_animated() const {
	return (uses_fragment_time && uses_discard) || (uses_vertex_time && uses_vertex);
}

bool SceneShaderForwardMobile::ShaderData::casts_shadows() const {
	bool has_read_screen_alpha = uses_screen_texture || uses_depth_texture || uses_normal_texture;
	bool has_base_alpha = (uses_alpha && (!uses_alpha_clip || uses_alpha_antialiasing)) || has_read_screen_alpha;
	bool has_alpha = has_base_alpha || uses_blend_alpha;

	return !has_alpha || (uses_depth_prepass_alpha && !(depth_draw == DEPTH_DRAW_DISABLED || depth_test != DEPTH_TEST_ENABLED));
}

RenderingServerTypes::ShaderNativeSourceCode SceneShaderForwardMobile::ShaderData::get_native_source_code() const {
	if (version.is_valid()) {
		return SceneShaderForwardMobile::singleton->shader.version_get_native_source_code(version);
	} else {
		return RenderingServerTypes::ShaderNativeSourceCode();
	}
}

Pair<ShaderRD *, RID> SceneShaderForwardMobile::ShaderData::get_native_shader_and_version() const {
	if (version.is_valid()) {
		return { &SceneShaderForwardMobile::singleton->shader, version };
	} else {
		return {};
	}
}

void SceneShaderForwardMobile::ShaderData::_create_pipeline(PipelineKey p_pipeline_key) {
	RID pipeline = create_native_pipeline(p_pipeline_key);
	if (pipeline.is_valid()) {
		pipeline_hash_map.add_compiled_pipeline(p_pipeline_key.hash(), pipeline);
	}
}

Error SceneShaderForwardMobile::ShaderData::get_external_pipeline_key(const RendererRD::ExternalPacketPipelineRequest &request, RSE::PrimitiveType p_primitive,
		bool p_instance192, bool p_indexed144, bool p_transparent, PipelineKey &r_key, bool p_instance64) {
	using namespace RendererRD;
	if (request.backend != ExternalPacketPipelineRequest::Backend::MOBILE || request.view_count != 1 ||
			request.version >= SceneShaderForwardMobile::SHADER_VERSION_MAX || p_primitive >= RSE::PRIMITIVE_MAX ||
			(p_instance64 && (!p_instance192 || p_indexed144))) {
		return ERR_INVALID_PARAMETER;
	}
	PipelineKey key = {};
	key.version = static_cast<SceneShaderForwardMobile::ShaderVersion>(request.version);
	key.framebuffer_format_id = request.framebuffer_format;
	key.primitive_type = p_primitive;
	key.wireframe = request.wireframe;
	key.instance192 = p_instance192;
	key.instance64 = p_instance64;
	key.indexed144 = p_indexed144;
	constexpr uint32_t kAllowedColorFlags =
			SceneShaderForwardMobile::EXTERNAL_COLOR_FLAG_UBERSHADER |
			SceneShaderForwardMobile::EXTERNAL_COLOR_FLAG_HALF_RES_ADD_ZERO_ALPHA;
	if (request.color_flags & ~kAllowedColorFlags) {
		return ERR_INVALID_PARAMETER;
	}
	const bool use_ubershader = (request.color_flags & SceneShaderForwardMobile::EXTERNAL_COLOR_FLAG_UBERSHADER) != 0;
	key.ubershader = use_ubershader;
	key.half_res_add_zero_alpha = (request.color_flags & SceneShaderForwardMobile::EXTERNAL_COLOR_FLAG_HALF_RES_ADD_ZERO_ALPHA) != 0 &&
			blend_mode == BLEND_MODE_ADD;
	if (use_ubershader) {
		key.shader_specialization = {};
	} else {
		key.shader_specialization.packed_0 = request.specialization[0];
		key.shader_specialization.packed_1 = request.specialization[1];
	}

	const bool color = request.pass == ExternalPacketPass::OPAQUE || request.pass == ExternalPacketPass::TRANSPARENT || request.pass == ExternalPacketPass::PROBE;
	if (color) {
		if (!SceneShaderForwardMobile::ShaderData::external_color_version_supported(key.version, p_transparent)) {
			return ERR_INVALID_PARAMETER;
		}
	} else if (request.pass == ExternalPacketPass::MOTION) {
		if (p_transparent || (key.version != SceneShaderForwardMobile::SHADER_VERSION_MOTION_VECTORS && key.version != SceneShaderForwardMobile::SHADER_VERSION_MOTION_VECTORS_MULTIVIEW)) {
			return ERR_INVALID_PARAMETER;
		}
	} else if (key.version != SceneShaderForwardMobile::SHADER_VERSION_SHADOW_PASS && key.version != SceneShaderForwardMobile::SHADER_VERSION_SHADOW_PASS_DP) {
		return ERR_INVALID_PARAMETER;
	}
	if (!use_ubershader) {
		static_assert(sizeof(key.shader_specialization.packed_2) == sizeof(request.specialization[2]));
		memcpy(&key.shader_specialization.packed_2, &request.specialization[2], sizeof(request.specialization[2]));
	}
	key.render_pass = request.subpass;
	const auto cull = request.pass == ExternalPacketPass::SHADOW && request.double_sided_shadow ? SceneShaderForwardMobile::ShaderData::CULL_VARIANT_DOUBLE_SIDED : (request.reverse_cull ? SceneShaderForwardMobile::ShaderData::CULL_VARIANT_REVERSED : SceneShaderForwardMobile::ShaderData::CULL_VARIANT_NORMAL);
	key.cull_mode = get_cull_mode_from_cull_variant(cull);
	r_key = key;
	return OK;
}

SceneShaderForwardMobile::ShaderData::NativePipelineValueState SceneShaderForwardMobile::ShaderData::_build_native_pipeline_value_state(
		PipelineKey p_pipeline_key, RD::TextureSamples p_samples, bool p_emulate_point_size, bool p_depth_prepass) const {
	RD::PipelineColorBlendState::Attachment blend_attachment = blend_mode_to_blend_attachment(BlendMode(blend_mode));
	if (p_pipeline_key.half_res_add_zero_alpha && blend_mode == BLEND_MODE_ADD) {
		// Exact Porter-Duff Over+Plus monoid inside the unified premultiplied half-res RGBA16F
		// buffer: keep RGB additive (SRC_ALPHA, ONE) while preserving destination alpha (ZERO, ONE)
		// so subsequent bilateral premul composite adds light without darkening background pixels.
		blend_attachment.src_alpha_blend_factor = RD::BLEND_FACTOR_ZERO;
		blend_attachment.dst_alpha_blend_factor = RD::BLEND_FACTOR_ONE;
	}
	RD::PipelineColorBlendState blend_state_blend;
	blend_state_blend.attachments.push_back(blend_attachment);
	RD::PipelineColorBlendState blend_state_opaque = RD::PipelineColorBlendState::create_disabled(1);
	RD::PipelineColorBlendState blend_state_opaque_specular = RD::PipelineColorBlendState::create_disabled(2);
	RD::PipelineColorBlendState blend_state_depth_normal_roughness = RD::PipelineColorBlendState::create_disabled(1);
	RD::PipelineColorBlendState blend_state_depth_normal_roughness_giprobe = RD::PipelineColorBlendState::create_disabled(2);

	//update pipelines

	RD::PipelineDepthStencilState depth_stencil_state;

	if (depth_test != DEPTH_TEST_DISABLED) {
		depth_stencil_state.enable_depth_test = true;
		depth_stencil_state.enable_depth_write = depth_draw != DEPTH_DRAW_DISABLED ? true : false;
		depth_stencil_state.depth_compare_operator = RD::COMPARE_OP_GREATER_OR_EQUAL;

		if (depth_test == DEPTH_TEST_ENABLED_INVERTED) {
			depth_stencil_state.depth_compare_operator = RD::COMPARE_OP_LESS;
		}
	}

	RD::RenderPrimitive primitive_rd_table[RSE::PRIMITIVE_MAX] = {
		RD::RENDER_PRIMITIVE_POINTS,
		RD::RENDER_PRIMITIVE_LINES,
		RD::RENDER_PRIMITIVE_LINESTRIPS,
		RD::RENDER_PRIMITIVE_TRIANGLES,
		RD::RENDER_PRIMITIVE_TRIANGLE_STRIPS,
	};

	depth_stencil_state.enable_stencil = stencil_enabled;
	if (stencil_enabled) {
		static const RD::CompareOperator stencil_compare_rd_table[STENCIL_COMPARE_MAX] = {
			RD::COMPARE_OP_LESS,
			RD::COMPARE_OP_EQUAL,
			RD::COMPARE_OP_LESS_OR_EQUAL,
			RD::COMPARE_OP_GREATER,
			RD::COMPARE_OP_NOT_EQUAL,
			RD::COMPARE_OP_GREATER_OR_EQUAL,
			RD::COMPARE_OP_ALWAYS,
		};

		// Reserve stencil bit 0x80 for FloraTileVis hardware Early-Stencil tile skipping.
		uint32_t stencil_mask = 0x7F;

		RD::PipelineDepthStencilState::StencilOperationState op;
		op.fail = RD::STENCIL_OP_KEEP;
		op.pass = RD::STENCIL_OP_KEEP;
		op.depth_fail = RD::STENCIL_OP_KEEP;
		op.compare = stencil_compare_rd_table[stencil_compare];
		op.compare_mask = 0;
		op.write_mask = 0;
		op.reference = stencil_reference;

		if (stencil_flags & STENCIL_FLAG_READ) {
			op.compare_mask = stencil_mask;
		}

		if (stencil_flags & STENCIL_FLAG_WRITE) {
			op.pass = RD::STENCIL_OP_REPLACE;
			op.write_mask = stencil_mask;
		}

		if (stencil_flags & STENCIL_FLAG_WRITE_DEPTH_FAIL) {
			op.depth_fail = RD::STENCIL_OP_REPLACE;
			op.write_mask = stencil_mask;
		}

		depth_stencil_state.front_op = op;
		depth_stencil_state.back_op = op;
	}

	const bool emulate_point_size_flag = uses_point_size && p_emulate_point_size;

	RD::RenderPrimitive primitive_rd;
	if (uses_point_size) {
		primitive_rd = emulate_point_size_flag ? RD::RENDER_PRIMITIVE_TRIANGLES : RD::RENDER_PRIMITIVE_POINTS;
	} else {
		primitive_rd = primitive_rd_table[p_pipeline_key.primitive_type];
	}

	RD::PipelineRasterizationState raster_state;
	// Compact Instance64 records always have flags == 1u (non-mirrored positive winding), so
	// non-ubershader pipelines can use hardware backface culling and preserve Early-Z / LRZ / HSR.
	raster_state.cull_mode = ((p_pipeline_key.instance192 && !p_pipeline_key.instance64) || p_pipeline_key.ubershader) ? RD::POLYGON_CULL_DISABLED : p_pipeline_key.cull_mode;
	raster_state.wireframe = wireframe || p_pipeline_key.wireframe;

	RD::PipelineMultisampleState multisample_state;
	multisample_state.sample_count = p_samples;

	RD::PipelineColorBlendState blend_state;
	if (uses_alpha || uses_blend_alpha) {
		// These flags should only go through if we have some form of MSAA.
		if (alpha_antialiasing_mode == ALPHA_ANTIALIASING_ALPHA_TO_COVERAGE) {
			multisample_state.enable_alpha_to_coverage = true;
		} else if (alpha_antialiasing_mode == ALPHA_ANTIALIASING_ALPHA_TO_COVERAGE_AND_TO_ONE) {
			multisample_state.enable_alpha_to_coverage = true;
			multisample_state.enable_alpha_to_one = true;
		}

		if (p_pipeline_key.version >= SHADER_VERSION_REACTIVE || p_pipeline_key.version == SHADER_VERSION_COLOR_PASS || p_pipeline_key.version == SHADER_VERSION_COLOR_PASS_MULTIVIEW || p_pipeline_key.version == SHADER_VERSION_LIGHTMAP_COLOR_PASS || p_pipeline_key.version == SHADER_VERSION_LIGHTMAP_COLOR_PASS_MULTIVIEW) {
			blend_state = blend_state_blend;
			if (depth_draw == DEPTH_DRAW_OPAQUE && !uses_alpha_clip) {
				// Alpha does not write to depth.
				depth_stencil_state.enable_depth_write = false;
			}
		} else if (p_pipeline_key.version == SHADER_VERSION_MOTION_VECTORS || p_pipeline_key.version == SHADER_VERSION_MOTION_VECTORS_MULTIVIEW) {
			blend_state = blend_state_opaque;
		} else if (p_pipeline_key.version == SHADER_VERSION_SHADOW_PASS || p_pipeline_key.version == SHADER_VERSION_SHADOW_PASS_MULTIVIEW || p_pipeline_key.version == SHADER_VERSION_SHADOW_PASS_DP) {
			// Contains nothing.
		} else if (p_pipeline_key.version == SHADER_VERSION_DEPTH_PASS_WITH_MATERIAL) {
			// Writes to normal and roughness in opaque way.
			blend_state = RD::PipelineColorBlendState::create_disabled(5);
		} else {
			// Do not use this version (error case).
		}
	} else {
		if (p_pipeline_key.version >= SHADER_VERSION_REACTIVE || p_pipeline_key.version == SHADER_VERSION_COLOR_PASS || p_pipeline_key.version == SHADER_VERSION_COLOR_PASS_MULTIVIEW || p_pipeline_key.version == SHADER_VERSION_LIGHTMAP_COLOR_PASS || p_pipeline_key.version == SHADER_VERSION_LIGHTMAP_COLOR_PASS_MULTIVIEW || p_pipeline_key.version == SHADER_VERSION_MOTION_VECTORS || p_pipeline_key.version == SHADER_VERSION_MOTION_VECTORS_MULTIVIEW) {
			blend_state = blend_state_opaque;
		} else if (p_pipeline_key.version == SHADER_VERSION_SHADOW_PASS || p_pipeline_key.version == SHADER_VERSION_SHADOW_PASS_MULTIVIEW || p_pipeline_key.version == SHADER_VERSION_SHADOW_PASS_DP) {
			// Contains nothing.
		} else if (p_pipeline_key.version == SHADER_VERSION_DEPTH_PASS_WITH_MATERIAL) {
			// Writes to normal and roughness in opaque way.
			blend_state = RD::PipelineColorBlendState::create_disabled(5);
		} else {
			// Unknown pipeline version.
		}
	}

	if (p_pipeline_key.version >= SHADER_VERSION_COLOR_FOG_MASK && p_pipeline_key.version < SHADER_VERSION_REACTIVE) {
		// These variants are only used by opaque/alpha-clipped surfaces.
		blend_state = RD::PipelineColorBlendState::create_disabled(2);
	}

	// Convert the specialization from the key to pipeline specialization constants.
	if (p_pipeline_key.version >= SHADER_VERSION_SEPARATE_TRANSLUCENCY) {
		// The composite adds accumulated color and multiplies the scene by remaining transmittance.
		blend_attachment.enable_blend = true;
		blend_attachment.src_alpha_blend_factor = RD::BLEND_FACTOR_ONE;
		blend_attachment.dst_alpha_blend_factor = RD::BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
		blend_state.attachments.clear();
		blend_state.attachments.push_back(blend_attachment);
		RD::PipelineColorBlendState::Attachment transmittance;
		transmittance.enable_blend = true;
		transmittance.src_color_blend_factor = RD::BLEND_FACTOR_ZERO;
		transmittance.dst_color_blend_factor = blend_mode == BLEND_MODE_ADD ? RD::BLEND_FACTOR_ONE : RD::BLEND_FACTOR_SRC_COLOR;
		blend_state.attachments.push_back(transmittance);
		depth_stencil_state.enable_depth_write = false;
	} else if (p_pipeline_key.version >= SHADER_VERSION_REACTIVE) {
		RD::PipelineColorBlendState::Attachment coverage;
		coverage.enable_blend = true;
		coverage.src_color_blend_factor = RD::BLEND_FACTOR_ONE;
		coverage.dst_color_blend_factor = RD::BLEND_FACTOR_ONE;
		coverage.color_blend_op = RD::BLEND_OP_MAXIMUM;
		coverage.src_alpha_blend_factor = RD::BLEND_FACTOR_ONE;
		coverage.dst_alpha_blend_factor = RD::BLEND_FACTOR_ONE;
		coverage.alpha_blend_op = RD::BLEND_OP_MAXIMUM;
		blend_state.attachments.push_back(coverage);
	}
	Vector<RD::PipelineSpecializationConstant> specialization_constants;
	RD::PipelineSpecializationConstant sc;
	sc.constant_id = 0;
	sc.int_value = p_pipeline_key.shader_specialization.packed_0;
	sc.type = RD::PIPELINE_SPECIALIZATION_CONSTANT_TYPE_INT;
	specialization_constants.push_back(sc);

	sc.constant_id = 1;
	sc.int_value = p_pipeline_key.shader_specialization.packed_1;
	sc.type = RD::PIPELINE_SPECIALIZATION_CONSTANT_TYPE_INT;
	specialization_constants.push_back(sc);

	sc.constant_id = 2;
	sc.float_value = p_pipeline_key.shader_specialization.packed_2;
	sc.type = RD::PIPELINE_SPECIALIZATION_CONSTANT_TYPE_FLOAT;
	specialization_constants.push_back(sc);

	sc = {}; // Sanitize value bits. "bool_value" only assigns 8 bits and keeps the remaining bits intact.
	sc.constant_id = 3;
	sc.bool_value = emulate_point_size_flag;
	sc.type = RD::PIPELINE_SPECIALIZATION_CONSTANT_TYPE_BOOL;
	specialization_constants.push_back(sc);

	if (p_pipeline_key.instance192) {
		sc = {};
		sc.constant_id = 4;
		sc.int_value = uint32_t(p_pipeline_key.cull_mode);
		sc.type = RD::PIPELINE_SPECIALIZATION_CONSTANT_TYPE_INT;
		specialization_constants.push_back(sc);
		sc = {};
		sc.constant_id = 5;
		sc.bool_value = p_pipeline_key.primitive_type == RSE::PRIMITIVE_TRIANGLES || p_pipeline_key.primitive_type == RSE::PRIMITIVE_TRIANGLE_STRIP;
		sc.type = RD::PIPELINE_SPECIALIZATION_CONSTANT_TYPE_BOOL;
		specialization_constants.push_back(sc);
		if (p_pipeline_key.instance64) {
			sc = {};
			sc.constant_id = 6;
			sc.bool_value = true;
			sc.type = RD::PIPELINE_SPECIALIZATION_CONSTANT_TYPE_BOOL;
			specialization_constants.push_back(sc);
		}
	}

	NativePipelineValueState state;
	state.primitive = primitive_rd;
	state.raster = raster_state;
	state.multisample = multisample_state;
	state.depth_stencil = depth_stencil_state;
	state.blend = blend_state;
	state.specialization = specialization_constants;
	return state;
}

Error SceneShaderForwardMobile::ShaderData::get_external_pipeline_value_plan(const RendererRD::ExternalPacketPipelineRequest &request, RSE::PrimitiveType p_primitive,
		bool p_instance192, bool p_indexed144, RID p_expected_ready_shader,
		const RendererRD::MeshStorage::NativeSurfaceHold &p_source, NativePipelineValuePlan &r_plan, bool p_recipe_static_set1, bool p_instance64) {
	auto *rd = RD::get_singleton();
	if (!rd || !rd->native_immutable_is_render_thread()) {
		return ERR_UNAUTHORIZED;
	}
	if (uint32_t(p_primitive) >= uint32_t(RSE::PRIMITIVE_MAX)) {
		return ERR_INVALID_PARAMETER;
	}
	if (p_instance192 == p_indexed144 || p_indexed144 != p_source.is_external() ||
			(p_instance192 && !instance192_shader_supported()) || uses_point_size || uses_particle_trails) {
		return ERR_UNAVAILABLE;
	}
	PipelineKey key = {};
	const Error keyed = get_external_pipeline_key(request, p_primitive, p_instance192, p_indexed144, uses_alpha_pass(), key, p_instance64);
	if (keyed != OK) {
		return keyed;
	}
	if (key.instance192 && key.cull_mode > RD::POLYGON_CULL_BACK) {
		return ERR_INVALID_PARAMETER;
	}
	RID ready;
	uint64_t mask = 0;
	Error observed = OK;
	if (p_recipe_static_set1) {
		if (key.version != SHADER_VERSION_COLOR_PASS || key.ubershader || p_indexed144 || !p_instance192) {
			return ERR_UNAVAILABLE;
		}
		observed = get_native_recipe_shader_variant_if_ready(ready, mask);
	} else {
		observed = get_native_shader_if_ready(key.version, key.ubershader, p_indexed144, p_instance192, ready, mask);
	}
	if (observed != OK) {
		return observed;
	}
	if (p_expected_ready_shader.is_null() || ready != p_expected_ready_shader) {
		return ERR_INVALID_DATA;
	}
	// Derive from the actual retained Mesh source for this exact ready mask.
	// A copied plan alone is scratch, never proof of source ownership.
	RendererRD::MeshStorage::NativeVertexArrayPlan geometry;
	const bool input_motion_vectors = p_indexed144 && request.pass == RendererRD::ExternalPacketPass::MOTION;
	const Error planned = RendererRD::MeshStorage::mesh_surface_hold_plan_vertex_array(p_source, mask, input_motion_vectors, false, 0, geometry);
	if (planned != OK) {
		return planned;
	}
	key.vertex_format_id = geometry.existing_vertex_format;
	NativePipelineValuePlan plan;
	plan.key = key;
	plan.native_shader = ready;
	plan.input_mask = mask;
	plan.geometry = std::move(geometry);
	plan.state = _build_native_pipeline_value_state(key,
			rd->framebuffer_format_get_texture_samples(key.framebuffer_format_id, 0),
			SceneShaderForwardMobile::singleton->emulate_point_size, false);
	r_plan = std::move(plan);
	return OK;
}

RID SceneShaderForwardMobile::ShaderData::create_native_pipeline_checked(PipelineKey p_pipeline_key, const NativePipelineValuePlan &p_observed, const RendererRD::NativePipelineFactorySink &p_sink, Error &r_factory_error) {
	if (!p_sink.create) {
		r_factory_error = ERR_UNCONFIGURED;
		return RID();
	}
	if ((p_observed.key.version != p_pipeline_key.version ||
				p_observed.key.framebuffer_format_id != p_pipeline_key.framebuffer_format_id ||
				p_observed.key.primitive_type != p_pipeline_key.primitive_type ||
				p_observed.key.cull_mode != p_pipeline_key.cull_mode ||
				p_observed.key.wireframe != p_pipeline_key.wireframe ||
				p_observed.key.ubershader != p_pipeline_key.ubershader ||
				p_observed.key.instance192 != p_pipeline_key.instance192 ||
				p_observed.key.instance64 != p_pipeline_key.instance64 ||
				p_observed.key.indexed144 != p_pipeline_key.indexed144 ||
				p_observed.key.shader_specialization.packed_0 != p_pipeline_key.shader_specialization.packed_0 ||
				p_observed.key.shader_specialization.packed_1 != p_pipeline_key.shader_specialization.packed_1 ||
				memcmp(&p_observed.key.shader_specialization.packed_2, &p_pipeline_key.shader_specialization.packed_2, sizeof(p_pipeline_key.shader_specialization.packed_2)) != 0 ||
				p_observed.key.render_pass != p_pipeline_key.render_pass)) {
		r_factory_error = ERR_INVALID_DATA;
		return RID();
	}
	if (p_pipeline_key.instance192 && p_pipeline_key.cull_mode > RD::POLYGON_CULL_BACK) {
		r_factory_error = ERR_INVALID_PARAMETER;
		ERR_FAIL_COND_V(p_pipeline_key.instance192 && p_pipeline_key.cull_mode > RD::POLYGON_CULL_BACK, RID());
	}
#if PRINT_PIPELINE_COMPILATION_KEYS
	print_line(
			"HASH:", p_pipeline_key.hash(),
			"VERSION:", version,
			"VERTEX:", p_pipeline_key.vertex_format_id,
			"FRAMEBUFFER:", p_pipeline_key.framebuffer_format_id,
			"CULL:", p_pipeline_key.cull_mode,
			"PRIMITIVE:", p_pipeline_key.primitive_type,
			"VERSION:", p_pipeline_key.version,
			"SPEC PACKED #0:", p_pipeline_key.shader_specialization.packed_0,
			"SPEC PACKED #1:", p_pipeline_key.shader_specialization.packed_1,
			"SPEC PACKED #2:", p_pipeline_key.shader_specialization.packed_2,
			"RENDER PASS:", p_pipeline_key.render_pass,
			"WIREFRAME:", p_pipeline_key.wireframe);
#endif

	const auto &state = p_observed.state;
	const auto &primitive_rd = state.primitive;
	const auto &raster_state = state.raster;
	const auto &multisample_state = state.multisample;
	const auto &depth_stencil_state = state.depth_stencil;
	const auto &blend_state = state.blend;
	const auto &specialization_constants = state.specialization;

	RID shader_rid;
	uint64_t input_mask = 0;
	const Error ready = get_native_shader_if_ready(p_pipeline_key.version, p_pipeline_key.ubershader, p_pipeline_key.indexed144, p_pipeline_key.instance192, shader_rid, input_mask);
	if (ready != OK) {
		r_factory_error = ready;
		return RID();
	}
	if ((shader_rid != p_observed.native_shader || input_mask != p_observed.input_mask)) {
		r_factory_error = ERR_INVALID_DATA;
		return RID();
	}
	if (shader_rid.is_null()) {
		r_factory_error = ERR_INVALID_DATA;
		ERR_FAIL_COND_V(shader_rid.is_null(), RID());
	}
	const RendererRD::NativePipelineFactoryInput input{ shader_rid, p_pipeline_key.framebuffer_format_id, p_pipeline_key.vertex_format_id,
		primitive_rd, raster_state, multisample_state, depth_stencil_state, blend_state, 0, p_pipeline_key.render_pass, specialization_constants };
	RID pipeline = p_sink.create(p_sink.owner, input, r_factory_error);
	// The sink owns every factory prefix and its Error after entry. A null
	// result cannot report success; never discard a valid retained root.
	if (pipeline.is_null() && r_factory_error == OK) {
		r_factory_error = ERR_CANT_CREATE;
	}

	// BUG-129: Transient ERR_BUSY from production pipeline factory is retried by caller.
	if (unlikely(pipeline.is_null() && r_factory_error == ERR_BUSY)) {
		return RID();
	}

	// Don't print error when it's expected.
	if (unlikely(pipeline.is_null() && RD::get_singleton()->get_driver_workarounds().dont_print_on_render_pipeline_creation_failure)) {
		return RID();
	}

	ERR_FAIL_COND_V(pipeline.is_null(), RID());

	return pipeline;
}

RID SceneShaderForwardMobile::ShaderData::create_native_pipeline(PipelineKey p_pipeline_key, RendererRD::ExternalPipelinePreparation *p_output, const NativePipelineValuePlan *p_observed) {
	ERR_FAIL_COND_V(p_observed && !p_output, RID());
	if (p_observed) {
		const RendererRD::NativePipelineFactorySink sink{ p_output,
			+[](void *owner, const RendererRD::NativePipelineFactoryInput &input, Error &r_factory_error) -> RID {
				auto &output = *static_cast<RendererRD::ExternalPipelinePreparation *>(owner);
				const RID pipeline = output._create_pipeline(input.shader, input.framebuffer_format, input.vertex_format,
						input.primitive, input.raster, input.multisample, input.depth_stencil, input.blend,
						input.dynamic_state, input.render_pass, input.specialization);
				r_factory_error = output.last_error;
				return pipeline;
			} };
		return create_native_pipeline_checked(p_pipeline_key, *p_observed, sink, p_output->last_error);
	}
	ERR_FAIL_COND_V(p_pipeline_key.instance192 && p_pipeline_key.cull_mode > RD::POLYGON_CULL_BACK, RID());
#if PRINT_PIPELINE_COMPILATION_KEYS
	print_line(
			"HASH:", p_pipeline_key.hash(),
			"VERSION:", version,
			"VERTEX:", p_pipeline_key.vertex_format_id,
			"FRAMEBUFFER:", p_pipeline_key.framebuffer_format_id,
			"CULL:", p_pipeline_key.cull_mode,
			"PRIMITIVE:", p_pipeline_key.primitive_type,
			"VERSION:", p_pipeline_key.version,
			"SPEC PACKED #0:", p_pipeline_key.shader_specialization.packed_0,
			"SPEC PACKED #1:", p_pipeline_key.shader_specialization.packed_1,
			"SPEC PACKED #2:", p_pipeline_key.shader_specialization.packed_2,
			"RENDER PASS:", p_pipeline_key.render_pass,
			"WIREFRAME:", p_pipeline_key.wireframe);
#endif

	const bool depth_prepass = false;
	const bool use_emulate_point_size = uses_point_size && SceneShaderForwardMobile::singleton->emulate_point_size;
	const auto samples = RD::get_singleton()->framebuffer_format_get_texture_samples(p_pipeline_key.framebuffer_format_id, 0);
	auto state = _build_native_pipeline_value_state(p_pipeline_key, samples, use_emulate_point_size, depth_prepass);
	const auto &primitive_rd = state.primitive;
	const auto &raster_state = state.raster;
	const auto &multisample_state = state.multisample;
	const auto &depth_stencil_state = state.depth_stencil;
	const auto &blend_state = state.blend;
	const auto &specialization_constants = state.specialization;

	RID shader_rid;
	if (p_output) {
		uint64_t input_mask = 0;
		const Error ready = get_native_shader_if_ready(p_pipeline_key.version, p_pipeline_key.ubershader, p_pipeline_key.indexed144, p_pipeline_key.instance192, shader_rid, input_mask);
		if (ready != OK) {
			p_output->last_error = ready;
			return RID();
		}
	} else {
		shader_rid = get_shader_variant(p_pipeline_key.version, p_pipeline_key.ubershader, p_pipeline_key.indexed144, p_pipeline_key.instance192);
	}
	ERR_FAIL_COND_V(shader_rid.is_null(), RID());

	RID pipeline = p_output ? p_output->_create_pipeline(shader_rid, p_pipeline_key.framebuffer_format_id, p_pipeline_key.vertex_format_id, primitive_rd, raster_state, multisample_state, depth_stencil_state, blend_state, 0, p_pipeline_key.render_pass, specialization_constants) : RD::get_singleton()->render_pipeline_create(shader_rid, p_pipeline_key.framebuffer_format_id, p_pipeline_key.vertex_format_id, primitive_rd, raster_state, multisample_state, depth_stencil_state, blend_state, 0, p_pipeline_key.render_pass, specialization_constants);

	// BUG-129: Transient ERR_BUSY from production pipeline factory is retried by caller.
	if (unlikely(pipeline.is_null() && p_output && p_output->last_error == ERR_BUSY)) {
		return RID();
	}

	// Don't print error when it's expected.
	if (unlikely(pipeline.is_null() && RD::get_singleton()->get_driver_workarounds().dont_print_on_render_pipeline_creation_failure)) {
		return RID();
	}

	ERR_FAIL_COND_V(pipeline.is_null(), RID());

	return pipeline;
}

bool SceneShaderForwardMobile::ShaderData::instance192_shader_supported() const {
#ifdef REAL_T_IS_DOUBLE
	return false;
#else
	return !uses_particle_trails && !uses_point_size && !writes_modelview_or_projection &&
			!uses_world_coordinates && !instance192_unqualified_vertex_modes;
#endif
}

RD::PolygonCullMode SceneShaderForwardMobile::ShaderData::get_cull_mode_from_cull_variant(CullVariant p_cull_variant) {
	const RD::PolygonCullMode cull_mode_rd_table[CULL_VARIANT_MAX][3] = {
		{ RD::POLYGON_CULL_DISABLED, RD::POLYGON_CULL_FRONT, RD::POLYGON_CULL_BACK },
		{ RD::POLYGON_CULL_DISABLED, RD::POLYGON_CULL_BACK, RD::POLYGON_CULL_FRONT },
		{ RD::POLYGON_CULL_DISABLED, RD::POLYGON_CULL_DISABLED, RD::POLYGON_CULL_DISABLED }
	};

	return cull_mode_rd_table[p_cull_variant][cull_mode];
}

void SceneShaderForwardMobile::ShaderData::_clear_vertex_input_mask_cache() {
	for (uint32_t i = 0; i < VERTEX_INPUT_MASKS_SIZE; i++) {
		vertex_input_masks[i].store(0);
	}
}

Error SceneShaderForwardMobile::ShaderData::get_native_shader_if_ready(ShaderVersion p_shader_version, bool p_ubershader, bool p_indexed144, bool p_instance192, RID &r_shader, uint64_t &r_input_mask) const {
	if (p_shader_version < 0 || p_shader_version >= SHADER_VERSION_MAX || (p_indexed144 && p_instance192)) {
		return ERR_INVALID_PARAMETER;
	}
	if (p_instance192 && !instance192_shader_supported()) {
		return ERR_UNAVAILABLE;
	}
	Error err = ERR_UNAVAILABLE;
	SceneShaderForwardMobile *s = nullptr;
	int variant_idx = -1;
	{
		MutexLock lock(SceneShaderForwardMobile::singleton_mutex);
		s = SceneShaderForwardMobile::singleton;
		if (!s || version.is_null()) {
			return ERR_UNAVAILABLE;
		}
		const uint32_t fp16_idx = s->use_fp16 ? 1u : 0u;
		const uint32_t shader_index = p_shader_version + (fp16_idx ? SHADER_VERSION_MAX * 2 : 0) + (p_ubershader ? SHADER_VERSION_MAX : 0);
		if (p_instance192) {
			if (int64_t(shader_index) >= s->instance192_shader_variants.size()) {
				return ERR_UNAVAILABLE;
			}
			variant_idx = s->instance192_shader_variants[shader_index];
		} else if (p_indexed144) {
			if (int64_t(shader_index) >= s->indexed144_shader_variants.size()) {
				return ERR_UNAVAILABLE;
			}
			variant_idx = s->indexed144_shader_variants[shader_index];
		} else {
			variant_idx = int(shader_index);
		}
		if (variant_idx < 0) {
			return ERR_UNAVAILABLE;
		}
	}
	err = s->shader.version_get_native_shader_if_ready(version, variant_idx, r_shader, r_input_mask);
	if (err == OK && r_shader.is_valid()) {
		if (RD *rd = RD::get_singleton()) {
			(void)rd->shader_prewarm_rid_async(r_shader);
		}
	}
	return err;
}

Error SceneShaderForwardMobile::ShaderData::get_native_recipe_shader_variant_if_ready(RID &r_shader, uint64_t &r_input_mask) const {
	if (!instance192_shader_supported()) {
		return ERR_UNAVAILABLE;
	}
	Error err = ERR_UNAVAILABLE;
	SceneShaderForwardMobile *s = nullptr;
	int variant_idx = -1;
	{
		MutexLock lock(SceneShaderForwardMobile::singleton_mutex);
		s = SceneShaderForwardMobile::singleton;
		if (!s || version.is_null()) {
			return ERR_UNAVAILABLE;
		}
		const uint32_t fp16_idx = s->use_fp16 ? 1u : 0u;
		variant_idx = s->native_recipe_shader_variants[fp16_idx];
		if (variant_idx < 0) {
			return ERR_UNAVAILABLE;
		}
	}
	err = s->shader.version_get_native_shader_if_ready(version, variant_idx, r_shader, r_input_mask);
	if (err == OK && r_shader.is_valid()) {
		if (RD *rd = RD::get_singleton()) {
			(void)rd->shader_prewarm_rid_async(r_shader);
		}
	}
	return err;
}

RID SceneShaderForwardMobile::ShaderData::warm_native_recipe_shader_variant() const {
	ERR_FAIL_COND_V(!instance192_shader_supported(), RID());
	if (version.is_valid()) {
		SceneShaderForwardMobile *s = nullptr;
		int group_idx = -1;
		int variant_idx = -1;
		{
			MutexLock lock(SceneShaderForwardMobile::singleton_mutex);
			s = SceneShaderForwardMobile::singleton;
			ERR_FAIL_NULL_V(s, RID());
			const uint32_t fp16_idx = s->use_fp16 ? 1u : 0u;
			group_idx = s->native_recipe_shader_groups[fp16_idx];
			variant_idx = s->native_recipe_shader_variants[fp16_idx];
			ERR_FAIL_COND_V(group_idx < 0 || variant_idx < 0, RID());
		}
		// Never hold singleton_mutex across ShaderRD::version_get_shader(), which waits on WorkerThreadPool.
		s->shader.version_enable_group(version, group_idx);
		RID shader_rid = s->shader.version_get_shader(version, variant_idx);
		if (shader_rid.is_valid()) {
			if (RD *rd = RD::get_singleton()) {
				(void)rd->shader_prewarm_rid_async(shader_rid);
			}
		}
		return shader_rid;
	}
	return RID();
}

bool SceneShaderForwardMobile::is_external_shader_version_supported(ShaderVersion p_version) {
	switch (p_version) {
		case SHADER_VERSION_COLOR_PASS:
		case SHADER_VERSION_LIGHTMAP_COLOR_PASS:
		case SHADER_VERSION_COLOR_FOG_MASK:
		case SHADER_VERSION_LIGHTMAP_FOG_MASK:
		case SHADER_VERSION_SHADOW_PASS:
		case SHADER_VERSION_SHADOW_PASS_DP:
		case SHADER_VERSION_MOTION_VECTORS:
		case SHADER_VERSION_REACTIVE:
		case SHADER_VERSION_REACTIVE_LIGHTMAP:
		case SHADER_VERSION_SEPARATE_TRANSLUCENCY:
		case SHADER_VERSION_SEPARATE_TRANSLUCENCY_LIGHTMAP:
			return true;
		default:
			return false;
	}
}

void SceneShaderForwardMobile::ShaderData::kick_shader_variant(ShaderVersion p_shader_version, bool p_ubershader, bool p_indexed144, bool p_instance192) const {
	ERR_FAIL_COND(p_shader_version < 0 || p_shader_version >= SHADER_VERSION_MAX);
	ERR_FAIL_COND(p_indexed144 && p_instance192);
	ERR_FAIL_COND(p_instance192 && !instance192_shader_supported());
	if (!version.is_valid()) {
		return;
	}
	SceneShaderForwardMobile *s = nullptr;
	int group = -1;
	{
		MutexLock lock(SceneShaderForwardMobile::singleton_mutex);
		s = SceneShaderForwardMobile::singleton;
		ERR_FAIL_NULL(s);
		const uint32_t fp16_idx = s->use_fp16 ? 1u : 0u;
		const uint32_t shader_index = p_shader_version + (fp16_idx ? SHADER_VERSION_MAX * 2 : 0) + (p_ubershader ? SHADER_VERSION_MAX : 0);
		if (p_instance192) {
			ERR_FAIL_COND(int64_t(shader_index) >= s->instance192_shader_groups.size());
			group = s->instance192_shader_groups[shader_index];
		} else if (p_indexed144) {
			ERR_FAIL_COND(int64_t(shader_index) >= s->indexed144_shader_groups.size());
			group = s->indexed144_shader_groups[shader_index];
		} else if (int64_t(shader_index) < s->ordinary_shader_groups.size()) {
			group = s->ordinary_shader_groups[shader_index];
		}
	}
	if (group >= 0) {
		s->shader.version_enable_group(version, group);
	}
}

RID SceneShaderForwardMobile::ShaderData::get_shader_variant(ShaderVersion p_shader_version, bool p_ubershader, bool p_indexed144, bool p_instance192) const {
	ERR_FAIL_COND_V(p_shader_version < 0 || p_shader_version >= SHADER_VERSION_MAX, RID());
	ERR_FAIL_COND_V(p_indexed144 && p_instance192, RID());
	ERR_FAIL_COND_V(p_instance192 && !instance192_shader_supported(), RID());
	if (version.is_valid()) {
		SceneShaderForwardMobile *s = nullptr;
		int group_to_enable = -1;
		uint32_t variant_to_get = 0;
		{
			MutexLock lock(SceneShaderForwardMobile::singleton_mutex);
			s = SceneShaderForwardMobile::singleton;
			ERR_FAIL_NULL_V(s, RID());
			const uint32_t fp16_idx = s->use_fp16 ? 1u : 0u;
			uint32_t shader_index = p_shader_version + (fp16_idx ? SHADER_VERSION_MAX * 2 : 0) + (p_ubershader ? SHADER_VERSION_MAX : 0);
			if (p_instance192) {
				ERR_FAIL_COND_V(int64_t(shader_index) >= s->instance192_shader_variants.size(), RID());
				const int idx = s->instance192_shader_variants[shader_index];
				group_to_enable = s->instance192_shader_groups[shader_index];
				ERR_FAIL_COND_V(idx < 0 || group_to_enable < 0, RID());
				variant_to_get = uint32_t(idx);
			} else if (p_indexed144) {
				ERR_FAIL_COND_V(int64_t(shader_index) >= s->indexed144_shader_variants.size(), RID());
				const int idx = s->indexed144_shader_variants[shader_index];
				group_to_enable = s->indexed144_shader_groups[shader_index];
				ERR_FAIL_COND_V(idx < 0 || group_to_enable < 0, RID());
				variant_to_get = uint32_t(idx);
			} else {
				if (int64_t(shader_index) < s->ordinary_shader_groups.size()) {
					group_to_enable = s->ordinary_shader_groups[shader_index];
				}
				variant_to_get = shader_index;
			}
		}
		// Never hold singleton_mutex across ShaderRD::version_get_shader(), which waits on WorkerThreadPool.
		if (group_to_enable >= 0) {
			s->shader.version_enable_group(version, group_to_enable);
		}
		RID shader_rid = s->shader.version_get_shader(version, variant_to_get);
		if (shader_rid.is_valid()) {
			if (RD *rd = RD::get_singleton()) {
				(void)rd->shader_prewarm_rid_async(shader_rid);
			}
		}
		return shader_rid;
	} else {
		return RID();
	}
}

uint64_t SceneShaderForwardMobile::ShaderData::get_vertex_input_mask(ShaderVersion p_shader_version, bool p_ubershader, bool p_indexed144, bool p_instance192) {
	ERR_FAIL_COND_V(p_indexed144 && p_instance192, 0);
	ERR_FAIL_COND_V(p_instance192 && !instance192_shader_supported(), 0);
	// Vertex input masks require knowledge of the shader. Since querying the shader can be expensive due to high contention and the necessary mutex, we cache the result instead.
	// It is intentional for the range of the input masks to be different than the versions available in the shaders as it'll only ever use the regular variants or the FP16 ones.
	uint32_t input_mask_index = p_shader_version + (p_ubershader ? SHADER_VERSION_MAX : 0) + (p_instance192 ? SHADER_VERSION_MAX * 4 : p_indexed144 ? SHADER_VERSION_MAX * 2
																																					: 0);
	uint64_t input_mask = vertex_input_masks[input_mask_index].load(std::memory_order_relaxed);
	if (input_mask == 0) {
		RID shader_rid = get_shader_variant(p_shader_version, p_ubershader, p_indexed144, p_instance192);
		ERR_FAIL_COND_V(shader_rid.is_null(), 0);

		input_mask = RD::get_singleton()->shader_get_vertex_input_attribute_mask(shader_rid);
		vertex_input_masks[input_mask_index].store(input_mask, std::memory_order_relaxed);
	}

	return input_mask;
}

bool SceneShaderForwardMobile::ShaderData::is_valid() const {
	if (version.is_valid()) {
		SceneShaderForwardMobile *s = nullptr;
		{
			MutexLock lock(SceneShaderForwardMobile::singleton_mutex);
			s = SceneShaderForwardMobile::singleton;
		}
		ERR_FAIL_NULL_V(s, false);
		return s->shader.version_is_valid(version);
	} else {
		return false;
	}
}

SceneShaderForwardMobile::ShaderData::ShaderData() :
		shader_list_element(this) {
	pipeline_hash_map.set_creation_object_and_function(this, &ShaderData::_create_pipeline);
	pipeline_hash_map.set_compilations(SceneShaderForwardMobile::singleton->pipeline_compilations, &SceneShaderForwardMobile::singleton_mutex);
}

SceneShaderForwardMobile::ShaderData::~ShaderData() {
	pipeline_hash_map.clear_pipelines();

	if (version.is_valid()) {
		SceneShaderForwardMobile *s = nullptr;
		{
			MutexLock lock(SceneShaderForwardMobile::singleton_mutex);
			s = SceneShaderForwardMobile::singleton;
		}
		ERR_FAIL_NULL(s);
		s->shader.version_free(version);
	}
}

RendererRD::MaterialStorage::ShaderData *SceneShaderForwardMobile::_create_shader_func() {
	MutexLock lock(SceneShaderForwardMobile::singleton_mutex);
	ShaderData *shader_data = memnew(ShaderData);
	singleton->shader_list.add(&shader_data->shader_list_element);
	return shader_data;
}

void SceneShaderForwardMobile::MaterialData::set_render_priority(int p_priority) {
	priority = p_priority - RSE::MATERIAL_RENDER_PRIORITY_MIN; //8 bits
}

void SceneShaderForwardMobile::MaterialData::set_next_pass(RID p_pass) {
	next_pass = p_pass;
}

bool SceneShaderForwardMobile::MaterialData::update_parameters(const HashMap<StringName, Variant> &p_parameters, bool p_uniform_dirty, bool p_textures_dirty) {
	if (shader_data->version.is_valid()) {
		RID base_shader = SceneShaderForwardMobile::singleton->shader.version_get_shader(shader_data->version, (SceneShaderForwardMobile::singleton->use_fp16 ? SHADER_VERSION_MAX * 2 : 0));
		MutexLock lock(SceneShaderForwardMobile::singleton_mutex);
		return update_parameters_uniform_set(p_parameters, p_uniform_dirty, p_textures_dirty, shader_data->uniforms, shader_data->ubo_offsets.ptr(), shader_data->texture_uniforms, shader_data->default_texture_params, shader_data->ubo_size, uniform_set, base_shader, RenderForwardMobile::MATERIAL_UNIFORM_SET, true, true);
	} else {
		return false;
	}
}

bool SceneShaderForwardMobile::MaterialData::update_retained_env_ubo(const HashMap<StringName, Variant> &p_parameters) {
	if (shader_data && shader_data->version.is_valid()) {
		MutexLock lock(SceneShaderForwardMobile::singleton_mutex);
		return update_retained_env_uniform_buffer(p_parameters, shader_data->uniforms, shader_data->ubo_offsets.ptr(), shader_data->ubo_size, true);
	}
	return false;
}

SceneShaderForwardMobile::MaterialData::~MaterialData() {
	free_parameters_uniform_set(uniform_set);
}

RendererRD::MaterialStorage::MaterialData *SceneShaderForwardMobile::_create_material_func(ShaderData *p_shader) {
	MaterialData *material_data = memnew(MaterialData);
	material_data->shader_data = p_shader;
	//update will happen later anyway so do nothing.
	return material_data;
}

/* Scene Shader */

SceneShaderForwardMobile *SceneShaderForwardMobile::singleton = nullptr;
Mutex SceneShaderForwardMobile::singleton_mutex;

SceneShaderForwardMobile::SceneShaderForwardMobile() {
	// there should be only one of these, contained within our RenderForwardMobile singleton.
	singleton = this;
}

void SceneShaderForwardMobile::init(const String p_defines) {
	RendererRD::MaterialStorage *material_storage = RendererRD::MaterialStorage::get_singleton();

	// Store whether the shader will prefer using the FP16 variant.
	use_fp16 = RD::get_singleton()->has_feature(RD::SUPPORTS_HALF_FLOAT);

	emulate_point_size = !RD::get_singleton()->has_feature(RD::SUPPORTS_POINT_SIZE);

	// Immutable samplers : create the shadow sampler to be passed when creating the pipeline.
	{
		RD::SamplerState sampler;
		sampler.mag_filter = RD::SAMPLER_FILTER_LINEAR;
		sampler.min_filter = RD::SAMPLER_FILTER_LINEAR;
		sampler.enable_compare = true;
		sampler.compare_op = RD::COMPARE_OP_GREATER;
		shadow_sampler = RD::get_singleton()->sampler_create(sampler);
	}

	/* SCENE SHADER */

	{
		Vector<ShaderRD::VariantDefine> shader_versions;
		ordinary_shader_groups.clear();
		indexed144_shader_groups.clear();
		instance192_shader_groups.clear();
		int next_lazy_group = SHADER_GROUP_MAX;

		auto push_ordinary_variant = [&](int p_group, const String &p_define, bool p_default_enabled) {
			ordinary_shader_groups.push_back(p_group);
			shader_versions.push_back(ShaderRD::VariantDefine(p_group, p_define, p_default_enabled));
		};

		for (uint32_t fp16 = 0; fp16 < 2; fp16++) {
			for (uint32_t ubershader = 0; ubershader < 2; ubershader++) {
				String base_define = fp16 ? "\n#define EXPLICIT_FP16\n" : "";
				int base_color_group = fp16 ? SHADER_GROUP_FP16 : SHADER_GROUP_FP32;
				int base_multiview_group = fp16 ? SHADER_GROUP_FP16_MULTIVIEW : SHADER_GROUP_FP32_MULTIVIEW;
				base_define += ubershader ? "\n#define UBERSHADER\n" : "";

				// Only non-ubershader COLOR_PASS belongs to the eager default group; all other passes
				// and ubershader variants live in 1-variant on-demand groups enabled by get_shader_variant().
				bool default_enabled = (uint32_t(use_fp16) == fp16) && !ubershader;
				push_ordinary_variant(ubershader ? next_lazy_group++ : base_color_group, base_define + "", default_enabled); // SHADER_VERSION_COLOR_PASS
				push_ordinary_variant(next_lazy_group++, base_define + "\n#define USE_LIGHTMAP\n", false); // SHADER_VERSION_LIGHTMAP_COLOR_PASS
				push_ordinary_variant(next_lazy_group++, base_define + "\n#define MODE_RENDER_DEPTH\n#define SHADOW_PASS\n", false); // SHADER_VERSION_SHADOW_PASS, should probably change this to MODE_RENDER_SHADOW because we don't have a depth pass here...
				push_ordinary_variant(next_lazy_group++, base_define + "\n#define MODE_RENDER_DEPTH\n#define MODE_DUAL_PARABOLOID\n#define SHADOW_PASS\n", false); // SHADER_VERSION_SHADOW_PASS_DP
				push_ordinary_variant(next_lazy_group++, base_define + "\n#define MODE_RENDER_DEPTH\n#define MODE_RENDER_MATERIAL\n", false); // SHADER_VERSION_DEPTH_PASS_WITH_MATERIAL
				push_ordinary_variant(next_lazy_group++, base_define + "\n#define MODE_RENDER_MOTION_VECTORS\n", false); // SHADER_VERSION_MOTION_VECTORS

				// Multiview versions of our shaders.
				push_ordinary_variant(ubershader ? next_lazy_group++ : base_multiview_group, base_define + "\n#define USE_MULTIVIEW\n", false); // SHADER_VERSION_COLOR_PASS_MULTIVIEW
				push_ordinary_variant(next_lazy_group++, base_define + "\n#define USE_MULTIVIEW\n#define USE_LIGHTMAP\n", false); // SHADER_VERSION_LIGHTMAP_COLOR_PASS_MULTIVIEW
				push_ordinary_variant(next_lazy_group++, base_define + "\n#define USE_MULTIVIEW\n#define MODE_RENDER_DEPTH\n#define SHADOW_PASS\n", false); // SHADER_VERSION_SHADOW_PASS_MULTIVIEW
				push_ordinary_variant(next_lazy_group++, base_define + "\n#define USE_MULTIVIEW\n#define MODE_RENDER_MOTION_VECTORS\n", false); // SHADER_VERSION_MOTION_VECTORS_MULTIVIEW
				push_ordinary_variant(next_lazy_group++, base_define + "\n#define DEFER_OPAQUE_FOG\n", false);
				push_ordinary_variant(next_lazy_group++, base_define + "\n#define DEFER_OPAQUE_FOG\n#define USE_LIGHTMAP\n", false);
				push_ordinary_variant(next_lazy_group++, base_define + "\n#define DEFER_OPAQUE_FOG\n#define USE_MULTIVIEW\n", false);
				push_ordinary_variant(next_lazy_group++, base_define + "\n#define DEFER_OPAQUE_FOG\n#define USE_MULTIVIEW\n#define USE_LIGHTMAP\n", false);
				push_ordinary_variant(next_lazy_group++, base_define + "\n#define WRITE_REACTIVE\n", false);
				push_ordinary_variant(next_lazy_group++, base_define + "\n#define WRITE_REACTIVE\n#define USE_LIGHTMAP\n", false);
				push_ordinary_variant(next_lazy_group++, base_define + "\n#define WRITE_REACTIVE\n#define USE_MULTIVIEW\n", false);
				push_ordinary_variant(next_lazy_group++, base_define + "\n#define WRITE_REACTIVE\n#define USE_LIGHTMAP\n#define USE_MULTIVIEW\n", false);
				push_ordinary_variant(next_lazy_group++, base_define + "\n#define SEPARATE_TRANSLUCENCY\n", false);
				push_ordinary_variant(next_lazy_group++, base_define + "\n#define SEPARATE_TRANSLUCENCY\n#define USE_LIGHTMAP\n", false);
				push_ordinary_variant(next_lazy_group++, base_define + "\n#define SEPARATE_TRANSLUCENCY\n#define USE_MULTIVIEW\n", false);
				push_ordinary_variant(next_lazy_group++, base_define + "\n#define SEPARATE_TRANSLUCENCY\n#define USE_LIGHTMAP\n#define USE_MULTIVIEW\n", false);
			}
		}

		Vector<RD::PipelineImmutableSampler> immutable_samplers;
		RD::PipelineImmutableSampler immutable_shadow_sampler;
		immutable_shadow_sampler.binding = 2;
		immutable_shadow_sampler.append_id(shadow_sampler);
		immutable_shadow_sampler.uniform_type = RenderingDeviceCommons::UNIFORM_TYPE_SAMPLER;
		immutable_samplers.push_back(immutable_shadow_sampler);
		const uint32_t ordinary_variant_count = shader_versions.size();
		DEV_ASSERT(ordinary_variant_count == uint32_t(SHADER_VERSION_MAX) * 4u);
		indexed144_shader_variants.resize(ordinary_variant_count);
		indexed144_shader_groups.resize(ordinary_variant_count);
		instance192_shader_variants.resize(ordinary_variant_count);
		instance192_shader_groups.resize(ordinary_variant_count);
		for (uint32_t i = 0; i < ordinary_variant_count; ++i) {
			indexed144_shader_variants.write[i] = -1;
			indexed144_shader_groups.write[i] = -1;
			instance192_shader_variants.write[i] = -1;
			instance192_shader_groups.write[i] = -1;
		}
		// Compact lazy variant groups ONLY for external-particle-relevant versions,
		// skipping impossible MULTIVIEW x INDEXED144/INSTANCE192 and DEPTH_PASS_WITH_MATERIAL entries.
		static const ShaderVersion kExternalVersions[] = {
			SHADER_VERSION_COLOR_PASS,
			SHADER_VERSION_LIGHTMAP_COLOR_PASS,
			SHADER_VERSION_COLOR_FOG_MASK,
			SHADER_VERSION_LIGHTMAP_FOG_MASK,
			SHADER_VERSION_SHADOW_PASS,
			SHADER_VERSION_SHADOW_PASS_DP,
			SHADER_VERSION_MOTION_VECTORS,
			SHADER_VERSION_REACTIVE,
			SHADER_VERSION_REACTIVE_LIGHTMAP,
			SHADER_VERSION_SEPARATE_TRANSLUCENCY,
			SHADER_VERSION_SEPARATE_TRANSLUCENCY_LIGHTMAP,
		};
		for (uint32_t fp16 = 0; fp16 < 2; ++fp16) {
			for (uint32_t ubershader = 0; ubershader < 2; ++ubershader) {
				const uint32_t base_offset = fp16 * SHADER_VERSION_MAX * 2 + ubershader * SHADER_VERSION_MAX;
				for (ShaderVersion sv : kExternalVersions) {
					const uint32_t ord_idx = base_offset + uint32_t(sv);
					const ShaderRD::VariantDefine ordinary = shader_versions[ord_idx];
					const int indexed_group = next_lazy_group++;
					indexed144_shader_groups.write[ord_idx] = indexed_group;
					indexed144_shader_variants.write[ord_idx] = shader_versions.size();
					shader_versions.push_back(ShaderRD::VariantDefine(indexed_group, String::utf8(ordinary.text.get_data()) + "\n#define USE_INDEXED144_VERTEX_INPUT\n", false));
				}
			}
		}

		// Register both non-ubershader and ubershader variants for ExternalOutput INSTANCE_192,
		// each in its own 1-variant on-demand group (matching SceneShaderAngeUnified layout).
		for (uint32_t fp16 = 0; fp16 < 2; ++fp16) {
			for (uint32_t ubershader = 0; ubershader < 2; ++ubershader) {
				const uint32_t base_offset = fp16 * SHADER_VERSION_MAX * 2 + ubershader * SHADER_VERSION_MAX;
				for (ShaderVersion sv : kExternalVersions) {
					const uint32_t ord_idx = base_offset + uint32_t(sv);
					const ShaderRD::VariantDefine ordinary = shader_versions[ord_idx];
					const int instance_group = next_lazy_group++;
					instance192_shader_groups.write[ord_idx] = instance_group;
					instance192_shader_variants.write[ord_idx] = shader_versions.size();
					shader_versions.push_back(ShaderRD::VariantDefine(instance_group, String::utf8(ordinary.text.get_data()) + "\n#define USE_INSTANCE192_OUTPUT\n", false));
				}
			}
		}

		// Native material qualification requires static set 1 (use_dynamic_buffers = false),
		// whereas live RenderForwardMobile draws bind dynamic set-1 ring buffers, so
		// native_recipe keeps its own dedicated 1-variant group per precision.
		for (uint32_t fp16_idx = 0; fp16_idx < 2; ++fp16_idx) {
			const uint32_t base_idx = SHADER_VERSION_COLOR_PASS + (fp16_idx ? SHADER_VERSION_MAX * 2 : 0);
			const ShaderRD::VariantDefine ordinary = shader_versions[base_idx];
			const int recipe_group = next_lazy_group++;
			native_recipe_shader_groups[fp16_idx] = recipe_group;
			native_recipe_shader_variants[fp16_idx] = shader_versions.size();
			shader_versions.push_back(ShaderRD::VariantDefine(recipe_group, String::utf8(ordinary.text.get_data()) + "\n#define USE_INSTANCE192_OUTPUT\n", false, false));
		}

		Vector<uint64_t> dynamic_buffers;
		dynamic_buffers.push_back(ShaderRD::DynamicBuffer::encode(RenderForwardMobile::RENDER_PASS_UNIFORM_SET, 0));
		dynamic_buffers.push_back(ShaderRD::DynamicBuffer::encode(RenderForwardMobile::RENDER_PASS_UNIFORM_SET, 1));
		shader.initialize(shader_versions, p_defines, immutable_samplers, dynamic_buffers);

		if (RendererCompositorRD::get_singleton()->is_xr_enabled()) {
			enable_multiview_shader_group();
		}
	}

	material_storage->shader_set_data_request_function(RendererRD::MaterialStorage::SHADER_TYPE_3D, _create_shader_funcs);
	material_storage->material_set_data_request_function(RendererRD::MaterialStorage::SHADER_TYPE_3D, _create_material_funcs);

	{
		//shader compiler
		ShaderCompiler::DefaultIdentifierActions actions;

		actions.renames["MODEL_MATRIX"] = "read_model_matrix";
		actions.renames["INV_MODEL_MATRIX"] = "read_inv_model_matrix";
		actions.renames["MODEL_NORMAL_MATRIX"] = "model_normal_matrix";
		actions.renames["VIEW_MATRIX"] = "read_view_matrix";
		actions.renames["INV_VIEW_MATRIX"] = "inv_view_matrix";
		actions.renames["PROJECTION_MATRIX"] = "projection_matrix";
		actions.renames["INV_PROJECTION_MATRIX"] = "inv_projection_matrix";
		actions.renames["MODELVIEW_MATRIX"] = "modelview";
		actions.renames["MODELVIEW_NORMAL_MATRIX"] = "modelview_normal";
		actions.renames["MAIN_CAM_INV_VIEW_MATRIX"] = "scene_data.main_cam_inv_view_matrix";

		actions.renames["VERTEX"] = "vertex";
		actions.renames["NORMAL"] = "normal_highp";
		actions.renames["TANGENT"] = "tangent_highp";
		actions.renames["BINORMAL"] = "binormal_highp";
		actions.renames["POSITION"] = "position";
		actions.renames["UV"] = "uv_interp";
		actions.renames["UV2"] = "uv2_interp";
		actions.renames["COLOR"] = "color_highp";
		actions.renames["POINT_SIZE"] = "point_size";
		actions.renames["INSTANCE_ID"] = "INSTANCE_INDEX";
		actions.renames["VERTEX_ID"] = "VERTEX_INDEX";
		actions.renames["Z_CLIP_SCALE"] = "z_clip_scale";

		actions.renames["ALPHA_SCISSOR_THRESHOLD"] = "alpha_scissor_threshold_highp";
		actions.renames["ALPHA_HASH_SCALE"] = "alpha_hash_scale_highp";
		actions.renames["ALPHA_ANTIALIASING_EDGE"] = "alpha_antialiasing_edge_highp";
		actions.renames["ALPHA_TEXTURE_COORDINATE"] = "alpha_texture_coordinate";

		//builtins

		actions.renames["TIME"] = "scene_time";
		actions.renames["EXPOSURE"] = "(1.0 / scene_data_block.data.emissive_exposure_normalization)";
		actions.renames["PI"] = String::num(Math::PI);
		actions.renames["TAU"] = String::num(Math::TAU);
		actions.renames["E"] = String::num(Math::E);
		actions.renames["OUTPUT_IS_SRGB"] = "SHADER_IS_SRGB";
		actions.renames["CLIP_SPACE_FAR"] = "SHADER_SPACE_FAR";
		actions.renames["IN_SHADOW_PASS"] = "IN_SHADOW_PASS";
		actions.renames["VIEWPORT_SIZE"] = "read_viewport_size";

		actions.renames["FRAGCOORD"] = "gl_FragCoord";
		actions.renames["FRONT_FACING"] = "MATERIAL_FRONT_FACING";
		actions.renames["NORMAL_MAP"] = "normal_map_highp";
		actions.renames["NORMAL_MAP_DEPTH"] = "normal_map_depth_highp";
		actions.renames["BENT_NORMAL_MAP"] = "bent_normal_map_highp";
		actions.renames["WATER_BUDGET"] = "vec4(1.0)";
		actions.renames["ALBEDO"] = "albedo_highp";
		actions.renames["ALPHA"] = "alpha_highp";
		actions.renames["PREMUL_ALPHA_FACTOR"] = "premul_alpha_highp";
		actions.renames["METALLIC"] = "metallic_highp";
		actions.renames["SPECULAR"] = "specular_highp";
		actions.renames["ROUGHNESS"] = "roughness_highp";
		actions.renames["RIM"] = "rim_highp";
		actions.renames["RIM_TINT"] = "rim_tint_highp";
		actions.renames["CLEARCOAT"] = "clearcoat_highp";
		actions.renames["CLEARCOAT_ROUGHNESS"] = "clearcoat_roughness_highp";
		actions.renames["ANISOTROPY"] = "anisotropy_highp";
		actions.renames["ANISOTROPY_FLOW"] = "anisotropy_flow_highp";
		actions.renames["SSS_STRENGTH"] = "sss_strength_highp";
		actions.renames["SSS_TRANSMITTANCE_COLOR"] = "transmittance_color_highp";
		actions.renames["SSS_TRANSMITTANCE_DEPTH"] = "transmittance_depth_highp";
		actions.renames["SSS_TRANSMITTANCE_BOOST"] = "transmittance_boost_highp";
		actions.renames["BACKLIGHT"] = "backlight_highp";
		actions.renames["AO"] = "ao_highp";
		actions.renames["AO_LIGHT_AFFECT"] = "ao_light_affect_highp";
		actions.renames["EMISSION"] = "emission_highp";
		actions.renames["POINT_COORD"] = "point_coord";
		actions.renames["INSTANCE_CUSTOM"] = "instance_custom";
		actions.renames["SCREEN_UV"] = "screen_uv";
		actions.renames["DEPTH"] = "gl_FragDepth";
		actions.renames["FOG"] = "fog_highp";
		actions.renames["RADIANCE"] = "custom_radiance_highp";
		actions.renames["IRRADIANCE"] = "custom_irradiance_highp";
		actions.renames["BONE_INDICES"] = "bone_attrib";
		actions.renames["BONE_WEIGHTS"] = "weight_attrib";
		actions.renames["CUSTOM0"] = "read_custom0";
		actions.renames["CUSTOM1"] = "read_custom1";
		actions.renames["CUSTOM2"] = "custom2_attrib";
		actions.renames["CUSTOM3"] = "custom3_attrib";
		actions.renames["LIGHT_VERTEX"] = "light_vertex";

		actions.renames["NODE_POSITION_WORLD"] = "read_model_matrix[3].xyz";
		actions.renames["CAMERA_POSITION_WORLD"] = "inv_view_matrix[3].xyz";
		actions.renames["CAMERA_DIRECTION_WORLD"] = "inv_view_matrix[2].xyz";
		actions.renames["CAMERA_VISIBLE_LAYERS"] = "scene_data.camera_visible_layers";
		actions.renames["NODE_POSITION_VIEW"] = "(read_view_matrix * read_model_matrix)[3].xyz";

		actions.renames["IS_MULTIVIEW"] = "OUTPUT_IS_MULTIVIEW";
		actions.renames["VIEW_INDEX"] = "ViewIndex";
		actions.renames["VIEW_MONO_LEFT"] = "0";
		actions.renames["VIEW_RIGHT"] = "1";
		actions.renames["EYE_OFFSET"] = "eye_offset";

		//for light
		actions.renames["VIEW"] = "view_highp";
		actions.renames["SPECULAR_AMOUNT"] = "specular_amount_highp";
		actions.renames["LIGHT_COLOR"] = "light_color_highp";
		actions.renames["LIGHT_IS_DIRECTIONAL"] = "is_directional";
		actions.renames["LIGHT_IS_AREA"] = "is_area";
		actions.renames["LIGHT_AREA_DIFFUSE_MULTIPLIER"] = "area_diffuse";
		actions.renames["LIGHT_AREA_SPECULAR_MULTIPLIER"] = "area_specular";
		actions.renames["LIGHT"] = "light_highp";
		actions.renames["ATTENUATION"] = "attenuation_highp";
		actions.renames["DIFFUSE_LIGHT"] = "diffuse_light_highp";
		actions.renames["SPECULAR_LIGHT"] = "specular_light_highp";

		actions.usage_defines["NORMAL"] = "#define NORMAL_USED\n";
		actions.usage_defines["TANGENT"] = "#define TANGENT_USED\n";
		actions.usage_defines["BINORMAL"] = "@TANGENT";
		actions.usage_defines["RIM"] = "#define LIGHT_RIM_USED\n";
		actions.usage_defines["RIM_TINT"] = "@RIM";
		actions.usage_defines["CLEARCOAT"] = "#define LIGHT_CLEARCOAT_USED\n";
		actions.usage_defines["CLEARCOAT_ROUGHNESS"] = "@CLEARCOAT";
		actions.usage_defines["ANISOTROPY"] = "#define LIGHT_ANISOTROPY_USED\n";
		actions.usage_defines["ANISOTROPY_FLOW"] = "@ANISOTROPY";
		actions.usage_defines["AO"] = "#define AO_USED\n";
		actions.usage_defines["AO_LIGHT_AFFECT"] = "#define AO_USED\n";
		actions.usage_defines["UV"] = "#define UV_USED\n";
		actions.usage_defines["UV2"] = "#define UV2_USED\n";
		actions.usage_defines["BONE_INDICES"] = "#define BONES_USED\n";
		actions.usage_defines["BONE_WEIGHTS"] = "#define WEIGHTS_USED\n";
		actions.usage_defines["CUSTOM0"] = "#define CUSTOM0_USED\n";
		actions.usage_defines["CUSTOM1"] = "#define CUSTOM1_USED\n";
		actions.usage_defines["CUSTOM2"] = "#define CUSTOM2_USED\n";
		actions.usage_defines["CUSTOM3"] = "#define CUSTOM3_USED\n";
		actions.usage_defines["NORMAL_MAP"] = "#define NORMAL_MAP_USED\n";
		actions.usage_defines["NORMAL_MAP_DEPTH"] = "@NORMAL_MAP";
		actions.usage_defines["BENT_NORMAL_MAP"] = "#define BENT_NORMAL_MAP_USED\n";
		actions.usage_defines["COLOR"] = "#define COLOR_USED\n";
		actions.usage_defines["INSTANCE_CUSTOM"] = "#define ENABLE_INSTANCE_CUSTOM\n";
		actions.usage_defines["POSITION"] = "#define OVERRIDE_POSITION\n";
		actions.usage_defines["LIGHT_VERTEX"] = "#define LIGHT_VERTEX_USED\n";
		actions.usage_defines["Z_CLIP_SCALE"] = "#define Z_CLIP_SCALE_USED\n";
		actions.usage_defines["LIGHT_AREA_DIFFUSE_MULTIPLIER"] = "#define AREA_LIGHT_CODE_USED\n";
		actions.usage_defines["LIGHT_AREA_SPECULAR_MULTIPLIER"] = "@LIGHT_AREA_DIFFUSE_MULTIPLIER";
		actions.usage_defines["LIGHT_IS_AREA"] = "@LIGHT_AREA_DIFFUSE_MULTIPLIER";

		actions.usage_defines["ALPHA_SCISSOR_THRESHOLD"] = "#define ALPHA_SCISSOR_USED\n";
		actions.usage_defines["ALPHA_HASH_SCALE"] = "#define ALPHA_HASH_USED\n";
		actions.usage_defines["ALPHA_ANTIALIASING_EDGE"] = "#define ALPHA_ANTIALIASING_EDGE_USED\n";
		actions.usage_defines["ALPHA_TEXTURE_COORDINATE"] = "@ALPHA_ANTIALIASING_EDGE";
		actions.usage_defines["PREMUL_ALPHA_FACTOR"] = "#define PREMUL_ALPHA_USED\n";

		actions.usage_defines["SSS_STRENGTH"] = "#define ENABLE_SSS\n";
		actions.usage_defines["SSS_TRANSMITTANCE_DEPTH"] = "#define ENABLE_TRANSMITTANCE\n";
		actions.usage_defines["BACKLIGHT"] = "#define LIGHT_BACKLIGHT_USED\n";
		actions.usage_defines["SCREEN_UV"] = "#define SCREEN_UV_USED\n";

		actions.usage_defines["FOG"] = "#define CUSTOM_FOG_USED\n";
		actions.usage_defines["RADIANCE"] = "#define CUSTOM_RADIANCE_USED\n";
		actions.usage_defines["IRRADIANCE"] = "#define CUSTOM_IRRADIANCE_USED\n";

		actions.usage_defines["MODEL_MATRIX"] = "#define MODEL_MATRIX_USED\n";
		actions.usage_defines["INV_MODEL_MATRIX"] = "#define INV_MODEL_MATRIX_USED\n#define MODEL_MATRIX_USED\n";
		actions.usage_defines["MODEL_NORMAL_MATRIX"] = "#define MODEL_NORMAL_MATRIX_USED\n";
		actions.usage_defines["MODELVIEW_NORMAL_MATRIX"] = "#define MODELVIEW_NORMAL_MATRIX_USED\n";
		actions.usage_defines["NODE_POSITION_WORLD"] = "#define NODE_POSITION_WORLD_USED\n";
		actions.usage_defines["NODE_POSITION_VIEW"] = "#define NODE_POSITION_VIEW_USED\n";

		actions.usage_defines["POINT_SIZE"] = "#define POINT_SIZE_USED\n";
		actions.usage_defines["POINT_COORD"] = "#define POINT_COORD_USED\n";

		actions.render_mode_defines["skip_vertex_transform"] = "#define SKIP_TRANSFORM_USED\n";
		actions.render_mode_defines["world_vertex_coords"] = "#define VERTEX_WORLD_COORDS_USED\n";
		actions.render_mode_defines["ensure_correct_normals"] = "#define ENSURE_CORRECT_NORMALS\n";
		actions.render_mode_defines["cull_front"] = "#define DO_SIDE_CHECK\n";
		actions.render_mode_defines["cull_disabled"] = "#define DO_SIDE_CHECK\n";
		actions.render_mode_defines["particle_trails"] = "#define USE_PARTICLE_TRAILS\n";
		actions.render_mode_defines["depth_prepass_alpha"] = "#define USE_OPAQUE_PREPASS\n";

		bool force_lambert = GLOBAL_GET("rendering/shading/overrides/force_lambert_over_burley");
		if (!force_lambert) {
			actions.render_mode_defines["diffuse_burley"] = "#define DIFFUSE_BURLEY\n";
		}

		actions.render_mode_defines["diffuse_lambert_wrap"] = "#define DIFFUSE_LAMBERT_WRAP\n";
		actions.render_mode_defines["diffuse_toon"] = "#define DIFFUSE_TOON\n";

		actions.render_mode_defines["sss_mode_skin"] = "#define SSS_MODE_SKIN\n";

		actions.render_mode_defines["specular_schlick_ggx"] = "#define SPECULAR_SCHLICK_GGX\n";

		actions.render_mode_defines["specular_toon"] = "#define SPECULAR_TOON\n";
		actions.render_mode_defines["specular_disabled"] = "#define SPECULAR_DISABLED\n";
		actions.render_mode_defines["shadows_disabled"] = "#define SHADOWS_DISABLED\n";
		actions.render_mode_defines["ambient_light_disabled"] = "#define AMBIENT_LIGHT_DISABLED\n";
		actions.render_mode_defines["shadow_to_opacity"] = "#define USE_SHADOW_TO_OPACITY\n";
		actions.render_mode_defines["unshaded"] = "#define MODE_UNSHADED\n";

		bool force_vertex_shading = GLOBAL_GET("rendering/shading/overrides/force_vertex_shading");
		if (!force_vertex_shading) {
			// If forcing vertex shading, this will be defined already.
			actions.render_mode_defines["vertex_lighting"] = "#define USE_VERTEX_LIGHTING\n";
		}

		actions.render_mode_defines["debug_shadow_splits"] = "#define DEBUG_DRAW_PSSM_SPLITS\n";
		actions.render_mode_defines["fog_disabled"] = "#define FOG_DISABLED\n";

		actions.render_mode_defines["specular_occlusion_disabled"] = "#define SPECULAR_OCCLUSION_DISABLED\n";

		actions.base_texture_binding_index = 1;
		actions.texture_layout_set = RenderForwardMobile::MATERIAL_UNIFORM_SET;
		actions.base_uniform_string = "material.";
		actions.base_varying_index = 15;

		actions.default_filter = ShaderLanguage::FILTER_LINEAR_MIPMAP;
		actions.default_repeat = ShaderLanguage::REPEAT_ENABLE;
		actions.global_buffer_array_variable = "global_shader_uniforms.data";
		actions.instance_uniform_index_variable = "instances.data[draw_call.instance_index].instance_uniforms_ofs";

		actions.apply_luminance_multiplier = true; // apply luminance multiplier to screen texture
		actions.check_multiview_samplers = true;

		compiler.initialize(actions);
	}

	{
		//default material and shader
		default_shader = material_storage->shader_allocate();
		material_storage->shader_initialize(default_shader);
		material_storage->shader_set_code(default_shader, R"(
// Default 3D material shader (Mobile).

shader_type spatial;

void vertex() {
	ROUGHNESS = 0.8;
}

void fragment() {
	ALBEDO = vec3(0.6);
	ROUGHNESS = 0.8;
	METALLIC = 0.2;
}
)");
		default_material = material_storage->material_allocate();
		material_storage->material_initialize(default_material);
		material_storage->material_set_shader(default_material, default_shader);

		MaterialData *md = static_cast<MaterialData *>(material_storage->material_get_data(default_material, RendererRD::MaterialStorage::SHADER_TYPE_3D));
		default_shader_rd = shader.version_get_shader(md->shader_data->version, (use_fp16 ? SHADER_VERSION_MAX * 2 : 0) + SHADER_VERSION_COLOR_PASS);

		default_material_shader_ptr = md->shader_data;
		default_material_uniform_set = md->uniform_set;
	}

	{
		overdraw_material_shader = material_storage->shader_allocate();
		material_storage->shader_initialize(overdraw_material_shader);
		// Use relatively low opacity so that more "layers" of overlapping objects can be distinguished.
		material_storage->shader_set_code(overdraw_material_shader, R"(
// 3D editor Overdraw debug draw mode shader (Mobile).

shader_type spatial;

render_mode blend_add, unshaded, fog_disabled;

void fragment() {
	ALBEDO = vec3(0.4, 0.8, 0.8);
	ALPHA = 0.1;
}
)");
		overdraw_material = material_storage->material_allocate();
		material_storage->material_initialize(overdraw_material);
		material_storage->material_set_shader(overdraw_material, overdraw_material_shader);

		MaterialData *md = static_cast<MaterialData *>(material_storage->material_get_data(overdraw_material, RendererRD::MaterialStorage::SHADER_TYPE_3D));
		overdraw_material_shader_ptr = md->shader_data;
		overdraw_material_uniform_set = md->uniform_set;
	}

	{
		debug_shadow_splits_material_shader = material_storage->shader_allocate();
		material_storage->shader_initialize(debug_shadow_splits_material_shader);
		// Use relatively low opacity so that more "layers" of overlapping objects can be distinguished.
		material_storage->shader_set_code(debug_shadow_splits_material_shader, R"(
// 3D debug shadow splits mode shader (Mobile).

shader_type spatial;

render_mode debug_shadow_splits, fog_disabled;

void fragment() {
	ALBEDO = vec3(1.0, 1.0, 1.0);
}
)");
		debug_shadow_splits_material = material_storage->material_allocate();
		material_storage->material_initialize(debug_shadow_splits_material);
		material_storage->material_set_shader(debug_shadow_splits_material, debug_shadow_splits_material_shader);

		MaterialData *md = static_cast<MaterialData *>(material_storage->material_get_data(debug_shadow_splits_material, RendererRD::MaterialStorage::SHADER_TYPE_3D));
		debug_shadow_splits_material_shader_ptr = md->shader_data;
		debug_shadow_splits_material_uniform_set = md->uniform_set;
	}

	{
		default_vec4_xform_buffer = RD::get_singleton()->storage_buffer_create(256);
		Vector<RD::Uniform> uniforms;
		RD::Uniform u;
		u.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
		u.append_id(default_vec4_xform_buffer);
		u.binding = 0;
		uniforms.push_back(u);

		default_vec4_xform_uniform_set = RD::get_singleton()->uniform_set_create(uniforms, default_shader_rd, RenderForwardMobile::TRANSFORMS_UNIFORM_SET);
	}
}

void SceneShaderForwardMobile::set_default_specialization(const ShaderSpecialization &p_specialization) {
	default_specialization = p_specialization;

	for (SelfList<ShaderData> *E = shader_list.first(); E; E = E->next()) {
		E->self()->pipeline_hash_map.clear_pipelines();
	}
}

uint32_t SceneShaderForwardMobile::get_pipeline_compilations(RSE::PipelineSource p_source) {
	MutexLock lock(SceneShaderForwardMobile::singleton_mutex);
	return pipeline_compilations[p_source];
}

void SceneShaderForwardMobile::enable_fp32_shader_group() {
	shader.enable_group(SHADER_GROUP_FP32);

	if (is_multiview_shader_group_enabled()) {
		enable_multiview_shader_group();
	}
}

void SceneShaderForwardMobile::enable_fp16_shader_group() {
	shader.enable_group(SHADER_GROUP_FP16);

	if (is_multiview_shader_group_enabled()) {
		enable_multiview_shader_group();
	}
}

void SceneShaderForwardMobile::enable_multiview_shader_group() {
	if (shader.is_group_enabled(SHADER_GROUP_FP32)) {
		shader.enable_group(SHADER_GROUP_FP32_MULTIVIEW);
	}

	if (shader.is_group_enabled(SHADER_GROUP_FP16)) {
		shader.enable_group(SHADER_GROUP_FP16_MULTIVIEW);
	}
}

bool SceneShaderForwardMobile::is_multiview_shader_group_enabled() const {
	return shader.is_group_enabled(SHADER_GROUP_FP32_MULTIVIEW) || shader.is_group_enabled(SHADER_GROUP_FP16_MULTIVIEW);
}

SceneShaderForwardMobile::~SceneShaderForwardMobile() {
	RendererRD::MaterialStorage *material_storage = RendererRD::MaterialStorage::get_singleton();

	RD::get_singleton()->free_rid(default_vec4_xform_buffer);
	RD::get_singleton()->free_rid(shadow_sampler);

	material_storage->shader_free(overdraw_material_shader);
	material_storage->shader_free(default_shader);
	material_storage->shader_free(debug_shadow_splits_material_shader);

	material_storage->material_free(overdraw_material);
	material_storage->material_free(default_material);
	material_storage->material_free(debug_shadow_splits_material);
}

Error SceneShaderForwardMobile::MaterialData::get_native_recipe_shader_if_ready(RID &r_shader, uint64_t &r_mask, RID &r_set, uint32_t p_allowed_rejections) const {
	if (!shader_data || !shader_data->instance192_shader_supported()) {
		return ERR_UNAVAILABLE;
	}
	RendererRD::MaterialStorage::ShaderData::NativeInstance192ShaderFeatures features;
	const Error classified = shader_data->get_native_instance192_shader_features(features);
	if (classified != OK || !features.zero_displacement || (features.material_recipe_rejections & ~p_allowed_rejections) != 0 || shader_data->depth_test == ShaderData::DEPTH_TEST_ENABLED_INVERTED) {
		return classified == OK ? ERR_UNAVAILABLE : classified;
	}
	RID recipe_shader;
	uint64_t mask = 0;
	const Error ready = shader_data->get_native_recipe_shader_variant_if_ready(recipe_shader, mask);
	if (ready != OK) {
		return ready;
	}
	r_shader = recipe_shader;
	r_mask = mask;
	r_set = uniform_set;
	return OK;
}
