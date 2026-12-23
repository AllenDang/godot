#[compute]
#version 450
#VERSION_DEFINES
#include "../cloud_density_inc.glsl"

// One workgroup selects a dense column, without a GPU->CPU readback.
// Texel 0 stores flash radiance and direct solar visibility at the viewer.
// Texels 1..3 anchor the two trunk capsules and the primary fork (km).
layout(local_size_x = 64) in;
layout(rgba32f, set = 0, binding = 0) uniform writeonly image2D result;
shared vec4 candidates[64];

void main() {
	uint lane = gl_LocalInvocationIndex;
	vec4 best = vec4(0);
	if (p.lightning_color_intensity.a > 0.0) {
		float angle = float(lane) * 2.39996323;
		float distance_km = sqrt(float(lane)) * 0.098;
		vec2 xz = p.lightning_pos_radius.xz + vec2(cos(angle), sin(angle)) * distance_km;
		for (int i = 0; i < 4; ++i) {
			float altitude = p.lightning_pos_radius.y + (float(i) - 2.0) * 0.14 * p.shell.y;
			vec3 world = vec3(xz.x, altitude, xz.y);
			Deck deck;
			float h;
			float rho = density_at(world - p.eye.xyz, deck, h);
			if (rho <= 0.0) {
				continue;
			}
			float score = rho * (0.2 + deck.type * deck.type + deck.rain) / (1.0 + 1.35 * distance_km + 2.0 * h);
			if (score > best.w) {
				best = vec4(world, score);
			}
		}
	}
	candidates[lane] = best;
	barrier();
	for (uint stride = 32u; stride > 0u; stride >>= 1u) {
		if (lane < stride && candidates[lane + stride].w > candidates[lane].w) {
			candidates[lane] = candidates[lane + stride];
		}
		barrier();
	}
	if (lane != 0u) {
		return;
	}
	float visibility = 0.0, solar_transmission = 0.0;
	// Only the physical sky distinguishes sun from a primary moon.
	if (p.rain_virga_params.w > 0.0 && p.gain.w > 0.0 && p.sun.y > 0.02 && p.sun.w > 0.0) {
		float start = max(0.0, (p.shell.x - p.eye.y) / p.sun.y);
		float end = max(start, (p.shell.x + p.shell.y - p.eye.y) / p.sun.y);
		float tau = 0.0;
		float ds = (end - start) / 16.0;
		for (int i = 0; i < 16 && tau < 9.0 && ds > 0.0; ++i) {
			Deck deck;
			float h;
			tau += 3.8 * ds * density_at(p.sun.xyz * (start + ds * (float(i) + 0.5)), deck, h);
		}
		float trans = incident(p.sun, max(0.001, p.eye.y)).g / max(1e-6, p.gain.g * p.sun.w);
		solar_transmission = clamp(trans, 0.0, 1.0);
		visibility = exp(-tau) * solar_transmission;
	}
	vec3 core = candidates[0].w > 0.0 ? candidates[0].xyz : p.lightning_pos_radius.xyz;
	vec3 axis = core - p.eye.xyz;
	vec3 side = normalize(vec3(-axis.z, 0.0, axis.x));
	vec3 knee = vec3(core.x, mix(p.shell.x, core.y, 0.19), core.z) - side * 0.12;
	vec3 fork = knee + side * 0.52 + vec3(0.12, -0.32, 0.09);
	imageStore(result, ivec2(0), vec4(p.lightning_color_intensity.rgb * p.lightning_color_intensity.a, visibility));
	imageStore(result, ivec2(1, 0), vec4(core, p.lightning_pos_radius.w));
	imageStore(result, ivec2(2, 0), vec4(knee, 0));
	imageStore(result, ivec2(3, 0), vec4(fork, solar_transmission));
}
