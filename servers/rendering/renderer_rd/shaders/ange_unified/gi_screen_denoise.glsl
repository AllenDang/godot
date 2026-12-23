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

#ifndef PASS1
// IDs match denoise_spec. Keep UBO defaults when specialized pipelines are unavailable.
layout(constant_id = 0) const bool opt_specialized = false;
layout(constant_id = 1) const bool opt_use_spatial_filter = false;
layout(constant_id = 2) const bool opt_history_valid = false;
layout(constant_id = 3) const bool opt_cam_stationary = false;
layout(constant_id = 4) const bool opt_jitter_only = false;

bool spatial_enabled() {
	return opt_specialized ? opt_use_spatial_filter : params.use_spatial_filter != 0;
}

bool history_enabled() {
	return opt_specialized ? opt_history_valid : params.history_valid != 0;
}

bool history_coord(ivec2 p, ivec2 size, float cz, out ivec2 q, out float expected) {
	if (opt_specialized ? opt_cam_stationary : params.camera_stationary != 0) {
		q = p;
		expected = cz;
		return cz > 0.0;
	}
	// Below the homogeneous divide floor the simple UV translation is invalid.
	if (opt_jitter_only && cz >= 1e-6) {
		vec2 uv = (vec2(p) + 0.5) * params.history_uv.xy + params.history_uv.zw;
		q = ivec2(uv * vec2(size));
		expected = cz;
		return all(greaterThanEqual(uv, vec2(0.0))) && all(lessThan(uv, vec2(1.0)));
	}
	vec4 pos = vec4(view_position_mip(p, 0, cz), 1.0);
	vec4 clip = params.view_to_history_clip * pos;
	vec2 uv = clip.xy / max(clip.w, 1e-6) * 0.5 + 0.5;
	expected = dot(params.history_depth_row, pos);
	if (clip.w > 0.0 && expected > 0.0 && all(greaterThanEqual(uv, vec2(0.0))) && all(lessThan(uv, vec2(1.0)))) {
		q = ivec2(uv * vec2(size));
		return true;
	}
	return false;
}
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
	if (cz < SKY_DEPTH && spatial_enabled()) {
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
	if (cz < SKY_DEPTH && history_enabled()) {
		ivec2 q;
		float expected;
		if (history_coord(p, size, cz, q, expected)) {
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
#define GI_SOURCE raw_gi
#define BENT_SOURCE raw_bent
const int stride_px = 1;
#else
#define GI_SOURCE gi_mid
#define BENT_SOURCE bent_mid
const int stride_px = 2;
#endif

// Both GI sources are RGBA16F. Keep the fetched values in their native
// precision until accumulation. UNORM8 / 255 and the depth weights need FP32.
struct FilterTap {
	hvec4 gi;
	vec4 bent;
	float w;
};

void load_four(ivec2 q0, ivec2 q1, ivec2 q2, ivec2 q3, hvec3 cn, float cz, float neg96_inv_z, hvec4 sw,
		out FilterTap a, out FilterTap b, out FilterTap c, out FilterTap d) {
#ifdef USE_DEPTH_GUIDE
	uvec2 g0 = texelFetch(surface_guide, q0, 0).rg;
	uvec2 g1 = texelFetch(surface_guide, q1, 0).rg;
	uvec2 g2 = texelFetch(surface_guide, q2, 0).rg;
	uvec2 g3 = texelFetch(surface_guide, q3, 0).rg;
#endif
	a.gi = hvec4(texelFetch(GI_SOURCE, q0, 0));
	b.gi = hvec4(texelFetch(GI_SOURCE, q1, 0));
	c.gi = hvec4(texelFetch(GI_SOURCE, q2, 0));
	d.gi = hvec4(texelFetch(GI_SOURCE, q3, 0));
	a.bent = texelFetch(BENT_SOURCE, q0, 0);
	b.bent = texelFetch(BENT_SOURCE, q1, 0);
	c.bent = texelFetch(BENT_SOURCE, q2, 0);
	d.bent = texelFetch(BENT_SOURCE, q3, 0);
#ifdef USE_DEPTH_GUIDE
	hvec3 n0 = unpack_guide_normal_h(g0.x);
	hvec3 n1 = unpack_guide_normal_h(g1.x);
	hvec3 n2 = unpack_guide_normal_h(g2.x);
	hvec3 n3 = unpack_guide_normal_h(g3.x);
	float z0 = uintBitsToFloat(g0.y);
	float z1 = uintBitsToFloat(g1.y);
	float z2 = uintBitsToFloat(g2.y);
	float z3 = uintBitsToFloat(g3.y);
#else
	hvec3 n0, n1, n2, n3;
	float z0, z1, z2, z3;
	load_guide(q0, n0, z0);
	load_guide(q1, n1, z1);
	load_guide(q2, n2, z2);
	load_guide(q3, n3, z3);
#endif
	a.w = tap_weight_fast_h(cn, cz, neg96_inv_z, n0, z0, sw.x);
	b.w = tap_weight_fast_h(cn, cz, neg96_inv_z, n1, z1, sw.y);
	c.w = tap_weight_fast_h(cn, cz, neg96_inv_z, n2, z2, sw.z);
	d.w = tap_weight_fast_h(cn, cz, neg96_inv_z, n3, z3, sw.w);
}

void filter_neighbors(ivec2 p, ivec2 hi, hvec3 cn, float cz, inout vec4 gi, inout vec4 bent, out vec3 sigma) {
	float neg96_inv_z = -96.0 / max(cz, 1e-5);
	ivec2 lo_q = max(p - stride_px, ivec2(0));
	ivec2 hi_q = min(p + stride_px, hi);
	// Preserve row-major accumulation, especially for E[x^2] - E[x]^2.
	vec4 gi_sum = gi * 4.0;
	vec4 bent_sum = bent * 4.0;
	float total = 4.0;
#ifdef PASS1
	vec3 second_moment = gi.rgb * gi.rgb * 4.0;
#define GI_MOMENT(t) second_moment += t.w * vec3(t.gi.rgb) * vec3(t.gi.rgb);
#else
#define GI_MOMENT(t)
#endif
#define GI_ADD(t)               \
	gi_sum += t.w * vec4(t.gi); \
	bent_sum += t.w * t.bent;   \
	GI_MOMENT(t)                \
	total += t.w
	FilterTap nw, north, ne, west;
	load_four(lo_q, ivec2(p.x, lo_q.y), ivec2(hi_q.x, lo_q.y), ivec2(lo_q.x, p.y),
			cn, cz, neg96_inv_z, hvec4(1.0, 2.0, 1.0, 2.0), nw, north, ne, west);
	GI_ADD(nw);
	GI_ADD(north);
	GI_ADD(ne);
	GI_ADD(west);
	FilterTap east, sw, south, se;
	load_four(ivec2(hi_q.x, p.y), ivec2(lo_q.x, hi_q.y), ivec2(p.x, hi_q.y), hi_q,
			cn, cz, neg96_inv_z, hvec4(2.0, 1.0, 2.0, 1.0), east, sw, south, se);
	GI_ADD(east);
	GI_ADD(sw);
	GI_ADD(south);
	GI_ADD(se);
#undef GI_ADD
#undef GI_MOMENT
	float inv_total = 1.0 / total;
	gi = gi_sum * inv_total;
	bent = bent_sum * inv_total;
#ifdef PASS1
	sigma = sqrt(max(second_moment * inv_total - gi.rgb * gi.rgb, vec3(0.0)));
#else
	sigma = history_enabled() ? texelFetch(sigma_mid, p, 0).rgb : vec3(0.0);
#endif
}

#ifdef PASS1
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
	// Probes sanitize before storing, including the center tap.
	vec4 gi = texelFetch(raw_gi, p, 0);
	vec4 bent = texelFetch(raw_bent, p, 0);
	vec3 sigma;
	filter_neighbors(p, hi, cn, cz, gi, bent, sigma);
	out_gi = sanitize_gi(gi);
	out_bent = bent;
	out_sigma = clamp(mix(sigma, vec3(0.0), isnan(sigma)), vec3(0.0), vec3(65000.0));
}
#else // PASS2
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
	vec4 gi = texelFetch(gi_mid, p, 0);
	vec4 c_bent = texelFetch(bent_mid, p, 0);
	ivec2 q;
	float expected;
	bool reproject = history_enabled() && history_coord(p, size, cz, q, expected);
	float z = reproject ? texelFetch(history_depth, q, 0).r : SKY_DEPTH;
	vec4 bent = c_bent;
	vec3 sigma = history_enabled() ? texelFetch(sigma_mid, p, 0).rgb : vec3(0.0);
	bool history_stable = reproject && z < SKY_DEPTH && abs(z - expected) < 0.025 * expected;
	float max_sigma = max(sigma.r, max(sigma.g, sigma.b));
	// Variance-guided bilateral early-out: skip the 24-fetch wide stride-2 spatial pass on
	// flat, converged surfaces that already passed PASS1 and match temporal history.
	if (spatial_enabled() && !(history_stable && max_sigma < 0.018 && gi.a > 0.85)) {
		filter_neighbors(p, hi, cn, cz, gi, bent, sigma);
	}
	gi = sanitize_gi(gi);
	if (reproject && z < SKY_DEPTH && abs(z - expected) < 0.04 * expected) {
		vec4 hist = texelFetch(history_gi, q, 0);
		if (!(any(isnan(hist)) || any(isinf(hist)))) {
			if (any(isnan(sigma)) || any(isinf(sigma))) {
				sigma = vec3(0.0);
			}
			hist = vec4(clamp(hist.rgb, vec3(0.0), vec3(65000.0)), clamp(hist.a, 0.04, 1.0));
			hist.rgb = clamp(hist.rgb, gi.rgb - 1.5 * sigma, gi.rgb + 1.5 * sigma);
			float blend = 0.55 * exp2(-8.0 * abs(hist.a - gi.a));
			gi = mix(gi, hist, blend);
			bent = mix(bent, texelFetch(history_bent, q, 0), blend);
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
