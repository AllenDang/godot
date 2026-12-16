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
#include "temporal_reconstruction_inc.glsl"

layout(set = 0, binding = 5) uniform sampler2D prev_luma_depth;
layout(set = 0, binding = 8) uniform sampler2D pre_exposure;
layout(location = 0) out vec4 out_ycocg;
layout(location = 1) out vec4 out_motion;
layout(location = 2) out vec4 out_luma_depth;

// Arm ASR Pass 1 (Prepare + Lock/Disocclusion):
// AFBC/UBWC raster MRT fragment pass: converts HDR color into Karis-perceptual YCoCg in FP16,
// dilates foreground motion vectors using direct L1-cached texelFetch (zero LDS/barrier overhead),
// and computes combined depth + temporal-luma disocclusion confidence at render resolution.
void main() {
	ivec2 size = ivec2(params.render_size);
	ivec2 p = ivec2(gl_FragCoord.xy);
	ivec2 max_src = size - 1;
	p = min(p, max_src);

	hvec3 y = to_perceptual_h(ycocg_h(finite_hdr_h(hvec3(texelFetch(color, p, 0).rgb))));

	// Center first, then 8 neighbors. IEEE-754 (NaN > z) is false, so only center needs finite_value.
	float z = finite_value(texelFetch(depth, p, 0).r);
	ivec2 closest = p;
	for (int dy = -1; dy <= 1; ++dy) {
		int ty = clamp(p.y + dy, 0, max_src.y);
		for (int dx = -1; dx <= 1; ++dx) {
			if (dx == 0 && dy == 0) {
				continue;
			}
			ivec2 tap = ivec2(clamp(p.x + dx, 0, max_src.x), ty);
			float d = texelFetch(depth, tap, 0).r;
			if (d > z) {
				z = d;
				closest = tap;
			}
		}
	}

	vec2 closest_uv = (vec2(closest) + 0.5 + params.jitter) / params.render_size;
	vec4 clip = vec4(2.0 * closest_uv - 1.0, z, 1.0);
	float vz = dot(vec4(params.inverse_projection[0].z, params.inverse_projection[1].z, params.inverse_projection[2].z, params.inverse_projection[3].z), clip);
	float vw = dot(vec4(params.inverse_projection[0].w, params.inverse_projection[1].w, params.inverse_projection[2].w, params.inverse_projection[3].w), clip);
	vec4 prev = params.reprojection * clip;
	float old_vz = dot(vec4(params.previous_inverse_projection[0].z, params.previous_inverse_projection[1].z, params.previous_inverse_projection[2].z, params.previous_inverse_projection[3].z), prev);
	float old_vw = dot(vec4(params.previous_inverse_projection[0].w, params.previous_inverse_projection[1].w, params.previous_inverse_projection[2].w, params.previous_inverse_projection[3].w), prev);
	float g_linear_z = clamp(finite_value(-vz / max(vw, 1e-8)), 0.0, 65000.0);
	float g_expected_z = prev.w > 0.0 ? clamp(finite_value(-old_vz / max(old_vw, 1e-8)), 0.0, 65000.0) : -1.0;

	vec2 v = texelFetch(velocity, closest, 0).rg;
	if (params.static_motion != 0u || all(equal(v, vec2(-1.0))) || any(isnan(v)) || any(isinf(v))) {
		v = prev.xy / max(prev.w, 1e-8) * 0.5 + 0.5 - closest_uv;
	} else if (params.multiview != 0u) {
		v *= vec2(-0.5, 0.5);
	}
	vec2 g_motion = clamp(vec2(finite_value(v.x), finite_value(v.y)), vec2(-2.0), vec2(2.0));

	vec2 uv = (vec2(p) + 0.5) / params.render_size;
	vec2 old_uv = uv + g_motion;

	hvec2 rm_raw = hvec2(texelFetch(reactive, p, 0).rg);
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
