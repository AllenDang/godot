#[compute]
#version 450
#VERSION_DEFINES

layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 0, rgba32f) uniform writeonly image2D spectrum;
layout(push_constant, std430) uniform Forcing {
	vec2 wind;
	float storm;
	float time;
} lake;

const float TAU = 6.28318530718;
const float DK = TAU / 128.0;

// Box-Muller coefficients stay phase coherent when the wind changes.
vec2 gaussian(ivec2 cell) {
	uvec2 h = uvec2(cell) * 1664525u + 1013904223u;
	h ^= h.yx * 2246822519u;
	h = (h ^ (h >> 16)) * 3266489917u;
	h ^= h.yx >> 13;
	vec2 u = (vec2(h >> 8) + 0.5) / 16777216.0;
	return sqrt(-2.0 * log(u.x)) * vec2(cos(TAU * u.y), sin(TAU * u.y));
}

vec2 mul_complex(vec2 x, vec2 y) {
	return x.x * y + x.y * vec2(-y.y, y.x);
}

void main() {
	ivec2 px = ivec2(gl_GlobalInvocationID.xy);
	ivec2 cell = ((px + 128) & 255) - 128;
	// Suppress the self-conjugate DC and Nyquist lines.
	if (all(equal(cell, ivec2(0))) || any(equal(cell, ivec2(-128)))) {
		imageStore(spectrum, px, vec4(0));
		return;
	}
	vec2 k = vec2(cell) * DK;
	float r = length(k);
	vec2 dir = k / r;
	float speed = length(lake.wind);
	vec2 axis = speed > 0.01 ? lake.wind / speed : vec2(1, 0);
	float fetch = smoothstep(0.0, 18.0, speed);
	float omega = sqrt(9.81 * r);
	float peak = sqrt(9.81 * TAU / (4.3 + 8.7 * fetch + 3.1 * lake.storm));
	float q = (omega - peak) / (peak * (omega < peak ? 0.07 : 0.09));
	float enhancement = pow(3.3, exp(-0.5 * q * q));
	float energy = 0.0081 * 9.81 * 9.81 * exp(-1.25 * pow(peak / omega, 4.0)) * enhancement / pow(omega, 5.0);
	// S(omega) d(omega)/dk / k, normalized cos^2 directional spread,
	// integrated over one Fourier cell. The inverse uses series coefficients.
	float scale = sqrt(0.25 * energy * (0.5 * omega / (r * r)) * (4.0 / TAU)) * DK;
	scale *= (0.54 + 0.65 * fetch + 0.72 * lake.storm);
	float alignment = dot(dir, axis);
	vec2 phase = vec2(cos(omega * lake.time), -sin(omega * lake.time));
	vec2 f = mul_complex(gaussian(cell), phase) * max(alignment, 0.0);
	vec2 b = mul_complex(gaussian(-cell), phase) * max(-alignment, 0.0);
	vec2 h = (f + b * vec2(1, -1)) * scale;
	// Two complex transforms recover three real fields H and Dx + i Dz.
	// +i compresses the horizontal map at a positive height crest.
	vec2 chop = vec2(-h.y, h.x) * (0.85 + 0.62 * lake.storm);
	imageStore(spectrum, px, vec4(h, mul_complex(chop, dir)));
}
