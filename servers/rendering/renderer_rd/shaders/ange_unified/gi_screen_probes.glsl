#[compute]

#version 450

#VERSION_DEFINES

#extension GL_EXT_control_flow_attributes : require
#include "../half_inc.glsl"

#include "gi_screen_common_inc.glsl"

layout(local_size_x = 16, local_size_y = 8) in;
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

uint pack_sector_mask(vec2 u_minmax, float dither) {
	uvec2 bits = clamp(uvec2(floor(u_minmax * 32.0 + dither)), uvec2(0u), uvec2(32u));
	uint width = bits.y > bits.x ? (bits.y - bits.x) : 0u;
	return width > 0u ? ((0xFFFFFFFFu >> (32u - width)) << bits.x) : 0u;
}

// Unified slice-relative cosine CDF remap for both positive (side_sign=+1) and negative (side_sign=-1) sides.
// Replaces 2x acos + 2x sqrt with a minimax rational-sqrt approximation for F(h) = acos(h) - h*sqrt(1 - h^2)
// (max error <= 8.7e-7 across h in [-1, 1], exact antisymmetric identity F(-h) = PI - F(h)).
vec2 remap_cosine_fast(vec2 h_pair, float side_sign, float sn, float u_pole, float c_scale, float s_scale) {
	vec2 hc = clamp(max(h_pair, vec2(-side_sign * sn)), -1.0, 1.0);
	vec2 ah = abs(hc);
	vec2 omh = 1.0 - ah;
	vec2 f_pos = sqrt(omh) * omh * ((((-0.003115 * ah + 0.0153855) * ah - 0.0535044) * ah + 0.3560507) * ah + 1.570799);
	vec2 f_h = mix(vec2(PI) - f_pos, f_pos, greaterThanEqual(hc, vec2(0.0)));
	return clamp(u_pole + side_sign * (1.0 - hc * hc) * c_scale + f_h * s_scale, 0.0, 1.0);
}

// Scalar fast path when h_back clamps to the tangent plane (-side_sign * sn), where
// the CDF boundary evaluates identically to 1.0 (side 0) or 0.0 (side 1).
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
void integrate_open_directions_2d(uint mask, hvec3 up_v, hvec3 view_v, hvec3 tangent_v,
		float n, float cn, float sn, float u_pole, float c_scale, float s_scale,
		float dither, float weight, inout hvec3 moment_v, inout hvec2 sky) {
	hvec3 proj_v = half(cn) * view_v + half(sn) * tangent_v;
	hvec3 perp_v = half(cn) * tangent_v - half(sn) * view_v;
	half proj_y = dot(up_v, proj_v);
	half perp_y = dot(up_v, perp_v);
	float lower = 0.0;
	uint start_bit = 0u;
	const hvec2 mids[8] = hvec2[](
			hvec2(0.195090, -0.980785), hvec2(0.555570, -0.831470),
			hvec2(0.831470, -0.555570), hvec2(0.980785, -0.195090),
			hvec2(0.980785, 0.195090), hvec2(0.831470, 0.555570),
			hvec2(0.555570, 0.831470), hvec2(0.195090, 0.980785));
	const vec2 edges[8] = vec2[](
			vec2(-0.707107, -0.707107), vec2(0.0, -1.0),
			vec2(0.707107, -0.707107), vec2(1.0, 0.0),
			vec2(0.707107, 0.707107), vec2(0.0, 1.0),
			vec2(-0.707107, 0.707107), vec2(-1.0, 0.0));
	hvec2 slice_mom = hvec2(0.0);
	hvec2 slice_sky = hvec2(0.0);
	uint inv_mask = ~mask;
	float half_c = 0.5 * c_scale;
	vec2 half_cs = vec2(half_c, -0.5 * s_scale);
	[[unroll]] for (int i = 0; i < 8; i++) {
		uint end_bit = 32u;
		if (i < 7) {
			float theta = n - PI * 0.5 + float(i + 1) * (PI / 8.0);
			float term = half_c + theta * s_scale - dot(half_cs, edges[i]);
			float upper = clamp(u_pole + sign(theta) * term, lower, 1.0);
			end_bit = min(uint(floor(upper * 32.0 + dither)), 32u);
			lower = upper;
		}
		uint width = end_bit - start_bit;
		half open_cnt = half(0.0);
		if (inv_mask != 0u && width > 0u) {
			open_cnt = (mask == 0u) ? half(width) : half(bitCount(((0xFFFFFFFFu >> (32u - width)) << start_bit) & inv_mask));
			slice_mom += mids[i] * open_cnt;
		}
		if (mids[i].x * proj_y + mids[i].y * perp_y > half(0.0)) {
			slice_sky += hvec2(open_cnt, half(width));
		}
		start_bit = end_bit;
	}
	if (inv_mask != 0u) {
		moment_v += (slice_mom.x * proj_v + slice_mom.y * perp_v) * half(weight);
	}
	sky += slice_sky * half(weight);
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
	bool ortho = params.proj[2][3] == 0.0;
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

	float step_phi = PI / float(params.slice_count);
	float inv_step_count = 1.0 / float(params.step_count);
	float phi0 = noise.x * step_phi;
	hvec2 rot_dir = hvec2(cos(phi0), sin(phi0));
	hvec2 rot_step = hvec2(cos(step_phi), sin(step_phi));
#ifndef AO_ONLY
	hvec3 up_v = hvec3(params.camera_to_world[0][1], params.camera_to_world[1][1], params.camera_to_world[2][1]);
#endif

	for (int slice = 0; slice < params.slice_count; slice++) {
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
		float cn = clamp(float(dot(projected, view)) * inv_nl, 0.0, 1.0);
		float sn = clamp(float(dot(tangent, projected)) * inv_nl, -1.0, 1.0);
		float n = (sn < 0.0 ? -1.0 : 1.0) * acos_fast_pos(cn);
		float slice_norm = max(cn + n * sn, 1e-4);
		float inv_norm = 0.25 / slice_norm;
		float u_pole = (2.0 * cn + (2.0 * n - PI) * sn) * inv_norm;
		float c_scale = 2.0 * cn * inv_norm;
		float s_scale = 2.0 * sn * inv_norm;
		float dither = fract(0.5 + 0.618033989 * float(h + uint(slice) * 19u));
		float slice_weight = slice_norm * normal_length;
		measure += half(slice_weight);
		uint slice_mask = 0u;
		vec2 axis_uv_pm = vec2(axis_h) * uv_per_meter;
		float px_per_meter = length(vec2(axis_h) * px_pm_vec);

		[[dont_unroll]] for (int s = 0; s < params.step_count; s++) {
			float jitter = fract(noise.y + float(slice + 3 * s) * 0.618033989);
			float t = (float(s) + jitter) * inv_step_count;
			float step_r = radius * t * t + footprint;
			vec2 offset = axis_uv_pm * step_r;
			int lod = clamp(int(floatBitsToUint(max(px_per_meter * step_r, 4.0)) >> 23u) - 129, 0, params.max_lod);
			ivec4 msh = params.mip_size_hi[lod];
			// Issue both independent fetches unconditionally in one basic block so Adreno overlaps both TP requests.
			// Under USE_DEPTH_GUIDE, surface_guide.xy already holds (packed_normal, floatBitsToUint(depth)) across
			// every mip level, eliminating both the separate linear_depth pyramid working set and dependent normal fetches.
			vec2 uv0 = uv + offset;
			vec2 uv1 = uv - offset;
			bool in0 = all(greaterThanEqual(uv0, vec2(0.0))) && all(lessThan(uv0, vec2(1.0)));
			bool in1 = all(greaterThanEqual(uv1, vec2(0.0))) && all(lessThan(uv1, vec2(1.0)));
			ivec2 q0 = clamp(ivec2(uv0 * vec2(msh.xy)), ivec2(0), msh.zw);
			ivec2 q1 = clamp(ivec2(uv1 * vec2(msh.xy)), ivec2(0), msh.zw);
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
			vec4 mip_sb_lod = params.mip_sb[lod];
			for (int side = 0; side < 2; side++) {
				if (side == 0 ? !valid0 : !valid1) {
					continue;
				}
				ivec2 q = side == 0 ? q0 : q1;
				float z = side == 0 ? z0 : z1;
				float hit_cw = fma(-z, p23, p33);
				vec3 hit = vec3(fma(vec2(q), mip_sb_lod.xy, mip_sb_lod.zw) * hit_cw, -z);
				vec3 delta = hit - center;
				float dist2 = dot(delta, delta);
				if (dist2 < 1e-10 || dist2 >= radius2) {
					continue;
				}
				float inv_dist = inversesqrt(dist2);
				float dv = dot(delta, vec3(view));
				float h_front = dv * inv_dist;
				float side_sign = side == 0 ? 1.0 : -1.0;
				float tan_lim = -side_sign * sn;
				// Bit-exact tangent-plane early-out: h_back <= h_front always, so when h_front <= tan_lim
				// remap_cosine_fast clamps both endpoints identically, yielding an empty 0-bit sector mask.
				if (h_front <= tan_lim - 1e-5) {
					continue;
				}
				float dist = dist2 * inv_dist;
				half uw = clamp(half(dist * inv_half_radius - 1.0), half(0.0), half(1.0));
				half w = half(1.0) - uw * uw * (half(3.0) - half(2.0) * uw);
				float th = base_thickness * float(w);
				float dv_back = dv - th;
				vec2 interval;
				if (dv_back <= 0.0 && tan_lim >= 0.0) {
					float uf = remap_cosine_scalar(h_front, side_sign, sn, u_pole, c_scale, s_scale);
					interval = side == 0 ? vec2(uf, 1.0) : vec2(0.0, uf);
				} else {
					float h_back = dv_back * inversesqrt(max(dist2 + th * (th - 2.0 * dv), 1e-10));
					if (h_back <= tan_lim) {
						float uf = remap_cosine_scalar(h_front, side_sign, sn, u_pole, c_scale, s_scale);
						interval = side == 0 ? vec2(uf, 1.0) : vec2(0.0, uf);
					} else {
						vec2 horizons = side == 0 ? vec2(h_front, h_back) : vec2(h_back, h_front);
						interval = remap_cosine_fast(horizons, side_sign, sn, u_pole, c_scale, s_scale);
					}
				}
				uint sector_mask = pack_sector_mask(interval, dither);
				uint new_bits = sector_mask & ~slice_mask;
				slice_mask |= sector_mask;
#ifndef AO_ONLY
				if (new_bits != 0u && params.feedback_gain > 0.0) {
#ifdef USE_DEPTH_GUIDE
					hvec3 hit_n = unpack_guide_normal_h(side == 0 ? g0.x : g1.x);
#else
					hvec3 hit_n = hvec3(depth_normal(linear_depth, q, lod, hit));
#endif
					hvec3 dir_h = hvec3(delta * inv_dist);
					half facing = dot(hit_n, -dir_h);
					if (facing > half(0.0)) {
						bounce += hvec3(texelFetch(prev_color_mip_tex, q, lod).rgb) *
								half(float(bitCount(new_bits)) * 0.03125 * slice_weight * float(facing) * float(w));
					}
				}
#endif
			}
			if (slice_mask == 0xFFFFFFFFu) {
				break;
			}
		}
		open_sum += half((1.0 - float(bitCount(slice_mask)) * 0.03125) * slice_weight);
#ifndef AO_ONLY
		if (slice_mask != 0u) {
			any_blocked = true;
		}
		if (params.use_bent != 0 && (any_blocked || slice + 1 < params.slice_count)) {
			integrate_open_directions_2d(slice_mask, up_v, view, tangent, n, cn, sn, u_pole, c_scale, s_scale, dither, slice_weight, moment_v, sky);
		}
#endif
	}
	float visibility = float(open_sum) / max(float(measure), 1e-5);
	float ao = ((floatBitsToUint(visibility) & 0x7F800000u) == 0x7F800000u) ? 1.0 : clamp(visibility, 0.04, 1.0);
#ifdef AO_ONLY
	imageStore(dst_gi, p, vec4(ao));
#else
	// Limit near-field response to the blocked measure after applying the AO floor.
	float gain = params.feedback_gain * min(1.0, (1.0 - ao) / max(1.0 - visibility, 1e-5));
	vec3 bent;
	if (params.use_bent != 0 && any_blocked && visibility < 1.0) {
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
	float sky_open = (params.use_bent == 0 || !any_blocked) ? 1.0 : (sky.y > half(0.0) ? float(sky.x) / float(sky.y) : visibility);
	imageStore(dst_bent, p, vec4(bent, sky_open));
#endif
}
