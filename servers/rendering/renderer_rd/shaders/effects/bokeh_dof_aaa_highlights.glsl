#[vertex]
#version 450
#VERSION_DEFINES
layout(set = 0, binding = 0) uniform sampler2D source;
layout(set = 0, binding = 1) uniform sampler2D highlights;
layout(location = 0) flat out vec4 emitter; // xy = center, z = abs_radius, w = normalization
layout(location = 1) flat out vec3 radiance;

void main() {
	ivec2 size = textureSize(source, 0);
	ivec2 p = ivec2(gl_InstanceIndex % size.x, gl_InstanceIndex / size.x);
	vec4 light = texelFetch(highlights, p, 0);
#ifdef NEAR_HIGHLIGHTS
	if (light.a >= 0.0) {
		gl_Position = vec4(0.0, 0.0, 0.0, 1.0);
		return;
	}
	float norm = -light.a;
#else
	if (light.a <= 0.0) {
		gl_Position = vec4(0.0, 0.0, 0.0, 1.0);
		return;
	}
	float norm = light.a;
#endif
	float abs_radius = abs(texelFetch(source, p, 0).a);
	emitter = vec4(vec2(p) + 0.5, abs_radius, norm);
	radiance = light.rgb * norm;
	const vec2 corners[6] = vec2[](vec2(-1,-1), vec2(1,-1), vec2(-1,1), vec2(-1,1), vec2(1,-1), vec2(1,1));
	vec2 pixel = emitter.xy + corners[gl_VertexIndex] * (abs_radius + 1.0);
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
	vec2 field = field_position(emitter.xy, vec2(textureSize(source, 0)));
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
