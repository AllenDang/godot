#[compute]
#version 450
#VERSION_DEFINES

#define TEMPORAL_HISTORY
#include "temporal_reconstruction_inc.glsl"
#include "temporal_catmull_rom_inc.glsl"

layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

layout(set = 0, binding = 1) uniform sampler2D in_ycocg;
layout(set = 0, binding = 2) uniform sampler2D in_motion;
layout(set = 0, binding = 3, rgba16f) uniform restrict writeonly image2D out_history;

// Fast Lanczos-2 approximation without SFU sin(): (1 - x^2 / 4)^2 * (1 - x^2) over r <= 1.25.
float fast_lanczos(float r2) {
	float t = clamp(1.0 - r2 * 0.64, 0.0, 1.0);
	return t * t * exp(-2.8 * r2);
}

// Arm ASR Pass 2 (Sub-Pixel Lanczos Accumulation + Anti-Ringing Catmull-Rom History):
// 2-dispatch mobile upscaler with native DRS sub-rect support, variance-guided YCoCg clipping,
// and direct history output consumed by TonemapMobile (zero extra PUBLISH copy).
void main() {
	ivec2 dst = ivec2(gl_GlobalInvocationID.xy);
	ivec2 target = ivec2(params.target_size);
	if (any(greaterThanEqual(dst, target))) {
		return;
	}

	ivec2 size = ivec2(params.render_size);
	vec2 uv = (vec2(dst) + 0.5) * params.inv_target_size;
	vec2 q = uv * vec2(size) - params.jitter;
	ivec2 center = ivec2(floor(q));
	ivec2 base = ivec2(floor(q - 0.5));

	vec3 low = vec3(65000.0), high = -low;
	vec3 sum = vec3(0.0);
	float mass = 0.0;
	vec3 mu = vec3(0.0), m2 = vec3(0.0);
	float weight = 0.0;

	// 3x3 unrolled neighborhood: Lanczos current splat + perceptual Welford variance + Karis firefly damping.
	for (int dy = -1; dy <= 1; ++dy) {
		for (int dx = -1; dx <= 1; ++dx) {
			ivec2 tap = center + ivec2(dx, dy);
			vec2 d = vec2(tap) + 0.5 - q;
			vec3 y = texelFetch(in_ycocg, clamp(tap, ivec2(0), size - 1), 0).rgb;
			float r2 = dot(d, d);
			float karis = 1.0 / (1.0 + 1.25 * max(y.x, 0.0));
			float lanc = fast_lanczos(r2) * karis;
			sum += lanc * y;
			mass += lanc;
			if (central_tap(tap, base)) {
				low = min(low, y);
				high = max(high, y);
			}
			float w = exp(-2.25 * r2) * step(r2, 1.5 * 1.5);
			vec3 delta = y - mu;
			weight += w;
			mu += delta * (w / max(weight, 1e-12));
			m2 += w * delta * (y - mu);
		}
	}

	vec3 current = clamp(sum / max(mass, 1e-12), low, high);
	vec3 sigma = sqrt(max(m2 / max(weight, 1e-12), vec3(0.0)));

	vec4 mv = texelFetch(in_motion, clamp(center, ivec2(0), size - 1), 0);
	vec2 old_uv = uv + mv.xy;
	float confidence = clamp(mv.z, 0.0, 1.0);
	float reactive_w = clamp(mv.w, 0.0, 1.0);

	float speed = length(mv.xy * params.target_size);
	float gamma = mix(1.30, 0.82, smoothstep(0.0, 1.5, speed)) * mix(1.0, 0.72, reactive_w);
	float d_min = clamp(length(floor(q) + 0.5 - q), 0.0, 0.75);
	float proximity = mix(0.28, 1.0, exp(-3.5 * d_min * d_min));
	float alpha_min = mix(0.045, 0.14, reactive_w);

	vec4 resolved = accumulate_history(old_uv, current, mu, gamma * sigma, confidence, alpha_min, proximity);
	imageStore(out_history, dst, resolved);
}
