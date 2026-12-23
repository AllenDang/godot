#[compute]
#version 450
#VERSION_DEFINES
#define TSR_COMPUTE
#define TEMPORAL_INPUT
#define TEMPORAL_HISTORY
#include "../half_inc.glsl"
#include "temporal_catmull_rom_inc.glsl"
#include "temporal_reconstruction_inc.glsl"

layout(local_size_x = 16, local_size_y = 16, local_size_z = 1) in;

layout(constant_id = 0) const bool opt_native_1x = false;
layout(constant_id = 1) const bool opt_static_velocity = false;
layout(constant_id = 2) const bool opt_empty_reactive = false;
layout(constant_id = 3) const bool opt_cam_stationary = false;
layout(constant_id = 4) const bool opt_has_normals = false;
layout(constant_id = 5) const bool opt_simple_persp = false;
layout(constant_id = 6) const bool opt_specialized = false;
layout(set = 0, binding = 6) uniform usampler2D prev_motion;
layout(set = 0, binding = 9) uniform sampler2D prev_depth;
layout(rgba16f, set = 0, binding = 10) uniform restrict writeonly image2D dst_resolved;
layout(r16f, set = 0, binding = 11) uniform restrict writeonly image2D dst_history_depth;
#ifndef TSR_ZERO_MOTION
layout(r32ui, set = 0, binding = 12) uniform restrict writeonly uimage2D dst_history_motion;
#endif
#ifdef FUSE_DOF_COMPOSITE
layout(set = 0, binding = 13) uniform sampler2D dof_background;
layout(set = 0, binding = 14) uniform sampler2D dof_foreground;
layout(set = 0, binding = 15) uniform sampler2D dof_coc;
layout(push_constant, std430) uniform DofCompositePush {
	ivec2 eff_half;
	vec2 inv_bg_size;
}
dof_pc;
#endif

// 16 outputs plus a one-texel halo on each side and one extra texel for floor rounding.
shared float s_depth[361];
#ifdef EXPLICIT_FP16
shared uvec2 s_y[361];
#else
// Without native half arithmetic the raster path keeps perceptual YCoCg in FP32.
shared vec3 s_y[361];
#endif

hvec3 load_y_lds(int idx) {
#ifdef EXPLICIT_FP16
	uvec2 y = s_y[idx];
	return hvec3(unpackHalf2x16(y.x), unpackHalf2x16(y.y).x);
#else
	return s_y[idx];
#endif
}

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
	ivec2 op = ivec2(gl_GlobalInvocationID.xy);
	ivec2 target_i = ivec2(params.target_size);
	ivec2 size = ivec2(params.render_size);
	ivec2 max_src = size - 1;
	ivec2 wg_base = ivec2(gl_WorkGroupID.xy) * 16;
	ivec2 wg_end = min(wg_base + 15, target_i - 1);
	ivec2 first = ivec2(floor((vec2(wg_base) + 0.5) * params.inv_target_size * params.render_size - params.jitter));
	ivec2 last = ivec2(floor((vec2(wg_end) + 0.5) * params.inv_target_size * params.render_size - params.jitter));
	// Depth gathers start one texel before the clamped center, even at the far edge.
	ivec2 c_min = max(min(first, max_src) - 1, ivec2(0));
	ivec2 c_max = clamp(last + 1, ivec2(0), max_src);
	ivec2 span = min(c_max - c_min + 1, ivec2(19));
	uint total = uint(span.x * span.y);
	for (uint idx = gl_LocalInvocationIndex; idx < total; idx += 256u) {
		int ly = int(idx / uint(span.x));
		int lx = int(idx - uint(ly * span.x));
		ivec2 tap = min(c_min + ivec2(lx, ly), max_src);
		vec3 rgb_raw = texelFetch(color, tap, 0).rgb;
		float d_raw = texelFetch(depth, tap, 0).r;
#ifdef FUSE_DOF_COMPOSITE
		// Match the diaphragm composite and its source-over blend onto RGBA16F.
		float coc = texelFetch(dof_coc, tap, 0).r;
		vec2 half_pos = clamp((vec2(tap) + 0.5) * 0.5, vec2(0.5), vec2(dof_pc.eff_half) - 0.5);
		vec2 dof_uv = half_pos * dof_pc.inv_bg_size;
		vec4 bg = textureLod(dof_background, dof_uv, 0.0);
		vec4 fg = textureLod(dof_foreground, dof_uv, 0.0);
		bool has_bg = bg.a >= 1e-5;
		vec4 layer = has_bg ? bg : fg;
		vec3 behind = layer.rgb / max(layer.a, 1e-5);
		float defocus = smoothstep(0.5, 2.0, abs(coc));
		float behind_w = has_bg || (coc < 0.0 && fg.a >= 1e-5) ? defocus : 0.0;
		float fg_a = clamp(fg.a, 0.0, 1.0);
		vec4 comp = vec4(fg.rgb, fg_a) + (1.0 - fg_a) * vec4(behind, 1.0) * behind_w;
		rgb_raw = comp.rgb + rgb_raw * (1.0 - comp.a);
#ifndef EXPLICIT_FP16
		// Emulate the attachment conversion when hvec3 is an alias for vec3.
		rgb_raw = vec3(unpackHalf2x16(packHalf2x16(rgb_raw.xy)), unpackHalf2x16(packHalf2x16(vec2(rgb_raw.z, 0.0))).x);
#endif
#endif
		hvec3 y = to_perceptual_h(ycocg_h(finite_hdr_h(hvec3(rgb_raw))));
#ifdef EXPLICIT_FP16
		s_y[idx] = uvec2(packHalf2x16(vec2(y.x, y.y)), packHalf2x16(vec2(y.z, 0.0)));
#else
		s_y[idx] = y;
#endif
		s_depth[idx] = d_raw;
	}
	barrier();
	if (any(greaterThanEqual(op, target_i))) {
		return;
	}

	vec2 uv = (vec2(op) + 0.5) * params.inv_target_size;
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

	ivec3 lx = clamp(cx - c_min.x, ivec3(0), ivec3(span.x - 1));
	ivec3 ly = clamp(cy - c_min.y, ivec3(0), ivec3(span.y - 1));
	ivec3 row = ly * span.x;
	int left = max(lx.y - 1, 0);
	int top = max(ly.y - 1, 0) * span.x;
	vec3 d_top = vec3(s_depth[top + left], s_depth[top + lx.y], s_depth[top + lx.z]);
	vec3 d_mid = vec3(s_depth[row.y + left], s_depth[row.y + lx.y], s_depth[row.y + lx.z]);
	vec3 d_bot = vec3(s_depth[row.z + left], s_depth[row.z + lx.y], s_depth[row.z + lx.z]);
	float center_z_raw = finite_value(d_mid.y);
	float closest_z = center_z_raw;
	ivec2 closest = c_ip;
	// Preserve the raster reduction order. Center wins ties, then the first maximum in row-major order.
	float z_max = max(max(max(d_mid.x, d_mid.y), max(d_top.y, d_top.x)), max(max(d_top.z, d_mid.z), max(max(d_bot.x, d_bot.y), d_bot.z)));
	if (z_max > closest_z) {
		closest_z = z_max;
		if (d_top.x == z_max) {
			closest = ivec2(cx.x, cy.x);
		} else if (d_top.y == z_max) {
			closest = ivec2(cx.y, cy.x);
		} else if (d_top.z == z_max) {
			closest = ivec2(cx.z, cy.x);
		} else if (d_mid.x == z_max) {
			closest = ivec2(cx.x, cy.y);
		} else if (d_mid.z == z_max) {
			closest = ivec2(cx.z, cy.y);
		} else if (d_bot.x == z_max) {
			closest = ivec2(cx.x, cy.z);
		} else if (d_bot.y == z_max) {
			closest = ivec2(cx.y, cy.z);
		} else {
			closest = ivec2(cx.z, cy.z);
		}
	}

	// Keep the native and upscale FP16 accumulation orders distinct.
	hvec3 y_center = load_y_lds(row.y + lx.y);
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

#define TSR_CROSS_TAP(m_x, m_y, m_dx2, m_dy2, m_wxs, m_wys, m_wxw, m_wyw, m_in_box, m_out_lum) \
	{                                                                                          \
		hvec3 y = load_y_lds((m_y) + (m_x));                                                   \
		m_out_lum = y.x;                                                                       \
		half r2 = (m_dx2) + (m_dy2);                                                           \
		if (r2 <= half(1.1025)) {                                                              \
			half sharp = ((m_wxs) * (m_wys)) / (half(1.0) + half(1.5) * max(y.x, half(0.0)));  \
			sum += sharp * y;                                                                  \
			mass += sharp;                                                                     \
		}                                                                                      \
		if (m_in_box) {                                                                        \
			low = min(low, y);                                                                 \
			high = max(high, y);                                                               \
		}                                                                                      \
		if (r2 <= half(2.25)) {                                                                \
			half w = (m_wxw) * (m_wyw);                                                        \
			hvec3 delta = y - y_center;                                                        \
			weight += w;                                                                       \
			dy_sum += w * delta;                                                               \
			dy2_sum += w * (delta * delta);                                                    \
		}                                                                                      \
	}
#define TSR_CORNER_TAP(m_x, m_y, m_dx2, m_dy2, m_wxs, m_wys, m_wxw, m_wyw, m_in_box)              \
	{                                                                                             \
		half r2 = (m_dx2) + (m_dy2);                                                              \
		if ((m_in_box) || r2 <= half(2.25)) {                                                     \
			hvec3 y = load_y_lds((m_y) + (m_x));                                                  \
			if (r2 <= half(1.1025)) {                                                             \
				half sharp = ((m_wxs) * (m_wys)) / (half(1.0) + half(1.5) * max(y.x, half(0.0))); \
				sum += sharp * y;                                                                 \
				mass += sharp;                                                                    \
			}                                                                                     \
			if (m_in_box) {                                                                       \
				low = min(low, y);                                                                \
				high = max(high, y);                                                              \
			}                                                                                     \
			if (r2 <= half(2.25)) {                                                               \
				half w = (m_wxw) * (m_wyw);                                                       \
				hvec3 delta = y - y_center;                                                       \
				weight += w;                                                                      \
				dy_sum += w * delta;                                                              \
				dy2_sum += w * (delta * delta);                                                   \
			}                                                                                     \
		}                                                                                         \
	}
	if (opt_native_1x) {
		TSR_CORNER_TAP(lx.x, row.x, dx2.x, dy2.x, wx_s.x, wy_s.x, wx_w.x, wy_w.x, by0 && bx0)
		TSR_CROSS_TAP(lx.y, row.x, dx2.y, dy2.x, wx_s.y, wy_s.x, wx_w.y, wy_w.x, by0 && bx1, lum_u)
		TSR_CORNER_TAP(lx.z, row.x, dx2.z, dy2.x, wx_s.z, wy_s.x, wx_w.z, wy_w.x, by0 && bx2)
		TSR_CROSS_TAP(lx.x, row.y, dx2.x, dy2.y, wx_s.x, wy_s.y, wx_w.x, wy_w.y, by1 && bx0, lum_l)
		TSR_CROSS_TAP(lx.z, row.y, dx2.z, dy2.y, wx_s.z, wy_s.y, wx_w.z, wy_w.y, by1 && bx2, lum_r)
		TSR_CORNER_TAP(lx.x, row.z, dx2.x, dy2.z, wx_s.x, wy_s.z, wx_w.x, wy_w.z, by2 && bx0)
		TSR_CROSS_TAP(lx.y, row.z, dx2.y, dy2.z, wx_s.y, wy_s.z, wx_w.y, wy_w.z, by2 && bx1, lum_d)
		TSR_CORNER_TAP(lx.z, row.z, dx2.z, dy2.z, wx_s.z, wy_s.z, wx_w.z, wy_w.z, by2 && bx2)
	} else {
		TSR_CROSS_TAP(lx.y, row.x, dx2.y, dy2.x, wx_s.y, wy_s.x, wx_w.y, wy_w.x, by0 && bx1, lum_u)
		TSR_CROSS_TAP(lx.x, row.y, dx2.x, dy2.y, wx_s.x, wy_s.y, wx_w.x, wy_w.y, by1 && bx0, lum_l)
		TSR_CROSS_TAP(lx.z, row.y, dx2.z, dy2.y, wx_s.z, wy_s.y, wx_w.z, wy_w.y, by1 && bx2, lum_r)
		TSR_CROSS_TAP(lx.y, row.z, dx2.y, dy2.z, wx_s.y, wy_s.z, wx_w.y, wy_w.z, by2 && bx1, lum_d)
		TSR_CORNER_TAP(lx.x, row.x, dx2.x, dy2.x, wx_s.x, wy_s.x, wx_w.x, wy_w.x, by0 && bx0)
		TSR_CORNER_TAP(lx.z, row.x, dx2.z, dy2.x, wx_s.z, wy_s.x, wx_w.z, wy_w.x, by0 && bx2)
		TSR_CORNER_TAP(lx.x, row.z, dx2.x, dy2.z, wx_s.x, wy_s.z, wx_w.x, wy_w.z, by2 && bx0)
		TSR_CORNER_TAP(lx.z, row.z, dx2.z, dy2.z, wx_s.z, wy_s.z, wx_w.z, wy_w.z, by2 && bx2)
	}
#undef TSR_CROSS_TAP
#undef TSR_CORNER_TAP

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
	imageStore(dst_history_depth, op, vec4(g_linear_z, 0.0, 0.0, 0.0));
#ifndef TSR_ZERO_MOTION
	imageStore(dst_history_motion, op, uvec4(packHalf2x16(g_motion), 0u, 0u, 0u));
#endif

	highp vec2 old_uv = uv + g_motion;
	half coverage = half(0.0);
	half shading_change = half(0.0);
	if (!opt_empty_reactive) {
		// The effective image may only occupy the top-left of the reactive mask.
		vec2 reactive_uv = clamp(q, vec2(0.5), params.render_size - 0.5) * params.inv_internal_size;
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
		ivec2 old_ip = op;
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
				int idx = row[j] + lx[i];
				float raw_d = finite_value(s_depth[idx]);
				float dz = abs(linear_depth_from_raw(raw_d, gtap, size) - center_z) / max(center_z, 0.05);
				if (dz <= 0.05) {
					vec2 td = vec2(gtap) + 0.5 - q;
					half w = half(exp2((-2.0 * 1.44269504089) * dot(td, td)));
					hvec3 ty = load_y_lds(idx);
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

	imageStore(dst_resolved, op, accumulate_history_h(old_uv, current, mu, gamma * sigma, confidence, alpha_min, proximity));
}
