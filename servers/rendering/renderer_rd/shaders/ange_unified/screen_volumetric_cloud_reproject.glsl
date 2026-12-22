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
shared uint s_has_cloud;

void main() {
	int lane = int(gl_LocalInvocationIndex);
	if (lane == 0) {
		s_has_cloud = 0u;
	}
	barrier();
	if (lane < 36) {
		ivec2 source = ivec2(gl_WorkGroupID.xy) * 4 + ivec2(lane % 6, lane / 6) - 1;
		source = clamp(source, ivec2(0), textureSize(current, 0) - 1);
		vec4 c = texelFetch(current, source, 0);
		vec4 s = texelFetch(distances, source, 0);
		// Store pre-converted linear YCoCg once per halo texel (36 vs 64*9 = 576 conversions!).
		colors[lane] = ycocg(c);
		samples[lane] = s;
		if (s.y > 0.0 || c.a < 0.9999 || any(greaterThan(c.rgb, vec3(0.0)))) {
			atomicOr(s_has_cloud, 1u);
		}
	}
	barrier();
	ivec2 pixel = ivec2(gl_GlobalInvocationID.xy), size = imageSize(filtered);
	if (any(greaterThanEqual(pixel, size))) {
		return;
	}
	// If no march sample in the 6x6 tile halo hit any cloud or virga, every pixel
	// in this 8x8 tile evaluates to (0,0,0,1) with mean_t=0; skip depth & 9-tap loop.
	if (s_has_cloud == 0u) {
		imageStore(filtered, pixel, vec4(0.0, 0.0, 0.0, 1.0));
		imageStore(history_depth, pixel, vec4(0.0));
		return;
	}
	ivec2 quad = ivec2(gl_LocalInvocationID.xy) / 2 + 1;
	int center = quad.y * 6 + quad.x;
	vec4 local = samples[center];
	// The march records the actual center, including its silhouette override.
	vec2 size_f = vec2(size);
	bool measured = all(equal(pixel, ivec2(local.zw * size_f)));
	float acquired = view.previous_eye.w * 0.25;
	if (measured && acquired >= 1.0) {
		imageStore(filtered, pixel, clamp(rgb(colors[center]), vec4(0), vec4(64000, 64000, 64000, 1)));
		imageStore(history_depth, pixel, local);
		return;
	}
	vec2 uv = (vec2(pixel) + 0.5) / size_f;
	vec3 eye, ray;
	camera_ray(uv, eye, ray);
	float scene = scene_distance(uv, texelFetch(scene_depth, pixel, 0).r, eye);
	float depth_scale = max(0.25, 0.03 * scene);
	float weight = 0.0, count = 0.0, mean_t = 0.0;
	float anchor = 0.0, anchor_score = 1e6;
	vec4 sample_now = vec4(0);
	vec4 sum = vec4(0), square = vec4(0);
	for (int y = -1; y <= 1; ++y) {
		for (int x = -1; x <= 1; ++x) {
			int tap = center + y * 6 + x;
			vec4 m = samples[tap];
			// A layer entirely in front of both surfaces remains usable when
			// a thin disocclusion has no same-surface samples in this tile.
			float dz = abs(m.x - scene) / depth_scale;
			if (m.y > scene || (dz > 1.0 && (m.y == 0.0 || m.y > 0.85 * min(scene, m.x)))) {
				continue;
			}
			vec4 v = colors[tap];
			sum += v;
			square += v * v;
			count += 1.0;
			vec2 d = (m.zw - uv) * size_f;
			float score = dot(d, d);
			// A clear nearest ray may sit alongside a thin cloud. Keep an
			// independent hit estimate for reprojection across that boundary.
			if (m.y > 0.0 && score < anchor_score) {
				anchor = m.y;
				anchor_score = score;
			}
			// Continuous radial support also covers diagonal and shifted
			// silhouette samples. Only use depth falloff near the cloud layer.
			float edge = smoothstep(0.70, 1.0, m.y / max(0.01, min(scene, m.x)));
			float w = exp2(-0.56 * score) / (1.0 + 6.0 * edge * dz * dz);
			weight += w;
			sample_now += w * v;
			mean_t += w * m.y;
		}
	}
	vec4 previous;
	float confidence, optical;
	if (weight > 0.0) {
		sample_now /= weight;
		mean_t /= weight;
	} else {
		sample_now = vec4(0.0, 0.0, 0.0, 1.0);
	}
	if (measured) {
		sample_now = mix(sample_now, colors[center], acquired);
		mean_t = mix(mean_t, local.y, acquired);
	} else if (count > 0.0 && view.drift.w != 0.0 && anchor > 0.0 &&
			previous_air_ray(pixel, size, vec4(scene, anchor, uv), eye, ray, previous, confidence, optical) &&
			confidence >= 0.05 && optical > 0.0 && optical <= scene) {
		vec4 mean = sum / count;
		vec4 sigma = 1.75 * sqrt(max(square / count - mean * mean, vec4(0)));
		float keep = acquired * smoothstep(0.05, 0.65, confidence);
		sample_now = mix(sample_now, clamp(ycocg(previous), mean - sigma, mean + sigma), keep);
		mean_t = mix(mean_t, optical, keep);
	}
	imageStore(filtered, pixel, clamp(rgb(sample_now), vec4(0), vec4(64000, 64000, 64000, 1)));
	imageStore(history_depth, pixel, vec4(scene, mean_t, 0, 0));
}
