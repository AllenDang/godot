#[compute]
#version 450
#VERSION_DEFINES

layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 0, rgba32f) uniform readonly image2D spatial;
layout(set = 0, binding = 1, rgba16f) uniform writeonly image2D displacement;
layout(set = 0, binding = 2, rgba16f) uniform writeonly image2D normal_foam;

vec3 wave(ivec2 px) {
	return imageLoad(spatial, px & 255).zxw;
}

void main() {
	ivec2 px = ivec2(gl_GlobalInvocationID.xy);
	// The two-texel central difference spans one meter.
	vec3 dx = wave(px + ivec2(1, 0)) - wave(px - ivec2(1, 0)) + vec3(1, 0, 0);
	vec3 dz = wave(px + ivec2(0, 1)) - wave(px - ivec2(0, 1)) + vec3(0, 0, 1);
	vec3 n = cross(dz, dx);
	float foam = 1.0 - smoothstep(0.58, 0.88, n.y);
	imageStore(displacement, px, vec4(wave(px), n.y));
	imageStore(normal_foam, px, vec4(normalize(vec3(n.x, max(0.1, n.y), n.z)), foam));
}
