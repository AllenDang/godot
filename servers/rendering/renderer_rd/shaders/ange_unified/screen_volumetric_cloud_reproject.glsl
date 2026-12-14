#[compute]

#version 450
#VERSION_DEFINES
#include "air_reproject_inc.glsl"
layout(set = 0, binding = 5) uniform sampler2D scene_depth;
layout(rg32f, set = 0, binding = 6) uniform writeonly image2D history_depth;

// One 8x8 workgroup consumes a 4x4 march tile with a one-texel halo.
// Fetch each input pair once, including on odd-sized boundary groups.
shared vec4 colors[36];
shared vec4 samples[36];

void main() {
	int lane = int(gl_LocalInvocationIndex);
	if (lane < 36) {
		ivec2 source = ivec2(gl_WorkGroupID.xy) * 4 + ivec2(lane % 6, lane / 6) - 1;
		source = clamp(source, ivec2(0), textureSize(current, 0) - 1);
		colors[lane] = texelFetch(current, source, 0);
		samples[lane] = texelFetch(distances, source, 0);
	}
	barrier();
	ivec2 pixel = ivec2(gl_GlobalInvocationID.xy), size = imageSize(filtered);
	if (any(greaterThanEqual(pixel, size))) return;
	ivec2 quad = ivec2(gl_LocalInvocationID.xy) / 2 + 1;
	int centre = quad.y * 6 + quad.x;
	vec4 local = samples[centre];
	// The march records the actual centre, including its silhouette override.
	if (all(equal(pixel, ivec2(local.zw * vec2(size))))) {
		imageStore(filtered, pixel, colors[centre]);
		imageStore(history_depth, pixel, local);
		return;
	}
	vec2 uv = (vec2(pixel) + 0.5) / vec2(size);
	vec3 eye, ray;
	camera_ray(uv, eye, ray);
	float scene = scene_distance(uv, texelFetch(scene_depth, pixel, 0).r, eye);
	float best = 1e6, count = 0.0, mean_t = 0.0;
	float anchor = 0.0, anchor_score = 1e6;
	vec4 sample_now = vec4(0, 0, 0, 1);
	vec4 sum = vec4(0), square = vec4(0);
	for (int y = -1; y <= 1; ++y) for (int x = -1; x <= 1; ++x) {
		int tap = centre + y * 6 + x;
		vec4 m = samples[tap];
		if (abs(m.x - scene) > 0.03 * scene || m.y > scene) continue;
		vec4 c = colors[tap];
		vec4 v = ycocg(c);
		sum += v;
		square += v * v;
		count += 1.0;
		vec2 d = (m.zw - uv) * vec2(size);
		float score = dot(d, d);
		// A clear nearest ray may sit alongside a thin cloud. Keep an
		// independent hit estimate for reprojection across that boundary.
		if (m.y > 0.0 && score < anchor_score) {
			anchor = m.y;
			anchor_score = score;
		}
		if (score < best) {
			best = score;
			sample_now = c;
			mean_t = m.y;
		}
	}
	vec4 previous;
	float confidence, optical;
	if (previous_air(pixel, size, vec4(scene, anchor, uv), previous, confidence, optical) &&
			confidence > 0.25 && optical > 0.0 && optical <= scene) {
		vec4 mean = sum / count;
		vec4 sigma = 1.75 * sqrt(max(square / count - mean * mean, vec4(0)));
		sample_now = rgb(clamp(ycocg(previous), mean - sigma, mean + sigma));
		mean_t = optical;
	}
	imageStore(filtered, pixel, clamp(sample_now, vec4(0), vec4(64000,64000,64000,1)));
	imageStore(history_depth, pixel, vec4(scene, mean_t, 0, 0));
}
