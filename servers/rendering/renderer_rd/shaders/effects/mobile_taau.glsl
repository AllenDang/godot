#[compute]

#version 450

#VERSION_DEFINES

#include "motion_vector_inc.glsl"

// Cross-backend (Vulkan / Metal / D3D12) single-dispatch Temporal AA & Upscaler (TAAU).
// Reads color, depth, velocity, and history strictly via sampler2D so RB_TEX_COLOR and
// RB_TEX_VELOCITY never require STORAGE_BIT (preserving mobile AFBC/UBWC compression).

layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

layout(constant_id = 0) const bool sc_use_lds_tile = true;
layout(constant_id = 1) const bool sc_static_velocity = false;

layout(set = 0, binding = 0) uniform sampler2D u_color;
layout(set = 0, binding = 1) uniform sampler2D u_depth;
layout(set = 0, binding = 2) uniform sampler2D u_velocity;
layout(set = 0, binding = 3) uniform sampler2D u_history;

#if defined(OUTPUT_R11G11B10F)
layout(r11f_g11f_b10f, set = 0, binding = 4) uniform restrict writeonly image2D u_output;
#elif defined(OUTPUT_RGB10A2)
layout(rgb10_a2, set = 0, binding = 4) uniform restrict writeonly image2D u_output;
#else
layout(rgba16f, set = 0, binding = 4) uniform restrict writeonly image2D u_output;
#endif

layout(push_constant, std430) uniform Params {
	highp mat4 reprojection_matrix;
	highp vec2 internal_size;
	highp vec2 target_size;
	highp vec2 inv_internal_size;
	highp vec2 inv_target_size;
	highp vec2 jitter_pixels; // Jitter in internal texels (±0.5)
	float variance_gamma;
	float reset_history;
	float base_upscale_alpha;
	float pad0;
	float pad1;
	float pad2;
}
params;

vec3 rgb_to_ycocg(vec3 c) {
	return vec3(
			0.25 * c.r + 0.5 * c.g + 0.25 * c.b,
			0.5 * c.r - 0.5 * c.b,
			-0.25 * c.r + 0.5 * c.g - 0.25 * c.b);
}

vec3 ycocg_to_rgb(vec3 y) {
	float tmp = y.x - y.z;
	return max(vec3(tmp + y.y, y.x + y.z, tmp - y.y), vec3(0.0));
}

vec3 sanitize_hdr(vec3 c) {
	if (any(isnan(c)) || any(isinf(c))) {
		return vec3(0.0);
	}
	return clamp(c, vec3(0.0), vec3(65000.0));
}

vec3 hdr_tonemap_ycocg(vec3 rgb) {
	rgb = sanitize_hdr(rgb);
	float luma = dot(rgb, vec3(0.2126, 0.7152, 0.0722));
	return rgb_to_ycocg(rgb / (1.0 + luma));
}

vec3 hdr_tonemap_ycocg_fast(vec3 rgb) {
	rgb = clamp(rgb, vec3(0.0), vec3(65000.0));
	float luma = dot(rgb, vec3(0.2126, 0.7152, 0.0722));
	return rgb_to_ycocg(rgb / (1.0 + luma));
}

vec3 hdr_untonemap_ycocg(vec3 ycocg) {
	vec3 rgb = ycocg_to_rgb(ycocg);
	float luma = dot(rgb, vec3(0.2126, 0.7152, 0.0722));
	return rgb / max(1.0 - min(luma, 0.9995), 0.0005);
}

// 5-tap Jimenez Catmull-Rom bicubic filter (drops 4 corner taps, saving 44% history bandwidth).
vec3 sample_history_catmull_rom_5(highp vec2 uv) {
	highp vec2 sample_pos = uv * params.target_size;
	highp vec2 tc1 = floor(sample_pos - 0.5) + 0.5;
	highp vec2 f = sample_pos - tc1;
	if (abs(f.x) < 1e-4 && abs(f.y) < 1e-4) {
		return max(textureLod(u_history, uv, 0.0).rgb, vec3(0.0));
	}
	if (abs(f.y) < 1e-4) {
		highp float fx = f.x;
		highp float fx2 = fx * fx;
		highp float w0x = fx * (-0.5 * fx2 + fx - 0.5);
		highp float w2x = fx * (-1.5 * fx2 + 2.0 * fx + 0.5);
		highp float w3x = fx2 * (0.5 * fx - 0.5);
		highp float w12x = 1.0 + fx * (0.5 - 0.5 * fx);
		highp float tc0x = (tc1.x - 1.0) * params.inv_target_size.x;
		highp float tc3x = (tc1.x + 2.0) * params.inv_target_size.x;
		highp float tc12x = (tc1.x + w2x / max(w12x, 1e-5)) * params.inv_target_size.x;
		vec3 accum =
				textureLod(u_history, vec2(tc12x, uv.y), 0.0).rgb * w12x +
				textureLod(u_history, vec2(tc0x, uv.y), 0.0).rgb * w0x +
				textureLod(u_history, vec2(tc3x, uv.y), 0.0).rgb * w3x;
		return max(accum, vec3(0.0));
	}
	if (abs(f.x) < 1e-4) {
		highp float fy = f.y;
		highp float fy2 = fy * fy;
		highp float w0y = fy * (-0.5 * fy2 + fy - 0.5);
		highp float w2y = fy * (-1.5 * fy2 + 2.0 * fy + 0.5);
		highp float w3y = fy2 * (0.5 * fy - 0.5);
		highp float w12y = 1.0 + fy * (0.5 - 0.5 * fy);
		highp float tc0y = (tc1.y - 1.0) * params.inv_target_size.y;
		highp float tc3y = (tc1.y + 2.0) * params.inv_target_size.y;
		highp float tc12y = (tc1.y + w2y / max(w12y, 1e-5)) * params.inv_target_size.y;
		vec3 accum =
				textureLod(u_history, vec2(uv.x, tc12y), 0.0).rgb * w12y +
				textureLod(u_history, vec2(uv.x, tc0y), 0.0).rgb * w0y +
				textureLod(u_history, vec2(uv.x, tc3y), 0.0).rgb * w3y;
		return max(accum, vec3(0.0));
	}
	highp vec2 f2 = f * f;

	highp vec2 w0 = f * (-0.5 * f2 + f - 0.5);
	highp vec2 w2 = f * (-1.5 * f2 + 2.0 * f + 0.5);
	highp vec2 w3 = f2 * (0.5 * f - 0.5);
	highp vec2 w12 = 1.0 + f * (0.5 - 0.5 * f);

	highp vec2 tc0 = (tc1 - 1.0) * params.inv_target_size;
	highp vec2 tc3 = (tc1 + 2.0) * params.inv_target_size;
	highp vec2 tc12 = (tc1 + w2 / max(w12, vec2(1e-5))) * params.inv_target_size;

	float wc = w12.x * w12.y;
	float wl = w0.x * w12.y;
	float wr = w3.x * w12.y;
	float wt = w12.x * w0.y;
	float wb = w12.x * w3.y;
	float w_sum = w12.y + w12.x * (1.0 - w12.y);

	vec3 accum =
			textureLod(u_history, vec2(tc12.x, tc12.y), 0.0).rgb * wc +
			textureLod(u_history, vec2(tc0.x, tc12.y), 0.0).rgb * wl +
			textureLod(u_history, vec2(tc3.x, tc12.y), 0.0).rgb * wr +
			textureLod(u_history, vec2(tc12.x, tc0.y), 0.0).rgb * wt +
			textureLod(u_history, vec2(tc12.x, tc3.y), 0.0).rgb * wb;
	return max(accum / max(w_sum, 1e-5), vec3(0.0));
}

highp vec2 derive_folded_motion_vector(ivec2 closest_coord, float closest_depth) {
	highp vec4 prev_uv_h = params.reprojection_matrix * vec4(vec2(closest_coord), closest_depth, 1.0);
	highp vec2 closest_uv = (vec2(closest_coord) + 0.5) * params.inv_internal_size;
	return prev_uv_h.xy / prev_uv_h.w - closest_uv;
}

vec3 clip_ycocg_aabb(vec3 aabb_min, vec3 aabb_max, vec3 center, vec3 history, out float r_clip_ratio) {
	vec3 d = history - center;
	vec3 half_ext = max((aabb_max - aabb_min) * 0.5, vec3(1e-5));
	vec3 unit = abs(d / half_ext);
	float max_comp = max(unit.x, max(unit.y, unit.z));
	r_clip_ratio = max_comp;
	if (max_comp > 1.0) {
		return center + d / max_comp;
	}
	return history;
}

// Exact fixed-point reciprocals ceil(65536 / w) for w in [1..12], exact for all u in [0..143].
const uint kTaauRecip16[13] = uint[13](
		0u, 65536u, 32768u, 21846u, 16384u, 13108u, 10923u, 9363u, 8192u, 7282u, 6554u, 5958u, 5462u);

// Cooperative LDS tile cache for 8x8 workgroup's 3x3 internal neighborhood (2.25 KiB LDS, dense tile_w stride).
// xyz = HDR-tonemapped YCoCg color, w = raw Reversed-Z depth.
shared vec4 s_tile[144];

void main() {
	ivec2 dst_px = ivec2(gl_GlobalInvocationID.xy);
	ivec2 max_src = ivec2(params.internal_size) - ivec2(1);
	ivec2 tile_p0 = ivec2(0);
	uint tile_w = 0u;
	if (sc_use_lds_tile) {
		ivec2 wg_dst0 = ivec2(gl_WorkGroupID.xy) * 8;
		ivec2 wg_dst1 = min(wg_dst0 + ivec2(7), max(ivec2(params.target_size) - ivec2(1), ivec2(0)));
		tile_p0 = clamp(ivec2(floor((vec2(wg_dst0) + 0.5) * params.inv_target_size * params.internal_size)) - ivec2(1), ivec2(0), max_src);
		ivec2 tile_p1 = clamp(ivec2(floor((vec2(wg_dst1) + 0.5) * params.inv_target_size * params.internal_size)) + ivec2(1), ivec2(0), max_src);
		ivec2 tile_ext = tile_p1 - tile_p0 + ivec2(1);
		tile_w = uint(tile_ext.x);
		uint u_end = tile_w * uint(tile_ext.y);
		uint recip = kTaauRecip16[tile_w];
		for (uint u = gl_LocalInvocationIndex; u < u_end; u += 64u) {
			uint oy = (u * recip) >> 16u;
			uint ox = u - oy * tile_w;
			ivec2 tc = tile_p0 + ivec2(int(ox), int(oy));
			s_tile[u] = vec4(hdr_tonemap_ycocg(texelFetch(u_color, tc, 0).rgb), texelFetch(u_depth, tc, 0).r);
		}
		barrier();
	}

	if (dst_px.x >= int(params.target_size.x) || dst_px.y >= int(params.target_size.y)) {
		return;
	}

	highp vec2 dst_uv = (vec2(dst_px) + 0.5) * params.inv_target_size;
	highp vec2 src_pos = dst_uv * params.internal_size;
	ivec2 src_center = clamp(ivec2(floor(src_pos)), ivec2(0), max_src);

	// Separable Gaussian Blackman-Harris weights (6 exp2() instead of 9, exact even on clamped borders).
	int cx[3], cy[3];
	float wx[3], wy[3];
	float wsum_x = 0.0;
	float wsum_y = 0.0;
	for (int k = 0; k < 3; k++) {
		cx[k] = clamp(src_center.x + k - 1, 0, max_src.x);
		cy[k] = clamp(src_center.y + k - 1, 0, max_src.y);
		float ddx = (float(cx[k]) + 0.5) + params.jitter_pixels.x - src_pos.x;
		float ddy = (float(cy[k]) + 0.5) + params.jitter_pixels.y - src_pos.y;
		wx[k] = exp2((-2.29 * 1.44269504089) * ddx * ddx);
		wy[k] = exp2((-2.29 * 1.44269504089) * ddy * ddy);
		wsum_x += wx[k];
		wsum_y += wy[k];
	}

	// 1. Reversed-Z (near = 1.0, far = 0.0) 3x3 closest-depth dilation + YCoCg neighborhood moments & bounds.
	float closest_depth = -1.0;
	float center_depth = 0.0;
	ivec2 closest_coord = src_center;

	vec3 m1 = vec3(0.0);
	vec3 m2 = vec3(0.0);
	vec3 c_min = vec3(1e9);
	vec3 c_max = vec3(-1e9);
	vec3 cross_min = vec3(1e9);
	vec3 cross_max = vec3(-1e9);
	vec3 filtered_ycocg = vec3(0.0);
	float weight_sum = wsum_x * wsum_y;

	if (sc_use_lds_tile) {
		int tw_i = int(tile_w);
		for (int j = 0; j < 3; j++) {
			int coord_y = cy[j];
			int row_off = (coord_y - tile_p0.y) * tw_i - tile_p0.x;
			vec3 row_ycocg = vec3(0.0);
			for (int i = 0; i < 3; i++) {
				int coord_x = cx[i];
				vec4 t = s_tile[row_off + coord_x];
				float d = t.w;
				if (i == 1 && j == 1) {
					center_depth = d;
				}
				if (d > closest_depth) {
					closest_depth = d;
					closest_coord = ivec2(coord_x, coord_y);
				}

				vec3 c_ycocg = t.xyz;
				m1 += c_ycocg;
				m2 += c_ycocg * c_ycocg;
				c_min = min(c_min, c_ycocg);
				c_max = max(c_max, c_ycocg);
				if (i == 1 || j == 1) {
					cross_min = min(cross_min, c_ycocg);
					cross_max = max(cross_max, c_ycocg);
				}
				row_ycocg += c_ycocg * wx[i];
			}
			filtered_ycocg += row_ycocg * wy[j];
		}
	} else {
		for (int j = 0; j < 3; j++) {
			int coord_y = cy[j];
			vec3 row_ycocg = vec3(0.0);
			for (int i = 0; i < 3; i++) {
				ivec2 coord = ivec2(cx[i], coord_y);
				float d = texelFetch(u_depth, coord, 0).r;
				if (i == 1 && j == 1) {
					center_depth = d;
				}
				if (d > closest_depth) {
					closest_depth = d;
					closest_coord = coord;
				}

				vec3 c_ycocg = hdr_tonemap_ycocg(texelFetch(u_color, coord, 0).rgb);
				m1 += c_ycocg;
				m2 += c_ycocg * c_ycocg;
				c_min = min(c_min, c_ycocg);
				c_max = max(c_max, c_ycocg);
				if (i == 1 || j == 1) {
					cross_min = min(cross_min, c_ycocg);
					cross_max = max(cross_max, c_ycocg);
				}
				row_ycocg += c_ycocg * wx[i];
			}
			filtered_ycocg += row_ycocg * wy[j];
		}
	}

	filtered_ycocg /= max(weight_sum, 1e-5);

	// 2. Resolve exact motion vector (skip u_velocity fetch entirely when scene is static).
	highp vec2 velocity;
	if (sc_static_velocity) {
		velocity = derive_folded_motion_vector(closest_coord, closest_depth);
	} else {
		highp vec2 raw_vel = texelFetch(u_velocity, closest_coord, 0).xy;
		if (any(isnan(raw_vel)) || any(isinf(raw_vel))) {
			raw_vel = vec2(-1.0);
		}
		if (all(lessThanEqual(raw_vel, vec2(-1.0)))) {
			velocity = derive_folded_motion_vector(closest_coord, closest_depth);
		} else {
			velocity = raw_vel;
		}
	}

	highp vec2 prev_uv = dst_uv + velocity;
	bool offscreen = any(lessThan(prev_uv, vec2(0.0))) || any(greaterThan(prev_uv, vec2(1.0)));
	if (params.reset_history > 0.5 || offscreen) {
		vec3 out_rgb = hdr_untonemap_ycocg(filtered_ycocg);
		imageStore(u_output, dst_px, vec4(out_rgb, 1.0));
		return;
	}

	// 3. Variance AABB clipping intersected with motion-tightened rounded cross+box hull in YCoCg HDR space.
	vec3 mu = m1 * (1.0 / 9.0);
	vec3 sigma = sqrt(max(m2 * (1.0 / 9.0) - mu * mu, vec3(0.0)));
	float speed_px = length(velocity * params.target_size);
	float motion_t = smoothstep(0.5, 10.0, speed_px);
	float gamma = mix(params.variance_gamma, max(0.70, params.variance_gamma * 0.62), clamp(speed_px * 0.12, 0.0, 1.0));
	vec3 hull_min = mix(c_min, cross_min, 0.5 * motion_t);
	vec3 hull_max = mix(c_max, cross_max, 0.5 * motion_t);
	vec3 aabb_min = max(mu - sigma * gamma, hull_min);
	vec3 aabb_max = min(mu + sigma * gamma, hull_max);
	aabb_min = min(aabb_min, filtered_ycocg);
	aabb_max = max(aabb_max, filtered_ycocg);

	vec3 history_rgb = sample_history_catmull_rom_5(prev_uv);
	vec3 history_ycocg = hdr_tonemap_ycocg_fast(history_rgb);
	float clip_ratio = 0.0;
	vec3 clamped_history = clip_ycocg_aabb(aabb_min, aabb_max, clamp(filtered_ycocg, aabb_min, aabb_max), history_ycocg, clip_ratio);

	// 4. Upscale-, motion-, and disocclusion-aware convergence blend weight:
	//    - Static camera (speed_px < 0.35): preserves low base_alpha for jitter-free upscaling & zero foliage shimmer.
	//    - Camera drag / object motion: raises blend responsiveness with speed and rejects clipped/disoccluded history.
	float base_alpha = params.base_upscale_alpha * clamp(weight_sum * 0.85, 0.35, 1.25);
	float luma_diff = abs(filtered_ycocg.x - clamped_history.x) / max(max(filtered_ycocg.x, clamped_history.x), 0.15);
	float static_alpha = mix(base_alpha * 0.65, base_alpha * 1.6, clamp(luma_diff, 0.0, 1.0));

	float motion_gate = smoothstep(0.35, 2.5, speed_px);
	float motion_alpha = mix(static_alpha, max(static_alpha, 0.32), motion_t);
	float raw_luma_diff = abs(filtered_ycocg.x - history_ycocg.x) / max(max(filtered_ycocg.x, history_ycocg.x), 0.12);
	float clip_reject = smoothstep(1.02, 2.2, clip_ratio) * motion_gate;
	float luma_reject = smoothstep(0.18, 0.65, raw_luma_diff) * smoothstep(0.5, 3.0, speed_px);
	float depth_gap = closest_depth - center_depth;
	bool bg_near_fg_edge = (depth_gap > max(0.0025, closest_depth * 0.15));
	float edge_boost = bg_near_fg_edge ? (0.35 * motion_gate) : 0.0;
	float disocc_alpha = clamp(max(clip_reject, luma_reject * 0.85) * 0.85 + edge_boost, 0.0, 0.90);
	float alpha = clamp(max(motion_alpha, disocc_alpha), 0.03, 0.90);

	vec3 resolved_ycocg = mix(clamped_history, filtered_ycocg, alpha);
	vec3 resolved_rgb = hdr_untonemap_ycocg(resolved_ycocg);
	imageStore(u_output, dst_px, vec4(resolved_rgb, 1.0));
}
