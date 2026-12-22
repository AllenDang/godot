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
#include "../half_inc.glsl"

layout(push_constant, std430) uniform Gather {
	uint frame;
	uint flags; // bit0: curved, bit1: force_opaque_alpha, bit2: sep_trans_ortho, bit3: sep_trans_upscaled, bit4: sparse history
	float inv_shutter_scale;
	float near_z;
	float far_z;
	uint internal_size, color_size, flat_size;
	uint sep_begin, sep_end;
	vec2 flat_scale;
}
params;
layout(set = 0, binding = 0) uniform sampler2D color;
#ifndef RESOLVE_ONLY
layout(set = 0, binding = 1) uniform sampler2D velocity_flat;
layout(set = 0, binding = 2) uniform sampler2D neighbor_max;
layout(set = 0, binding = 3) uniform usampler2D prev_need_tile;
layout(set = 0, binding = 4) uniform sampler2D prev_velocity_flat;
#endif
layout(location = 0) out vec4 frag_color;

ivec2 unpack_coord(uint packed_coord) {
	return ivec2(packed_coord & 65535u, packed_coord >> 16u);
}

#ifdef FUSE_SEP_TRANS
layout(set = 0, binding = 5) uniform sampler2D sep_trans_color;
layout(set = 0, binding = 6) uniform sampler2D sep_trans_modulate;
layout(set = 0, binding = 7) uniform sampler2D sep_trans_depth;

float linearize_sep_depth(float z) {
	float n = params.near_z;
	float f = params.far_z;
	if ((params.flags & 4u) != 0u) {
		return mix(f, n, z);
	}
	return n * f / max(n + z * (f - n), 1e-6);
}

hvec3 composite_sep_trans(ivec2 p, ivec2 size, hvec3 base_rgb) {
	ivec2 isize = unpack_coord(params.internal_size);
	ivec4 rect = ivec4(unpack_coord(params.sep_begin), unpack_coord(params.sep_end));
	hvec3 trans_premul = hvec3(0.0);
	half trans_mod = half(1.0);
	if ((params.flags & 8u) == 0u) {
		ivec2 ip = clamp(p, ivec2(0), isize - 1);
		if (any(lessThan(ip, rect.xy)) || any(greaterThanEqual(ip, rect.zw))) {
			// Preserve the original composite clamp even for cleared HDR pixels.
			return clamp(base_rgb, hvec3(0.0), hvec3(65000.0));
		}
		trans_premul = hvec3(texelFetch(sep_trans_color, ip, 0).rgb);
		trans_mod = clamp(half(texelFetch(sep_trans_modulate, ip, 0).r), half(0.0), half(1.0));
	} else {
		vec2 uv = (vec2(p) + 0.5) / vec2(size);
		vec2 fpos = uv * vec2(isize) - 0.5;
		ivec2 p0 = ivec2(floor(fpos));
		ivec2 last = isize - 1;
		bool outside = any(greaterThanEqual(rect.xy, rect.zw)) ||
				any(lessThan(clamp(p0 + 1, ivec2(0), last), rect.xy)) ||
				any(greaterThanEqual(clamp(p0, ivec2(0), last), rect.zw));
		// Bit-exact 2-tap bilinear early-out on untouched pixels (modulate == 1.0 && premul == 0.0 across 2x2 footprint).
		if (p0.x >= 0 && p0.y >= 0 && p0.x < isize.x - 1 && p0.y < isize.y - 1) {
			if (outside) {
				return base_rgb;
			}
			vec2 mid_uv = (vec2(p0) + 1.0) / vec2(textureSize(sep_trans_modulate, 0));
			if (textureLod(sep_trans_modulate, mid_uv, 0.0).r >= 0.9999) {
				vec3 col_avg = textureLod(sep_trans_color, mid_uv, 0.0).rgb;
				if (max(col_avg.r, max(col_avg.g, col_avg.b)) <= 1e-6) {
					return base_rgb;
				}
			}
		}
		vec2 f = fract(fpos);
		ivec2 center_ip = clamp(ivec2(floor(uv * vec2(isize))), ivec2(0), isize - 1);
		float z_center = linearize_sep_depth(texelFetch(sep_trans_depth, center_ip, 0).r);
		float inv_z_tol = (-1.44269504089) / max(0.05 * z_center, 0.02);

		ivec2 t00 = clamp(p0, ivec2(0), isize - 1);
		ivec2 t10 = clamp(p0 + ivec2(1, 0), ivec2(0), isize - 1);
		ivec2 t01 = clamp(p0 + ivec2(0, 1), ivec2(0), isize - 1);
		ivec2 t11 = clamp(p0 + ivec2(1, 1), ivec2(0), isize - 1);

		half w00 = max(half((1.0 - f.x) * (1.0 - f.y) * exp2(abs(linearize_sep_depth(texelFetch(sep_trans_depth, t00, 0).r) - z_center) * inv_z_tol)), half(1e-4));
		half w10 = max(half(f.x * (1.0 - f.y) * exp2(abs(linearize_sep_depth(texelFetch(sep_trans_depth, t10, 0).r) - z_center) * inv_z_tol)), half(1e-4));
		half w01 = max(half((1.0 - f.x) * f.y * exp2(abs(linearize_sep_depth(texelFetch(sep_trans_depth, t01, 0).r) - z_center) * inv_z_tol)), half(1e-4));
		half w11 = max(half(f.x * f.y * exp2(abs(linearize_sep_depth(texelFetch(sep_trans_depth, t11, 0).r) - z_center) * inv_z_tol)), half(1e-4));

		half inv_w_sum = half(1.0) / (w00 + w10 + w01 + w11);
		if (outside) {
			// At clamped borders the original FP16 normalization can round below 1.
			half mod_clear = clamp((w00 + w10 + w01 + w11) * inv_w_sum, half(0.0), half(1.0));
			return clamp(base_rgb * mod_clear, hvec3(0.0), hvec3(65000.0));
		}
		hvec3 acc_rgb = hvec3(texelFetch(sep_trans_color, t00, 0).rgb) * w00 +
				hvec3(texelFetch(sep_trans_color, t10, 0).rgb) * w10 +
				hvec3(texelFetch(sep_trans_color, t01, 0).rgb) * w01 +
				hvec3(texelFetch(sep_trans_color, t11, 0).rgb) * w11;
		half acc_mod = clamp(half(texelFetch(sep_trans_modulate, t00, 0).r), half(0.0), half(1.0)) * w00 +
				clamp(half(texelFetch(sep_trans_modulate, t10, 0).r), half(0.0), half(1.0)) * w10 +
				clamp(half(texelFetch(sep_trans_modulate, t01, 0).r), half(0.0), half(1.0)) * w01 +
				clamp(half(texelFetch(sep_trans_modulate, t11, 0).r), half(0.0), half(1.0)) * w11;
		trans_premul = acc_rgb * inv_w_sum;
		trans_mod = clamp(acc_mod * inv_w_sum, half(0.0), half(1.0));
	}
	return clamp(base_rgb * trans_mod + trans_premul, hvec3(0.0), hvec3(65000.0));
}
#endif

ivec2 to_flat(ivec2 tp, vec2 flat_scale, ivec2 flat_max) {
	return clamp(ivec2((vec2(tp) + 0.5) * flat_scale), ivec2(0), flat_max);
}

hvec4 finite_hdr_h(hvec4 c) {
	return hvec4(clamp(mix(c.rgb, hvec3(0.0), isnan(c.rgb)), hvec3(0.0), hvec3(65504.0)), c.a);
}

float ign(vec2 pixel, uint frame) {
	pixel += 5.588238 * float(frame & 63u);
	return fract(52.9829189 * fract(dot(pixel, vec2(0.06711056, 0.00583715))));
}

half smoothstep_unit_h(half t) {
	t = clamp(t, half(0.0), half(1.0));
	return t * t * (half(3.0) - half(2.0) * t);
}

half weight_fast_h(float xz, half inv_xy, half cyl_x_lo, half inv_cyl_x, vec2 y, half d, float inv_extent) {
	half fg = clamp(half(1.0 - (y.x - xz) * inv_extent), half(0.0), half(1.0));
	half bg = clamp(half(1.0 - (xz - y.x) * inv_extent), half(0.0), half(1.0));
	half yy = half(y.y);
	half inv_yy = half(1.0) / max(yy, half(0.5));
	half cone_y = max(half(1.0) - d * inv_yy, half(0.0));
	half cone_x = max(half(1.0) - d * inv_xy, half(0.0));
	half cyl = half(0.0);
	if (inv_cyl_x > half(0.0) && yy > half(0.0)) {
		half cx = half(1.0) - smoothstep_unit_h((d - cyl_x_lo) * inv_cyl_x);
		if (cx > half(0.0)) {
			half inv_cy = yy >= half(0.5) ? (half(10.0) * inv_yy) : (half(10.0) / yy);
			half cy = half(1.0) - smoothstep_unit_h((d - half(0.95) * yy) * inv_cy);
			cyl = half(2.0) * cx * cy;
		}
	}
	return fg * cone_y + bg * cone_x + cyl;
}

void main() {
	ivec2 p = ivec2(gl_FragCoord.xy);
	ivec2 size = unpack_coord(params.color_size);
	p = min(p, size - 1);
	hvec4 center = finite_hdr_h(hvec4(texelFetch(color, p, 0)));
	if ((params.flags & 2u) != 0u) {
		center.a = half(1.0);
	}
#ifndef RESOLVE_ONLY
	ivec2 flat_size = unpack_coord(params.flat_size);
	ivec2 flat_max = flat_size - 1;
	vec2 flat_scale = params.flat_scale;
	ivec2 p_flat = to_flat(p, flat_scale, flat_max);
	vec4 nb = texelFetch(neighbor_max, p_flat / 16, 0);
	if (nb.w < 0.5)
#endif
	{
		hvec3 out_rgb = center.rgb;
#ifdef FUSE_SEP_TRANS
		out_rgb = composite_sep_trans(p, size, out_rgb);
#endif
		frag_color = vec4(vec3(out_rgb), float(center.a));
		return;
	}

#ifndef RESOLVE_ONLY
	vec4 v = texelFetch(velocity_flat, p_flat, 0);
	vec2 dir_n = nb.xy / max(nb.w, 1e-5);
	vec2 dir_c = v.w > 0.5 ? v.xy / v.w : dir_n;
	float jitter = ign(vec2(p) + 0.5, params.frame) - 0.5;
	float inv_extent = 1.0 / max(0.08 * v.z, 0.05);
	vec2 inv_size = 1.0 / vec2(size);
	vec2 uv_center = (vec2(p) + 0.5) * inv_size;

	vec2 acc_c = vec2(0.0);
	vec2 v0_c = v.xy;
	bool use_curve_c = false;
	if ((params.flags & 1u) != 0u && params.inv_shutter_scale > 0.0) {
		vec4 v_seed = v;
		ivec2 p_seed = p;
		if (v_seed.w <= 1.0 && nb.w > 1.0) {
			ivec2 p_fwd = clamp(p + ivec2(round(nb.xy * 0.5)), ivec2(0), size - 1);
			ivec2 p_bwd = clamp(p - ivec2(round(nb.xy * 0.5)), ivec2(0), size - 1);
			vec4 vf = texelFetch(velocity_flat, to_flat(p_fwd, flat_scale, flat_max), 0);
			vec4 vb = texelFetch(velocity_flat, to_flat(p_bwd, flat_scale, flat_max), 0);
			if (vf.w >= vb.w && vf.w > 1.0) {
				v_seed = vf;
				p_seed = p_fwd;
			} else if (vb.w > 1.0) {
				v_seed = vb;
				p_seed = p_bwd;
			}
		}
		if (v_seed.w > 1.0) {
			ivec2 p_prev = clamp(p_seed + ivec2(round(v_seed.xy * params.inv_shutter_scale)), ivec2(0), size - 1);
			ivec2 prev_flat = to_flat(p_prev, flat_scale, flat_max);
			// Skipped tiles had zero speed. Their depth is irrelevant to the confidence test.
			vec4 vp = vec4(0.0);
			if ((params.flags & 16u) == 0u || texelFetch(prev_need_tile, prev_flat / 16, 0).r != 0u) {
				vp = texelFetch(prev_velocity_flat, prev_flat, 0);
			}
			if (vp.w > 0.5) {
				float z_diff = abs(vp.z - v_seed.z) / max(v_seed.z, 0.5);
				float speed_ratio = min(v_seed.w, vp.w) / max(v_seed.w, vp.w);
				float conf = (1.0 - smoothstep(0.08, 0.25, z_diff)) * smoothstep(0.35, 0.65, speed_ratio);
				vec2 a_raw = (vp.xy - v_seed.xy) * conf;
				float a_len = length(a_raw);
				float a_max = 0.85 * v_seed.w;
				if (a_len > a_max && a_len > 1e-5) {
					a_raw *= a_max / a_len;
				}
				if (length(a_raw) > 0.15) {
					acc_c = a_raw;
					v0_c = v_seed.xy - 0.5 * acc_c;
					use_curve_c = true;
				}
			}
		}
	}

	half inv_vw = half(1.0 / max(v.w, 0.5));
	half cyl_x_lo = half(0.95 * v.w);
	half inv_cyl_x = v.w > 0.0 ? half(10.0 / v.w) : half(0.0);
	half total = inv_vw;
	hvec3 sum = center.rgb * total;
	float z_tol = 0.08 * v.z;
	float z_lo = v.z - z_tol;
	bool can_mirror = v.w > 1.0;
	vec2 uv_min = inv_size * 0.5;
	vec2 uv_max = 1.0 - uv_min;
	ivec2 max_p = size - 1;

	if (!use_curve_c) {
		// Straight-line fast path: 2-pair (4-wide) batched velocity_flat & branchless color fetches
		// saturate Mali Valhall's 4-wide texture pipeline and eliminate per-tap curve/sqrt/branch overhead.
		float t_step = 1.0 / 9.5;
		vec2 dir_odd = dir_c * nb.w;
		vec2 dir_even = dir_n * nb.w;
		float d_scale = nb.w;
		for (int k = 1; k <= 7; k += 2) {
			float ta = (float(k) + 0.75 * jitter) * t_step;
			float tb = (float(k + 1) + 0.75 * jitter) * t_step;
			vec2 da = dir_odd * ta;
			vec2 db = dir_even * tb;
			half d_a = half(ta * d_scale);
			half d_b = half(tb * d_scale);
			ivec2 p0a = clamp(p + ivec2(round(da)), ivec2(0), max_p);
			ivec2 p1a = clamp(p + ivec2(round(-da)), ivec2(0), max_p);
			ivec2 p0b = clamp(p + ivec2(round(db)), ivec2(0), max_p);
			ivec2 p1b = clamp(p + ivec2(round(-db)), ivec2(0), max_p);
			vec2 y0a = texelFetch(velocity_flat, to_flat(p0a, flat_scale, flat_max), 0).zw;
			vec2 y1a = texelFetch(velocity_flat, to_flat(p1a, flat_scale, flat_max), 0).zw;
			vec2 y0b = texelFetch(velocity_flat, to_flat(p0b, flat_scale, flat_max), 0).zw;
			vec2 y1b = texelFetch(velocity_flat, to_flat(p1b, flat_scale, flat_max), 0).zw;

			vec2 uv0a = abs(y0a.x - v.z) < z_tol ? clamp(uv_center + da * inv_size, uv_min, uv_max) : (vec2(p0a) + 0.5) * inv_size;
			vec2 uv1a = abs(y1a.x - v.z) < z_tol ? clamp(uv_center - da * inv_size, uv_min, uv_max) : (vec2(p1a) + 0.5) * inv_size;
			vec2 uv0b = abs(y0b.x - v.z) < z_tol ? clamp(uv_center + db * inv_size, uv_min, uv_max) : (vec2(p0b) + 0.5) * inv_size;
			vec2 uv1b = abs(y1b.x - v.z) < z_tol ? clamp(uv_center - db * inv_size, uv_min, uv_max) : (vec2(p1b) + 0.5) * inv_size;

			hvec3 c0a = finite_hdr_h(hvec4(textureLod(color, uv0a, 0.0))).rgb;
			hvec3 c1a = finite_hdr_h(hvec4(textureLod(color, uv1a, 0.0))).rgb;
			hvec3 c0b = finite_hdr_h(hvec4(textureLod(color, uv0b, 0.0))).rgb;
			hvec3 c1b = finite_hdr_h(hvec4(textureLod(color, uv1b, 0.0))).rgb;

			half w0a = weight_fast_h(v.z, inv_vw, cyl_x_lo, inv_cyl_x, y0a, d_a, inv_extent);
			half w1a = weight_fast_h(v.z, inv_vw, cyl_x_lo, inv_cyl_x, y1a, d_a, inv_extent);
			half w0b = weight_fast_h(v.z, inv_vw, cyl_x_lo, inv_cyl_x, y0b, d_b, inv_extent);
			half w1b = weight_fast_h(v.z, inv_vw, cyl_x_lo, inv_cyl_x, y1b, d_b, inv_extent);

			if (can_mirror) {
				if (y0a.x < z_lo && y0a.y < 0.5) {
					c0a = c1a;
					w0a = max(w0a, w1a * half(0.5));
				} else if (y1a.x < z_lo && y1a.y < 0.5) {
					c1a = c0a;
					w1a = max(w1a, w0a * half(0.5));
				}
				if (y0b.x < z_lo && y0b.y < 0.5) {
					c0b = c1b;
					w0b = max(w0b, w1b * half(0.5));
				} else if (y1b.x < z_lo && y1b.y < 0.5) {
					c1b = c0b;
					w1b = max(w1b, w0b * half(0.5));
				}
			}
			sum += (c0a * w0a + c1a * w1a) + (c0b * w0b + c1b * w1b);
			total += (w0a + w1a) + (w0b + w1b);
		}
		// Final odd pair k = 9.
		{
			float t9 = (9.0 + 0.75 * jitter) * t_step;
			vec2 d9 = dir_odd * t9;
			half dh9 = half(t9 * d_scale);
			ivec2 p0 = clamp(p + ivec2(round(d9)), ivec2(0), max_p);
			ivec2 p1 = clamp(p + ivec2(round(-d9)), ivec2(0), max_p);
			vec2 y0 = texelFetch(velocity_flat, to_flat(p0, flat_scale, flat_max), 0).zw;
			vec2 y1 = texelFetch(velocity_flat, to_flat(p1, flat_scale, flat_max), 0).zw;
			vec2 uv0 = abs(y0.x - v.z) < z_tol ? clamp(uv_center + d9 * inv_size, uv_min, uv_max) : (vec2(p0) + 0.5) * inv_size;
			vec2 uv1 = abs(y1.x - v.z) < z_tol ? clamp(uv_center - d9 * inv_size, uv_min, uv_max) : (vec2(p1) + 0.5) * inv_size;
			hvec3 c0 = finite_hdr_h(hvec4(textureLod(color, uv0, 0.0))).rgb;
			hvec3 c1 = finite_hdr_h(hvec4(textureLod(color, uv1, 0.0))).rgb;
			half w0 = weight_fast_h(v.z, inv_vw, cyl_x_lo, inv_cyl_x, y0, dh9, inv_extent);
			half w1 = weight_fast_h(v.z, inv_vw, cyl_x_lo, inv_cyl_x, y1, dh9, inv_extent);
			if (can_mirror) {
				if (y0.x < z_lo && y0.y < 0.5) {
					c0 = c1;
					w0 = max(w0, w1 * half(0.5));
				} else if (y1.x < z_lo && y1.y < 0.5) {
					c1 = c0;
					w1 = max(w1, w0 * half(0.5));
				}
			}
			sum += c0 * w0 + c1 * w1;
			total += w0 + w1;
		}
	} else {
		float even_scale = can_mirror ? clamp(nb.w / max(length(v0_c), 0.5), 1.0, 1.35) : 1.0;
		for (int k = 1; k <= 9; ++k) {
			float t = (float(k) + 0.75 * jitter) / 9.5;
			float s = ((k & 1) == 0) ? (t * even_scale) : t;
			vec2 lin = v0_c * s;
			vec2 quad = 0.5 * acc_c * (s * s);
			vec2 delta0 = lin + quad;
			vec2 delta1 = -lin + quad;
			float d0 = length(delta0);
			float d1 = length(delta1);
			ivec2 p0 = clamp(p + ivec2(round(delta0)), ivec2(0), max_p);
			ivec2 p1 = clamp(p + ivec2(round(delta1)), ivec2(0), max_p);
			vec2 y0 = texelFetch(velocity_flat, to_flat(p0, flat_scale, flat_max), 0).zw;
			vec2 y1 = texelFetch(velocity_flat, to_flat(p1, flat_scale, flat_max), 0).zw;
			half w0 = weight_fast_h(v.z, inv_vw, cyl_x_lo, inv_cyl_x, y0, half(d0), inv_extent);
			half w1 = weight_fast_h(v.z, inv_vw, cyl_x_lo, inv_cyl_x, y1, half(d1), inv_extent);
			vec2 uv0 = abs(y0.x - v.z) < z_tol ? clamp(uv_center + delta0 * inv_size, uv_min, uv_max) : (vec2(p0) + 0.5) * inv_size;
			vec2 uv1 = abs(y1.x - v.z) < z_tol ? clamp(uv_center + delta1 * inv_size, uv_min, uv_max) : (vec2(p1) + 0.5) * inv_size;
			hvec3 c0 = finite_hdr_h(hvec4(textureLod(color, uv0, 0.0))).rgb;
			hvec3 c1 = finite_hdr_h(hvec4(textureLod(color, uv1, 0.0))).rgb;
			if (can_mirror) {
				if (y0.x < z_lo && y0.y < 0.5) {
					c0 = c1;
					w0 = max(w0, w1 * half(0.5));
				} else if (y1.x < z_lo && y1.y < 0.5) {
					c1 = c0;
					w1 = max(w1, w0 * half(0.5));
				}
			}
			sum += c0 * w0 + c1 * w1;
			total += w0 + w1;
		}
	}
	hvec3 out_rgb = clamp(sum / max(total, half(1e-4)), hvec3(0.0), hvec3(65504.0));
#ifdef FUSE_SEP_TRANS
	out_rgb = composite_sep_trans(p, size, out_rgb);
#endif
	frag_color = vec4(vec3(out_rgb), float(center.a));
#endif
}
