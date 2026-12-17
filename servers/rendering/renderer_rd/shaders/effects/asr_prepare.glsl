#[vertex]
#version 450
#VERSION_DEFINES
void main() {
	vec2 pos;
	if (gl_VertexIndex == 0) {
		pos = vec2(-1.0, -1.0);
	} else if (gl_VertexIndex == 1) {
		pos = vec2(-1.0, 3.0);
	} else {
		pos = vec2(3.0, -1.0);
	}
	gl_Position = vec4(pos, 0.0, 1.0);
}

#[fragment]
#version 450
#VERSION_DEFINES
#include "../half_inc.glsl"

#define TEMPORAL_INPUT
#define ASR_PREPARE
#include "temporal_reconstruction_inc.glsl"

layout(constant_id = 0) const bool opt_static_velocity = false;
layout(constant_id = 1) const bool opt_cam_stationary = false;
layout(constant_id = 2) const bool opt_empty_reactive = false;
layout(constant_id = 3) const bool opt_simple_persp = false;
layout(constant_id = 4) const bool opt_specialized = false;

layout(set = 0, binding = 5) uniform sampler2D prev_luma_depth;
layout(set = 0, binding = 8) uniform sampler2D pre_exposure;
layout(location = 0) out vec4 out_ycocg;
layout(location = 1) out vec4 out_motion;
layout(location = 2) out vec4 out_luma_depth;

// Arm ASR Pass 1 (Prepare + Lock/Disocclusion):
// AFBC/UBWC raster MRT fragment pass: converts HDR color into Karis-perceptual YCoCg in FP16,
// dilates foreground motion vectors using three depth gathers and one scalar fetch,
// and computes combined depth + temporal-luma disocclusion confidence at render resolution.
void main() {
	ivec2 size = ivec2(params.render_size);
	ivec2 p = ivec2(gl_FragCoord.xy);
	ivec2 max_src = size - 1;
	p = min(p, max_src);

	hvec3 y = to_perceptual_h(ycocg_h(finite_hdr_h(hvec3(texelFetch(color, p, 0).rgb))));

	ivec3 cx = clamp(p.x + ivec3(-1, 0, 1), ivec3(0), ivec3(max_src.x));
	ivec3 cy = clamp(p.y + ivec3(-1, 0, 1), ivec3(0), ivec3(max_src.y));
	ivec2 closest;
	float closest_z;
	closest_depth(gather_depth_rows(p, ivec2(cx.z, cy.z)), cx, cy, closest, closest_z);

	bool simple_persp = opt_specialized ? opt_simple_persp : (params.has_normals & 2u) != 0u;
	bool cam_stationary = opt_specialized ? opt_cam_stationary : (params.has_normals & 4u) != 0u;
	vec2 closest_uv = (vec2(closest) + 0.5 + params.jitter) / params.render_size;
	vec4 clip = vec4(2.0 * closest_uv - 1.0, closest_z, 1.0);
	float view_z, view_w;
	if (simple_persp) {
		view_z = fma(params.inverse_projection[2].z, closest_z, params.inverse_projection[3].z);
		view_w = fma(params.inverse_projection[2].w, closest_z, params.inverse_projection[3].w);
	} else {
		view_z = dot(vec4(params.inverse_projection[0].z, params.inverse_projection[1].z, params.inverse_projection[2].z, params.inverse_projection[3].z), clip);
		view_w = dot(vec4(params.inverse_projection[0].w, params.inverse_projection[1].w, params.inverse_projection[2].w, params.inverse_projection[3].w), clip);
	}
	float g_linear_z = clamp(finite_value(-view_z / max(view_w, 1e-8)), 0.0, 65000.0);
	float g_expected_z;
	vec4 prev;
	if (cam_stationary) {
		prev = clip;
		g_expected_z = g_linear_z;
	} else {
		prev = params.reprojection * clip;
		float old_vz, old_vw;
		if (simple_persp) {
			old_vz = fma(params.previous_inverse_projection[2].z, prev.z, params.previous_inverse_projection[3].z * prev.w);
			old_vw = fma(params.previous_inverse_projection[2].w, prev.z, params.previous_inverse_projection[3].w * prev.w);
		} else {
			old_vz = dot(vec4(params.previous_inverse_projection[0].z, params.previous_inverse_projection[1].z, params.previous_inverse_projection[2].z, params.previous_inverse_projection[3].z), prev);
			old_vw = dot(vec4(params.previous_inverse_projection[0].w, params.previous_inverse_projection[1].w, params.previous_inverse_projection[2].w, params.previous_inverse_projection[3].w), prev);
		}
		g_expected_z = prev.w > 0.0 ? clamp(finite_value(-old_vz / max(old_vw, 1e-8)), 0.0, 65000.0) : -1.0;
	}

	bool static_velocity = opt_specialized ? opt_static_velocity : params.static_motion != 0u;
	vec2 v = static_velocity ? vec2(-1.0) : texelFetch(velocity, closest, 0).rg;
	if (static_velocity || all(equal(v, vec2(-1.0))) || any(isnan(v)) || any(isinf(v))) {
		v = cam_stationary ? vec2(0.0) : (prev.xy / max(prev.w, 1e-8) * 0.5 + 0.5 - closest_uv);
	} else if (params.multiview != 0u) {
		v *= vec2(-0.5, 0.5);
	}
	vec2 g_motion = clamp(vec2(finite_value(v.x), finite_value(v.y)), vec2(-2.0), vec2(2.0));

	vec2 uv = (vec2(p) + 0.5) / params.render_size;
	vec2 old_uv = uv + g_motion;

	hvec2 rm_raw = opt_empty_reactive ? hvec2(0.0) : hvec2(texelFetch(reactive, p, 0).rg);
	half coverage = clamp(half(finite_value(float(rm_raw.r))), half(0.0), half(1.0));
	half shading_change = clamp(half(finite_value(float(rm_raw.g))), half(0.0), half(1.0));
	half reactive_w = max(coverage, half(0.7) * shading_change);

	half confidence = half(0.0);
	if (params.reset == 0u && inside(old_uv) && g_expected_z >= 0.0 && coverage <= half(0.85)) {
		vec2 prev_rsize = max(params.prev_render_size, vec2(1.0));
		vec2 prev_uv = clamp(old_uv * prev_rsize, vec2(0.5), prev_rsize - 0.5) / vec2(textureSize(prev_luma_depth, 0));
		vec2 prev_ld = textureLod(prev_luma_depth, prev_uv, 0.0).rg;
		float prev_z = finite_value(prev_ld.r);
		// History stores p = Y / (1 + Y). Rescale linear Y before comparing in perceptual space.
		vec2 exposure = texelFetch(pre_exposure, ivec2(0), 0).rg;
		float ratio = exposure.x / max(exposure.y, 1e-6);
		float p_prev = clamp(finite_value(prev_ld.g), 0.0, 1.0);
		float scaled = p_prev * ratio;
		half prev_luma = half(scaled / max((1.0 - p_prev) + scaled, 1e-6));
		float z_err = abs(g_expected_z - prev_z) / max(g_expected_z, 0.01);
		half luma_diff = abs(y.x - prev_luma);
		if (z_err <= 0.055) {
			half depth_conf = half(1.0) - smoothstep(half(0.025), half(0.055), half(z_err));
			half luma_conf = half(1.0) - half(0.45) * smoothstep(half(0.18), half(0.55), luma_diff);
			confidence = depth_conf * luma_conf * (half(1.0) - half(0.85) * coverage) * (half(1.0) - half(0.50) * shading_change);
		}
	}

	out_ycocg = vec4(vec3(y), float(reactive_w));
	out_motion = vec4(g_motion, float(confidence), float(reactive_w));
	out_luma_depth = vec4(g_linear_z, float(y.x), 0.0, 0.0);
}
