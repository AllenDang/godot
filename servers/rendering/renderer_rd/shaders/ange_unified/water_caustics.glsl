#[compute]
#version 450
#VERSION_DEFINES
layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 0) uniform sampler2D detail_atlas;
layout(set = 0, binding = 1, r16f) uniform writeonly image2D water_caustics_map;
layout(push_constant, std430) uniform Caustics {
	vec3 sun_dir;
	float time;
	vec4 ocean; // Wind vector, speed and active ocean weight.
} pc;

shared vec2 offsets[10][10];
const float tile = 15.48; // Three periods of the 12 m * .43 Gerstner band.

// Integer wave numbers keep both the phase and its slope periodic.
vec2 slope(vec2 uv, vec2 cycles, float strength, float phase) {
	float k = length(cycles) * (6.2831853 / tile);
	return normalize(cycles) * strength * cos(6.2831853 * dot(cycles, uv) - sqrt(9.81 * k) * pc.time * mix(1.0, clamp(pc.ocean.z / 8.0, 0.45, 1.8), pc.ocean.w) + phase);
}

vec2 projected_offset(vec2 uv) {
	vec2 gradient = slope(uv, vec2(2, -2), 0.105, 3.1)
			+ slope(uv, vec2(9, 4), 0.075, 0.0)
			+ slope(uv, vec2(-7, 16), 0.060, 1.7)
			+ slope(uv, vec2(21, -11), 0.052, 4.3)
			+ slope(uv, vec2(18, 27), 0.034, 2.25);
	if (pc.ocean.w > 0.0 && dot(pc.ocean.xy,pc.ocean.xy) > 0.01) {
		vec2 band = round(pc.ocean.xy * 6.0);
		gradient += slope(uv, band, 0.115, 0.0) + slope(uv, band * 2.0 + vec2(-1, 2), 0.065, 1.7);
	}
	// The atlas alpha now varies over wind patches. Use the finer, warped
	// height detail at an integer repeat to retain short, periodic ripples.
	float ripple = textureLod(detail_atlas, uv * vec2(2.0, 1.0) + vec2(0.011, -0.015) * pc.time, 1.5).r - 0.43;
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
	// Resolve the zero contour across steep folds. A pixel-wide footprint
	// avoids turning a thin arc into isolated hot texels as the waves move.
	vec2 mid = offsets[y][x];
	vec2 dxx = (offsets[y][x+1] + offsets[y][x-1] - 2.0*mid) / pitch;
	vec2 dyy = (offsets[y+1][x] + offsets[y-1][x] - 2.0*mid) / pitch;
	vec2 dxy = (offsets[y+1][x+1] + offsets[y-1][x-1] - offsets[y-1][x+1] - offsets[y+1][x-1]) * (0.25/pitch);
	vec2 grad = transpose(mat2(dxx,dxy)) * vec2(dy.y,-dy.x) + transpose(mat2(dxy,dyy)) * vec2(-dx.y,dx.x);
	float width2 = clamp(0.48 * dot(grad,grad), 0.024, 0.28);
	float focus = width2 / (width2 + det_J * det_J);
	float intensity = 6.2 * focus * focus + 0.52 * focus;
	imageStore(water_caustics_map, ivec2(gl_GlobalInvocationID.xy), vec4(intensity));
}
