#[vertex]

#version 450

#VERSION_DEFINES

void main() {
	vec2 pos;
	if (gl_VertexIndex == 0) {
		pos = vec2(-1.0, -1.0);
	} else if (gl_VertexIndex == 1) {
		pos = vec2(-1.0, 3.0);
	} else {
		pos = vec2(3.0, -1.0);
	}
	gl_Position = vec4(pos, 0.0, 1.0);
}

#[fragment]

#version 450

#VERSION_DEFINES

#extension GL_EXT_control_flow_attributes : require
#include "../half_inc.glsl"

#include "gi_screen_common_inc.glsl"

#ifdef AO_ONLY
layout(location = 0) out float out_gi;
layout(set = 0, binding = 2) uniform sampler2D raw_gi;
layout(set = 0, binding = 5) uniform sampler2D linear_depth;
layout(set = 0, binding = 6) uniform sampler2D history_gi;
layout(set = 0, binding = 8) uniform sampler2D history_depth;
#elif defined(PASS1)
layout(location = 0) out vec4 out_gi;
layout(location = 1) out vec4 out_bent;
layout(location = 2) out vec3 out_sigma;
layout(set = 0, binding = 2) uniform sampler2D raw_gi;
layout(set = 0, binding = 3) uniform sampler2D raw_bent;
#ifdef USE_DEPTH_GUIDE
layout(set = 0, binding = 5) uniform usampler2D surface_guide;
#else
layout(set = 0, binding = 5) uniform sampler2D linear_depth;
#endif
#else // PASS2
layout(location = 0) out vec4 out_gi;
layout(location = 1) out vec4 out_bent;
layout(set = 0, binding = 0) uniform sampler2D sigma_mid;
layout(set = 0, binding = 2) uniform sampler2D gi_mid;
layout(set = 0, binding = 3) uniform sampler2D bent_mid;
#ifdef USE_DEPTH_GUIDE
layout(set = 0, binding = 5) uniform usampler2D surface_guide;
#else
layout(set = 0, binding = 5) uniform sampler2D linear_depth;
#endif
layout(set = 0, binding = 6) uniform sampler2D history_gi;
layout(set = 0, binding = 7) uniform sampler2D history_bent;
layout(set = 0, binding = 8) uniform sampler2D history_depth;
#endif

// FP16 normal lobe (normals are 8/10-bit packed; cosine^12 in [0,1] needs no FP32) + FP32 depth exponent.
float tap_weight_fast_h(hvec3 cn, float cz, float neg96_inv_z, hvec3 nn, float nz, half sw) {
	half cosine = clamp(dot(cn, nn), half(0.0), half(1.0));
	half c2 = cosine * cosine;
	half c4 = c2 * c2;
	return float(sw * (c4 * c4 * c4)) * exp2(abs(nz - cz) * neg96_inv_z);
}

#ifdef AO_ONLY
void load_ao_guide(ivec2 q, out hvec3 out_n, out float out_z) {
	out_z = texelFetch(linear_depth, q, 0).r;
	out_n = out_z < SKY_DEPTH ? hvec3(depth_normal(linear_depth, q, 0, view_position_mip(q, 0, out_z))) : hvec3(0.0);
}

float sanitize_ao(float v) {
	return (isnan(v) || isinf(v)) ? 1.0 : clamp(v, 0.04, 1.0);
}

void main() {
	ivec2 size = params.mip_size_hi[0].xy;
	ivec2 hi = size - 1;
	ivec2 p = min(ivec2(gl_FragCoord.xy), hi);
	hvec3 cn;
	float cz;
	load_ao_guide(p, cn, cz);
	float ao = sanitize_ao(texelFetch(raw_gi, p, 0).r);
	if (cz < SKY_DEPTH && params.use_spatial_filter != 0) {
		float neg96_inv_z = -96.0 / max(cz, 1e-5);
		float sum = ao * 4.0;
		float total = 4.0;
		[[unroll]] for (int y = -1; y <= 1; y++) {
			[[unroll]] for (int x = -1; x <= 1; x++) {
				if (x == 0 && y == 0) {
					continue;
				}
				ivec2 tq = clamp(p + ivec2(x, y), ivec2(0), hi);
				hvec3 nn;
				float nz;
				load_ao_guide(tq, nn, nz);
				half sw = half((2 - abs(x)) * (2 - abs(y)));
				float w = tap_weight_fast_h(cn, cz, neg96_inv_z, nn, nz, sw);
				sum += w * sanitize_ao(texelFetch(raw_gi, tq, 0).r);
				total += w;
			}
		}
		ao = sum / total;
	}
	if (cz < SKY_DEPTH && params.history_valid != 0) {
		vec4 pos = vec4(view_position_mip(p, 0, cz), 1.0);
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
	out_gi = sanitize_ao(ao);
}
#else

vec4 sanitize_gi(vec4 v) {
	if (any(isnan(v)) || any(isinf(v))) {
		return vec4(0.0, 0.0, 0.0, 1.0);
	}
	return vec4(clamp(v.rgb, vec3(0.0), vec3(65000.0)), clamp(v.a, 0.04, 1.0));
}

void load_guide(ivec2 q, out hvec3 out_n, out float out_z) {
#ifdef USE_DEPTH_GUIDE
	uvec2 g = texelFetch(surface_guide, q, 0).rg;
	out_n = unpack_guide_normal_h(g.x);
	out_z = uintBitsToFloat(g.y);
#else
	out_z = texelFetch(linear_depth, q, 0).r;
	out_n = out_z < SKY_DEPTH ? hvec3(depth_normal(linear_depth, q, 0, view_position_mip(q, 0, out_z))) : hvec3(0.0);
#endif
}

#ifdef PASS1
// Pass 1 AFBC Raster MRT: step-1 3x3 A-Trous + variance sigma at 1.0x pixels (zero halo redundancy, zero LDS).
#define DO_TAP_P1(dx, dy, sw_val)                                                           \
	do {                                                                                    \
		ivec2 tq = clamp(p + ivec2(dx, dy), ivec2(0), hi);                                  \
		hvec3 nn;                                                                           \
		float nz;                                                                           \
		load_guide(tq, nn, nz);                                                             \
		float w = tap_weight_fast_h(cn, cz, neg96_inv_z, nn, nz, half(sw_val));             \
		vec4 val = sanitize_gi(texelFetch(raw_gi, tq, 0));                                  \
		gi_sum += w * val;                                                                  \
		bent_sum += w * texelFetch(raw_bent, tq, 0);                                        \
		second_moment += w * val.rgb * val.rgb;                                             \
		total += w;                                                                         \
	} while (false)

void main() {
	ivec2 size = params.mip_size_hi[0].xy;
	ivec2 hi = size - 1;
	ivec2 p = min(ivec2(gl_FragCoord.xy), hi);
	hvec3 cn;
	float cz;
	load_guide(p, cn, cz);
	if (cz >= SKY_DEPTH) {
		out_gi = vec4(0.0, 0.0, 0.0, 1.0);
		out_bent = vec4(0.5, 1.0, 0.5, 1.0);
		out_sigma = vec3(0.0);
		return;
	}
	vec4 gi = sanitize_gi(texelFetch(raw_gi, p, 0));
	vec4 bent = texelFetch(raw_bent, p, 0);
	float neg96_inv_z = -96.0 / max(cz, 1e-5);
	vec4 gi_sum = gi * 4.0;
	vec4 bent_sum = bent * 4.0;
	vec3 second_moment = gi.rgb * gi.rgb * 4.0;
	float total = 4.0;
	DO_TAP_P1(-1, -1, 1.0);
	DO_TAP_P1(0, -1, 2.0);
	DO_TAP_P1(1, -1, 1.0);
	DO_TAP_P1(-1, 0, 2.0);
	DO_TAP_P1(1, 0, 2.0);
	DO_TAP_P1(-1, 1, 1.0);
	DO_TAP_P1(0, 1, 2.0);
	DO_TAP_P1(1, 1, 1.0);
	float inv_total = 1.0 / total;
	gi = gi_sum * inv_total;
	bent = bent_sum * inv_total;
	vec3 sigma = sqrt(max(second_moment * inv_total - gi.rgb * gi.rgb, vec3(0.0)));
	out_gi = gi;
	out_bent = bent;
	out_sigma = clamp(mix(sigma, vec3(0.0), isnan(sigma)), vec3(0.0), vec3(65000.0));
}
#else // PASS2
// Pass 2 AFBC Raster MRT: step-2 3x3 A-Trous + temporal reprojection writing AFBC filtered_gi & filtered_bent.
#define DO_TAP_P2(dx, dy, sw_val)                                                           \
	do {                                                                                    \
		ivec2 tq = clamp(p + 2 * ivec2(dx, dy), ivec2(0), hi);                              \
		hvec3 nn;                                                                           \
		float nz;                                                                           \
		load_guide(tq, nn, nz);                                                             \
		float w = tap_weight_fast_h(cn, cz, neg96_inv_z, nn, nz, half(sw_val));             \
		gi_sum += w * texelFetch(gi_mid, tq, 0);                                            \
		bent_sum += w * texelFetch(bent_mid, tq, 0);                                        \
		total += w;                                                                         \
	} while (false)

void main() {
	ivec2 size = params.mip_size_hi[0].xy;
	ivec2 hi = size - 1;
	ivec2 p = min(ivec2(gl_FragCoord.xy), hi);
	hvec3 cn;
	float cz;
	load_guide(p, cn, cz);
	if (cz >= SKY_DEPTH) {
		out_gi = vec4(0.0, 0.0, 0.0, 1.0);
		out_bent = vec4(0.5, 1.0, 0.5, 1.0);
		return;
	}
	vec4 c_gi = texelFetch(gi_mid, p, 0);
	vec4 c_bent = texelFetch(bent_mid, p, 0);
	vec4 gi;
	vec4 bent;
	vec3 sigma = vec3(0.0);
	if (params.use_spatial_filter != 0) {
		float neg96_inv_z = -96.0 / max(cz, 1e-5);
		vec4 gi_sum = c_gi * 4.0;
		vec4 bent_sum = c_bent * 4.0;
		float total = 4.0;
		DO_TAP_P2(-1, -1, 1.0);
		DO_TAP_P2(0, -1, 2.0);
		DO_TAP_P2(1, -1, 1.0);
		DO_TAP_P2(-1, 0, 2.0);
		DO_TAP_P2(1, 0, 2.0);
		DO_TAP_P2(-1, 1, 1.0);
		DO_TAP_P2(0, 1, 2.0);
		DO_TAP_P2(1, 1, 1.0);
		float inv_total = 1.0 / total;
		gi = gi_sum * inv_total;
		bent = bent_sum * inv_total;
		sigma = texelFetch(sigma_mid, p, 0).rgb;
	} else {
		gi = sanitize_gi(c_gi);
		bent = c_bent;
	}
	gi = sanitize_gi(gi);
	if (any(isnan(sigma)) || any(isinf(sigma))) {
		sigma = vec3(0.0);
	}
	if (params.history_valid != 0) {
		vec4 pos = vec4(view_position_mip(p, 0, cz), 1.0);
		vec4 clip = params.view_to_history_clip * pos;
		vec2 uv = clip.xy / max(clip.w, 1e-6) * 0.5 + 0.5;
		float expected = dot(params.history_depth_row, pos);
		if (clip.w > 0.0 && expected > 0.0 && all(greaterThanEqual(uv, vec2(0.0))) && all(lessThan(uv, vec2(1.0)))) {
			ivec2 q = ivec2(uv * vec2(size));
			float z = texelFetch(history_depth, q, 0).r;
			if (z < SKY_DEPTH && abs(z - expected) < 0.04 * expected) {
				vec4 hist = texelFetch(history_gi, q, 0);
				if (!(any(isnan(hist)) || any(isinf(hist)))) {
					hist = vec4(clamp(hist.rgb, vec3(0.0), vec3(65000.0)), clamp(hist.a, 0.04, 1.0));
					hist.rgb = clamp(hist.rgb, gi.rgb - 1.5 * sigma, gi.rgb + 1.5 * sigma);
					float blend = 0.55 * exp2(-8.0 * abs(hist.a - gi.a));
					gi = mix(gi, hist, blend);
					vec4 hbent = texelFetch(history_bent, q, 0);
					if (!(any(isnan(hbent)) || any(isinf(hbent)))) {
						bent = mix(bent, hbent, blend);
					}
				}
			}
		}
	}
	float luma = dot(gi.rgb, vec3(0.2126, 0.7152, 0.0722));
	gi.rgb *= min(1.0, params.feedback_gain * 16.0 * (1.0 - gi.a) / max(luma, 1e-6));
	vec3 bdir = bent.xyz * 2.0 - 1.0;
	float blen2 = dot(bdir, bdir);
	bdir = blen2 > 1e-8 ? (bdir * inversesqrt(blen2)) : (c_bent.xyz * 2.0 - 1.0);
	bent.xyz = bdir * 0.5 + 0.5;
	out_gi = sanitize_gi(gi);
	out_bent = bent;
}
#endif
#endif
