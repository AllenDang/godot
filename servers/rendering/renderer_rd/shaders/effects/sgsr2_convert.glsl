#[compute]
#version 450
#VERSION_DEFINES
#define TEMPORAL_INPUT
#include "temporal_reconstruction_inc.glsl"

layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 6, rgba16f) uniform restrict writeonly image2D motion_depth_clip_alpha;
layout(set = 0, binding = 7, rgba16f) uniform restrict writeonly image2D ycocg_color;

void main() {
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	if (any(greaterThanEqual(p, ivec2(params.render_size)))) {
		return;
	}
	Geometry g = geometry_at(p);
	float coverage = clamp(finite_value(texelFetch(reactive, p, 0).r), 0.0, 1.0);
	vec3 y = ycocg(finite_hdr(texelFetch(color, p, 0).rgb));
	imageStore(motion_depth_clip_alpha, p, vec4(g.motion, g.linear_z, coverage));
	// Encode the predicted plane in A. A negative value rejects behind-camera samples.
	imageStore(ycocg_color, p, vec4(y, g.expected_z));
}
