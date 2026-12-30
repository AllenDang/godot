#[vertex]

#version 450

#VERSION_DEFINES

#include "../half_inc.glsl"
#define ANGE_SCENE_VERTEX
#include "scene_ange_unified_inc.glsl"

#if defined(SHADOW_PASS) && !defined(MODE_DUAL_PARABOLOID) && !defined(MODE_RENDER_MATERIAL) && !defined(UBERSHADER) && !defined(USE_INSTANCE192_OUTPUT) && !defined(ALPHA_SCISSOR_USED) && !defined(ALPHA_HASH_USED) && !defined(ALPHA_ANTIALIASING_EDGE_USED) && !defined(USE_OPAQUE_PREPASS) && !defined(FRAGMENT_DISCARD_USED) && !defined(FRAGMENT_DEPTH_USED)
#define ANGE_SHADOW_DEPTH_ONLY
#endif

#if defined(USE_INDEXED144_VERTEX_INPUT) && defined(MODE_RENDER_MOTION_VECTORS)
layout(location = 10) out flat uint indexed144_history_interp;
#endif

#define SHADER_IS_SRGB false
#define SHADER_SPACE_FAR 0.0

#ifdef SHADOW_PASS
#define IN_SHADOW_PASS true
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

#if defined(NORMAL_USED) || defined(TANGENT_USED)
layout(location = 1) in vec4 axis_tangent_attrib;
#endif

#if defined(USE_INDEXED144_VERTEX_INPUT) && (defined(NORMAL_USED) || defined(TANGENT_USED))
layout(location = 2) in vec4 tangent_attrib;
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

#if defined(CUSTOM0_USED) && !defined(USE_INSTANCE192_OUTPUT)
layout(location = 6) in vec4 custom0_attrib;
#endif

#if defined(CUSTOM1_USED) && !defined(USE_INSTANCE192_OUTPUT)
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

#if defined(MODE_RENDER_MOTION_VECTORS) && !defined(USE_INSTANCE192_OUTPUT)
layout(location = 12) in vec4 previous_vertex_attrib;

#if defined(NORMAL_USED) || defined(TANGENT_USED)
layout(location = 13) in vec4 previous_normal_attrib;
#ifdef USE_INDEXED144_VERTEX_INPUT
layout(location = 14) in vec4 previous_tangent_attrib;
#endif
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

#ifdef USE_INSTANCE192_OUTPUT
layout(location = 10) out flat uvec2 instance192_interp;
#endif

#ifndef ANGE_SHADOW_DEPTH_ONLY
layout(location = 11) out flat uint instance_index_interp;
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
#else
// Depth-only shadow passes omit the fragment varying while keeping
// `instance_index_interp` available to user #GLOBALS helper functions.
uint instance_index_interp;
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

float scene_time;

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
#ifdef USE_INDEXED144_VERTEX_INPUT
		vec4 p_tangent_in,
#endif
#ifdef NORMAL_USED
		out vec3 r_normal,
#endif
		out vec3 r_tangent,
		out vec3 r_binormal,
#endif
		out vec3 r_vertex) {
#ifdef USE_INDEXED144_VERTEX_INPUT
	r_vertex = p_vertex_in.xyz;
#ifdef NORMAL_USED
	float n_len2 = dot(p_normal_in.xyz, p_normal_in.xyz);
	r_normal = n_len2 > 1e-12 ? p_normal_in.xyz * inversesqrt(n_len2) : vec3(0.0, 1.0, 0.0);
#endif
#if defined(NORMAL_USED) || defined(TANGENT_USED)
	float t_len2 = dot(p_tangent_in.xyz, p_tangent_in.xyz);
	r_tangent = t_len2 > 1e-12 ? p_tangent_in.xyz * inversesqrt(t_len2) : vec3(1.0, 0.0, 0.0);
#ifdef NORMAL_USED
	vec3 b_raw = cross(r_normal, r_tangent);
#else
	vec3 b_raw = cross(p_normal_in.xyz, r_tangent);
#endif
	float b_len2 = dot(b_raw, b_raw);
	r_binormal = (b_len2 > 1e-12 ? b_raw * inversesqrt(b_len2) : vec3(0.0, 0.0, 1.0)) * p_tangent_in.w;
#endif
#else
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
		in uint instance_index, in uint multimesh_offset,
#ifdef USE_INSTANCE192_OUTPUT
		in bool instance192_previous_record,
#endif
		in mat3x4 in_model_matrix,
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
		in float p_scene_time,
		out vec4 screen_position_output) {
	scene_time = p_scene_time;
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

#if defined(USE_DOUBLE_PRECISION) || defined(INV_VIEW_MATRIX_USED) || !defined(ANGE_SHADOW_DEPTH_ONLY)
	mat4 inv_view_matrix = transpose(mat4(in_inv_view_matrix[0],
			in_inv_view_matrix[1],
			in_inv_view_matrix[2],
			vec4(0.0, 0.0, 0.0, 1.0)));
#endif

#ifndef USE_INSTANCE192_OUTPUT
	mat4 model_matrix = transpose(mat4(in_model_matrix[0],
			in_model_matrix[1],
			in_model_matrix[2],
			vec4(0.0, 0.0, 0.0, 1.0)));

#if (!defined(ANGE_SHADOW_DEPTH_ONLY) && (defined(NORMAL_USED) || defined(ANGE_TANGENT_FRAME_ACTIVE))) || defined(MODEL_NORMAL_MATRIX_USED) || defined(MODELVIEW_NORMAL_MATRIX_USED) || (defined(VERTEX_WORLD_COORDS_USED) && defined(NORMAL_USED))
	mat3 model_normal_matrix;
	if (bool(instances.data[instance_index].flags & INSTANCE_FLAGS_NON_UNIFORM_SCALE)) {
		model_normal_matrix = transpose(inverse(mat3(model_matrix)));
	} else {
		model_normal_matrix = mat3(model_matrix);
	}
#endif
#else
	Instance192Record instance192_record = instance192_read(uint(gl_InstanceIndex), instance192_previous_record);
	// C already includes Host for Local output. Never multiply the scene Host.
	mat4 model_matrix = instance192_record.model;
	mat3 model_normal_matrix = instance192_record.normal;
	mat4 instance192_inverse_model_matrix = instance192_record.inverse_model;
	// Horizon 2 [B-091]: Quadratic GPU fillrate clamp driven by CommercialBudgetOrchestrator
	// effective_size_scale (encoded in instances.data[instance_index].padding; 0u = 1.0x bypass).
	uint external_size_bits = instances.data[instance_index].padding;
	if (external_size_bits != 0u) {
		float ext_scale = clamp(uintBitsToFloat(external_size_bits), 0.25, 1.0);
		model_matrix[0].xyz *= ext_scale;
		model_matrix[1].xyz *= ext_scale;
		model_matrix[2].xyz *= ext_scale;
		float inv_ext_scale = 1.0 / ext_scale;
		instance192_inverse_model_matrix[0].xyz *= inv_ext_scale;
		instance192_inverse_model_matrix[1].xyz *= inv_ext_scale;
		instance192_inverse_model_matrix[2].xyz *= inv_ext_scale;
		instance192_inverse_model_matrix[3].xyz *= inv_ext_scale;
	}
	instance_custom = instance192_record.custom;
#ifdef COLOR_USED
	color_highp *= instance192_record.color;
#endif
#endif

	mat4 matrix;
	mat4 read_model_matrix = model_matrix;

#if !defined(USE_INSTANCE192_OUTPUT) && !defined(USE_INDEXED144_VERTEX_INPUT)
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
#if (!defined(ANGE_SHADOW_DEPTH_ONLY) && (defined(NORMAL_USED) || defined(ANGE_TANGENT_FRAME_ACTIVE))) || defined(MODEL_NORMAL_MATRIX_USED) || defined(MODELVIEW_NORMAL_MATRIX_USED) || (defined(VERTEX_WORLD_COORDS_USED) && defined(NORMAL_USED))
		model_normal_matrix = model_normal_matrix * mat3(matrix);
#endif
	}
#endif

#ifdef INV_MODEL_MATRIX_USED
#ifdef USE_INSTANCE192_OUTPUT
	mat4 read_inv_model_matrix = instance192_inverse_model_matrix;
#else
	mat4 read_inv_model_matrix = inverse(read_model_matrix);
#endif
#endif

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
#if !defined(USE_INSTANCE192_OUTPUT) && !defined(USE_INDEXED144_VERTEX_INPUT)
	if (sc_multimesh()) {
		modelview = modelview * matrix;
		vec3 instance_origin = mat3(model_matrix) * matrix[3].xyz;
		model_origin = double_add_vec3(model_origin, model_precision, instance_origin, vec3(0.0), model_precision);
	}
#endif
	vec3 temp_precision;
	modelview[3].xyz = double_add_vec3(model_origin, model_precision, inv_view_matrix[3].xyz, view_precision, temp_precision);
	modelview[3].xyz = mat3(read_view_matrix) * modelview[3].xyz;
#elif !defined(ANGE_SHADOW_DEPTH_ONLY) || defined(MODELVIEW_MATRIX_USED) || defined(SKIP_TRANSFORM_USED) || defined(VERTEX_WORLD_COORDS_USED)
	mat4 modelview = read_view_matrix * model_matrix;
#endif
#if (!defined(ANGE_SHADOW_DEPTH_ONLY) && (defined(NORMAL_USED) || defined(ANGE_TANGENT_FRAME_ACTIVE))) || defined(MODEL_NORMAL_MATRIX_USED) || defined(MODELVIEW_NORMAL_MATRIX_USED) || (defined(VERTEX_WORLD_COORDS_USED) && defined(NORMAL_USED))
	mat3 modelview_normal = mat3(read_view_matrix) * model_normal_matrix;
#endif
	vec2 read_viewport_size = scene_data.viewport_size;

#ifdef POINT_SIZE_USED
	float point_size = 1.0;
#endif

#if defined(CUSTOM0_USED) || defined(CUSTOM1_USED)
	vec4 read_custom0 = vec4(0.0);
	vec4 read_custom1 = vec4(0.0);
#ifdef USE_INSTANCE192_OUTPUT
	instance192_read_aux(uint(gl_InstanceIndex), read_custom0, read_custom1);
#else
#ifdef CUSTOM0_USED
	read_custom0 = custom0_attrib;
#endif
#ifdef CUSTOM1_USED
	read_custom1 = custom1_attrib;
#endif
#endif
#endif

	{
#CODE : VERTEX
	}

#if defined(COLOR_USED) && !defined(ANGE_SHADOW_DEPTH_ONLY)
	color_interp = hvec4(color_highp);
#endif

	half roughness = half(roughness_highp);

#if !defined(SKIP_TRANSFORM_USED) && !defined(VERTEX_WORLD_COORDS_USED)
#if defined(ANGE_SHADOW_DEPTH_ONLY) && !defined(MODELVIEW_MATRIX_USED) && !defined(USE_DOUBLE_PRECISION)
	vertex = (read_view_matrix * vec4((model_matrix * vec4(vertex, 1.0)).xyz, 1.0)).xyz;
#else
	vertex = (modelview * vec4(vertex, 1.0)).xyz;
#endif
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
		float omni_inv_radius = omni_lights.data[light_index].inv_radius;
		if (omni_inv_radius < 0.0) {
			break;
		}
		if (omni_inv_radius == 0.0) {
			continue;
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
		float spot_inv_radius = spot_lights.data[light_index].inv_radius;
		if (spot_inv_radius < 0.0) {
			break;
		}
		if (spot_inv_radius == 0.0) {
			continue;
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
						hvec3(directional_lights.data[0].color * directional_lights.data[0].energy * sample_unified_cloud_transmittance((inv_view_matrix * vec4(vertex, 1.0)).xyz, mat3(inv_view_matrix) * directional_lights.data[0].direction)),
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
	uint instance_index = draw_call.instance_index;
#if !defined(USE_INSTANCE192_OUTPUT)
	if (!sc_multimesh()) {
		instance_index += INSTANCE_INDEX;
	}
#endif
	instance_index_interp = instance_index;
#if defined(USE_INDEXED144_VERTEX_INPUT) && defined(MODE_RENDER_MOTION_VECTORS)
	indexed144_history_interp = uint(indexed144_history_valid(gl_VertexIndex));
#endif
#ifdef USE_INSTANCE192_OUTPUT
	instance192_interp = uvec2(uint(gl_InstanceIndex), instance192_flags(uint(gl_InstanceIndex)));
#endif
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
#ifdef USE_INSTANCE192_OUTPUT
			vertex_angle_attrib,
#elif defined(USE_INDEXED144_VERTEX_INPUT)
			indexed144_history_interp != 0u ? previous_vertex_attrib : vertex_angle_attrib,
#else
			previous_vertex_attrib,
#endif
			instances.data[instance_index].compressed_aabb_position_pad.xyz,
			instances.data[instance_index].compressed_aabb_size_pad.xyz,
#if defined(NORMAL_USED) || defined(TANGENT_USED)
#ifdef USE_INSTANCE192_OUTPUT
			axis_tangent_attrib,
#elif defined(USE_INDEXED144_VERTEX_INPUT)
			indexed144_history_interp != 0u ? previous_normal_attrib : axis_tangent_attrib,
#else
			previous_normal_attrib,
#endif
#ifdef USE_INDEXED144_VERTEX_INPUT
			indexed144_history_interp != 0u ? previous_tangent_attrib : tangent_attrib,
#endif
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
			instance_index, draw_call.multimesh_motion_vectors_previous_offset,
#ifdef USE_INSTANCE192_OUTPUT
			true,
#endif
			instances.data[instance_index].prev_transform,
#ifdef USE_DOUBLE_PRECISION
			instances.data[instance_index].prev_model_precision.xyz,
			scene_data_block.prev_data.inv_view_precision.xyz,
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
			scene_data_block.prev_data.time,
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
			instances.data[instance_index].compressed_aabb_position_pad.xyz,
			instances.data[instance_index].compressed_aabb_size_pad.xyz,
#if defined(NORMAL_USED) || defined(TANGENT_USED)
			axis_tangent_attrib,
#ifdef USE_INDEXED144_VERTEX_INPUT
			tangent_attrib,
#endif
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
			instance_index, draw_call.multimesh_motion_vectors_current_offset,
#ifdef USE_INSTANCE192_OUTPUT
			false,
#endif
			instances.data[instance_index].transform,
#ifdef USE_DOUBLE_PRECISION
			instances.data[instance_index].model_precision.xyz,
			scene_data_block.data.inv_view_precision.xyz,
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
			scene_data_block.data.time,
			screen_position);
}

#[fragment]

#version 450

#define WATER_FRAGMENT_STAGE

#VERSION_DEFINES

#extension GL_EXT_control_flow_attributes : enable

#ifdef WATER_SUBGROUP_ELECT
#extension GL_KHR_shader_subgroup_basic : require
#endif

#define SHADER_IS_SRGB false
#define SHADER_SPACE_FAR 0.0

#ifdef SHADOW_PASS
#define IN_SHADOW_PASS true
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

#if defined(MODE_WATER_EARLY_Z) && defined(WATER_EARLY_Z_ELIGIBLE) && !defined(UBERSHADER)
#define WATER_EARLY_Z
layout(early_fragment_tests) in;
#endif

#if defined(SHADOW_PASS) && !defined(MODE_DUAL_PARABOLOID) && !defined(MODE_RENDER_MATERIAL) && !defined(UBERSHADER) && !defined(USE_INSTANCE192_OUTPUT) && !defined(ALPHA_SCISSOR_USED) && !defined(ALPHA_HASH_USED) && !defined(ALPHA_ANTIALIASING_EDGE_USED) && !defined(USE_OPAQUE_PREPASS) && !defined(FRAGMENT_DISCARD_USED) && !defined(FRAGMENT_DEPTH_USED)
#define ANGE_SHADOW_DEPTH_ONLY
#endif

#if defined(VIEW_USED) || defined(LIGHT_VERTEX_USED) || (!defined(MODE_RENDER_DEPTH) && !defined(MODE_GBUFFER) && !defined(MODE_RSM) && !defined(MODE_UNSHADED))
#define ANGE_FRAG_NEEDS_VIEW
#endif

#if defined(INV_VIEW_MATRIX_USED) || defined(ALPHA_HASH_USED) || defined(MODE_VOXEL_CAPTURE) || defined(MODE_RSM) || (!defined(MODE_RENDER_DEPTH) && !defined(MODE_GBUFFER) && !defined(MODE_UNSHADED))
#define ANGE_FRAG_NEEDS_INV_VIEW_MATRIX
#endif

#if defined(FRAGMENT_MODEL_MATRIX_USED) || defined(FRAGMENT_MODEL_NORMAL_MATRIX_USED) || defined(FRAGMENT_INV_MODEL_MATRIX_USED) || defined(ALPHA_HASH_USED)
#define ANGE_FRAG_NEEDS_MODEL_MATRIX
#endif

#if defined(VIEW_MATRIX_USED) || defined(NODE_POSITION_VIEW_USED) || (!defined(MODE_RENDER_DEPTH) && !defined(MODE_GBUFFER) && !defined(MODE_RSM) && !defined(MODE_UNSHADED))
#define ANGE_FRAG_NEEDS_VIEW_MATRIX
#endif

/* Varyings */

#if defined(USE_INDEXED144_VERTEX_INPUT) && defined(MODE_RENDER_MOTION_VECTORS)
layout(location = 10) in flat uint indexed144_history_interp;
#endif
#ifdef USE_INSTANCE192_OUTPUT
layout(location = 10) in flat uvec2 instance192_interp;
#endif

#ifndef ANGE_SHADOW_DEPTH_ONLY
layout(location = 11) in flat uint instance_index_interp;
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

float scene_time;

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
#elif defined(MODE_COMPACT)
layout(location = 0) out vec4 compact_out;
#elif defined(MODE_RSM)

layout(location = 0) out vec4 rsm_flux_out;
layout(location = 1) out vec4 rsm_normal_out;

#elif defined(MODE_WATER_PREPASS)
layout(location = 0) out float water_pre_depth;
layout(location = 1) out vec4 water_pre_normal_rough;
#ifdef WATER_INDIRECT
layout(set = 1, binding = 54, std430) restrict buffer ReflectionDispatch {
	uint x, y, z, groups_x;
}
reflection_dispatch;
#endif
#elif defined(MODE_GBUFFER)

layout(location = 0) out vec4 frag_color;
#ifdef WRITE_REACTIVE
layout(location = 1) out vec2 reactive_coverage;
#endif
layout(location = 1) out vec4 gbuf0_out;
layout(location = 2) out vec4 gbuf1_out;
layout(location = 3) out vec4 gbuf2_out;
#ifdef HAS_GBUF_DEPTH_OUT
layout(location = 4) out float gbuf_depth_out;
#endif

#else

layout(location = 0) out vec4 frag_color;
#ifdef WRITE_REACTIVE
layout(location = 1) out vec2 reactive_coverage;
#endif
#ifdef SEPARATE_TRANSLUCENCY
layout(location = 1) out vec4 trans_modulate;
#endif
#ifdef WRITE_FOG_MASK
layout(location = 1) out float fog_eligibility;
#endif

#endif

#include "../scene_forward_aa_inc.glsl"

vec3 ange_inv_view_point(vec3 p) {
	vec4 r0 = scene_data.inv_view_matrix[0];
	vec4 r1 = scene_data.inv_view_matrix[1];
	vec4 r2 = scene_data.inv_view_matrix[2];
	return vec3(dot(r0.xyz, p) + r0.w, dot(r1.xyz, p) + r1.w, dot(r2.xyz, p) + r2.w);
}

vec3 ange_inv_view_dir(vec3 d) {
	return vec3(
			dot(scene_data.inv_view_matrix[0].xyz, d),
			dot(scene_data.inv_view_matrix[1].xyz, d),
			dot(scene_data.inv_view_matrix[2].xyz, d));
}

vec3 ange_view_dir(vec3 d) {
	return vec3(
			dot(scene_data.view_matrix[0].xyz, d),
			dot(scene_data.view_matrix[1].xyz, d),
			dot(scene_data.view_matrix[2].xyz, d));
}

mat4 ange_get_inv_view_matrix() {
	return transpose(mat4(scene_data.inv_view_matrix[0],
			scene_data.inv_view_matrix[1],
			scene_data.inv_view_matrix[2],
			vec4(0.0, 0.0, 0.0, 1.0)));
}

mat4 ange_get_view_matrix() {
	return transpose(mat4(scene_data.view_matrix[0],
			scene_data.view_matrix[1],
			scene_data.view_matrix[2],
			vec4(0.0, 0.0, 0.0, 1.0)));
}

#if !defined(MODE_RENDER_DEPTH) && !defined(MODE_UNSHADED) && !defined(MODE_GBUFFER) && !defined(MODE_RSM)

#if !defined(SPECULAR_DISABLED) && !defined(SPECULAR_SCHLICK_GGX) && !defined(SPECULAR_TOON)
#define SPECULAR_SCHLICK_GGX
#endif

#include "../scene_forward_lights_inc.glsl"
#include "gi_sample_inc.glsl"
#include "local_reflection_inc.glsl"
#include "pvsc_sample_inc.glsl"
#ifdef SINGLE_LAYER_WATER
#include "water_inc.glsl"
#endif

#endif

#if !defined(MODE_RENDER_DEPTH) && !defined(MODE_RSM) && !defined(MODE_RENDER_MOTION_VECTORS) && !defined(MODE_WATER_PREPASS) && (!defined(MODE_GBUFFER) || defined(MODE_UNSHADED) || defined(EMISSION_USED) || defined(USE_MULTIVIEW))
#ifdef FOG_DISABLED
#define SKY_RADIANCE_SAMPLE_ONLY
#endif
#include "../environment/mobile_fog_transport_inc.glsl"
#ifdef FOG_DISABLED
#undef SKY_RADIANCE_SAMPLE_ONLY
#endif
#ifndef FOG_DISABLED
#define ANGE_SCENE_INLINE_FOG_FUNCS
#include "native_local_fog_inc.glsl"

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
		float y = dot(scene_data_block.data.inv_view_matrix[1].xyz, vertex) + scene_data_block.data.inv_view_matrix[1].w;
		float y_dist = y - scene_data_block.data.fog_height;
		float vfog_amount = 1.0 - exp(min(0.0, y_dist * scene_data_block.data.fog_height_density));
		fog_amount = max(vfog_amount, fog_amount);
	}

	return hvec4(fog_color, fog_amount);
}

#endif
#endif

#if !defined(MODE_RENDER_DEPTH) && !defined(MODE_RSM) && !defined(MODE_RENDER_MOTION_VECTORS) && !defined(MODE_WATER_PREPASS) && (!defined(MODE_GBUFFER) || defined(MODE_UNSHADED) || defined(EMISSION_USED) || defined(USE_MULTIVIEW))
#define ANGE_SCENE_INLINE_CAMERA_WATER
#include "camera_water_inc.glsl"
#endif
#if !defined(MODE_RENDER_DEPTH) && !defined(MODE_RSM) && !defined(MODE_RENDER_MOTION_VECTORS) && (!defined(MODE_WATER_PREPASS) || defined(SINGLE_LAYER_WATER)) && !defined(MODE_UNSHADED)
#if defined(MODE_GBUFFER) && !defined(SINGLE_LAYER_WATER)
#define ANGE_WATER_RECEIVER_WET_ONLY
#endif
#include "water_receiver_inc.glsl"
#if defined(MODE_GBUFFER) && !defined(SINGLE_LAYER_WATER)
#undef ANGE_WATER_RECEIVER_WET_ONLY
#endif
#endif
void main() {
#ifndef ANGE_SHADOW_DEPTH_ONLY
	uint instance_index = instance_index_interp;
	scene_time = scene_data_block.data.time;
#ifdef USE_INSTANCE192_OUTPUT
	if (instance192_discard_face(MATERIAL_FRONT_FACING)) {
		discard;
	}
#elif defined(UBERSHADER)
	bool front_facing = MATERIAL_FRONT_FACING;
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
	vec3 view_highp = projection_matrix[3][3] > 0.5 ? vec3(0, 0, 1) : -normalize(vertex_interp - eye_offset);
#endif
#else
	vec3 eye_offset = vec3(0.0, 0.0, 0.0);
#ifdef ANGE_FRAG_NEEDS_VIEW
	vec3 view_highp = projection_matrix[3][3] > 0.5 ? vec3(0, 0, 1) : -normalize(vertex_interp);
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
#if defined(PREMUL_ALPHA_USED) || defined(SINGLE_LAYER_WATER)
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
	if (MATERIAL_FRONT_FACING == bool(scene_data.flags & SCENE_DATA_FLAGS_IN_REFLECTION_PROBE)) {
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

#ifdef ANGE_FRAG_NEEDS_MODEL_MATRIX
#ifdef USE_INSTANCE192_OUTPUT
	Instance192Record instance192_record = instance192_read(instance192_interp.x, false);
	mat4 read_model_matrix = instance192_record.model;
#else
	mat4 read_model_matrix = transpose(mat4(instances.data[instance_index].transform[0],
			instances.data[instance_index].transform[1],
			instances.data[instance_index].transform[2],
			vec4(0.0, 0.0, 0.0, 1.0)));
#endif
#endif

#ifdef LIGHT_VERTEX_USED
	vec3 light_vertex = vertex;
#endif

#ifdef FRAGMENT_MODEL_NORMAL_MATRIX_USED
#ifdef USE_INSTANCE192_OUTPUT
	mat3 model_normal_matrix = instance192_record.normal;
#else
	mat3 model_normal_matrix;
	if (bool(instances.data[instance_index].flags & INSTANCE_FLAGS_NON_UNIFORM_SCALE)) {
		model_normal_matrix = transpose(inverse(mat3(read_model_matrix)));
	} else {
		model_normal_matrix = mat3(read_model_matrix);
	}
#endif
#endif

#ifdef FRAGMENT_INV_MODEL_MATRIX_USED
#ifdef USE_INSTANCE192_OUTPUT
	mat4 read_inv_model_matrix = instance192_record.inverse_model;
#else
	mat4 read_inv_model_matrix = inverse(read_model_matrix);
#endif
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
	vec3 voxel_world_pos = ange_inv_view_point(vertex_interp);
	vec3 voxel_flat_raw = cross(dFdx(voxel_world_pos), dFdy(voxel_world_pos));
	float voxel_flat_len2 = dot(voxel_flat_raw, voxel_flat_raw);
	int voxel_dom_axis = voxel_axis(voxel_flat_raw);
	int voxel_view_axis = voxel_axis(vec3(scene_data.inv_view_matrix[0].z, scene_data.inv_view_matrix[1].z, scene_data.inv_view_matrix[2].z));
	if (voxel_dom_axis != voxel_view_axis || voxel_flat_len2 <= 0.0) {
		voxel_dummy = 0.0;
		return;
	}
#endif

#if defined(MODE_WATER_PREPASS) || defined(MODE_WATER_UNDERSIDE)
	const bool water_prepass = true;
#else
	const bool water_prepass = false;
#endif
#ifdef SINGLE_LAYER_WATER
	vec4 water_hit = vec4(0.0);
	float water_opaque_z = 0.0;
	vec3 water_transmission_highp = vec3(0.0);
	vec3 water_scattering_highp = vec3(0.0);
#if !defined(MODE_GBUFFER) && !defined(MODE_RSM) && !defined(MODE_RENDER_DEPTH) && !defined(MODE_UNSHADED)
#ifdef MODE_WATER_PREPASS
	float opaque_depth;
	ivec2 wp_hiz_sz = max(ivec2(scene_data.viewport_size) / 2, ivec2(1));
	if (abs(ange_unified.water_tier_flags.z - 0.5) < 0.001 && wp_hiz_sz * 2 == ivec2(scene_data.viewport_size + 0.5)) {
		// Exact 1:1 texel match between water prepass and water_hiz mip 0: one quad-uniform
		// textureGather provides both Early-Z discard before #CODE : FRAGMENT and per-pixel opaque_depth.
		ivec2 wp_px = ivec2(gl_FragCoord.xy);
		vec2 wp_quad_uv = (vec2(wp_px & ~1) + vec2(1.0)) / vec2(wp_hiz_sz);
		vec4 wp_qz = textureGather(sampler2D(water_hiz, SAMPLER_NEAREST_CLAMP), wp_quad_uv, 0);
		float wp_vz = -vertex.z;
		float wp_dz_dx = dFdx(wp_vz);
		float wp_dz_dy = dFdy(wp_vz);
		vec2 wp_qpos = vec2(wp_px & 1) - 0.5;
		float wp_z_center = wp_vz - wp_qpos.x * wp_dz_dx * sign(dFdx(gl_FragCoord.x)) - wp_qpos.y * wp_dz_dy * sign(dFdy(gl_FragCoord.y));
		float wp_quad_min_z = wp_z_center - 0.5 * (abs(wp_dz_dx) + abs(wp_dz_dy)) - 1e-3;
		if (max(max(wp_qz.x, wp_qz.y), max(wp_qz.z, wp_qz.w)) <= wp_quad_min_z) {
			discard;
		}
		// textureGather order: w=(0,0), z=(1,0), x=(0,1), y=(1,1)
		vec2 wp_row = (wp_px.y & 1) == 0 ? wp_qz.wz : wp_qz.xy;
		opaque_depth = (wp_px.x & 1) == 0 ? wp_row.x : wp_row.y;
	} else {
		opaque_depth = textureLod(sampler2D(water_hiz, SAMPLER_NEAREST_CLAMP), water_project(vertex), 0.0).r;
	}
#elif defined(MODE_WATER_UNDERSIDE)
#ifdef MODE_WATER_SUBPASS
	{
		float sub_z = subpassLoad(water_depth_in).r;
		float vis = (sub_z > gl_FragCoord.z) ? 0.0 : 1.0;
		float row_vis = min(vis + abs(dFdxFine(vis)), 1.0);
		if (row_vis + abs(dFdyFine(row_vis)) <= 0.0) {
			discard;
		}
	}
#else
	if ((draw_call.uv_offset_or_receiver_slot & 3u) != 0u) {
		// Quad-uniform Early-Z before #CODE : FRAGMENT skips water underside + terrain_water
		// shader evaluation behind opaque underwater geometry (rocks, pier, seabed) with exact dFdx/dFdy.
		ivec2 wd_px = ivec2(gl_FragCoord.xy);
		vec2 wd_quad_uv = (vec2(wd_px & ~1) + vec2(1.0)) / scene_data.viewport_size;
		vec4 wd_qz = textureGather(sampler2D(water_opaque_depth, SAMPLER_NEAREST_CLAMP), wd_quad_uv, 0);
		float wd_ddx = dFdx(gl_FragCoord.z);
		float wd_ddy = dFdy(gl_FragCoord.z);
		vec2 wd_qpos = vec2(wd_px & 1) - 0.5;
		float wd_z_center = gl_FragCoord.z - wd_qpos.x * wd_ddx * sign(dFdx(gl_FragCoord.x)) - wd_qpos.y * wd_ddy * sign(dFdy(gl_FragCoord.y));
		float wd_quad_max_z = wd_z_center + 0.5 * (abs(wd_ddx) + abs(wd_ddy)) + 1e-5;
		if (min(min(wd_qz.x, wd_qz.y), min(wd_qz.z, wd_qz.w)) > wd_quad_max_z) {
			discard;
		}
	}
#endif
#elif defined(MODE_WATER_SUBPASS)
#ifdef WATER_EARLY_Z
	water_hit = water_opaque_hit_z(screen_uv, subpassLoad(water_depth_in).r);
#else
	{
		// Quad-uniform Early-Z over tile-local subpass depth: discards fully occluded 2x2 quads
		// before #CODE : FRAGMENT while preserving exact dFdx/dFdy for every partially visible quad.
		float sub_z = subpassLoad(water_depth_in).r;
		float vis = (sub_z > gl_FragCoord.z) ? 0.0 : 1.0;
		float row_vis = min(vis + abs(dFdxFine(vis)), 1.0);
		if (row_vis + abs(dFdyFine(row_vis)) <= 0.0) {
			discard;
		}
		water_hit = water_opaque_hit_z(screen_uv, sub_z);
	}
#endif
#else
	if ((draw_call.uv_offset_or_receiver_slot & 3u) != 0u) {
#ifdef WATER_EARLY_Z
		water_opaque_z = texelFetch(sampler2D(water_opaque_depth, SAMPLER_NEAREST_CLAMP), ivec2(gl_FragCoord.xy), 0).r;
#else
		// Software quad-uniform Early-Z for SINGLE_LAYER_WATER (whose shoreline discard
		// disables hardware Early-Z/LRZ on mobile TBDR GPUs). Gathering all four opaque depths
		// of the 2x2 quad and testing against the quad-uniform maximum fragment depth guarantees
		// all 4 lanes take discard identically, preserving exact dFdx/dFdy on every visible pixel.
		ivec2 wd_px = ivec2(gl_FragCoord.xy);
		vec2 wd_quad_uv = (vec2(wd_px & ~1) + vec2(1.0)) / scene_data.viewport_size;
		vec4 wd_qz = textureGather(sampler2D(water_opaque_depth, SAMPLER_NEAREST_CLAMP), wd_quad_uv, 0);
		float wd_ddx = dFdx(gl_FragCoord.z);
		float wd_ddy = dFdy(gl_FragCoord.z);
		vec2 wd_qpos = vec2(wd_px & 1) - 0.5;
		float wd_z_center = gl_FragCoord.z - wd_qpos.x * wd_ddx * sign(dFdx(gl_FragCoord.x)) - wd_qpos.y * wd_ddy * sign(dFdy(gl_FragCoord.y));
		float wd_quad_max_z = wd_z_center + 0.5 * (abs(wd_ddx) + abs(wd_ddy)) + 1e-5;
		if (min(min(wd_qz.x, wd_qz.y), min(wd_qz.z, wd_qz.w)) > wd_quad_max_z) {
			discard;
		}
		// textureGather order: w=(0,0), z=(1,0), x=(0,1), y=(1,1)
		vec2 wd_row = (wd_px.y & 1) == 0 ? wd_qz.wz : wd_qz.xy;
		water_opaque_z = (wd_px.x & 1) == 0 ? wd_row.x : wd_row.y;
#endif
		water_hit = water_opaque_hit_z(screen_uv, water_opaque_z);
	}
#endif
#endif
#endif
	{
#ifdef ANGE_FRAG_NEEDS_INV_VIEW_MATRIX
#define inv_view_matrix ange_get_inv_view_matrix()
#endif
#ifdef ANGE_FRAG_NEEDS_VIEW_MATRIX
#define read_view_matrix ange_get_view_matrix()
#endif
#CODE : FRAGMENT
#ifdef inv_view_matrix
#undef inv_view_matrix
#endif
#ifdef read_view_matrix
#undef read_view_matrix
#endif
	}

#ifdef MODE_WATER_UNDERSIDE
#if defined(SINGLE_LAYER_WATER) && !defined(MODE_UNSHADED)
	float wu_len2 = dot(vertex, vertex);
	float wu_inv = inversesqrt(max(wu_len2, 1e-20));
	vec3 wu_ray_dir = vertex * wu_inv;
	CameraWaterTransport path = camera_water_transport_ray(vertex, wu_ray_dir, wu_len2 * wu_inv, false);
	float coverage = premul_alpha_highp * path.coverage;
	if (coverage <= 0.0) {
		discard;
	}
	vec3 interface_rgb = water_underside_ray(vertex, wu_ray_dir, normal_highp);
	vec3 lit = camera_water_color(interface_rgb, path) / float(sc_luminance_multiplier());
	vec3 underside = scene_rec709_to_working(camera_water_lens_with_d(lit, path.water_d), scene_data.flags);
	frag_color = vec4(clamp(underside * view_pre_exposure(int(ViewIndex)), vec3(0.0), vec3(65000.0)) * coverage, coverage);
#ifdef WRITE_REACTIVE
	float reactive = instances.data[instance_index].material_reactive;
	reactive_coverage = vec2(clamp(reactive >= 0.0 ? reactive : coverage, 0.0, 1.0), 0.0);
#endif
#else
	discard;
#endif
#elif defined(MODE_WATER_PREPASS)
#if defined(SINGLE_LAYER_WATER) && !defined(MODE_UNSHADED)
	if (-vertex.z >= opaque_depth || premul_alpha_highp <= 0.0) {
		discard;
	}
	// Encode per-draw lake-PPR eligibility in the sign of R32F water_pre_depth so
	// water_reflect_trace / water_reflect_denoise can skip redundant SSR/RT on PPR-covered interiors.
#ifdef WATER_INDIRECT
	// Late depth rejection can only cause extra work. Any stored sample enables both passes.
#ifdef WATER_SUBGROUP_ELECT
	if (!gl_HelperInvocation && subgroupElect())
#endif
	{
		atomicOr(reflection_dispatch.x, reflection_dispatch.groups_x);
	}
#endif
	float wp_z = max(gl_FragCoord.z, 1e-7);
	water_pre_depth = (draw_call.uv_offset_or_receiver_slot & 8u) != 0u ? -wp_z : wp_z;
	// Half-resolution reflection rays trace along a macro-stabilized water normal so high-frequency
	// capillary chop does not Nyquist-alias across 2x2 texels; full-resolution water_sample_reflection
	// reapplies the fine (world_n - ambient_n) parallax, while damped-out ripple energy widens lobe roughness.
	vec3 wp_geo_n = normalize(normal_interp);
	vec3 wp_trace_n = normalize(mix(wp_geo_n, normal_highp, 0.28));
	float wp_ripple_var = max(0.0, 1.0 - dot(wp_geo_n, normal_highp));
	float wp_rough = clamp(sqrt(roughness_highp * roughness_highp + wp_ripple_var * 1.4), roughness_highp, 0.35);
	water_pre_normal_rough = vec4(normalize(ange_inv_view_dir(wp_trace_n)), wp_rough);
#else
	discard;
#endif
#else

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
#ifdef SINGLE_LAYER_WATER
	hvec3 water_transmission = hvec3(water_transmission_highp);
	hvec3 water_scattering = hvec3(water_scattering_highp);
#endif
	hvec4 fog = hvec4(fog_highp);
#ifdef ANGE_SCENE_INLINE_FOG_FUNCS
	AirSegment native_height_fog = air_identity();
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
#ifdef USE_INSTANCE192_OUTPUT
	vec3 object_pos = (instance192_record.inverse_model * ange_get_inv_view_matrix() * vec4(vertex, 1.0)).xyz;
#else
	vec3 object_pos = (inverse(read_model_matrix) * ange_get_inv_view_matrix() * vec4(vertex, 1.0)).xyz;
#endif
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
	vec3 n = normalize(ange_inv_view_dir(vec3(normal_interp)));
	vec3 flat_n = voxel_flat_raw * inversesqrt(voxel_flat_len2);
	int axis = voxel_dom_axis;
	{
		n = dot(n, flat_n) < 0.0 ? -flat_n : flat_n;
		vec3 point = (world_pos - voxel_params.origin_scale.xyz) * voxel_params.origin_scale.w;
		// Put a surface on a cell boundary on the solid side of that boundary.
		ivec3 cell = ivec3(floor(point - n * 0.02));
		if (inside_voxels(cell) && (voxel_params.dirty_bmin.w == 0u || voxel_dirty_brick(uvec3(cell >> 2)))) {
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
			uint flux = packUnorm4x8(vec4(sqrt(clamp(source / 64.0, 0.0, 1.0)), 0.0));
			// Bits 24..29 mark surfaces whose view-dependent radiance
			// must not be fed back into another specular reflection.
			bool glossy_source = float(roughness) < 0.55 || float(metallic) > 0.05;
#ifdef LIGHT_CLEARCOAT_USED
			glossy_source = glossy_source || clearcoat > half(0.01);
#endif
			int brick = voxel_brick_index(cell);
			uint bbit = 1u << (brick & 31);
			if ((atomicOr(voxels.words[VOXEL_BRICKS + (brick >> 5)], bbit) & bbit) == 0u && voxel_params.dirty_bmin.w == 0u) {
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
			atomicOr(voxels.words[VOXEL_LAYERS + slot], instances.data[instance_index].layer_mask);
			atomicMax(voxels.words[VOXEL_SURFACES + 2 * slot], (depth << 24u) | material);
			atomicMax(voxels.words[VOXEL_SURFACES + 2 * slot + 1], (depth << 24u) | flux);
		}
	}
	voxel_dummy = 0.0;
	return;
#elif defined(MODE_COMPACT)
	compact_out = vec4(ange_oct_pack_normal(normalize(ange_inv_view_dir(vec3(normal)))), clamp(roughness_highp, 0.0, 1.0), 1.0);
	return;
#elif defined(MODE_RSM)
	// Fast 128x128 Directional RSM Flux + World Normal capture for Real-Time Hybrid GI:
	vec3 world_rsm_n = vec3(0.0, 1.0, 0.0);
#ifdef NORMAL_USED
	world_rsm_n = normalize(ange_inv_view_dir(vec3(normal)));
#endif
	float cloud_T = scene_data.air.cloud_shadow_params.x == 2.0 ? sample_unified_cloud_transmittance(ange_inv_view_point(vertex), normalize(ange_inv_view_dir(vec3(0.0, 0.0, 1.0)))) : 1.0;
	rsm_flux_out = vec4(clamp(vec3(albedo), vec3(0.0), vec3(1.0)) * cloud_T, cloud_T);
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
		uvec2 decal_indices_gb = instances.data[instance_index].decals;
		uint instance_layer_mask_gb = instances.data[instance_index].layer_mask;
		for (uint i = 0; i < decal_count_gb; i++) {
			uint decal_index = (i > 3) ? ((decal_indices_gb.y >> ((i - 4) * 8)) & 0xFF) : ((decal_indices_gb.x >> (i * 8)) & 0xFF);
			if (decal_index == 0xFF) {
				break;
			}
			float decal_inv_ext_x = decals.data[decal_index].inv_extents.x;
			if (decal_inv_ext_x < 0.0) {
				break;
			}
			if (decal_inv_ext_x == 0.0) {
				continue;
			}
			vec3 uv_local = (decals.data[decal_index].xform * vec4(vertex, 1.0)).xyz;
			if (any(lessThan(uv_local, vec3(0.0, -1.0, 0.0))) || any(greaterThan(uv_local, vec3(1.0)))) {
				continue;
			}
			if (!bool(decals.data[decal_index].mask & instance_layer_mask_gb)) {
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
				vec4 decal_emission = sc_decal_use_mipmaps()
						? textureGrad(sampler2D(decal_atlas_srgb, decal_sampler), uv_local.xz * decals.data[decal_index].emission_rect.zw + decals.data[decal_index].emission_rect.xy, ddx * decals.data[decal_index].emission_rect.zw, ddy * decals.data[decal_index].emission_rect.zw)
						: textureLod(sampler2D(decal_atlas_srgb, decal_sampler), uv_local.xz * decals.data[decal_index].emission_rect.zw + decals.data[decal_index].emission_rect.xy, 0.0);
#ifdef PREMUL_ALPHA_USED
				emission += hvec3(decal_emission.rgb * decals.data[decal_index].modulate.rgb * decals.data[decal_index].emission_energy * decal_emission.a * fade * float(alpha));
#else
				emission += hvec3(decal_emission.rgb * decals.data[decal_index].modulate.rgb * decals.data[decal_index].emission_energy * decal_emission.a * fade);
#endif
			}
		}
	}

#if defined(NORMAL_USED) && !defined(MODE_RENDER_DEPTH) && !defined(SINGLE_LAYER_WATER)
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
	// Bits 6..7 select a receiver layer mask. Bit 5 marks thin geometry.
	uint gbuf_flags = ANGE_GBUF_FLAG_VALID | (draw_call.uv_offset_or_receiver_slot << 6u);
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
#if defined(ALPHA_SCISSOR_USED) || defined(ALPHA_HASH_USED) || defined(LIGHT_BACKLIGHT_USED)
	gbuf_flags |= ANGE_GBUF_FLAG_THIN_GEOMETRY;
#endif

#ifdef MODE_UNSHADED
	vec3 unshaded_rgb = vec3(albedo);
#ifndef FOG_DISABLED
	if (scene_data.air.froxel_params.x > 0.0 && scene_data.height_fog.control.w > 0.0) {
		use_native_height_fog = true;
		native_height_fog = native_near_fog(vertex);
		if (scene_data.height_fog.options.z == 0.0 && !sc_disable_fog() && bool(scene_data.flags & SCENE_DATA_FLAGS_USE_FOG)) {
			fog = fog_process(vertex);
			native_height_fog = air_compose(native_height_fog, air_from_fog(vec4(vec3(fog.rgb) * float(fog.a) / max(scene_data.emissive_exposure_normalization, 1e-8), 1.0 - float(fog.a))));
		}
	} else if (ange_fwd_feature(FWD_NATIVE_HEIGHT_FOG) && scene_data.height_fog.options.z > 0.0) {
		use_native_height_fog = true;
		native_height_fog = air_from_fog(native_height_fog_process(vertex));
	} else if (!sc_disable_fog() && bool(scene_data.flags & SCENE_DATA_FLAGS_USE_FOG)) {
		fog = fog_process(vertex);
	}
	if (ange_fwd_feature(FWD_AERIAL_PERSPECTIVE) && native_ap_enabled()) {
		AirSegment ap = native_ap_process(vertex);
		if (!use_native_height_fog) {
			native_height_fog = air_from_fog(vec4(vec3(fog.rgb) * float(fog.a) / max(scene_data.emissive_exposure_normalization, 1e-8), 1.0 - float(fog.a)));
		}
		native_height_fog = air_compose(native_height_fog, ap);
		if (scene_data.aerial_perspective.z > 0.0) {
			native_height_fog = ap;
		}
		use_native_height_fog = true;
	}
	if (use_native_height_fog) {
		unshaded_rgb = unshaded_rgb * native_height_fog.transmittance + native_height_fog.inscatter * scene_data.emissive_exposure_normalization;
	} else {
		unshaded_rgb = mix(unshaded_rgb, vec3(fog.rgb), float(fog.a));
	}
#endif
	if (ange_fwd_feature(FWD_CAMERA_WATER)) {
		if (ange_unified.water_extinction.w != 0.) {
			CameraWaterTransport w = camera_water_transport_for(vertex, true);
			unshaded_rgb = mix(unshaded_rgb, camera_water_color(vec3(albedo), w), w.coverage);
			unshaded_rgb = camera_water_lens_with_d(unshaded_rgb, w.water_d);
		} else {
			unshaded_rgb = camera_water_lens(unshaded_rgb);
		}
	}
	unshaded_rgb = scene_rec709_to_working(unshaded_rgb, scene_data.flags);
	frag_color = vec4(unshaded_rgb / float(sc_luminance_multiplier()), float(alpha));
#ifdef WRITE_REACTIVE
	float mat_r_u = instances.data[instance_index].material_reactive;
	reactive_coverage = vec2(mat_r_u >= 0.0 ? clamp(mat_r_u, 0.0, 1.0) : clamp(float(alpha), 0.0, 1.0), 0.0);
#endif
	frag_color.rgb = clamp(frag_color.rgb * view_pre_exposure(int(ViewIndex)), vec3(0.0), vec3(65000.0));
	gbuf0_out = vec4(0.0, 0.0, 0.0, float(roughness));
	gbuf1_out = vec4(ange_oct_pack_normal(normalize(vec3(normal))), 0.0, 0.0);
	gbuf2_out = vec4(0.0); // Unshaded color is already complete.
#ifdef HAS_GBUF_DEPTH_OUT
	gbuf_depth_out = gl_FragCoord.z;
#endif
	return;
#else
	// Shaded surface: SceneColor stores exposed EMISSION (attenuated by fog transmittance if any),
	// so Subpass 1 additive lighting + fog inscatter sums to exact (EMISSION + L_lit) * T_fog + L_fog!
#ifdef EMISSION_USED
	const bool may_have_emission = true;
#else
	bool may_have_emission = decal_count_gb > 0u;
#endif
	vec3 exposed_em = vec3(0.0);
	if (may_have_emission) {
		exposed_em = vec3(emission) * scene_data.emissive_exposure_normalization;
		if (any(greaterThan(abs(exposed_em), vec3(0.0)))) {
			vec3 raw_exposed_em = exposed_em;
#ifdef ANGE_SCENE_INLINE_FOG_FUNCS
			if (!bool(scene_data.flags & SCENE_DATA_FLAGS_DUAL_SOURCE_FOG) && dot(exposed_em, exposed_em) > 1e-8) {
				vec3 fog_T = vec3(1.0);
				if (scene_data.air.froxel_params.x == 2.0 && scene_data.height_fog.control.w > 0.0) {
					fog_T = native_near_fog_transmittance(vertex);
					if (scene_data.height_fog.options.z == 0.0 && !sc_disable_fog() && bool(scene_data.flags & SCENE_DATA_FLAGS_USE_FOG)) {
						fog_T *= 1.0 - float(fog_process(vertex).a);
					}
				} else if (scene_data.height_fog.options.z > 0.0) {
					fog_T = vec3(native_height_fog_transmittance(vertex));
				} else if (!sc_disable_fog() && bool(scene_data.flags & SCENE_DATA_FLAGS_USE_FOG)) {
					fog_T = vec3(1.0 - float(fog_process(vertex).a));
				}
				if (native_ap_enabled()) {
					fog_T *= native_ap_process(vertex).transmittance;
				}
				float air_dbg = scene_data.aerial_perspective.z > 0.0 ? scene_data.aerial_perspective.z : scene_data.height_fog.options.y;
				if (air_dbg > 0.5) {
					fog_T = vec3(0.0);
				}
				exposed_em *= fog_T;
			}
#endif
#ifdef ANGE_SCENE_INLINE_CAMERA_WATER
			if (!bool(scene_data.flags & SCENE_DATA_FLAGS_DUAL_SOURCE_FOG) && ange_fwd_feature(FWD_CAMERA_WATER) && ange_unified.water_extinction.w != 0.0 && dot(raw_exposed_em, raw_exposed_em) > 1e-8) {
				CameraWaterTransport w = camera_water_transport_for(vertex, true);
				exposed_em = mix(exposed_em, raw_exposed_em * w.transmittance, w.coverage);
			}
#endif
			exposed_em = scene_rec709_to_working(exposed_em, scene_data.flags);
			exposed_em = clamp((exposed_em / float(sc_luminance_multiplier())) * view_pre_exposure(int(ViewIndex)), vec3(0.0), vec3(65000.0));
		}
	}
	frag_color = vec4(exposed_em, float(alpha));
#ifdef WRITE_REACTIVE
	float mat_r_g = instances.data[instance_index].material_reactive;
	reactive_coverage = vec2(mat_r_g >= 0.0 ? clamp(mat_r_g, 0.0, 1.0) : clamp(float(alpha), 0.0, 1.0), 0.0);
#endif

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

	if (ange_fwd_feature(FWD_WATER_WET) && ange_unified.water_tier_flags.w > 0.5) {
		vec3 wp_wet = ange_inv_view_point(vertex);
		vec2 wy = water_receiver_heights_at(wp_wet);
		if (wy.x > -1e4 && wy.y > wy.x && wp_wet.y > wy.x - 0.15 && wp_wet.y < wy.y + 0.28) {
			vec3 wet_base = vec3(albedo);
			float wet_rough = float(roughness);
			float wet_ny = 1.0;
#ifdef NORMAL_USED
			vec3 world_up_view = vec3(scene_data.inv_view_matrix[0].y, scene_data.inv_view_matrix[1].y, scene_data.inv_view_matrix[2].y);
#ifdef NORMAL_MAP_USED
			wet_ny = abs(dot(world_up_view, normalize(vec3(raw_geo_normal))));
#else
			wet_ny = abs(dot(world_up_view, vec3(geo_normal)));
#endif
#endif
			water_wet_material(wp_wet, wet_ny, wy, wet_base, wet_rough);
			albedo = hvec3(wet_base);
			roughness = half(wet_rough);
		}
	}

	gbuf0_out = vec4(clamp(vec3(albedo), vec3(0.0), vec3(1.0)), clamp(float(roughness), 0.0, 1.0));
	gbuf1_out = vec4(oct_n.x, oct_n.y, g1_b, float(shading_model) / 3.0);
	gbuf2_out = vec4(clamp(float(ao), 0.0, 1.0), g2_g, g2_b, float(gbuf_flags) / 255.0);
#ifdef HAS_GBUF_DEPTH_OUT
	gbuf_depth_out = gl_FragCoord.z;
#endif
	return;
#endif
#endif // MODE_GBUFFER

#if !defined(MODE_GBUFFER) && !defined(MODE_RSM)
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
#if defined(USE_INDEXED144_VERTEX_INPUT)
	if (indexed144_history_interp == 0u) {
		frag_color = vec4(0.0);
	}
#endif
#ifdef USE_INSTANCE192_OUTPUT
	if (!instance192_has_history(instance192_interp.y)) {
		frag_color = vec4(0.0);
	}
#endif
#else // !MODE_RENDER_MOTION_VECTORS
	/////////////////////// FORWARD / DEPTH / ESCAPE-HATCH PATH /////////////////////

#ifndef MODE_RENDER_DEPTH
	vec3 vertex_ddx = vec3(0.0);
	vec3 vertex_ddy = vec3(0.0);
#if !defined(USE_INSTANCE192_OUTPUT) && !defined(USE_INDEXED144_VERTEX_INPUT)
	if (sc_decals(8) > 0u || (sc_use_light_projector() && sc_projector_use_mipmaps() && (sc_omni_lights(8) | sc_spot_lights(8)) != 0u)) {
#else
	if (sc_use_light_projector() && sc_projector_use_mipmaps() && (sc_omni_lights(8) | sc_spot_lights(8)) != 0u) {
#endif
		vertex_ddx = dFdx(vertex);
		vertex_ddy = dFdy(vertex);
	}

#if !defined(USE_INSTANCE192_OUTPUT) && !defined(USE_INDEXED144_VERTEX_INPUT)
	uint decal_count = sc_decals(8);
	if (decal_count > 0u) {
		uvec2 decal_indices = instances.data[instance_index].decals;
		uint instance_layer_mask = instances.data[instance_index].layer_mask;
		for (uint i = 0; i < decal_count; i++) {
			uint decal_index = (i > 3) ? ((decal_indices.y >> ((i - 4) * 8)) & 0xFF) : ((decal_indices.x >> (i * 8)) & 0xFF);
			if (decal_index == 0xFF) {
				break;
			}
			float decal_inv_ext_x = decals.data[decal_index].inv_extents.x;
			if (decal_inv_ext_x < 0.0) {
				break;
			}
			if (decal_inv_ext_x == 0.0) {
				continue;
			}
			vec3 uv_local = (decals.data[decal_index].xform * vec4(vertex, 1.0)).xyz;
			if (any(lessThan(uv_local, vec3(0.0, -1.0, 0.0))) || any(greaterThan(uv_local, vec3(1.0)))) {
				continue;
			}
			if (!bool(decals.data[decal_index].mask & instance_layer_mask)) {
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
				vec4 decal_emission = sc_decal_use_mipmaps()
						? textureGrad(sampler2D(decal_atlas_srgb, decal_sampler), uv_local.xz * decals.data[decal_index].emission_rect.zw + decals.data[decal_index].emission_rect.xy, ddx * decals.data[decal_index].emission_rect.zw, ddy * decals.data[decal_index].emission_rect.zw)
						: textureLod(sampler2D(decal_atlas_srgb, decal_sampler), uv_local.xz * decals.data[decal_index].emission_rect.zw + decals.data[decal_index].emission_rect.xy, 0.0);
#ifdef PREMUL_ALPHA_USED
				emission += hvec3(decal_emission.rgb * decals.data[decal_index].modulate.rgb * decals.data[decal_index].emission_energy * decal_emission.a * fade * float(alpha));
#else
				emission += hvec3(decal_emission.rgb * decals.data[decal_index].modulate.rgb * decals.data[decal_index].emission_energy * decal_emission.a * fade);
#endif
			}
		}
	}
#endif // !USE_INSTANCE192_OUTPUT && !USE_INDEXED144_VERTEX_INPUT
#endif

#if defined(NORMAL_USED) && !defined(MODE_RENDER_DEPTH) && !defined(SINGLE_LAYER_WATER)
	if (sc_scene_roughness_limiter_enabled()) {
		vec3 dn = vec3(normal);
		vec3 dndu = dFdx(dn), dndv = dFdy(dn);
		half roughness2 = roughness * roughness;
		half variance = half(scene_data.roughness_limiter_amount) * half(dot(dndu, dndu) + dot(dndv, dndv));
		half kernelRoughness2 = min(half(2.0) * variance, half(scene_data.roughness_limiter_limit));
		roughness = sqrt(min(half(1.0), roughness2 + kernelRoughness2));
	}
#endif

#ifndef MODE_RENDER_DEPTH
	if (bool(scene_data.flags & SCENE_DATA_FLAGS_WORKING_ACESCG)) {
		albedo = hvec3(max(SCENE_REC709_TO_AP1 * vec3(albedo), vec3(0.0)));
		emission = hvec3(max(SCENE_REC709_TO_AP1 * vec3(emission), vec3(0.0)));
	}
#endif

	hvec3 indirect_specular_light = hvec3(0.0);
	hvec3 direct_specular_light = hvec3(0.0);
	hvec3 diffuse_light = hvec3(0.0);
	hvec3 ambient_light = hvec3(0.0);

#ifndef MODE_UNSHADED
	vec3 exposed_emission = vec3(emission) * scene_data.emissive_exposure_normalization;
#endif

#if !defined(MODE_RENDER_DEPTH) && !defined(MODE_UNSHADED)
#if defined(USE_INSTANCE192_OUTPUT) && !defined(USE_SHADOW_TO_OPACITY)
#if !defined(AMBIENT_LIGHT_DISABLED) && defined(USE_RADIANCE_OCTMAP_ARRAY)
#ifdef BENT_NORMAL_MAP_USED
	hvec3 premul_indirect_normal = bent_normal_vector;
#else
	hvec3 premul_indirect_normal = normal;
#endif
	float premul_ref_lod = 0.0;
#ifndef SINGLE_LAYER_WATER
	if (sc_scene_use_reflection_cubemap()) {
		hvec3 premul_ref_vec = reflect(-view, premul_indirect_normal);
		premul_ref_vec = mix(premul_ref_vec, premul_indirect_normal, roughness * roughness);
		vec3 premul_rad_ref = scene_data.radiance_inverse_xform * vec3(premul_ref_vec);
		premul_ref_lod = vec3_to_oct_lod(dFdx(premul_rad_ref), dFdy(premul_rad_ref), scene_data_block.data.radiance_pixel_size);
	}
#endif
#ifndef USE_LIGHTMAP
	float premul_ambient_lod = 0.0;
	if (bool(scene_data.flags & SCENE_DATA_FLAGS_USE_AMBIENT_LIGHT) && sc_scene_use_ambient_cubemap()) {
#ifdef SINGLE_LAYER_WATER
		vec3 premul_ambient_dir = scene_data.radiance_inverse_xform * normalize(normal_interp);
#else
		vec3 premul_ambient_dir = scene_data.radiance_inverse_xform * vec3(premul_indirect_normal);
#endif
		premul_ambient_lod = vec3_to_oct_lod(dFdx(premul_ambient_dir), dFdy(premul_ambient_dir), scene_data_block.data.radiance_pixel_size);
	}
#endif
#endif // !AMBIENT_LIGHT_DISABLED && USE_RADIANCE_OCTMAP_ARRAY
#ifdef PREMUL_ALPHA_USED
	if (premul_alpha > half(0.001)) {
#else
	if (alpha > half(0.001)) {
#endif
#endif
		vec3 world_pos_fwd = vec3(0.0);
		if (ange_fwd_feature(FWD_CAPSULE_AO) || ange_world_gi_enabled() || ange_screen_gi_enabled() || ange_voxel_lobe_c0_enabled() || ange_fwd_feature(FWD_PROBE_VOXEL_FALLBACK) || ange_fwd_feature(FWD_WORLD_REFLECTIONS) || ange_fwd_feature(FWD_WATER_RECEIVER)) {
			world_pos_fwd = ange_inv_view_point(vertex);
		}
		vec3 world_n_fwd = normalize(ange_inv_view_dir(vec3(normal)));
#ifdef SINGLE_LAYER_WATER
		// The water column sees a hemisphere about the geometric surface. Keep
		// the ripple normal for the specular path, including the reflected ray.
		vec3 geo_view_n = normalize(normal_interp);
		vec3 ambient_n_fwd = normalize(ange_inv_view_dir(geo_view_n));
#else
	vec3 ambient_n_fwd = world_n_fwd;
#endif
		vec4 rough_surface = vec4(0.0);
		float material_ao_fwd = float(ao);
		float capsule_ao_fwd = ange_fwd_feature(FWD_CAPSULE_AO) ? ange_eval_capsule_ambient_ao(world_pos_fwd, ambient_n_fwd) : 1.0;

#ifndef AMBIENT_LIGHT_DISABLED
#ifdef BENT_NORMAL_MAP_USED
		hvec3 indirect_normal = bent_normal_vector;
#else
		hvec3 indirect_normal = normal;
#endif

#ifndef SINGLE_LAYER_WATER
		if (sc_scene_use_reflection_cubemap()) {
			hvec3 ref_vec = reflect(-view, indirect_normal);
			ref_vec = mix(ref_vec, indirect_normal, roughness * roughness);
			half horizon = min(half(1.0) + dot(ref_vec, indirect_normal), half(1.0));
			ref_vec = hvec3(scene_data.radiance_inverse_xform * vec3(ref_vec));
#ifdef USE_RADIANCE_OCTMAP_ARRAY
			float lod;
			half blend = half(modf(float(sqrt(roughness)) * MAX_ROUGHNESS_LOD, lod));
#if defined(USE_INSTANCE192_OUTPUT) && !defined(USE_SHADOW_TO_OPACITY)
			float ref_lod = premul_ref_lod;
#else
			float ref_lod = vec3_to_oct_lod(dFdx(vec3(ref_vec)), dFdy(vec3(ref_vec)), scene_data_block.data.radiance_pixel_size);
#endif
			hvec3 indirect_sample_a = hvec3(sample_sky_radiance(vec3(ref_vec), float(lod), ref_lod).rgb);
			hvec3 indirect_sample_b = hvec3(sample_sky_radiance(vec3(ref_vec), min(float(lod) + 1.0, MAX_ROUGHNESS_LOD), ref_lod).rgb);
			indirect_specular_light = mix(indirect_sample_a, indirect_sample_b, blend);
#else
			float lod = float(sqrt(roughness)) * MAX_ROUGHNESS_LOD;
			indirect_specular_light = hvec3(sample_sky_radiance(vec3(ref_vec), 0.0, lod).rgb);
#endif
			if (scene_data.sky_capture_data.x == 0.0) {
				indirect_specular_light *= REFLECTION_MULTIPLIER;
			}
			indirect_specular_light *= half(scene_data.IBL_exposure_normalization) * horizon * horizon * half(scene_data.ambient_light_color_energy.a);
		} else {
			indirect_specular_light = hvec3(ange_unified.flat_reflection.rgb);
		}

#if defined(CUSTOM_RADIANCE_USED)
		indirect_specular_light = mix(indirect_specular_light, custom_radiance.rgb, custom_radiance.a);
#endif
#endif // !SINGLE_LAYER_WATER

#ifndef USE_LIGHTMAP
#ifdef SINGLE_LAYER_WATER
		if (ange_world_gi_enabled() || (ange_voxel_lobe_c0_enabled() && !bool(scene_data.flags & SCENE_DATA_FLAGS_IN_REFLECTION_PROBE))) {
			// Lightweight water ambient GI: sample Cascade 0 upward voxel lobe when inside
			// (preserving indoor/cave sky visibility and bounce), otherwise Cascade 1 L0.
			vec3 gi_irr_w = vec3(0.0);
			float gi_sky_vis_w = 1.0;
			vec4 gi_ap_w = vec4(0.0);
			bool gi_hit_w = false;
			if (ange_voxel_lobe_c0_enabled()) {
				vec4 orig0 = ange_unified.gi_cascade_origin_inv_step[0];
				vec3 q0 = (world_pos_fwd + ambient_n_fwd * (ange_unified.gi_cascade_scroll_offset[0].w * 0.42) - orig0.xyz) * orig0.w;
				if (all(greaterThanEqual(q0, vec3(1.0))) && all(lessThan(q0, vec3(31.0, 15.0, 31.0)))) {
					vec3 ql = clamp((world_pos_fwd + ambient_n_fwd * 0.6 - orig0.xyz) * orig0.w, vec3(0.5), vec3(31.5, 15.5, 31.5));
					int face_y = 2 + int(ambient_n_fwd.y < 0.0);
					vec3 uv_y = vec3(ql.xy * vec2(1.0 / 64.0, 1.0 / 16.0), (ql.z + float(face_y * 32)) * (1.0 / 192.0));
					vec4 surf_y = textureLod(sampler3D(gi_world_lobes, SAMPLER_LINEAR_CLAMP), uv_y, 0.0);
					vec4 env_y = textureLod(sampler3D(gi_world_lobes, SAMPLER_LINEAR_CLAMP), uv_y + vec3(0.5, 0.0, 0.0), 0.0);
					float inv_w = 1.0 / max(surf_y.a, 1.0 / 64.0);
					gi_irr_w = surf_y.rgb * inv_w * ange_unified.gi_params0.x;
					if (!ange_lighting_disabled(ANGE_NO_VOXEL_VISIBILITY)) {
						gi_sky_vis_w = ambient_n_fwd.y >= 0.0 ? clamp(env_y.a * inv_w, 0.0, 1.0) : 0.0;
						gi_ap_w = vec4(env_y.rgb * inv_w, 1.0);
					}
					gi_hit_w = true;
				}
			}
			if (!gi_hit_w && ange_world_gi_enabled()) {
				vec4 orig1 = ange_unified.gi_cascade_origin_inv_step[1];
				vec3 q1 = (world_pos_fwd + ambient_n_fwd * (ange_unified.gi_cascade_scroll_offset[1].w * 0.42) - orig1.xyz) * orig1.w;
				if (all(greaterThanEqual(q1, vec3(1.0))) && all(lessThan(q1, vec3(31.0, 15.0, 31.0)))) {
					vec3 uvw1 = vec3(q1.x * (1.0 / 32.0), q1.y * (1.0 / 16.0), (q1.z + 32.0) * (1.0 / 96.0));
					vec4 l0 = textureLod(sampler3D(gi_irradiance_l0, SAMPLER_LINEAR_CLAMP), uvw1, 0.0);
					gi_irr_w = l0.rgb * ange_unified.gi_params0.x;
					if (!ange_lighting_disabled(ANGE_NO_VOXEL_VISIBILITY)) {
						gi_sky_vis_w = l0.a;
					}
					gi_hit_w = true;
				}
			}
			if (!gi_hit_w && ange_world_gi_enabled()) {
				float hemi = ambient_n_fwd.y * 0.5 + 0.5;
				gi_irr_w = mix(ange_unified.gi_sky_ambient_ground.rgb, ange_unified.gi_sky_ambient_top.rgb, hemi) * ange_unified.gi_params0.x;
			}
			float scalar_ao_w = clamp(float(ao) * capsule_ao_fwd, 0.04, 1.0);
			gi_irr_w *= scalar_ao_w;
			if (bool(scene_data.flags & SCENE_DATA_FLAGS_USE_AMBIENT_LIGHT) && sc_scene_use_ambient_cubemap()) {
				float bent_hemi_fwd = clamp(ambient_n_fwd.y * 0.5 + 0.5, 0.0, 1.0);
				vec3 flat_amb_fwd = scene_data.ambient_light_color_energy.rgb * mix(vec3(0.72, 0.65, 0.58), vec3(1.10, 1.12, 1.16), bent_hemi_fwd);
				vec3 base_amb_fwd = flat_amb_fwd;
				if (scene_data.ambient_color_sky_mix > 0.0001) {
					vec3 ambient_dir_fwd = scene_data.radiance_inverse_xform * geo_view_n;
#ifdef USE_RADIANCE_OCTMAP_ARRAY
					vec3 oct_amb_fwd = sample_sky_radiance(ambient_dir_fwd, MAX_ROUGHNESS_LOD, 0.0).rgb;
#else
					vec3 oct_amb_fwd = sample_sky_radiance(ambient_dir_fwd, 0.0, MAX_ROUGHNESS_LOD).rgb;
#endif
					if (scene_data.sky_capture_data.x == 0.0) {
						oct_amb_fwd *= float(REFLECTION_MULTIPLIER);
					}
					oct_amb_fwd *= scene_data.IBL_exposure_normalization;
					base_amb_fwd = mix(flat_amb_fwd, oct_amb_fwd * scene_data.ambient_light_color_energy.a, scene_data.ambient_color_sky_mix);
				}
				gi_irr_w += ange_sky_irradiance(base_amb_fwd, gi_sky_vis_w, gi_ap_w) * scalar_ao_w;
			} else if (ange_lighting_disabled(ANGE_NO_WORLD_BOUNCE) && bool(scene_data.flags & SCENE_DATA_FLAGS_USE_AMBIENT_LIGHT)) {
				gi_irr_w += ange_sky_irradiance(scene_data.ambient_light_color_energy.rgb, gi_sky_vis_w, gi_ap_w) * scalar_ao_w;
			}
			ambient_light = hvec3(gi_irr_w);
			ao = half(scalar_ao_w);
		} else
#else
		if (ange_world_gi_enabled() || ange_screen_gi_enabled() || (ange_voxel_lobe_c0_enabled() && !bool(scene_data.flags & SCENE_DATA_FLAGS_IN_REFLECTION_PROBE))) {
			vec3 gi_irr_fwd;
			vec3 gi_bn_fwd;
			float gi_sky_vis_fwd;
			float gi_scalar_ao_fwd;
			vec4 aperture;
			ange_evaluate_hybrid_gi(world_pos_fwd, ambient_n_fwd, float(ao), capsule_ao_fwd, vec3(albedo), gi_irr_fwd, gi_bn_fwd, gi_sky_vis_fwd, gi_scalar_ao_fwd, aperture, rough_surface);
			vec3 base_amb_fwd = vec3(0.0);
			if (bool(scene_data.flags & SCENE_DATA_FLAGS_USE_AMBIENT_LIGHT) && sc_scene_use_ambient_cubemap()) {
				float bent_hemi_fwd = clamp(gi_bn_fwd.y * 0.5 + 0.5, 0.0, 1.0);
				vec3 flat_amb_fwd = scene_data.ambient_light_color_energy.rgb * mix(vec3(0.72, 0.65, 0.58), vec3(1.10, 1.12, 1.16), bent_hemi_fwd);
				vec3 bent_v_fwd = normalize(ange_view_dir(gi_bn_fwd));
				vec3 ambient_dir_fwd = scene_data.radiance_inverse_xform * bent_v_fwd;
#ifdef USE_RADIANCE_OCTMAP_ARRAY
#if defined(USE_INSTANCE192_OUTPUT) && !defined(USE_SHADOW_TO_OPACITY)
				float ambient_lod_fwd = 0.0;
#else
				float ambient_lod_fwd = vec3_to_oct_lod(dFdx(ambient_dir_fwd), dFdy(ambient_dir_fwd), scene_data_block.data.radiance_pixel_size);
#endif
				vec3 oct_amb_fwd = sample_sky_radiance(ambient_dir_fwd, MAX_ROUGHNESS_LOD, ambient_lod_fwd).rgb;
#else
				vec3 oct_amb_fwd = sample_sky_radiance(ambient_dir_fwd, 0.0, MAX_ROUGHNESS_LOD).rgb;
#endif
				if (scene_data.sky_capture_data.x == 0.0) {
					oct_amb_fwd *= float(REFLECTION_MULTIPLIER);
				}
				oct_amb_fwd *= scene_data.IBL_exposure_normalization;
				base_amb_fwd = mix(flat_amb_fwd, oct_amb_fwd * scene_data.ambient_light_color_energy.a, scene_data.ambient_color_sky_mix);
				vec3 col_ao_fwd = mix(vec3(gi_scalar_ao_fwd), ange_multi_bounce_ao(gi_scalar_ao_fwd, vec3(albedo)), ange_unified.gi_params0.y);
				gi_irr_fwd += ange_sky_irradiance(base_amb_fwd, gi_sky_vis_fwd, aperture) * col_ao_fwd;
			} else if (ange_lighting_disabled(ANGE_NO_WORLD_BOUNCE) && bool(scene_data.flags & SCENE_DATA_FLAGS_USE_AMBIENT_LIGHT)) {
				vec3 colored_ao = mix(vec3(gi_scalar_ao_fwd), ange_multi_bounce_ao(gi_scalar_ao_fwd, vec3(albedo)), ange_unified.gi_params0.y);
				gi_irr_fwd += ange_sky_irradiance(scene_data.ambient_light_color_energy.rgb, gi_sky_vis_fwd, aperture) * colored_ao;
			}
			ambient_light = hvec3(gi_irr_fwd);
			ao = half(gi_scalar_ao_fwd);
#if !defined(SPECULAR_OCCLUSION_DISABLED) && !defined(CUSTOM_RADIANCE_USED)
			if (!sc_scene_use_reflection_cubemap()) {
				vec3 wref_fwd = normalize(ange_inv_view_dir(vec3(reflect(-view, indirect_normal))));
				float ndv_fwd = clamp(float(dot(normal, view)), 0.0, 1.0);
				indirect_specular_light *= half(ange_compute_specular_occlusion(ndv_fwd, gi_scalar_ao_fwd, float(roughness), wref_fwd, gi_bn_fwd, gi_sky_vis_fwd, ange_unified.gi_params0.w));
			}
#endif
		} else
#endif
				if (bool(scene_data.flags & SCENE_DATA_FLAGS_USE_AMBIENT_LIGHT)) {
			ambient_light = hvec3(scene_data.ambient_light_color_energy.rgb);
			if (sc_scene_use_ambient_cubemap()) {
#ifdef SINGLE_LAYER_WATER
				vec3 ambient_dir = scene_data.radiance_inverse_xform * geo_view_n;
#else
				vec3 ambient_dir = scene_data.radiance_inverse_xform * vec3(indirect_normal);
#endif
#ifdef USE_RADIANCE_OCTMAP_ARRAY
#if defined(USE_INSTANCE192_OUTPUT) && !defined(USE_SHADOW_TO_OPACITY)
				float ambient_lod = premul_ambient_lod;
#else
				float ambient_lod = vec3_to_oct_lod(dFdx(ambient_dir), dFdy(ambient_dir), scene_data_block.data.radiance_pixel_size);
#endif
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
		// Match tile_lighting_pass.glsl direct_ibl / low-profile ground-hemisphere bounce fallback
		// when both world bounce and screen bounce are disabled so forward surfaces do not crush to black.
		if (bool(scene_data.flags & SCENE_DATA_FLAGS_USE_AMBIENT_LIGHT) && !ange_world_gi_enabled() && ange_lighting_disabled(ANGE_NO_WORLD_BOUNCE | ANGE_NO_SCREEN_BOUNCE) && scene_data.directional_light_count > 0u) {
			float sun_up = clamp(ange_inv_view_dir(directional_lights.data[0].direction).y, 0.0, 1.0);
			if (sun_up > 0.001 && directional_lights.data[0].energy > 0.0) {
				float ground_hemi = clamp(0.55 - 0.47 * ambient_n_fwd.y, 0.08, 1.0);
				vec3 sun_bounce = directional_lights.data[0].color * directional_lights.data[0].energy * (sun_up * 0.11 * ground_hemi) * vec3(1.0, 0.93, 0.84);
				ambient_light += hvec3(min(sun_bounce, vec3(65000.0))) * ao;
			}
		}
		// Probe capture has no screen GI. Fade the same six world lobes used by
		// the main camera into the native environment at the volume boundary.
		if (ange_fwd_feature(FWD_PROBE_VOXEL_FALLBACK) && ange_unified.gi_sky_ambient_top.w == 0.0 && !ange_lighting_disabled(ANGE_NO_WORLD_BOUNCE) && ange_unified.gi_cascade_scroll_offset[0].x > 0.5) {
			vec4 origin = ange_unified.gi_cascade_origin_inv_step[0];
			vec3 uvw = (world_pos_fwd - origin.xyz) * origin.w / vec3(32, 16, 32);
			vec3 edge = abs(2.0 * uvw - 1.0);
			float fade = 1.0 - smoothstep(0.72, 0.94, max(edge.x, max(edge.y, edge.z)));
			if (fade > 0.0) {
				vec4 incoming, aperture;
				ange_sample_voxel_lobes(world_pos_fwd, ambient_n_fwd, origin, incoming, aperture);
				vec3 irradiance = incoming.rgb * ange_unified.gi_params0.x;
				if (bool(scene_data.flags & SCENE_DATA_FLAGS_USE_AMBIENT_LIGHT)) {
					irradiance += 0.96 * aperture.rgb;
				}
				ambient_light = hvec3(mix(vec3(ambient_light), irradiance * float(ao) + 0.04 * vec3(ambient_light), fade));
			}
		}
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
		if (bool(instances.data[instance_index].flags & INSTANCE_FLAGS_USE_LIGHTMAP_CAPTURE)) {
			uint index = instances.data[instance_index].gi_offset;
			hvec3 wnormal = hvec3(ange_inv_view_dir(vec3(indirect_normal)));
			const half c[5] = half[](half(0.886227), half(1.023327), half(0.858086), half(0.247708), half(0.429043));
			half norm = half(scene_data.IBL_exposure_normalization);
			ambient_light += c[0] * hvec3(lightmap_captures.data[index].sh[0].rgb) * norm;
			ambient_light += c[1] * hvec3(lightmap_captures.data[index].sh[1].rgb) * wnormal.y * norm;
			ambient_light += c[1] * hvec3(lightmap_captures.data[index].sh[2].rgb) * wnormal.z * norm;
			ambient_light += c[1] * hvec3(lightmap_captures.data[index].sh[3].rgb) * wnormal.x * norm;
			ambient_light *= ao;
		} else if (bool(instances.data[instance_index].flags & INSTANCE_FLAGS_USE_LIGHTMAP)) {
			uint ofs = instances.data[instance_index].gi_offset & 0xFFFF;
			uint slice = instances.data[instance_index].gi_offset >> 16;
			vec3 uvw = vec3(uv2 * instances.data[instance_index].lightmap_uv_scale.zw + instances.data[instance_index].lightmap_uv_scale.xy, float(slice));
			ambient_light += hvec3(textureLod(sampler2DArray(lightmap_textures[ofs], SAMPLER_LINEAR_CLAMP), uvw, 0.0).rgb * lightmaps.data[ofs].exposure_normalization) * ao;
		}
#endif

		// The per-instance list uses the same volume priority as the tile pass.
		uint probe_count = sc_reflection_probes(8u);
		{
			uvec2 indices = instances.data[instance_index].reflection_probes;
			vec3 reflected = vec3(mix(reflect(-view, indirect_normal), indirect_normal, roughness * roughness));
#ifdef SINGLE_LAYER_WATER
			reflected = water_escape(reflected, world_n_fwd);
#endif
			vec4 local = vec4(0.0);
#ifdef LIGHT_CLEARCOAT_USED
			vec4 local_coat = vec4(0.0);
			float coat_roughness = mix(0.001, 0.1, float(clearcoat_roughness));
#endif
#ifdef GL_EXT_control_flow_attributes
			[[dont_unroll]]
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
			material_visibility = material_ao_fwd;
			float ndv = clamp(float(dot(normal, view)), 0.0, 1.0);
			if (local.a > 0.0) {
				local.rgb *= ange_contact_specular_occlusion(ndv, float(ao), float(roughness));
			}
#ifdef LIGHT_CLEARCOAT_USED
			if (local_coat.a > 0.0) {
				local_coat.rgb *= ange_contact_specular_occlusion(ndv, float(ao), coat_roughness);
			}
#endif
#endif
#ifdef SINGLE_LAYER_WATER
			if (ange_fwd_feature(FWD_WATER_REFLECTION) && ange_unified.water_reflection_params.x > 0.5) {
				vec4 hit = vec4(0.0);
				if (ange_fwd_feature(FWD_WATER_LAKE_PPR) && (draw_call.uv_offset_or_receiver_slot & 8u) != 0u) {
					vec4 lake = water_lake_hit(screen_uv, world_n_fwd, vertex);
					hit = vec4(lake.rgb * lake.a, lake.a);
				}
				if (hit.a < 0.995) {
					vec4 refl = water_sample_reflection(screen_uv, vec3(view), ambient_n_fwd, world_n_fwd);
					hit += (1.0 - hit.a) * refl;
				}
				local = hit + (1.0 - hit.a) * local;
			}
			if (sc_scene_use_reflection_cubemap()) {
				vec3 sky_ref_vec = scene_data.radiance_inverse_xform * reflected;
#ifdef USE_RADIANCE_OCTMAP_ARRAY
#if defined(USE_INSTANCE192_OUTPUT) && !defined(USE_SHADOW_TO_OPACITY)
				float ref_lod = 0.0;
#else
				float ref_lod = vec3_to_oct_lod(dFdx(sky_ref_vec), dFdy(sky_ref_vec), scene_data_block.data.radiance_pixel_size);
#endif
#endif
				if (local.a < 0.999) {
					half horizon = min(half(1.0) + dot(hvec3(reflected), indirect_normal), half(1.0));
#ifdef USE_RADIANCE_OCTMAP_ARRAY
					float lod;
					half blend = half(modf(float(sqrt(roughness)) * MAX_ROUGHNESS_LOD, lod));
					indirect_specular_light = hvec3(sample_sky_radiance_pair(sky_ref_vec, float(lod), min(float(lod) + 1.0, MAX_ROUGHNESS_LOD), float(blend), ref_lod));
#else
					float lod = float(sqrt(roughness)) * MAX_ROUGHNESS_LOD;
					indirect_specular_light = hvec3(sample_sky_radiance(sky_ref_vec, 0.0, lod).rgb);
#endif
					if (scene_data.sky_capture_data.x == 0.0) {
						indirect_specular_light *= REFLECTION_MULTIPLIER;
					}
					indirect_specular_light *= half(scene_data.IBL_exposure_normalization) * horizon * horizon * half(scene_data.ambient_light_color_energy.a);
				}
			} else if (local.a < 0.999) {
				indirect_specular_light = hvec3(ange_unified.flat_reflection.rgb);
			}
#if defined(CUSTOM_RADIANCE_USED)
			if (local.a < 0.999) {
				indirect_specular_light = mix(indirect_specular_light, custom_radiance.rgb, custom_radiance.a);
			}
#endif
#else
			if (ange_fwd_feature(FWD_WORLD_REFLECTIONS)) {
				vec3 reflected_world = normalize(ange_inv_view_dir(vec3(reflect(-view, indirect_normal))));
				vec3 f0_local = vec3(F0(metallic, specular, albedo));
				float base_f0 = max(f0_local.r, max(f0_local.g, f0_local.b));
				float grazing = pow(1.0 - clamp(float(dot(indirect_normal, view)), 0.0, 1.0), 5.0);
#if defined(CUSTOM_RADIANCE_USED) || defined(USE_LIGHTMAP)
				rough_surface = vec4(0.0);
#endif
				ange_reflect_world(world_pos_fwd, world_n_fwd, reflected_world, float(roughness), base_f0, mix(base_f0, 1.0, grazing), material_visibility, rough_surface, local);
			}
#endif
#if defined(LIGHT_CLEARCOAT_USED) && !defined(SINGLE_LAYER_WATER)
			if (ange_fwd_feature(FWD_WORLD_REFLECTIONS) && clearcoat > half(0.0)) {
				ange_reflect_world(world_pos_fwd, world_n_fwd, normalize(ange_inv_view_dir(vec3(cc_ref_vec))), coat_roughness, 0.04 * float(clearcoat), mix(0.04, 1.0, pow(1.0 - clamp(float(dot(geo_normal, view)), 0.0, 1.0), 5.0)) * float(clearcoat), material_visibility, vec4(0.0), local_coat);
			}
#endif
			indirect_specular_light = hvec3(vec3(indirect_specular_light) * (1.0 - local.a) + local.rgb);
#ifdef LIGHT_CLEARCOAT_USED
			cc_specular_light = hvec3(vec3(cc_specular_light) * (1.0 - local_coat.a) + local_coat.rgb);
#endif
		}
		if (bool(scene_data.flags & SCENE_DATA_FLAGS_WORKING_ACESCG)) {
			ambient_light = hvec3(max(SCENE_REC709_TO_AP1 * vec3(ambient_light), vec3(0.0)));
			indirect_specular_light = hvec3(max(SCENE_REC709_TO_AP1 * vec3(indirect_specular_light), vec3(0.0)));
#ifdef LIGHT_CLEARCOAT_USED
			cc_specular_light = hvec3(max(SCENE_REC709_TO_AP1 * vec3(cc_specular_light), vec3(0.0)));
#endif
		}
#ifdef SINGLE_LAYER_WATER
		hvec3 ambient_sky_irradiance = ambient_light;
		ambient_light = ambient_sky_irradiance * (albedo.rgb + hvec3(water_scattering));
#else
		ambient_light *= albedo.rgb;
#endif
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
			indirect_specular_light *= env.x * f0 + env.y * clamp(half(50.0) * f0.g, metallic, half(1.0));
#ifdef LIGHT_CLEARCOAT_USED
			half geo_NdotV = max(dot(geo_normal, view), half(0.0001));
			half F_cc = mix(half(0.04), half(1.0), SchlickFresnel(geo_NdotV)) * clearcoat;
			ambient_light *= half(1.0) - F_cc;
			indirect_specular_light = indirect_specular_light * (half(1.0) - F_cc) + cc_specular_light * F_cc;
#endif
#endif
		}
#endif

#ifdef USE_VERTEX_LIGHTING
		diffuse_light += hvec3(diffuse_light_interp.rgb);
		direct_specular_light += hvec3(specular_light_interp.rgb) * f0;
#endif

		uint directional_lights_count = sc_directional_lights(scene_data.directional_light_count);
#ifdef GL_EXT_control_flow_attributes
		[[dont_unroll]]
#endif
		for (uint i = 0; i < directional_lights_count; i++) {
			if (!bool(directional_lights.data[i].mask & instances.data[instance_index].layer_mask)) {
				continue;
			}
			half shadow = half(1.0);
#if !defined(SHADOWS_DISABLED) && !(defined(USE_INSTANCE192_OUTPUT) && defined(PREMUL_ALPHA_USED))
			if (directional_lights.data[i].shadow_opacity > 0.001) {
#ifdef SINGLE_LAYER_WATER
				float s_pssm = ange_eval_directional_pssm_shadow(i, vertex, geo_view_n, scene_data.taa_frame_count);
#else
				float s_pssm = ange_eval_directional_pssm_shadow(i, vertex, vec3(geo_normal), scene_data.taa_frame_count);
#endif
				shadow = mix(half(1.0), half(s_pssm), half(directional_lights.data[i].shadow_opacity));
			}
#endif
			float size_A = sc_use_light_soft_shadows() ? directional_lights.data[i].size : 0.0;
			vec3 sun_color = directional_lights.data[i].color * directional_lights.data[i].energy;
			if (i == 0u && scene_data.air.cloud_shadow_params.x > 0.5) {
				sun_color *= sample_unified_cloud_transmittance(ange_inv_view_point(vertex), ange_inv_view_dir(directional_lights.data[i].direction));
			}
#ifndef SINGLE_LAYER_WATER
			// Bit 4 distinguishes the opaque custom-forward list from translucency.
			if (ange_fwd_feature(FWD_WATER_RECEIVER) && i == 0u && shadow > half(0.01) && ange_unified.water_caustic_params.x > 0.0 && (draw_call.uv_offset_or_receiver_slot & 16u) != 0u) {
				float wy_fwd = water_receiver_surface_y_above(world_pos_fwd);
				if (wy_fwd > -1e4 && wy_fwd - world_pos_fwd.y > 0.08) {
					sun_color *= water_receiver_sun(world_pos_fwd, wy_fwd, ange_inv_view_dir(directional_lights.data[i].direction));
				}
			}
#endif
			light_compute(normal, hvec3(directional_lights.data[i].direction), view, saturateHalf(size_A),
					hvec3(scene_rec709_to_working(sun_color, scene_data.flags)),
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
#ifdef SINGLE_LAYER_WATER
		uint omni_count = sc_omni_lights(8u), spot_count = sc_spot_lights(8u), area_count = sc_area_lights(8u);
		// A bounded draw between overlapping lit surfaces can reuse their pipeline.
		if ((omni_count | spot_count | area_count) != 0u && (draw_call.uv_offset_or_receiver_slot & 32u) == 0u) {
			uint water_grid = draw_call.uv_offset_or_receiver_slot & 4u;
			uint zbin_light_count = ange_unified.capsule_and_zbin_counts.w;
			uvec2 tiles = max(ange_unified.capsule_and_zbin_counts.yz, uvec2(1u));
			uvec2 tile = min(uvec2(gl_FragCoord.xy * ange_unified.zbin_depth_params.z), tiles - 1u);
			uint tile_base = 192u + 4u * (tile.y * tiles.x + tile.x);
			bool tile_empty = (water_grid != 0u) && (zbin_light_count == 0u || (zbin_light_count <= 32u && zbin_grid.data[tile_base] == 0u));
			if (!tile_empty) {
				int slice = clamp(int(floor(log2(max(-vertex.z, 0.001)) * ange_unified.zbin_depth_params.x + ange_unified.zbin_depth_params.y)), 0, 63);
				uvec2 slots = uvec2(128u, 0u);
				if (water_grid != 0u && zbin_light_count != 0u) {
					uint packed_slots = zbin_grid.data[128u + uint(slice)];
					slots = uvec2(packed_slots & 0xffffu, min(127u, packed_slots >> 16u));
				}
				uint word = slots.x >> 5u;
				uint mask = 0u;
				uint legacy_index = 0u;
				while (true) {
					uint light_index, type;
					if (water_grid != 0u) {
						while (mask == 0u && word <= (slots.y >> 5u)) {
							mask = zbin_grid.data[tile_base + word];
							if (word == (slots.x >> 5u)) {
								mask &= ~0u << (slots.x & 31u);
							}
							if (word == (slots.y >> 5u)) {
								mask &= ~0u >> (31u - (slots.y & 31u));
							}
							++word;
						}
						if (mask == 0u) {
							break;
						}
						uint slot = ((word - 1u) << 5u) + uint(findLSB(mask));
						mask &= mask - 1u;
						uint packed = zbin_grid.data[slot];
						type = packed >> 30u;
						light_index = packed & 0x3fffffffu;
						uint layers = instances.data[instance_index].layer_mask;
						if (omni_count != 0u && type == 0u && ((omni_lights.data[light_index].mask & layers) == 0u || omni_lights.data[light_index].inv_radius <= 0.0)) {
							continue;
						}
						if (spot_count != 0u && type == 1u && ((spot_lights.data[light_index].mask & layers) == 0u || spot_lights.data[light_index].inv_radius <= 0.0)) {
							continue;
						}
						if (area_count != 0u && type == 2u && (area_lights.data[light_index].mask & layers) == 0u) {
							continue;
						}
					} else {
						uint index = legacy_index++;
						if (index >= omni_count + spot_count + area_count) {
							break;
						}
						type = index < omni_count ? 0u : index < omni_count + spot_count ? 1u
																						 : 2u;
						index -= type == 0u ? 0u : type == 1u ? omni_count
															  : omni_count + spot_count;
						uvec2 indices = type == 0u ? instances.data[instance_index].omni_lights : type == 1u ? instances.data[instance_index].spot_lights
																													   : instances.data[instance_index].area_lights;
						light_index = (indices[index >> 2u] >> ((index & 3u) * 8u)) & 255u;
						if (light_index == 255u) {
							continue;
						}
						if ((type == 0u && omni_lights.data[light_index].inv_radius <= 0.0) || (type == 1u && spot_lights.data[light_index].inv_radius <= 0.0)) {
							continue;
						}
					}
					if (omni_count != 0u && type == 0u) {
#else
		uint omni_light_count = sc_omni_lights(8);
		uvec2 omni_indices = instances.data[instance_index].omni_lights;
#ifdef GL_EXT_control_flow_attributes
		[[dont_unroll]]
#endif
		for (uint i = 0; i < omni_light_count; i++) {
			uint light_index = (i > 3) ? ((omni_indices.y >> ((i - 4) * 8)) & 0xFF) : ((omni_indices.x >> (i * 8)) & 0xFF);
			if (light_index == 0xFF) {
				break;
			}
			float omni_inv_radius = omni_lights.data[light_index].inv_radius;
			if (omni_inv_radius < 0.0) {
				break;
			}
			if (omni_inv_radius == 0.0) {
				continue;
			}
#endif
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

#ifdef SINGLE_LAYER_WATER
					else if (spot_count != 0u && type == 1u) {
#else
		uint spot_light_count = sc_spot_lights(8);
		uvec2 spot_indices = instances.data[instance_index].spot_lights;
#ifdef GL_EXT_control_flow_attributes
		[[dont_unroll]]
#endif
		for (uint i = 0; i < spot_light_count; i++) {
			uint light_index = (i > 3) ? ((spot_indices.y >> ((i - 4) * 8)) & 0xFF) : ((spot_indices.x >> (i * 8)) & 0xFF);
			if (light_index == 0xFF) {
				break;
			}
			float spot_inv_radius = spot_lights.data[light_index].inv_radius;
			if (spot_inv_radius < 0.0) {
				break;
			}
			if (spot_inv_radius == 0.0) {
				continue;
			}
#endif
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

#ifdef SINGLE_LAYER_WATER
					else if (area_count != 0u && type == 2u) {
#else
		uint area_light_count = sc_area_lights(8);
		uvec2 area_indices = instances.data[instance_index].area_lights;
#ifdef GL_EXT_control_flow_attributes
		[[dont_unroll]]
#endif
		for (uint i = 0; i < area_light_count; i++) {
			uint light_index = (i > 3) ? ((area_indices.y >> ((i - 4) * 8)) & 0xFF) : ((area_indices.x >> (i * 8)) & 0xFF);
			if (light_index == 0xFF) {
				break;
			}
#endif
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
#ifdef SINGLE_LAYER_WATER
				}
			}
		}
#endif
#endif
#if defined(USE_INSTANCE192_OUTPUT) && !defined(USE_SHADOW_TO_OPACITY)
	} // if (premul_alpha/alpha > half(0.001))
#endif
#endif // !MODE_RENDER_DEPTH && !MODE_UNSHADED

#if !defined(MODE_RENDER_DEPTH) && !defined(FOG_DISABLED) && (!defined(WRITE_FOG_MASK) || defined(MATERIAL_INLINE_FOG))
#ifndef CUSTOM_FOG_USED
	if (scene_data.air.froxel_params.x > 0.0 && scene_data.height_fog.control.w > 0.0) {
		use_native_height_fog = true;
		native_height_fog = native_near_fog(vertex);
		if (scene_data.height_fog.options.z == 0.0 && !sc_disable_fog() && bool(scene_data.flags & SCENE_DATA_FLAGS_USE_FOG)) {
			fog = fog_process(vertex);
			native_height_fog = air_compose(native_height_fog, air_from_fog(vec4(vec3(fog.rgb) * float(fog.a) / max(scene_data.emissive_exposure_normalization, 1e-8), 1.0 - float(fog.a))));
		}
	} else if (ange_fwd_feature(FWD_NATIVE_HEIGHT_FOG) && scene_data.height_fog.options.z > 0.0) {
		use_native_height_fog = true;
		native_height_fog = air_from_fog(native_height_fog_process(vertex));
	} else if (!sc_disable_fog() && bool(scene_data.flags & SCENE_DATA_FLAGS_USE_FOG)) {
		fog = fog_process(vertex);
	}
#endif
	if (ange_fwd_feature(FWD_AERIAL_PERSPECTIVE) && native_ap_enabled()) {
		AirSegment ap = native_ap_process(vertex);
		if (!use_native_height_fog) {
			native_height_fog = air_from_fog(vec4(vec3(fog.rgb) * float(fog.a) / max(scene_data.emissive_exposure_normalization, 1e-8), 1.0 - float(fog.a)));
		}
		native_height_fog = air_compose(native_height_fog, ap);
		if (scene_data.aerial_perspective.z > 0.0) {
			native_height_fog = ap;
		}
		use_native_height_fog = true;
	}
#endif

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
#ifdef MODE_UNSHADED
	emission_output_buffer = vec4(vec3(emission), 0.0);
#else
	emission_output_buffer = vec4(exposed_emission, 0.0);
#endif
#endif
#elif !defined(MODE_GBUFFER) && !defined(MODE_RSM)
	diffuse_light *= albedo;
	diffuse_light *= ao;
	direct_specular_light *= ao;
	diffuse_light *= half(1.0) - metallic;
	ambient_light *= half(1.0) - metallic;

#ifdef MODE_UNSHADED
	vec3 out_rgb = vec3(albedo);
#else
	vec3 out_rgb = exposed_emission + vec3(ambient_light + diffuse_light + direct_specular_light + indirect_specular_light);
#endif

	vec3 unfogged = out_rgb;

#ifndef FOG_DISABLED
	if (!use_native_height_fog) {
#ifdef HEIGHT_FOG_BLEND_ADD_SUB
		out_rgb *= (1.0 - float(fog.a));
#elif defined(HEIGHT_FOG_BLEND_PREMULTIPLIED) && !defined(PREMUL_ALPHA_USED)
		out_rgb = mix(out_rgb, scene_rec709_to_working(vec3(fog.rgb), scene_data.flags) * float(alpha), float(fog.a));
#else
		out_rgb = mix(out_rgb, scene_rec709_to_working(vec3(fog.rgb), scene_data.flags), float(fog.a));
#endif
	}
#endif

	out_rgb = out_rgb / float(sc_luminance_multiplier());
#ifdef PREMUL_ALPHA_USED
	out_rgb *= float(premul_alpha);
#endif

#ifndef FOG_DISABLED
	if (use_native_height_fog) {
		vec3 fog_L = scene_rec709_to_working(native_height_fog.inscatter, scene_data.flags) * scene_data.emissive_exposure_normalization / float(sc_luminance_multiplier());
#ifdef HEIGHT_FOG_BLEND_MUL
		out_rgb = mix(vec3(1.0), out_rgb, native_height_fog.transmittance);
#else
		out_rgb *= native_height_fog.transmittance;
#if !defined(HEIGHT_FOG_BLEND_ADD_SUB)
#ifdef HEIGHT_FOG_BLEND_PREMULTIPLIED
		out_rgb += fog_L * float(alpha);
#else
		out_rgb += fog_L;
#endif
#endif
#endif
		float air_debug = scene_data.aerial_perspective.z > 0.0 ? scene_data.aerial_perspective.z : scene_data.height_fog.options.y;
		if (air_debug == 1.0) {
			out_rgb = vec3(native_height_fog.transmittance) / float(sc_luminance_multiplier());
		} else if (air_debug == 2.0) {
			out_rgb = native_height_fog.inscatter / float(sc_luminance_multiplier());
		}
	}
#endif

#ifdef WRITE_FOG_MASK
#ifdef MATERIAL_INLINE_FOG
	fog_eligibility = 0.0;
#else
	fog_eligibility = 1.0;
#endif
#endif
	vec3 final_rgb = out_rgb;
	if (ange_fwd_feature(FWD_CAMERA_WATER)) {
		if (ange_unified.water_extinction.w != 0.) {
			CameraWaterTransport w = camera_water_transport_for(vertex, true);
			vec3 wet = camera_water_color(unfogged, w) / float(sc_luminance_multiplier());
#ifdef PREMUL_ALPHA_USED
			wet *= float(premul_alpha);
#endif
			final_rgb = mix(final_rgb, wet, w.coverage);
			final_rgb = camera_water_lens_with_d(final_rgb, w.water_d);
		} else {
			final_rgb = camera_water_lens(final_rgb);
		}
	}
	frag_color = vec4(final_rgb, float(alpha));
#ifdef WRITE_REACTIVE
	float mat_reactive = instances.data[instance_index].material_reactive;
	float reactive_r = mat_reactive >= 0.0 ? clamp(mat_reactive, 0.0, 1.0) : clamp(float(alpha), 0.0, 1.0);
	float shading_change = 0.0;
#if !defined(MODE_UNSHADED) && defined(NORMAL_USED) && defined(ANGE_FRAG_NEEDS_VIEW)
	{
		float gloss = 1.0 - clamp(float(roughness), 0.0, 1.0);
		vec3 n_v = normalize(vec3(normal));
		float n_curv = length(dFdx(n_v)) + length(dFdy(n_v));
		float fresnel = pow(1.0 - clamp(dot(n_v, vec3(view)), 0.0, 1.0), 4.0);
		shading_change = gloss * gloss * clamp(4.0 * n_curv + fresnel, 0.0, 1.0);
	}
#endif
	reactive_coverage = vec2(reactive_r, shading_change);
#endif
#ifdef SEPARATE_TRANSLUCENCY
	trans_modulate = vec4(1.0 - clamp(float(alpha), 0.0, 1.0));
#endif
	frag_color.rgb *= view_pre_exposure(int(ViewIndex));
#if defined(SINGLE_LAYER_WATER) && !defined(MODE_UNSHADED)
#ifdef PREMUL_ALPHA_USED
	// A dry edge must not occlude particles or become TAA history.
	if (premul_alpha_highp <= 0.0) {
		discard;
	}
#endif
#ifndef MODE_WATER_SUBPASS
	if (ange_fwd_feature(FWD_WATER_REFLECTION) && (draw_call.uv_offset_or_receiver_slot & 3u) != 0u && ange_unified.water_reflection_params.x > 0.5) {
		// The snapshot and frag_color already share attachment exposure. Alpha
		// represents geometric coverage only, even if the refracted ray escaped.
		if (any(greaterThan(water_transmission, hvec3(0.002)))) {
			// Reuse the opaque depth gathered before #CODE : FRAGMENT (1 scalar register vs 4) to avoid a second depth fetch.
			vec3 background = water_refracted(screen_uv, vertex, geo_view_n, vec3(normal), vec3(view), water_opaque_hit_z(screen_uv, water_opaque_z));
			frag_color.rgb += premul_alpha_highp * vec3(water_transmission) * background;
		}
		frag_color.a = premul_alpha_highp;
	}
#endif
#endif
	{
		// A single nonfinite highlight otherwise contaminates reflection prefiltering
		// or downstream screen-space GI / Hi-Z mip pyramids. Preserve finite values.
		vec3 capture = frag_color.rgb;
		bvec3 invalid = bvec3(isnan(capture.x) || isinf(capture.x), isnan(capture.y) || isinf(capture.y), isnan(capture.z) || isinf(capture.z));
		vec3 max_rgb = bool(scene_data.flags & SCENE_DATA_FLAGS_IN_REFLECTION_PROBE) ? vec3(65024.0, 65024.0, 64512.0) : vec3(65000.0);
		frag_color.rgb = clamp(mix(capture, vec3(0.0), invalid), vec3(0.0), max_rgb);
		frag_color.a = (isnan(frag_color.a) || isinf(frag_color.a)) ? 0.0 : clamp(frag_color.a, 0.0, 1.0);
	}

	if (sc_use_material_debanding()) {
		const vec2 dither_offset = vec2(0.535, 8.715);
		vec3 dither = fract(vec3(dot(vec2(171.0, 231.0), gl_FragCoord.xy + dither_offset)) / vec3(103.0, 71.0, 97.0));
#ifdef HEIGHT_FOG_BLEND_PREMULTIPLIED
		float premul_w = clamp(max(frag_color.a, max(frag_color.r, max(frag_color.g, frag_color.b)) * 16.0), 0.0, 1.0);
		frag_color.rgb = max(frag_color.rgb + ((dither.rgb - 0.5) / 1023.0) * premul_w, vec3(0.0));
#else
		frag_color.rgb = max(frag_color.rgb + (dither.rgb - 0.5) / 1023.0, vec3(0.0));
#endif
	}
#endif

#endif // !MODE_RENDER_MOTION_VECTORS
#endif // !MODE_GBUFFER && !MODE_RSM
#endif // !MODE_WATER_PREPASS
#endif // !ANGE_SHADOW_DEPTH_ONLY
}
