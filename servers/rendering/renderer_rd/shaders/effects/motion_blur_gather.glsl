#[compute]
#version 450
#VERSION_DEFINES
#include "../half_inc.glsl"

layout(local_size_x = 8, local_size_y = 8) in;
layout(push_constant, std430) uniform Gather {
	uint frame;
	uint flags; // bit0: curved, bit1: force_opaque_alpha, bit2: sep_trans_ortho, bit3: sep_trans_upscaled
	float inv_shutter_scale;
	float near_z;
	float far_z;
	float sep_internal_w, sep_internal_h, pad2;
} params;
layout(set = 0, binding = 0) uniform sampler2D color;
layout(set = 0, binding = 1) uniform sampler2D velocity_flat;
layout(set = 0, binding = 2) uniform sampler2D neighbor_max;
layout(set = 0, binding = 3, DST_FORMAT) uniform writeonly image2D dst;
layout(set = 0, binding = 4) uniform sampler2D prev_velocity_flat;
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

vec3 composite_sep_trans(ivec2 p, ivec2 size, vec3 base_rgb) {
	ivec2 isize = (params.sep_internal_w > 0.0 && params.sep_internal_h > 0.0) ? ivec2(params.sep_internal_w, params.sep_internal_h) : textureSize(sep_trans_color, 0);
	vec3 trans_premul = vec3(0.0);
	float trans_mod = 1.0;
	if ((params.flags & 8u) == 0u) {
		ivec2 ip = clamp(p, ivec2(0), isize - 1);
		trans_premul = texelFetch(sep_trans_color, ip, 0).rgb;
		trans_mod = clamp(texelFetch(sep_trans_modulate, ip, 0).r, 0.0, 1.0);
	} else {
		vec2 uv = (vec2(p) + 0.5) / vec2(size);
		vec2 fpos = uv * vec2(isize) - 0.5;
		ivec2 p0 = ivec2(floor(fpos));
		vec2 f = fract(fpos);
		ivec2 center_ip = clamp(ivec2(floor(uv * vec2(isize))), ivec2(0), isize - 1);
		float z_center = linearize_sep_depth(texelFetch(sep_trans_depth, center_ip, 0).r);
		float z_tol = max(0.05 * z_center, 0.02);

		ivec2 t00 = clamp(p0, ivec2(0), isize - 1);
		ivec2 t10 = clamp(p0 + ivec2(1, 0), ivec2(0), isize - 1);
		ivec2 t01 = clamp(p0 + ivec2(0, 1), ivec2(0), isize - 1);
		ivec2 t11 = clamp(p0 + ivec2(1, 1), ivec2(0), isize - 1);

		float w00 = max((1.0 - f.x) * (1.0 - f.y) * exp(-abs(linearize_sep_depth(texelFetch(sep_trans_depth, t00, 0).r) - z_center) / z_tol), 1e-5);
		float w10 = max(f.x * (1.0 - f.y) * exp(-abs(linearize_sep_depth(texelFetch(sep_trans_depth, t10, 0).r) - z_center) / z_tol), 1e-5);
		float w01 = max((1.0 - f.x) * f.y * exp(-abs(linearize_sep_depth(texelFetch(sep_trans_depth, t01, 0).r) - z_center) / z_tol), 1e-5);
		float w11 = max(f.x * f.y * exp(-abs(linearize_sep_depth(texelFetch(sep_trans_depth, t11, 0).r) - z_center) / z_tol), 1e-5);

		float w_sum = w00 + w10 + w01 + w11;
		vec3 acc_rgb = texelFetch(sep_trans_color, t00, 0).rgb * w00 +
				texelFetch(sep_trans_color, t10, 0).rgb * w10 +
				texelFetch(sep_trans_color, t01, 0).rgb * w01 +
				texelFetch(sep_trans_color, t11, 0).rgb * w11;
		float acc_mod = clamp(texelFetch(sep_trans_modulate, t00, 0).r, 0.0, 1.0) * w00 +
				clamp(texelFetch(sep_trans_modulate, t10, 0).r, 0.0, 1.0) * w10 +
				clamp(texelFetch(sep_trans_modulate, t01, 0).r, 0.0, 1.0) * w01 +
				clamp(texelFetch(sep_trans_modulate, t11, 0).r, 0.0, 1.0) * w11;
		trans_premul = acc_rgb / w_sum;
		trans_mod = clamp(acc_mod / w_sum, 0.0, 1.0);
	}
	return clamp(base_rgb * trans_mod + trans_premul, vec3(0.0), vec3(65000.0));
}
#endif

ivec2 to_flat(ivec2 tp, vec2 flat_scale, ivec2 flat_max) {
	return clamp(ivec2((vec2(tp) + 0.5) * flat_scale), ivec2(0), flat_max);
}

vec4 finite_hdr(vec4 c) {
	return vec4(clamp(mix(c.rgb, vec3(0.0), isnan(c.rgb)), vec3(0.0), vec3(65504.0)), c.a);
}

float ign(vec2 pixel, uint frame) {
	pixel += 5.588238 * float(frame & 63u);
	return fract(52.9829189 * fract(dot(pixel, vec2(0.06711056, 0.00583715))));
}

float cylinder(float speed, float d) {
	// smoothstep has undefined results for equal edges.
	return speed > 0.0 ? 1.0 - smoothstep(0.95 * speed, 1.05 * speed, d) : 0.0;
}

float weight(vec2 x, vec2 y, float d, float inv_extent) {
	float fg = clamp(1.0 - (y.x - x.x) * inv_extent, 0.0, 1.0);
	float bg = clamp(1.0 - (x.x - y.x) * inv_extent, 0.0, 1.0);
	float cone_y = max(1.0 - d / max(y.y, 0.5), 0.0);
	float cone_x = max(1.0 - d / max(x.y, 0.5), 0.0);
	return fg * cone_y + bg * cone_x + 2.0 * cylinder(x.y, d) * cylinder(y.y, d);
}

void main() {
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	ivec2 size = textureSize(color, 0);
	if (any(greaterThanEqual(p, size))) {
		return;
	}
	vec4 center = finite_hdr(texelFetch(color, p, 0));
	if ((params.flags & 2u) != 0u) {
		center.a = 1.0;
	}
	ivec2 flat_size = textureSize(velocity_flat, 0);
	ivec2 flat_max = flat_size - 1;
	vec2 flat_scale = vec2(flat_size) / vec2(size);
	ivec2 p_flat = to_flat(p, flat_scale, flat_max);
	vec4 nb = texelFetch(neighbor_max, p_flat / 16, 0);
	if (nb.w < 0.5) {
		vec3 out_rgb = center.rgb;
#ifdef FUSE_SEP_TRANS
		out_rgb = composite_sep_trans(p, size, out_rgb);
#endif
		imageStore(dst, p, vec4(out_rgb, center.a));
		return;
	}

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
			vec4 vp = texelFetch(prev_velocity_flat, to_flat(p_prev, flat_scale, flat_max), 0);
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

	float total = 1.0 / max(v.w, 0.5);
	hvec3 sum = hvec3(center.rgb) * half(total);
	for (int k = 1; k <= 9; ++k) {
		float t = (float(k) + 0.75 * jitter) / 9.5;
		vec2 delta0;
		vec2 delta1;
		float d0;
		float d1;
		if (use_curve_c) {
			float scale_k = ((k & 1) == 0 && v.w > 1.0) ? clamp(nb.w / max(length(v0_c), 0.5), 1.0, 1.35) : 1.0;
			float s = t * scale_k;
			vec2 lin = v0_c * s;
			vec2 quad = 0.5 * acc_c * (s * s);
			delta0 = lin + quad;
			delta1 = -lin + quad;
			d0 = length(delta0);
			d1 = length(delta1);
		} else {
			float d = t * nb.w;
			delta0 = ((k & 1) != 0 ? dir_c : dir_n) * d;
			delta1 = -delta0;
			d0 = d;
			d1 = d;
		}
		ivec2 p0 = clamp(p + ivec2(round(delta0)), ivec2(0), size - 1);
		ivec2 p1 = clamp(p + ivec2(round(delta1)), ivec2(0), size - 1);
		// Match each radiance tap to its own depth and speed, without filtering across edges.
		vec2 y0 = texelFetch(velocity_flat, to_flat(p0, flat_scale, flat_max), 0).zw;
		vec2 y1 = texelFetch(velocity_flat, to_flat(p1, flat_scale, flat_max), 0).zw;
		float w0 = weight(v.zw, y0, d0, inv_extent);
		float w1 = weight(v.zw, y1, d1, inv_extent);
		// Use subpixel bilinear color on continuous-depth moving surfaces; keep crisp texelFetch across depth discontinuities.
		bool cont0 = abs(y0.x - v.z) < 0.08 * v.z;
		bool cont1 = abs(y1.x - v.z) < 0.08 * v.z;
		hvec3 c0 = hvec3(finite_hdr(cont0 ? textureLod(color, clamp(uv_center + delta0 * inv_size, inv_size * 0.5, 1.0 - inv_size * 0.5), 0.0) : texelFetch(color, p0, 0)).rgb);
		hvec3 c1 = hvec3(finite_hdr(cont1 ? textureLod(color, clamp(uv_center + delta1 * inv_size, inv_size * 0.5, 1.0 - inv_size * 0.5), 0.0) : texelFetch(color, p1, 0)).rgb);
		// Mirror the opposite unoccluded sample when a static foreground occludes one side.
		if (y0.x < v.z - 0.08 * v.z && y0.y < 0.5 && v.w > 1.0) {
			c0 = c1;
			w0 = max(w0, w1 * 0.5);
		} else if (y1.x < v.z - 0.08 * v.z && y1.y < 0.5 && v.w > 1.0) {
			c1 = c0;
			w1 = max(w1, w0 * 0.5);
		}
		sum += c0 * half(w0) + c1 * half(w1);
		total += w0 + w1;
	}
	vec3 out_rgb = clamp(vec3(sum) / max(total, 1e-5), vec3(0.0), vec3(65504.0));
#ifdef FUSE_SEP_TRANS
	out_rgb = composite_sep_trans(p, size, out_rgb);
#endif
	imageStore(dst, p, vec4(out_rgb, center.a));
}
