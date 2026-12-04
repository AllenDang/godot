#[compute]

#version 450

#VERSION_DEFINES

#include "gi_screen_common_inc.glsl"

layout(local_size_x = 8, local_size_y = 8) in;
#ifdef AO_ONLY
layout(set = 0, binding = 0, r32f) uniform writeonly image2D dst_gi;
#else
layout(set = 0, binding = 0, rgba16f) uniform writeonly image2D dst_gi;
layout(set = 0, binding = 1, rgba8_snorm) uniform writeonly image2D dst_bent;
layout(set = 0, binding = 3) uniform sampler2D raw_bent;
layout(set = 0, binding = 7) uniform sampler2D history_bent;
#endif
layout(set = 0, binding = 2) uniform sampler2D raw_gi;
layout(set = 0, binding = 5) uniform sampler2D linear_depth;
layout(set = 0, binding = 6) uniform sampler2D history_gi;
layout(set = 0, binding = 8) uniform sampler2D history_depth;

float tap_weight(vec4 center, vec4 neighbor, int x, int y) {
	float dz = abs(neighbor.w - center.w) / max(center.w, 1e-5);
	float cosine = clamp(dot(center.xyz, neighbor.xyz), 0.0, 1.0);
	float c2 = cosine * cosine;
	float c4 = c2 * c2;
	return float((2 - abs(x)) * (2 - abs(y))) * exp2(-96.0 * dz) *
			(c4 * c4 * c4);
}

#ifdef AO_ONLY
// One scalar and one depth/normal guide per texel. The one-texel halo covers all nine bilateral taps.
shared vec4 ao_guides[100];
shared float ao_values[100];

void main() {
	ivec2 size = imageSize(dst_gi);
	ivec2 origin = ivec2(gl_WorkGroupID.xy) * 8;
	for (int i = int(gl_LocalInvocationIndex); i < 100; i += 64) {
		ivec2 q = clamp(origin + ivec2(i % 10, i / 10) - 1, ivec2(0), size - 1);
		float z = texelFetch(linear_depth, q, 0).r;
		vec3 pos = view_position((vec2(q) + 0.5) / vec2(size), z);
		ao_guides[i] = vec4(z < SKY_DEPTH ? depth_normal(linear_depth, q, 0, pos) : vec3(0), z);
		ao_values[i] = texelFetch(raw_gi, q, 0).r;
	}
	barrier();
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	if (any(greaterThanEqual(p, size))) {
		return;
	}
	int center = int(gl_LocalInvocationID.y + 1u) * 10 + int(gl_LocalInvocationID.x + 1u);
	vec4 guide = ao_guides[center];
	float ao = ao_values[center];
	if (guide.w < SKY_DEPTH && params.use_spatial_filter != 0) {
		float sum = 0.0, total = 0.0;
		for (int y = -1; y <= 1; y++) {
			for (int x = -1; x <= 1; x++) {
				int tap = center + y * 10 + x;
				float w = tap_weight(guide, ao_guides[tap], x, y);
				sum += w * ao_values[tap];
				total += w;
			}
		}
		ao = sum / max(total, 1e-6);
	}
	if (guide.w < SKY_DEPTH && params.history_valid != 0) {
		vec4 pos = vec4(view_position((vec2(p) + 0.5) / vec2(size), guide.w), 1);
		vec4 clip = params.view_to_history_clip * pos;
		vec2 uv = clip.xy / max(clip.w, 1e-6) * 0.5 + 0.5;
		float expected = dot(params.history_depth_row, pos);
		if (clip.w > 0.0 && expected > 0.0 && all(greaterThanEqual(uv, vec2(0))) && all(lessThan(uv, vec2(1)))) {
			ivec2 q = ivec2(uv * vec2(size));
			if (abs(texelFetch(history_depth, q, 0).r - expected) < 0.04 * expected) {
				float previous = texelFetch(history_gi, q, 0).r;
				ao = mix(ao, previous, 0.55 * exp2(-8.0 * abs(previous - ao)));
			}
		}
	}
	imageStore(dst_gi, p, vec4(ao));
}
#else
// An 8x8 output group needs a two-texel halo of first-pass results and
// one more texel for their inputs. Both A-Trous iterations stay on chip.
const int SOURCE = 14;
const int INNER = 12;
shared vec4 guides[SOURCE * SOURCE];
shared vec4 gi_tile[SOURCE * SOURCE];
shared vec4 bent_tile[SOURCE * SOURCE];
shared vec4 gi_first[INNER * INNER];
shared vec4 bent_first[INNER * INNER];
shared vec4 sigma_tile[64];

void main() {
	ivec2 size = imageSize(dst_gi);
	ivec2 origin = ivec2(gl_WorkGroupID.xy) * 8;
	int lane = int(gl_LocalInvocationIndex);
	for (int i = lane; i < SOURCE * SOURCE; i += 64) {
		ivec2 q = clamp(origin + ivec2(i % SOURCE, i / SOURCE) - 3, ivec2(0), size - 1);
		float z = texelFetch(linear_depth, q, 0).r;
		vec3 pos = view_position((vec2(q) + 0.5) / vec2(size), z);
		guides[i] = vec4(z < SKY_DEPTH ? depth_normal(linear_depth, q, 0, pos) : vec3(0), z);
		gi_tile[i] = texelFetch(raw_gi, q, 0);
		bent_tile[i] = texelFetch(raw_bent, q, 0);
	}
	barrier();
	for (int i = lane; i < INNER * INNER; i += 64) {
		ivec2 point = ivec2(i % INNER, i / INNER);
		int idx = (point.y + 1) * SOURCE + point.x + 1;
		vec4 center = guides[idx];
		vec4 gi = gi_tile[idx], bent = bent_tile[idx];
		vec3 variance = vec3(0);
		if (center.w < SKY_DEPTH) {
			vec4 gi_sum = vec4(0), bent_sum = vec4(0);
			vec3 second_moment = vec3(0);
			float total = 0.0;
			for (int y = -1; y <= 1; y++) {
				for (int x = -1; x <= 1; x++) {
					int tap = idx + y * SOURCE + x;
					float w = tap_weight(center, guides[tap], x, y);
					gi_sum += w * gi_tile[tap];
					bent_sum += w * bent_tile[tap];
					second_moment += w * gi_tile[tap].rgb * gi_tile[tap].rgb;
					total += w;
				}
			}
			gi = gi_sum / max(total, 1e-6);
			bent = bent_sum / max(total, 1e-6);
			variance = max(second_moment / max(total, 1e-6) - gi.rgb * gi.rgb, vec3(0));
		}
		gi_first[i] = gi;
		bent_first[i] = bent;
		ivec2 local = point - 2;
		if (all(greaterThanEqual(local, ivec2(0))) && all(lessThan(local, ivec2(8)))) {
			sigma_tile[local.y * 8 + local.x] = vec4(sqrt(variance), 0);
		}
	}
	barrier();
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	if (any(greaterThanEqual(p, size))) {
		return;
	}
	ivec2 local = ivec2(gl_LocalInvocationID.xy);
	int idx = (local.y + 3) * SOURCE + local.x + 3;
	int inner = (local.y + 2) * INNER + local.x + 2;
	vec4 center = guides[idx];
	vec4 gi = gi_first[inner], bent = bent_first[inner];
	if (center.w < SKY_DEPTH) {
		if (params.use_spatial_filter != 0) {
			vec4 gi_sum = vec4(0), bent_sum = vec4(0);
			float total = 0.0;
			for (int y = -1; y <= 1; y++) {
				for (int x = -1; x <= 1; x++) {
					float w = tap_weight(center, guides[idx + 2 * (y * SOURCE + x)], x, y);
					int tap = inner + 2 * (y * INNER + x);
					gi_sum += w * gi_first[tap];
					bent_sum += w * bent_first[tap];
					total += w;
				}
			}
			gi = gi_sum / max(total, 1e-6);
			bent = bent_sum / max(total, 1e-6);
		} else {
			gi = gi_tile[idx];
			bent = bent_tile[idx];
		}
		if (params.history_valid != 0) {
			vec4 pos = vec4(view_position((vec2(p) + 0.5) / vec2(size), center.w), 1);
			vec4 clip = params.view_to_history_clip * pos;
			vec2 uv = clip.xy / max(clip.w, 1e-6) * 0.5 + 0.5;
			float expected = dot(params.history_depth_row, pos);
			if (clip.w > 0.0 && expected > 0.0 && all(greaterThanEqual(uv, vec2(0))) && all(lessThan(uv, vec2(1)))) {
				ivec2 q = ivec2(uv * vec2(size));
				float z = texelFetch(history_depth, q, 0).r;
				if (z < SKY_DEPTH && abs(z - expected) < 0.04 * expected) {
					vec4 hist = texelFetch(history_gi, q, 0);
					vec3 sigma = sigma_tile[lane].xyz;
					hist.rgb = clamp(hist.rgb, gi.rgb - 1.5 * sigma, gi.rgb + 1.5 * sigma);
					float blend = 0.55 * exp2(-8.0 * abs(hist.a - gi.a));
					gi = mix(gi, hist, blend);
					bent = mix(bent, texelFetch(history_bent, q, 0), blend);
				}
			}
		}
		float luma = dot(gi.rgb, vec3(0.2126, 0.7152, 0.0722));
		gi.rgb *= min(1.0, params.feedback_gain * 16.0 * (1.0 - gi.a) / max(luma, 1e-6));
		bent.xyz = length(bent.xyz) > 1e-4 ? normalize(bent.xyz) : bent_tile[idx].xyz;
	}
	imageStore(dst_gi, p, gi);
	imageStore(dst_bent, p, bent);
}
#endif
