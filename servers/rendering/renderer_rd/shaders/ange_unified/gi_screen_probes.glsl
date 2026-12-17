#[compute]

#version 450

#VERSION_DEFINES

#extension GL_EXT_control_flow_attributes : require
#include "../half_inc.glsl"

#include "gi_screen_common_inc.glsl"

// 8x8 square wave (64 lanes = 1 Adreno wave) maximizes 2D isotropic L1 texture-cache locality
// for radial horizon marching (perimeter 32 vs 40 for 16x4) and lets sky tiles retire cleanly.
layout(local_size_x = 8, local_size_y = 8) in;
layout(constant_id = 0) const uint sc_screen_flags = 0u;
const bool SC_ACTIVE = (sc_screen_flags & 1u) != 0u;
const bool SC_PERSP_STD = (sc_screen_flags & 2u) != 0u;
const bool SC_USE_BENT = (sc_screen_flags & 4u) != 0u;
const bool SC_HAS_BOUNCE = (sc_screen_flags & 8u) != 0u;
const int SC_SLICE_COUNT = int((sc_screen_flags >> 4u) & 7u);
const int SC_STEP_COUNT = int((sc_screen_flags >> 7u) & 15u);
#ifdef AO_ONLY
layout(r32f, set = 0, binding = 0) uniform writeonly image2D dst_gi;
#else
layout(rgba16f, set = 0, binding = 0) uniform writeonly image2D dst_gi;
layout(set = 0, binding = 1) uniform sampler2D prev_color_mip_tex;
#endif
#ifndef USE_DEPTH_GUIDE
layout(set = 0, binding = 2) uniform sampler2D linear_depth;
#endif
#ifndef AO_ONLY
layout(rgba8_snorm, set = 0, binding = 3) uniform writeonly image2D dst_bent;
#endif

#ifdef USE_DEPTH_GUIDE
layout(set = 0, binding = 5) uniform usampler2D surface_guide;

hvec3 unpack_guide_normal_h(uint packed_n) {
	return hvec3(uvec3(packed_n & 1023u, (packed_n >> 10u) & 1023u, (packed_n >> 20u) & 1023u)) * half(2.0 / 1022.0) - half(1.0);
}
#endif

const float PI = 3.14159265359;

// Exact 2-lookup O(1) 64x64 Hilbert curve via Klein-4 8x8 packed LUT (0/4096 mismatches vs loop).
const uint kHilbert8x8Packed[16] = uint[16](
		0x4504C340u, 0xFF7C3BFAu, 0x46870201u, 0x3E3DB8F9u,
		0x49088D8Eu, 0xB1B237F6u, 0x4A8BCC4Fu, 0xF073B4F5u,
		0x1FDE5110u, 0x2FEE6120u, 0x9CDD5293u, 0xACED62A3u,
		0xDB58D754u, 0xEB68E764u, 0x1A191615u, 0x2A292625u);

// Workgroup is 8x8, so upper 6 Hilbert bits (gl_WorkGroupID.xy & 7u) and rotation
// state are workgroup-uniform (zero intra-wave divergence on state flips/swaps).
uint hilbert_index_wg() {
	uvec2 hi = gl_WorkGroupID.xy & 7u;
	uint hidx = (hi.y << 3u) | hi.x;
	uint hb = (kHilbert8x8Packed[hidx >> 2u] >> ((hidx & 3u) << 3u)) & 0xFFu;
	uint state = hb >> 6u;
	uvec2 lo = gl_LocalInvocationID.xy;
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

uint pack_sector_mask(vec2 u_minmax, float dither) {
	uvec2 bits = clamp(uvec2(floor(u_minmax * 32.0 + dither)), uvec2(0u), uvec2(32u));
	uint width = bits.y > bits.x ? (bits.y - bits.x) : 0u;
	return width > 0u ? ((0xFFFFFFFFu >> (32u - width)) << bits.x) : 0u;
}

// Scalar cosine CDF remap for both positive (side_sign=+1) and negative (side_sign=-1) sides.
// Replaces acos + sqrt with a minimax rational-sqrt approximation for F(h) = acos(h) - h*sqrt(1 - h^2)
// (max error <= 8.7e-7 across h in [-1, 1], exact antisymmetric identity F(-h) = PI - F(h)).
float remap_cosine_scalar(float h, float side_sign, float sn, float u_pole, float c_scale, float s_scale) {
	float hc = clamp(max(h, -side_sign * sn), -1.0, 1.0);
	float ah = abs(hc);
	float omh = 1.0 - ah;
	float f_pos = sqrt(omh) * omh * ((((-0.003115 * ah + 0.0153855) * ah - 0.0535044) * ah + 0.3560507) * ah + 1.570799);
	float f_h = hc >= 0.0 ? f_pos : (PI - f_pos);
	return clamp(u_pole + side_sign * (1.0 - hc * hc) * c_scale + f_h * s_scale, 0.0, 1.0);
}

#ifndef AO_ONLY
// Accumulate the open-direction first moment in the 2D slice plane (view-space) and
// apply camera_to_world once after all slices finish.
void integrate_open_directions_2d(uint mask, half up_dot_view, half up_dot_tan, hvec3 view_v, hvec3 tangent_v,
		float n, float cn, float sn, float u_pole, float c_scale, float s_scale,
		float dither, float weight, inout hvec3 moment_v, inout hvec2 sky) {
	half cnh = half(cn);
	half snh = half(sn);
	hvec3 proj_v = cnh * view_v + snh * tangent_v;
	hvec3 perp_v = cnh * tangent_v - snh * view_v;
	half proj_y = cnh * up_dot_view + snh * up_dot_tan;
	half perp_y = cnh * up_dot_tan - snh * up_dot_view;
	const hvec2 mids[8] = hvec2[](
			hvec2(0.195090, -0.980785), hvec2(0.555570, -0.831470),
			hvec2(0.831470, -0.555570), hvec2(0.980785, -0.195090),
			hvec2(0.980785, 0.195090), hvec2(0.831470, 0.555570),
			hvec2(0.555570, 0.831470), hvec2(0.195090, 0.980785));
	const vec2 edges[7] = vec2[](
			vec2(-0.707107, -0.707107), vec2(0.0, -1.0),
			vec2(0.707107, -0.707107), vec2(1.0, 0.0),
			vec2(0.707107, 0.707107), vec2(0.0, 1.0),
			vec2(-0.707107, 0.707107));
	hvec2 slice_mom = hvec2(0.0);
	hvec2 slice_sky = hvec2(0.0);
	float lower = 0.0;
	float u32 = u_pole * 32.0;
	float hc32 = c_scale * 16.0;
	float s32 = s_scale * 32.0;
	vec2 hcs32 = vec2(hc32, s_scale * -16.0);
	uint e[8];
	float theta = n + (-PI * 0.5 + PI / 8.0);
	[[unroll]] for (int i = 0; i < 7; i++) {
		float term = fma(theta, s32, hc32) - dot(hcs32, edges[i]);
		float upper = clamp(fma(sign(theta), term, u32), lower, 32.0);
		e[i] = uint(min(upper + dither, 32.0));
		lower = upper;
		theta += PI / 8.0;
	}
	e[7] = 32u;
	uint sb = 0u;
	if (mask == 0u) {
		half sky0 = half(0.0);
		[[unroll]] for (int i = 0; i < 8; i++) {
			half wh = half(e[i] - sb);
			slice_mom += mids[i] * wh;
			if (mids[i].x * proj_y + mids[i].y * perp_y > half(0.0)) {
				sky0 += wh;
			}
			sb = e[i];
		}
		slice_sky = hvec2(sky0, sky0);
	} else {
		uint inv_mask = ~mask;
		[[unroll]] for (int i = 0; i < 8; i++) {
			uint w = e[i] - sb;
			half oc = half(bitCount(bitfieldExtract(inv_mask, int(sb & 31u), int(w))));
			slice_mom += mids[i] * oc;
			half above = half(mids[i].x * proj_y + mids[i].y * perp_y > half(0.0));
			slice_sky += hvec2(oc, half(w)) * above;
			sb = e[i];
		}
	}
	half wh_w = half(weight);
	moment_v += (slice_mom.x * proj_v + slice_mom.y * perp_v) * wh_w;
	sky += slice_sky * wh_w;
}
#endif

void main() {
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	ivec2 size = imageSize(dst_gi);
	if (any(greaterThanEqual(p, size))) {
		return;
	}
#ifdef USE_DEPTH_GUIDE
	uvec2 guide = texelFetch(surface_guide, p, 0).xy;
	float depth = uintBitsToFloat(guide.y);
#else
	float depth = texelFetch(linear_depth, p, 0).r;
#endif
	if (depth >= SKY_DEPTH) {
#ifdef AO_ONLY
		imageStore(dst_gi, p, vec4(1.0));
#else
		imageStore(dst_gi, p, vec4(0.0, 0.0, 0.0, 1.0));
		imageStore(dst_bent, p, vec4(0.0, 1.0, 0.0, 1.0));
#endif
		return;
	}
	vec2 uv = (vec2(p) + 0.5) / vec2(size);
	vec3 center = view_position_mip(p, 0, depth);
#ifdef USE_DEPTH_GUIDE
	hvec3 normal = unpack_guide_normal_h(guide.x);
#else
	hvec3 normal = hvec3(depth_normal(linear_depth, p, 0, center));
#endif
	bool ortho = SC_PERSP_STD ? false : (params.proj[2][3] == 0.0);
	int slice_count = SC_ACTIVE ? SC_SLICE_COUNT : params.slice_count;
	int step_count = SC_ACTIVE ? SC_STEP_COUNT : params.step_count;
	bool use_bent = SC_ACTIVE ? SC_USE_BENT : (params.use_bent != 0);
	bool has_bounce = SC_ACTIVE ? SC_HAS_BOUNCE : (params.feedback_gain > 0.0);
	hvec3 view = ortho ? hvec3(0.0, 0.0, 1.0) : hvec3(normalize(-center));
	// Signed UV per view-space meter, including Vulkan's Y flip.
	vec2 uv_per_meter = 0.5 * vec2(params.proj[0][0], params.proj[1][1]) / (ortho ? 1.0 : depth);
	float radius = params.radius;
	float radius2 = radius * radius;
	float inv_half_radius = 2.0 / max(radius, 1e-5);
	float p23 = params.proj[2][3];
	float p33 = params.proj[3][3];
	float footprint = 1.0 / (abs(uv_per_meter.x) * float(size.x));
	vec2 px_pm_vec = uv_per_meter * vec2(size);
	float base_thickness = min(max(0.30 * radius, 1.5 * footprint), 0.75 * radius);
	uint h = hilbert_index_wg();
	vec2 noise = fract(0.5 + vec2(0.7548776865, 0.5698403120) * float(h));

	half open_sum = half(0.0);
	half measure = half(0.0);
#ifndef AO_ONLY
	hvec3 bounce = hvec3(0.0);
	hvec3 moment_v = hvec3(0.0);
	hvec2 sky = hvec2(0.0);
	bool any_blocked = false;
#endif

	float step_phi = PI / float(slice_count);
	float inv_step_count = 1.0 / float(step_count);
	float radius_inv2 = radius * (inv_step_count * inv_step_count);
	float phi0 = noise.x * step_phi;
	hvec2 rot_dir = hvec2(cos(phi0), sin(phi0));
	hvec2 rot_step = hvec2(cos(step_phi), sin(step_phi));
#ifndef AO_ONLY
	hvec3 up_v = hvec3(params.camera_to_world[0][1], params.camera_to_world[1][1], params.camera_to_world[2][1]);
	half up_dot_view = dot(up_v, view);
#endif

	for (int slice = 0; slice < slice_count; slice++) {
		hvec2 axis_h = rot_dir;
		rot_dir = hvec2(rot_dir.x * rot_step.x - rot_dir.y * rot_step.y, rot_dir.x * rot_step.y + rot_dir.y * rot_step.x);

		hvec3 axis = hvec3(axis_h.x, axis_h.y, half(0.0));
		hvec3 tangent = normalize(axis - view * dot(axis, view));
		hvec3 plane_n = cross(tangent, view);
		hvec3 projected = normal - plane_n * dot(normal, plane_n);
		float nl2 = float(dot(projected, projected));
		if (nl2 < 1e-8) {
			continue;
		}
		float inv_nl = inversesqrt(nl2);
		float normal_length = nl2 * inv_nl;
		float cn = clamp(float(dot(projected, view)) * inv_nl, 0.0, 1.0);
		float sn = clamp(float(dot(tangent, projected)) * inv_nl, -1.0, 1.0);
		float n = (sn < 0.0 ? -1.0 : 1.0) * acos_fast_pos(cn);
		float slice_norm = max(cn + n * sn, 1e-4);
		float inv_norm = 0.5 / slice_norm;
		float c_scale = cn * inv_norm;
		float s_scale = sn * inv_norm;
		float u_pole = fma(n - 0.5 * PI, s_scale, c_scale);
		float dither = fract(0.5 + 0.618033989 * float(h + uint(slice) * 19u));
		float slice_weight = slice_norm * normal_length;
		measure += half(slice_weight);
		uint slice_mask = 0u;
		vec2 axis_uv_pm = vec2(axis_h) * uv_per_meter;
		float px_per_meter = length(vec2(axis_h) * px_pm_vec);
		float lim0 = -sn - 1e-5;
		float lim0_sq = lim0 * abs(lim0);
		float lim1 = sn - 1e-5;
		float lim1_sq = lim1 * abs(lim1);
		float sn_sq = sn * abs(sn);
		float jitter_acc = noise.y + float(slice) * 0.618033989;

		[[dont_unroll]] for (int s = 0; s < step_count; s++) {
			float jitter = fract(jitter_acc);
			jitter_acc += 1.854101966; // 3.0 * 0.618033989
			float si = float(s) + jitter;
			float step_r = fma(radius_inv2, si * si, footprint);
			vec2 offset = axis_uv_pm * step_r;
			int lod = min(int(floatBitsToUint(max(px_per_meter * step_r, 4.0)) >> 23u) - 129, params.max_lod);
			// Standard floor-halving mip sizes match Vulkan/Metal mip extents bit-exactly and avoid
			// per-lane divergent UBO indirect indexing (LDC.U serialization on Adreno).
			ivec2 msz = max(size >> lod, ivec2(1));
			ivec2 mhi = msz - 1;
			vec2 fmsz = vec2(msz);
			// Issue both independent fetches unconditionally in one basic block so Adreno overlaps both TP requests.
			// Under USE_DEPTH_GUIDE, surface_guide.xy already holds (packed_normal, floatBitsToUint(depth)) across
			// every mip level, eliminating both the separate linear_depth pyramid working set and dependent normal fetches.
			vec2 uv0 = uv + offset;
			vec2 uv1 = uv - offset;
			bool in0 = all(greaterThanEqual(uv0, vec2(0.0))) && all(lessThan(uv0, vec2(1.0)));
			bool in1 = all(greaterThanEqual(uv1, vec2(0.0))) && all(lessThan(uv1, vec2(1.0)));
			ivec2 q0 = clamp(ivec2(uv0 * fmsz), ivec2(0), mhi);
			ivec2 q1 = clamp(ivec2(uv1 * fmsz), ivec2(0), mhi);
#ifdef USE_DEPTH_GUIDE
			uvec2 g0 = texelFetch(surface_guide, q0, lod).xy;
			uvec2 g1 = texelFetch(surface_guide, q1, lod).xy;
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
			vec2 m_scale = params.uv_to_view_sb.xy / fmsz;
			vec2 m_bias = fma(m_scale, vec2(0.5), params.uv_to_view_sb.zw);
			// Unroll both horizon sides explicitly to eliminate 9 runtime ternary muxes per side
			// and let side-0 live values (q0, z0, g0) expire before side 1 begins.
#ifdef AO_ONLY
#define TRACE_HORIZON_BOUNCE(q_s, g_x_s, hit_s, delta_s, inv_dist_s, w_s)
#elif defined(USE_DEPTH_GUIDE)
#define TRACE_HORIZON_BOUNCE(q_s, g_x_s, hit_s, delta_s, inv_dist_s, w_s)                                              \
	if (has_bounce && new_bits != 0u) {                                                                \
		hvec3 hit_n = unpack_guide_normal_h(g_x_s);                                                                    \
		half facing_raw = -dot(hit_n, hvec3(delta_s));                                                                 \
		if (facing_raw > half(0.0)) {                                                                                  \
			bounce += hvec3(texelFetch(prev_color_mip_tex, (q_s), lod).rgb) *                                          \
					half(float(bitCount(new_bits)) * 0.03125 * slice_weight * float(facing_raw) * (inv_dist_s) * float(w_s)); \
		}                                                                                                              \
	}
#else
#define TRACE_HORIZON_BOUNCE(q_s, g_x_s, hit_s, delta_s, inv_dist_s, w_s)                                              \
	if (new_bits != 0u && params.feedback_gain > 0.0) {                                                                \
		hvec3 hit_n = hvec3(depth_normal(linear_depth, (q_s), lod, (hit_s)));                                          \
		hvec3 dir_h = hvec3((delta_s) * (inv_dist_s));                                                                 \
		half facing = -dot(hit_n, dir_h);                                                                              \
		if (facing > half(0.0)) {                                                                                      \
			bounce += hvec3(texelFetch(prev_color_mip_tex, (q_s), lod).rgb) *                                          \
					half(float(bitCount(new_bits)) * 0.03125 * slice_weight * float(facing) * float(w_s));             \
		}                                                                                                              \
	}
#endif
#define TRACE_HORIZON_SIDE(valid_s, q_s, z_s, g_x_s, lim_sq_s, side_sign_s, ub_init_s, tan_sq_s, is_pos_side)          \
	if (valid_s) {                                                                                                     \
		float hit_cw = SC_PERSP_STD ? (z_s) : fma(-(z_s), p23, p33);                                                                          \
		vec3 hit = vec3(fma(vec2(q_s), m_scale, m_bias) * hit_cw, -(z_s));                                             \
		vec3 delta = vec3(hit.xy - center.xy, depth - (z_s));                                                          \
		float dist2 = dot(delta, delta);                                                                               \
		if (dist2 >= 1e-10 && dist2 < radius2) {                                                                       \
			float dv = dot(delta, vec3(view));                                                                         \
			if (dv * abs(dv) > (lim_sq_s) * dist2) {                                                                   \
				float inv_dist = inversesqrt(dist2);                                                                   \
				float h_front = dv * inv_dist;                                                                         \
				float uf = remap_cosine_scalar(h_front, (side_sign_s), sn, u_pole, c_scale, s_scale);                  \
				uint bf = min(uint(fma(uf, 32.0, dither)), 32u);                                                       \
				bool can_add = (is_pos_side)                                                                           \
						? (bf < 32u && ((~slice_mask) >> bf) != 0u)                                                    \
						: (bf > 0u && ((~slice_mask) << (32u - bf)) != 0u);                                            \
				if (can_add) {                                                                                         \
					float dist = dist2 * inv_dist;                                                                     \
					half uw = clamp(half(dist * inv_half_radius - 1.0), half(0.0), half(1.0));                         \
					half w = half(1.0) - uw * uw * (half(3.0) - half(2.0) * uw);                                       \
					float th = base_thickness * float(w);                                                              \
					float dv_back = dv - th;                                                                           \
					uint bb = (is_pos_side) ? 32u : 0u;                                                                \
					float dist2_back = max(dist2 + th * (th - 2.0 * dv), 1e-10);                                       \
					if (dv_back * abs(dv_back) > (tan_sq_s) * dist2_back) {                                            \
						float h_back = dv_back * inversesqrt(dist2_back);                                              \
						float ub = remap_cosine_scalar(h_back, (side_sign_s), sn, u_pole, c_scale, s_scale);           \
						bb = min(uint(fma(ub, 32.0, dither)), 32u);                                                    \
					}                                                                                                  \
					uint b0 = (is_pos_side) ? bf : bb;                                                                 \
					uint b1 = (is_pos_side) ? bb : bf;                                                                 \
					uint width = b1 > b0 ? (b1 - b0) : 0u;                                                             \
					uint sector_mask = width > 0u ? ((0xFFFFFFFFu >> (32u - width)) << b0) : 0u;                       \
					uint new_bits = sector_mask & ~slice_mask;                                                         \
					slice_mask |= sector_mask;                                                                         \
					TRACE_HORIZON_BOUNCE(q_s, g_x_s, hit, delta, inv_dist, w);                                         \
				}                                                                                                      \
			}                                                                                                          \
		}                                                                                                              \
	}
#ifdef USE_DEPTH_GUIDE
			TRACE_HORIZON_SIDE(valid0, q0, z0, g0.x, lim0_sq, 1.0, 1.0, -sn_sq, true)
			TRACE_HORIZON_SIDE(valid1, q1, z1, g1.x, lim1_sq, -1.0, 0.0, sn_sq, false)
#else
			TRACE_HORIZON_SIDE(valid0, q0, z0, 0u, lim0_sq, 1.0, 1.0, -sn_sq, true)
			TRACE_HORIZON_SIDE(valid1, q1, z1, 0u, lim1_sq, -1.0, 0.0, sn_sq, false)
#endif
#undef TRACE_HORIZON_SIDE
#undef TRACE_HORIZON_BOUNCE
			if (slice_mask == 0xFFFFFFFFu) {
				break;
			}
		}
		open_sum += half(float(32u - bitCount(slice_mask)) * slice_weight);
#ifndef AO_ONLY
		if (slice_mask != 0u) {
			any_blocked = true;
		}
		if (use_bent && (any_blocked || slice + 1 < slice_count)) {
			integrate_open_directions_2d(slice_mask, up_dot_view, dot(up_v, tangent), view, tangent, n, cn, sn, u_pole, c_scale, s_scale, dither, slice_weight, moment_v, sky);
		}
#endif
	}
	float visibility = (float(open_sum) * 0.03125) / max(float(measure), 1e-5);
	float ao = ((floatBitsToUint(visibility) & 0x7F800000u) == 0x7F800000u) ? 1.0 : clamp(visibility, 0.04, 1.0);
#ifdef AO_ONLY
	imageStore(dst_gi, p, vec4(ao));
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
	vec3 out_bounce = vec3(bounce) * (gain / max(float(measure), 1e-5));
	if (any(equal(floatBitsToUint(out_bounce) & uvec3(0x7F800000u), uvec3(0x7F800000u)))) {
		out_bounce = vec3(0.0);
	}
	imageStore(dst_gi, p, vec4(clamp(out_bounce, vec3(0.0), vec3(65000.0)), ao));
	float sky_open = (!use_bent || !any_blocked) ? 1.0 : (sky.y > half(0.0) ? float(sky.x) / float(sky.y) : visibility);
	imageStore(dst_bent, p, vec4(bent, sky_open));
#endif
}
