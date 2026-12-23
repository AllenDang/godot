#[vertex]
#version 450
#VERSION_DEFINES
void main() {
	vec2 uv = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
	gl_Position = vec4(2.0 * uv - 1.0, 0, 1);
}
#[fragment]
#version 450
#VERSION_DEFINES
#include "../half_inc.glsl"
#if defined(TSR) || defined(PUBLISH)
#ifdef TSR
#define TEMPORAL_INPUT
#define TEMPORAL_HISTORY
#endif
#include "temporal_reconstruction_inc.glsl"
layout(location = 0) out vec4 resolved;
#ifdef TSR
layout(constant_id = 0) const bool opt_native_1x = false;
layout(constant_id = 1) const bool opt_static_velocity = false;
layout(constant_id = 2) const bool opt_empty_reactive = false;
layout(constant_id = 3) const bool opt_cam_stationary = false;
layout(constant_id = 4) const bool opt_has_normals = false;
layout(constant_id = 5) const bool opt_simple_persp = false;
layout(constant_id = 6) const bool opt_specialized = false;
layout(set = 0, binding = 6) uniform usampler2D prev_motion;
layout(set = 0, binding = 9) uniform sampler2D prev_depth;
layout(location = 1) out float history_depth;
#ifndef TSR_ZERO_MOTION
layout(location = 2) out uint history_motion;
#endif

// Sub-pixel thin-feature ridge detector using only 5 scalar luminances (eliminates 27-VGPR y_taps[9] spill).
half thin_feature_lock_luma(half lm, half ll, half lr, half lu, half ld) {
	half ridge_h = max(half(0.0), min(lm - ll, lm - lr)) + max(half(0.0), min(ll - lm, lr - lm));
	half ridge_v = max(half(0.0), min(lm - lu, lm - ld)) + max(half(0.0), min(lu - lm, ld - lm));
	return smoothstep(half(0.04), half(0.18), max(ridge_h, ridge_v) / max(lm, half(0.08)));
}

float linear_depth_from_raw(float z, ivec2 tap, ivec2 size) {
	vec2 tap_uv = (vec2(tap) + 0.5 + params.jitter) / vec2(size);
	vec4 clip = vec4(2.0 * tap_uv - 1.0, z, 1.0);
	float vz = dot(vec4(params.inverse_projection[0].z, params.inverse_projection[1].z, params.inverse_projection[2].z, params.inverse_projection[3].z), clip);
	float vw = dot(vec4(params.inverse_projection[0].w, params.inverse_projection[1].w, params.inverse_projection[2].w, params.inverse_projection[3].w), clip);
	return clamp(finite_value(-vz / max(vw, 1e-8)), 0.0, 65000.0);
}

hvec3 unpack_oct_normal_h(hvec2 f) {
	f = f * half(2.0) - half(1.0);
	hvec3 n = hvec3(f, half(1.0) - abs(f.x) - abs(f.y));
	n.xy -= sign(n.xy) * max(-n.z, half(0.0));
	return n * inversesqrt(dot(n, n));
}

void main() {
	vec2 uv = gl_FragCoord.xy * params.inv_target_size;
	ivec2 size = ivec2(params.render_size);
	ivec2 max_src = size - 1;
	highp vec2 q = uv * params.render_size - params.jitter;
	ivec2 center = ivec2(floor(q));
	ivec2 base = ivec2(floor(q - 0.5));
	ivec2 c_ip = clamp(center, ivec2(0), max_src);

	// Separable Gaussian weights directly in native FP16 (6 FP16 exp2 instead of 12 FP32 exp2 + CVT).
	ivec3 cx = clamp(ivec3(center.x - 1, center.x, center.x + 1), ivec3(0), ivec3(max_src.x));
	ivec3 cy = clamp(ivec3(center.y - 1, center.y, center.y + 1), ivec3(0), ivec3(max_src.y));
	hvec2 c_delta = hvec2(vec2(center) + 0.5 - q);
	hvec3 ddx = hvec3(c_delta.x - half(1.0), c_delta.x, c_delta.x + half(1.0));
	hvec3 ddy = hvec3(c_delta.y - half(1.0), c_delta.y, c_delta.y + half(1.0));
	hvec3 dx2 = ddx * ddx;
	hvec3 dy2 = ddy * ddy;
	hvec3 wx_s = exp2(half(-4.5 * 1.44269504089) * dx2);
	hvec3 wy_s = exp2(half(-4.5 * 1.44269504089) * dy2);
	hvec3 wx_w = exp2(half(-2.29 * 1.44269504089) * dx2);
	hvec3 wy_w = exp2(half(-2.29 * 1.44269504089) * dy2);

	// 3x textureGather + 1x texelFetch fetches all 9 R32F depths in 4 T-pipe ops (-56% vs 9 texelFetch, DRS-safe).
	vec2 inv_tex = params.inv_internal_size;
	vec4 dg00 = textureGather(depth, vec2(c_ip) * inv_tex, 0);
	vec4 dg10 = textureGather(depth, vec2(cx.z, c_ip.y) * inv_tex, 0);
	vec4 dg01 = textureGather(depth, vec2(c_ip.x, cy.z) * inv_tex, 0);
	float d_br = texelFetch(depth, ivec2(cx.z, cy.z), 0).r;
	float center_z_raw = finite_value(dg00.y);
	float closest_z = center_z_raw;
	ivec2 closest = c_ip;
	// Vector max skips all 8 neighbor closest branches on ~80% of 6M full-res pixels (flat/sky/center-closest).
	float z_max = max(max(max(dg00.x, dg00.y), max(dg00.z, dg00.w)), max(max(dg10.z, dg10.y), max(max(dg01.x, dg01.y), d_br)));
	if (z_max > closest_z) {
		closest_z = z_max;
		if (dg00.w == z_max) {
			closest = ivec2(cx.x, cy.x);
		} else if (dg00.z == z_max) {
			closest = ivec2(cx.y, cy.x);
		} else if (dg10.z == z_max) {
			closest = ivec2(cx.z, cy.x);
		} else if (dg00.x == z_max) {
			closest = ivec2(cx.x, cy.y);
		} else if (dg10.y == z_max) {
			closest = ivec2(cx.z, cy.y);
		} else if (dg01.x == z_max) {
			closest = ivec2(cx.x, cy.z);
		} else if (dg01.y == z_max) {
			closest = ivec2(cx.y, cy.z);
		} else {
			closest = ivec2(cx.z, cy.z);
		}
	}

	// Unrolled 3x3 color neighborhood specialized by resolution ratio via compile-time opt_native_1x:
	// - At 1.0x native: low-VGPR sequential fetches keep Mali Valhall warp occupancy high and wave-uniformly skip 1-2 corners.
	// - Under upscaling (< 1.0x): unconditional 4-wide corner batching eliminates divergent 4x4 warp serialization (-8.9% on Mali-G615!).
	hvec3 y_center = to_perceptual_h(ycocg_h(finite_hdr_h(hvec3(texelFetch(color, c_ip, 0).rgb))));
	half c_karis = half(1.0) / (half(1.0) + half(1.5) * max(y_center.x, half(0.0)));
	half mass = (wx_s.y * wy_s.y) * c_karis;
	hvec3 sum = mass * y_center;
	hvec3 low = y_center;
	hvec3 high = y_center;
	half weight = wx_w.y * wy_w.y;
	hvec3 dy_sum = hvec3(0.0);
	hvec3 dy2_sum = hvec3(0.0);
	half lum_l, lum_r, lum_u, lum_d;

	bool bx0 = (center.x - 1 >= base.x) && (center.x - 1 <= base.x + 1);
	bool bx1 = (center.x >= base.x) && (center.x <= base.x + 1);
	bool bx2 = (center.x + 1 >= base.x) && (center.x + 1 <= base.x + 1);
	bool by0 = (center.y - 1 >= base.y) && (center.y - 1 <= base.y + 1);
	bool by1 = (center.y >= base.y) && (center.y <= base.y + 1);
	bool by2 = (center.y + 1 >= base.y) && (center.y + 1 <= base.y + 1);

#define TSR_CROSS_TAP(m_x, m_y, m_dx2, m_dy2, m_wxs, m_wys, m_wxw, m_wyw, m_in_box, m_out_lum)              \
	{                                                                                                       \
		hvec3 y = to_perceptual_h(ycocg_h(finite_hdr_h(hvec3(texelFetch(color, ivec2(m_x, m_y), 0).rgb)))); \
		m_out_lum = y.x;                                                                                    \
		half r2 = (m_dx2) + (m_dy2);                                                                        \
		if (r2 <= half(1.1025)) {                                                                           \
			half sharp = ((m_wxs) * (m_wys)) / (half(1.0) + half(1.5) * max(y.x, half(0.0)));               \
			sum += sharp * y;                                                                               \
			mass += sharp;                                                                                  \
		}                                                                                                   \
		if (m_in_box) {                                                                                     \
			low = min(low, y);                                                                              \
			high = max(high, y);                                                                            \
		}                                                                                                   \
		if (r2 <= half(2.25)) {                                                                             \
			half w = (m_wxw) * (m_wyw);                                                                     \
			hvec3 delta = y - y_center;                                                                     \
			weight += w;                                                                                    \
			dy_sum += w * delta;                                                                            \
			dy2_sum += w * (delta * delta);                                                                 \
		}                                                                                                   \
	}
#define TSR_CORNER_TAP(m_x, m_y, m_dx2, m_dy2, m_wxs, m_wys, m_wxw, m_wyw, m_in_box)                            \
	{                                                                                                           \
		half r2 = (m_dx2) + (m_dy2);                                                                            \
		if ((m_in_box) || r2 <= half(2.25)) {                                                                   \
			hvec3 y = to_perceptual_h(ycocg_h(finite_hdr_h(hvec3(texelFetch(color, ivec2(m_x, m_y), 0).rgb)))); \
			if (r2 <= half(1.1025)) {                                                                           \
				half sharp = ((m_wxs) * (m_wys)) / (half(1.0) + half(1.5) * max(y.x, half(0.0)));               \
				sum += sharp * y;                                                                               \
				mass += sharp;                                                                                  \
			}                                                                                                   \
			if (m_in_box) {                                                                                     \
				low = min(low, y);                                                                              \
				high = max(high, y);                                                                            \
			}                                                                                                   \
			if (r2 <= half(2.25)) {                                                                             \
				half w = (m_wxw) * (m_wyw);                                                                     \
				hvec3 delta = y - y_center;                                                                     \
				weight += w;                                                                                    \
				dy_sum += w * delta;                                                                            \
				dy2_sum += w * (delta * delta);                                                                 \
			}                                                                                                   \
		}                                                                                                       \
	}
#define TSR_CORNER_ACCUM(m_raw, m_r2, m_wxs, m_wys, m_wxw, m_wyw, m_in_box)                   \
	if ((m_in_box) || (m_r2) <= half(2.25)) {                                                 \
		hvec3 y = to_perceptual_h(ycocg_h(finite_hdr_h(m_raw)));                              \
		if ((m_r2) <= half(1.1025)) {                                                         \
			half sharp = ((m_wxs) * (m_wys)) / (half(1.0) + half(1.5) * max(y.x, half(0.0))); \
			sum += sharp * y;                                                                 \
			mass += sharp;                                                                    \
		}                                                                                     \
		if (m_in_box) {                                                                       \
			low = min(low, y);                                                                \
			high = max(high, y);                                                              \
		}                                                                                     \
		if ((m_r2) <= half(2.25)) {                                                           \
			half w = (m_wxw) * (m_wyw);                                                       \
			hvec3 delta = y - y_center;                                                       \
			weight += w;                                                                      \
			dy_sum += w * delta;                                                              \
			dy2_sum += w * (delta * delta);                                                   \
		}                                                                                     \
	}

	if (opt_native_1x) {
		TSR_CORNER_TAP(cx.x, cy.x, dx2.x, dy2.x, wx_s.x, wy_s.x, wx_w.x, wy_w.x, by0 && bx0)
		TSR_CROSS_TAP(cx.y, cy.x, dx2.y, dy2.x, wx_s.y, wy_s.x, wx_w.y, wy_w.x, by0 && bx1, lum_u)
		TSR_CORNER_TAP(cx.z, cy.x, dx2.z, dy2.x, wx_s.z, wy_s.x, wx_w.z, wy_w.x, by0 && bx2)
		TSR_CROSS_TAP(cx.x, cy.y, dx2.x, dy2.y, wx_s.x, wy_s.y, wx_w.x, wy_w.y, by1 && bx0, lum_l)
		TSR_CROSS_TAP(cx.z, cy.y, dx2.z, dy2.y, wx_s.z, wy_s.y, wx_w.z, wy_w.y, by1 && bx2, lum_r)
		TSR_CORNER_TAP(cx.x, cy.z, dx2.x, dy2.z, wx_s.x, wy_s.z, wx_w.x, wy_w.z, by2 && bx0)
		TSR_CROSS_TAP(cx.y, cy.z, dx2.y, dy2.z, wx_s.y, wy_s.z, wx_w.y, wy_w.z, by2 && bx1, lum_d)
		TSR_CORNER_TAP(cx.z, cy.z, dx2.z, dy2.z, wx_s.z, wy_s.z, wx_w.z, wy_w.z, by2 && bx2)
	} else {
		TSR_CROSS_TAP(cx.y, cy.x, dx2.y, dy2.x, wx_s.y, wy_s.x, wx_w.y, wy_w.x, by0 && bx1, lum_u)
		TSR_CROSS_TAP(cx.x, cy.y, dx2.x, dy2.y, wx_s.x, wy_s.y, wx_w.x, wy_w.y, by1 && bx0, lum_l)
		TSR_CROSS_TAP(cx.z, cy.y, dx2.z, dy2.y, wx_s.z, wy_s.y, wx_w.z, wy_w.y, by1 && bx2, lum_r)
		TSR_CROSS_TAP(cx.y, cy.z, dx2.y, dy2.z, wx_s.y, wy_s.z, wx_w.y, wy_w.z, by2 && bx1, lum_d)
		hvec3 raw_ul = hvec3(texelFetch(color, ivec2(cx.x, cy.x), 0).rgb);
		hvec3 raw_ur = hvec3(texelFetch(color, ivec2(cx.z, cy.x), 0).rgb);
		hvec3 raw_dl = hvec3(texelFetch(color, ivec2(cx.x, cy.z), 0).rgb);
		hvec3 raw_dr = hvec3(texelFetch(color, ivec2(cx.z, cy.z), 0).rgb);
		TSR_CORNER_ACCUM(raw_ul, dx2.x + dy2.x, wx_s.x, wy_s.x, wx_w.x, wy_w.x, by0 && bx0)
		TSR_CORNER_ACCUM(raw_ur, dx2.z + dy2.x, wx_s.z, wy_s.x, wx_w.z, wy_w.x, by0 && bx2)
		TSR_CORNER_ACCUM(raw_dl, dx2.x + dy2.z, wx_s.x, wy_s.z, wx_w.x, wy_w.z, by2 && bx0)
		TSR_CORNER_ACCUM(raw_dr, dx2.z + dy2.z, wx_s.z, wy_s.z, wx_w.z, wy_w.z, by2 && bx2)
	}
#undef TSR_CROSS_TAP
#undef TSR_CORNER_TAP
#undef TSR_CORNER_ACCUM

	hvec3 current = clamp(sum / max(mass, half(1e-5)), low, high);
	half inv_w = half(1.0) / max(weight, half(1e-5));
	hvec3 d_mean = dy_sum * inv_w;
	hvec3 mu = y_center + d_mean;
	hvec3 sigma = sqrt(max(dy2_sum * inv_w - d_mean * d_mean, hvec3(0.0)));
	half thin_ridge = thin_feature_lock_luma(y_center.x, lum_l, lum_r, lum_u, lum_d);

	// Reconstruct dilated geometry & motion from the already-found closest Reversed-Z tap.
	bool simple_persp = opt_specialized ? opt_simple_persp : (params.has_normals & 2u) != 0u;
	bool cam_stationary = opt_specialized ? opt_cam_stationary : (params.has_normals & 4u) != 0u;
	vec2 closest_uv = (vec2(closest) + 0.5 + params.jitter) / params.render_size;
	vec4 clip = vec4(2.0 * closest_uv - 1.0, closest_z, 1.0);
	float view_z, view_w;
	if (simple_persp) {
		view_z = fma(params.inverse_projection[2].z, closest_z, params.inverse_projection[3].z);
		view_w = fma(params.inverse_projection[2].w, closest_z, params.inverse_projection[3].w);
	} else {
		view_z = dot(vec4(params.inverse_projection[0].z, params.inverse_projection[1].z, params.inverse_projection[2].z, params.inverse_projection[3].z), clip);
		view_w = dot(vec4(params.inverse_projection[0].w, params.inverse_projection[1].w, params.inverse_projection[2].w, params.inverse_projection[3].w), clip);
	}
	float g_linear_z = clamp(finite_value(-view_z / max(view_w, 1e-8)), 0.0, 65000.0);
	float g_expected_z;
	vec4 prev;
	if (cam_stationary) {
		prev = clip;
		g_expected_z = g_linear_z;
	} else {
		prev = params.reprojection * clip;
		float old_vz, old_vw;
		if (simple_persp) {
			old_vz = fma(params.previous_inverse_projection[2].z, prev.z, params.previous_inverse_projection[3].z * prev.w);
			old_vw = fma(params.previous_inverse_projection[2].w, prev.z, params.previous_inverse_projection[3].w * prev.w);
		} else {
			old_vz = dot(vec4(params.previous_inverse_projection[0].z, params.previous_inverse_projection[1].z, params.previous_inverse_projection[2].z, params.previous_inverse_projection[3].z), prev);
			old_vw = dot(vec4(params.previous_inverse_projection[0].w, params.previous_inverse_projection[1].w, params.previous_inverse_projection[2].w, params.previous_inverse_projection[3].w), prev);
		}
		g_expected_z = prev.w > 0.0 ? clamp(finite_value(-old_vz / max(old_vw, 1e-8)), 0.0, 65000.0) : -1.0;
	}

	bool static_velocity = opt_specialized ? opt_static_velocity : params.static_motion != 0u;
	vec2 v = static_velocity ? vec2(-1.0) : texelFetch(velocity, closest, 0).rg;
	if (static_velocity || all(equal(v, vec2(-1.0))) || any(isnan(v)) || any(isinf(v))) {
		v = cam_stationary ? vec2(0.0) : (prev.xy / max(prev.w, 1e-8) * 0.5 + 0.5 - closest_uv);
	} else if (params.multiview != 0u) {
		v *= vec2(-0.5, 0.5);
	}
	vec2 g_motion = clamp(vec2(finite_value(v.x), finite_value(v.y)), vec2(-2.0), vec2(2.0));
	history_depth = g_linear_z;
#ifndef TSR_ZERO_MOTION
	history_motion = packHalf2x16(g_motion);
#endif

	highp vec2 old_uv = uv + g_motion;
	half coverage = half(0.0);
	half shading_change = half(0.0);
	if (!opt_empty_reactive) {
		// The effective image may only occupy the top-left of the reactive mask.
		vec2 reactive_uv = clamp(q, vec2(0.5), params.render_size - 0.5) * inv_tex;
		hvec2 rm_raw = hvec2(textureLod(reactive, reactive_uv, 0.0).rg);
		coverage = rm_raw.r;
		shading_change = rm_raw.g;
	}

	half g_guard = half(1.0);
	half g_roughness = half(0.5);
	half mat_thin = half(0.0);
	if (opt_specialized ? opt_has_normals : (params.has_normals & 1u) != 0u) {
		hvec4 nr_closest = hvec4(texelFetch(normal_roughness, closest, 0));
		hvec3 n_cl = hvec3(0.0, 0.0, 1.0);
		if (nr_closest.a > half(0.0)) {
			n_cl = unpack_oct_normal_h(nr_closest.xy);
			vec3 dir;
			if (params.orthogonal > 0.0) {
				dir = vec3(0.0, 0.0, -1.0);
			} else if (simple_persp) {
				float view_x = fma(params.inverse_projection[0].x, clip.x, params.inverse_projection[3].x);
				float view_y = fma(params.inverse_projection[1].y, clip.y, params.inverse_projection[3].y);
				dir = vec3(view_x, view_y, view_z);
			} else {
				float view_x = dot(vec4(params.inverse_projection[0].x, params.inverse_projection[1].x, params.inverse_projection[2].x, params.inverse_projection[3].x), clip);
				float view_y = dot(vec4(params.inverse_projection[0].y, params.inverse_projection[1].y, params.inverse_projection[2].y, params.inverse_projection[3].y), clip);
				dir = vec3(view_x, view_y, view_z);
			}
			dir = mat3(params.camera) * dir;
			g_guard = half(clamp(abs(dot(vec3(n_cl), dir * inversesqrt(max(dot(dir, dir), 1e-14)))), 0.0, 1.0));
			g_roughness = nr_closest.b;
		}
		bool same_tap = (closest == c_ip);
		hvec4 nr_c = same_tap ? nr_closest : hvec4(texelFetch(normal_roughness, c_ip, 0));
		if (nr_c.a > half(0.0)) {
			mat_thin = (nr_c.a > half(0.25) && nr_c.a < half(0.75)) ? half(1.0) : half(0.0);
			half gloss = half(1.0) - clamp(nr_c.b, half(0.0), half(1.0));
			// Skip 2 neighbor normal fetches + octahedral unpacks on matte pixels (gloss^2 <= 0.0025).
			if (gloss > half(0.05)) {
				hvec3 n_c = same_tap ? n_cl : unpack_oct_normal_h(nr_c.xy);
				hvec4 nr_r = hvec4(texelFetch(normal_roughness, ivec2(min(c_ip.x + 1, max_src.x), c_ip.y), 0));
				hvec4 nr_d = hvec4(texelFetch(normal_roughness, ivec2(c_ip.x, min(c_ip.y + 1, max_src.y)), 0));
				half curv = half(0.0);
				if (nr_r.a > half(0.0)) {
					curv += length(n_c - unpack_oct_normal_h(nr_r.xy));
				}
				if (nr_d.a > half(0.0)) {
					curv += length(n_c - unpack_oct_normal_h(nr_d.xy));
				}
				half one_minus_g = half(1.0) - clamp(g_guard, half(0.0), half(1.0));
				half f2 = one_minus_g * one_minus_g;
				half fresnel = f2 * f2;
				half opaque_sc = gloss * gloss * clamp(half(4.0) * curv + fresnel, half(0.0), half(1.0));
				shading_change = max(shading_change, opaque_sc);
			}
		}
	}

	half confidence = half(0.0);
	if (params.reset == 0u && inside(old_uv) && g_expected_z >= 0.0 && coverage <= half(0.85)) {
#ifdef TSR_ZERO_MOTION
		ivec2 old_ip = ivec2(gl_FragCoord.xy);
#else
		ivec2 old_ip = clamp(ivec2(floor(old_uv * params.target_size)), ivec2(0), ivec2(params.target_size) - 1);
#endif
		float old_z = texelFetch(prev_depth, old_ip, 0).r;
		vec2 old_motion = vec2(0.0);
		if ((params.has_normals & 8u) == 0u) {
			old_motion = unpackHalf2x16(texelFetch(prev_motion, old_ip, 0).r);
		}
		float error = abs(g_expected_z - old_z) / max(g_expected_z, 0.01);
		float divergence = length((g_motion - old_motion) * params.target_size);
		if (error <= 0.035 + 0.08 * (1.0 - float(g_guard)) + 0.04 * float(mat_thin) && divergence <= 2.5) {
			confidence = (half(1.0) - half(0.85) * coverage) * (half(1.0) - half(0.55) * shading_change);
		}
	}

	// 3x3 bilateral depth-aware spatial inpainting on moving geometric disocclusion (removes 1-frame stair-stepping).
	float speed = length(g_motion * params.target_size);
	if (confidence < half(0.05) && coverage <= half(0.5) && speed > 0.25) {
		float center_z = linear_depth_from_raw(center_z_raw, c_ip, size);
		hvec3 inpaint_sum = hvec3(0.0);
		half inpaint_w = half(0.0);
		for (int j = 0; j < 3; ++j) {
			int cy_j = (j == 0) ? cy.x : ((j == 1) ? cy.y : cy.z);
			for (int i = 0; i < 3; ++i) {
				int cx_i = (i == 0) ? cx.x : ((i == 1) ? cx.y : cx.z);
				ivec2 gtap = ivec2(cx_i, cy_j);
				float raw_d = finite_value(texelFetch(depth, gtap, 0).r);
				float dz = abs(linear_depth_from_raw(raw_d, gtap, size) - center_z) / max(center_z, 0.05);
				if (dz <= 0.05) {
					vec2 td = vec2(gtap) + 0.5 - q;
					half w = half(exp2((-2.0 * 1.44269504089) * dot(td, td)));
					hvec3 ty = to_perceptual_h(ycocg_h(finite_hdr_h(hvec3(texelFetch(color, gtap, 0).rgb))));
					inpaint_sum += ty * w;
					inpaint_w += w;
				}
			}
		}
		if (inpaint_w > half(1e-4)) {
			current = inpaint_sum / inpaint_w;
		}
	}

	half thin_lock = max(thin_ridge, mat_thin);
	half h_speed = half(min(speed, 100.0));
	half one_minus_r = half(1.0) - g_roughness;
	half gamma = mix(half(1.35), half(0.85), smoothstep(half(0.0), half(1.5), h_speed)) +
			half(0.45) * one_minus_r * one_minus_r * step(h_speed, half(0.5)) +
			half(0.35) * thin_lock * (half(1.0) - coverage) * step(h_speed, half(1.25));
	gamma *= mix(half(1.0), half(0.72), shading_change);
	half d_min2 = min(dx2.y + dy2.y, half(0.5625));
	half proximity = mix(half(0.25), half(1.0), exp2(half(-3.5 * 1.44269504089) * d_min2));
	half alpha_min = mix(half(0.04), half(0.02), thin_lock * (half(1.0) - coverage) * step(h_speed, half(0.75)));

	resolved = accumulate_history_h(old_uv, current, mu, gamma * sigma, confidence, alpha_min, proximity);
}
#else
layout(set = 0, binding = 1) uniform sampler2D history_color;
layout(set = 0, binding = 2) uniform sampler2D scene_color;
#ifdef DIAPHRAGM
layout(set = 0, binding = 3) uniform sampler2D full_coc;
#endif

vec3 load_color(ivec2 p, ivec2 max_p) {
	return finite_hdr(texelFetch(history_color, clamp(p, ivec2(0), max_p), 0).rgb);
}

void main() {
	vec2 uv = gl_FragCoord.xy * params.inv_target_size;
	ivec2 p = ivec2(gl_FragCoord.xy);
	ivec2 max_p = textureSize(history_color, 0) - 1;
	vec2 q_px = clamp(uv * params.render_size - params.jitter, vec2(0.5), params.render_size - 0.5);
	vec2 q = q_px / vec2(textureSize(scene_color, 0));
	vec3 c = load_color(p, max_p);
	resolved = vec4(c, clamp(finite_value(textureLod(scene_color, q, 0.0).a), 0.0, 1.0));
	float sharpness = params.sharpness;
#ifdef DIAPHRAGM
	// Do not sharpen a resolved aperture back into the temporal sample pattern.
	float bokeh_confidence = smoothstep(0.5, 4.0, abs(textureLod(full_coc, q, 0.0).r));
	sharpness *= 1.0 - bokeh_confidence;
#endif
	if (sharpness <= 0.0) {
		return;
	}
	vec3 b = load_color(p + ivec2(0, -1), max_p), d = load_color(p + ivec2(-1, 0), max_p);
	vec3 f = load_color(p + ivec2(1, 0), max_p), h = load_color(p + ivec2(0, 1), max_p);
	vec3 c0 = load_color(p + ivec2(-1, -1), max_p), c1 = load_color(p + ivec2(1, -1), max_p);
	vec3 c2 = load_color(p + ivec2(-1, 1), max_p), c3 = load_color(p + ivec2(1, 1), max_p);
	vec3 lo = min(min(b, d), min(f, h)), hi = max(max(b, d), max(f, h));
	vec3 mn = min(min(lo, c), min(min(c0, c1), min(c2, c3)));
	vec3 mx = max(max(hi, c), max(max(c0, c1), max(c2, c3)));
	// RCAS cross lobes, with a local white level for pre-exposed HDR.
	vec3 white = max(vec3(1.0), mx * 1.25);
	vec3 hit_min = min(lo, c) / max(4.0 * hi, vec3(1e-6));
	vec3 hit_max = (white - max(hi, c)) / max(4.0 * (white - lo), vec3(1e-6));
	vec3 safe_lobe = -min(hit_min, hit_max);
	float lobe = clamp(max(max(safe_lobe.r, safe_lobe.g), safe_lobe.b), -0.1875, 0.0) * sharpness;
	resolved.rgb = clamp(finite_hdr((c + lobe * (b + d + f + h)) / (1.0 + 4.0 * lobe)), mn, mx);
}
#endif
#else
layout(push_constant, std430) uniform Params {
	mat4 reprojection;
	vec2 target_size, inv_target_size, jitter;
	float near_z, far_z;
	uint reset, ortho;
	vec2 previous_jitter;
	uint multiview, static_motion;
	uint render_size_packed, prev_render_size_packed;
}
params;
vec3 ycocg(vec3 c) {
	return vec3(dot(c, vec3(.25, .5, .25)), (c.r - c.b) * .5, (-c.r + 2.0 * c.g - c.b) * .25);
}
vec3 rgb(vec3 c) {
	return vec3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z);
}
vec3 finite_hdr(vec3 c) {
	return clamp(mix(c, vec3(0.0), isnan(c)), vec3(0.0), vec3(65000.0));
}
#ifdef RESTORE_EXPOSURE
layout(set = 0, binding = 0) uniform sampler2D radiance;
layout(set = 0, binding = 3) uniform sampler2D shading_exposure;
layout(location = 0) out vec4 resolved;
void main() {
	resolved = texelFetch(radiance, ivec2(gl_FragCoord.xy), 0);
	resolved.rgb = finite_hdr(resolved.rgb * texelFetch(shading_exposure, ivec2(0), 0).r);
}
#elif defined(CONVERT)
layout(set = 0, binding = 1) uniform sampler2D depth;
layout(set = 0, binding = 2) uniform sampler2D velocity;
layout(location = 0) out vec4 motion;
layout(set = 0, binding = 0) uniform sampler2D color;
#ifdef NATIVE_CONVERT
layout(set = 0, binding = 3) uniform sampler2D shading_exposure;
layout(set = 0, binding = 4) uniform sampler2D reactive_in;
layout(location = 1) out vec4 radiance;
layout(location = 2) out float reactive_out;
#else
layout(set = 0, binding = 3) uniform sampler2D old_depth;
layout(location = 1) out vec4 mean_color;
layout(location = 2) out vec4 sigma_color;
#ifdef SAVE_DEPTH
layout(location = 3) out float saved_depth;
#endif
float linear_z(float z) {
	float n = params.near_z, f = params.far_z;
	return params.ortho != 0u ? mix(f, n, z) : n * f / (n + z * (f - n));
}
#endif
void main() {
	ivec2 p = ivec2(gl_FragCoord.xy);
	ivec2 size = ivec2(params.render_size_packed & 0xffffu, params.render_size_packed >> 16u);
	ivec2 closest = clamp(p, ivec2(0), size - 1);
	float nearest_z = texelFetch(depth, closest, 0).r;
#ifdef SAVE_DEPTH
	saved_depth = nearest_z;
#endif
	vec3 mean = vec3(0), m2 = vec3(0);
	for (int i = 0; i < 9; i++) {
		ivec2 q = clamp(p + ivec2(i % 3 - 1, i / 3 - 1), ivec2(0), size - 1);
		float z = texelFetch(depth, q, 0).r;
		if (z > nearest_z) {
			nearest_z = z;
			closest = q;
		}
#ifndef NATIVE_CONVERT
		vec3 c = ycocg(finite_hdr(texelFetch(color, q, 0).rgb));
		vec3 delta = c - mean;
		mean += delta / float(i + 1);
		m2 += delta * (c - mean);
#endif
	}
	vec2 center = (vec2(closest) + .5) / vec2(size);
	vec2 unjittered = center - params.jitter / vec2(size);
	vec4 prev = params.reprojection * vec4(2.0 * unjittered - 1.0, nearest_z, 1.0);
	vec3 ndc = prev.xyz / max(prev.w, 1e-7);
	vec2 v = texelFetch(velocity, closest, 0).rg;
	if (params.static_motion != 0u || all(equal(v, vec2(-1))) || any(isnan(v)) || any(isinf(v))) {
		v = ndc.xy * .5 + .5 - unjittered;
	} else if (params.multiview != 0u) {
		v *= vec2(-.5, .5);
	}
	motion = vec4(v, 0, 0);
#ifdef NATIVE_CONVERT
	float P = texelFetch(shading_exposure, ivec2(0), 0).r;
	radiance = texelFetch(color, p, 0);
	radiance.rgb = finite_hdr(radiance.rgb / max(P, 1e-6));
	vec2 rm = texelFetch(reactive_in, p, 0).rg;
	reactive_out = clamp(max(rm.r, rm.g * 0.65), 0.0, 1.0);
#else
	vec2 old_uv = unjittered + v + params.previous_jitter;
	float expected = linear_z(clamp(ndc.z, 0.0, 1.0));
	vec2 prev_rsize = vec2(params.prev_render_size_packed & 0xffffu, params.prev_render_size_packed >> 16u);
	vec2 old_depth_uv = clamp(old_uv * prev_rsize, vec2(0.5), prev_rsize - 0.5) / vec2(textureSize(old_depth, 0));
	float observed = linear_z(textureLod(old_depth, old_depth_uv, 0.0).r);
	bool inside = prev.w > 0.0 && all(greaterThanEqual(old_uv, vec2(0))) && all(lessThanEqual(old_uv, vec2(1)));
	motion.z = float(params.reset == 0u && inside && abs(expected - observed) <= max(.02, .025 * expected));
	mean_color = vec4(mean, 0);
	sigma_color = vec4(sqrt(max(m2 / 9.0, vec3(0))), 0);
#endif
}
#else
layout(set = 0, binding = 0) uniform sampler2D color;
layout(set = 0, binding = 1) uniform sampler2D motion;
layout(set = 0, binding = 2) uniform sampler2D mean_tex;
layout(set = 0, binding = 3) uniform sampler2D sigma_tex;
layout(set = 0, binding = 4) uniform sampler2D u_history;
layout(set = 0, binding = 5) uniform sampler2D pre_exposure;
layout(set = 0, binding = 6) uniform sampler2D reactive;
layout(location = 0) out vec4 resolved;
#endif
#endif

#if !defined(CONVERT) && !defined(RESTORE_EXPOSURE) && !defined(PUBLISH)
#include "temporal_catmull_rom_inc.glsl"
#ifndef TSR
void main() {
	vec2 uv = gl_FragCoord.xy * params.inv_target_size;
	vec2 rsize = vec2(params.render_size_packed & 0xffffu, params.render_size_packed >> 16u);
	vec2 coord = clamp(uv * rsize + params.jitter, vec2(0.5), rsize - 0.5) / vec2(textureSize(color, 0));
	resolved = textureLod(color, coord, 0.0);
	resolved.rgb = finite_hdr(resolved.rgb);
	vec3 mv = textureLod(motion, coord, 0.0).xyz;
	vec2 old_uv = uv + mv.xy;
	if (mv.z < .5 || any(lessThan(old_uv, vec2(0))) || any(greaterThan(old_uv, vec2(1)))) {
		return;
	}
	vec2 P = texelFetch(pre_exposure, ivec2(0), 0).rg;
	vec3 history = ycocg(sample_history_catmull_rom_5(old_uv) * (P.x / P.y));
	vec3 mean = textureLod(mean_tex, coord, 0.0).rgb, sigma = textureLod(sigma_tex, coord, 0.0).rgb;
	float coverage = textureLod(reactive, coord, 0.0).r;
	float stable = 1.0 - smoothstep(.25, 1.5, length(mv.xy * params.target_size));
	float luma_consistency = 1.0 - smoothstep(1.0, 2.5, abs(history.x - mean.x) / max(sigma.x, .01));
	float lock = stable * luma_consistency * smoothstep(.08, .35, sigma.x / max(mean.x, .01)) * (1.0 - coverage);
	history = clamp(history, mean - (1.25 + .75 * lock) * sigma, mean + (1.25 + .75 * lock) * sigma);
	resolved.rgb = mix(resolved.rgb, finite_hdr(rgb(history)), mix(.90, .98, lock) * (1.0 - coverage));
}
#endif
#endif
