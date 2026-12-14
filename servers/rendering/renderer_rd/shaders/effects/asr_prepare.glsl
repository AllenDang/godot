#[compute]
#version 450
#VERSION_DEFINES

#define TEMPORAL_INPUT
#include "temporal_reconstruction_inc.glsl"

layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

layout(set = 0, binding = 5) uniform sampler2D prev_luma_depth;
layout(set = 0, binding = 6, rgba16f) uniform restrict writeonly image2D out_ycocg;
layout(set = 0, binding = 7, rgba16f) uniform restrict writeonly image2D out_motion;
layout(set = 0, binding = 8, rg16f) uniform restrict writeonly image2D out_luma_depth;

// Arm ASR Pass 1 (Prepare + Lock/Disocclusion):
// Converts HDR color into Karis-perceptual YCoCg, dilates foreground motion vectors,
// and computes combined depth + temporal-luma disocclusion confidence at render resolution.
void main() {
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	ivec2 size = ivec2(params.render_size);
	if (any(greaterThanEqual(p, size))) {
		return;
	}

	vec3 c = finite_hdr(texelFetch(color, p, 0).rgb);
	vec3 y_lin = ycocg(c);
	vec3 y = y_lin / (1.0 + max(y_lin.x, 0.0));

	Geometry g = geometry_at(p);
	vec2 uv = (vec2(p) + 0.5) / vec2(size);
	vec2 old_uv = uv + g.motion;

	vec2 rm_raw = texelFetch(reactive, p, 0).rg;
	float coverage = clamp(finite_value(rm_raw.r), 0.0, 1.0);
	float shading_change = clamp(finite_value(rm_raw.g), 0.0, 1.0);
	float reactive_w = max(coverage, 0.7 * shading_change);

	float confidence = 0.0;
	if (params.reset == 0u && inside(old_uv) && g.expected_z >= 0.0 && coverage <= 0.85) {
		vec2 prev_rsize = max(params.prev_render_size, vec2(1.0));
		vec2 prev_uv = clamp(old_uv * prev_rsize, vec2(0.5), prev_rsize - 0.5) / vec2(textureSize(prev_luma_depth, 0));
		vec2 prev_ld = textureLod(prev_luma_depth, prev_uv, 0.0).rg;
		float prev_z = finite_value(prev_ld.r);
		float prev_luma = finite_value(prev_ld.g);
		float z_err = abs(g.expected_z - prev_z) / max(g.expected_z, 0.01);
		float luma_diff = abs(y.x - prev_luma);
		if (z_err <= 0.055) {
			float depth_conf = 1.0 - smoothstep(0.025, 0.055, z_err);
			float luma_conf = 1.0 - 0.45 * smoothstep(0.18, 0.55, luma_diff);
			confidence = depth_conf * luma_conf * (1.0 - 0.85 * coverage) * (1.0 - 0.50 * shading_change);
		}
	}

	imageStore(out_ycocg, p, vec4(y, reactive_w));
	imageStore(out_motion, p, vec4(g.motion, confidence, reactive_w));
	imageStore(out_luma_depth, p, vec4(g.linear_z, y.x, 0.0, 0.0));
}
