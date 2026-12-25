/**************************************************************************/
/*  scene_shader_ange_unified.cpp                                         */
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

#include "scene_shader_ange_unified.h"

#include "core/config/project_settings.h"
#include "core/math/math_defs.h"
#include "servers/rendering/renderer_rd/ange_unified/render_ange_unified.h"
#include "servers/rendering/renderer_rd/renderer_compositor_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"

using namespace RendererSceneRenderImplementation;

bool SceneShaderAngeUnified::ShaderData::collect_static_shadow_inputs(const ShaderCompiler::GeneratedCode &p_code) {
	if (uses_shared_shadow_material() || uses_camera_dependent_vertex() || uses_vertex_time || uses_point_size ||
			uses_particle_trails || uses_screen_texture || uses_depth_texture || uses_normal_texture || single_layer_water ||
			uses_water_linear_depth || uses_custom_light || uses_shadow_to_opacity || stencil_enabled || writes_depth ||
			uses_alpha_clip || uses_alpha_antialiasing || uses_depth_prepass_alpha || wireframe || p_code.uses_global_textures) {
		return false;
	}
	for (const auto &uniform : uniforms) {
		if (uniform.value.scope != ShaderLanguage::ShaderNode::Uniform::SCOPE_LOCAL) {
			return false;
		}
	}

	// Whole-material flags include the color pass. Inspect the compiler's comment-free
	// output, keeping every helper and both sides of any unrecognized condition.
	// Only an exact braced negative shadow test is dead in SHADOW_PASS.
	const String guard = "if (!IN_SHADOW_PASS)\n";
	String body = p_code.stage_globals[ShaderCompiler::STAGE_VERTEX] + p_code.stage_globals[ShaderCompiler::STAGE_FRAGMENT];
	for (const auto &stage : p_code.code) {
		const String &src = stage.value;
		int start = 0;
		for (int pos = src.find(guard); pos >= 0; pos = src.find(guard, start)) {
			body += src.substr(start, pos - start);
			start = pos + guard.length();
			while (start < src.length() && src[start] == '\t') {
				++start;
			}
			if (start == src.length() || src[start] != '{') {
				return false;
			}
			int depth = 1;
			++start;
			while (start < src.length() && depth != 0) {
				depth += (src[start] == '{') - (src[start] == '}');
				++start;
			}
			if (depth != 0) {
				return false;
			}
		}
		body += src.substr(start);
	}
	// These are the spatial builtin expansions registered in init(), including
	// TIME and EXPOSURE (scene_data_block), camera, screen and engine samplers.
	for (const char *input : { "scene_data", "view_matrix", "projection_matrix", "modelview", "read_viewport_size",
				 "view_highp", "eye_offset", "ViewIndex", "OUTPUT_IS_MULTIVIEW", "gl_Frag", "gl_FrontFacing", "screen_uv", "INSTANCE_INDEX",
				 "VERTEX_INDEX", "instance_custom", "water_", "ange_unified", "global_shader_uniforms" }) {
		if (body.contains(input)) {
			return false;
		}
	}
	for (int i = 0; i < texture_uniforms.size(); ++i) {
		const auto &texture = texture_uniforms[i];
		// The compiler emits one declaration per stage. Check the emitted name
		// before excluding any color-only binding, including sampler arguments.
		const String name = "m_" + String(texture.name);
		const String declaration = " " + name + ";";
		if (texture.array_size || name.contains("__") || !p_code.stage_globals[ShaderCompiler::STAGE_VERTEX].contains(declaration) ||
				!p_code.stage_globals[ShaderCompiler::STAGE_FRAGMENT].contains(declaration)) {
			return false;
		}
		if (body.count(name) > 2) {
			shadow_texture_indices.push_back(i);
		}
	}
	return true;
}

void SceneShaderAngeUnified::ShaderData::set_code(const String &p_code) {
	code = p_code;
	++code_revision; // version_set_code can retain the same version RID.
	static_shadow = false;
	shadow_texture_indices.clear();
	uses_dynamic_voxel_inputs = true;
	ubo_size = 0;
	uniforms.clear();
	_clear_vertex_input_mask_cache();

	if (code.is_empty()) {
		return;
	}

	ShaderCompiler::GeneratedCode gen_code;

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

	single_layer_water = false;
	water_bounded_lights = false;
	can_cull_water_lights = false;
	water_early_z = false;
	uses_water_linear_depth = false;
	unshaded = false;
	uses_vertex = false;
	uses_sss = false;
	uses_transmittance = false;
	uses_time = false;
	uses_vertex_view_or_projection = false;
	uses_override_position = false;
	uses_z_clip_scale = false;
	uses_skip_vertex_transform = false;
	writes_depth = false;
	writes_modelview_or_projection = false;
	uses_world_coordinates = false;
	uses_particle_trails = false;

	uses_custom_light = false;
	uses_custom_fog = false;
	uses_inline_fog = false;
	uses_custom_ibl = false;
	uses_anisotropy = false;
	uses_toon_or_vertex_shading = GLOBAL_GET("rendering/shading/overrides/force_vertex_shading");
	uses_shadow_to_opacity = false;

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

	actions.render_mode_flags["fog_disabled"] = &uses_inline_fog;
	actions.write_flag_pointers["DEPTH"] = &writes_depth;
	actions.write_flag_pointers["POSITION"] = &uses_override_position;
	actions.render_mode_flags["single_layer_water"] = &single_layer_water;
	actions.render_mode_flags["water_bounded_lights"] = &water_bounded_lights;
	actions.render_mode_flags["unshaded"] = &unshaded;
	actions.render_mode_flags["wireframe"] = &wireframe;
	actions.render_mode_flags["particle_trails"] = &uses_particle_trails;
	actions.render_mode_flags["world_vertex_coords"] = &uses_world_coordinates;
	actions.render_mode_flags["diffuse_toon"] = &uses_toon_or_vertex_shading;
	actions.render_mode_flags["specular_toon"] = &uses_toon_or_vertex_shading;
	actions.render_mode_flags["vertex_lighting"] = &uses_toon_or_vertex_shading;
	actions.render_mode_flags["debug_shadow_splits"] = &uses_toon_or_vertex_shading;
	actions.render_mode_flags["shadow_to_opacity"] = &uses_shadow_to_opacity;

	actions.usage_flag_pointers["WATER_LINEAR_DEPTH"] = &uses_water_linear_depth;
	actions.usage_flag_pointers["ALPHA"] = &uses_alpha;
	actions.usage_flag_pointers["ALPHA_SCISSOR_THRESHOLD"] = &uses_alpha_clip;
	actions.usage_flag_pointers["ALPHA_HASH_SCALE"] = &uses_alpha_clip;
	actions.usage_flag_pointers["ALPHA_ANTIALIASING_EDGE"] = &uses_alpha_antialiasing;
	actions.usage_flag_pointers["ALPHA_TEXTURE_COORDINATE"] = &uses_alpha_antialiasing;
	actions.render_mode_flags["depth_prepass_alpha"] = &uses_depth_prepass_alpha;

	actions.usage_flag_pointers["SSS_STRENGTH"] = &uses_sss;
	actions.usage_flag_pointers["SSS_TRANSMITTANCE_DEPTH"] = &uses_transmittance;

	actions.usage_flag_pointers["DISCARD"] = &uses_discard;
	bool samples_lake_maps = false;
	actions.usage_flag_pointers["ange_lake_normal"] = &samples_lake_maps;
	actions.usage_flag_pointers["ange_lake_planar"] = &samples_lake_maps;
	bool external_input = false;
	actions.usage_flag_pointers["MAIN_CAM_INV_VIEW_MATRIX"] = &external_input;
	actions.usage_flag_pointers["EXPOSURE"] = &external_input;
	actions.usage_flag_pointers["TIME"] = &uses_time;
	actions.usage_flag_pointers["ROUGHNESS"] = &uses_roughness;
	actions.usage_flag_pointers["NORMAL"] = &uses_normal;
	actions.usage_flag_pointers["NORMAL_MAP"] = &uses_normal_map;
	actions.usage_flag_pointers["BENT_NORMAL_MAP"] = &uses_bent_normal_map;

	actions.usage_flag_pointers["TANGENT"] = &uses_tangent;
	actions.usage_flag_pointers["BINORMAL"] = &uses_tangent;
	actions.usage_flag_pointers["ANISOTROPY"] = &uses_anisotropy;
	actions.usage_flag_pointers["ANISOTROPY_FLOW"] = &uses_anisotropy;

	actions.usage_flag_pointers["FOG"] = &uses_custom_fog;
	actions.usage_flag_pointers["RADIANCE"] = &uses_custom_ibl;
	actions.usage_flag_pointers["IRRADIANCE"] = &uses_custom_ibl;

	actions.usage_flag_pointers["POINT_SIZE"] = &uses_point_size;
	actions.usage_flag_pointers["POINT_COORD"] = &uses_point_size;

	actions.write_flag_pointers["MODELVIEW_MATRIX"] = &writes_modelview_or_projection;
	actions.write_flag_pointers["PROJECTION_MATRIX"] = &writes_modelview_or_projection;
	actions.write_flag_pointers["VERTEX"] = &uses_vertex;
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
		MutexLock lock(SceneShaderAngeUnified::singleton_mutex);
		err = SceneShaderAngeUnified::singleton->compiler.compile(RSE::SHADER_SPATIAL, code, &actions, path, gen_code);
	}

	if (err != OK) {
		if (version.is_valid()) {
			SceneShaderAngeUnified::singleton->shader.version_free(version);
			version = RID();
		}
		ERR_FAIL_MSG("Shader compilation failed.");
	}

	if (version.is_null()) {
		version = SceneShaderAngeUnified::singleton->shader.version_create(false);
	}

	depth_draw = DepthDraw(depth_drawi);
	if (depth_test_disabledi) {
		depth_test = DEPTH_TEST_DISABLED;
	} else if (depth_test_invertedi) {
		depth_test = DEPTH_TEST_ENABLED_INVERTED;
	} else {
		depth_test = DEPTH_TEST_ENABLED;
	}

	// The G-buffer writer selects its material packing from these same compiler defines
	// in mutually-exclusive #if/#elif priority order (matching scene_ange_unified.glsl).
	gbuffer_model_mask = 0;
	if (gen_code.defines.has("#define LIGHT_BACKLIGHT_USED\n")) {
		gbuffer_model_mask = GBUF_MODEL_FOLIAGE;
	} else if (gen_code.defines.has("#define LIGHT_CLEARCOAT_USED\n")) {
		gbuffer_model_mask = GBUF_MODEL_CLEARCOAT;
	} else if (gen_code.defines.has("#define LIGHT_RIM_USED\n") ||
			gen_code.defines.has("#define ENABLE_SSS\n") ||
			gen_code.defines.has("#define SSS_MODE_SKIN\n")) {
		gbuffer_model_mask = GBUF_MODEL_CHARACTER;
	}
	uses_vertex_time = gen_code.uses_vertex_time;
	uses_fragment_time = gen_code.uses_fragment_time;
	uses_vertex_view_or_projection = gen_code.uses_vertex_view_or_projection;
	uses_z_clip_scale = gen_code.defines.has("#define Z_CLIP_SCALE_USED\n");
	uses_skip_vertex_transform = gen_code.defines.has("#define SKIP_TRANSFORM_USED\n");
	uses_inline_fog |= writes_depth || uses_override_position;
	uses_screen_texture_mipmaps = gen_code.uses_screen_texture_mipmaps;
	uses_screen_texture = gen_code.uses_screen_texture;
	uses_lake = gen_code.defines.has("#define ANGE_LAKE_USED\n");
	uses_linear_hiz = gen_code.defines.has("#define ANGE_LINEAR_HIZ_USED\n");
	uses_depth_texture = gen_code.uses_depth_texture || uses_linear_hiz;
	uses_normal_texture = gen_code.uses_normal_roughness_texture;
	uses_custom_light = gen_code.code.has("light") && !gen_code.code["light"].is_empty();
	// Custom light() can ignore attenuation and camera-dependent vertex shaders
	// can move past source bounds unless the shader explicitly opts in with
	// water_bounded_lights (ATTENUATION-bounded light() + conservative instance AABB).
	can_cull_water_lights = single_layer_water && (water_bounded_lights || !uses_custom_light) && !uses_toon_or_vertex_shading && !uses_shadow_to_opacity &&
			(water_bounded_lights || !uses_camera_dependent_vertex()) && !uses_point_size && !gen_code.defines.has("#define LIGHT_VERTEX_USED\n");

	uses_normal |= uses_normal_map | uses_bent_normal_map | uses_anisotropy;
	uses_tangent |= uses_normal_map | uses_bent_normal_map | uses_anisotropy;

	stencil_enabled = stencil_referencei != -1;
	stencil_flags = stencil_readi | stencil_writei | stencil_write_depth_faili;
	stencil_compare = StencilCompare(stencil_comparei);
	stencil_reference = stencil_referencei;

	// Only depth-reading displacement users contribute bounds. Other consumers,
	// custom clip/depth and inverted depth writes invalidate the occlusion proof.
	requires_unculled_lake = (samples_lake_maps && !uses_lake) ||
			(depth_test == DEPTH_TEST_ENABLED_INVERTED && depth_draw != DEPTH_DRAW_DISABLED) ||
			(uses_lake && (!uses_depth_texture || depth_test != DEPTH_TEST_ENABLED || writes_depth || uses_override_position || writes_modelview_or_projection || uses_z_clip_scale || uses_skip_vertex_transform || uses_point_size || (stencil_flags & STENCIL_FLAG_WRITE_DEPTH_FAIL)));

	if (blend_mode == BLEND_MODE_ADD || blend_mode == BLEND_MODE_SUB) {
		gen_code.defines.push_back("\n#define HEIGHT_FOG_BLEND_ADD_SUB\n");
	} else if (blend_mode == BLEND_MODE_MUL) {
		gen_code.defines.push_back("\n#define HEIGHT_FOG_BLEND_MUL\n");
	} else if (blend_mode == BLEND_MODE_PREMULTIPLIED_ALPHA) {
		gen_code.defines.push_back("\n#define HEIGHT_FOG_BLEND_PREMULTIPLIED\n");
	}

	uses_inline_fog |= uses_custom_fog || depth_draw == DEPTH_DRAW_DISABLED || depth_test != DEPTH_TEST_ENABLED;
	if (uses_inline_fog) {
		gen_code.defines.push_back("\n#define MATERIAL_INLINE_FOG\n");
	}
	if (uses_discard) {
		gen_code.defines.push_back("\n#define FRAGMENT_DISCARD_USED\n");
	}
	if (writes_depth) {
		gen_code.defines.push_back("\n#define FRAGMENT_DEPTH_USED\n");
	}
	// PREMUL_ALPHA_FACTOR can discard dry edges even in a shader without a user discard.
	water_early_z = single_layer_water && !unshaded && depth_test == DEPTH_TEST_ENABLED && !stencil_enabled &&
			!uses_discard && !writes_depth && !is_cutout_or_a2c() && !uses_alpha_antialiasing &&
			!uses_depth_prepass_alpha && !gen_code.defines.has("#define PREMUL_ALPHA_USED\n");
	if (water_early_z) {
		gen_code.defines.push_back("\n#define WATER_EARLY_Z_ELIGIBLE\n");
	}

	SceneShaderAngeUnified::singleton->shader.version_set_code(version, gen_code.code, gen_code.uniforms, gen_code.stage_globals[ShaderCompiler::STAGE_VERTEX], gen_code.stage_globals[ShaderCompiler::STAGE_FRAGMENT], gen_code.defines);

	ubo_size = gen_code.uniform_total_size;
	ubo_offsets = gen_code.uniform_offsets;
	texture_uniforms = gen_code.texture_uniforms;

	// Render targets, streaming textures, global/instance uniforms and time
	// can change between captures without a mesh or material mutation.
	uses_dynamic_voxel_inputs = external_input || uses_time || uses_vertex_time || uses_fragment_time ||
			!texture_uniforms.is_empty() || uses_screen_texture || uses_depth_texture || uses_normal_texture;
	for (const auto &uniform : uniforms) {
		if (uniform.value.scope != ShaderLanguage::ShaderNode::Uniform::SCOPE_LOCAL) {
			uses_dynamic_voxel_inputs = true;
			break;
		}
	}

	pipeline_hash_map.clear_pipelines();

	if (alpha_antialiasing_mode != ALPHA_ANTIALIASING_OFF) {
		blend_mode = BLEND_MODE_ALPHA_TO_COVERAGE;
	}

	uses_blend_alpha = blend_mode_uses_blend_alpha(BlendMode(blend_mode));
	static_shadow = collect_static_shadow_inputs(gen_code);
}

bool SceneShaderAngeUnified::ShaderData::is_animated() const {
	return (uses_fragment_time && uses_discard) || (uses_vertex_time && uses_vertex);
}

bool SceneShaderAngeUnified::ShaderData::casts_shadows() const {
	if (version.is_null()) {
		return true; // Failed shaders use the default opaque surface.
	}
	bool has_read_screen_alpha = uses_screen_texture || uses_depth_texture || uses_normal_texture;
	bool has_base_alpha = (uses_alpha && !is_cutout_or_a2c()) || has_read_screen_alpha;
	bool has_alpha = has_base_alpha || uses_blend_alpha;

	return !has_alpha || (uses_depth_prepass_alpha && !(depth_draw == DEPTH_DRAW_DISABLED || depth_test != DEPTH_TEST_ENABLED));
}

RenderingServerTypes::ShaderNativeSourceCode SceneShaderAngeUnified::ShaderData::get_native_source_code() const {
	if (version.is_valid()) {
		return SceneShaderAngeUnified::singleton->shader.version_get_native_source_code(version);
	}
	return RenderingServerTypes::ShaderNativeSourceCode();
}

Pair<ShaderRD *, RID> SceneShaderAngeUnified::ShaderData::get_native_shader_and_version() const {
	if (version.is_valid()) {
		return { &SceneShaderAngeUnified::singleton->shader, version };
	}
	return {};
}

void SceneShaderAngeUnified::ShaderData::_create_pipeline(PipelineKey p_pipeline_key) {
	RD::PipelineColorBlendState::Attachment blend_attachment = blend_mode_to_blend_attachment(BlendMode(blend_mode));
	RD::PipelineColorBlendState blend_state_blend;
	blend_state_blend.attachments.push_back(blend_attachment);
	RD::PipelineColorBlendState blend_state_opaque = RD::PipelineColorBlendState::create_disabled(1);

	RD::PipelineDepthStencilState depth_stencil_state;
	if (depth_test != DEPTH_TEST_DISABLED) {
		depth_stencil_state.enable_depth_test = true;
		depth_stencil_state.enable_depth_write = depth_draw != DEPTH_DRAW_DISABLED;
		depth_stencil_state.depth_compare_operator = (depth_test == DEPTH_TEST_ENABLED_INVERTED) ? RD::COMPARE_OP_LESS : RD::COMPARE_OP_GREATER_OR_EQUAL;
	}

	const RD::RenderPrimitive primitive_rd_table[RSE::PRIMITIVE_MAX] = {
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
		op.compare_mask = (stencil_flags & STENCIL_FLAG_READ) ? stencil_mask : 0;
		op.write_mask = 0;
		op.reference = stencil_reference;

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

	bool emulate_point_size_flag = uses_point_size && SceneShaderAngeUnified::singleton->emulate_point_size;
	RD::RenderPrimitive primitive_rd = uses_point_size
			? (emulate_point_size_flag ? RD::RENDER_PRIMITIVE_TRIANGLES : RD::RENDER_PRIMITIVE_POINTS)
			: primitive_rd_table[p_pipeline_key.primitive_type];

	RD::PipelineRasterizationState raster_state;
	raster_state.cull_mode = p_pipeline_key.cull_mode;
	raster_state.wireframe = wireframe || p_pipeline_key.wireframe;

	RD::PipelineMultisampleState multisample_state;
	multisample_state.sample_count = RD::get_singleton()->framebuffer_format_get_texture_samples(p_pipeline_key.framebuffer_format_id, 0);

	RD::PipelineColorBlendState blend_state;
	const bool is_gbuffer_pass = (p_pipeline_key.version == SHADER_VERSION_GBUFFER_PASS || p_pipeline_key.version == SHADER_VERSION_GBUFFER_PASS_MULTIVIEW || p_pipeline_key.version == SHADER_VERSION_GBUFFER_DEFER_FOG || p_pipeline_key.version == SHADER_VERSION_GBUFFER_DEFER_FOG_MULTIVIEW);
	const bool is_rsm_pass = (p_pipeline_key.version == SHADER_VERSION_RSM_PASS);
	const bool is_color_pass = p_pipeline_key.version == SHADER_VERSION_WATER_SUBPASS || p_pipeline_key.version == SHADER_VERSION_LIGHTMAP_WATER_SUBPASS ||
			p_pipeline_key.version == SHADER_VERSION_COLOR_PASS || p_pipeline_key.version == SHADER_VERSION_COLOR_PASS_MULTIVIEW ||
			p_pipeline_key.version == SHADER_VERSION_LIGHTMAP_COLOR_PASS || p_pipeline_key.version == SHADER_VERSION_LIGHTMAP_COLOR_PASS_MULTIVIEW ||
			p_pipeline_key.version == SHADER_VERSION_WATER_EARLY_Z || p_pipeline_key.version == SHADER_VERSION_LIGHTMAP_WATER_EARLY_Z ||
			p_pipeline_key.version == SHADER_VERSION_WATER_SUBPASS_EARLY_Z || p_pipeline_key.version == SHADER_VERSION_LIGHTMAP_WATER_SUBPASS_EARLY_Z;

	const bool is_reactive_pass = (p_pipeline_key.version >= SHADER_VERSION_REACTIVE && p_pipeline_key.version <= SHADER_VERSION_REACTIVE_LIGHTMAP_MULTIVIEW) ||
			p_pipeline_key.version >= SHADER_VERSION_WATER_UNDERSIDE_REACTIVE;
	const bool is_reactive_opaque_pass = (p_pipeline_key.version == SHADER_VERSION_REACTIVE_OPAQUE || p_pipeline_key.version == SHADER_VERSION_REACTIVE_OPAQUE_MULTIVIEW);
	const bool is_sep_trans_pass = (p_pipeline_key.version >= SHADER_VERSION_SEPARATE_TRANSLUCENCY && p_pipeline_key.version <= SHADER_VERSION_SEPARATE_TRANSLUCENCY_LIGHTMAP_MULTIVIEW);

	if (p_pipeline_key.version == SHADER_VERSION_WATER_PREPASS || p_pipeline_key.version == SHADER_VERSION_WATER_PREPASS_INDIRECT) {
		blend_state = RD::PipelineColorBlendState::create_disabled(2);
		depth_stencil_state.enable_depth_test = true;
		depth_stencil_state.enable_depth_write = true;
		depth_stencil_state.depth_compare_operator = RD::COMPARE_OP_GREATER_OR_EQUAL;
	} else if (p_pipeline_key.version == SHADER_VERSION_WATER_UNDERSIDE || p_pipeline_key.version == SHADER_VERSION_WATER_UNDERSIDE_SUBPASS || p_pipeline_key.version == SHADER_VERSION_WATER_UNDERSIDE_REACTIVE) {
		blend_state = blend_state_blend;
		depth_stencil_state.enable_depth_test = true;
		depth_stencil_state.enable_depth_write = p_pipeline_key.water_depth_write;
		depth_stencil_state.depth_compare_operator = RD::COMPARE_OP_GREATER_OR_EQUAL;
	} else if (is_gbuffer_pass) {
		blend_state = RD::PipelineColorBlendState::create_disabled(SceneShaderAngeUnified::use_hw_depth_input() ? 4 : 5);
	} else if (p_pipeline_key.version == SHADER_VERSION_COLOR_FOG_MASK || p_pipeline_key.version == SHADER_VERSION_LIGHTMAP_FOG_MASK || p_pipeline_key.version == SHADER_VERSION_COLOR_FOG_MASK_MULTIVIEW || p_pipeline_key.version == SHADER_VERSION_LIGHTMAP_FOG_MASK_MULTIVIEW) {
		blend_state = RD::PipelineColorBlendState::create_disabled(2);
		multisample_state.enable_alpha_to_coverage = alpha_antialiasing_mode != ALPHA_ANTIALIASING_OFF && multisample_state.sample_count != RD::TEXTURE_SAMPLES_1;
		multisample_state.enable_alpha_to_one = multisample_state.enable_alpha_to_coverage && alpha_antialiasing_mode == ALPHA_ANTIALIASING_ALPHA_TO_COVERAGE_AND_TO_ONE;
	} else if (p_pipeline_key.version == SHADER_VERSION_VOXEL_PASS) {
		blend_state = RD::PipelineColorBlendState::create_disabled(1);
		depth_stencil_state.enable_depth_test = false;
		depth_stencil_state.enable_depth_write = false;
	} else if (p_pipeline_key.version == SHADER_VERSION_COMPACT || p_pipeline_key.version == SHADER_VERSION_COMPACT_MULTIVIEW) {
		blend_state = RD::PipelineColorBlendState::create_disabled(1);
		depth_stencil_state.enable_depth_test = true;
		depth_stencil_state.enable_depth_write = true;
		depth_stencil_state.depth_compare_operator = RD::COMPARE_OP_GREATER_OR_EQUAL;
	} else if (is_rsm_pass) {
		// RSM writes 2 color targets: Flux + WorldNormal
		blend_state = RD::PipelineColorBlendState::create_disabled(2);
	} else if (is_reactive_opaque_pass) {
		RD::PipelineColorBlendState::Attachment no_color;
		no_color.enable_blend = false;
		no_color.write_r = false;
		no_color.write_g = false;
		no_color.write_b = false;
		no_color.write_a = false;
		blend_state.attachments.push_back(no_color);
		depth_stencil_state.enable_depth_test = true;
		depth_stencil_state.enable_depth_write = false;
		depth_stencil_state.depth_compare_operator = RD::COMPARE_OP_GREATER_OR_EQUAL;
	} else if (is_sep_trans_pass) {
		RD::PipelineColorBlendState::Attachment trans_color;
		trans_color.enable_blend = true;
		if (blend_mode == BLEND_MODE_ADD) {
			trans_color.src_color_blend_factor = RD::BLEND_FACTOR_SRC_ALPHA;
			trans_color.dst_color_blend_factor = RD::BLEND_FACTOR_ONE;
		} else if (blend_mode == BLEND_MODE_PREMULTIPLIED_ALPHA) {
			trans_color.src_color_blend_factor = RD::BLEND_FACTOR_ONE;
			trans_color.dst_color_blend_factor = RD::BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
		} else {
			trans_color.src_color_blend_factor = RD::BLEND_FACTOR_SRC_ALPHA;
			trans_color.dst_color_blend_factor = RD::BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
		}
		trans_color.color_blend_op = RD::BLEND_OP_ADD;
		trans_color.src_alpha_blend_factor = RD::BLEND_FACTOR_ONE;
		trans_color.dst_alpha_blend_factor = RD::BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
		trans_color.alpha_blend_op = RD::BLEND_OP_ADD;
		blend_state.attachments.push_back(trans_color);

		RD::PipelineColorBlendState::Attachment trans_mod;
		trans_mod.enable_blend = true;
		trans_mod.src_color_blend_factor = RD::BLEND_FACTOR_ZERO;
		trans_mod.dst_color_blend_factor = (blend_mode == BLEND_MODE_ADD) ? RD::BLEND_FACTOR_ONE : RD::BLEND_FACTOR_SRC_COLOR;
		trans_mod.color_blend_op = RD::BLEND_OP_ADD;
		trans_mod.src_alpha_blend_factor = RD::BLEND_FACTOR_ZERO;
		trans_mod.dst_alpha_blend_factor = RD::BLEND_FACTOR_ONE;
		trans_mod.alpha_blend_op = RD::BLEND_OP_ADD;
		blend_state.attachments.push_back(trans_mod);
		depth_stencil_state.enable_depth_write = false;
	} else if (uses_alpha || uses_blend_alpha) {
		if (multisample_state.sample_count > RD::TEXTURE_SAMPLES_1) {
			if (alpha_antialiasing_mode == ALPHA_ANTIALIASING_ALPHA_TO_COVERAGE) {
				multisample_state.enable_alpha_to_coverage = true;
			} else if (alpha_antialiasing_mode == ALPHA_ANTIALIASING_ALPHA_TO_COVERAGE_AND_TO_ONE) {
				multisample_state.enable_alpha_to_coverage = true;
				multisample_state.enable_alpha_to_one = true;
			}
		}

		if (is_color_pass || is_reactive_pass) {
			if (uses_alpha_pass()) {
				blend_state = blend_state_blend;
				depth_stencil_state.enable_depth_write = single_layer_water ? p_pipeline_key.water_depth_write : writes_color_depth();
			} else {
				blend_state = blend_state_opaque;
			}
		} else if (p_pipeline_key.version == SHADER_VERSION_MOTION_VECTORS || p_pipeline_key.version == SHADER_VERSION_MOTION_VECTORS_MULTIVIEW) {
			blend_state = blend_state_opaque;
			depth_stencil_state.enable_depth_write = false;
		} else if (p_pipeline_key.version == SHADER_VERSION_DEPTH_PASS_WITH_MATERIAL) {
			blend_state = RD::PipelineColorBlendState::create_disabled(5);
		}
	} else {
		if (is_color_pass || is_reactive_pass) {
			blend_state = blend_state_opaque;
		} else if (p_pipeline_key.version == SHADER_VERSION_MOTION_VECTORS || p_pipeline_key.version == SHADER_VERSION_MOTION_VECTORS_MULTIVIEW) {
			blend_state = blend_state_opaque;
			depth_stencil_state.enable_depth_write = false;
		} else if (p_pipeline_key.version == SHADER_VERSION_DEPTH_PASS_WITH_MATERIAL) {
			blend_state = RD::PipelineColorBlendState::create_disabled(5);
		}
	}

	if (is_reactive_pass || is_reactive_opaque_pass) {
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

	sc = {};
	sc.constant_id = 3;
	sc.bool_value = emulate_point_size_flag;
	sc.type = RD::PIPELINE_SPECIALIZATION_CONSTANT_TYPE_BOOL;
	specialization_constants.push_back(sc);

	if (!p_pipeline_key.ubershader) {
		sc = {};
		sc.constant_id = 4;
		sc.int_value = p_pipeline_key.forward_features;
		sc.type = RD::PIPELINE_SPECIALIZATION_CONSTANT_TYPE_INT;
		specialization_constants.push_back(sc);
	}

	RID shader_rid = get_shader_variant(p_pipeline_key.version, p_pipeline_key.ubershader);
	ERR_FAIL_COND(shader_rid.is_null());

	RID pipeline = RD::get_singleton()->render_pipeline_create(shader_rid, p_pipeline_key.framebuffer_format_id, p_pipeline_key.vertex_format_id, primitive_rd, raster_state, multisample_state, depth_stencil_state, blend_state, 0, p_pipeline_key.render_pass, specialization_constants);

	if (unlikely(pipeline.is_null() && RD::get_singleton()->get_driver_workarounds().dont_print_on_render_pipeline_creation_failure)) {
		return;
	}
	ERR_FAIL_COND(pipeline.is_null());

	pipeline_hash_map.add_compiled_pipeline(p_pipeline_key.hash(), pipeline);
}

RD::PolygonCullMode SceneShaderAngeUnified::ShaderData::get_cull_mode_from_cull_variant(CullVariant p_cull_variant) {
	const RD::PolygonCullMode cull_mode_rd_table[CULL_VARIANT_MAX][3] = {
		{ RD::POLYGON_CULL_DISABLED, RD::POLYGON_CULL_FRONT, RD::POLYGON_CULL_BACK },
		{ RD::POLYGON_CULL_DISABLED, RD::POLYGON_CULL_BACK, RD::POLYGON_CULL_FRONT },
		{ RD::POLYGON_CULL_DISABLED, RD::POLYGON_CULL_DISABLED, RD::POLYGON_CULL_DISABLED }
	};
	return cull_mode_rd_table[p_cull_variant][cull_mode];
}

void SceneShaderAngeUnified::ShaderData::_clear_vertex_input_mask_cache() {
	for (uint32_t i = 0; i < VERTEX_INPUT_MASKS_SIZE; i++) {
		vertex_input_masks[i].store(0);
	}
}

RID SceneShaderAngeUnified::ShaderData::get_shader_variant(ShaderVersion p_shader_version, bool p_ubershader) const {
	if (version.is_valid()) {
		ERR_FAIL_NULL_V(SceneShaderAngeUnified::singleton, RID());
		const int variant_id = p_shader_version + (SceneShaderAngeUnified::singleton->use_fp16 ? SHADER_VERSION_MAX * 2 : 0) + (p_ubershader ? SHADER_VERSION_MAX : 0);
		const int group = SceneShaderAngeUnified::singleton->shader.get_variant_to_group(variant_id);
		if (!SceneShaderAngeUnified::singleton->shader.is_group_enabled(group)) {
			SceneShaderAngeUnified::singleton->shader.version_enable_group(version, group);
		}
		return SceneShaderAngeUnified::singleton->shader.version_get_shader(version, variant_id);
	}
	return RID();
}

uint64_t SceneShaderAngeUnified::ShaderData::get_vertex_input_mask(ShaderVersion p_shader_version, bool p_ubershader) {
	uint32_t input_mask_index = p_shader_version + (p_ubershader ? SHADER_VERSION_MAX : 0);
	uint64_t input_mask = vertex_input_masks[input_mask_index].load(std::memory_order_relaxed);
	if (input_mask == 0) {
		RID shader_rid = get_shader_variant(p_shader_version, p_ubershader);
		ERR_FAIL_COND_V(shader_rid.is_null(), 0);
		input_mask = RD::get_singleton()->shader_get_vertex_input_attribute_mask(shader_rid);
		vertex_input_masks[input_mask_index].store(input_mask, std::memory_order_relaxed);
	}
	return input_mask;
}

bool SceneShaderAngeUnified::ShaderData::is_valid() const {
	if (version.is_valid()) {
		ERR_FAIL_NULL_V(SceneShaderAngeUnified::singleton, false);
		return SceneShaderAngeUnified::singleton->shader.version_is_valid(version);
	}
	return false;
}

SceneShaderAngeUnified::ShaderData::ShaderData() :
		shader_list_element(this) {
	pipeline_hash_map.set_creation_object_and_function(this, &ShaderData::_create_pipeline);
	pipeline_hash_map.set_compilations(SceneShaderAngeUnified::singleton->pipeline_compilations, &SceneShaderAngeUnified::singleton_mutex);
}

SceneShaderAngeUnified::ShaderData::~ShaderData() {
	pipeline_hash_map.clear_pipelines();
	if (version.is_valid()) {
		ERR_FAIL_NULL(SceneShaderAngeUnified::singleton);
		SceneShaderAngeUnified::singleton->shader.version_free(version);
	}
}

RendererRD::MaterialStorage::ShaderData *SceneShaderAngeUnified::_create_shader_func() {
	MutexLock lock(SceneShaderAngeUnified::singleton_mutex);
	ShaderData *shader_data = memnew(ShaderData);
	singleton->shader_list.add(&shader_data->shader_list_element);
	return shader_data;
}

void SceneShaderAngeUnified::MaterialData::set_render_priority(int p_priority) {
	priority = p_priority - RSE::MATERIAL_RENDER_PRIORITY_MIN;
}

void SceneShaderAngeUnified::MaterialData::set_next_pass(RID p_pass) {
	next_pass = p_pass;
}

bool SceneShaderAngeUnified::MaterialData::has_static_shadow_inputs() const {
	if (!shader_data->static_shadow || shadow_textures.size() != shader_data->shadow_texture_indices.size() ||
			(!shadow_textures.is_empty() && shadow_texture_code_revision != shader_data->code_revision)) {
		return false;
	}
	RD *rd = RD::get_singleton();
	if ((shader_data->ubo_size || !shader_data->texture_uniforms.is_empty()) && !rd->uniform_set_is_valid(uniform_set)) {
		return false;
	}
	// RD starts image uploads without a tracker and permanently installs one
	// before the first write (even an in-place update through a shared view).
	// Recheck on every candidate, since such writes need not dirty a material.
	for (RID id : shadow_textures) {
		const RD::Texture *tex = rd->texture_owner.get_or_null(id);
		if (!tex || !tex->has_initial_data || tex->owner.is_valid() || tex->draw_tracker) {
			return false;
		}
	}
	return true;
}

bool SceneShaderAngeUnified::MaterialData::update_parameters(const HashMap<StringName, Variant> &p_parameters, bool p_uniform_dirty, bool p_textures_dirty) {
	if (p_uniform_dirty || p_textures_dirty) {
		++param_revision;
	}
	// Mirror only the scalar local bindings that update_textures will resolve.
	// A uniform-only edit does not rebind textures, even after a proxy changes.
	if (p_textures_dirty) {
		shadow_texture_code_revision = shader_data->code_revision;
		shadow_textures.clear();
		if (shader_data->static_shadow) {
			for (uint32_t tex_index : shader_data->shadow_texture_indices) {
				const auto &texture = shader_data->texture_uniforms[tex_index];
				const Variant *value = p_parameters.getptr(texture.name);
				if ((value && value->get_type() != Variant::RID) || (!value && shader_data->default_texture_params.has(texture.name))) {
					break;
				}
				const RID id = value ? RID(*value) : RID();
				if (id.is_valid()) {
					shadow_textures.push_back(RendererRD::TextureStorage::get_singleton()->texture_get_rd_texture(id, texture.use_color));
				} else {
					shadow_textures.push_back(get_default_texture_id(texture.type, texture.hint));
				}
			}
		}
	}
	const Variant *lake = p_parameters.getptr(SNAME("lake_ppr_enabled"));
	lake_ppr = shader_data->single_layer_water && (lake ? bool(*lake) : bool(shader_data->get_default_parameter(SNAME("lake_ppr_enabled"))));
	if (lake_ppr) {
		const Variant *layers = p_parameters.getptr(SNAME("lake_ppr_layers"));
		lake_layers = layers ? uint32_t(int64_t(*layers)) : UINT32_MAX;
	}
	if (p_uniform_dirty || p_textures_dirty) {
		param_version++;
	}
	if (shader_data->version.is_valid()) {
		RID base_shader = SceneShaderAngeUnified::singleton->shader.version_get_shader(shader_data->version, (SceneShaderAngeUnified::singleton->use_fp16 ? SHADER_VERSION_MAX * 2 : 0));
		MutexLock lock(SceneShaderAngeUnified::singleton_mutex);
		return update_parameters_uniform_set(p_parameters, p_uniform_dirty, p_textures_dirty, shader_data->uniforms, shader_data->ubo_offsets.ptr(), shader_data->texture_uniforms, shader_data->default_texture_params, shader_data->ubo_size, uniform_set, base_shader, RenderAngeUnified::MATERIAL_UNIFORM_SET, true, true);
	}
	return false;
}

SceneShaderAngeUnified::MaterialData::~MaterialData() {
	free_parameters_uniform_set(uniform_set);
}

RendererRD::MaterialStorage::MaterialData *SceneShaderAngeUnified::_create_material_func(ShaderData *p_shader) {
	MaterialData *material_data = memnew(MaterialData);
	material_data->shader_data = p_shader;
	return material_data;
}

SceneShaderAngeUnified *SceneShaderAngeUnified::singleton = nullptr;
Mutex SceneShaderAngeUnified::singleton_mutex;

SceneShaderAngeUnified::SceneShaderAngeUnified() {
	singleton = this;
}

void SceneShaderAngeUnified::init(const String p_defines, bool p_disable_ubershaders) {
	RendererRD::MaterialStorage *material_storage = RendererRD::MaterialStorage::get_singleton();

	// XR may supply an external depth image without input attachment usage.
	hw_depth_input = RD::get_singleton()->has_feature(RD::SUPPORTS_DEPTH_INPUT_ATTACHMENT) && !RendererCompositorRD::get_singleton()->is_xr_enabled() &&
			RD::get_singleton()->texture_is_format_supported_for_usage(RD::DATA_FORMAT_D32_SFLOAT_S8_UINT, RenderSceneBuffersRD::get_depth_usage_bits(false, false, false));
	use_fp16 = RD::get_singleton()->has_feature(RD::SUPPORTS_HALF_FLOAT);
	emulate_point_size = !RD::get_singleton()->has_feature(RD::SUPPORTS_POINT_SIZE);

	{
		RD::SamplerState sampler;
		sampler.mag_filter = RD::SAMPLER_FILTER_LINEAR;
		sampler.min_filter = RD::SAMPLER_FILTER_LINEAR;
		sampler.enable_compare = true;
		sampler.compare_op = RD::COMPARE_OP_GREATER;
		shadow_sampler = RD::get_singleton()->sampler_create(sampler);
	}

	{
		auto *rd = RD::get_singleton();
		const String prepass = "\n#define MODE_WATER_PREPASS\n";
		String indirect_prepass = prepass;
		if (rd->get_device_capabilities().fragment_stores_and_atomics) {
			indirect_prepass += "#define WATER_INDIRECT\n";
			if ((rd->limit_get(RD::LIMIT_SUBGROUP_IN_SHADERS) & RD::SHADER_STAGE_FRAGMENT_BIT) &&
					(rd->limit_get(RD::LIMIT_SUBGROUP_OPERATIONS) & RD::SUBGROUP_BASIC_BIT)) {
				indirect_prepass += "#define WATER_SUBGROUP_ELECT\n";
			}
		}
		Vector<ShaderRD::VariantDefine> shader_versions;
		for (uint32_t fp16 = 0; fp16 < 2; fp16++) {
			for (uint32_t ubershader = 0; ubershader < 2; ubershader++) {
				String base_define = fp16 ? "\n#define EXPLICIT_FP16\n" : "";
				const int core_group = fp16 ? (ubershader ? SHADER_GROUP_FP16_UBERSHADER : SHADER_GROUP_FP16) : (ubershader ? SHADER_GROUP_FP32_UBERSHADER : SHADER_GROUP_FP32);
				const int color_group = fp16 ? (ubershader ? SHADER_GROUP_FP16_UBERSHADER : SHADER_GROUP_COLOR_FP16) : (ubershader ? SHADER_GROUP_FP32_UBERSHADER : SHADER_GROUP_COLOR_FP32);
				const int shadow_group = fp16 ? (ubershader ? SHADER_GROUP_FP16_UBERSHADER : SHADER_GROUP_SHADOW_FP16) : (ubershader ? SHADER_GROUP_FP32_UBERSHADER : SHADER_GROUP_SHADOW_FP32);
				const int lightmap_group = fp16 ? SHADER_GROUP_LIGHTMAP_FP16 : SHADER_GROUP_LIGHTMAP_FP32;
				const int shadow_dp_group = fp16 ? SHADER_GROUP_SHADOW_DP_FP16 : SHADER_GROUP_SHADOW_DP_FP32;
				const int depth_material_group = fp16 ? SHADER_GROUP_DEPTH_MATERIAL_FP16 : SHADER_GROUP_DEPTH_MATERIAL_FP32;
				const int rsm_group = fp16 ? SHADER_GROUP_RSM_FP16 : SHADER_GROUP_RSM_FP32;
				const int voxel_group = fp16 ? SHADER_GROUP_VOXEL_FP16 : SHADER_GROUP_VOXEL_FP32;
				const int compact_group = fp16 ? SHADER_GROUP_COMPACT_FP16 : SHADER_GROUP_COMPACT_FP32;
				const int motion_vectors_group = fp16 ? SHADER_GROUP_MOTION_VECTORS_FP16 : SHADER_GROUP_MOTION_VECTORS_FP32;
				const int reactive_group = fp16 ? SHADER_GROUP_REACTIVE_FP16 : SHADER_GROUP_REACTIVE_FP32;
				const int translucency_group = fp16 ? SHADER_GROUP_TRANSLUCENCY_FP16 : SHADER_GROUP_TRANSLUCENCY_FP32;
				const int fog_group = fp16 ? SHADER_GROUP_FOG_FP16 : SHADER_GROUP_FOG_FP32;
				const int fog_group_multiview = fp16 ? SHADER_GROUP_FOG_FP16_MULTIVIEW : SHADER_GROUP_FOG_FP32_MULTIVIEW;
				const int shader_group_multiview = fp16 ? SHADER_GROUP_FP16_MULTIVIEW : SHADER_GROUP_FP32_MULTIVIEW;
				base_define += ubershader ? "\n#define UBERSHADER\n" : "";

				String gbuf_define = base_define + "\n#define MODE_GBUFFER\n";
				if (!use_hw_depth_input()) {
					gbuf_define += "#define HAS_GBUF_DEPTH_OUT\n";
				}

				// Only GBUFFER_PASS is enabled eagerly; COLOR_PASS (heavy forward lighting)
				// and SHADOW_PASS compile lazily per material via ShaderData::get_shader_variant().
				const bool core_default_enabled = !ubershader && (uint32_t(use_fp16) == fp16);
				shader_versions.push_back(ShaderRD::VariantDefine(core_group, gbuf_define, core_default_enabled)); // SHADER_VERSION_GBUFFER_PASS
				shader_versions.push_back(ShaderRD::VariantDefine(color_group, base_define + "", false)); // SHADER_VERSION_COLOR_PASS
				shader_versions.push_back(ShaderRD::VariantDefine(lightmap_group, base_define + "\n#define USE_LIGHTMAP\n", false)); // SHADER_VERSION_LIGHTMAP_COLOR_PASS
				shader_versions.push_back(ShaderRD::VariantDefine(shadow_group, base_define + "\n#define MODE_RENDER_DEPTH\n#define SHADOW_PASS\n", false)); // SHADER_VERSION_SHADOW_PASS
				shader_versions.push_back(ShaderRD::VariantDefine(shadow_dp_group, base_define + "\n#define MODE_RENDER_DEPTH\n#define MODE_DUAL_PARABOLOID\n#define SHADOW_PASS\n", false)); // SHADER_VERSION_SHADOW_PASS_DP
				shader_versions.push_back(ShaderRD::VariantDefine(depth_material_group, base_define + "\n#define MODE_RENDER_DEPTH\n#define MODE_RENDER_MATERIAL\n", false)); // SHADER_VERSION_DEPTH_PASS_WITH_MATERIAL
				shader_versions.push_back(ShaderRD::VariantDefine(rsm_group, base_define + "\n#define MODE_RSM\n", false)); // SHADER_VERSION_RSM_PASS
				shader_versions.push_back(ShaderRD::VariantDefine(voxel_group, base_define + "\n#define MODE_RSM\n#define MODE_VOXEL_CAPTURE\n", false)); // SHADER_VERSION_VOXEL_PASS
				shader_versions.push_back(ShaderRD::VariantDefine(motion_vectors_group, base_define + "\n#define MODE_RENDER_MOTION_VECTORS\n", false)); // SHADER_VERSION_MOTION_VECTORS

				shader_versions.push_back(ShaderRD::VariantDefine(shader_group_multiview, gbuf_define + "\n#define USE_MULTIVIEW\n", false)); // SHADER_VERSION_GBUFFER_PASS_MULTIVIEW
				shader_versions.push_back(ShaderRD::VariantDefine(shader_group_multiview, base_define + "\n#define USE_MULTIVIEW\n", false)); // SHADER_VERSION_COLOR_PASS_MULTIVIEW
				shader_versions.push_back(ShaderRD::VariantDefine(shader_group_multiview, base_define + "\n#define USE_MULTIVIEW\n#define USE_LIGHTMAP\n", false)); // SHADER_VERSION_LIGHTMAP_COLOR_PASS_MULTIVIEW
				shader_versions.push_back(ShaderRD::VariantDefine(shader_group_multiview, base_define + "\n#define USE_MULTIVIEW\n#define MODE_RENDER_DEPTH\n#define SHADOW_PASS\n", false)); // SHADER_VERSION_SHADOW_PASS_MULTIVIEW
				shader_versions.push_back(ShaderRD::VariantDefine(shader_group_multiview, base_define + "\n#define USE_MULTIVIEW\n#define MODE_RENDER_MOTION_VECTORS\n", false)); // SHADER_VERSION_MOTION_VECTORS_MULTIVIEW
				shader_versions.push_back(ShaderRD::VariantDefine(fog_group, gbuf_define + "\n#define DEFER_GBUFFER_FOG\n", false));
				shader_versions.push_back(ShaderRD::VariantDefine(fog_group, base_define + "\n#define WRITE_FOG_MASK\n", false));
				shader_versions.push_back(ShaderRD::VariantDefine(fog_group, base_define + "\n#define USE_LIGHTMAP\n#define WRITE_FOG_MASK\n", false));
				shader_versions.push_back(ShaderRD::VariantDefine(fog_group_multiview, gbuf_define + "\n#define DEFER_GBUFFER_FOG\n#define USE_MULTIVIEW\n", false));
				shader_versions.push_back(ShaderRD::VariantDefine(fog_group_multiview, base_define + "\n#define WRITE_FOG_MASK\n#define USE_MULTIVIEW\n", false));
				shader_versions.push_back(ShaderRD::VariantDefine(fog_group_multiview, base_define + "\n#define USE_LIGHTMAP\n#define WRITE_FOG_MASK\n#define USE_MULTIVIEW\n", false));
				shader_versions.push_back(ShaderRD::VariantDefine(compact_group, base_define + "\n#define MODE_RSM\n#define MODE_COMPACT\n", false));
				shader_versions.push_back(ShaderRD::VariantDefine(shader_group_multiview, base_define + "\n#define MODE_RSM\n#define MODE_COMPACT\n#define USE_MULTIVIEW\n", false));
				shader_versions.push_back(ShaderRD::VariantDefine(reactive_group, base_define + "\n#define WRITE_REACTIVE\n", false));
				shader_versions.push_back(ShaderRD::VariantDefine(reactive_group, base_define + "\n#define WRITE_REACTIVE\n#define USE_LIGHTMAP\n", false));
				shader_versions.push_back(ShaderRD::VariantDefine(shader_group_multiview, base_define + "\n#define WRITE_REACTIVE\n#define USE_MULTIVIEW\n", false));
				shader_versions.push_back(ShaderRD::VariantDefine(shader_group_multiview, base_define + "\n#define WRITE_REACTIVE\n#define USE_LIGHTMAP\n#define USE_MULTIVIEW\n", false));
				shader_versions.push_back(ShaderRD::VariantDefine(reactive_group, base_define + "\n#define WRITE_REACTIVE\n", false));
				shader_versions.push_back(ShaderRD::VariantDefine(shader_group_multiview, base_define + "\n#define WRITE_REACTIVE\n#define USE_MULTIVIEW\n", false));
				shader_versions.push_back(ShaderRD::VariantDefine(translucency_group, base_define + "\n#define SEPARATE_TRANSLUCENCY\n", false));
				shader_versions.push_back(ShaderRD::VariantDefine(translucency_group, base_define + "\n#define SEPARATE_TRANSLUCENCY\n#define USE_LIGHTMAP\n", false));
				shader_versions.push_back(ShaderRD::VariantDefine(shader_group_multiview, base_define + "\n#define SEPARATE_TRANSLUCENCY\n#define USE_MULTIVIEW\n", false));
				shader_versions.push_back(ShaderRD::VariantDefine(shader_group_multiview, base_define + "\n#define SEPARATE_TRANSLUCENCY\n#define USE_LIGHTMAP\n#define USE_MULTIVIEW\n", false));
				const int water_group = fp16 ? SHADER_GROUP_WATER_FP16 : SHADER_GROUP_WATER_FP32;
				shader_versions.push_back(ShaderRD::VariantDefine(water_group, base_define + "\n#define MODE_WATER_SUBPASS\n", false));
				shader_versions.push_back(ShaderRD::VariantDefine(water_group, base_define + "\n#define MODE_WATER_SUBPASS\n#define USE_LIGHTMAP\n", false));
				shader_versions.push_back(ShaderRD::VariantDefine(water_group, base_define + prepass, false));
				shader_versions.push_back(ShaderRD::VariantDefine(water_group, base_define + indirect_prepass, false));
				shader_versions.push_back(ShaderRD::VariantDefine(water_group, base_define + "\n#define MODE_WATER_UNDERSIDE\n", false));
				shader_versions.push_back(ShaderRD::VariantDefine(water_group, base_define + "\n#define MODE_WATER_UNDERSIDE\n#define MODE_WATER_SUBPASS\n", false));
				const int early_group = fp16 ? SHADER_GROUP_WATER_EARLY_Z_FP16 : SHADER_GROUP_WATER_EARLY_Z_FP32;
				const String early_water = base_define + "\n#define MODE_WATER_EARLY_Z\n";
				shader_versions.push_back(ShaderRD::VariantDefine(early_group, early_water, false));
				shader_versions.push_back(ShaderRD::VariantDefine(early_group, early_water + "#define USE_LIGHTMAP\n", false));
				shader_versions.push_back(ShaderRD::VariantDefine(early_group, early_water + "#define MODE_WATER_SUBPASS\n", false));
				shader_versions.push_back(ShaderRD::VariantDefine(early_group, early_water + "#define MODE_WATER_SUBPASS\n#define USE_LIGHTMAP\n", false));
				shader_versions.push_back(ShaderRD::VariantDefine(water_group, base_define + "\n#define MODE_WATER_UNDERSIDE\n#define WRITE_REACTIVE\n", false));
				shader_versions.push_back(ShaderRD::VariantDefine(early_group, early_water + "#define WRITE_REACTIVE\n", false));
				shader_versions.push_back(ShaderRD::VariantDefine(early_group, early_water + "#define USE_LIGHTMAP\n#define WRITE_REACTIVE\n", false));
			}
		}

		Vector<RD::PipelineImmutableSampler> immutable_samplers;
		RD::PipelineImmutableSampler immutable_shadow_sampler;
		immutable_shadow_sampler.binding = 2;
		immutable_shadow_sampler.append_id(shadow_sampler);
		immutable_shadow_sampler.uniform_type = RenderingDeviceCommons::UNIFORM_TYPE_SAMPLER;
		immutable_samplers.push_back(immutable_shadow_sampler);

		Vector<uint64_t> dynamic_buffers;
		dynamic_buffers.push_back(ShaderRD::DynamicBuffer::encode(RenderAngeUnified::RENDER_PASS_UNIFORM_SET, 0));
		dynamic_buffers.push_back(ShaderRD::DynamicBuffer::encode(RenderAngeUnified::RENDER_PASS_UNIFORM_SET, 1));
		shader.initialize(shader_versions, p_defines, immutable_samplers, dynamic_buffers);

		if (p_disable_ubershaders) {
			for (uint32_t fp16 = 0; fp16 < 2; fp16++) {
				const int base_idx = int(fp16 * SHADER_VERSION_MAX * 2 + SHADER_VERSION_MAX);
				for (int v = 0; v < SHADER_VERSION_MAX; v++) {
					shader.set_variant_enabled(base_idx + v, false);
				}
			}
		}

		if (RendererCompositorRD::get_singleton()->is_xr_enabled()) {
			enable_multiview_shader_group();
		}
	}

	material_storage->shader_set_data_request_function(RendererRD::MaterialStorage::SHADER_TYPE_3D, _create_shader_funcs);
	material_storage->material_set_data_request_function(RendererRD::MaterialStorage::SHADER_TYPE_3D, _create_material_funcs);

	{
		ShaderCompiler::DefaultIdentifierActions actions;

		actions.renames["MODEL_MATRIX"] = "read_model_matrix";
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

		actions.renames["WATER_HIT"] = "water_hit";
		actions.renames["WATER_RECEIVER_HEIGHT"] = "(water_receiver_surface_y(ange_inv_view_point(water_hit.xyz).xz))";
		actions.custom_samplers["WATER_ABSORPTION_LUT"] = "SAMPLER_LINEAR_CLAMP";
		actions.renames["WATER_ABSORPTION_LUT"] = "water_absorption_lut";
		actions.custom_samplers["WATER_DETAIL_ATLAS"] = "SAMPLER_LINEAR_WITH_MIPMAPS_REPEAT";
		actions.renames["WATER_DETAIL_ATLAS"] = "water_detail_atlas";
		actions.custom_samplers["WATER_LINEAR_DEPTH"] = "SAMPLER_LINEAR_CLAMP";
		actions.renames["WATER_LINEAR_DEPTH"] = "water_hiz";
		actions.custom_samplers["WATER_RAIN_FLIPBOOK"] = "SAMPLER_LINEAR_CLAMP";
		actions.renames["WATER_RAIN_FLIPBOOK"] = "water_rain_flipbook";
		actions.custom_samplers["WATER_BREAKER_LUT"] = "SAMPLER_LINEAR_CLAMP";
		actions.renames["WATER_BREAKER_LUT"] = "water_breaker_lut";
		actions.renames["WATER_TIER_FLAGS"] = "ange_water_tier_flags()";
		actions.renames["WATER_PREPASS"] = "water_prepass";
		actions.custom_samplers["WATER_CAUSTICS_MAP"] = "SAMPLER_LINEAR_WITH_MIPMAPS_REPEAT";
		actions.renames["WATER_CAUSTICS_MAP"] = "water_caustics_map";
		actions.renames["WATER_CAUSTIC_PARAMS"] = "ange_unified.water_caustic_params";
		actions.renames["WATER_SUN_XZ"] = "ange_unified.water_ray_controls.zw";
		actions.renames["WATER_BUDGET"] = "ange_unified.water_budget";
		actions.renames["WATER_TRANSMISSION"] = "water_transmission_highp";
		actions.renames["WATER_SCATTERING"] = "water_scattering_highp";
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
		actions.renames["FRONT_FACING"] = "gl_FrontFacing";
		actions.renames["NORMAL_MAP"] = "normal_map_highp";
		actions.renames["NORMAL_MAP_DEPTH"] = "normal_map_depth_highp";
		actions.renames["BENT_NORMAL_MAP"] = "bent_normal_map_highp";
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
		// Opt-in hint_depth_texture alias for transparent materials. Set 1:36
		// is only read by the contact pass during opaque lighting.
		actions.usage_defines["ange_lake_displacement"] = "#define ANGE_LAKE_USED\n";
		actions.renames["ange_lake_displacement"] = "lake_displacement";
		actions.renames["ange_lake_normal"] = "lake_normal";
		actions.renames["ange_lake_planar"] = "lake_planar";
		actions.custom_samplers["ange_lake_displacement"] = "SAMPLER_LINEAR_REPEAT";
		actions.custom_samplers["ange_lake_normal"] = "SAMPLER_LINEAR_REPEAT";
		actions.custom_samplers["ange_lake_planar"] = "SAMPLER_LINEAR_CLAMP";
		actions.renames["ange_linear_hiz"] = "prev_depth_pyramid";
		actions.custom_samplers["ange_linear_hiz"] = "SAMPLER_NEAREST_WITH_MIPMAPS_CLAMP";
		actions.usage_defines["ange_linear_hiz"] = "#define ANGE_LINEAR_HIZ_USED\n";
		actions.renames["FOG"] = "fog_highp";
		actions.renames["RADIANCE"] = "custom_radiance_highp";
		actions.renames["IRRADIANCE"] = "custom_irradiance_highp";
		actions.renames["BONE_INDICES"] = "bone_attrib";
		actions.renames["BONE_WEIGHTS"] = "weight_attrib";
		actions.renames["CUSTOM0"] = "custom0_attrib";
		actions.renames["CUSTOM1"] = "custom1_attrib";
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
		actions.usage_defines["MODEL_NORMAL_MATRIX"] = "#define MODEL_NORMAL_MATRIX_USED\n";
		actions.usage_defines["MODELVIEW_MATRIX"] = "#define MODELVIEW_MATRIX_USED\n";
		actions.usage_defines["MODELVIEW_NORMAL_MATRIX"] = "#define MODELVIEW_NORMAL_MATRIX_USED\n";
		actions.usage_defines["VIEW_MATRIX"] = "#define VIEW_MATRIX_USED\n";
		actions.usage_defines["INV_VIEW_MATRIX"] = "#define INV_VIEW_MATRIX_USED\n";
		actions.usage_defines["CAMERA_POSITION_WORLD"] = "@INV_VIEW_MATRIX";
		actions.usage_defines["CAMERA_DIRECTION_WORLD"] = "@INV_VIEW_MATRIX";
		actions.usage_defines["NODE_POSITION_WORLD"] = "@MODEL_MATRIX";
		actions.usage_defines["NODE_POSITION_VIEW"] = "#define NODE_POSITION_VIEW_USED\n";
		actions.usage_defines["VIEW"] = "#define VIEW_USED\n";
		actions.usage_defines["EMISSION"] = "#define EMISSION_USED\n";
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
			actions.render_mode_defines["vertex_lighting"] = "#define USE_VERTEX_LIGHTING\n";
		}

		actions.render_mode_defines["debug_shadow_splits"] = "#define DEBUG_DRAW_PSSM_SPLITS\n";
		actions.render_mode_defines["single_layer_water"] = "#define SINGLE_LAYER_WATER\n";
		actions.render_mode_defines["fog_disabled"] = "#define FOG_DISABLED\n";
		actions.render_mode_defines["specular_occlusion_disabled"] = "#define SPECULAR_OCCLUSION_DISABLED\n";

		actions.base_texture_binding_index = 1;
		actions.texture_layout_set = RenderAngeUnified::MATERIAL_UNIFORM_SET;
		actions.base_uniform_string = "material.";
		actions.base_varying_index = 15;

		actions.default_filter = ShaderLanguage::FILTER_LINEAR_MIPMAP;
		actions.default_repeat = ShaderLanguage::REPEAT_ENABLE;
		actions.global_buffer_array_variable = "global_shader_uniforms.data";
		actions.instance_uniform_index_variable = "instances.data[draw_call.instance_index].instance_uniforms_ofs";

		actions.apply_luminance_multiplier = true;
		actions.check_multiview_samplers = true;

		compiler.initialize(actions);
	}
}

void SceneShaderAngeUnified::ensure_default_material() {
	if (default_shader_rd.is_valid()) {
		return;
	}
	RendererRD::MaterialStorage *material_storage = RendererRD::MaterialStorage::get_singleton();

	default_shader = material_storage->shader_allocate();
	material_storage->shader_initialize(default_shader);
	material_storage->shader_set_code(default_shader, R"(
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
	default_shader_rd = shader.version_get_shader(md->shader_data->version, (use_fp16 ? SHADER_VERSION_MAX * 2 : 0) + SHADER_VERSION_GBUFFER_PASS);

	default_material_shader_ptr = md->shader_data;
	default_material_uniform_set = md->uniform_set;

	default_vec4_xform_buffer = RD::get_singleton()->storage_buffer_create(256);
	Vector<RD::Uniform> uniforms;
	RD::Uniform u;
	u.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
	u.append_id(default_vec4_xform_buffer);
	u.binding = 0;
	uniforms.push_back(u);

	default_vec4_xform_uniform_set = RD::get_singleton()->uniform_set_create(uniforms, default_shader_rd, RenderAngeUnified::TRANSFORMS_UNIFORM_SET);
}

void SceneShaderAngeUnified::ensure_overdraw_material() {
	if (overdraw_material.is_valid()) {
		return;
	}
	RendererRD::MaterialStorage *material_storage = RendererRD::MaterialStorage::get_singleton();

	overdraw_material_shader = material_storage->shader_allocate();
	material_storage->shader_initialize(overdraw_material_shader);
	material_storage->shader_set_code(overdraw_material_shader, R"(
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

void SceneShaderAngeUnified::ensure_debug_shadow_splits_material() {
	if (debug_shadow_splits_material.is_valid()) {
		return;
	}
	RendererRD::MaterialStorage *material_storage = RendererRD::MaterialStorage::get_singleton();

	debug_shadow_splits_material_shader = material_storage->shader_allocate();
	material_storage->shader_initialize(debug_shadow_splits_material_shader);
	material_storage->shader_set_code(debug_shadow_splits_material_shader, R"(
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

void SceneShaderAngeUnified::set_default_specialization(const ShaderSpecialization &p_specialization) {
	default_specialization = p_specialization;
	for (SelfList<ShaderData> *E = shader_list.first(); E; E = E->next()) {
		E->self()->pipeline_hash_map.clear_pipelines();
	}
}

uint32_t SceneShaderAngeUnified::get_pipeline_compilations(RSE::PipelineSource p_source) {
	MutexLock lock(SceneShaderAngeUnified::singleton_mutex);
	return pipeline_compilations[p_source];
}

void SceneShaderAngeUnified::enable_deferred_fog_shader_group(bool p_multiview) {
	if (use_fp16) {
		shader.enable_group(p_multiview ? SHADER_GROUP_FOG_FP16_MULTIVIEW : SHADER_GROUP_FOG_FP16);
	} else {
		shader.enable_group(p_multiview ? SHADER_GROUP_FOG_FP32_MULTIVIEW : SHADER_GROUP_FOG_FP32);
	}
}

void SceneShaderAngeUnified::enable_fp32_shader_group() {
	shader.enable_group(SHADER_GROUP_FP32);
	if (is_multiview_shader_group_enabled()) {
		enable_multiview_shader_group();
	}
}

void SceneShaderAngeUnified::enable_fp16_shader_group() {
	shader.enable_group(SHADER_GROUP_FP16);
	if (is_multiview_shader_group_enabled()) {
		enable_multiview_shader_group();
	}
}

void SceneShaderAngeUnified::enable_multiview_shader_group() {
	if (shader.is_group_enabled(SHADER_GROUP_FP32)) {
		shader.enable_group(SHADER_GROUP_FP32_MULTIVIEW);
	}
	if (shader.is_group_enabled(SHADER_GROUP_FP16)) {
		shader.enable_group(SHADER_GROUP_FP16_MULTIVIEW);
	}
}

bool SceneShaderAngeUnified::is_multiview_shader_group_enabled() const {
	return shader.is_group_enabled(SHADER_GROUP_FP32_MULTIVIEW) || shader.is_group_enabled(SHADER_GROUP_FP16_MULTIVIEW);
}

SceneShaderAngeUnified::~SceneShaderAngeUnified() {
	RendererRD::MaterialStorage *material_storage = RendererRD::MaterialStorage::get_singleton();

	if (default_vec4_xform_buffer.is_valid()) {
		RD::get_singleton()->free_rid(default_vec4_xform_buffer);
	}
	if (shadow_sampler.is_valid()) {
		RD::get_singleton()->free_rid(shadow_sampler);
	}

	if (overdraw_material_shader.is_valid()) {
		material_storage->shader_free(overdraw_material_shader);
	}
	if (default_shader.is_valid()) {
		material_storage->shader_free(default_shader);
	}
	if (debug_shadow_splits_material_shader.is_valid()) {
		material_storage->shader_free(debug_shadow_splits_material_shader);
	}

	if (overdraw_material.is_valid()) {
		material_storage->material_free(overdraw_material);
	}
	if (default_material.is_valid()) {
		material_storage->material_free(default_material);
	}
	if (debug_shadow_splits_material.is_valid()) {
		material_storage->material_free(debug_shadow_splits_material);
	}
}
