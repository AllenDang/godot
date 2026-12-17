#[vertex]

#version 450

#VERSION_DEFINES

#include "../half_inc.glsl"
#include "scene_ange_unified_inc.glsl"

#if defined(SHADOW_PASS) && !defined(MODE_DUAL_PARABOLOID) && !defined(MODE_RENDER_MATERIAL) && !defined(UBERSHADER) && !defined(ALPHA_SCISSOR_USED) && !defined(ALPHA_HASH_USED) && !defined(ALPHA_ANTIALIASING_EDGE_USED) && !defined(USE_OPAQUE_PREPASS) && !defined(FRAGMENT_DISCARD_USED) && !defined(FRAGMENT_DEPTH_USED)
#define ANGE_SHADOW_DEPTH_ONLY
#endif

#define SHADER_IS_SRGB false
#define SHADER_SPACE_FAR 0.0

#ifdef SHADOW_PASS
#ifdef UBERSHADER
#define IN_SHADOW_PASS bool(scene_data_block.data.flags & SCENE_DATA_FLAGS_IN_SHADOW_PASS)
#else
#define IN_SHADOW_PASS sc_in_shadow_pass()
#endif
#else
#define IN_SHADOW_PASS false
#endif

#ifdef USE_MULTIVIEW
#define OUTPUT_IS_MULTIVIEW true
#else
#define OUTPUT_IS_MULTIVIEW false
#endif

/* INPUT ATTRIBS */

layout(location = 0) in vec4 vertex_angle_attrib;

#ifdef NORMAL_USED
layout(location = 1) in vec4 axis_tangent_attrib;
#endif

#if defined(COLOR_USED)
layout(location = 3) in vec4 color_attrib;
#endif

#ifdef UV_USED
layout(location = 4) in vec2 uv_attrib;
#endif

#if defined(UV2_USED) || defined(USE_LIGHTMAP) || defined(MODE_RENDER_MATERIAL)
layout(location = 5) in vec2 uv2_attrib;
#endif

#if defined(CUSTOM0_USED)
layout(location = 6) in vec4 custom0_attrib;
#endif

#if defined(CUSTOM1_USED)
layout(location = 7) in vec4 custom1_attrib;
#endif

#if defined(CUSTOM2_USED)
layout(location = 8) in vec4 custom2_attrib;
#endif

#if defined(CUSTOM3_USED)
layout(location = 9) in vec4 custom3_attrib;
#endif

#if defined(BONES_USED) || defined(USE_PARTICLE_TRAILS)
layout(location = 10) in uvec4 bone_attrib;
#endif

#if defined(WEIGHTS_USED) || defined(USE_PARTICLE_TRAILS)
layout(location = 11) in vec4 weight_attrib;
#endif

#if defined(MODE_RENDER_MOTION_VECTORS)
layout(location = 12) in vec4 previous_vertex_attrib;

#if defined(NORMAL_USED) || defined(TANGENT_USED)
layout(location = 13) in vec4 previous_normal_attrib;
#endif
#endif

void axis_angle_to_tbn(vec3 axis, float angle, out vec3 tangent, out vec3 binormal, out vec3 normal) {
	float c = cos(angle);
	float s = sin(angle);
	vec3 omc_axis = (1.0 - c) * axis;
	vec3 s_axis = s * axis;
	tangent = omc_axis.xxx * axis + vec3(c, -s_axis.z, s_axis.y);
	binormal = omc_axis.yyy * axis + vec3(s_axis.z, c, -s_axis.x);
	normal = omc_axis.zzz * axis + vec3(-s_axis.y, s_axis.x, c);
}

/* Varyings */

#ifndef ANGE_SHADOW_DEPTH_ONLY
layout(location = 0) out vec3 vertex_interp;

#ifdef NORMAL_USED
layout(location = 1) out vec3 normal_interp;
#endif

#if defined(COLOR_USED)
layout(location = 2) out vec4 color_interp;
#endif

#ifdef UV_USED
layout(location = 3) out vec2 uv_interp;
#endif

#if defined(UV2_USED) || defined(USE_LIGHTMAP)
layout(location = 4) out vec2 uv2_interp;
#endif

#ifdef ANGE_TANGENT_FRAME_ACTIVE
layout(location = 5) out vec3 tangent_interp;
layout(location = 6) out vec3 binormal_interp;
#endif
#endif // !ANGE_SHADOW_DEPTH_ONLY

#if !defined(MODE_RENDER_DEPTH) && !defined(MODE_UNSHADED) && !defined(MODE_GBUFFER) && !defined(MODE_RSM) && defined(USE_VERTEX_LIGHTING)
layout(location = 7) out vec4 diffuse_light_interp;
layout(location = 8) out vec4 specular_light_interp;

#include "../scene_forward_vertex_lights_inc.glsl"
#endif

#ifdef MATERIAL_UNIFORMS_USED
/* clang-format off */
layout(set = MATERIAL_UNIFORM_SET, binding = 0, std140) uniform MaterialUniforms {
#MATERIAL_UNIFORMS
} material;
/* clang-format on */
#endif

#ifdef MODE_DUAL_PARABOLOID
layout(location = 9) out float dp_clip;
#endif

#if defined(MODE_RENDER_MOTION_VECTORS)
layout(location = 12) out highp vec4 screen_position;
layout(location = 13) out highp vec4 prev_screen_position;
#endif

#ifdef USE_MULTIVIEW
#extension GL_EXT_multiview : enable
#define ViewIndex gl_ViewIndex
vec3 multiview_uv(vec2 uv) {
	return vec3(uv, ViewIndex);
}
ivec3 multiview_uv(ivec2 uv) {
	return ivec3(uv, int(ViewIndex));
}
#else
#define ViewIndex 0
vec2 multiview_uv(vec2 uv) {
	return uv;
}
ivec2 multiview_uv(ivec2 uv) {
	return uv;
}
#endif

#if defined(POINT_SIZE_USED) && defined(POINT_COORD_USED)
layout(location = 14) out vec2 point_coord_interp;
#endif

invariant gl_Position;

#GLOBALS

#define scene_data scene_data_block.data

#ifdef USE_DOUBLE_PRECISION
vec3 quick_two_sum(vec3 a, vec3 b, out vec3 out_p) {
	vec3 s = a + b;
	out_p = b - (s - a);
	return s;
}

vec3 two_sum(vec3 a, vec3 b, out vec3 out_p) {
	vec3 s = a + b;
	vec3 v = s - a;
	out_p = (a - (s - v)) + (b - v);
	return s;
}

vec3 double_add_vec3(vec3 base_a, vec3 prec_a, vec3 base_b, vec3 prec_b, out vec3 out_precision) {
	vec3 s, t, se, te;
	s = two_sum(base_a, base_b, se);
	t = two_sum(prec_a, prec_b, te);
	se += t;
	s = quick_two_sum(s, se, se);
	se += te;
	s = quick_two_sum(s, se, out_precision);
	return s;
}
#endif

uint multimesh_stride() {
	uint stride = sc_multimesh_format_2d() ? 2 : 3;
	stride += sc_multimesh_has_color() ? 1 : 0;
	stride += sc_multimesh_has_custom_data() ? 1 : 0;
	return stride;
}

void _unpack_vertex_attributes(vec4 p_vertex_in, vec3 p_compressed_aabb_position, vec3 p_compressed_aabb_size,
#if defined(NORMAL_USED) || defined(TANGENT_USED)
		vec4 p_normal_in,
#ifdef NORMAL_USED
		out vec3 r_normal,
#endif
		out vec3 r_tangent,
		out vec3 r_binormal,
#endif
		out vec3 r_vertex) {
	r_vertex = p_vertex_in.xyz * p_compressed_aabb_size + p_compressed_aabb_position;
#ifdef NORMAL_USED
	r_normal = oct_to_vec3(p_normal_in.xy * 2.0 - 1.0);
#endif

#if defined(NORMAL_USED) || defined(ANGE_TANGENT_FRAME_ACTIVE)
	float binormal_sign;
	if (p_normal_in.z > 0.0 || p_normal_in.w < 1.0) {
		vec2 signed_tangent_attrib = p_normal_in.zw * 2.0 - 1.0;
		r_tangent = oct_to_vec3(vec2(signed_tangent_attrib.x, abs(signed_tangent_attrib.y) * 2.0 - 1.0));
		binormal_sign = sign(signed_tangent_attrib.y);
		r_binormal = normalize(cross(r_normal, r_tangent) * binormal_sign);
	} else {
		float angle = p_vertex_in.w;
		binormal_sign = angle > 0.5 ? 1.0 : -1.0;
		angle = abs(angle * 2.0 - 1.0) * M_PI;
		vec3 axis = r_normal;
		axis_angle_to_tbn(axis, angle, r_tangent, r_binormal, r_normal);
		r_binormal *= binormal_sign;
	}
#endif
}

void vertex_shader(in vec3 vertex,
#ifdef NORMAL_USED
		in vec3 normal_highp,
#endif
#if defined(NORMAL_USED) || defined(TANGENT_USED)
		in vec3 tangent_highp,
		in vec3 binormal_highp,
#endif
		in uint instance_index, in uint multimesh_offset, in mat3x4 in_model_matrix,
#ifdef USE_DOUBLE_PRECISION
		in vec3 model_precision,
		in vec3 view_precision,
#endif
#ifdef MODE_DUAL_PARABOLOID
		in float dual_paraboloid_side,
		in float z_far,
#endif
#if defined(MODE_RENDER_DEPTH) || defined(MODE_RENDER_MATERIAL)
		in uint scene_flags,
#endif
		in mat4 projection_matrix,
		in mat4 inv_projection_matrix,
#ifdef USE_MULTIVIEW
		in vec4 scene_eye_offset,
#endif
		in mat3x4 in_view_matrix,
		in mat3x4 in_inv_view_matrix,
		in vec2 viewport_size,
		in uint scene_directional_light_count,
		out vec4 screen_position_output) {
	vec4 instance_custom = vec4(0.0);
#ifdef ANGE_SHADOW_DEPTH_ONLY
	vec3 vertex_interp;
#ifdef UV_USED
	vec2 uv_interp;
#endif
#if defined(UV2_USED) || defined(USE_LIGHTMAP)
	vec2 uv2_interp;
#endif
#endif
#if defined(COLOR_USED)
	vec4 color_highp = color_attrib;
#endif

	mat4 inv_view_matrix = transpose(mat4(in_inv_view_matrix[0],
			in_inv_view_matrix[1],
			in_inv_view_matrix[2],
			vec4(0.0, 0.0, 0.0, 1.0)));

	mat4 model_matrix = transpose(mat4(in_model_matrix[0],
			in_model_matrix[1],
			in_model_matrix[2],
			vec4(0.0, 0.0, 0.0, 1.0)));

#if defined(NORMAL_USED) || defined(ANGE_TANGENT_FRAME_ACTIVE) || defined(MODEL_NORMAL_MATRIX_USED) || defined(MODELVIEW_NORMAL_MATRIX_USED)
	mat3 model_normal_matrix;
	if (bool(instances.data[instance_index].flags & INSTANCE_FLAGS_NON_UNIFORM_SCALE)) {
		model_normal_matrix = transpose(inverse(mat3(model_matrix)));
	} else {
		model_normal_matrix = mat3(model_matrix);
	}
#endif

	mat4 matrix;
	mat4 read_model_matrix = model_matrix;

	if (sc_multimesh()) {
#ifdef USE_PARTICLE_TRAILS
		uint trail_size = (instances.data[instance_index].flags >> INSTANCE_FLAGS_PARTICLE_TRAIL_SHIFT) & INSTANCE_FLAGS_PARTICLE_TRAIL_MASK;
		uint stride = 3 + 1 + 1;
		uint offset = trail_size * stride * INSTANCE_INDEX;

#ifdef COLOR_USED
		vec4 pcolor;
#endif
		{
			uint boffset = offset + bone_attrib.x * stride;
			matrix = mat4(transforms.data[boffset + 0], transforms.data[boffset + 1], transforms.data[boffset + 2], vec4(0.0, 0.0, 0.0, 1.0)) * weight_attrib.x;
#ifdef COLOR_USED
			pcolor = transforms.data[boffset + 3] * weight_attrib.x;
#endif
		}
		if (weight_attrib.y > 0.001) {
			uint boffset = offset + bone_attrib.y * stride;
			matrix += mat4(transforms.data[boffset + 0], transforms.data[boffset + 1], transforms.data[boffset + 2], vec4(0.0, 0.0, 0.0, 1.0)) * weight_attrib.y;
#ifdef COLOR_USED
			pcolor += transforms.data[boffset + 3] * weight_attrib.y;
#endif
		}
		if (weight_attrib.z > 0.001) {
			uint boffset = offset + bone_attrib.z * stride;
			matrix += mat4(transforms.data[boffset + 0], transforms.data[boffset + 1], transforms.data[boffset + 2], vec4(0.0, 0.0, 0.0, 1.0)) * weight_attrib.z;
#ifdef COLOR_USED
			pcolor += transforms.data[boffset + 3] * weight_attrib.z;
#endif
		}
		if (weight_attrib.w > 0.001) {
			uint boffset = offset + bone_attrib.w * stride;
			matrix += mat4(transforms.data[boffset + 0], transforms.data[boffset + 1], transforms.data[boffset + 2], vec4(0.0, 0.0, 0.0, 1.0)) * weight_attrib.w;
#ifdef COLOR_USED
			pcolor += transforms.data[boffset + 3] * weight_attrib.w;
#endif
		}

		instance_custom = transforms.data[offset + 4];
#ifdef COLOR_USED
		color_highp *= pcolor;
#endif
#else
		uint stride = multimesh_stride();
		uint offset = stride * (INSTANCE_INDEX + multimesh_offset);

		if (sc_multimesh_format_2d()) {
			matrix = mat4(transforms.data[offset + 0], transforms.data[offset + 1], vec4(0.0, 0.0, 1.0, 0.0), vec4(0.0, 0.0, 0.0, 1.0));
			offset += 2;
		} else {
			matrix = mat4(transforms.data[offset + 0], transforms.data[offset + 1], transforms.data[offset + 2], vec4(0.0, 0.0, 0.0, 1.0));
			offset += 3;
		}

		if (sc_multimesh_has_color()) {
#ifdef COLOR_USED
			color_highp *= transforms.data[offset];
#endif
			offset += 1;
		}

		if (sc_multimesh_has_custom_data()) {
			instance_custom = transforms.data[offset];
		}
#endif
		matrix = transpose(matrix);

#if !defined(USE_DOUBLE_PRECISION) || defined(SKIP_TRANSFORM_USED) || defined(VERTEX_WORLD_COORDS_USED) || defined(MODEL_MATRIX_USED)
		read_model_matrix = model_matrix * matrix;
#if !defined(USE_DOUBLE_PRECISION) || defined(SKIP_TRANSFORM_USED) || defined(VERTEX_WORLD_COORDS_USED)
		model_matrix = read_model_matrix;
#endif
#endif
#if defined(NORMAL_USED) || defined(ANGE_TANGENT_FRAME_ACTIVE) || defined(MODEL_NORMAL_MATRIX_USED) || defined(MODELVIEW_NORMAL_MATRIX_USED)
		model_normal_matrix = model_normal_matrix * mat3(matrix);
#endif
	}

#ifdef UV_USED
	uv_interp = uv_attrib;
#endif

#if defined(UV2_USED) || defined(USE_LIGHTMAP)
	uv2_interp = uv2_attrib;
#endif

	vec4 uv_scale = instances.data[instance_index].uv_scale;
	if (uv_scale != vec4(0.0)) {
#ifdef UV_USED
		uv_interp = (uv_interp - 0.5) * uv_scale.xy;
#endif
#if defined(UV2_USED) || defined(USE_LIGHTMAP)
		uv2_interp = (uv2_interp - 0.5) * uv_scale.zw;
#endif
	}

#ifdef OVERRIDE_POSITION
	vec4 position = vec4(1.0);
#endif

#ifdef USE_MULTIVIEW
	vec3 eye_offset = scene_eye_offset.xyz;
#else
	vec3 eye_offset = vec3(0.0, 0.0, 0.0);
#endif

#if !defined(SKIP_TRANSFORM_USED) && defined(VERTEX_WORLD_COORDS_USED)
	vertex = (model_matrix * vec4(vertex, 1.0)).xyz;
#ifdef NORMAL_USED
	// For correct non-uniform scale handling, normal has to be transformed by normal matrix, but tangent vectors need to use model matrix as is
	normal_highp = model_normal_matrix * normal_highp;
#endif
#ifdef ANGE_TANGENT_FRAME_ACTIVE
	// For non-uniform scale, this produces non-orthogonal TBNs; ideally binormal should be reconstructed in fragment shader with cross
	tangent_highp = mat3(model_matrix) * tangent_highp;
	binormal_highp = mat3(model_matrix) * binormal_highp;
#endif
#endif

#ifdef Z_CLIP_SCALE_USED
	float z_clip_scale = 1.0;
#endif

	float roughness_highp = 1.0;

	mat4 read_view_matrix = transpose(mat4(in_view_matrix[0],
			in_view_matrix[1],
			in_view_matrix[2],
			vec4(0.0, 0.0, 0.0, 1.0)));

#ifdef USE_DOUBLE_PRECISION
	mat4 modelview = read_view_matrix * model_matrix;
	vec3 model_origin = model_matrix[3].xyz;
	if (sc_multimesh()) {
		modelview = modelview * matrix;
		vec3 instance_origin = mat3(model_matrix) * matrix[3].xyz;
		model_origin = double_add_vec3(model_origin, model_precision, instance_origin, vec3(0.0), model_precision);
	}
	vec3 temp_precision;
	modelview[3].xyz = double_add_vec3(model_origin, model_precision, inv_view_matrix[3].xyz, view_precision, temp_precision);
	modelview[3].xyz = mat3(read_view_matrix) * modelview[3].xyz;
#else
	mat4 modelview = read_view_matrix * model_matrix;
#endif
#if defined(NORMAL_USED) || defined(ANGE_TANGENT_FRAME_ACTIVE) || defined(MODEL_NORMAL_MATRIX_USED) || defined(MODELVIEW_NORMAL_MATRIX_USED)
	mat3 modelview_normal = mat3(read_view_matrix) * model_normal_matrix;
#endif
	vec2 read_viewport_size = scene_data.viewport_size;

#ifdef POINT_SIZE_USED
	float point_size = 1.0;
#endif

	{
#CODE : VERTEX
	}

#if defined(COLOR_USED) && !defined(ANGE_SHADOW_DEPTH_ONLY)
	color_interp = hvec4(color_highp);
#endif

	half roughness = half(roughness_highp);

#if !defined(SKIP_TRANSFORM_USED) && !defined(VERTEX_WORLD_COORDS_USED)
	vertex = (modelview * vec4(vertex, 1.0)).xyz;
#ifndef ANGE_SHADOW_DEPTH_ONLY
#ifdef NORMAL_USED
	// For correct non-uniform scale handling, normal has to be transformed by normal matrix, but tangent vectors need to use model matrix as is
	normal_highp = modelview_normal * normal_highp;
#endif
#ifdef ANGE_TANGENT_FRAME_ACTIVE
	// For non-uniform scale, this produces non-orthogonal TBNs; ideally binormal should be reconstructed in fragment shader with cross
	tangent_highp = mat3(modelview) * tangent_highp;
	binormal_highp = mat3(modelview) * binormal_highp;
#endif
#endif
#endif

#if !defined(SKIP_TRANSFORM_USED) && defined(VERTEX_WORLD_COORDS_USED)
	vertex = (read_view_matrix * vec4(vertex, 1.0)).xyz;
#ifndef ANGE_SHADOW_DEPTH_ONLY
#ifdef NORMAL_USED
	normal_highp = (read_view_matrix * vec4(normal_highp, 0.0)).xyz;
#endif
#ifdef ANGE_TANGENT_FRAME_ACTIVE
	binormal_highp = (read_view_matrix * vec4(binormal_highp, 0.0)).xyz;
	tangent_highp = (read_view_matrix * vec4(tangent_highp, 0.0)).xyz;
#endif
#endif
#endif

	vertex_interp = vertex;

#ifndef ANGE_SHADOW_DEPTH_ONLY
#ifdef NORMAL_USED
	normal_interp = hvec3(normalize(normal_highp));
#endif

#ifdef ANGE_TANGENT_FRAME_ACTIVE
	tangent_interp = hvec3(normalize(tangent_highp));
	binormal_interp = hvec3(normalize(binormal_highp));
#endif
#endif

#if !defined(MODE_RENDER_DEPTH) && !defined(MODE_UNSHADED) && !defined(MODE_GBUFFER) && !defined(MODE_RSM) && defined(USE_VERTEX_LIGHTING)
	hvec3 normal = hvec3(normal_interp);
#ifdef USE_MULTIVIEW
	hvec3 view = projection_matrix[3][3] > 0.5 ? hvec3(0.0, 0.0, 1.0) : hvec3(-normalize(vertex_interp - eye_offset));
#else
	hvec3 view = projection_matrix[3][3] > 0.5 ? hvec3(0.0, 0.0, 1.0) : hvec3(-normalize(vertex_interp));
#endif

	hvec4 diffuse_light = hvec4(0.0);
	hvec4 specular_light = hvec4(0.0);

	uint omni_light_count = sc_omni_lights(8);
	uvec2 omni_light_indices = instances.data[instance_index].omni_lights;
	for (uint i = 0; i < omni_light_count; i++) {
		uint light_index = (i > 3) ? ((omni_light_indices.y >> ((i - 4) * 8)) & 0xFF) : ((omni_light_indices.x >> (i * 8)) & 0xFF);
		if (light_index == 0xFF) {
			break;
		}
		light_process_omni_vertex(light_index, vertex, view, normal, roughness, diffuse_light.rgb, specular_light.rgb);
	}

	uint spot_light_count = sc_spot_lights(8);
	uvec2 spot_light_indices = instances.data[instance_index].spot_lights;
	for (uint i = 0; i < spot_light_count; i++) {
		uint light_index = (i > 3) ? ((spot_light_indices.y >> ((i - 4) * 8)) & 0xFF) : ((spot_light_indices.x >> (i * 8)) & 0xFF);
		if (light_index == 0xFF) {
			break;
		}
		light_process_spot_vertex(light_index, vertex, view, normal, roughness, diffuse_light.rgb, specular_light.rgb);
	}

	uint directional_lights_count = sc_directional_lights(scene_directional_light_count);
	if (directional_lights_count > 0) {
		hvec3 directional_diffuse = hvec3(0.0);
		hvec3 directional_specular = hvec3(0.0);

		for (uint i = 0; i < directional_lights_count; i++) {
			if (!bool(directional_lights.data[i].mask & instances.data[instance_index].layer_mask)) {
				continue;
			}
			if (directional_lights.data[i].bake_mode == LIGHT_BAKE_STATIC && bool(instances.data[instance_index].flags & INSTANCE_FLAGS_USE_LIGHTMAP)) {
				continue;
			}
			if (i == 0) {
				light_compute_vertex(normal, hvec3(directional_lights.data[0].direction), view,
						hvec3(directional_lights.data[0].color * directional_lights.data[0].energy),
						true, roughness, directional_diffuse, directional_specular);
			} else {
				light_compute_vertex(normal, hvec3(directional_lights.data[i].direction), view,
						hvec3(directional_lights.data[i].color * directional_lights.data[i].energy),
						true, roughness, diffuse_light.rgb, specular_light.rgb);
			}
		}

		half diff_avg = dot(diffuse_light.rgb, hvec3(0.33333));
		half diff_dir_avg = dot(directional_diffuse, hvec3(0.33333));
		diffuse_light.a = (diff_avg > half(0.0)) ? (diff_dir_avg / (diff_avg + diff_dir_avg)) : half(1.0);
		diffuse_light.rgb += directional_diffuse;

		half spec_avg = dot(specular_light.rgb, hvec3(0.33333));
		half spec_dir_avg = dot(directional_specular, hvec3(0.33333));
		specular_light.a = (spec_avg > half(0.0)) ? (spec_dir_avg / (spec_avg + spec_dir_avg)) : half(1.0);
		specular_light.rgb += directional_specular;
	}

	diffuse_light_interp = hvec4(diffuse_light);
	specular_light_interp = hvec4(specular_light);
#endif

#ifdef MODE_RENDER_DEPTH
#ifdef MODE_DUAL_PARABOLOID
	vertex_interp.z *= dual_paraboloid_side;
	dp_clip = vertex_interp.z;
	vec3 vtx = vertex_interp;
	float distance = length(vtx);
	vtx = normalize(vtx);
	vtx.xy /= 1.0 - vtx.z;
	vtx.z = (distance / z_far);
	vtx.z = vtx.z * 2.0 - 1.0;
	vertex_interp = vtx;
#endif
#endif

#ifdef OVERRIDE_POSITION
	gl_Position = position;
#else
	gl_Position = projection_matrix * vec4(vertex_interp, 1.0);
#endif

#if defined(Z_CLIP_SCALE_USED) && !defined(SHADOW_PASS)
	gl_Position.z = mix(gl_Position.w, gl_Position.z, z_clip_scale);
#endif

#ifdef MODE_RENDER_DEPTH
	if (bool(scene_flags & SCENE_DATA_FLAGS_USE_PANCAKE_SHADOWS)) {
		if (gl_Position.z >= 0.9999) {
			gl_Position.z = 0.9999;
		}
	}
#endif
#ifdef MODE_RENDER_MATERIAL
	if (bool(scene_flags & SCENE_DATA_FLAGS_USE_UV2_MATERIAL)) {
		vec2 uv_dest_attrib;
		if (uv_scale != vec4(0.0)) {
			uv_dest_attrib = (uv2_attrib.xy - 0.5) * uv_scale.zw;
		} else {
			uv_dest_attrib = uv2_attrib.xy;
		}
		vec2 uv_offset = unpackHalf2x16(draw_call.uv_offset_or_receiver_slot);
		gl_Position.xy = (uv_dest_attrib + uv_offset) * 2.0 - 1.0;
		gl_Position.z = 0.00001;
		gl_Position.w = 1.0;
	}
#endif
#ifdef MODE_RENDER_MOTION_VECTORS
	screen_position_output = gl_Position;
#endif

#ifdef POINT_SIZE_USED
	if (sc_emulate_point_size) {
		vec2 point_coords[6] = vec2[](
				vec2(0, 1),
				vec2(0, 0),
				vec2(1, 1),
				vec2(0, 0),
				vec2(1, 0),
				vec2(1, 1));
		vec2 point_coord = point_coords[gl_VertexIndex % 6];
		gl_Position.xy += (point_coord * 2.0 - 1.0) * (point_size / scene_data.viewport_size) * gl_Position.w;
#ifdef POINT_COORD_USED
		point_coord_interp = point_coord;
#endif
	} else {
		gl_PointSize = point_size;
	}
#endif
}

void main() {
#if defined(MODE_RENDER_MOTION_VECTORS)
	vec3 prev_vertex;
#ifdef NORMAL_USED
	vec3 prev_normal;
#endif
#if defined(NORMAL_USED) || defined(TANGENT_USED)
	vec3 prev_tangent;
	vec3 prev_binormal;
#endif

	_unpack_vertex_attributes(
			previous_vertex_attrib,
			instances.data[draw_call.instance_index].compressed_aabb_position_pad.xyz,
			instances.data[draw_call.instance_index].compressed_aabb_size_pad.xyz,
#if defined(NORMAL_USED) || defined(TANGENT_USED)
			previous_normal_attrib,
#ifdef NORMAL_USED
			prev_normal,
#endif
			prev_tangent,
			prev_binormal,
#endif
			prev_vertex);

	vertex_shader(prev_vertex,
#ifdef NORMAL_USED
			prev_normal,
#endif
#if defined(NORMAL_USED) || defined(TANGENT_USED)
			prev_tangent,
			prev_binormal,
#endif
			draw_call.instance_index, draw_call.multimesh_motion_vectors_previous_offset, instances.data[draw_call.instance_index].prev_transform,
#ifdef USE_DOUBLE_PRECISION
			instances.data[draw_call.instance_index].prev_model_precision.xyz,
			scene_data_block.prev_data.inv_view_precision,
#endif
#ifdef MODE_DUAL_PARABOLOID
			scene_data_block.prev_data.dual_paraboloid_side,
			scene_data_block.prev_data.z_far,
#endif
#if defined(MODE_RENDER_DEPTH) || defined(MODE_RENDER_MATERIAL)
			scene_data_block.prev_data.flags,
#endif
#ifdef USE_MULTIVIEW
			scene_data_block.prev_data.projection_matrix_view[ViewIndex],
			scene_data_block.prev_data.inv_projection_matrix_view[ViewIndex],
			scene_data_block.prev_data.eye_offset[ViewIndex],
#else
			scene_data_block.prev_data.projection_matrix,
			scene_data_block.prev_data.inv_projection_matrix,
#endif
			scene_data_block.prev_data.view_matrix,
			scene_data_block.prev_data.inv_view_matrix,
			scene_data_block.prev_data.viewport_size,
			scene_data_block.prev_data.directional_light_count,
			prev_screen_position);
#else
	vec4 screen_position;
#endif

	vec3 vertex;
#ifdef NORMAL_USED
	vec3 normal;
#endif
#if defined(NORMAL_USED) || defined(TANGENT_USED)
	vec3 tangent;
	vec3 binormal;
#endif

	_unpack_vertex_attributes(
			vertex_angle_attrib,
			instances.data[draw_call.instance_index].compressed_aabb_position_pad.xyz,
			instances.data[draw_call.instance_index].compressed_aabb_size_pad.xyz,
#if defined(NORMAL_USED) || defined(TANGENT_USED)
			axis_tangent_attrib,
#ifdef NORMAL_USED
			normal,
#endif
			tangent,
			binormal,
#endif
			vertex);

	vertex_shader(vertex,
#ifdef NORMAL_USED
			normal,
#endif
#if defined(NORMAL_USED) || defined(TANGENT_USED)
			tangent,
			binormal,
#endif
			draw_call.instance_index, draw_call.multimesh_motion_vectors_current_offset, instances.data[draw_call.instance_index].transform,
#ifdef USE_DOUBLE_PRECISION
			instances.data[draw_call.instance_index].model_precision.xyz,
			scene_data_block.data.inv_view_precision,
#endif
#ifdef MODE_DUAL_PARABOLOID
			scene_data_block.data.dual_paraboloid_side,
			scene_data_block.data.z_far,
#endif
#if defined(MODE_RENDER_DEPTH) || defined(MODE_RENDER_MATERIAL)
			scene_data_block.data.flags,
#endif
#ifdef USE_MULTIVIEW
			scene_data_block.data.projection_matrix_view[ViewIndex],
			scene_data_block.data.inv_projection_matrix_view[ViewIndex],
			scene_data_block.data.eye_offset[ViewIndex],
#else
			scene_data_block.data.projection_matrix,
			scene_data_block.data.inv_projection_matrix,
#endif
			scene_data_block.data.view_matrix,
			scene_data_block.data.inv_view_matrix,
			scene_data_block.data.viewport_size,
			scene_data_block.data.directional_light_count,
			screen_position);
}

#[fragment]

#version 450

#VERSION_DEFINES

#define SHADER_IS_SRGB false
#define SHADER_SPACE_FAR 0.0

#ifdef SHADOW_PASS
#ifdef UBERSHADER
#define IN_SHADOW_PASS bool(scene_data_block.data.flags & SCENE_DATA_FLAGS_IN_SHADOW_PASS)
#else
#define IN_SHADOW_PASS sc_in_shadow_pass()
#endif
#else
#define IN_SHADOW_PASS false
#endif

#ifdef USE_MULTIVIEW
#define OUTPUT_IS_MULTIVIEW true
#else
#define OUTPUT_IS_MULTIVIEW false
#endif

#include "../half_inc.glsl"
#include "scene_ange_unified_inc.glsl"

#if defined(SHADOW_PASS) && !defined(MODE_DUAL_PARABOLOID) && !defined(MODE_RENDER_MATERIAL) && !defined(UBERSHADER) && !defined(ALPHA_SCISSOR_USED) && !defined(ALPHA_HASH_USED) && !defined(ALPHA_ANTIALIASING_EDGE_USED) && !defined(USE_OPAQUE_PREPASS) && !defined(FRAGMENT_DISCARD_USED) && !defined(FRAGMENT_DEPTH_USED)
#define ANGE_SHADOW_DEPTH_ONLY
#endif

#if defined(VIEW_USED) || defined(LIGHT_VERTEX_USED) || (!defined(MODE_RENDER_DEPTH) && !defined(MODE_GBUFFER) && !defined(MODE_RSM) && !defined(MODE_UNSHADED))
#define ANGE_FRAG_NEEDS_VIEW
#endif

#if defined(INV_VIEW_MATRIX_USED) || defined(ALPHA_HASH_USED) || defined(MODE_VOXEL_CAPTURE) || defined(MODE_RSM) || (!defined(MODE_RENDER_DEPTH) && !defined(MODE_GBUFFER) && !defined(MODE_UNSHADED))
#define ANGE_FRAG_NEEDS_INV_VIEW_MATRIX
#endif

#if defined(MODEL_MATRIX_USED) || defined(MODEL_NORMAL_MATRIX_USED) || defined(NODE_POSITION_VIEW_USED) || defined(ALPHA_HASH_USED)
#define ANGE_FRAG_NEEDS_MODEL_MATRIX
#endif

#if defined(VIEW_MATRIX_USED) || defined(NODE_POSITION_VIEW_USED) || (!defined(MODE_RENDER_DEPTH) && !defined(MODE_GBUFFER) && !defined(MODE_RSM) && !defined(MODE_UNSHADED))
#define ANGE_FRAG_NEEDS_VIEW_MATRIX
#endif

/* Varyings */

#ifndef ANGE_SHADOW_DEPTH_ONLY
layout(location = 0) in vec3 vertex_interp;

#ifdef NORMAL_USED
layout(location = 1) in vec3 normal_interp;
#endif

#if defined(COLOR_USED)
layout(location = 2) in vec4 color_interp;
#endif

#ifdef UV_USED
layout(location = 3) in vec2 uv_interp;
#endif

#if defined(UV2_USED) || defined(USE_LIGHTMAP)
layout(location = 4) in vec2 uv2_interp;
#endif

#ifdef ANGE_TANGENT_FRAME_ACTIVE
layout(location = 5) in vec3 tangent_interp;
layout(location = 6) in vec3 binormal_interp;
#endif
#endif // !ANGE_SHADOW_DEPTH_ONLY

#if !defined(MODE_RENDER_DEPTH) && !defined(MODE_UNSHADED) && !defined(MODE_GBUFFER) && !defined(MODE_RSM) && defined(USE_VERTEX_LIGHTING)
layout(location = 7) in vec4 diffuse_light_interp;
layout(location = 8) in vec4 specular_light_interp;
#endif

#ifdef MODE_DUAL_PARABOLOID
layout(location = 9) in float dp_clip;
#endif

#if defined(MODE_RENDER_MOTION_VECTORS)
layout(location = 12) in highp vec4 screen_position;
layout(location = 13) in highp vec4 prev_screen_position;
#endif

#if defined(USE_LIGHTMAP) && !defined(MODE_GBUFFER) && !defined(MODE_RSM)
float w0(float a) {
	return (1.0 / 6.0) * (a * (a * (-a + 3.0) - 3.0) + 1.0);
}
float w1(float a) {
	return (1.0 / 6.0) * (a * a * (3.0 * a - 6.0) + 4.0);
}
float w2(float a) {
	return (1.0 / 6.0) * (a * (a * (-3.0 * a + 3.0) + 3.0) + 1.0);
}
float w3(float a) {
	return (1.0 / 6.0) * (a * a * a);
}
float g0(float a) {
	return w0(a) + w1(a);
}
float g1(float a) {
	return w2(a) + w3(a);
}
float h0(float a) {
	return -1.0 + w1(a) / (w0(a) + w1(a));
}
float h1(float a) {
	return 1.0 + w3(a) / (w2(a) + w3(a));
}

vec4 textureArray_bicubic(texture2DArray tex, vec3 uv, vec2 texture_size) {
	vec2 texel_size = vec2(1.0) / texture_size;
	uv.xy = uv.xy * texture_size + vec2(0.5);
	vec2 iuv = floor(uv.xy);
	vec2 fuv = fract(uv.xy);
	float g0x = g0(fuv.x);
	float g1x = g1(fuv.x);
	float h0x = h0(fuv.x);
	float h1x = h1(fuv.x);
	float h0y = h0(fuv.y);
	float h1y = h1(fuv.y);
	vec2 p0 = (vec2(iuv.x + h0x, iuv.y + h0y) - vec2(0.5)) * texel_size;
	vec2 p1 = (vec2(iuv.x + h1x, iuv.y + h0y) - vec2(0.5)) * texel_size;
	vec2 p2 = (vec2(iuv.x + h0x, iuv.y + h1y) - vec2(0.5)) * texel_size;
	vec2 p3 = (vec2(iuv.x + h1x, iuv.y + h1y) - vec2(0.5)) * texel_size;
	return (g0(fuv.y) * (g0x * texture(sampler2DArray(tex, SAMPLER_LINEAR_CLAMP), vec3(p0, uv.z)) + g1x * texture(sampler2DArray(tex, SAMPLER_LINEAR_CLAMP), vec3(p1, uv.z)))) +
			(g1(fuv.y) * (g0x * texture(sampler2DArray(tex, SAMPLER_LINEAR_CLAMP), vec3(p2, uv.z)) + g1x * texture(sampler2DArray(tex, SAMPLER_LINEAR_CLAMP), vec3(p3, uv.z))));
}
#endif

#ifdef USE_MULTIVIEW
#extension GL_EXT_multiview : enable
#define ViewIndex gl_ViewIndex
vec3 multiview_uv(vec2 uv) {
	return vec3(uv, ViewIndex);
}
ivec3 multiview_uv(ivec2 uv) {
	return ivec3(uv, int(ViewIndex));
}
#else
#define ViewIndex 0
vec2 multiview_uv(vec2 uv) {
	return uv;
}
ivec2 multiview_uv(ivec2 uv) {
	return uv;
}
#endif

#if defined(POINT_SIZE_USED) && defined(POINT_COORD_USED)
layout(location = 14) in vec2 point_coord_interp;
#endif

#ifdef USE_MULTIVIEW
#define projection_matrix scene_data.projection_matrix_view[ViewIndex]
#define inv_projection_matrix scene_data.inv_projection_matrix_view[ViewIndex]
#else
#define projection_matrix scene_data.projection_matrix
#define inv_projection_matrix scene_data.inv_projection_matrix
#endif

#if defined(ENABLE_SSS) && defined(ENABLE_TRANSMITTANCE) && !defined(MODE_GBUFFER) && !defined(MODE_RSM)
#define LIGHT_TRANSMITTANCE_USED
#endif

#ifdef MATERIAL_UNIFORMS_USED
/* clang-format off */
layout(set = MATERIAL_UNIFORM_SET, binding = 0, std140) uniform MaterialUniforms {
#MATERIAL_UNIFORMS
} material;
/* clang-format on */
#endif

#GLOBALS

#define scene_data scene_data_block.data

/* Outputs by Pass Variant */
#ifdef MODE_RENDER_DEPTH

#ifdef MODE_RENDER_MATERIAL
layout(location = 0) out vec4 albedo_output_buffer;
layout(location = 1) out vec4 normal_output_buffer;
layout(location = 2) out vec4 orm_output_buffer;
layout(location = 3) out vec4 emission_output_buffer;
layout(location = 4) out float depth_output_buffer;
#endif

#elif defined(MODE_VOXEL_CAPTURE)
layout(location = 0) out float voxel_dummy;
#elif defined(MODE_RSM)

layout(location = 0) out vec4 rsm_flux_out;
layout(location = 1) out vec4 rsm_normal_out;

#elif defined(MODE_GBUFFER)

layout(location = 0) out vec4 frag_color;
layout(location = 1) out vec4 gbuf0_out;
layout(location = 2) out vec4 gbuf1_out;
layout(location = 3) out vec4 gbuf2_out;
layout(location = 4) out float gbuf_depth_out;

#else

layout(location = 0) out vec4 frag_color;
#ifdef WRITE_FOG_MASK
layout(location = 1) out float fog_eligibility;
#endif

#endif

#include "../scene_forward_aa_inc.glsl"

#if !defined(MODE_RENDER_DEPTH) && !defined(MODE_UNSHADED) && !defined(MODE_GBUFFER) && !defined(MODE_RSM)

#if !defined(SPECULAR_DISABLED) && !defined(SPECULAR_SCHLICK_GGX) && !defined(SPECULAR_TOON)
#define SPECULAR_SCHLICK_GGX
#endif

#include "../scene_forward_lights_inc.glsl"
#include "gi_sample_inc.glsl"
#include "local_reflection_inc.glsl"
#include "pvsc_sample_inc.glsl"

#endif

#if !defined(MODE_RENDER_DEPTH) && !defined(MODE_RSM)

#include "../environment/mobile_fog_transport_inc.glsl"

hvec4 fog_process(vec3 vertex) {
	vec3 fog_color = scene_data_block.data.fog_light_color;

	if (sc_use_fog_aerial_perspective()) {
		vec3 sky_fog_color = vec3(0.0);
		vec3 cube_view = scene_data_block.data.radiance_inverse_xform * vertex;
		float mip_level = mix(1.0 / MAX_ROUGHNESS_LOD, 1.0, 1.0 - (abs(vertex.z) - scene_data_block.data.z_near) / max(scene_data_block.data.z_far - scene_data_block.data.z_near, 1e-3));
#ifdef USE_RADIANCE_OCTMAP_ARRAY
		float roughness_lod, blend;
		blend = modf(mip_level * MAX_ROUGHNESS_LOD, roughness_lod);
		float cube_lod = vec3_to_oct_lod(dFdx(cube_view), dFdy(cube_view), scene_data_block.data.radiance_pixel_size);
		vec3 sky_sample_a = sample_sky_radiance(cube_view, roughness_lod, cube_lod).rgb;
		vec3 sky_sample_b = sample_sky_radiance(cube_view, min(roughness_lod + 1.0, MAX_ROUGHNESS_LOD), cube_lod).rgb;
		sky_fog_color = mix(sky_sample_a, sky_sample_b, blend);
#else
		float roughness_lod = mip_level * MAX_ROUGHNESS_LOD;
		sky_fog_color = sample_sky_radiance(cube_view, 0.0, roughness_lod).rgb;
#endif
		fog_color = mix(fog_color, sky_fog_color, scene_data_block.data.fog_aerial_perspective);
	}

	if (sc_use_fog_sun_scatter()) {
		vec3 view = normalize(vertex);
		uint directional_lights_count = sc_directional_lights(scene_data.directional_light_count);
		for (uint i = 0; i < directional_lights_count; i++) {
			vec3 light_color = directional_lights.data[i].color * directional_lights.data[i].energy;
			float light_amount = pow(max(dot(view, directional_lights.data[i].direction), 0.0), 8.0);
			fog_color += light_color * light_amount * scene_data_block.data.fog_sun_scatter;
		}
	}

	float fog_amount = 0.0;
	if (sc_use_depth_fog()) {
		float fog_z = smoothstep(scene_data_block.data.fog_depth_begin, scene_data_block.data.fog_depth_end, length(vertex));
		fog_amount = pow(fog_z, scene_data_block.data.fog_depth_curve) * scene_data_block.data.fog_density;
	} else {
		fog_amount = 1.0 - exp(min(0.0, -length(vertex) * scene_data_block.data.fog_density));
	}

	if (sc_use_fog_height_density()) {
		mat4 inv_view_matrix = transpose(mat4(scene_data_block.data.inv_view_matrix[0],
				scene_data_block.data.inv_view_matrix[1],
				scene_data_block.data.inv_view_matrix[2],
				vec4(0.0, 0.0, 0.0, 1.0)));
		float y = (inv_view_matrix * vec4(vertex, 1.0)).y;
		float y_dist = y - scene_data_block.data.fog_height;
		float vfog_amount = 1.0 - exp(min(0.0, y_dist * scene_data_block.data.fog_height_density));
		fog_amount = max(vfog_amount, fog_amount);
	}

	return hvec4(fog_color, fog_amount);
}

#endif

void main() {
#ifndef ANGE_SHADOW_DEPTH_ONLY
#ifdef UBERSHADER
	bool front_facing = gl_FrontFacing;
	if (uc_cull_mode() == POLYGON_CULL_BACK && !front_facing) {
		discard;
	} else if (uc_cull_mode() == POLYGON_CULL_FRONT && front_facing) {
		discard;
	}
#endif
#ifdef MODE_DUAL_PARABOLOID
	if (dp_clip > 0.0) {
		discard;
	}
#endif

	vec3 vertex = vertex_interp;
#ifdef USE_MULTIVIEW
	vec3 eye_offset = scene_data.eye_offset[ViewIndex].xyz;
#ifdef ANGE_FRAG_NEEDS_VIEW
#ifdef ANGE_UNIFIED_FORWARD_SPEC_FLAGS
	vec3 view_highp = (!sc_camera_perspective() && projection_matrix[3][3] > 0.5) ? vec3(0, 0, 1) : -normalize(vertex_interp - eye_offset);
#else
	vec3 view_highp = projection_matrix[3][3] > 0.5 ? vec3(0, 0, 1) : -normalize(vertex_interp - eye_offset);
#endif
#endif
#else
	vec3 eye_offset = vec3(0.0, 0.0, 0.0);
#ifdef ANGE_FRAG_NEEDS_VIEW
#ifdef ANGE_UNIFIED_FORWARD_SPEC_FLAGS
	vec3 view_highp = (!sc_camera_perspective() && projection_matrix[3][3] > 0.5) ? vec3(0, 0, 1) : -normalize(vertex_interp);
#else
	vec3 view_highp = projection_matrix[3][3] > 0.5 ? vec3(0, 0, 1) : -normalize(vertex_interp);
#endif
#endif
#endif
	vec3 albedo_highp = vec3(1.0);
	vec3 backlight_highp = vec3(0.0);
	vec4 transmittance_color_highp = vec4(0.0);
	float transmittance_depth_highp = 0.0;
	float transmittance_boost_highp = 0.0;
	float metallic_highp = 0.0;
	float specular_highp = 0.5;
	vec3 emission_highp = vec3(0.0);
	float roughness_highp = 1.0;
	float rim_highp = 0.0;
	float rim_tint_highp = 0.0;
	float clearcoat_highp = 0.0;
	float clearcoat_roughness_highp = 0.0;
	float anisotropy_highp = 0.0;
	vec2 anisotropy_flow_highp = vec2(1.0, 0.0);
#ifdef PREMUL_ALPHA_USED
	float premul_alpha_highp = 1.0;
#endif
	vec4 fog_highp = vec4(0.0);
#if defined(CUSTOM_RADIANCE_USED)
	vec4 custom_radiance_highp = vec4(0.0);
#endif
#if defined(CUSTOM_IRRADIANCE_USED)
	vec4 custom_irradiance_highp = vec4(0.0);
#endif

	float ao_highp = 1.0;
	float ao_light_affect_highp = 0.0;
	float alpha_highp = 1.0;

#ifdef ANGE_TANGENT_FRAME_ACTIVE
	vec3 binormal_highp = binormal_interp;
	vec3 tangent_highp = tangent_interp;
#else
	vec3 binormal_highp = vec3(0.0);
	vec3 tangent_highp = vec3(0.0);
#endif

#ifdef NORMAL_USED
	vec3 normal_highp = normal_interp;
#if defined(DO_SIDE_CHECK)
	// Cubemap face projections reverse raster winding relative to the main camera.
	if (gl_FrontFacing == bool(scene_data.flags & SCENE_DATA_FLAGS_IN_REFLECTION_PROBE)) {
		normal_highp = -normal_highp;
	}
#endif
#endif

#ifdef UV_USED
	vec2 uv = uv_interp;
#endif

#if defined(UV2_USED) || defined(USE_LIGHTMAP)
	vec2 uv2 = uv2_interp;
#endif

#if defined(COLOR_USED)
	vec4 color_highp = color_interp;
#endif

#if defined(NORMAL_MAP_USED)
	vec3 normal_map_highp = vec3(0.5);
#endif

#if defined(BENT_NORMAL_MAP_USED)
	hvec3 bent_normal_vector;
	vec3 bent_normal_map_highp = vec3(0.5);
#endif

	float normal_map_depth_highp = 1.0;
	vec2 screen_uv = gl_FragCoord.xy * scene_data.screen_pixel_size;
	float sss_strength_highp = 0.0;

#ifdef ALPHA_SCISSOR_USED
	float alpha_scissor_threshold_highp = 1.0;
#endif
#ifdef ALPHA_HASH_USED
	float alpha_hash_scale_highp = 1.0;
#endif
#ifdef ALPHA_ANTIALIASING_EDGE_USED
	float alpha_antialiasing_edge_highp = 0.0;
	vec2 alpha_texture_coordinate = vec2(0.0, 0.0);
#endif

#ifdef ANGE_FRAG_NEEDS_INV_VIEW_MATRIX
	mat4 inv_view_matrix = transpose(mat4(scene_data.inv_view_matrix[0],
			scene_data.inv_view_matrix[1],
			scene_data.inv_view_matrix[2],
			vec4(0.0, 0.0, 0.0, 1.0)));
#endif
#ifdef ANGE_FRAG_NEEDS_MODEL_MATRIX
	mat4 read_model_matrix = transpose(mat4(instances.data[draw_call.instance_index].transform[0],
			instances.data[draw_call.instance_index].transform[1],
			instances.data[draw_call.instance_index].transform[2],
			vec4(0.0, 0.0, 0.0, 1.0)));
#endif

#ifdef LIGHT_VERTEX_USED
	vec3 light_vertex = vertex;
#endif

#ifdef MODEL_NORMAL_MATRIX_USED
	mat3 model_normal_matrix;
	if (bool(instances.data[draw_call.instance_index].flags & INSTANCE_FLAGS_NON_UNIFORM_SCALE)) {
		model_normal_matrix = transpose(inverse(mat3(read_model_matrix)));
	} else {
		model_normal_matrix = mat3(read_model_matrix);
	}
#endif

#ifdef ANGE_FRAG_NEEDS_VIEW_MATRIX
	mat4 read_view_matrix = transpose(mat4(scene_data.view_matrix[0],
			scene_data.view_matrix[1],
			scene_data.view_matrix[2],
			vec4(0.0, 0.0, 0.0, 1.0)));
#endif
	vec2 read_viewport_size = scene_data.viewport_size;

#ifdef POINT_COORD_USED
#ifdef POINT_SIZE_USED
	vec2 point_coord = sc_emulate_point_size ? point_coord_interp : gl_PointCoord;
#else
	vec2 point_coord = vec2(0.5);
#endif
#endif

#if defined(MODE_VOXEL_CAPTURE)
	// Dominant-axis test is uniform across every 2x2 triangle quad, so reject non-dominant
	// projections before executing user fragment texture fetches / material shading.
	vec3 voxel_world_pos = (inv_view_matrix * vec4(vertex_interp, 1.0)).xyz;
	vec3 voxel_flat_raw = cross(dFdx(voxel_world_pos), dFdy(voxel_world_pos));
	float voxel_flat_len2 = dot(voxel_flat_raw, voxel_flat_raw);
	int voxel_dom_axis = voxel_axis(voxel_flat_raw);
	int voxel_view_axis = voxel_axis(inv_view_matrix[2].xyz);
	if (voxel_dom_axis != voxel_view_axis || voxel_flat_len2 <= 0.0) {
		voxel_dummy = 0.0;
		return;
	}
#endif

	{
#CODE : FRAGMENT
	}

#ifdef ANGE_FRAG_NEEDS_VIEW
	hvec3 view = hvec3(view_highp);
#endif
	hvec3 albedo = hvec3(albedo_highp);
	hvec3 backlight = hvec3(backlight_highp);
	hvec4 transmittance_color = hvec4(transmittance_color_highp);
	half transmittance_depth = half(transmittance_depth_highp);
	half transmittance_boost = half(transmittance_boost_highp);
	half metallic = half(metallic_highp);
	half specular = half(specular_highp);
	hvec3 emission = hvec3(emission_highp);
	half roughness = half(roughness_highp);
	half rim = half(rim_highp);
	half rim_tint = half(rim_tint_highp);
	half clearcoat = half(clearcoat_highp);
	half clearcoat_roughness = half(clearcoat_roughness_highp);
	half anisotropy = half(anisotropy_highp);
	hvec2 anisotropy_flow = hvec2(anisotropy_flow_highp);
	half ao = half(ao_highp);
	half ao_light_affect = half(ao_light_affect_highp);
	half alpha = half(alpha_highp);
	half normal_map_depth = half(normal_map_depth_highp);
	half sss_strength = half(sss_strength_highp);
#ifdef PREMUL_ALPHA_USED
	half premul_alpha = half(premul_alpha_highp);
#endif
	hvec4 fog = hvec4(fog_highp);
#if !defined(MODE_RENDER_DEPTH) && !defined(MODE_RSM)
	vec4 native_height_fog = vec4(0.0, 0.0, 0.0, 1.0);
	bool use_native_height_fog = false;
#endif
#ifdef CUSTOM_RADIANCE_USED
	hvec4 custom_radiance = hvec4(custom_radiance_highp);
#endif
#ifdef CUSTOM_IRRADIANCE_USED
	hvec4 custom_irradiance = hvec4(custom_irradiance_highp);
#endif
	hvec3 binormal = hvec3(binormal_highp);
	hvec3 tangent = hvec3(tangent_highp);
#ifdef NORMAL_USED
	hvec3 normal = hvec3(normal_highp);
#endif
#if defined(COLOR_USED)
	hvec4 color = hvec4(color_highp);
#endif
#if defined(NORMAL_MAP_USED)
	hvec3 normal_map = hvec3(normal_map_highp);
#endif
#if defined(BENT_NORMAL_MAP_USED)
	hvec3 bent_normal_map = hvec3(bent_normal_map_highp);
#endif
#ifdef ALPHA_SCISSOR_USED
	half alpha_scissor_threshold = half(alpha_scissor_threshold_highp);
#endif
#ifdef ALPHA_HASH_USED
	half alpha_hash_scale = half(alpha_hash_scale_highp);
#endif
#ifdef ALPHA_ANTIALIASING_EDGE_USED
	half alpha_antialiasing_edge = half(alpha_antialiasing_edge_highp);
#endif

#ifdef LIGHT_VERTEX_USED
	vertex = light_vertex;
#ifdef USE_MULTIVIEW
	view = projection_matrix[3][3] > 0.5 ? hvec3(0.0, 0.0, 1.0) : hvec3(-normalize(vertex - eye_offset));
#else
	view = projection_matrix[3][3] > 0.5 ? hvec3(0.0, 0.0, 1.0) : hvec3(-normalize(vertex));
#endif
#endif

#ifdef NORMAL_USED
#if defined(MODE_GBUFFER) && defined(NORMAL_MAP_USED)
	hvec3 raw_geo_normal = normal;
#elif defined(ANGE_UNIFIED_FORWARD_SPEC_FLAGS) && !defined(UBERSHADER) && !defined(NORMAL_MAP_USED) && defined(ANGE_SHADE_NORMALS_ACTIVE) && !defined(MODE_RENDER_DEPTH) && !defined(MODE_UNSHADED) && !defined(MODE_GBUFFER) && !defined(MODE_RSM)
	// Normalize once in FP32 and reuse normal_highp for world_n_fwd when inv_view_matrix is
	// orthonormal (guaranteed by sc_sky_capture_simple()), avoiding an FP16 roundtrip + second normalize.
	hvec3 geo_normal;
	if (sc_sky_capture_simple()) {
		normal_highp = normalize(normal_highp);
		geo_normal = hvec3(normal_highp);
	} else {
		geo_normal = normalize(normal);
	}
#else
	hvec3 geo_normal = normalize(normal);
#endif
#endif

#ifdef LIGHT_TRANSMITTANCE_USED
#ifdef SSS_MODE_SKIN
	transmittance_color.a = sss_strength;
#else
	transmittance_color.a *= sss_strength;
#endif
#endif

#ifndef USE_SHADOW_TO_OPACITY
#ifdef ALPHA_SCISSOR_USED
#ifdef MODE_RENDER_MATERIAL
	alpha = (alpha < alpha_scissor_threshold) ? half(0.0) : half(1.0);
#else
	if (alpha < alpha_scissor_threshold) {
		discard;
	}
#endif
#endif

#ifdef ALPHA_HASH_USED
	vec3 object_pos = (inverse(read_model_matrix) * inv_view_matrix * vec4(vertex, 1.0)).xyz;
#ifdef MODE_RENDER_MATERIAL
	alpha = (alpha < compute_alpha_hash_threshold(object_pos, float(alpha_hash_scale))) ? half(0.0) : half(1.0);
#else
	if (alpha < compute_alpha_hash_threshold(object_pos, float(alpha_hash_scale))) {
		discard;
	}
#endif
#endif

#if (defined(ALPHA_SCISSOR_USED) || defined(ALPHA_HASH_USED)) && !defined(ALPHA_ANTIALIASING_EDGE_USED) && !defined(MODE_RENDER_MATERIAL)
	alpha = half(1.0);
#endif

#ifdef ALPHA_ANTIALIASING_EDGE_USED
#ifdef ALPHA_SCISSOR_USED
	alpha_antialiasing_edge = clamp(alpha_scissor_threshold + alpha_antialiasing_edge, half(0.0), half(1.0));
#endif
	alpha = compute_alpha_antialiasing_edge(alpha, alpha_texture_coordinate, alpha_antialiasing_edge);
#if defined(MODE_GBUFFER) || defined(MODE_RSM)
	// Mip-preserved crisp cutout contour supersampled by Halton-8 TAAU jitter in Subpass 0!
	if (alpha < half(0.5)) {
		discard;
	}
	alpha = half(1.0);
#endif
#endif

#ifdef MODE_RENDER_DEPTH
#if defined(USE_OPAQUE_PREPASS) || defined(ALPHA_ANTIALIASING_EDGE_USED)
	if (alpha < half(scene_data.opaque_prepass_threshold)) {
		discard;
	}
#endif
#endif
#endif // !USE_SHADOW_TO_OPACITY

#ifdef ANGE_SHADE_NORMALS_ACTIVE
#if defined(NORMAL_MAP_USED)
	normal_map.xy = normal_map.xy * half(2.0) - half(1.0);
	normal_map.z = sqrt(max(half(0.0), half(1.0) - dot(normal_map.xy, normal_map.xy)));
	normal = normalize(mix(normal, tangent * normal_map.x + binormal * normal_map.y + normal * normal_map.z, normal_map_depth));
#elif defined(NORMAL_USED)
	normal = geo_normal;
#endif

#ifdef BENT_NORMAL_MAP_USED
	bent_normal_map.xy = bent_normal_map.xy * half(2.0) - half(1.0);
	bent_normal_map.z = sqrt(max(half(0.0), half(1.0) - dot(bent_normal_map.xy, bent_normal_map.xy)));
	bent_normal_vector = normalize(tangent * bent_normal_map.x + binormal * bent_normal_map.y + normal * bent_normal_map.z);
#endif

#ifdef LIGHT_ANISOTROPY_USED
	if (anisotropy > half(0.01)) {
		hmat3 rot = hmat3(tangent, binormal, normal);
		tangent = normalize(rot * hvec3(anisotropy_flow.x, anisotropy_flow.y, 0.0));
		binormal = normalize(rot * hvec3(-anisotropy_flow.y, anisotropy_flow.x, 0.0));
	}
#endif
#endif // ANGE_SHADE_NORMALS_ACTIVE

#if defined(MODE_VOXEL_CAPTURE)
	vec3 world_pos = voxel_world_pos;
	vec3 n = normalize(mat3(inv_view_matrix) * vec3(normal_interp));
	vec3 flat_n = voxel_flat_raw * inversesqrt(voxel_flat_len2);
	int axis = voxel_dom_axis;
	{
		n = dot(n, flat_n) < 0.0 ? -flat_n : flat_n;
		vec3 point = (world_pos - voxel_params.origin_scale.xyz) * voxel_params.origin_scale.w;
		// Put a surface on a cell boundary on the solid side of that boundary.
		ivec3 cell = ivec3(floor(point - n * 0.02));
		if (inside_voxels(cell)) {
			int f = 2 * axis + int(n[axis] < 0.0);
			vec3 diffuse = vec3(albedo) * (1.0 - float(metallic));
			vec3 source = vec3(emission);
#ifdef MODE_UNSHADED
			source = vec3(albedo) / max(voxel_params.sun_power.w, 1e-6);
			diffuse = vec3(0);
#endif
			vec3 a = sqrt(clamp(diffuse, 0.0, 1.0));
			uvec3 rgb = uvec3(round(a * vec3(31, 63, 31)));
			int idx = voxel_index(cell);
			int slot = idx * 6 + f;
			// Encode both words with the same depth key. Coplanar fragments reduce
			// identically regardless of raster order. Sample the plane at cell center.
			vec3 offset = vec3(cell) + 0.5 - point;
			offset[axis] = 0.0;
			float plane = clamp(point[axis] - float(cell[axis]) - dot(n, offset) / n[axis], 0.0, 1.0);
			float outward_depth = (f & 1) == 0 ? plane : 1.0 - plane;
			uint depth = uint(round(255.0 * outward_depth));
			vec2 slope = vec2(n[(axis + 1) % 3], n[(axis + 2) % 3]) / abs(n[axis]);
			uvec2 slopes = uvec2(round(clamp(slope, -1.0, 1.0) * 7.0) + 7.0);
			uint material = rgb.r | (rgb.g << 5u) | (rgb.b << 11u) | (slopes.x << 16u) | (slopes.y << 20u);
			uint flux = packUnorm4x8(vec4(sqrt(clamp(source / 16.0, 0.0, 1.0)), 0.0));
			// Bits 24..29 mark surfaces whose view-dependent radiance
			// must not be fed back into another specular reflection.
			bool glossy_source = float(roughness) < 0.55 || float(metallic) > 0.05;
#ifdef LIGHT_CLEARCOAT_USED
			glossy_source = glossy_source || clearcoat > half(0.01);
#endif
			int brick = voxel_brick_index(cell);
			uint bbit = 1u << (brick & 31);
			if ((atomicOr(voxels.words[VOXEL_BRICKS + (brick >> 5)], bbit) & bbit) == 0u) {
				uvec3 bc = uvec3(cell >> 2);
				atomicMax(voxels.words[VOXEL_BRICK_AABB + 0], 16u - bc.x);
				atomicMax(voxels.words[VOXEL_BRICK_AABB + 1], 8u - bc.y);
				atomicMax(voxels.words[VOXEL_BRICK_AABB + 2], 16u - bc.z);
				atomicMax(voxels.words[VOXEL_BRICK_AABB + 3], bc.x + 1u);
				atomicMax(voxels.words[VOXEL_BRICK_AABB + 4], bc.y + 1u);
				atomicMax(voxels.words[VOXEL_BRICK_AABB + 5], bc.z + 1u);
			}
			uint face_bit = 1u << f;
			atomicOr(voxels.words[idx], voxel_quadrant_bit(f, point - vec3(cell)) | (glossy_source ? face_bit << 24u : 0u));
			atomicOr(voxels.words[VOXEL_PAYLOAD + slot], instances.data[draw_call.instance_index].layer_mask);
			atomicMax(voxels.words[VOXEL_SURFACES_X + slot], (depth << 24u) | material);
			atomicMax(voxels.words[VOXEL_SURFACES_Y + slot], (depth << 24u) | flux);
		}
	}
	voxel_dummy = 0.0;
	return;
#elif defined(MODE_RSM)
	// Fast 128x128 Directional RSM Flux + World Normal capture for Real-Time Hybrid GI:
	vec3 world_rsm_n = vec3(0.0, 1.0, 0.0);
#ifdef NORMAL_USED
	world_rsm_n = normalize(mat3(inv_view_matrix) * vec3(normal));
#endif
	rsm_flux_out = vec4(clamp(vec3(albedo), vec3(0.0), vec3(1.0)), 1.0);
	rsm_normal_out = vec4(world_rsm_n * 0.5 + 0.5, 1.0);
	return;
#endif

#if defined(MODE_GBUFFER)
	// Subpass 0: Apply Decals + Geometric Specular AA + Pack 96-bit On-Chip G-Buffer!
	uint decal_count_gb = sc_decals(8);
	if (decal_count_gb > 0u) {
		vec3 vertex_ddx_gb = dFdx(vertex);
		vec3 vertex_ddy_gb = dFdy(vertex);
#if defined(NORMAL_USED) && defined(NORMAL_MAP_USED)
		hvec3 geo_normal = normalize(raw_geo_normal);
#endif
		uvec2 decal_indices_gb = instances.data[draw_call.instance_index].decals;
		for (uint i = 0; i < decal_count_gb; i++) {
			uint decal_index = (i > 3) ? ((decal_indices_gb.y >> ((i - 4) * 8)) & 0xFF) : ((decal_indices_gb.x >> (i * 8)) & 0xFF);
			if (decal_index == 0xFF) {
				break;
			}
			vec3 uv_local = (decals.data[decal_index].xform * vec4(vertex, 1.0)).xyz;
			if (any(lessThan(uv_local, vec3(0.0, -1.0, 0.0))) || any(greaterThan(uv_local, vec3(1.0)))) {
				continue;
			}
			float fade = pow(1.0 - abs(uv_local.y), uv_local.y > 0.0 ? decals.data[decal_index].upper_fade : decals.data[decal_index].lower_fade);
			if (decals.data[decal_index].normal_fade > 0.0) {
				fade *= smoothstep(decals.data[decal_index].normal_fade, 1.0, dot(vec3(geo_normal), decals.data[decal_index].normal) * 0.5 + 0.5);
			}
			vec2 ddx = (decals.data[decal_index].xform * vec4(vertex_ddx_gb, 0.0)).xz;
			vec2 ddy = (decals.data[decal_index].xform * vec4(vertex_ddy_gb, 0.0)).xz;
			if (decals.data[decal_index].albedo_rect != vec4(0.0)) {
				vec4 decal_albedo = sc_decal_use_mipmaps()
						? textureGrad(sampler2D(decal_atlas_srgb, decal_sampler), uv_local.xz * decals.data[decal_index].albedo_rect.zw + decals.data[decal_index].albedo_rect.xy, ddx * decals.data[decal_index].albedo_rect.zw, ddy * decals.data[decal_index].albedo_rect.zw)
						: textureLod(sampler2D(decal_atlas_srgb, decal_sampler), uv_local.xz * decals.data[decal_index].albedo_rect.zw + decals.data[decal_index].albedo_rect.xy, 0.0);
				decal_albedo *= decals.data[decal_index].modulate;
				decal_albedo.a *= fade;
				albedo = hvec3(mix(vec3(albedo), decal_albedo.rgb, decal_albedo.a * decals.data[decal_index].albedo_mix));
				if (decals.data[decal_index].normal_rect != vec4(0.0)) {
					vec3 dn = (sc_decal_use_mipmaps()
									? textureGrad(sampler2D(decal_atlas, decal_sampler), uv_local.xz * decals.data[decal_index].normal_rect.zw + decals.data[decal_index].normal_rect.xy, ddx * decals.data[decal_index].normal_rect.zw, ddy * decals.data[decal_index].normal_rect.zw)
									: textureLod(sampler2D(decal_atlas, decal_sampler), uv_local.xz * decals.data[decal_index].normal_rect.zw + decals.data[decal_index].normal_rect.xy, 0.0))
									  .xyz;
					dn.xy = dn.xy * vec2(2.0, -2.0) - vec2(1.0, -1.0);
					dn.z = sqrt(max(0.0, 1.0 - dot(dn.xy, dn.xy)));
					dn = (decals.data[decal_index].normal_xform * dn.xzy).xyz;
					normal = hvec3(normalize(mix(vec3(normal), dn, decal_albedo.a)));
				}
				if (decals.data[decal_index].orm_rect != vec4(0.0)) {
					vec3 dorm = (sc_decal_use_mipmaps()
									? textureGrad(sampler2D(decal_atlas, decal_sampler), uv_local.xz * decals.data[decal_index].orm_rect.zw + decals.data[decal_index].orm_rect.xy, ddx * decals.data[decal_index].orm_rect.zw, ddy * decals.data[decal_index].orm_rect.zw)
									: textureLod(sampler2D(decal_atlas, decal_sampler), uv_local.xz * decals.data[decal_index].orm_rect.zw + decals.data[decal_index].orm_rect.xy, 0.0))
										.xyz;
					ao = half(mix(float(ao), dorm.r, decal_albedo.a));
					roughness = half(mix(float(roughness), dorm.g, decal_albedo.a));
					metallic = half(mix(float(metallic), dorm.b, decal_albedo.a));
				}
			}
			if (decals.data[decal_index].emission_rect != vec4(0.0)) {
				vec3 dem = (sc_decal_use_mipmaps()
								? textureGrad(sampler2D(decal_atlas_srgb, decal_sampler), uv_local.xz * decals.data[decal_index].emission_rect.zw + decals.data[decal_index].emission_rect.xy, ddx * decals.data[decal_index].emission_rect.zw, ddy * decals.data[decal_index].emission_rect.zw)
								: textureLod(sampler2D(decal_atlas_srgb, decal_sampler), uv_local.xz * decals.data[decal_index].emission_rect.zw + decals.data[decal_index].emission_rect.xy, 0.0))
								   .xyz;
				emission += hvec3(dem * decals.data[decal_index].emission_energy * fade);
			}
		}
	}

#if defined(NORMAL_USED) && !defined(MODE_RENDER_DEPTH)
	if (sc_scene_roughness_limiter_enabled()) {
		vec3 dn = vec3(normal);
		vec3 dndu = dFdx(dn), dndv = dFdy(dn);
		half roughness2 = roughness * roughness;
		half variance = half(scene_data.roughness_limiter_amount) * half(dot(dndu, dndu) + dot(dndv, dndv));
		half kernelRoughness2 = min(half(2.0) * variance, half(scene_data.roughness_limiter_limit));
		roughness = sqrt(min(half(1.0), roughness2 + kernelRoughness2));
	}
#endif

#if defined(DEFER_GBUFFER_FOG) && !defined(FOG_DISABLED)
#define FOG_DISABLED
#endif
	// The upper three bits select a full receiver layer mask for tile lighting.
	uint gbuf_flags = ANGE_GBUF_FLAG_VALID | (draw_call.uv_offset_or_receiver_slot << 5u);
#ifdef SHADOWS_DISABLED
	gbuf_flags |= ANGE_GBUF_FLAG_SHADOWS_DISABLED;
#endif
#ifdef AMBIENT_LIGHT_DISABLED
	gbuf_flags |= ANGE_GBUF_FLAG_AMBIENT_DISABLED;
#endif
#ifdef FOG_DISABLED
	gbuf_flags |= ANGE_GBUF_FLAG_FOG_DISABLED;
#endif
#ifdef SPECULAR_OCCLUSION_DISABLED
	gbuf_flags |= ANGE_GBUF_FLAG_SPECULAR_OCCLUSION_DISABLED;
#endif

#ifdef MODE_UNSHADED
	vec3 unshaded_rgb = vec3(albedo);
#ifndef FOG_DISABLED
	if (scene_data.height_fog.options.z > 0.0) {
		use_native_height_fog = true;
		native_height_fog = native_height_fog_process(vertex);
	} else if (!sc_disable_fog() && bool(scene_data.flags & SCENE_DATA_FLAGS_USE_FOG)) {
		fog = fog_process(vertex);
	}
	if (native_ap_enabled()) {
		vec4 ap = native_ap_process(vertex);
		if (!use_native_height_fog) {
			native_height_fog = vec4(vec3(fog.rgb) * float(fog.a) / max(scene_data.emissive_exposure_normalization, 1e-8), 1.0 - float(fog.a));
		}
		native_height_fog = vec4(native_height_fog.rgb + native_height_fog.a * ap.rgb, native_height_fog.a * clamp(ap.a, 0.0, 1.0));
		if (scene_data.aerial_perspective.z > 0.0) {
			native_height_fog = ap;
		}
		use_native_height_fog = true;
	}
	if (use_native_height_fog) {
		unshaded_rgb = unshaded_rgb * native_height_fog.a + native_height_fog.rgb * scene_data.emissive_exposure_normalization;
	} else {
		unshaded_rgb = mix(unshaded_rgb, vec3(fog.rgb), float(fog.a));
	}
#endif
	frag_color = vec4(unshaded_rgb / float(sc_luminance_multiplier()), float(alpha));
	gbuf0_out = vec4(0.0);
	gbuf1_out = vec4(0.5, 0.5, 0.0, 0.0);
	gbuf2_out = vec4(0.0); // Unshaded color is already complete.
	gbuf_depth_out = gl_FragCoord.z;
	return;
#else
	// Shaded surface: SceneColor stores exposed EMISSION (attenuated by fog transmittance if any),
	// so Subpass 1 additive lighting + fog inscatter sums to exact (EMISSION + L_lit) * T_fog + L_fog!
	vec3 exposed_em = vec3(emission) * scene_data.emissive_exposure_normalization;
#ifndef FOG_DISABLED
#ifdef EMISSION_USED
	const bool may_have_emission = true;
#else
	bool may_have_emission = decal_count_gb > 0u;
#endif
	if (may_have_emission && dot(exposed_em, exposed_em) > 1e-8) {
		float fog_T = 1.0;
		if (scene_data.height_fog.options.z > 0.0) {
			fog_T = native_height_fog_transmittance(vertex);
		} else if (!sc_disable_fog() && bool(scene_data.flags & SCENE_DATA_FLAGS_USE_FOG)) {
			fog_T = 1.0 - float(fog_process(vertex).a);
		}
		if (native_ap_enabled()) {
			fog_T *= clamp(native_ap_process(vertex).a, 0.0, 1.0);
		}
		float air_dbg = scene_data.aerial_perspective.z > 0.0 ? scene_data.aerial_perspective.z : scene_data.height_fog.options.y;
		if (air_dbg > 0.5) {
			fog_T = 0.0;
		}
		exposed_em *= fog_T;
	}
#endif
	frag_color = vec4(clamp(exposed_em / float(sc_luminance_multiplier()), vec3(0.0), vec3(65000.0)), float(alpha));

	vec3 view_n_pack = vec3(0.0, 0.0, 1.0);
#ifdef NORMAL_USED
	view_n_pack = vec3(normal);
#endif
	vec2 oct_n = ange_oct_pack_normal(view_n_pack);

	uint shading_model = ANGE_SHADING_STANDARD_PBR;
	float g1_b = clamp(float(metallic), 0.0, 1.0);
	float g2_g = clamp(float(specular), 0.0, 1.0);
	float g2_b = clamp(float(ao_light_affect), 0.0, 1.0);

#if defined(LIGHT_BACKLIGHT_USED)
	shading_model = ANGE_SHADING_TWO_SIDED_FOLIAGE;
	g1_b = clamp(max(max(float(backlight.r), float(backlight.g)), float(backlight.b)), 0.0, 1.0);
	g2_g = clamp(float(ao_light_affect), 0.0, 1.0);
	g2_b = clamp(float(specular), 0.0, 1.0);
#elif defined(LIGHT_CLEARCOAT_USED)
	shading_model = ANGE_SHADING_CLEARCOAT;
	// The 10-bit lane carries the two coat parameters. Preserve 8-bit base metallic.
	uint coat = uint(round(clamp(float(clearcoat), 0.0, 1.0) * 31.0));
	uint coat_roughness = uint(round(clamp(float(clearcoat_roughness), 0.0, 1.0) * 31.0));
	g1_b = float(coat | (coat_roughness << 5u)) / 1023.0;
	g2_g = clamp(float(metallic), 0.0, 1.0);
	// Keep the dielectric default (0.5) exactly representable.
	float s = clamp(float(specular), 0.0, 1.0);
	uint spec = uint(round(s <= 0.5 ? s * 16.0 : 8.0 + (s - 0.5) * 14.0));
	uint ao_affect = uint(round(clamp(float(ao_light_affect), 0.0, 1.0) * 15.0));
	g2_b = float(spec | (ao_affect << 4u)) / 255.0;
#elif defined(LIGHT_RIM_USED) || defined(ENABLE_SSS) || defined(SSS_MODE_SKIN)
	shading_model = ANGE_SHADING_CHARACTER;
	g1_b = clamp(float(metallic), 0.0, 1.0);
	g2_g = clamp(float(rim), 0.0, 1.0);
	g2_b = clamp(max(float(sss_strength), float(rim_tint)), 0.0, 1.0);
#endif

	gbuf0_out = vec4(clamp(vec3(albedo), vec3(0.0), vec3(1.0)), clamp(float(roughness), 0.0, 1.0));
	gbuf1_out = vec4(oct_n.x, oct_n.y, g1_b, float(shading_model) / 3.0);
	gbuf2_out = vec4(clamp(float(ao), 0.0, 1.0), g2_g, g2_b, float(gbuf_flags) / 255.0);
	gbuf_depth_out = gl_FragCoord.z;
	return;
#endif
#endif // MODE_GBUFFER

#if !defined(MODE_GBUFFER) && !defined(MODE_RSM)
	/////////////////////// FORWARD / DEPTH / ESCAPE-HATCH PATH /////////////////////

#ifndef MODE_RENDER_DEPTH
#if defined(USE_SHADOW_TO_OPACITY) && !defined(FOG_DISABLED) && (!defined(WRITE_FOG_MASK) || defined(MATERIAL_INLINE_FOG))
#ifndef CUSTOM_FOG_USED
	if (!sc_skip_native_height_fog() && scene_data.height_fog.options.z > 0.0) {
		use_native_height_fog = true;
		native_height_fog = native_height_fog_process(vertex);
	} else if (!sc_disable_fog() && bool(scene_data.flags & SCENE_DATA_FLAGS_USE_FOG)) {
		fog = fog_process(vertex);
	}
#endif
	if (!sc_skip_native_ap() && native_ap_enabled()) {
		vec4 ap = native_ap_process(vertex);
		if (!use_native_height_fog) {
			native_height_fog = vec4(vec3(fog.rgb) * float(fog.a) / max(scene_data.emissive_exposure_normalization, 1e-8), 1.0 - float(fog.a));
		}
		native_height_fog = vec4(native_height_fog.rgb + native_height_fog.a * ap.rgb, native_height_fog.a * clamp(ap.a, 0.0, 1.0));
#ifdef ANGE_UNIFIED_FORWARD_SPEC_FLAGS
		if (!sc_no_fog_debug() && scene_data.aerial_perspective.z > 0.0) {
#else
		if (scene_data.aerial_perspective.z > 0.0) {
#endif
			native_height_fog = ap;
		}
		use_native_height_fog = true;
	}
#endif

	uint decal_count = sc_decals(8);
#ifdef ANGE_UNIFIED_FORWARD_SPEC_FLAGS
	vec3 vertex_ddx = vec3(0.0);
	vec3 vertex_ddy = vec3(0.0);
#ifndef USE_VERTEX_LIGHTING
	if (decal_count > 0u || sc_omni_lights(8) > 0u || sc_spot_lights(8) > 0u || sc_area_lights(8) > 0u) {
#else
	if (decal_count > 0u) {
#endif
		vertex_ddx = dFdx(vertex);
		vertex_ddy = dFdy(vertex);
	}
#else
	vec3 vertex_ddx = dFdx(vertex);
	vec3 vertex_ddy = dFdy(vertex);
#endif

	if (decal_count > 0u) {
		uvec2 decal_indices = instances.data[draw_call.instance_index].decals;
		for (uint i = 0; i < decal_count; i++) {
			uint decal_index = (i > 3) ? ((decal_indices.y >> ((i - 4) * 8)) & 0xFF) : ((decal_indices.x >> (i * 8)) & 0xFF);
			if (decal_index == 0xFF) {
				break;
			}
			vec3 uv_local = (decals.data[decal_index].xform * vec4(vertex, 1.0)).xyz;
			if (any(lessThan(uv_local, vec3(0.0, -1.0, 0.0))) || any(greaterThan(uv_local, vec3(1.0)))) {
				continue;
			}
			float fade = pow(1.0 - abs(uv_local.y), uv_local.y > 0.0 ? decals.data[decal_index].upper_fade : decals.data[decal_index].lower_fade);
			if (decals.data[decal_index].normal_fade > 0.0) {
				fade *= smoothstep(decals.data[decal_index].normal_fade, 1.0, dot(vec3(geo_normal), decals.data[decal_index].normal) * 0.5 + 0.5);
			}
			vec2 ddx = (decals.data[decal_index].xform * vec4(vertex_ddx, 0.0)).xz;
			vec2 ddy = (decals.data[decal_index].xform * vec4(vertex_ddy, 0.0)).xz;
			if (decals.data[decal_index].albedo_rect != vec4(0.0)) {
				vec4 decal_albedo = sc_decal_use_mipmaps()
						? textureGrad(sampler2D(decal_atlas_srgb, decal_sampler), uv_local.xz * decals.data[decal_index].albedo_rect.zw + decals.data[decal_index].albedo_rect.xy, ddx * decals.data[decal_index].albedo_rect.zw, ddy * decals.data[decal_index].albedo_rect.zw)
						: textureLod(sampler2D(decal_atlas_srgb, decal_sampler), uv_local.xz * decals.data[decal_index].albedo_rect.zw + decals.data[decal_index].albedo_rect.xy, 0.0);
				decal_albedo *= decals.data[decal_index].modulate;
				decal_albedo.a *= fade;
				albedo = hvec3(mix(vec3(albedo), decal_albedo.rgb, decal_albedo.a * decals.data[decal_index].albedo_mix));
			}
			if (decals.data[decal_index].emission_rect != vec4(0.0)) {
				vec3 dem = (sc_decal_use_mipmaps()
								? textureGrad(sampler2D(decal_atlas_srgb, decal_sampler), uv_local.xz * decals.data[decal_index].emission_rect.zw + decals.data[decal_index].emission_rect.xy, ddx * decals.data[decal_index].emission_rect.zw, ddy * decals.data[decal_index].emission_rect.zw)
								: textureLod(sampler2D(decal_atlas_srgb, decal_sampler), uv_local.xz * decals.data[decal_index].emission_rect.zw + decals.data[decal_index].emission_rect.xy, 0.0))
								   .xyz;
				emission += hvec3(dem * decals.data[decal_index].emission_energy * fade);
			}
		}
	}
#endif

#if defined(NORMAL_USED) && !defined(MODE_RENDER_DEPTH)
	if (sc_scene_roughness_limiter_enabled()) {
		vec3 dn = vec3(normal);
		vec3 dndu = dFdx(dn), dndv = dFdy(dn);
		half roughness2 = roughness * roughness;
		half variance = half(scene_data.roughness_limiter_amount) * half(dot(dndu, dndu) + dot(dndv, dndv));
		half kernelRoughness2 = min(half(2.0) * variance, half(scene_data.roughness_limiter_limit));
		roughness = sqrt(min(half(1.0), roughness2 + kernelRoughness2));
	}
#endif

	hvec3 indirect_specular_light = hvec3(0.0);
	hvec3 direct_specular_light = hvec3(0.0);
	hvec3 diffuse_light = hvec3(0.0);
	hvec3 ambient_light = hvec3(0.0);

#ifndef MODE_UNSHADED
	emission *= half(scene_data.emissive_exposure_normalization);
#endif

#if !defined(MODE_RENDER_DEPTH) && !defined(MODE_UNSHADED)
	// Read scene_data.inv_view_matrix rows directly from constant RAM so the local
	// transposed mat4 inv_view_matrix does not stay live across #CODE : FRAGMENT.
	vec3 world_pos_fwd = vec3(
			dot(scene_data.inv_view_matrix[0], vec4(vertex, 1.0)),
			dot(scene_data.inv_view_matrix[1], vec4(vertex, 1.0)),
			dot(scene_data.inv_view_matrix[2], vec4(vertex, 1.0)));
#if defined(ANGE_UNIFIED_FORWARD_SPEC_FLAGS) && !defined(UBERSHADER)
	vec3 world_n_fwd;
	if (sc_sky_capture_simple()) {
#if defined(NORMAL_USED) && !defined(NORMAL_MAP_USED) && defined(ANGE_SHADE_NORMALS_ACTIVE) && !defined(MODE_GBUFFER) && !defined(MODE_RSM)
		world_n_fwd = vec3(
				dot(scene_data.inv_view_matrix[0].xyz, normal_highp),
				dot(scene_data.inv_view_matrix[1].xyz, normal_highp),
				dot(scene_data.inv_view_matrix[2].xyz, normal_highp));
#else
		// Restore FP32 unit length from normalized FP16 normal (1-step NR, |len-1| < 6e-6).
		vec3 n32 = vec3(normal);
		n32 *= fma(-0.5, dot(n32, n32), 1.5);
		world_n_fwd = vec3(
				dot(scene_data.inv_view_matrix[0].xyz, n32),
				dot(scene_data.inv_view_matrix[1].xyz, n32),
				dot(scene_data.inv_view_matrix[2].xyz, n32));
#endif
	} else {
		world_n_fwd = normalize(vec3(
				dot(scene_data.inv_view_matrix[0].xyz, vec3(normal)),
				dot(scene_data.inv_view_matrix[1].xyz, vec3(normal)),
				dot(scene_data.inv_view_matrix[2].xyz, vec3(normal))));
	}
#else
	vec3 world_n_fwd = normalize(vec3(
			dot(scene_data.inv_view_matrix[0].xyz, vec3(normal)),
			dot(scene_data.inv_view_matrix[1].xyz, vec3(normal)),
			dot(scene_data.inv_view_matrix[2].xyz, vec3(normal))));
#endif
	vec4 rough_surface = vec4(0.0);
	half material_ao_fwd = ao;
	float capsule_ao_fwd = sc_has_capsule_ao() ? ange_eval_capsule_ambient_ao(world_pos_fwd, world_n_fwd) : 1.0;

#ifndef AMBIENT_LIGHT_DISABLED
#ifdef BENT_NORMAL_MAP_USED
	hvec3 indirect_normal = bent_normal_vector;
#else
	hvec3 indirect_normal = normal;
#endif

	if (!sc_scene_use_reflection_cubemap()) {
		indirect_specular_light = hvec3(ange_unified.flat_reflection.rgb);
#if defined(CUSTOM_RADIANCE_USED)
		indirect_specular_light = mix(indirect_specular_light, custom_radiance.rgb, custom_radiance.a);
#endif
	}

#ifndef USE_LIGHTMAP
#ifdef ANGE_FORWARD_WORLD_REFLECTIONS
	{
#else
	if (sc_main_camera_world_gi() || ange_unified.gi_sky_ambient_top.w > 0.5 || ange_lighting_disabled(ANGE_NO_WORLD_BOUNCE)) {
#endif
		vec3 gi_irr_fwd;
		vec3 gi_bn_fwd;
		float gi_sky_vis_fwd;
		float gi_scalar_ao_fwd;
		vec4 aperture;
		vec3 col_ao_fwd;
		ange_evaluate_hybrid_gi(world_pos_fwd, world_n_fwd, float(ao), capsule_ao_fwd, vec3(albedo), gi_irr_fwd, gi_bn_fwd, gi_sky_vis_fwd, gi_scalar_ao_fwd, aperture, rough_surface, col_ao_fwd);
		vec3 base_amb_fwd = vec3(0.0);
		if (bool(scene_data.flags & SCENE_DATA_FLAGS_USE_AMBIENT_LIGHT) && sc_scene_use_ambient_cubemap()) {
			float bent_hemi_fwd = clamp(gi_bn_fwd.y * 0.5 + 0.5, 0.0, 1.0);
			vec3 flat_amb_fwd = (scene_data.ambient_light_color_energy.rgb * (1.0 - scene_data.ambient_color_sky_mix)) * mix(vec3(0.72, 0.65, 0.58), vec3(1.10, 1.12, 1.16), bent_hemi_fwd);
#if defined(ANGE_UNIFIED_FORWARD_SPEC_FLAGS) && !defined(UBERSHADER)
			// When sky_orientation == Identity and camera basis is orthonormal,
			// radiance_inverse_xform * mat3(view_matrix) == Identity and gi_bn_fwd is unit-length,
			// killing read_view_matrix's 9-GPR live range across hybrid GI and saving 2 mat3*vec3 + normalize.
			vec3 ambient_dir_fwd = sc_sky_capture_simple()
					? gi_bn_fwd
					: (scene_data.radiance_inverse_xform * normalize(vec3(
							dot(scene_data.view_matrix[0].xyz, gi_bn_fwd),
							dot(scene_data.view_matrix[1].xyz, gi_bn_fwd),
							dot(scene_data.view_matrix[2].xyz, gi_bn_fwd))));
#else
			vec3 bent_v_fwd = normalize(vec3(
					dot(scene_data.view_matrix[0].xyz, gi_bn_fwd),
					dot(scene_data.view_matrix[1].xyz, gi_bn_fwd),
					dot(scene_data.view_matrix[2].xyz, gi_bn_fwd)));
			vec3 ambient_dir_fwd = scene_data.radiance_inverse_xform * bent_v_fwd;
#endif
#ifdef USE_RADIANCE_OCTMAP_ARRAY
			float ambient_lod_fwd = vec3_to_oct_lod(dFdx(ambient_dir_fwd), dFdy(ambient_dir_fwd), scene_data_block.data.radiance_pixel_size);
			vec3 oct_amb_fwd = sample_sky_radiance(ambient_dir_fwd, MAX_ROUGHNESS_LOD, ambient_lod_fwd).rgb;
#else
			vec3 oct_amb_fwd = sample_sky_radiance(ambient_dir_fwd, 0.0, MAX_ROUGHNESS_LOD).rgb;
#endif
			float amb_mul = (scene_data.sky_capture_data.x == 0.0 ? float(REFLECTION_MULTIPLIER) : 1.0) * scene_data.IBL_exposure_normalization * scene_data.ambient_light_color_energy.a * scene_data.ambient_color_sky_mix;
			base_amb_fwd = flat_amb_fwd + oct_amb_fwd * amb_mul;
			gi_irr_fwd += ange_sky_irradiance(base_amb_fwd, gi_sky_vis_fwd, aperture) * col_ao_fwd;
		} else if (ange_lighting_disabled(ANGE_NO_WORLD_BOUNCE) && bool(scene_data.flags & SCENE_DATA_FLAGS_USE_AMBIENT_LIGHT)) {
			gi_irr_fwd += ange_sky_irradiance(scene_data.ambient_light_color_energy.rgb, gi_sky_vis_fwd, aperture) * col_ao_fwd;
		}
		ambient_light = hvec3(gi_irr_fwd);
		ao = half(gi_scalar_ao_fwd);
#if !defined(SPECULAR_OCCLUSION_DISABLED) && !defined(CUSTOM_RADIANCE_USED)
		if (!sc_scene_use_reflection_cubemap()) {
			vec3 wref_fwd = normalize(mat3(inv_view_matrix) * vec3(reflect(-view, indirect_normal)));
			float ndv_fwd = clamp(float(dot(normal, view)), 0.0, 1.0);
			indirect_specular_light *= half(ange_compute_specular_occlusion(ndv_fwd, gi_scalar_ao_fwd, float(roughness), wref_fwd, gi_bn_fwd, gi_sky_vis_fwd, ange_unified.gi_params0.w));
		}
#endif
#ifdef ANGE_FORWARD_WORLD_REFLECTIONS
	}
#else
	} else {
		if (bool(scene_data.flags & SCENE_DATA_FLAGS_USE_AMBIENT_LIGHT)) {
			ambient_light = hvec3(scene_data.ambient_light_color_energy.rgb);
			if (sc_scene_use_ambient_cubemap()) {
				vec3 ambient_dir = scene_data.radiance_inverse_xform * vec3(indirect_normal);
#ifdef USE_RADIANCE_OCTMAP_ARRAY
				float ambient_lod = vec3_to_oct_lod(dFdx(ambient_dir), dFdy(ambient_dir), scene_data_block.data.radiance_pixel_size);
				hvec3 octmap_ambient = hvec3(sample_sky_radiance(ambient_dir, MAX_ROUGHNESS_LOD, ambient_lod).rgb);
#else
				hvec3 octmap_ambient = hvec3(sample_sky_radiance(ambient_dir, 0.0, MAX_ROUGHNESS_LOD).rgb);
#endif
				if (scene_data.sky_capture_data.x == 0.0) {
					octmap_ambient *= REFLECTION_MULTIPLIER;
				}
				octmap_ambient *= half(scene_data.IBL_exposure_normalization);
				ambient_light = mix(ambient_light, octmap_ambient * half(scene_data.ambient_light_color_energy.a), half(scene_data.ambient_color_sky_mix));
			}
			ambient_light *= ao;
		}
		// Probe capture has no screen GI. Fade the same six world lobes used by
		// the main camera into the native environment at the volume boundary.
		if (ange_unified.gi_sky_ambient_top.w == 0.0 && ange_unified.gi_cascade_scroll_offset[0].x > 0.5) {
			vec4 origin = ange_unified.gi_cascade_origin_inv_step[0];
			vec3 uvw = (world_pos_fwd - origin.xyz) * origin.w / vec3(32, 16, 32);
			vec3 edge = abs(2.0 * uvw - 1.0);
			float fade = 1.0 - smoothstep(0.72, 0.94, max(edge.x, max(edge.y, edge.z)));
			if (fade > 0.0) {
				vec4 incoming, aperture;
				ange_sample_voxel_lobes(world_pos_fwd, world_n_fwd, origin, incoming, aperture);
				vec3 irradiance = incoming.rgb * ange_unified.gi_params0.x;
				if (bool(scene_data.flags & SCENE_DATA_FLAGS_USE_AMBIENT_LIGHT)) {
					irradiance += 0.96 * aperture.rgb;
				}
				ambient_light = hvec3(mix(vec3(ambient_light), irradiance * float(ao) + 0.04 * vec3(ambient_light), fade));
			}
		}
	}
#endif
#endif

#if defined(CUSTOM_IRRADIANCE_USED)
	ambient_light = mix(ambient_light, custom_irradiance.rgb, custom_irradiance.a);
#endif

#ifdef LIGHT_CLEARCOAT_USED
	hvec3 cc_specular_light = hvec3(ange_unified.flat_reflection.rgb);
	hvec3 cc_ref_vec = reflect(-view, geo_normal);
	if (sc_scene_use_reflection_cubemap()) {
		hvec3 cc_rad_ref = hvec3(scene_data.radiance_inverse_xform * vec3(cc_ref_vec));
		float cc_lod = sqrt(mix(0.001, 0.1, float(clearcoat_roughness))) * MAX_ROUGHNESS_LOD;
#ifdef USE_RADIANCE_OCTMAP_ARRAY
		cc_specular_light = hvec3(sample_sky_radiance(vec3(cc_rad_ref), floor(cc_lod), 0.0).rgb) * half(scene_data.IBL_exposure_normalization * scene_data.ambient_light_color_energy.a);
#else
		cc_specular_light = hvec3(sample_sky_radiance(vec3(cc_rad_ref), 0.0, cc_lod).rgb) * half(scene_data.IBL_exposure_normalization * scene_data.ambient_light_color_energy.a);
#endif
	}
#endif

#ifdef USE_LIGHTMAP
	if (bool(instances.data[draw_call.instance_index].flags & INSTANCE_FLAGS_USE_LIGHTMAP_CAPTURE)) {
		uint index = instances.data[draw_call.instance_index].gi_offset;
		hvec3 wnormal = hmat3(inv_view_matrix) * indirect_normal;
		const half c[5] = half[](half(0.886227), half(1.023327), half(0.858086), half(0.247708), half(0.429043));
		half norm = half(scene_data.IBL_exposure_normalization);
		ambient_light += c[0] * hvec3(lightmap_captures.data[index].sh[0].rgb) * norm;
		ambient_light += c[1] * hvec3(lightmap_captures.data[index].sh[1].rgb) * wnormal.y * norm;
		ambient_light += c[1] * hvec3(lightmap_captures.data[index].sh[2].rgb) * wnormal.z * norm;
		ambient_light += c[1] * hvec3(lightmap_captures.data[index].sh[3].rgb) * wnormal.x * norm;
		ambient_light *= ao;
	} else if (bool(instances.data[draw_call.instance_index].flags & INSTANCE_FLAGS_USE_LIGHTMAP)) {
		uint ofs = instances.data[draw_call.instance_index].gi_offset & 0xFFFF;
		uint slice = instances.data[draw_call.instance_index].gi_offset >> 16;
		vec3 uvw = vec3(uv2 * instances.data[draw_call.instance_index].lightmap_uv_scale.zw + instances.data[draw_call.instance_index].lightmap_uv_scale.xy, float(slice));
		ambient_light += hvec3(textureLod(sampler2DArray(lightmap_textures[ofs], SAMPLER_LINEAR_CLAMP), uvw, 0.0).rgb * lightmaps.data[ofs].exposure_normalization) * ao;
	}
#endif

#if defined(ANGE_FORWARD_WORLD_REFLECTIONS) && !defined(WRITE_FOG_MASK) && !defined(UBERSHADER) && !defined(AMBIENT_LIGHT_DISABLED) && !defined(LIGHT_CLEARCOAT_USED) && !defined(DIFFUSE_TOON) && !defined(SPECULAR_TOON) && !defined(USE_SHADOW_TO_OPACITY) && !defined(MODE_RENDER_DEPTH) && !defined(MODE_GBUFFER) && !defined(MODE_RSM) && !defined(MODE_UNSHADED)
	vec3 defer_refl_origin = vec3(0.0);
	hvec3 defer_refl_dir_v = hvec3(0.0);
	float defer_refl_scale = 0.0;
	hvec3 defer_sky_ibl = hvec3(0.0);
	hvec3 defer_env_brdf = hvec3(0.0);
#endif
	// The per-instance list uses the same volume priority as the tile pass.
	uint probe_count = sc_reflection_probes(8u);
	vec4 local = vec4(0.0);
#ifdef ANGE_FORWARD_WORLD_REFLECTIONS
	{
#else
	if (probe_count > 0u) {
#endif
		uvec2 indices = instances.data[draw_call.instance_index].reflection_probes;
		vec3 reflected = vec3(mix(reflect(-view, indirect_normal), indirect_normal, roughness * roughness));
#ifdef LIGHT_CLEARCOAT_USED
		vec4 local_coat = vec4(0.0);
		float coat_roughness = mix(0.001, 0.1, float(clearcoat_roughness));
#endif
		for (uint i = 0u; i < probe_count && local.a < 1.0; i++) {
			uint index = (indices[i >> 2u] >> (8u * (i & 3u))) & 255u;
			if (index == 255u) {
				break;
			}
			ange_accumulate_reflection(index, vertex, reflected, sqrt(float(roughness)) * MAX_ROUGHNESS_LOD, local);
#ifdef LIGHT_CLEARCOAT_USED
			if (clearcoat > half(0.0)) {
				ange_accumulate_reflection(index, vertex, vec3(cc_ref_vec), sqrt(coat_roughness) * MAX_ROUGHNESS_LOD, local_coat);
			}
#endif
		}
		float material_visibility = 1.0;
#ifndef SPECULAR_OCCLUSION_DISABLED
		material_visibility = float(material_ao_fwd);
		if (probe_count > 0u) {
			float ndv = clamp(float(dot(normal, view)), 0.0, 1.0);
			if (local.a > 0.0) {
				local.rgb *= ange_contact_specular_occlusion(ndv, float(ao), float(roughness));
			}
#ifdef LIGHT_CLEARCOAT_USED
			if (local_coat.a > 0.0) {
				local_coat.rgb *= ange_contact_specular_occlusion(ndv, float(ao), coat_roughness);
			}
#endif
		}
#endif
#ifdef ANGE_FORWARD_WORLD_REFLECTIONS
		// Pass view-space reflection vector so ange_reflect_world transforms to world space
		// only after the broad/reflectance early-out (kills inv_view_matrix live range across GI).
		vec3 f0_local = vec3(F0(metallic, specular, albedo));
#if defined(CUSTOM_RADIANCE_USED) || defined(USE_LIGHTMAP)
		rough_surface = vec4(0.0);
#endif
#if defined(ANGE_FORWARD_WORLD_REFLECTIONS) && !defined(WRITE_FOG_MASK) && !defined(UBERSHADER) && !defined(AMBIENT_LIGHT_DISABLED) && !defined(LIGHT_CLEARCOAT_USED) && !defined(DIFFUSE_TOON) && !defined(SPECULAR_TOON) && !defined(USE_SHADOW_TO_OPACITY) && !defined(MODE_RENDER_DEPTH) && !defined(MODE_GBUFFER) && !defined(MODE_RSM) && !defined(MODE_UNSHADED)
		defer_refl_scale = ange_reflect_world_broad(float(roughness), max(f0_local.r, max(f0_local.g, f0_local.b)), material_visibility, rough_surface, local);
		if (sc_skip_sharp_world_reflection()) {
			defer_refl_scale = 0.0;
		}
		if (!sc_skip_sharp_world_reflection() && defer_refl_scale > 0.0) {
			defer_refl_origin = (world_pos_fwd - voxel_params.origin_scale.xyz) * voxel_params.origin_scale.w + 0.12 * world_n_fwd;
			defer_refl_dir_v = reflect(-view, indirect_normal);
		}
#else
		ange_reflect_world(world_pos_fwd, world_n_fwd, vec3(reflect(-view, indirect_normal)), float(roughness), max(f0_local.r, max(f0_local.g, f0_local.b)), material_visibility, rough_surface, local);
#endif
#ifdef LIGHT_CLEARCOAT_USED
		if (clearcoat > half(0.0)) {
			ange_reflect_world(world_pos_fwd, world_n_fwd, vec3(cc_ref_vec), coat_roughness, 0.04 * float(clearcoat), material_visibility, vec4(0.0), local_coat);
		}
#endif
#endif
#ifdef LIGHT_CLEARCOAT_USED
		cc_specular_light = hvec3(vec3(cc_specular_light) * (1.0 - local_coat.a) + local_coat.rgb);
#endif
	}
	// Evaluate sky reflection IBL after hybrid GI and world reflections so
	// indirect_specular_light does not occupy live GPRs across screen/world GI or voxel DDA.
	if (sc_scene_use_reflection_cubemap()) {
		hvec3 ref_vec = reflect(-view, indirect_normal);
		ref_vec = mix(ref_vec, indirect_normal, roughness * roughness);
		half horizon = min(half(1.0) + dot(ref_vec, indirect_normal), half(1.0));
#if defined(ANGE_UNIFIED_FORWARD_SPEC_FLAGS) && !defined(UBERSHADER)
		ref_vec = sc_sky_capture_simple()
				? hvec3(dot(scene_data.inv_view_matrix[0].xyz, vec3(ref_vec)), dot(scene_data.inv_view_matrix[1].xyz, vec3(ref_vec)), dot(scene_data.inv_view_matrix[2].xyz, vec3(ref_vec)))
				: hvec3(scene_data.radiance_inverse_xform * vec3(ref_vec));
#else
		ref_vec = hvec3(scene_data.radiance_inverse_xform * vec3(ref_vec));
#endif
#ifdef USE_RADIANCE_OCTMAP_ARRAY
		float lod;
		float blend = modf(float(sqrt(roughness)) * MAX_ROUGHNESS_LOD, lod);
		float ref_lod = vec3_to_oct_lod(dFdx(vec3(ref_vec)), dFdy(vec3(ref_vec)), scene_data_block.data.radiance_pixel_size);
		indirect_specular_light = hvec3(sample_sky_radiance_pair(vec3(ref_vec), lod, min(lod + 1.0, MAX_ROUGHNESS_LOD), blend, ref_lod));
#else
		float lod = float(sqrt(roughness)) * MAX_ROUGHNESS_LOD;
		indirect_specular_light = hvec3(sample_sky_radiance(vec3(ref_vec), 0.0, lod).rgb);
#endif
		half spec_mul = half((scene_data.sky_capture_data.x == 0.0 ? float(REFLECTION_MULTIPLIER) : 1.0) * scene_data.IBL_exposure_normalization * scene_data.ambient_light_color_energy.a);
		indirect_specular_light *= (horizon * horizon) * spec_mul;
#if defined(CUSTOM_RADIANCE_USED)
		indirect_specular_light = mix(indirect_specular_light, custom_radiance.rgb, custom_radiance.a);
#endif
	}
#ifdef ANGE_FORWARD_WORLD_REFLECTIONS
#if defined(ANGE_FORWARD_WORLD_REFLECTIONS) && !defined(WRITE_FOG_MASK) && !defined(UBERSHADER) && !defined(AMBIENT_LIGHT_DISABLED) && !defined(LIGHT_CLEARCOAT_USED) && !defined(DIFFUSE_TOON) && !defined(SPECULAR_TOON) && !defined(USE_SHADOW_TO_OPACITY) && !defined(MODE_RENDER_DEPTH) && !defined(MODE_GBUFFER) && !defined(MODE_RSM) && !defined(MODE_UNSHADED)
	defer_sky_ibl = indirect_specular_light;
#endif
	indirect_specular_light = hvec3(vec3(indirect_specular_light) * (1.0 - local.a) + local.rgb);
#else
	if (probe_count > 0u) {
		indirect_specular_light = hvec3(vec3(indirect_specular_light) * (1.0 - local.a) + local.rgb);
	}
#endif
	ambient_light *= albedo.rgb;
#endif // !AMBIENT_LIGHT_DISABLED

	ao = mix(half(1.0), ao, ao_light_affect);
	hvec3 f0 = F0(metallic, specular, albedo);
#ifdef LIGHT_CLEARCOAT_USED
	f0 = mix(f0, f0_Clear_Coat_To_Surface(f0), clearcoat);
#endif

#ifndef AMBIENT_LIGHT_DISABLED
	{
#if defined(DIFFUSE_TOON)
		indirect_specular_light *= specular * metallic * albedo * half(2.0);
#else
		const hvec4 c0 = hvec4(-1.0, -0.0275, -0.572, 0.022);
		const hvec4 c1 = hvec4(1.0, 0.0425, 1.04, -0.04);
		hvec4 r = roughness * c0 + c1;
		half ndotv = clamp(dot(normal, view), half(0.0), half(1.0));
		half a004 = min(r.x * r.x, exp2(half(-9.28) * ndotv)) * r.x + r.y;
		hvec2 env = hvec2(-1.04, 1.04) * a004 + r.zw;
		hvec3 env_brdf_term = env.x * f0 + env.y * clamp(half(50.0) * f0.g, metallic, half(1.0));
#if defined(ANGE_FORWARD_WORLD_REFLECTIONS) && !defined(WRITE_FOG_MASK) && !defined(UBERSHADER) && !defined(AMBIENT_LIGHT_DISABLED) && !defined(LIGHT_CLEARCOAT_USED) && !defined(DIFFUSE_TOON) && !defined(SPECULAR_TOON) && !defined(USE_SHADOW_TO_OPACITY) && !defined(MODE_RENDER_DEPTH) && !defined(MODE_GBUFFER) && !defined(MODE_RSM) && !defined(MODE_UNSHADED)
		defer_env_brdf = env_brdf_term;
#endif
		indirect_specular_light *= env_brdf_term;
#ifdef LIGHT_CLEARCOAT_USED
		half geo_NdotV = max(dot(geo_normal, view), half(0.0001));
		half F_cc = mix(half(0.04), half(1.0), SchlickFresnel(geo_NdotV)) * clearcoat;
		ambient_light *= half(1.0) - F_cc;
		indirect_specular_light = indirect_specular_light * (half(1.0) - F_cc) + cc_specular_light * F_cc;
#endif
#endif
	}
#endif

#ifndef USE_SHADOW_TO_OPACITY
	// Collapse emission + ambient + indirect specular into ambient_light before direct
	// shadow/lighting loops so emission and indirect_specular_light free live GPRs across PCSS.
	ambient_light = emission + ambient_light * (half(1.0) - metallic) + indirect_specular_light;
#endif

#ifdef USE_VERTEX_LIGHTING
	diffuse_light += hvec3(diffuse_light_interp.rgb);
	direct_specular_light += hvec3(specular_light_interp.rgb) * f0;
#endif

	uint directional_lights_count = sc_directional_lights(scene_data.directional_light_count);
	for (uint i = 0; i < directional_lights_count; i++) {
		if (!bool(directional_lights.data[i].mask & instances.data[draw_call.instance_index].layer_mask)) {
			continue;
		}
		float size_A = sc_use_light_soft_shadows() ? directional_lights.data[i].size : 0.0;
		half size_A_h = saturateHalf(size_A);
		hvec3 light_dir_h = hvec3(directional_lights.data[i].direction);
#if !defined(LIGHT_CODE_USED) && !defined(LIGHT_TRANSMITTANCE_USED) && !defined(LIGHT_RIM_USED) && !defined(LIGHT_BACKLIGHT_USED) && !defined(DIFFUSE_LAMBERT_WRAP) && !defined(DIFFUSE_TOON) && !defined(SPECULAR_TOON) && !defined(LIGHT_CLEARCOAT_USED) && !defined(USE_SHADOW_TO_OPACITY)
		// Standard opaque PBR multiplies both diffuse and specular by max(NdotL, 0), so
		// back-facing pixels outside the finite sun disk contribute identically zero and
		// skip the entire PSSM/PCSS shadow evaluation and BRDF.
		if (size_A_h + dot(normal, light_dir_h) <= half(0.0)) {
			continue;
		}
#endif
		half shadow = half(1.0);
#ifndef SHADOWS_DISABLED
		if (!sc_skip_directional_shadows() && directional_lights.data[i].shadow_opacity > 0.001) {
			float s_pssm = ange_eval_directional_pssm_shadow(i, vertex, vec3(geo_normal), scene_data.taa_frame_count);
			shadow = mix(half(1.0), half(s_pssm), half(directional_lights.data[i].shadow_opacity));
		}
#endif
		light_compute(normal, light_dir_h, view, size_A_h,
				hvec3(directional_lights.data[i].color * directional_lights.data[i].energy),
				true, shadow, f0, roughness, metallic, half(directional_lights.data[i].specular), albedo, alpha,
				screen_uv, hvec3(1.0),
#ifdef LIGHT_BACKLIGHT_USED
				backlight,
#endif
#ifdef LIGHT_TRANSMITTANCE_USED
				transmittance_color,
				transmittance_depth,
				transmittance_boost,
				half(0.0),
#endif
#ifdef LIGHT_RIM_USED
				rim, rim_tint,
#endif
#ifdef LIGHT_CLEARCOAT_USED
				clearcoat, clearcoat_roughness, geo_normal,
#endif
#ifdef LIGHT_ANISOTROPY_USED
				binormal, tangent, anisotropy,
#endif
				diffuse_light,
				direct_specular_light);
	}

#ifndef USE_VERTEX_LIGHTING
	uint omni_light_count = sc_omni_lights(8);
	uvec2 omni_indices = instances.data[draw_call.instance_index].omni_lights;
	for (uint i = 0; i < omni_light_count; i++) {
		uint light_index = (i > 3) ? ((omni_indices.y >> ((i - 4) * 8)) & 0xFF) : ((omni_indices.x >> (i * 8)) & 0xFF);
		if (light_index == 0xFF) {
			break;
		}
		light_process_omni(light_index, vertex, view, normal, vertex_ddx, vertex_ddy, f0, roughness, metallic, scene_data.taa_frame_count, albedo, alpha, screen_uv, hvec3(1.0),
#ifdef LIGHT_BACKLIGHT_USED
				backlight,
#endif
#ifdef LIGHT_TRANSMITTANCE_USED
				transmittance_color,
				transmittance_depth,
				transmittance_boost,
#endif
#ifdef LIGHT_RIM_USED
				rim, rim_tint,
#endif
#ifdef LIGHT_CLEARCOAT_USED
				clearcoat, clearcoat_roughness, geo_normal,
#endif
#ifdef LIGHT_ANISOTROPY_USED
				binormal, tangent, anisotropy,
#endif
				diffuse_light, direct_specular_light);
	}

	uint spot_light_count = sc_spot_lights(8);
	uvec2 spot_indices = instances.data[draw_call.instance_index].spot_lights;
	for (uint i = 0; i < spot_light_count; i++) {
		uint light_index = (i > 3) ? ((spot_indices.y >> ((i - 4) * 8)) & 0xFF) : ((spot_indices.x >> (i * 8)) & 0xFF);
		if (light_index == 0xFF) {
			break;
		}
		light_process_spot(light_index, vertex, view, normal, vertex_ddx, vertex_ddy, f0, roughness, metallic, scene_data.taa_frame_count, albedo, alpha, screen_uv, hvec3(1.0),
#ifdef LIGHT_BACKLIGHT_USED
				backlight,
#endif
#ifdef LIGHT_TRANSMITTANCE_USED
				transmittance_color,
				transmittance_depth,
				transmittance_boost,
#endif
#ifdef LIGHT_RIM_USED
				rim, rim_tint,
#endif
#ifdef LIGHT_CLEARCOAT_USED
				clearcoat, clearcoat_roughness, geo_normal,
#endif
#ifdef LIGHT_ANISOTROPY_USED
				binormal, tangent, anisotropy,
#endif
				diffuse_light, direct_specular_light);
	}

	uint area_light_count = sc_area_lights(8);
	uvec2 area_indices = instances.data[draw_call.instance_index].area_lights;
	for (uint i = 0; i < area_light_count; i++) {
		uint light_index = (i > 3) ? ((area_indices.y >> ((i - 4) * 8)) & 0xFF) : ((area_indices.x >> (i * 8)) & 0xFF);
		if (light_index == 0xFF) {
			break;
		}
		light_process_area(light_index, vertex, view, normal, vertex_ddx, vertex_ddy, f0, roughness, metallic, scene_data.taa_frame_count, albedo, alpha, screen_uv, hvec3(1.0),
#ifdef LIGHT_BACKLIGHT_USED
				backlight,
#endif
#ifdef LIGHT_TRANSMITTANCE_USED
				transmittance_color,
				transmittance_depth,
				transmittance_boost,
#endif
#ifdef LIGHT_RIM_USED
				rim, rim_tint,
#endif
#ifdef LIGHT_CLEARCOAT_USED
				clearcoat, clearcoat_roughness, geo_normal,
#endif
#ifdef LIGHT_ANISOTROPY_USED
				binormal, tangent, anisotropy,
#endif
				diffuse_light, direct_specular_light);
	}
#endif
#endif // !MODE_RENDER_DEPTH && !MODE_UNSHADED

#ifdef USE_SHADOW_TO_OPACITY
#ifndef MODE_RENDER_DEPTH
	alpha = min(alpha, clamp(length(ambient_light), half(0.0), half(1.0)));
#if defined(ALPHA_SCISSOR_USED)
#ifdef MODE_RENDER_MATERIAL
	alpha = (alpha < alpha_scissor_threshold) ? half(0.0) : half(1.0);
#else
	if (alpha < alpha_scissor_threshold) {
		discard;
	}
#endif
#endif
#endif
#endif

#ifdef MODE_RENDER_DEPTH
#ifdef MODE_RENDER_MATERIAL
	albedo_output_buffer = vec4(vec3(albedo), float(alpha));
	normal_output_buffer = vec4(vec3(normal) * 0.5 + 0.5, 0.0);
	depth_output_buffer = -vertex.z;
	orm_output_buffer = vec4(float(ao), float(roughness), float(metallic), float(sss_strength));
	emission_output_buffer = vec4(vec3(emission), 0.0);
#endif
#elif !defined(MODE_GBUFFER) && !defined(MODE_RSM)
	diffuse_light *= albedo;
	diffuse_light *= ao;
	direct_specular_light *= ao;
	diffuse_light *= half(1.0) - metallic;
#ifdef USE_SHADOW_TO_OPACITY
	ambient_light *= half(1.0) - metallic;
#endif

#ifdef MODE_UNSHADED
	hvec4 out_color = hvec4(albedo, alpha);
#elif defined(USE_SHADOW_TO_OPACITY)
	hvec4 out_color = hvec4(emission + ambient_light + diffuse_light + direct_specular_light + indirect_specular_light, alpha);
#else
	hvec4 out_color = hvec4(ambient_light + diffuse_light + direct_specular_light, alpha);
#endif
#if defined(ANGE_FORWARD_WORLD_REFLECTIONS) && !defined(WRITE_FOG_MASK) && !defined(UBERSHADER) && !defined(AMBIENT_LIGHT_DISABLED) && !defined(LIGHT_CLEARCOAT_USED) && !defined(DIFFUSE_TOON) && !defined(SPECULAR_TOON) && !defined(USE_SHADOW_TO_OPACITY) && !defined(MODE_RENDER_DEPTH) && !defined(MODE_GBUFFER) && !defined(MODE_RSM) && !defined(MODE_UNSHADED)
	// Run sharp voxel reflection DDA only after all direct lighting and BRDFs have died,
	// cutting ~25 live GPRs across trace_voxels_mat (algebraically identical to inline apply).
	if (!sc_skip_sharp_world_reflection() && defer_refl_scale > 0.0) {
		float rw;
		vec3 rrad;
		if (ange_reflect_world_sharp(defer_refl_origin, vec3(defer_refl_dir_v), defer_refl_scale, rw, rrad)) {
			float mvis = 1.0;
#ifndef SPECULAR_OCCLUSION_DISABLED
			mvis = float(material_ao_fwd);
#endif
			out_color.rgb += hvec3((mvis * rrad - vec3(defer_sky_ibl)) * rw) * defer_env_brdf;
		}
	}
#endif

// Evaluate forward fog after lighting/GI/reflections/shadows so fog registers do not
// inflate peak GPR pressure across the heavy shading loop.
#if !defined(USE_SHADOW_TO_OPACITY) && !defined(FOG_DISABLED) && (!defined(WRITE_FOG_MASK) || defined(MATERIAL_INLINE_FOG))
#if defined(ANGE_UNIFIED_FORWARD_SPEC_FLAGS) && !defined(USE_MULTIVIEW)
	float shared_fog_dist = -1.0;
#endif
#ifndef CUSTOM_FOG_USED
	if (!sc_skip_native_height_fog() && scene_data.height_fog.options.z > 0.0) {
		use_native_height_fog = true;
#if defined(ANGE_UNIFIED_FORWARD_SPEC_FLAGS) && !defined(USE_MULTIVIEW)
		if (sc_camera_perspective()) {
			float d2 = dot(vertex, vertex);
			float inv_d = inversesqrt(max(d2, 1e-20));
			shared_fog_dist = d2 * inv_d;
			native_height_fog = native_height_fog_process_ray(vec3(0.0), vertex * inv_d, shared_fog_dist);
		} else {
			native_height_fog = native_height_fog_process(vertex);
		}
#else
		native_height_fog = native_height_fog_process(vertex);
#endif
	} else if (!sc_disable_fog() && bool(scene_data.flags & SCENE_DATA_FLAGS_USE_FOG)) {
		fog = fog_process(vertex);
	}
#endif
	if (!sc_skip_native_ap() && native_ap_enabled()) {
#if defined(ANGE_UNIFIED_FORWARD_SPEC_FLAGS) && !defined(USE_MULTIVIEW)
		vec4 ap = (sc_camera_perspective() && shared_fog_dist >= 0.0) ? native_ap_process_ray(gl_FragCoord.xy * scene_data.screen_pixel_size, shared_fog_dist) : native_ap_process(vertex);
#else
		vec4 ap = native_ap_process(vertex);
#endif
		if (!use_native_height_fog) {
			native_height_fog = vec4(vec3(fog.rgb) * float(fog.a) / max(scene_data.emissive_exposure_normalization, 1e-8), 1.0 - float(fog.a));
		}
		native_height_fog = vec4(native_height_fog.rgb + native_height_fog.a * ap.rgb, native_height_fog.a * clamp(ap.a, 0.0, 1.0));
#ifdef ANGE_UNIFIED_FORWARD_SPEC_FLAGS
		if (!sc_no_fog_debug() && scene_data.aerial_perspective.z > 0.0) {
#else
		if (scene_data.aerial_perspective.z > 0.0) {
#endif
			native_height_fog = ap;
		}
		use_native_height_fog = true;
	}
#endif

#ifndef FOG_DISABLED
	if (!use_native_height_fog) {
		out_color.rgb = mix(out_color.rgb, fog.rgb, fog.a);
	}
#endif

	out_color.rgb = out_color.rgb / sc_luminance_multiplier();
#ifdef PREMUL_ALPHA_USED
	out_color.rgb *= premul_alpha;
#endif

#ifndef FOG_DISABLED
	if (use_native_height_fog) {
		vec3 fog_L = native_height_fog.rgb * scene_data.emissive_exposure_normalization / float(sc_luminance_multiplier());
#ifdef HEIGHT_FOG_BLEND_MUL
		out_color.rgb = hvec3(mix(vec3(1.0), vec3(out_color.rgb), native_height_fog.a));
#else
		out_color.rgb *= half(native_height_fog.a);
#if !defined(HEIGHT_FOG_BLEND_ADD_SUB)
#ifdef HEIGHT_FOG_BLEND_PREMULTIPLIED
		out_color.rgb += hvec3(fog_L * float(alpha));
#else
		out_color.rgb += hvec3(fog_L);
#endif
#endif
#endif
#ifdef ANGE_UNIFIED_FORWARD_SPEC_FLAGS
		if (!sc_no_fog_debug()) {
#endif
			float air_debug = scene_data.aerial_perspective.z > 0.0 ? scene_data.aerial_perspective.z : scene_data.height_fog.options.y;
			if (air_debug == 1.0) {
				out_color.rgb = hvec3(vec3(native_height_fog.a) / float(sc_luminance_multiplier()));
			} else if (air_debug == 2.0) {
				out_color.rgb = hvec3(native_height_fog.rgb / float(sc_luminance_multiplier()));
			}
#ifdef ANGE_UNIFIED_FORWARD_SPEC_FLAGS
		}
#endif
	}
#endif

#ifdef WRITE_FOG_MASK
#ifdef MATERIAL_INLINE_FOG
	fog_eligibility = 0.0;
#else
	fog_eligibility = 1.0;
#endif
#endif
	frag_color = vec4(out_color);
	{
		// A single nonfinite highlight otherwise contaminates reflection prefiltering
		// or downstream screen-space GI / Hi-Z mip pyramids. Preserve finite values.
		vec3 capture = frag_color.rgb;
		bvec3 invalid = equal(floatBitsToUint(capture) & uvec3(0x7F800000u), uvec3(0x7F800000u));
		vec3 max_rgb = bool(scene_data.flags & SCENE_DATA_FLAGS_IN_REFLECTION_PROBE) ? vec3(65024.0, 65024.0, 64512.0) : vec3(65000.0);
		frag_color.rgb = clamp(mix(capture, vec3(0.0), invalid), vec3(0.0), max_rgb);
	}

	if (sc_use_material_debanding()) {
		const vec2 dither_offset = vec2(0.535, 8.715);
		vec3 dither = fract(vec3(dot(vec2(171.0, 231.0), gl_FragCoord.xy + dither_offset)) / vec3(103.0, 71.0, 97.0));
		frag_color.rgb += (dither.rgb - 0.5) / 1023.0;
	}
#endif

#ifdef MODE_RENDER_MOTION_VECTORS
#ifdef USE_MULTIVIEW
	vec3 ndc = screen_position.xyz / screen_position.w;
	ndc.y = -ndc.y;
	vec3 prev_ndc = prev_screen_position.xyz / prev_screen_position.w;
	prev_ndc.y = -prev_ndc.y;
	frag_color = vec4(ndc - prev_ndc, 0.0);
#else
	vec2 position_clip = (screen_position.xy / screen_position.w) - scene_data_block.data.taa_jitter;
	vec2 prev_position_clip = (prev_screen_position.xy / prev_screen_position.w) - scene_data_block.prev_data.taa_jitter;
	frag_color = vec4((prev_position_clip - position_clip) * vec2(0.5, 0.5), 0.0, 0.0);
#endif
#endif
#endif // !MODE_GBUFFER && !MODE_RSM
#endif // !ANGE_SHADOW_DEPTH_ONLY
}
