#[compute]
#version 450
#VERSION_DEFINES
layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 0) uniform sampler2D detail_atlas;
layout(set = 0, binding = 1, r16f) uniform writeonly image2D water_caustics_map;
layout(push_constant, std430) uniform Caustics {
	vec3 sun_dir;
	float time;
} pc;

shared vec2 offsets[10][10];
const float tile = 25.8; // Five periods of the 12 m * .43 Gerstner band.

// Integer wave numbers keep both the phase and its slope periodic.
vec2 slope(vec2 uv, vec2 cycles, float strength, float phase) {
	float k = length(cycles) * (6.2831853 / tile);
	return normalize(cycles) * strength * cos(6.2831853 * dot(cycles, uv) - sqrt(9.81 * k) * pc.time + phase);
}

vec2 projected_offset(vec2 uv) {
	vec2 gradient = slope(uv, vec2(3, -4), 0.105, 3.1)
			+ slope(uv, vec2(9, 4), 0.075, 0.0)
			+ slope(uv, vec2(-7, 16), 0.060, 1.7)
			+ slope(uv, vec2(21, -11), 0.052, 4.3)
			+ slope(uv, vec2(18, 27), 0.034, 2.25);
	float ripple = textureLod(detail_atlas, uv + vec2(0.011, -0.015) * pc.time, 1.5).a - 0.5;
	gradient += vec2(0.045, -0.034) * ripple;
	vec3 n = normalize(vec3(-gradient.x, 1.0, -gradient.y));
	vec3 ray = refract(-pc.sun_dir, n, 1.0 / 1.333);
	return ray.xz * (4.0 / max(0.1, -ray.y));
}

void main() {
	float pitch = tile / float(imageSize(water_caustics_map).x);
	// One-texel halo. Differentiate offsets only, so no seam in the base plane.
	for (uint i = gl_LocalInvocationIndex; i < 100u; i += 64u) {
		ivec2 q = ivec2(i % 10u, i / 10u);
		vec2 p = vec2(gl_WorkGroupID.xy * 8u) + vec2(q) - 0.5;
		offsets[q.y][q.x] = projected_offset(fract(p * (pitch / tile)));
	}
	barrier();
	int x = int(gl_LocalInvocationID.x) + 1;
	int y = int(gl_LocalInvocationID.y) + 1;
	vec2 dx = vec2(1, 0) + (offsets[y][x + 1] - offsets[y][x - 1]) / (2.0 * pitch);
	vec2 dy = vec2(0, 1) + (offsets[y + 1][x] - offsets[y - 1][x]) / (2.0 * pitch);
	float det_J = dx.x * dy.y - dx.y * dy.x;
	float intensity = clamp(1.0 / max(abs(det_J), 0.10) - 0.55, 0.0, 4.5);
	imageStore(water_caustics_map, ivec2(gl_GlobalInvocationID.xy), vec4(intensity));
}
