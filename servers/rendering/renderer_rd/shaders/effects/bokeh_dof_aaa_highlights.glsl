#[vertex]
#version 450
#VERSION_DEFINES
#include "bokeh_dof_aaa_inc.glsl"

const uint MAX_HIGHLIGHT_EMITTERS = 16384u;

struct HighlightEmitter {
	vec4 pos_rad_norm; // xy = center, z = abs_radius, w = normalization
	vec4 radiance_pad; // rgb = light.rgb * norm
};

layout(set = 0, binding = 0) uniform sampler2D source;
layout(set = 0, binding = 1, std430) readonly buffer EmitterList {
	HighlightEmitter emitters[];
} emitter_list;
layout(location = 0) flat out vec4 emitter; // xy = center, z = abs_radius, w = normalization
layout(location = 1) flat out vec3 radiance;

void main() {
	if (uint(gl_InstanceIndex) >= MAX_HIGHLIGHT_EMITTERS) {
		gl_Position = vec4(0.0, 0.0, 0.0, 1.0);
		return;
	}
	HighlightEmitter e = emitter_list.emitters[gl_InstanceIndex];
	emitter = e.pos_rad_norm;
	radiance = e.radiance_pad.rgb;
	ivec2 size = unpack_size(params.eff_half_packed);
	vec2 corner = vec2(
			(gl_VertexIndex == 1 || gl_VertexIndex >= 4) ? 1.0 : -1.0,
			(gl_VertexIndex == 2 || gl_VertexIndex == 3 || gl_VertexIndex == 5) ? 1.0 : -1.0);
	vec2 pixel = emitter.xy + corner * (emitter.z + 1.0);
	gl_Position = vec4(pixel / vec2(size) * 2.0 - 1.0, 0.0, 1.0);
}

#[fragment]
#version 450
#VERSION_DEFINES
#include "bokeh_dof_aaa_inc.glsl"
layout(set = 0, binding = 0) uniform sampler2D source;
layout(location = 0) flat in vec4 emitter;
layout(location = 1) flat in vec3 radiance;
layout(location = 0) out vec4 contribution;

void main() {
	vec2 offset = emitter.xy - gl_FragCoord.xy;
	vec2 field = field_position(emitter.xy, vec2(unpack_size(params.eff_half_packed)));
	float w = footprint(offset, emitter.z, field);
	float rho = footprint_rho(offset, emitter.z);
#ifdef NEAR_HIGHLIGHTS
	vec3 tint = bokeh_loca_tint(rho, -1.0, params.chromatic_aberration);
	float cov = clamp(2.0 * emitter.w * w, 0.0, 1.0);
	contribution = vec4(radiance * w * tint, cov);
#else
	float receiver = texelFetch(source, ivec2(gl_FragCoord.xy), 0).a;
	// Near coverage is applied later, once, to the entire background layer.
	if (receiver >= -0.25) {
		w *= smoothstep(0.25, 0.75, receiver) * smoothstep(receiver - 1.0, receiver + 0.5, emitter.z + 0.75);
	}
	vec3 tint = bokeh_loca_tint(rho, 1.0, params.chromatic_aberration);
	contribution = vec4(radiance * w * tint, 0.0);
#endif
}
