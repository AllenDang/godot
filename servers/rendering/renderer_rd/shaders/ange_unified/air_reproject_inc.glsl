#include "screen_cloud_view_inc.glsl"
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba16f, set = 0, binding = 0) uniform writeonly image2D filtered;
layout(set = 0, binding = 1) uniform sampler2D current;
layout(set = 0, binding = 2) uniform sampler2D distances;
layout(set = 0, binding = 3) uniform sampler2D history;
layout(set = 0, binding = 4) uniform sampler2D old_distances;

vec4 ycocg(vec4 c) {
	return vec4(dot(c.rgb, vec3(0.25, 0.5, 0.25)), (c.r - c.b) * 0.5, (-c.r + 2.0 * c.g - c.b) * 0.25, c.a);
}
vec4 rgb(vec4 c) {
	return vec4(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z, c.w);
}
// Test each tap before interpolation to prevent silhouette leaks.
bool previous_air_ray(ivec2 id, ivec2 size, vec4 meta, vec3 eye, vec3 ray, out vec4 result, out float confidence, out float mean_t) {
	vec3 world = eye + ray * meta.y - view.drift.xyz;
	vec4 clip = view.prev_view_proj * vec4(world, 1.0);
#if defined(LOCAL_FOG_SURFACE) && !defined(WORLD_SHAFTS)
	if (meta.x >= 80000.0) {
		clip = view.prev_view_proj * vec4(view.previous_eye.xyz + ray * meta.x, 1.0);
	}
#endif
	vec2 uv = clip.xy / max(clip.w, 1e-6) * 0.5 + 0.5;
	if (clip.w <= 0.0 || any(greaterThanEqual(abs(uv - 0.5), vec2(0.5)))) {
		return false;
	}
	float expected = distance(world, view.previous_eye.xyz);
	float surface = meta.x >= 80000.0 ? 80000.0 : distance(eye + ray * meta.x, view.previous_eye.xyz);
#ifdef LOCAL_FOG_SURFACE
	vec2 pos = vec2(id) + (uv - meta.zw) * vec2(size);
#else
	vec2 pos = uv * vec2(size) - 0.5;
#endif
	vec4 previous = vec4(0);
	float weight = 0.0, moment = 0.0;
	ivec2 base = ivec2(floor(pos));
	for (int i = 0; i < 4; ++i) {
		ivec2 tap = base + ivec2(i & 1, i >> 1);
		if (any(lessThan(tap, ivec2(0))) || any(greaterThanEqual(tap, size))) {
			continue;
		}
		vec2 old = texelFetch(old_distances, tap, 0).xy;
#if defined(LOCAL_FOG_SURFACE) && !defined(WORLD_SHAFTS)
		old.y = old.x;
#endif
		if (old.y <= 0.0 || abs(old.x - surface) > 0.03 * surface ||
				abs(old.y - expected) > max(20.0, 0.20 * expected)) {
			continue;
		}
		vec2 w = 1.0 - abs(vec2(tap) - pos);
		previous += texelFetch(history, tap, 0) * (w.x * w.y);
		moment += old.y * (w.x * w.y);
		weight += w.x * w.y;
	}
	if (weight <= 0.0) {
		return false;
	}
	result = previous / weight;
	confidence = weight;
	mean_t = meta.y + moment / weight - expected;
	return true;
}

bool previous_air(ivec2 id, ivec2 size, vec4 meta, out vec4 result, out float confidence, out float mean_t) {
	if (view.drift.w == 0.0 || meta.y <= 0.0) {
		return false;
	}
	vec3 eye, ray;
	camera_ray(meta.zw, eye, ray);
	return previous_air_ray(id, size, meta, eye, ray, result, confidence, mean_t);
}

#ifdef LOCAL_FOG_SURFACE
#ifndef WORLD_SHAFTS
shared vec4 fog_samples[100];
shared uint s_has_fog;
#endif

void main() {
	ivec2 id = ivec2(gl_GlobalInvocationID.xy), size = imageSize(filtered);
#ifndef WORLD_SHAFTS
	id += ivec2(view.spectral.zw);
	uint lane = gl_LocalInvocationIndex;
	if (lane == 0u) {
		s_has_fog = 0u;
	}
	barrier();
	// An 8x8 half-resolution tile and its one-texel halo cover every
	// possible depth-accepted 3x3 neighborhood, including clamped edges.
	for (int i = int(lane); i < 100; i += 64) {
		ivec2 tap = ivec2(view.spectral.zw) + ivec2(gl_WorkGroupID.xy) * 8 + ivec2(i % 10, i / 10) - 1;
		vec4 c = texelFetch(current, clamp(tap, ivec2(0), size - 1), 0);
		fog_samples[i] = c;
		if (c != vec4(0, 0, 0, 1)) {
			atomicOr(s_has_fog, 1u);
		}
	}
	barrier();
	if (any(greaterThanEqual(id, size))) {
		return;
	}
	int center = int(gl_LocalInvocationID.y) * 10 + int(gl_LocalInvocationID.x) + 11;
	vec4 sample_now = fog_samples[center];
	// With identity everywhere, sigma is exactly zero. Even nonempty
	// reprojected history clips to identity, so overwrite it this frame.
	if (s_has_fog == 0u) {
		imageStore(filtered, id, sample_now);
		return;
	}
#else
	if (any(greaterThanEqual(id, size))) {
		return;
	}
	vec4 sample_now = texelFetch(current, id, 0);
#endif
	vec4 meta = texelFetch(distances, id, 0);
#ifndef WORLD_SHAFTS
	meta = vec4(meta.xx, fog_sample_uv(id, view.spectral.xy, meta.xy));
#endif
	vec4 previous;
	float weight, mean_t;
	if (previous_air(id, size, meta, previous, weight, mean_t)) {
		vec4 mean = vec4(0), square = vec4(0);
		float count = 0.0;
		for (int y = -1; y <= 1; ++y) {
			for (int x = -1; x <= 1; ++x) {
				ivec2 tap = clamp(id + ivec2(x, y), ivec2(0), size - 1);
				if (abs(texelFetch(distances, tap, 0).x - meta.x) > 0.03 * meta.x) {
					continue;
				}
#ifndef WORLD_SHAFTS
				vec4 v = ycocg(fog_samples[center + y * 10 + x]);
#else
				vec4 v = ycocg(texelFetch(current, tap, 0));
#endif
				mean += v;
				square += v * v;
				count += 1.0;
			}
		}
		mean /= count;
		vec4 sigma = sqrt(max(square / count - mean * mean, vec4(0))) * 1.25;
		vec4 clipped = clamp(ycocg(previous), mean - sigma, mean + sigma);
#ifndef WORLD_SHAFTS
		sample_now = mix(sample_now, rgb(mean), 0.22);
#endif
		sample_now = mix(sample_now, rgb(clipped), 0.90 * weight);
	}
	imageStore(filtered, id, clamp(sample_now, vec4(0), vec4(64000, 64000, 64000, 1)));
}
#endif
