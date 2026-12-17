#[compute]

#version 450

#VERSION_DEFINES

#extension GL_EXT_control_flow_attributes : require
#include "../half_inc.glsl"

#include "gi_screen_common_inc.glsl"
layout(constant_id = 0) const uint sc_denoise_flags = 0u;
const bool SC_D_ACTIVE = (sc_denoise_flags & 1u) != 0u;
const bool SC_D_SPATIAL = (sc_denoise_flags & 2u) != 0u;
const bool SC_D_HISTORY = (sc_denoise_flags & 4u) != 0u;
const bool SC_D_STATIC_CAM = (sc_denoise_flags & 8u) != 0u;

#ifdef AO_ONLY
layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 0, r32f) uniform writeonly image2D dst_gi;
#else
#ifdef USE_DEPTH_GUIDE
// 16x12 (192 threads = 3 full 64-lane Adreno waves, 20x16=320 INNER -> 128 halo = 2 exact full waves,
// 7.5 KiB LDS fits 4 WGs = 12 waves/SP vs 10 waves/SP for 16x8, and cuts Pass-1 halo work by 11.1%).
layout(local_size_x = 16, local_size_y = 12) in;
#else
layout(local_size_x = 12, local_size_y = 8) in;
#endif
layout(set = 0, binding = 0, rgba16f) uniform writeonly image2D dst_gi;
layout(set = 0, binding = 1, rgba8_snorm) uniform writeonly image2D dst_bent;
layout(set = 0, binding = 3) uniform sampler2D raw_bent;
layout(set = 0, binding = 7) uniform sampler2D history_bent;
#endif
layout(set = 0, binding = 2) uniform sampler2D raw_gi;
#ifdef USE_DEPTH_GUIDE
layout(set = 0, binding = 5) uniform usampler2D surface_guide;
#else
layout(set = 0, binding = 5) uniform sampler2D linear_depth;
#endif
layout(set = 0, binding = 6) uniform sampler2D history_gi;
layout(set = 0, binding = 8) uniform sampler2D history_depth;

float tap_weight_fast(vec4 center, float neg96_inv_z, vec4 neighbor, float sw) {
	float dz_term = abs(neighbor.w - center.w) * neg96_inv_z;
	half cosine = clamp(dot(hvec3(center.xyz), hvec3(neighbor.xyz)), half(0.0), half(1.0));
	half c2 = cosine * cosine;
	half c4 = c2 * c2;
	return sw * exp2(dz_term) * float(c4 * c4 * c4);
}

#if !defined(AO_ONLY) && defined(USE_DEPTH_GUIDE)
hvec3 unpack_guide_normal_h(uint packed_n) {
	return hvec3(uvec3(packed_n & 1023u, (packed_n >> 10u) & 1023u, (packed_n >> 20u) & 1023u)) * half(2.0 / 1022.0) - half(1.0);
}

float tap_weight_fast_u(hvec3 center_n_sc, half center_n_bias, float center_z, float neg96_inv_z, uvec2 nb_g, float sw) {
	float dz_term = abs(uintBitsToFloat(nb_g.y) - center_z) * neg96_inv_z;
	hvec3 nb_q = hvec3(uvec3(nb_g.x & 1023u, (nb_g.x >> 10u) & 1023u, (nb_g.x >> 20u) & 1023u));
	half cosine = clamp(dot(center_n_sc, nb_q) + center_n_bias, half(0.0), half(1.0));
	half c2 = cosine * cosine;
	half c4 = c2 * c2;
	return sw * exp2(dz_term) * float(c4 * c4 * c4);
}
#endif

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
		vec3 pos = view_position_mip(q, 0, z);
		ao_guides[i] = vec4(z < SKY_DEPTH ? depth_normal(linear_depth, q, 0, pos) : vec3(0.0), z);
		float raw_ao = texelFetch(raw_gi, q, 0).r;
		ao_values[i] = (isnan(raw_ao) || isinf(raw_ao)) ? 1.0 : clamp(raw_ao, 0.04, 1.0);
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
		float neg96_inv_z = -96.0 / max(guide.w, 1e-5);
		float sum = ao * 4.0;
		float total = 4.0;
		for (int y = -1; y <= 1; y++) {
			for (int x = -1; x <= 1; x++) {
				if (x == 0 && y == 0) {
					continue;
				}
				int tap = center + y * 10 + x;
				float sw = float((2 - abs(x)) * (2 - abs(y)));
				float w = tap_weight_fast(guide, neg96_inv_z, ao_guides[tap], sw);
				sum += w * ao_values[tap];
				total += w;
			}
		}
		ao = sum / total;
	}
	if (guide.w < SKY_DEPTH && params.history_valid != 0) {
		vec4 pos = vec4(view_position_mip(p, 0, guide.w), 1.0);
		vec4 clip = params.view_to_history_clip * pos;
		vec2 uv = clip.xy / max(clip.w, 1e-6) * 0.5 + 0.5;
		float expected = dot(params.history_depth_row, pos);
		if (clip.w > 0.0 && expected > 0.0 && all(greaterThanEqual(uv, vec2(0.0))) && all(lessThan(uv, vec2(1.0)))) {
			ivec2 q = ivec2(uv * vec2(size));
			if (abs(texelFetch(history_depth, q, 0).r - expected) < 0.04 * expected) {
				float previous = texelFetch(history_gi, q, 0).r;
				if (!(isnan(previous) || isinf(previous))) {
					previous = clamp(previous, 0.04, 1.0);
					ao = mix(ao, previous, 0.55 * exp2(-8.0 * abs(previous - ao)));
				}
			}
		}
	}
	ao = (isnan(ao) || isinf(ao)) ? 1.0 : clamp(ao, 0.04, 1.0);
	imageStore(dst_gi, p, vec4(ao));
}
#else
// Both A-Trous iterations share one output tile. Keep GI in float32 to
// preserve FP16 subnormals from the input textures on mobile GPUs. Store
// intermediate bent normals in FP16 to halve LDS traffic with exact SNORM8 parity.
const ivec2 TILE = ivec2(gl_WorkGroupSize.xy);
const ivec2 INNER = TILE + 4;
const ivec2 SOURCE = TILE + 6;
const int LANES = TILE.x * TILE.y;
#ifndef USE_DEPTH_GUIDE
shared vec4 guides[SOURCE.x * SOURCE.y];
shared vec4 gi_tile[SOURCE.x * SOURCE.y];
shared uint bent_tile[SOURCE.x * SOURCE.y];
#endif
shared vec4 gi_first[INNER.x * INNER.y];
shared hvec4 bent_first[INNER.x * INNER.y];

vec4 sanitize_gi(vec4 v) {
	if (any(equal(floatBitsToUint(v) & uvec4(0x7F800000u), uvec4(0x7F800000u)))) {
		return vec4(0.0, 0.0, 0.0, 1.0);
	}
	return vec4(clamp(v.rgb, vec3(0.0), vec3(65000.0)), clamp(v.a, 0.04, 1.0));
}

#ifdef USE_DEPTH_GUIDE
// raw_gi is sanitized once on write by gi_screen_probes.glsl, avoiding 17x redundant checks per pixel.
#define DO_TAP_P1(dx, dy, sw_val, do_sm)                                                                                       \
	do {                                                                                                                       \
		ivec2 tq = clamp(origin + cp + ivec2(dx, dy), ivec2(0), hi);                                                           \
		uvec2 nb_g = texelFetch(surface_guide, tq, 0).xy;                                                                      \
		vec4 val = texelFetch(raw_gi, tq, 0);                                                                                  \
		hvec4 nb_b = hvec4(texelFetch(raw_bent, tq, 0));                                                                       \
		float w = tap_weight_fast_u(center_n_sc, center_n_bias, center_z, neg96_inv_z, nb_g, sw_val);                          \
		gi_sum += w * val;                                                                                                     \
		bent_sum += half(w) * nb_b;                                                                                            \
		if (do_sm) {                                                                                                           \
			second_moment += w * val.rgb * val.rgb;                                                                            \
		}                                                                                                                      \
		total += w;                                                                                                            \
	} while (false)

#define ACCUM_P2(dx, dy, nb_g, sw_val)                                                                 \
	do {                                                                                               \
		float w = tap_weight_fast_u(center_n_sc, center_n_bias, center_z, neg96_inv_z, (nb_g), sw_val); \
		int tap = inner + 2 * ((dy) * INNER.x + (dx));                                                 \
		gi_sum += w * gi_first[tap];                                                                   \
		bent_sum += half(w) * bent_first[tap];                                                         \
		total += w;                                                                                    \
	} while (false)
#else
vec4 load_guide(ivec2 point) {
	return guides[(point.y + 3) * SOURCE.x + point.x + 3];
}
vec4 load_gi(ivec2 point) {
	return gi_tile[(point.y + 3) * SOURCE.x + point.x + 3];
}
vec4 load_bent(ivec2 point) {
	return unpackSnorm4x8(bent_tile[(point.y + 3) * SOURCE.x + point.x + 3]);
}
#endif

void main() {
	ivec2 size = imageSize(dst_gi);
	ivec2 hi = size - 1;
	ivec2 origin = ivec2(gl_WorkGroupID.xy) * TILE;
	int lane = int(gl_LocalInvocationIndex);
	ivec2 local = ivec2(gl_LocalInvocationID.xy);

#ifndef USE_DEPTH_GUIDE
	for (int i = lane; i < SOURCE.x * SOURCE.y; i += LANES) {
		ivec2 q = clamp(origin + ivec2(i % SOURCE.x, i / SOURCE.x) - 3, ivec2(0), hi);
		float z = texelFetch(linear_depth, q, 0).r;
		vec3 pos = view_position_mip(q, 0, z);
		guides[i] = vec4(z < SKY_DEPTH ? depth_normal(linear_depth, q, 0, pos) : vec3(0.0), z);
		gi_tile[i] = sanitize_gi(texelFetch(raw_gi, q, 0));
		bent_tile[i] = packSnorm4x8(texelFetch(raw_bent, q, 0));
	}
	barrier();
#endif

	hvec3 sigma = hvec3(0.0);
#ifdef USE_DEPTH_GUIDE
	// Split center tile (part 0, computes variance) from halo (part 1, no variance)
	// so second_moment is dead before halo work and both 8-tap filters stay unrolled.
	// Save part-0 center guide in registers so pass 2 avoids a redundant global fetch.
	hvec3 center_p0_n_sc;
	half center_p0_n_bias;
	float center_p0_z;
	float center_p0_neg96 = 0.0;
	{
		ivec2 cp = local;
		int idx = (local.y + 2) * INNER.x + local.x + 2;
		ivec2 cq = clamp(origin + cp, ivec2(0), hi);
		uvec2 cg = texelFetch(surface_guide, cq, 0).xy;
		hvec3 center_n = unpack_guide_normal_h(cg.x);
		hvec3 center_n_sc = center_n * half(2.0 / 1022.0);
		half center_n_bias = -(center_n.x + center_n.y + center_n.z);
		float center_z = uintBitsToFloat(cg.y);
		center_p0_n_sc = center_n_sc;
		center_p0_n_bias = center_n_bias;
		center_p0_z = center_z;
		vec4 gi = vec4(0.0, 0.0, 0.0, 1.0);
		hvec4 bent = hvec4(0.0, 1.0, 0.0, 1.0);
		if (center_z < SKY_DEPTH) {
			gi = texelFetch(raw_gi, cq, 0);
			bent = hvec4(texelFetch(raw_bent, cq, 0));
			float neg96_inv_z = -96.0 / max(center_z, 1e-5);
			center_p0_neg96 = neg96_inv_z;
			vec4 gi_sum = gi * 4.0;
			hvec4 bent_sum = bent * half(4.0);
			vec3 second_moment = gi.rgb * gi.rgb * 4.0;
			float total = 4.0;
			DO_TAP_P1(-1, -1, 1.0, true);
			DO_TAP_P1(0, -1, 2.0, true);
			DO_TAP_P1(1, -1, 1.0, true);
			DO_TAP_P1(-1, 0, 2.0, true);
			DO_TAP_P1(1, 0, 2.0, true);
			DO_TAP_P1(-1, 1, 1.0, true);
			DO_TAP_P1(0, 1, 2.0, true);
			DO_TAP_P1(1, 1, 1.0, true);
			float inv_total = 1.0 / total;
			gi = gi_sum * inv_total;
			bent = bent_sum * half(inv_total);
			sigma = hvec3(sqrt(max(second_moment * inv_total - gi.rgb * gi.rgb, vec3(0.0))));
		}
		gi_first[idx] = gi;
		bent_first[idx] = bent;
	}
	const bool use_spatial = SC_D_ACTIVE ? SC_D_SPATIAL : (params.use_spatial_filter != 0);
	if (use_spatial && lane < INNER.x * INNER.y - LANES) {
		ivec2 point;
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
		ivec2 cp = point - 2;
		int idx = point.y * INNER.x + point.x;
		ivec2 cq = clamp(origin + cp, ivec2(0), hi);
		uvec2 cg = texelFetch(surface_guide, cq, 0).xy;
		hvec3 center_n = unpack_guide_normal_h(cg.x);
		hvec3 center_n_sc = center_n * half(2.0 / 1022.0);
		half center_n_bias = -(center_n.x + center_n.y + center_n.z);
		float center_z = uintBitsToFloat(cg.y);
		vec4 gi = vec4(0.0, 0.0, 0.0, 1.0);
		hvec4 bent = hvec4(0.0, 1.0, 0.0, 1.0);
		if (center_z < SKY_DEPTH) {
			gi = texelFetch(raw_gi, cq, 0);
			bent = hvec4(texelFetch(raw_bent, cq, 0));
			float neg96_inv_z = -96.0 / max(center_z, 1e-5);
			vec4 gi_sum = gi * 4.0;
			hvec4 bent_sum = bent * half(4.0);
			vec3 second_moment = vec3(0.0);
			float total = 4.0;
			DO_TAP_P1(-1, -1, 1.0, false);
			DO_TAP_P1(0, -1, 2.0, false);
			DO_TAP_P1(1, -1, 1.0, false);
			DO_TAP_P1(-1, 0, 2.0, false);
			DO_TAP_P1(1, 0, 2.0, false);
			DO_TAP_P1(-1, 1, 1.0, false);
			DO_TAP_P1(0, 1, 2.0, false);
			DO_TAP_P1(1, 1, 1.0, false);
			float inv_total = 1.0 / total;
			gi = gi_sum * inv_total;
			bent = bent_sum * half(inv_total);
		}
		gi_first[idx] = gi;
		bent_first[idx] = bent;
	}
#else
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
		vec4 center = load_guide(center_point);
		vec4 gi = load_gi(center_point), bent = load_bent(center_point);
		vec3 variance = vec3(0.0);
		if (center.w < SKY_DEPTH) {
			float neg96_inv_z = -96.0 / max(center.w, 1e-5);
			vec4 gi_sum = gi * 4.0, bent_sum = bent * 4.0;
			vec3 second_moment = part == 0 ? (gi.rgb * gi.rgb * 4.0) : vec3(0.0);
			float total = 4.0;
			[[unroll]] for (int y = -1; y <= 1; y++) {
				[[unroll]] for (int x = -1; x <= 1; x++) {
					if (x == 0 && y == 0) {
						continue;
					}
					ivec2 tap = center_point + ivec2(x, y);
					float sw = float((2 - abs(x)) * (2 - abs(y)));
					float w = tap_weight_fast(center, neg96_inv_z, load_guide(tap), sw);
					vec4 value = load_gi(tap);
					gi_sum += w * value;
					bent_sum += w * load_bent(tap);
					if (part == 0) {
						second_moment += w * value.rgb * value.rgb;
					}
					total += w;
				}
			}
			float inv_total = 1.0 / total;
			gi = gi_sum * inv_total;
			bent = bent_sum * inv_total;
			variance = max(second_moment * inv_total - gi.rgb * gi.rgb, vec3(0.0));
		}
		gi_first[i] = gi;
		bent_first[i] = hvec4(bent);
		if (part == 0) {
			sigma = hvec3(sqrt(variance));
		}
	}
#endif
	barrier();

	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	if (any(greaterThanEqual(p, size))) {
		return;
	}
	int inner = (local.y + 2) * INNER.x + local.x + 2;
#ifdef USE_DEPTH_GUIDE
	hvec3 center_n_sc = center_p0_n_sc;
	half center_n_bias = center_p0_n_bias;
	float center_z = center_p0_z;
	vec4 gi = vec4(0.0, 0.0, 0.0, 1.0);
	hvec4 bent = hvec4(0.0, 1.0, 0.0, 1.0);
	if (center_z < SKY_DEPTH) {
		const bool hist_on = SC_D_ACTIVE ? SC_D_HISTORY : (params.history_valid != 0);
		float pref_hz = SKY_DEPTH;
		if (use_spatial) {
			float neg96_inv_z = center_p0_neg96;
			vec4 gi_sum = gi_first[inner] * 4.0;
			hvec4 bent_sum = bent_first[inner] * half(4.0);
			float total = 4.0;
			// Issue Pass-2 surface_guide reads in two 4-tap batches so Adreno TP overlaps 4 fetches per stall.
			ivec2 base2 = origin + local;
			uvec2 g0 = texelFetch(surface_guide, clamp(base2 + ivec2(-2, -2), ivec2(0), hi), 0).xy;
			uvec2 g1 = texelFetch(surface_guide, clamp(base2 + ivec2(0, -2), ivec2(0), hi), 0).xy;
			uvec2 g2 = texelFetch(surface_guide, clamp(base2 + ivec2(2, -2), ivec2(0), hi), 0).xy;
			uvec2 g3 = texelFetch(surface_guide, clamp(base2 + ivec2(-2, 0), ivec2(0), hi), 0).xy;
			ACCUM_P2(-1, -1, g0, 1.0);
			ACCUM_P2(0, -1, g1, 2.0);
			ACCUM_P2(1, -1, g2, 1.0);
			ACCUM_P2(-1, 0, g3, 2.0);
			uvec2 g4 = texelFetch(surface_guide, clamp(base2 + ivec2(2, 0), ivec2(0), hi), 0).xy;
			uvec2 g5 = texelFetch(surface_guide, clamp(base2 + ivec2(-2, 2), ivec2(0), hi), 0).xy;
			uvec2 g6 = texelFetch(surface_guide, clamp(base2 + ivec2(0, 2), ivec2(0), hi), 0).xy;
			uvec2 g7 = texelFetch(surface_guide, clamp(base2 + ivec2(2, 2), ivec2(0), hi), 0).xy;
			if (SC_D_ACTIVE && SC_D_STATIC_CAM && hist_on && center_z > 0.0) {
				pref_hz = texelFetch(history_depth, p, 0).r;
			}
			ACCUM_P2(1, 0, g4, 2.0);
			ACCUM_P2(-1, 1, g5, 1.0);
			ACCUM_P2(0, 1, g6, 2.0);
			ACCUM_P2(1, 1, g7, 1.0);
			float inv_total = 1.0 / total;
			gi = gi_sum * inv_total;
			bent = bent_sum * half(inv_total);
		} else {
			gi = texelFetch(raw_gi, p, 0);
			bent = hvec4(texelFetch(raw_bent, p, 0));
		}
		// raw_gi is sanitized once on write by gi_screen_probes.glsl and all A-Trous
		// weights are finite non-negative with total >= 4.0, so gi and sigma are finite.
		if (hist_on) {
			bool ok_h = false;
			ivec2 q = p;
			float expected = center_z;
			if (SC_D_ACTIVE && SC_D_STATIC_CAM) {
				ok_h = center_z > 0.0;
			} else {
				vec4 pos = vec4(view_position_mip(p, 0, center_z), 1.0);
				vec4 clip = params.view_to_history_clip * pos;
				vec2 uv = clip.xy / max(clip.w, 1e-6) * 0.5 + 0.5;
				expected = dot(params.history_depth_row, pos);
				ok_h = clip.w > 0.0 && expected > 0.0 && all(greaterThanEqual(uv, vec2(0.0))) && all(lessThan(uv, vec2(1.0)));
				q = ivec2(uv * vec2(size));
			}
			if (ok_h) {
				float z = (SC_D_ACTIVE && SC_D_STATIC_CAM && use_spatial) ? pref_hz : texelFetch(history_depth, q, 0).r;
				if (z < SKY_DEPTH && abs(z - expected) < 0.04 * expected) {
					vec4 hist = texelFetch(history_gi, q, 0);
					hvec4 hbent = hvec4(texelFetch(history_bent, q, 0));
					hist.a = clamp(hist.a, 0.04, 1.0);
					hist.rgb = clamp(hist.rgb, gi.rgb - 1.5 * vec3(sigma), gi.rgb + 1.5 * vec3(sigma));
					float blend = 0.55 * exp2(-8.0 * abs(hist.a - gi.a));
					gi = mix(gi, hist, blend);
					bent = mix(bent, hbent, half(blend));
				}
			}
		}
		float luma = dot(gi.rgb, vec3(0.2126, 0.7152, 0.0722));
		gi.rgb *= min(1.0, params.feedback_gain * 16.0 * (1.0 - gi.a) / max(luma, 1e-6));
		vec3 b3 = vec3(bent.xyz);
		float blen2 = dot(b3, b3);
		bent.xyz = blen2 > 1e-8 ? hvec3(b3 * inversesqrt(blen2)) : hvec3(texelFetch(raw_bent, p, 0).xyz);
	}
	imageStore(dst_gi, p, gi);
	imageStore(dst_bent, p, vec4(bent));
	return;
#else
	vec4 center = load_guide(local);
	vec4 gi = gi_first[inner], bent = vec4(bent_first[inner]);
	if (center.w < SKY_DEPTH) {
		if (params.use_spatial_filter != 0) {
			float neg96_inv_z = -96.0 / max(center.w, 1e-5);
			vec4 gi_sum = gi_first[inner] * 4.0;
			vec4 bent_sum = vec4(bent_first[inner]) * 4.0;
			float total = 4.0;
			[[unroll]] for (int y = -1; y <= 1; y++) {
				[[unroll]] for (int x = -1; x <= 1; x++) {
					if (x == 0 && y == 0) {
						continue;
					}
					float sw = float((2 - abs(x)) * (2 - abs(y)));
					float w = tap_weight_fast(center, neg96_inv_z, load_guide(local + 2 * ivec2(x, y)), sw);
					int tap = inner + 2 * (y * INNER.x + x);
					gi_sum += w * gi_first[tap];
					bent_sum += w * vec4(bent_first[tap]);
					total += w;
				}
			}
			float inv_total = 1.0 / total;
			gi = gi_sum * inv_total;
			bent = bent_sum * inv_total;
		} else {
			gi = load_gi(local);
			bent = load_bent(local);
		}
		// raw_gi is sanitized once on write by gi_screen_probes.glsl and all A-Trous
		// weights are finite non-negative with total >= 4.0, so gi and sigma are finite.
		if (params.history_valid != 0) {
			vec4 pos = vec4(view_position_mip(p, 0, center.w), 1.0);
			vec4 clip = params.view_to_history_clip * pos;
			vec2 uv = clip.xy / max(clip.w, 1e-6) * 0.5 + 0.5;
			float expected = dot(params.history_depth_row, pos);
			if (clip.w > 0.0 && expected > 0.0 && all(greaterThanEqual(uv, vec2(0.0))) && all(lessThan(uv, vec2(1.0)))) {
				ivec2 q = ivec2(uv * vec2(size));
				float z = texelFetch(history_depth, q, 0).r;
				if (z < SKY_DEPTH && abs(z - expected) < 0.04 * expected) {
					vec4 hist = texelFetch(history_gi, q, 0);
					vec4 hbent = texelFetch(history_bent, q, 0);
					if (!any(equal(floatBitsToUint(hist) & uvec4(0x7F800000u), uvec4(0x7F800000u)))) {
						hist = vec4(clamp(hist.rgb, vec3(0.0), vec3(65000.0)), clamp(hist.a, 0.04, 1.0));
						hist.rgb = clamp(hist.rgb, gi.rgb - 1.5 * vec3(sigma), gi.rgb + 1.5 * vec3(sigma));
						float blend = 0.55 * exp2(-8.0 * abs(hist.a - gi.a));
						gi = mix(gi, hist, blend);
						if (!any(equal(floatBitsToUint(hbent) & uvec4(0x7F800000u), uvec4(0x7F800000u)))) {
							bent = mix(bent, hbent, blend);
						}
					}
				}
			}
		}
		float luma = dot(gi.rgb, vec3(0.2126, 0.7152, 0.0722));
		gi.rgb *= min(1.0, params.feedback_gain * 16.0 * (1.0 - gi.a) / max(luma, 1e-6));
		float blen2 = dot(bent.xyz, bent.xyz);
		bent.xyz = blen2 > 1e-8 ? (bent.xyz * inversesqrt(blen2)) : load_bent(local).xyz;
	}
#endif
	imageStore(dst_gi, p, gi);
	imageStore(dst_bent, p, bent);
}
#endif
