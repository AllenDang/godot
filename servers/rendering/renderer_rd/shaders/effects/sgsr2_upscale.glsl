#[compute]
#version 450
#VERSION_DEFINES
#define TEMPORAL_HISTORY
#include "temporal_reconstruction_inc.glsl"
#include "temporal_catmull_rom_inc.glsl"

layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 1) uniform sampler2D ycocg_color;
layout(set = 0, binding = 2) uniform sampler2D activation;
layout(set = 0, binding = 3, rgba16f) uniform restrict writeonly image2D output_history;
layout(set = 0, binding = 4) uniform sampler2D current_motion_depth;

float lanczos2(float x) {
	if (abs(x) < 1e-4) {
		return 1.0;
	}
	float t = 3.14159265359 * x;
	return abs(x) < 2.0 ? 2.0 * sin(t) * sin(0.5 * t) / (t * t) : 0.0;
}

void main() {
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	if (any(greaterThanEqual(p, imageSize(output_history)))) {
		return;
	}
	ivec2 size = textureSize(ycocg_color, 0);
	vec2 uv = (vec2(p) + 0.5) * params.inv_target_size;
	vec2 q = uv * vec2(size) - params.jitter - 0.5;
	ivec2 base = ivec2(floor(q));
	ivec2 act_ip = clamp(ivec2(floor(q + 0.5)), ivec2(0), size - 1);
	vec2 act_data = texelFetch(activation, act_ip, 0).rg;
	vec2 motion_xy = texelFetch(current_motion_depth, act_ip, 0).xy;
	vec4 lock_data = vec4(motion_xy, act_data.x, act_data.y);
	vec3 sum = vec3(0), mu = vec3(0), m2 = vec3(0);
	vec3 low = vec3(65000.0), high = -low;
	float total = 0.0, mass = 0.0;
	for (int i = 0; i < 16; ++i) {
		ivec2 tap = base + ivec2(i % 4 - 1, i / 4 - 1);
		vec2 d = vec2(tap) - q;
		vec3 y = to_perceptual(texelFetch(ycocg_color, clamp(tap, ivec2(0), size - 1), 0).rgb);
		float w = lanczos2(d.x) * lanczos2(d.y);
		sum += w * y;
		total += w;
		// Signed reconstruction weights cannot be used as variance probabilities.
		float density = exp(-1.5 * dot(d, d));
		vec3 delta = y - mu;
		mass += density;
		mu += delta * (density / mass);
		m2 += density * delta * (y - mu);
		// Outer lobes shape the response but cannot widen the local range.
		if (central_tap(tap, base)) {
			low = min(low, y);
			high = max(high, y);
		}
	}
	vec3 current = clamp(sum / max(total, 1e-5), low, high);
	vec3 sigma = sqrt(max(m2 / mass, vec3(0)));
	float stable = 1.0 - smoothstep(0.25, 2.0, length(lock_data.xy * params.target_size));
	float detail = smoothstep(0.05, 0.35, sigma.x / max(mu.x, 0.01));
	float temporal_lock = lock_data.w * stable * detail;
	vec3 extent = sigma * mix(1.15, 1.8, temporal_lock) * (1.0 - 0.4 * lock_data.z);
	vec4 result = accumulate_history(uv + lock_data.xy, current, mu, extent, lock_data.w, mix(0.10, 0.04, temporal_lock), 1.0);
	imageStore(output_history, p, result);
}
