#[compute]
#version 450
#VERSION_DEFINES
#include "temporal_reconstruction_inc.glsl"

layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 1) uniform sampler2D motion_depth_clip_alpha;
layout(set = 0, binding = 2) uniform sampler2D ycocg_color;
layout(set = 0, binding = 3) uniform sampler2D prev_motion_depth;
layout(set = 0, binding = 4, rgba16f) uniform restrict writeonly image2D activation;

void main() {
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	ivec2 size = textureSize(motion_depth_clip_alpha, 0);
	if (any(greaterThanEqual(p, size))) {
		return;
	}
	vec4 m = texelFetch(motion_depth_clip_alpha, p, 0);
	vec2 uv = (vec2(p) + 0.5 + params.jitter) / vec2(size);
	vec2 old_uv = uv + m.xy + params.previous_jitter;
	float expected = texelFetch(ycocg_color, p, 0).a;
	float confidence = 0.0;
	float motion_clip = 1.0;
	if (params.reset == 0u && expected >= 0.0 && inside(old_uv) && m.a <= 0.85) {
		vec4 prev = textureLod(prev_motion_depth, old_uv, 0.0);
		float plane_error = abs(expected - prev.z) / max(expected, 0.01);
		float delta = length((m.xy - prev.xy) * params.target_size);
		motion_clip = smoothstep(0.5, 2.5, delta);
		float depth_clip = smoothstep(0.01, 0.035, plane_error);
		float reaction = max(m.a, prev.a);
		confidence = (1.0 - depth_clip) * (1.0 - motion_clip) * (1.0 - reaction);
	}
	imageStore(activation, p, vec4(m.xy, motion_clip, confidence));
}
