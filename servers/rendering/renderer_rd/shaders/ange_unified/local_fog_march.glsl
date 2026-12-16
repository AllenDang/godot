#[compute]
#version 450
#VERSION_DEFINES
#include "../half_inc.glsl"
#include "screen_cloud_view_inc.glsl"
#include "../light_data_inc.glsl"
#include "../environment/unified_air_transport_inc.glsl"
#include "../environment/local_fog_volume_inc.glsl"

layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba16f, set=0, binding=0) uniform writeonly image2D radiance;
layout(set=0, binding=1, std140) uniform Sun { DirectionalLightData light; } sun_data;
layout(set=0, binding=2) uniform sampler2DShadow csm;
layout(set=0, binding=3) uniform sampler2D cloud_map;
layout(set=0, binding=4) uniform sampler2D terrain_map;
layout(set=0, binding=5) uniform sampler3D noise_tex;
layout(set=0, binding=6) uniform sampler2D depth_tex;
layout(set=0, binding=7, std430) readonly buffer Grid { uint data[]; } zbin_grid;
layout(set=0, binding=9, std430) readonly buffer Volumes { LocalFogVolumeGPU volumes[]; } lfv;
layout(rgba32f, set=0, binding=10) uniform writeonly image2D distances;
#ifndef LFV_NO_LIGHTS
layout(set=0, binding=11, std430) readonly buffer Omni { LightData data[]; } omni_lights;
#ifndef LFV_OMNI_ONLY
layout(set=0, binding=12, std430) readonly buffer Spot { LightData data[]; } spot_lights;
#endif
layout(set=0, binding=13) uniform sampler2DShadow local_shadows;
#endif
layout(set=0, binding=14) uniform sampler2D weather_probe;
layout(set=0, binding=15) uniform sampler3D curl_tex;
layout(push_constant, std430) uniform Fog {
	uvec4 grid;
	vec4 depth, rect, heights, cloud, cloud_origin, wind;
} fog;

#define CLOUD_SAMPLE(uv) textureLod(cloud_map, uv, 0.0)
#define CLOUD_SIZE textureSize(cloud_map, 0)
#include "../directional_cloud_shadow_inc.glsl"
#define LFV_SUN sun_data.light
#define LFV_NOISE(p) textureLod(noise_tex, p, 0.0)
#define LFV_CURL(p) textureLod(curl_tex, p, 0.0)
#define LFV_SHADOW_COMPARE(uv, ref_z) textureLod(csm, vec3(uv, ref_z), 0.0)
#define LFV_TERRAIN(uv) textureLod(terrain_map, uv, 0.0).r
#if !defined(LFV_NO_LIGHTS) && !defined(LFV_NO_OVERFLOW)
#define LFV_OMNI_LIGHTS omni_lights.data
#define LFV_SPOT_LIGHTS spot_lights.data
#include "../environment/fog_light_shadow_inc.glsl"
#endif
#include "../environment/local_fog_density_inc.glsl"
#include "volume_sun_inc.glsl"
#if !defined(LFV_NO_LIGHTS) && !defined(LFV_NO_OVERFLOW)
#include "../environment/local_fog_column_inc.glsl"
#endif

shared uvec2 s_fog_mask;

#ifndef LFV_NO_LIGHTS
// An 8x8 half-resolution workgroup covers exactly one 16x16 full-res Z-bin tile.
// Cache the tile's active local lights ONCE cooperatively in on-chip LDS SRAM so
// the 16-step raymarch loop has ZERO private-memory register spilling and ZERO SSBO traffic.
struct SharedLight {
	vec4 pos_inv_r;   // xyz = view-space position, w = inv_radius (0 if vol_e <= 0)
	vec4 color_att;   // rgb = color * volumetric_fog_energy, w = attenuation
#ifdef LFV_OMNI_ONLY
	vec4 dp_flip_size_sh; // xy = atlas flip, z = size, w = shadow opacity
	vec4 atlas_rect;
	vec4 sm0; // xyz = rotation column, w = radius squared
	vec4 sm1; // xyz = rotation column, w = inverse radius squared
	vec4 sm2; // xyz = rotation column, w = shadow bias
#else
	vec4 dir_size;    // xyz = spot dir (or omni dp_flip in xy), w = max(0.4, size)
	vec4 cone_shadow; // x = cone_angle, y = cone_attenuation, z = shadow_opacity, w = shadow_bias
	vec4 atlas_rect;  // xyzw = shadow atlas rect
	// Stored as 4 vec4 columns (no mat4/fp16 in shared struct: avoids Adreno 730 QGLC colSize assertion).
	vec4 sm0;
	vec4 sm1;
	vec4 sm2;
	vec4 sm3;
	float r_sq;       // precomputed radius^2 (0 if vol_e <= 0)
	float inv_r_sq;   // precomputed inv_radius * inv_radius
	float inv_om_ca;  // precomputed 1.0 / max(1.0 - cone_angle, 1e-5)
	uint flags;       // bit 0 = is_spot
#endif
};

shared uint s_light_count;
#ifndef LFV_NO_OVERFLOW
shared uint s_overflow;
#endif
shared uint s_packed_ids[16];
shared SharedLight s_lights[16];

hvec3 eval_shared_light(uint li, vec3 pos, vec3 view_ray, float one_p_g2, float two_g, float g_f_scale, vec2 inv_shadow_sz) {
	vec4 pos_ir = s_lights[li].pos_inv_r;
	vec3 delta = pos_ir.xyz - pos;
	float d2 = dot(delta, delta);
#ifdef LFV_OMNI_ONLY
	float r2 = d2 * s_lights[li].sm1.w;
#else
	float r2 = d2 * s_lights[li].inv_r_sq;
#endif
	if (r2 >= 1.0) return hvec3(0.0);
	float inv_d = inversesqrt(max(d2, 1e-6));
	vec3 dir = delta * inv_d;
#ifdef LFV_OMNI_ONLY
	vec4 dir_sz = s_lights[li].dp_flip_size_sh;
	const float spot_mul = 1.0;
#else
	bool spot = (s_lights[li].flags & 1u) != 0u;
	vec4 dir_sz = s_lights[li].dir_size;
	vec4 cs = s_lights[li].cone_shadow;
	float spot_mul = 1.0;
	if (spot) {
		// Reject outside spotlight cone BEFORE falloff/exp2/log2 work.
		float cone = dot(-dir, dir_sz.xyz);
		float ca = cs.x;
		if (cone <= ca) return hvec3(0.0);
		spot_mul = 1.0 - exp2(cs.y * log2(max((1.0 - cone) * s_lights[li].inv_om_ca, 0.0001)));
	}
#endif
	float d = d2 * inv_d;
	vec4 col_att = s_lights[li].color_att;
	float fade = 1.0 - r2 * r2;
#ifdef LFV_OMNI_ONLY
	float dm = max(d, dir_sz.z);
#else
	float dm = max(d, dir_sz.w);
#endif
	float att_exp = col_att.w;
	float falloff = (att_exp == 2.0) ? (1.0 / (dm * dm)) : ((att_exp == 1.0) ? (1.0 / dm) : exp2(-att_exp * log2(dm)));
	float att = (fade * fade) * falloff * spot_mul;
	if (att <= 1e-4) return hvec3(0.0);
#ifdef LFV_OMNI_ONLY
	float sh_op = dir_sz.w;
#else
	float sh_op = cs.z;
#endif
	if (sh_op > 0.0) {
		vec4 rect = s_lights[li].atlas_rect;
		vec3 uvz;
#ifndef LFV_OMNI_ONLY
		if (spot) {
			vec4 local = s_lights[li].sm0 * pos.x + s_lights[li].sm1 * pos.y + s_lights[li].sm2 * pos.z + s_lights[li].sm3;
			uvz = local.xyz / local.w;
		} else
#endif
		{
			// LightStorage builds omni shadow_matrix = (inv_view * light_xform)^-1, so
			// M * [pos, 1] === mat3(M) * (pos - lpos) === mat3(M) * (-delta) (9 FMAs vs 16).
			vec3 local_xyz = s_lights[li].sm0.xyz * (-delta.x) + s_lights[li].sm1.xyz * (-delta.y) + s_lights[li].sm2.xyz * (-delta.z);
			float ldist2 = dot(local_xyz, local_xyz);
			float inv_ldist = inversesqrt(max(ldist2, 1e-12));
			float ldist = ldist2 * inv_ldist;
			vec3 n = local_xyz * inv_ldist;
			if (n.z >= 0.0) {
				rect.xy += dir_sz.xy;
			}
#ifdef LFV_OMNI_ONLY
			uvz = vec3(0.5 + 0.5 * n.xy / (1.0 + abs(n.z)), 1.0 - (ldist - s_lights[li].sm2.w) * pos_ir.w);
#else
			uvz = vec3(0.5 + 0.5 * n.xy / (1.0 + abs(n.z)), 1.0 - (ldist - cs.w) * pos_ir.w);
#endif
		}
		vec2 uv = clamp(rect.xy + uvz.xy * rect.zw, rect.xy + 0.5 * inv_shadow_sz, rect.xy + rect.zw - 0.5 * inv_shadow_sz);
		float vis = textureLod(local_shadows, vec3(uv, uvz.z + 0.0001), 0.0);
		att *= mix(1.0, vis, sh_op);
		if (att <= 1e-4) return hvec3(0.0);
	}
	float c = clamp(dot(view_ray, dir), -1.0, 1.0);
	float rf = inversesqrt(max(one_p_g2 - two_g * c, 1e-6));
	float rb = inversesqrt(max(1.0625 + 0.5 * c, 1e-6));
	float phase = g_f_scale * (rf * rf * rf) + (0.14 * 0.9375 / (4.0 * 3.141592653589793)) * (rb * rb * rb);
	return hvec3(col_att.rgb * (att * phase));
}
#endif

AirSegment integrate_volumes(uvec2 pixel, uint tile, uint prefix_offset, vec4 depth_params,
		bool has_sun, vec4 cloud, vec4 cloud_origin, vec4 rect, vec4 heights,
		vec3 vertex, vec3 origin_view, mat4 inv_view) {
	uvec2 mask = s_fog_mask;
	uint slice = uint(clamp(floor(log2(max(0.05, -vertex.z)) * depth_params.x + depth_params.y), 0.0, 63.0));
	uint prefix = zbin_grid.data[prefix_offset + slice];
	if (prefix < 32u) mask &= uvec2((1u << prefix) - 1u, 0u);
	else if (prefix < 64u) mask.y &= (1u << (prefix - 32u)) - 1u;
	if ((mask.x | mask.y) == 0u) {
		return air_identity();
	}

	float dist = length(vertex - origin_view);
	vec3 view_ray = (vertex - origin_view) / max(dist, 1e-10);
	vec3 ray = mat3(inv_view) * view_ray;
	vec4 origin = inv_view * vec4(origin_view, 1.0);
	int steps = int(heights.z);
	float jitter = fract(52.9829189 * fract(dot(vec2(pixel) + 5.588238 * view.settings.w, vec2(0.06711056, 0.00583715))));
	hvec3 acc_rad = hvec3(0.0);
	half tr = half(1.0);
	bool eval_sun = has_sun && (LFV_SUN.energy > 1e-4);
	vec3 sun_dir = eval_sun ? mat3(inv_view) * LFV_SUN.direction : vec3(0.0);
	hvec3 probe_ambient = hvec3(0.006 * texelFetch(weather_probe, ivec2(0), 0).rgb);
#ifndef LFV_NO_LIGHTS
	vec2 inv_shadow_sz = s_light_count > 0u ? (1.0 / vec2(textureSize(local_shadows, 0))) : vec2(0.0);
#endif

	for (uint w = 0u; w < 2u; ++w) {
		uint bits = (w == 0u) ? mask.x : mask.y;
		while (bits != 0u && tr > half(0.002)) {
			uint index = w * 32u + uint(findLSB(bits));
			bits &= bits - 1u;
			// Unpack geometry & medium fields immediately so row0..2 die before the step loop.
			vec3 o, d;
			uvec4 packed;
			vec4 noise_phase;
			{
				LocalFogVolumeGPU v = lfv.volumes[index];
				o = vec3(dot(v.row0, origin), dot(v.row1, origin), dot(v.row2, origin));
				d = vec3(dot(v.row0.xyz, ray), dot(v.row1.xyz, ray), dot(v.row2.xyz, ray));
				packed = v.packed;
				noise_phase = v.noise_phase;
			}
			bool box = (packed.y & (1u << 24)) != 0u;
			vec2 hit = lfv_interval(o, d, dist, box);
			if (hit.y <= hit.x) continue;
			float span = hit.y - hit.x;
			vec2 medium = unpackHalf2x16(packed.x);
			float softness = float((packed.y >> 16u) & 255u) / 255.0;
			float base = unpackHalf2x16(packed.y).x;
			bool terrain = (packed.y & (1u << 25)) != 0u;
			hvec3 ambient = hvec3(0.24 * lfv_unpack_rgb(packed.z)) + probe_ambient;
			hvec3 albedo = hvec3(lfv_unpack_rgb(packed.w));
			float g = noise_phase.w;
			hvec3 sun = hvec3(0.0);
			if (eval_sun) {
				float mu = dot(ray, sun_dir);
				float scatter = fog_dual_hg(mu, g);
				scatter += 0.34 * (1.0 - exp2(-0.72134752 * span * medium.x)) * fog_dual_hg(mu, g * g);
				sun = hvec3(LFV_SUN.color * (LFV_SUN.energy * scatter * vec3(1.16, 1.02, 0.84)));
			}

			float ds = span / float(steps);
			bool vol_sun_shadow = eval_sun && LFV_SUN.shadow_opacity > 0.0;
			bool vol_sun_c0 = false;
			if (vol_sun_shadow) {
				float za = -(origin_view.z + view_ray.z * hit.x);
				float zb = -(origin_view.z + view_ray.z * hit.y);
				if (min(za, zb) >= LFV_SUN.shadow_split_offsets.w) {
					vol_sun_shadow = false;
				} else if (max(za, zb) < LFV_SUN.shadow_split_offsets.x) {
					vol_sun_c0 = true;
				}
			}

#ifndef LFV_NO_LIGHTS
			// Exact 4-quarter per-step 16-bit light masks (uvec2 = +1 VGPR):
			// power-of-2 quarter size avoids integer division in the inner raymarch loop.
			int q_shift = (steps <= 4) ? 0 : ((steps <= 8) ? 1 : ((steps <= 16) ? 2 : 3));
			float inv_q_dt = 1.0 / (float(1 << q_shift) * ds);
			uvec2 active_q = uvec2(0u);
			uint lcount = s_light_count;
			for (uint li = 0u; li < lcount; ++li) {
#ifdef LFV_OMNI_ONLY
				float r_sq = s_lights[li].sm0.w;
#else
				float r_sq = s_lights[li].r_sq;
#endif
				if (r_sq <= 0.0) continue;
				vec3 oc = origin_view - s_lights[li].pos_inv_r.xyz;
				float oc2 = dot(oc, oc);
				float b = dot(oc, view_ray);
				float disc = b * b - (oc2 - r_sq);
				if (disc <= 0.0) continue;
				float s = sqrt(disc);
				float t0 = max(hit.x, -b - s);
				float t1 = min(hit.y, -b + s);
				if (t0 >= t1) continue;
#ifndef LFV_OMNI_ONLY
				if ((s_lights[li].flags & 1u) != 0u) {
					float ca = float(s_lights[li].cone_shadow.x);
					if (ca > 0.0) {
						vec3 ldir = vec3(s_lights[li].dir_size.xyz);
						float oc_d = dot(oc, ldir);
						float v_d = dot(view_ray, ldir);
						float p0 = oc_d + t0 * v_d;
						float p1 = oc_d + t1 * v_d;
						if (p0 <= 0.0 && p1 <= 0.0) continue;
						if (p0 < 0.0) t0 = max(t0, -oc_d / v_d);
						else if (p1 < 0.0) t1 = min(t1, -oc_d / v_d);
						if (t0 >= t1) continue;
						float ca2 = ca * ca;
						float A = v_d * v_d - ca2;
						float B = oc_d * v_d - ca2 * b;
						float C = oc_d * oc_d - ca2 * oc2;
						if (A < -1e-7) {
							float qd = B * B - A * C;
							if (qd <= 0.0) continue;
							float qs = sqrt(qd);
							float inv_A = 1.0 / A;
							t0 = max(t0, (-B + qs) * inv_A);
							t1 = min(t1, (-B - qs) * inv_A);
						} else if (A > 1e-7) {
							float f0 = (A * t0 + 2.0 * B) * t0 + C;
							float f1 = (A * t1 + 2.0 * B) * t1 + C;
							if (f0 <= 0.0 && f1 <= 0.0) continue;
							if (f0 > 0.0 && f1 <= 0.0) {
								float qs = sqrt(max(B * B - A * C, 0.0));
								t1 = min(t1, (-B - qs) / A);
							} else if (f0 <= 0.0 && f1 > 0.0) {
								float qs = sqrt(max(B * B - A * C, 0.0));
								t0 = max(t0, (-B + qs) / A);
							}
						} else {
							float f0 = 2.0 * B * t0 + C;
							float f1 = 2.0 * B * t1 + C;
							if (f0 <= 0.0 && f1 <= 0.0) continue;
							if (f0 < 0.0) t0 = max(t0, -0.5 * C / B);
							else if (f1 < 0.0) t1 = min(t1, -0.5 * C / B);
						}
						if (t0 >= t1) continue;
					}
				}
#endif
				int q0 = clamp(int(floor((t0 - hit.x - 1e-3) * inv_q_dt)), 0, 3);
				int q1 = clamp(int(floor((t1 - hit.x + 1e-3) * inv_q_dt)), 0, 3);
				uint bit = 1u << li;
				if (q0 == 0) active_q.x |= bit;
				if (q0 <= 1 && q1 >= 1) active_q.x |= (bit << 16u);
				if (q0 <= 2 && q1 >= 2) active_q.y |= bit;
				if (q1 >= 3) active_q.y |= (bit << 16u);
			}
			float one_p_g2 = 1.0 + g * g;
			float two_g = 2.0 * g;
			float g_f_scale = (0.86 / (4.0 * 3.141592653589793)) * (1.0 - g * g);
#endif

			// Hoist step-invariant turbulence wind & scale once per volume (omit turb_wind_phase to save 3 VGPRs).
			float turb_strength = noise_phase.x;
			float turb_inv_scale = noise_phase.y * (1.0 / 24.0);
			vec3 turb_wind = vec3(0.83, 0.055, 0.43) * (heights.w * noise_phase.z);
			if (fog.wind.w > 0.0) turb_wind.xz = fog.wind.xy * noise_phase.z * 0.22;

#if !defined(LFV_NO_LIGHTS) && !defined(LFV_NO_OVERFLOW)
			half tr_start = tr;
#endif
			for (int i = 0; i < steps && tr > half(0.002); ++i) {
				float phase = fract(jitter + float(i) * 0.618034);
				float t = hit.x + (float(i) + phase) * ds;
				vec3 world = origin.xyz + ray * t;
				float sigma = lfv_density(o + d * t, world, box, terrain, medium, softness, base, rect, heights.xy);
				// Max turbulence multiplier is 2.15; skip 3D curl+noise+shadow fetches when optical depth <= 1e-5 (<0.1 LSB).
				if (sigma * ds <= 4.65e-6) continue;
				sigma *= lfv_turbulence_pre(world, turb_strength, turb_inv_scale, turb_wind);
				if (sigma * ds <= 1e-5) continue;
				vec3 pos = origin_view + view_ray * t;
				half step_tr = half(exp2(-1.44269504 * sigma * ds));
				hvec3 direct = hvec3(0.0);
				if (eval_sun) {
					float visibility = 1.0;
					if (vol_sun_shadow) {
						if (vol_sun_c0) {
							vec3 uvz = (LFV_SUN.shadow_matrix1 * vec4(pos, 1.0)).xyz;
							visibility = mix(1.0, LFV_SHADOW_COMPARE(uvz.xy, uvz.z + 0.0001), LFV_SUN.shadow_opacity);
						} else {
							visibility = lfv_sun_visibility(pos);
						}
					}
					if (visibility > 0.001) {
						if (cloud.x >= 0.5) {
							visibility *= unified_plate_transmittance(world, sun_dir, cloud, cloud_origin);
						}
						direct = sun * half(visibility);
					}
				}
#ifndef LFV_NO_LIGHTS
				int q = min(i >> q_shift, 3);
				uint lm = (((q & 2) == 0 ? active_q.x : active_q.y) >> ((q & 1) * 16)) & 0xFFFFu;
				while (lm != 0u) {
					uint li = uint(findLSB(lm));
					lm &= lm - 1u;
					direct += eval_shared_light(li, pos, view_ray, one_p_g2, two_g, g_f_scale, inv_shadow_sz);
				}
#endif
				acc_rad += tr * (half(1.0) - step_tr) * (ambient + albedo * direct);
				tr *= step_tr;
			}
#if !defined(LFV_NO_LIGHTS) && !defined(LFV_NO_OVERFLOW)
			// Rare >16 lights/tile overflow fallback (compiled out in LFV_NO_OVERFLOW variant!).
			if (s_overflow != 0u) {
				half tr_ov = tr_start;
				for (int i = 0; i < steps && tr_ov > half(0.002); ++i) {
					float phase = fract(jitter + float(i) * 0.618034);
					float t = hit.x + (float(i) + phase) * ds;
					vec3 world = origin.xyz + ray * t;
					float sigma = lfv_density(o + d * t, world, box, terrain, medium, softness, base, rect, heights.xy);
					if (sigma * ds <= 4.65e-6) continue;
					sigma *= lfv_turbulence_pre(world, turb_strength, turb_inv_scale, turb_wind);
					if (sigma * ds <= 1e-5) continue;
					vec3 pos = origin_view + view_ray * t;
					half step_tr = half(exp2(-1.44269504 * sigma * ds));
					uint p_slice = uint(clamp(floor(log2(max(0.05, -pos.z)) * depth_params.x + depth_params.y), 0.0, 63.0));
					uint p_first = zbin_grid.data[128u + 2u * p_slice], p_last = zbin_grid.data[129u + 2u * p_slice];
					uint seen = 0u;
					hvec3 extra = hvec3(0.0);
					for (uint lw = 0u; lw < 4u; ++lw) {
						uint lbits = zbin_grid.data[256u + tile * 4u + lw];
						while (lbits != 0u) {
							uint slot = lw * 32u + uint(findLSB(lbits));
							lbits &= lbits - 1u;
							if (seen++ < 16u) continue;
							if (slot < p_first || slot > p_last) continue;
							uint pid = zbin_grid.data[slot];
							if ((pid >> 30u) <= 1u) {
								extra += hvec3(lfv_eval_light(pid, pos, view_ray, g, inv_shadow_sz));
							}
						}
					}
					acc_rad += tr_ov * (half(1.0) - step_tr) * (albedo * extra);
					tr_ov *= step_tr;
				}
			}
#endif
		}
	}
	return AirSegment(vec3(acc_rad), vec3(tr));
}

void main() {
	ivec2 id = ivec2(gl_GlobalInvocationID.xy);
	ivec2 out_size = imageSize(radiance);
	uint lane = gl_LocalInvocationIndex;

	uvec2 wg_tile = min(uvec2(gl_WorkGroupID.xy), fog.grid.yz - 1u);
	uint tile = wg_tile.y * fog.grid.y + wg_tile.x;
	uint prefix_offset = 256u + fog.grid.y * fog.grid.z * 4u;

	if (lane == 0u) {
		uint faddr = prefix_offset + 64u + 2u * tile;
		s_fog_mask = uvec2(zbin_grid.data[faddr], zbin_grid.data[faddr + 1u]);
#ifndef LFV_NO_LIGHTS
		s_light_count = 0u;
#ifndef LFV_NO_OVERFLOW
		s_overflow = 0u;
#endif
		if ((s_fog_mask.x | s_fog_mask.y) != 0u && fog.grid.w > 0u) {
			uint count = 0u;
			for (uint lw = 0u; lw < 4u; ++lw) {
				uint lbits = zbin_grid.data[256u + tile * 4u + lw];
				while (lbits != 0u) {
					uint slot = lw * 32u + uint(findLSB(lbits));
					lbits &= lbits - 1u;
					uint pid = zbin_grid.data[slot];
					uint ltype = pid >> 30u;
#ifdef LFV_OMNI_ONLY
					if (ltype != 0u) continue;
					float ve = omni_lights.data[pid].volumetric_fog_energy;
#else
					if (ltype > 1u) continue;
					uint lid = pid & 0x3fffffffu;
					float ve = (ltype == 1u) ? spot_lights.data[lid].volumetric_fog_energy : omni_lights.data[lid].volumetric_fog_energy;
#endif
					if (ve <= 0.0) continue;
					if (count < 16u) {
						s_packed_ids[count++] = pid;
					}
#ifndef LFV_NO_OVERFLOW
					else {
						s_overflow = 1u;
					}
#endif
				}
			}
			s_light_count = count;
		}
#endif
	}
	barrier();

	// Entire 8x8 workgroup skips depth fetches & camera_ray uniformly when tile has zero fog.
	if ((s_fog_mask.x | s_fog_mask.y) == 0u) {
		if (all(lessThan(id, out_size))) {
			imageStore(radiance, id, vec4(0.0, 0.0, 0.0, 1.0));
			imageStore(distances, id, vec4(0.0));
		}
		return;
	}

#ifndef LFV_NO_LIGHTS
	// Lanes 0..s_light_count-1 load compact tile light records cooperatively into on-chip LDS.
	if (lane < s_light_count) {
		uint pid = s_packed_ids[lane];
#ifdef LFV_OMNI_ONLY
		// The tile scan kept only type-zero IDs, so pid is the omni index.
		float vol_e = omni_lights.data[pid].volumetric_fog_energy;
		float inv_r = omni_lights.data[pid].inv_radius;
		mat4 sm = omni_lights.data[pid].shadow_matrix;
		SharedLight sl;
		sl.pos_inv_r = vec4(omni_lights.data[pid].position, inv_r);
		sl.color_att = vec4(omni_lights.data[pid].color * vol_e, omni_lights.data[pid].attenuation);
		sl.dp_flip_size_sh = vec4(omni_lights.data[pid].direction.xy, max(0.4, omni_lights.data[pid].size), omni_lights.data[pid].shadow_opacity);
		sl.atlas_rect = omni_lights.data[pid].atlas_rect;
		sl.sm0 = vec4(sm[0].xyz, inv_r > 0.0 ? 1.0 / (inv_r * inv_r) : 0.0);
		sl.sm1 = vec4(sm[1].xyz, inv_r * inv_r);
		sl.sm2 = vec4(sm[2].xyz, omni_lights.data[pid].shadow_bias);
#else
		bool spot = (pid >> 30u) == 1u;
		uint lid = pid & 0x3fffffffu;
		SharedLight sl;
		if (spot) {
			float vol_e = spot_lights.data[lid].volumetric_fog_energy;
			float inv_r = vol_e > 0.0 ? spot_lights.data[lid].inv_radius : 0.0;
			vec3 lpos = spot_lights.data[lid].position;
			vec3 ldir = spot_lights.data[lid].direction;
			float ca = spot_lights.data[lid].cone_angle;
			sl.pos_inv_r = vec4(lpos, inv_r);
			sl.inv_r_sq = inv_r * inv_r;
			sl.r_sq = (inv_r > 0.0) ? (1.0 / sl.inv_r_sq) : 0.0;
			sl.color_att = vec4(spot_lights.data[lid].color * vol_e, spot_lights.data[lid].attenuation);
			sl.dir_size = vec4(ldir, max(0.4, spot_lights.data[lid].size));
			sl.cone_shadow = vec4(ca, spot_lights.data[lid].cone_attenuation,
					spot_lights.data[lid].shadow_opacity, spot_lights.data[lid].shadow_bias);
			sl.atlas_rect = spot_lights.data[lid].atlas_rect;
			mat4 sm = spot_lights.data[lid].shadow_matrix;
			sl.sm0 = sm[0];
			sl.sm1 = sm[1];
			sl.sm2 = sm[2];
			sl.sm3 = sm[3];
			sl.inv_om_ca = 1.0 / max(1.0 - ca, 1e-5);
			sl.flags = 1u;
		} else {
			float vol_e = omni_lights.data[lid].volumetric_fog_energy;
			float inv_r = vol_e > 0.0 ? omni_lights.data[lid].inv_radius : 0.0;
			vec3 lpos = omni_lights.data[lid].position;
			sl.pos_inv_r = vec4(lpos, inv_r);
			sl.inv_r_sq = inv_r * inv_r;
			sl.r_sq = (inv_r > 0.0) ? (1.0 / sl.inv_r_sq) : 0.0;
			sl.color_att = vec4(omni_lights.data[lid].color * vol_e, omni_lights.data[lid].attenuation);
			sl.dir_size = vec4(omni_lights.data[lid].direction, max(0.4, omni_lights.data[lid].size));
			sl.cone_shadow = vec4(-2.0, 1.0, omni_lights.data[lid].shadow_opacity, omni_lights.data[lid].shadow_bias);
			sl.atlas_rect = omni_lights.data[lid].atlas_rect;
			mat4 sm = omni_lights.data[lid].shadow_matrix;
			sl.sm0 = sm[0];
			sl.sm1 = sm[1];
			sl.sm2 = sm[2];
			sl.sm3 = sm[3];
			sl.inv_om_ca = 1.0;
			sl.flags = 0u;
		}
#endif
		s_lights[lane] = sl;
	}
	barrier();
#endif

	if (any(greaterThanEqual(id, out_size))) return;
	ivec2 size = textureSize(depth_tex, 0);
	// Interleave near/far representatives to cover both sides of thin geometry.
	float z = 0.0, lo = 1.0, hi = 0.0, sum_z = 0.0;
	ivec2 px = id * 2;
	bool nearest = ((id.x + id.y) & 1) == 0;
	for (int i = 0; i < 4; ++i) {
		ivec2 q = min(id * 2 + ivec2(i & 1, i >> 1), size - 1);
		float d = texelFetch(depth_tex, q, 0).r;
		lo = min(lo, d);
		hi = max(hi, d);
		sum_z += d;
		if (i == 0 || (nearest ? d > z : d < z)) {
			z = d;
			px = q;
		}
	}
	vec2 uv = (vec2(px) + 0.5) / vec2(size);
	// Sample continuous floor planes at the footprint centre. Keep a real
	// near/far sample when the footprint crosses a pillar silhouette.
	if (hi - lo <= 0.025 * hi) {
		uv = min(vec2(id * 2 + 1), vec2(size) - 0.5) / vec2(size);
		z = sum_z * 0.25;
	}
	vec3 eye, ray;
	camera_ray(uv, eye, ray);
	float scene = scene_distance(uv, z, eye);
	mat3 to_view = transpose(mat3(view.camera));
	vec3 origin = to_view * (eye - view.camera[3].xyz);
	AirSegment air = integrate_volumes(uvec2(px), tile, prefix_offset, fog.depth,
			fog.grid.x != 0u, fog.cloud, fog.cloud_origin, fog.rect, fog.heights,
			origin + to_view * ray * scene, origin, view.camera);
	imageStore(radiance, id, vec4(min(air.inscatter * view.settings.x, vec3(64000)), air.transmittance.x));
	imageStore(distances, id, vec4(scene, scene, uv));
}
