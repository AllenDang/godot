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
#else
layout(location = 0) out vec4 out_gi;
layout(location = 1) out vec4 out_bent;
layout(set = 0, binding = 1) uniform sampler2D prev_color_mip_tex;
#endif
#ifndef USE_DEPTH_GUIDE
layout(set = 0, binding = 2) uniform sampler2D linear_depth;
#endif

#ifdef USE_DEPTH_GUIDE
layout(set = 0, binding = 5) uniform usampler2D surface_guide;
#endif

// IDs are the bit positions in RealtimeHybridGI's probe_spec.
layout(constant_id = 0) const bool opt_specialized = false;
layout(constant_id = 1) const bool opt_three_slices = false;
layout(constant_id = 2) const bool opt_four_steps = false;
layout(constant_id = 3) const bool opt_six_steps = false;
layout(constant_id = 4) const bool opt_is_ortho = false;
#ifndef AO_ONLY
layout(constant_id = 5) const bool opt_use_bent = false;
layout(constant_id = 6) const bool opt_has_feedback = false;
#endif
layout(constant_id = 7) const bool opt_std_persp = false;
const int opt_slice_count = opt_specialized ? (opt_three_slices ? 3 : 2) : 0;
const int opt_step_count = opt_specialized ? (opt_six_steps ? 6 : (opt_four_steps ? 4 : 2)) : 0;

const float PI = 3.14159265359;

// Exact 2-lookup O(1) 64x64 Hilbert curve via Klein-4 8x8 packed LUT (0/4096 mismatches vs loop).
const uint kHilbert8x8Packed[16] = uint[16](
		0x4504C340u, 0xFF7C3BFAu, 0x46870201u, 0x3E3DB8F9u,
		0x49088D8Eu, 0xB1B237F6u, 0x4A8BCC4Fu, 0xF073B4F5u,
		0x1FDE5110u, 0x2FEE6120u, 0x9CDD5293u, 0xACED62A3u,
		0xDB58D754u, 0xEB68E764u, 0x1A191615u, 0x2A292625u);

uint hilbert_index(uvec2 pixel) {
	uvec2 hi = pixel >> 3u;
	uint hidx = (hi.y << 3u) | hi.x;
	uint hb = (kHilbert8x8Packed[hidx >> 2u] >> ((hidx & 3u) << 3u)) & 0xFFu;
	uint state = hb >> 6u;
	uvec2 lo = pixel & 7u;
	if ((state & 2u) != 0u) {
		lo = uvec2(7u) - lo;
	}
	if ((state & 1u) != 0u) {
		lo = lo.yx;
	}
	uint lidx = (lo.y << 3u) | lo.x;
	uint lb = (kHilbert8x8Packed[lidx >> 2u] >> ((lidx & 3u) << 3u)) & 0xFFu;
	return ((hb & 0x3Fu) << 6u) | (lb & 0x3Fu);
}

// Eberly cubic minimax acos(x) for x in [0, 1] (max error <= 6.7e-5 rad, zero trig SFU calls).
float acos_fast_pos(float x) {
	return sqrt(max(1.0 - x, 0.0)) * (((-0.0187293 * x + 0.0742610) * x - 0.2121144) * x + 1.5707288);
}

uint pack_sector_mask(hvec2 u_minmax, half dither) {
	uvec2 bits = min(uvec2(max(u_minmax * half(32.0) + dither, half(0.0))), uvec2(32u));
	uint width = bits.y > bits.x ? (bits.y - bits.x) : 0u;
	return width > 0u ? ((0xFFFFFFFFu >> (32u - width)) << bits.x) : 0u;
}

// Unified slice-relative cosine CDF remap in packed FP16 SIMD for both sides.
// Output is quantized to a 32-bit sector mask (step 1/32 = 0.03125), so FP16 (~5e-4) is 60x finer.
hvec2 remap_cosine_fast(hvec2 h_pair, half side_sign, half sn, half u_pole, half c_scale, half s_scale) {
	hvec2 hc = clamp(max(h_pair, hvec2(-side_sign * sn)), half(-1.0), half(1.0));
	hvec2 ah = abs(hc);
	hvec2 omh = half(1.0) - ah;
	hvec2 f_pos = sqrt(omh) * omh * ((((half(-0.003115) * ah + half(0.0153855)) * ah - half(0.0535044)) * ah + half(0.3560507)) * ah + half(1.570799));
	hvec2 f_h = mix(hvec2(half(PI)) - f_pos, f_pos, greaterThanEqual(hc, hvec2(0.0)));
	return clamp(u_pole + side_sign * (half(1.0) - hc * hc) * c_scale + f_h * s_scale, half(0.0), half(1.0));
}

#ifndef AO_ONLY
// Accumulate the open-direction first moment in the 2D slice plane (view-space) and
// apply camera_to_world once after all slices finish. Unrolled so constant LUTs become immediates.
void integrate_open_directions_2d(uint mask, hvec3 up_v, hvec3 view_v, hvec3 tangent_v,
		half n, half cn, half sn, half u_pole, half c_scale, half s_scale,
		half dither, half weight, inout hvec3 moment_v, inout hvec2 sky) {
	hvec3 proj_v = cn * view_v + sn * tangent_v;
	hvec3 perp_v = cn * tangent_v - sn * view_v;
	half proj_y = dot(up_v, proj_v);
	half perp_y = dot(up_v, perp_v);
	half lower = half(0.0);
	uint start_bit = 0u;
	const hvec2 mids[8] = hvec2[](
			hvec2(0.195090, -0.980785), hvec2(0.555570, -0.831470),
			hvec2(0.831470, -0.555570), hvec2(0.980785, -0.195090),
			hvec2(0.980785, 0.195090), hvec2(0.831470, 0.555570),
			hvec2(0.555570, 0.831470), hvec2(0.195090, 0.980785));
	const hvec2 edges[8] = hvec2[](
			hvec2(-0.707107, -0.707107), hvec2(0.0, -1.0),
			hvec2(0.707107, -0.707107), hvec2(1.0, 0.0),
			hvec2(0.707107, 0.707107), hvec2(0.0, 1.0),
			hvec2(-0.707107, 0.707107), hvec2(-1.0, 0.0));
	hvec2 slice_mom = hvec2(0.0);
	hvec2 slice_sky = hvec2(0.0);
	uint inv_mask = ~mask;
	bool all_open = mask == 0u;
	half half_c = half(0.5) * c_scale;
	hvec2 half_cs = hvec2(half_c, half(-0.5) * s_scale);
	half theta = n - half(PI * 0.5);
	const half dtheta = half(PI / 8.0);
	// Closed slices still contribute to the discrete sky denominator. Keep the
	// identical seven rounded CDF edges, but skip all moment and bit operations.
	if (inv_mask == 0u) {
		half sky_width = half(0.0);
		[[unroll]] for (int i = 0; i < 8; i++) {
			uint end_bit = 32u;
			if (i < 7) {
				theta += dtheta;
				half term = fma(theta, s_scale, half_c) - dot(half_cs, edges[i]);
				half upper = clamp(fma(sign(theta), term, u_pole), lower, half(1.0));
				end_bit = min(uint(max(upper * half(32.0) + dither, half(0.0))), 32u);
				lower = upper;
			}
			uint width = end_bit - start_bit;
			half sky_sel = half(mids[i].x * proj_y + mids[i].y * perp_y > half(0.0));
			sky_width += half(width) * sky_sel;
			start_bit = end_bit;
		}
		sky.y += sky_width * weight;
		return;
	}
	[[unroll]] for (int i = 0; i < 8; i++) {
		uint end_bit = 32u;
		if (i < 7) {
			theta += dtheta;
			half term = fma(theta, s_scale, half_c) - dot(half_cs, edges[i]);
			half upper = clamp(fma(sign(theta), term, u_pole), lower, half(1.0));
			end_bit = min(uint(max(upper * half(32.0) + dither, half(0.0))), 32u);
			lower = upper;
		}
		uint width = end_bit - start_bit;
		half open_cnt = half(0.0);
		if (width > 0u) {
			open_cnt = all_open ? half(width) : half(bitCount(bitfieldExtract(inv_mask, int(start_bit), int(width))));
			slice_mom += mids[i] * open_cnt;
		}
		half sky_sel = half(mids[i].x * proj_y + mids[i].y * perp_y > half(0.0));
		slice_sky += hvec2(open_cnt, half(width)) * sky_sel;
		start_bit = end_bit;
	}
	moment_v += (slice_mom.x * proj_v + slice_mom.y * perp_v) * weight;
	sky += slice_sky * weight;
}
#endif

#ifndef AO_ONLY
layout(constant_id = 8) const bool linear_radiance = false;
hvec3 probe_radiance(ivec2 p, int lod) {
	vec3 rgb = texelFetch(prev_color_mip_tex, p, lod).rgb;
	return hvec3(linear_radiance ? gi_compress_highlights(rgb) : rgb);
}
#endif

void main() {
	ivec2 size = params.mip_size_hi[0].xy;
	ivec2 p = min(ivec2(gl_FragCoord.xy), size - 1);
#ifdef USE_DEPTH_GUIDE
	uvec2 g = texelFetch(surface_guide, p, 0).rg;
	float depth = uintBitsToFloat(g.y);
#else
	float depth = texelFetch(linear_depth, p, 0).r;
#endif
	if (depth >= SKY_DEPTH) {
#ifdef AO_ONLY
		out_gi = 1.0;
#else
		out_gi = vec4(0.0, 0.0, 0.0, 1.0);
		out_bent = vec4(0.5, 1.0, 0.5, 1.0);
#endif
		return;
	}
	vec2 fsize = vec2(size);
	// Compute once, retaining the original division at texel boundaries.
	vec2 uv = (vec2(p) + 0.5) / fsize;
	vec3 center = view_position_mip(p, 0, depth);
#ifdef USE_DEPTH_GUIDE
	hvec3 normal = unpack_guide_normal_h(g.x);
#else
	hvec3 normal = hvec3(depth_normal(linear_depth, p, 0, center));
#endif
	float p23 = params.proj[2][3];
	float p33 = params.proj[3][3];
	bool ortho = opt_specialized ? opt_is_ortho : p23 == 0.0;
	// Distant background geometry (>72m) is owned by World GI Cascades 1/2 (128m/512m);
	// skip horizon marching where 1 half-res pixel already spans >15 cm.
	if (!ortho && depth > 72.0) {
#ifdef AO_ONLY
		out_gi = 1.0;
#else
		out_gi = vec4(0.0, 0.0, 0.0, 1.0);
		out_bent = vec4(0.5, 1.0, 0.5, 1.0);
#endif
		return;
	}
	vec3 view_f = ortho ? vec3(0.0, 0.0, 1.0) : normalize(-center);
	hvec3 view = hvec3(view_f);
	// Signed UV per view-space meter, including Vulkan's Y flip.
	vec2 uv_per_meter = 0.5 * vec2(params.proj[0][0], params.proj[1][1]) / (ortho ? 1.0 : depth);
	float radius = params.radius;
	float radius2 = radius * radius;
	float inv_half_radius = 2.0 / max(radius, 1e-5);
	vec2 px_pm_vec = uv_per_meter * fsize;
	float footprint = 1.0 / abs(px_pm_vec.x);
	float base_thickness = min(max(0.30 * radius, 1.5 * footprint), 0.75 * radius);
	uint h = hilbert_index(uvec2(p) & 63u);
	vec2 noise = fract(0.5 + vec2(0.7548776865, 0.5698403120) * float(h));

	half open_sum = half(0.0);
	half measure = half(0.0);
#ifndef AO_ONLY
	hvec3 bounce = hvec3(0.0);
	hvec3 moment_v = hvec3(0.0);
	hvec2 sky = hvec2(0.0);
	bool any_blocked = false;
#endif

	int slice_count = opt_slice_count != 0 ? opt_slice_count : params.slice_count;
	int step_count = opt_step_count != 0 ? opt_step_count : params.step_count;
	// Distance-adaptive horizon step decay: halve march steps beyond 28m where
	// coarse screen footprints no longer resolve sub-meter contact occlusion.
	if (!ortho && depth > 28.0 && step_count > 2) {
		step_count = max(step_count >> 1, 2);
	}
#ifndef AO_ONLY
	bool use_bent = opt_specialized ? opt_use_bent : params.use_bent != 0;
	bool has_feedback = opt_specialized ? opt_has_feedback : params.feedback_gain > 0.0;
#endif
	float step_phi = PI / float(slice_count);
	float inv_step_count = 1.0 / float(step_count);
	float radius_inv2 = radius * (inv_step_count * inv_step_count);
	float phi0 = noise.x * step_phi;
	hvec2 rot_dir = hvec2(cos(phi0), sin(phi0));
	hvec2 rot_step = hvec2(cos(step_phi), sin(step_phi));
#ifndef AO_ONLY
	hvec3 up_v = hvec3(params.camera_to_world[0][1], params.camera_to_world[1][1], params.camera_to_world[2][1]);
#endif

	[[dont_unroll]] for (int slice = 0; slice < slice_count; slice++) {
		hvec2 axis_h = rot_dir;
		rot_dir = hvec2(rot_dir.x * rot_step.x - rot_dir.y * rot_step.y, rot_dir.x * rot_step.y + rot_dir.y * rot_step.x);

		hvec3 axis = hvec3(axis_h.x, axis_h.y, half(0.0));
		hvec3 tangent = normalize(axis - view * dot(axis, view));
		hvec3 plane_n = cross(tangent, view);
		hvec3 projected = normal - plane_n * dot(normal, plane_n);
		float normal_length = float(length(projected));
		if (normal_length < 1e-4) {
			continue;
		}
		float inv_nl = 1.0 / normal_length;
		float cn_f = clamp(float(dot(projected, view)) * inv_nl, 0.0, 1.0);
		float sn_f = clamp(float(dot(tangent, projected)) * inv_nl, -1.0, 1.0);
		float n_f = (sn_f < 0.0 ? -1.0 : 1.0) * acos_fast_pos(cn_f);
		float slice_norm = max(cn_f + n_f * sn_f, 1e-4);
		float inv_norm = 0.5 / slice_norm;
		float c_scale_f = cn_f * inv_norm;
		float s_scale_f = sn_f * inv_norm;
		half cn = half(cn_f);
		half sn = half(sn_f);
		half n_h = half(n_f);
		half u_pole = half(fma(n_f - 0.5 * PI, s_scale_f, c_scale_f));
		half c_scale = half(c_scale_f);
		half s_scale = half(s_scale_f);
		half dither = half(fract(0.5 + 0.618033989 * float(h + uint(slice) * 19u)));
		half slice_weight = half(slice_norm * normal_length);
#ifndef AO_ONLY
		half slice_w_32 = slice_weight * half(0.03125);
#endif
		measure += slice_weight;
		uint slice_mask = 0u;
		vec2 axis_uv_pm = vec2(axis_h) * uv_per_meter;
		float px_per_meter = length(vec2(axis_h) * px_pm_vec);
		float jitter_s = fract(noise.y + float(slice) * 0.618033989);

		[[dont_unroll]] for (int s = 0; s < step_count; s++) {
			float si = float(s) + jitter_s;
			jitter_s = fract(jitter_s + 0.854101966);
			float step_r = fma(radius_inv2, si * si, footprint);
			vec2 offset = axis_uv_pm * step_r;
			int lod = min(int(floatBitsToUint(max(px_per_meter * step_r, 4.0)) >> 23u) - 129, params.max_lod);
			ivec4 msh = params.mip_size_hi[lod];
			// Issue both independent fetches unconditionally in one basic block so mobile GPUs overlap both TP requests.
			vec2 uv0 = uv + offset;
			vec2 uv1 = uv - offset;
			bool in0 = all(lessThan(abs(uv0 - 0.5), vec2(0.5)));
			bool in1 = all(lessThan(abs(uv1 - 0.5), vec2(0.5)));
			ivec2 q0 = clamp(ivec2(uv0 * vec2(msh.xy)), ivec2(0), msh.zw);
			ivec2 q1 = clamp(ivec2(uv1 * vec2(msh.xy)), ivec2(0), msh.zw);
#ifdef USE_DEPTH_GUIDE
			// Fetch 64-bit RG32UI AFBC surface_guide once per side (1 Mali Valhall T-pipe return),
			// delivering both exact FP32 depth and 8-bit SNORM hit normal with zero linear_depth L1 contention.
			uvec2 g0 = texelFetch(surface_guide, q0, lod).rg;
			uvec2 g1 = texelFetch(surface_guide, q1, lod).rg;
			float raw_z0 = uintBitsToFloat(g0.y);
			float raw_z1 = uintBitsToFloat(g1.y);
#else
			float raw_z0 = texelFetch(linear_depth, q0, lod).r;
			float raw_z1 = texelFetch(linear_depth, q1, lod).r;
#endif
			float z0 = in0 ? raw_z0 : SKY_DEPTH;
			float z1 = in1 ? raw_z1 : SKY_DEPTH;
			bool valid0 = z0 < SKY_DEPTH && abs(z0 - depth) < radius;
			bool valid1 = z1 < SKY_DEPTH && abs(z1 - depth) < radius;
			if (!valid0 && !valid1) {
				continue;
			}
			vec4 mip_sb_lod = params.mip_sb[lod];
			// Resolve mask ownership in trace order. Only carry a scalar weight
			// for each side until both radiance addresses are ready.
#ifdef AO_ONLY
#define GI_BOUNCE_WEIGHT(m_q, m_g_norm, m_hit, m_delta, m_inv_dist, m_new_bits, m_w, m_weight)
#else
			half weight0 = half(0.0);
			half weight1 = half(0.0);
#ifdef USE_DEPTH_GUIDE
#define GI_LOAD_HIT_N(m_q, m_g_norm, m_hit) unpack_guide_normal_h(m_g_norm)
#else
#define GI_LOAD_HIT_N(m_q, m_g_norm, m_hit) hvec3(depth_normal(linear_depth, m_q, lod, m_hit))
#endif
#define GI_BOUNCE_WEIGHT(m_q, m_g_norm, m_hit, m_delta, m_inv_dist, m_new_bits, m_w, m_weight) \
	if (has_feedback && (m_new_bits) != 0u) {                                                  \
		hvec3 hit_n = GI_LOAD_HIT_N(m_q, m_g_norm, m_hit);                                     \
		hvec3 dir_h = hvec3((m_delta) * (m_inv_dist));                                         \
		half facing = dot(hit_n, -dir_h);                                                      \
		if (facing > half(0.0)) {                                                              \
			m_weight = half(bitCount(m_new_bits)) * slice_w_32 * facing * (m_w);               \
		}                                                                                      \
	}
#endif
#define GI_TRACE_SIDE(m_valid, m_q, m_z, m_g_norm, m_sign_f, m_sign_h, m_flip_h, m_weight)                             \
	if (m_valid) {                                                                                                     \
		float hit_cw = opt_std_persp ? (m_z) : fma(-(m_z), p23, p33);                                                  \
		vec3 hit = vec3(fma(vec2(m_q), mip_sb_lod.xy, mip_sb_lod.zw) * hit_cw, -(m_z));                                \
		vec3 delta = hit - center;                                                                                     \
		float dist2 = dot(delta, delta);                                                                               \
		if (dist2 >= 1e-10 && dist2 < radius2) {                                                                       \
			float inv_dist = inversesqrt(dist2);                                                                       \
			float dv = dot(delta, view_f);                                                                             \
			float h_front = dv * inv_dist;                                                                             \
			if (h_front > -(m_sign_f) * sn_f - 1e-5) {                                                                 \
				float dist = dist2 * inv_dist;                                                                         \
				half uw = clamp(half(dist * inv_half_radius) - half(1.0), half(0.0), half(1.0));                       \
				half w_h = half(1.0) - uw * uw * (half(3.0) - half(2.0) * uw);                                         \
				float th = base_thickness * float(w_h);                                                                \
				float h_back = (dv - th) * inversesqrt(max(dist2 + th * (th - 2.0 * dv), 1e-10));                      \
				hvec2 horizons = (m_flip_h) ? hvec2(half(h_back), half(h_front)) : hvec2(half(h_front), half(h_back)); \
				hvec2 interval = remap_cosine_fast(horizons, m_sign_h, sn, u_pole, c_scale, s_scale);                  \
				uint sector_mask = pack_sector_mask(interval, dither);                                                 \
				uint new_bits = sector_mask & ~slice_mask;                                                             \
				slice_mask |= sector_mask;                                                                             \
				GI_BOUNCE_WEIGHT(m_q, m_g_norm, hit, delta, inv_dist, new_bits, w_h, m_weight)                         \
			}                                                                                                          \
		}                                                                                                              \
	}
#ifdef USE_DEPTH_GUIDE
			GI_TRACE_SIDE(valid0, q0, z0, g0.x, 1.0, half(1.0), false, weight0)
			GI_TRACE_SIDE(valid1, q1, z1, g1.x, -1.0, half(-1.0), true, weight1)
#else
			GI_TRACE_SIDE(valid0, q0, z0, 0u, 1.0, half(1.0), false, weight0)
			GI_TRACE_SIDE(valid1, q1, z1, 0u, -1.0, half(-1.0), true, weight1)
#endif
#undef GI_TRACE_SIDE
#undef GI_BOUNCE_WEIGHT
#ifdef GI_LOAD_HIT_N
#undef GI_LOAD_HIT_N
#endif
#ifndef AO_ONLY
			if (has_feedback) {
				bool need0 = weight0 > half(0.0);
				bool need1 = weight1 > half(0.0);
				if (need0 && need1) {
					hvec3 rad0 = probe_radiance(q0, lod);
					hvec3 rad1 = probe_radiance(q1, lod);
					bounce += rad0 * weight0;
					bounce += rad1 * weight1;
				} else if (need0 || need1) {
					bounce += probe_radiance(need0 ? q0 : q1, lod) * (need0 ? weight0 : weight1);
				}
			}
#endif
			if (slice_mask == 0xFFFFFFFFu) {
				break;
			}
		}
		open_sum += half(32 - bitCount(slice_mask)) * slice_weight;
#ifndef AO_ONLY
		if (slice_mask != 0u) {
			any_blocked = true;
		}
		if (use_bent && (any_blocked || slice + 1 < slice_count)) {
			integrate_open_directions_2d(slice_mask, up_v, view, tangent, n_h, cn, sn, u_pole, c_scale, s_scale, dither, slice_weight, moment_v, sky);
		}
#endif
	}
	float visibility = (float(open_sum) * 0.03125) / max(float(measure), 1e-5);
	float ao = clamp(visibility, 0.04, 1.0);
#ifdef AO_ONLY
	out_gi = (isnan(ao) || isinf(ao)) ? 1.0 : ao;
#else
	// Limit near-field response to the blocked measure after applying the AO floor.
	float gain = params.feedback_gain * min(1.0, (1.0 - ao) / max(1.0 - visibility, 1e-5));
	vec3 bent;
	if (use_bent && any_blocked && visibility < 1.0) {
		vec3 world_moment = mat3(params.camera_to_world) * vec3(moment_v);
		float wm2 = dot(world_moment, world_moment);
		bent = wm2 > 1e-8 ? (world_moment * inversesqrt(wm2)) : normalize(mat3(params.camera_to_world) * vec3(normal));
	} else {
		bent = normalize(mat3(params.camera_to_world) * vec3(normal));
	}
	vec4 gi = vec4(vec3(bounce) * (gain / max(float(measure), 1e-5)), ao);
	out_gi = (any(isnan(gi)) || any(isinf(gi))) ? vec4(0.0, 0.0, 0.0, 1.0) : vec4(clamp(gi.rgb, vec3(0.0), vec3(65000.0)), ao);
	float sky_open = (!use_bent || !any_blocked) ? 1.0 : (sky.y > half(0.0) ? float(sky.x) / float(sky.y) : visibility);
	out_bent = vec4(bent * 0.5 + 0.5, sky_open);
#endif
}
