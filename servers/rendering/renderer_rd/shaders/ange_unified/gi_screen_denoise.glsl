#[compute]

#version 450

#VERSION_DEFINES

#extension GL_EXT_control_flow_attributes : require

#include "gi_screen_common_inc.glsl"

#ifdef AO_ONLY
layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 0, r32f) uniform writeonly image2D dst_gi;
#else
layout(local_size_x = 12, local_size_y = 8) in;
layout(set = 0, binding = 0, rgba16f) uniform writeonly image2D dst_gi;
layout(set = 0, binding = 1, rgba8_snorm) uniform writeonly image2D dst_bent;
layout(set = 0, binding = 3) uniform sampler2D raw_bent;
layout(set = 0, binding = 7) uniform sampler2D history_bent;
#endif
layout(set = 0, binding = 2) uniform sampler2D raw_gi;
#ifdef USE_DEPTH_GUIDE
layout(set = 0, binding = 5) uniform sampler2D surface_guide;
#else
layout(set = 0, binding = 5) uniform sampler2D linear_depth;
#endif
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
// Both A-Trous iterations share a 12x8 output tile. Keep GI in float32 to
// preserve FP16 subnormals from the input textures on mobile GPUs. Caching
// the RGBA8_SNORM bent normals in their native format keeps the tile below 16 KiB.
const ivec2 TILE = ivec2(12, 8);
const ivec2 INNER = TILE + 4;
const ivec2 SOURCE = TILE + 6;
const int LANES = TILE.x * TILE.y;
#ifndef USE_DEPTH_GUIDE
shared vec4 guides[SOURCE.x * SOURCE.y];
shared vec4 gi_tile[SOURCE.x * SOURCE.y];
shared uint bent_tile[SOURCE.x * SOURCE.y];
#endif
shared vec4 gi_first[INNER.x * INNER.y];
shared vec4 bent_first[INNER.x * INNER.y];

// A prepared FP32 guide can be read through the texture cache together with
// both raw signals. The uncached variant reconstructs its guide once per tile.
vec4 load_guide(ivec2 point, ivec2 origin, ivec2 size) {
#ifdef USE_DEPTH_GUIDE
	return texelFetch(surface_guide, clamp(origin + point, ivec2(0), size - 1), 0);
#else
	return guides[(point.y + 3) * SOURCE.x + point.x + 3];
#endif
}

vec4 load_gi(ivec2 point, ivec2 origin, ivec2 size) {
#ifdef USE_DEPTH_GUIDE
	return texelFetch(raw_gi, clamp(origin + point, ivec2(0), size - 1), 0);
#else
	return gi_tile[(point.y + 3) * SOURCE.x + point.x + 3];
#endif
}

vec4 load_bent(ivec2 point, ivec2 origin, ivec2 size) {
#ifdef USE_DEPTH_GUIDE
	return texelFetch(raw_bent, clamp(origin + point, ivec2(0), size - 1), 0);
#else
	return unpackSnorm4x8(bent_tile[(point.y + 3) * SOURCE.x + point.x + 3]);
#endif
}

void main() {
	ivec2 size = imageSize(dst_gi);
	ivec2 origin = ivec2(gl_WorkGroupID.xy) * TILE;
	int lane = int(gl_LocalInvocationIndex);
#ifndef USE_DEPTH_GUIDE
	for (int i = lane; i < SOURCE.x * SOURCE.y; i += LANES) {
		ivec2 q = clamp(origin + ivec2(i % SOURCE.x, i / SOURCE.x) - 3, ivec2(0), size - 1);
		float z = texelFetch(linear_depth, q, 0).r;
		vec3 pos = view_position((vec2(q) + 0.5) / vec2(size), z);
		guides[i] = vec4(z < SKY_DEPTH ? depth_normal(linear_depth, q, 0, pos) : vec3(0), z);
		gi_tile[i] = texelFetch(raw_gi, q, 0);
		bent_tile[i] = packSnorm4x8(texelFetch(raw_bent, q, 0));
	}
	barrier();
#endif
	vec3 sigma = vec3(0);
	ivec2 local = ivec2(gl_LocalInvocationID.xy);
	// Each lane owns its center in iteration zero. Distribute only the halo
	// in iteration one, so variance stays in the owning lane's registers.
	for (int part = 0; part < 2; part++) {
		ivec2 point = local + 2;
		if (part == 1) {
			if (lane < 4 * INNER.x) {
				point = ivec2(lane % INNER.x, lane / INNER.x);
				if (point.y >= 2) {
					point.y += TILE.y;
				}
			} else {
				int edge = lane - 4 * INNER.x;
				point = ivec2(edge % 4, 2 + edge / 4);
				if (point.x >= 2) {
					point.x += TILE.x;
				}
			}
		}
		int i = point.y * INNER.x + point.x;
		ivec2 center_point = point - 2;
		vec4 center = load_guide(center_point, origin, size);
		vec4 gi = load_gi(center_point, origin, size), bent = load_bent(center_point, origin, size);
		vec3 variance = vec3(0);
		if (center.w < SKY_DEPTH) {
			vec4 gi_sum = vec4(0), bent_sum = vec4(0);
			vec3 second_moment = vec3(0);
			float total = 0.0;
			[[unroll]] for (int y = -1; y <= 1; y++) {
				[[unroll]] for (int x = -1; x <= 1; x++) {
					ivec2 tap = center_point + ivec2(x, y);
					float w = tap_weight(center, load_guide(tap, origin, size), x, y);
					vec4 value = load_gi(tap, origin, size);
					gi_sum += w * value;
					bent_sum += w * load_bent(tap, origin, size);
					if (part == 0) {
						second_moment += w * value.rgb * value.rgb;
					}
					total += w;
				}
			}
			gi = gi_sum / max(total, 1e-6);
			bent = bent_sum / max(total, 1e-6);
			variance = max(second_moment / max(total, 1e-6) - gi.rgb * gi.rgb, vec3(0));
		}
		gi_first[i] = gi;
		bent_first[i] = bent;
		if (part == 0) {
			sigma = sqrt(variance);
		}
	}
	barrier();
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	if (any(greaterThanEqual(p, size))) {
		return;
	}
	int inner = (local.y + 2) * INNER.x + local.x + 2;
	vec4 center = load_guide(local, origin, size);
	vec4 gi = gi_first[inner], bent = bent_first[inner];
	if (center.w < SKY_DEPTH) {
		if (params.use_spatial_filter != 0) {
			vec4 gi_sum = vec4(0), bent_sum = vec4(0);
			float total = 0.0;
			[[unroll]] for (int y = -1; y <= 1; y++) {
				[[unroll]] for (int x = -1; x <= 1; x++) {
					float w = tap_weight(center, load_guide(local + 2 * ivec2(x, y), origin, size), x, y);
					int tap = inner + 2 * (y * INNER.x + x);
					gi_sum += w * gi_first[tap];
					bent_sum += w * bent_first[tap];
					total += w;
				}
			}
			gi = gi_sum / max(total, 1e-6);
			bent = bent_sum / max(total, 1e-6);
		} else {
			gi = load_gi(local, origin, size);
			bent = load_bent(local, origin, size);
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
					hist.rgb = clamp(hist.rgb, gi.rgb - 1.5 * sigma, gi.rgb + 1.5 * sigma);
					float blend = 0.55 * exp2(-8.0 * abs(hist.a - gi.a));
					gi = mix(gi, hist, blend);
					bent = mix(bent, texelFetch(history_bent, q, 0), blend);
				}
			}
		}
		float luma = dot(gi.rgb, vec3(0.2126, 0.7152, 0.0722));
		gi.rgb *= min(1.0, params.feedback_gain * 16.0 * (1.0 - gi.a) / max(luma, 1e-6));
		bent.xyz = length(bent.xyz) > 1e-4 ? normalize(bent.xyz) : load_bent(local, origin, size).xyz;
	}
	imageStore(dst_gi, p, gi);
	imageStore(dst_bent, p, bent);
}
#endif
