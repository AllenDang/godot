#[compute]
#version 450
#VERSION_DEFINES
#include "../environment/local_fog_volume_inc.glsl"
#include "../environment/unified_air_transport_inc.glsl"
#include "../half_inc.glsl"
#include "../light_data_inc.glsl"
#include "screen_cloud_view_inc.glsl"

layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba16f, set = 0, binding = 0) uniform writeonly image2D radiance;
layout(set = 0, binding = 1, std140) uniform Sun {
	DirectionalLightData light;
}
sun_data;
layout(set = 0, binding = 2) uniform sampler2DShadow csm;
layout(set = 0, binding = 3) uniform sampler2D cloud_map;
layout(set = 0, binding = 4) uniform sampler2D terrain_map;
layout(set = 0, binding = 5) uniform sampler3D noise_tex;
layout(set = 0, binding = 6) uniform sampler2D depth_tex;
layout(set = 0, binding = 7, std430) readonly buffer Grid {
	uint data[];
}
zbin_grid;
layout(set = 0, binding = 9, std430) readonly buffer Volumes {
	LocalFogVolumeGPU volumes[];
}
lfv;
layout(rg32f, set = 0, binding = 10) uniform writeonly image2D distances;
#ifndef LFV_NO_LIGHTS
layout(set = 0, binding = 11, std430) readonly buffer Omni {
	LightData data[];
}
omni_lights;
#ifndef LFV_OMNI_ONLY
layout(set = 0, binding = 12, std430) readonly buffer Spot {
	LightData data[];
}
spot_lights;
#endif
layout(set = 0, binding = 13) uniform sampler2DShadow local_shadows;
#endif
layout(set = 0, binding = 14) uniform sampler2D weather_probe;
layout(set = 0, binding = 15) uniform sampler3D curl_tex;
layout(push_constant, std430) uniform Fog {
	uvec4 grid;
	vec4 depth, rect, heights, cloud, cloud_origin, wind;
	uvec4 light_mask;
}
fog;

#define CLOUD_SAMPLE(uv) textureLod(cloud_map, uv, 0.0)
#define CLOUD_SIZE textureSize(cloud_map, 0)
#ifndef LFV_NO_CLOUD
#ifndef LFV_CLOUD_MODE_2
#define LFV_CLOUD_MODE_1
#endif
#include "../directional_cloud_shadow_inc.glsl"
#endif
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
#ifndef LFV_C0_ONLY
#include "volume_sun_inc.glsl"
#endif
#if !defined(LFV_NO_LIGHTS) && !defined(LFV_NO_OVERFLOW)
#include "../environment/local_fog_column_inc.glsl"
#endif

shared uvec2 s_fog_mask;
shared vec3 s_probe_ambient;

#ifndef LFV_NO_LIGHTS
// An 8x8 half-resolution workgroup covers exactly one 16x16 full-res Z-bin tile.
// Cache the tile's active local lights ONCE cooperatively in on-chip LDS SRAM so
// the 16-step raymarch loop has ZERO private-memory register spilling and ZERO SSBO traffic.
struct SharedLight {
	vec4 pos_inv_r; // xyz = view-space position, w = inv_radius (0 if vol_e <= 0)
	vec4 color_att; // rgb = color * volumetric_fog_energy, w = -0.5 * attenuation
#ifdef LFV_OMNI_ONLY
	vec4 dp_flip_size_sh; // xy = atlas flip, z = signed min size squared (negative for orthonormal), w = shadow opacity
	vec4 atlas_rect;
	vec4 sm0; // xyz = rotation column, w = radius squared
	vec4 sm1; // xyz = rotation column, w = inverse radius squared
	vec4 sm2; // xyz = rotation column, w = biased depth origin
#else
	vec4 dir_size; // xyz = spot dir (or omni dp_flip in xy), w = min size squared
	vec4 cone_shadow; // x = cone_angle, y = cone_attenuation, z = shadow_opacity, w = shadow_bias
	vec4 atlas_rect; // xyzw = shadow atlas rect
	// Stored as 4 vec4 columns (no mat4/fp16 in shared struct: avoids Adreno 730 QGLC colSize assertion).
	vec4 sm0;
	vec4 sm1;
	vec4 sm2;
	vec4 sm3;
	float r_sq; // precomputed radius^2 (0 if vol_e <= 0)
	float inv_r_sq; // precomputed inv_radius * inv_radius
	float inv_om_ca; // precomputed 1.0 / max(1.0 - cone_angle, 1e-5)
	uint flags; // bit 0 = is_spot, bit 1 = orthonormal omni
#endif
};

shared uint s_light_count;
shared vec2 s_inv_shadow_sz;
#ifndef LFV_NO_OVERFLOW
shared uint s_overflow;
#endif
shared uint s_light_slots[16];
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
	if (r2 >= 1.0) {
		return hvec3(0.0);
	}
	vec4 col_att = s_lights[li].color_att;
#ifdef LFV_OMNI_ONLY
	vec4 dir_sz = s_lights[li].dp_flip_size_sh;
	float dm2 = max(d2, abs(dir_sz.z));
	bool rotation = dir_sz.z < 0.0;
	float sh_op = dir_sz.w;
#else
	bool spot = (s_lights[li].flags & 1u) != 0u;
	bool rotation = (s_lights[li].flags & 2u) != 0u;
	vec4 dir_sz = s_lights[li].dir_size;
	vec4 cs = s_lights[li].cone_shadow;
	float dm2 = max(d2, dir_sz.w);
	float sh_op = cs.z;
#endif
	float fade = 1.0 - r2 * r2;
	float neg_half_att = col_att.w;
	float falloff = neg_half_att == -1.0 ? 1.0 / dm2 : (neg_half_att == -0.5 ? inversesqrt(dm2) : exp2(neg_half_att * log2(dm2)));
	float att = (fade * fade) * falloff;
	if (att <= 1e-4) {
		return hvec3(0.0);
	}
	float inv_d = inversesqrt(max(d2, 1e-12));
	vec3 dir = delta * inv_d;
	// Preserve the original 1 mm core for cone and phase evaluation.
	// The shadow projection uses its own 1 um normalization floor.
	vec3 phase_dir = d2 < 1e-6 ? delta * 1000.0 : dir;
#ifndef LFV_OMNI_ONLY
	if (spot) {
		float cone = dot(-phase_dir, dir_sz.xyz);
		if (cone <= cs.x) {
			return hvec3(0.0);
		}
		att *= 1.0 - exp2(cs.y * log2(max((1.0 - cone) * s_lights[li].inv_om_ca, 0.0001)));
		if (att <= 1e-4) {
			return hvec3(0.0);
		}
	}
#endif
	if (sh_op > 0.0) {
		vec4 rect = s_lights[li].atlas_rect;
		vec3 uvz;
#ifndef LFV_OMNI_ONLY
		if (spot) {
			vec4 local = s_lights[li].sm0 * pos.x + s_lights[li].sm1 * pos.y + s_lights[li].sm2 * pos.z + s_lights[li].sm3;
			uvz = local.xyz / local.w;
			uvz.z += 0.0001;
		} else
#endif
		{
			// LightStorage builds omni shadow_matrix = (inv_view * light_xform)^-1, so
			// M * [pos, 1] === mat3(M) * (pos - lpos) === mat3(M) * (-delta) (9 FMAs vs 16).
			mat3 sm = mat3(s_lights[li].sm0.xyz, s_lights[li].sm1.xyz, s_lights[li].sm2.xyz);
			vec3 n;
			float ldist;
			if (rotation) {
				n = sm * (-dir);
				ldist = d2 * inv_d;
			} else {
				vec3 local_xyz = sm * (-delta);
				float ldist2 = dot(local_xyz, local_xyz);
				float inv_ldist = inversesqrt(max(ldist2, 1e-12));
				ldist = ldist2 * inv_ldist;
				n = local_xyz * inv_ldist;
			}
			if (n.z >= 0.0) {
				rect.xy += dir_sz.xy;
			}
			uvz = vec3(0.5 + 0.5 * n.xy / (1.0 + abs(n.z)), s_lights[li].sm2.w - ldist * pos_ir.w);
		}
		vec2 uv = clamp(rect.xy + uvz.xy * rect.zw, rect.xy + 0.5 * inv_shadow_sz, rect.xy + rect.zw - 0.5 * inv_shadow_sz);
		float vis = textureLod(local_shadows, vec3(uv, uvz.z), 0.0);
		att *= mix(1.0, vis, sh_op);
		if (att <= 1e-4) {
			return hvec3(0.0);
		}
	}
	float c = clamp(dot(view_ray, phase_dir), -1.0, 1.0);
	float rf = inversesqrt(max(one_p_g2 - two_g * c, 1e-6));
	float rb = inversesqrt(max(1.0625 + 0.5 * c, 1e-6));
	float phase = g_f_scale * (rf * rf * rf) + (0.14 * 0.9375 / (4.0 * 3.141592653589793)) * (rb * rb * rb);
	return hvec3(col_att.rgb * (att * phase));
}
#endif

shared uint s_min_revz;
#ifdef LFV_CLOUD_MODE_2
// Two bits per volume: nonempty optical depth and a possible height ramp.
// Project once per tile and let each lane check at most one tap per volume.
shared uint s_cloud_flags, s_cloud_first;
shared ivec4 s_cloud_rect[2];
shared float s_cloud_top[2];
shared vec2 s_inv_cloud_size;

void prepare_cloud_footprints() {
	ivec2 size = textureSize(cloud_map, 0);
	s_inv_cloud_size = 1.0 / vec2(size);
	s_cloud_flags = 0u;
	s_cloud_first = 0u;
	s_cloud_rect[0] = ivec4(0);
	s_cloud_rect[1] = ivec4(0);
	uvec2 mask = s_fog_mask;
	int count = bitCount(mask.x) + bitCount(mask.y);
	if (count > 2) {
		s_cloud_flags = 15u;
		return;
	}
	vec3 t = vec3(fog.cloud.y, 0, fog.cloud.w);
	vec3 b = vec3(t.z * fog.cloud_origin.x, fog.cloud_origin.y, -t.x * fog.cloud_origin.x);
	for (int slot = 0; slot < count; ++slot) {
		uint index;
		if (mask.x != 0u) {
			index = uint(findLSB(mask.x));
			mask.x &= mask.x - 1u;
		} else {
			index = 32u + uint(findLSB(mask.y));
			mask.y &= mask.y - 1u;
		}
		if (slot == 0) {
			s_cloud_first = index;
		}
		vec3 lo = lfv.volumes[index].world_min.xyz;
		vec3 hi = lfv.volumes[index].world_max.xyz;
		// Extrema of each signed linear form over the world AABB. Leave
		// room for cancellation when the cloud origin is far from world zero.
		vec3 mag = max(abs(lo), abs(hi));
		vec2 pad = 1e-6 * (1.0 + abs(fog.cloud_origin.zw) + vec2(dot(abs(t), mag), dot(abs(b), mag)) * 0.0001);
		vec2 uv_min = vec2(dot(t, mix(lo, hi, lessThan(t, vec3(0)))), dot(b, mix(lo, hi, lessThan(b, vec3(0))))) * 0.0001 + fog.cloud_origin.zw - pad;
		vec2 uv_max = vec2(dot(t, mix(hi, lo, lessThan(t, vec3(0)))), dot(b, mix(hi, lo, lessThan(b, vec3(0))))) * 0.0001 + fog.cloud_origin.zw + pad;
		// Apply the same half-texel clamp as unified_map_transmittance before
		// expanding to both bilinear taps (even a zero-weight neighbor).
		vec2 edge = 0.5 * s_inv_cloud_size;
		ivec2 first = clamp(ivec2(floor(clamp(uv_min, edge, 1.0 - edge) * vec2(size) - 0.5)), ivec2(0), size - 1);
		ivec2 last = clamp(ivec2(floor(clamp(uv_max, edge, 1.0 - edge) * vec2(size) - 0.5)) + 1, ivec2(0), size - 1);
		ivec2 extent = last - first + 1;
		if (extent.x * extent.y > 64) {
			s_cloud_flags |= 3u << (2 * slot);
		} else {
			s_cloud_rect[slot] = ivec4(first, extent);
			s_cloud_top[slot] = hi.y;
		}
	}
}

void check_cloud_footprints(int lane) {
	uint flags = 0u;
	for (int slot = 0; slot < 2; ++slot) {
		ivec4 r = s_cloud_rect[slot];
		if (lane < r.z * r.w) {
			ivec2 q = r.xy + ivec2(lane % r.z, lane / r.z);
			vec2 optical = texelFetch(cloud_map, q, 0).rg;
			uint bits = (optical.x != 0.0 ? 1u : 0u) | (s_cloud_top[slot] > optical.y - 120.0 ? 2u : 0u);
			flags |= bits << (2 * slot);
		}
	}
	if (flags != 0u) {
		atomicOr(s_cloud_flags, flags);
	}
}
#endif

uvec2 fog_prefix(uvec2 mask, uint offset, uint slice) {
	uint prefix = zbin_grid.data[offset + slice];
	if (prefix < 32u) {
		mask &= uvec2((1u << prefix) - 1u, 0u);
	} else if (prefix < 64u) {
		mask.y &= (1u << (prefix - 32u)) - 1u;
	}
	return mask;
}

uint fog_slice(float z) {
	return uint(clamp(floor(log2(max(0.05, z)) * fog.depth.x + fog.depth.y), 0.0, 63.0));
}

AirSegment integrate_volumes(uvec2 pixel, uint tile, uint prefix_offset,
		bool has_sun, vec4 cloud, vec4 cloud_origin, vec4 rect, vec4 heights,
		vec3 origin_view, vec3 view_ray, float dist) {
	uvec2 mask = fog_prefix(s_fog_mask, prefix_offset, fog_slice(-view_ray.z * dist));
	if ((mask.x | mask.y) == 0u) {
		return air_identity();
	}

	vec3 ray = mat3(view.camera) * view_ray;
	vec4 origin = vec4(view.camera[3].xyz, 1.0);
	if (view.drift.y > 0.5) {
		origin.xyz += mat3(view.camera) * origin_view;
	}
	int steps = int(heights.z);
	float jitter = fract(52.9829189 * fract(dot(vec2(pixel) + 5.588238 * view.settings.w, vec2(0.06711056, 0.00583715))));
	hvec3 acc_rad = hvec3(0.0);
	half tr = half(1.0);
	bool eval_sun = has_sun && (LFV_SUN.energy > 1e-4);
	vec3 sun_dir = eval_sun ? mat3(view.camera) * LFV_SUN.direction : vec3(0.0);
	hvec3 probe_ambient = hvec3(s_probe_ambient);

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
				vec4 x = lfv.volumes[index].row0, y = lfv.volumes[index].row1, z = lfv.volumes[index].row2;
				o = vec3(dot(x, origin), dot(y, origin), dot(z, origin));
				d = vec3(dot(x.xyz, ray), dot(y.xyz, ray), dot(z.xyz, ray));
				packed = lfv.volumes[index].packed;
				noise_phase = lfv.volumes[index].noise_phase;
			}
#ifdef LFV_BOX_ONLY
			const bool box = true;
#else
			bool box = (packed.y & (1u << 24)) != 0u;
#endif
			vec2 hit = lfv_interval(o, d, dist, box);
			if (hit.y <= hit.x) {
				continue;
			}
#ifdef LFV_CLOUD_MODE_2
			uint cloud_flags = (s_cloud_flags >> (index == s_cloud_first ? 0u : 2u)) & 3u;
			if (cloud_flags != 3u) {
				// A poorly conditioned inverse can extend the computed hit beyond
				// the CPU bounds. Only use the certificate for a contained segment.
				vec3 a = origin.xyz + ray * hit.x;
				vec3 b = origin.xyz + ray * hit.y;
				if (any(lessThan(min(a, b), lfv.volumes[index].world_min.xyz)) ||
						any(greaterThan(max(a, b), lfv.volumes[index].world_max.xyz))) {
					cloud_flags = 3u;
				}
			}
#endif
			float span = hit.y - hit.x;
			vec2 medium = unpackHalf2x16(packed.x);
			float softness = float((packed.y >> 16u) & 255u) / 255.0;
			float base = unpackHalf2x16(packed.y).x;
#ifdef LFV_NO_TERRAIN
			const bool terrain = false;
#else
			bool terrain = (packed.y & (1u << 25)) != 0u;
#endif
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
#ifndef LFV_C0_ONLY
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
#endif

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
				if (r_sq <= 0.0) {
					continue;
				}
				vec3 oc = origin_view - s_lights[li].pos_inv_r.xyz;
				float oc2 = dot(oc, oc);
				float b = dot(oc, view_ray);
				float disc = b * b - (oc2 - r_sq);
				if (disc <= 0.0) {
					continue;
				}
				float s = sqrt(disc);
				float t0 = max(hit.x, -b - s);
				float t1 = min(hit.y, -b + s);
				if (t0 >= t1) {
					continue;
				}
#ifndef LFV_OMNI_ONLY
				if ((s_lights[li].flags & 1u) != 0u) {
					float ca = float(s_lights[li].cone_shadow.x);
					if (ca > 0.0) {
						vec3 ldir = vec3(s_lights[li].dir_size.xyz);
						float oc_d = dot(oc, ldir);
						float v_d = dot(view_ray, ldir);
						float p0 = oc_d + t0 * v_d;
						float p1 = oc_d + t1 * v_d;
						if (p0 <= 0.0 && p1 <= 0.0) {
							continue;
						}
						if (p0 < 0.0) {
							t0 = max(t0, -oc_d / v_d);
						} else if (p1 < 0.0) {
							t1 = min(t1, -oc_d / v_d);
						}
						if (t0 >= t1) {
							continue;
						}
						float ca2 = ca * ca;
						float A = v_d * v_d - ca2;
						float B = oc_d * v_d - ca2 * b;
						float C = oc_d * oc_d - ca2 * oc2;
						if (A < -1e-7) {
							float qd = B * B - A * C;
							if (qd <= 0.0) {
								continue;
							}
							float qs = sqrt(qd);
							float inv_A = 1.0 / A;
							t0 = max(t0, (-B + qs) * inv_A);
							t1 = min(t1, (-B - qs) * inv_A);
						} else if (A > 1e-7) {
							float f0 = (A * t0 + 2.0 * B) * t0 + C;
							float f1 = (A * t1 + 2.0 * B) * t1 + C;
							if (f0 <= 0.0 && f1 <= 0.0) {
								continue;
							}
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
							if (f0 <= 0.0 && f1 <= 0.0) {
								continue;
							}
							if (f0 < 0.0) {
								t0 = max(t0, -0.5 * C / B);
							} else if (f1 < 0.0) {
								t1 = min(t1, -0.5 * C / B);
							}
						}
						if (t0 >= t1) {
							continue;
						}
					}
				}
#endif
				int q0 = clamp(int(floor((t0 - hit.x - 1e-3) * inv_q_dt)), 0, 3);
				int q1 = clamp(int(floor((t1 - hit.x + 1e-3) * inv_q_dt)), 0, 3);
				uint bit = 1u << li;
				if (q0 == 0) {
					active_q.x |= bit;
				}
				if (q0 <= 1 && q1 >= 1) {
					active_q.x |= (bit << 16u);
				}
				if (q0 <= 2 && q1 >= 2) {
					active_q.y |= bit;
				}
				if (q1 >= 3) {
					active_q.y |= (bit << 16u);
				}
			}
			float one_p_g2 = 1.0 + g * g;
			float two_g = 2.0 * g;
			float g_f_scale = (0.86 / (4.0 * 3.141592653589793)) * (1.0 - g * g);
#endif

			// Hoist step-invariant turbulence wind & scale once per volume (omit turb_wind_phase to save 3 VGPRs).
			float turb_strength = noise_phase.x;
			float turb_inv_scale = noise_phase.y * (1.0 / 24.0);
			vec3 turb_wind = vec3(0.83, 0.055, 0.43) * (heights.w * noise_phase.z);
			if (fog.wind.w > 0.0) {
				turb_wind.xz = fog.wind.xy * noise_phase.z * 0.22;
			}

#if !defined(LFV_NO_LIGHTS) && !defined(LFV_NO_OVERFLOW)
			half tr_start = tr;
#endif
			for (int i = 0; i < steps && tr > half(0.002); ++i) {
				float phase = fract(jitter + float(i) * 0.618034);
				float t = hit.x + (float(i) + phase) * ds;
				vec3 world = origin.xyz + ray * t;
				float sigma = lfv_density(o + d * t, world, box, terrain, medium, softness, base, rect, heights.xy);
				// Max turbulence multiplier is 2.15; skip 3D curl+noise+shadow fetches when optical depth <= 1e-5 (<0.1 LSB).
				if (sigma * ds <= 4.65e-6) {
					continue;
				}
				sigma *= lfv_turbulence_pre(world, turb_strength, turb_inv_scale, turb_wind);
				if (sigma * ds <= 1e-5) {
					continue;
				}
				vec3 pos = origin_view + view_ray * t;
				half step_tr = half(exp2(-1.44269504 * sigma * ds));
				hvec3 direct = hvec3(0.0);
				if (eval_sun) {
					float visibility = 1.0;
					if (vol_sun_shadow) {
#ifndef LFV_C0_ONLY
						if (!vol_sun_c0) {
							visibility = lfv_sun_visibility(pos);
						} else
#endif
						{
							vec3 uvz = (LFV_SUN.shadow_matrix1 * vec4(pos, 1.0)).xyz;
							visibility = mix(1.0, LFV_SHADOW_COMPARE(uvz.xy, uvz.z + 0.0001), LFV_SUN.shadow_opacity);
						}
					}
					if (visibility > 0.001) {
#ifdef LFV_CLOUD_MODE_2
						if ((cloud_flags & 1u) != 0u) {
							visibility *= unified_map_transmittance(world, cloud, cloud_origin, s_inv_cloud_size, (cloud_flags & 2u) == 0u);
						}
#elif !defined(LFV_NO_CLOUD)
						visibility *= unified_plate_transmittance(world, sun_dir, cloud, cloud_origin);
#endif
						direct = sun * half(visibility);
					}
				}
#ifndef LFV_NO_LIGHTS
				int q = min(i >> q_shift, 3);
				uint lm = (((q & 2) == 0 ? active_q.x : active_q.y) >> ((q & 1) * 16)) & 0xFFFFu;
				while (lm != 0u) {
					uint li = uint(findLSB(lm));
					lm &= lm - 1u;
					direct += eval_shared_light(li, pos, view_ray, one_p_g2, two_g, g_f_scale, s_inv_shadow_sz);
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
					if (sigma * ds <= 4.65e-6) {
						continue;
					}
					sigma *= lfv_turbulence_pre(world, turb_strength, turb_inv_scale, turb_wind);
					if (sigma * ds <= 1e-5) {
						continue;
					}
					vec3 pos = origin_view + view_ray * t;
					half step_tr = half(exp2(-1.44269504 * sigma * ds));
					uint p_slice = fog_slice(-pos.z);
					uint p_first = (zbin_grid.data[128u + p_slice] & 0xffffu), p_last = (zbin_grid.data[128u + p_slice] >> 16u);
					uint seen = 0u;
					hvec3 extra = hvec3(0.0);
					for (uint lw = 0u; lw < ((fog.grid.w + 31u) >> 5u); ++lw) {
						uint lbits = zbin_grid.data[192u + tile * 4u + lw] & fog.light_mask[lw];
						while (lbits != 0u) {
							uint slot = lw * 32u + uint(findLSB(lbits));
							lbits &= lbits - 1u;
							if (seen++ < 16u) {
								continue;
							}
							if (slot < p_first || slot > p_last) {
								continue;
							}
							uint pid = zbin_grid.data[slot];
							if ((pid >> 30u) <= 1u) {
								extra += hvec3(lfv_eval_light(pid, pos, view_ray, g, s_inv_shadow_sz));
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
	ivec2 id = ivec2(gl_GlobalInvocationID.xy) + ivec2(view.spectral.zw);
	bool inside = all(lessThan(id, imageSize(radiance)));
	uint lane = gl_LocalInvocationIndex;
	uvec2 wg_tile = uvec2(id) >> 3u;
	uint tile = wg_tile.y * fog.grid.y + wg_tile.x;
	uint prefix_offset = 192u + fog.grid.y * fog.grid.z * 4u;
	if (lane == 0u) {
		uint faddr = prefix_offset + 64u + 2u * tile;
		s_fog_mask = uvec2(zbin_grid.data[faddr], zbin_grid.data[faddr + 1u]);
		s_min_revz = floatBitsToUint(1.0);
	}
	barrier();
	if ((s_fog_mask.x | s_fog_mask.y) == 0u) {
		if (inside) {
			imageStore(radiance, id, vec4(0, 0, 0, 1));
			imageStore(distances, id, vec4(0));
		}
		return;
	}

	vec2 size = view.spectral.xy;
	ivec2 px = id * 2;
	vec3 origin_view = vec3(0.0), view_ray = vec3(0.0);
	float scene = 0.0;
	if (inside) {
		// Gather order is BL, BR, TR, TL. Preserve row-major tie breaking and
		// the representative used for jitter even for a continuous footprint.
		vec4 d = textureGather(depth_tex, vec2(px + 1) / size).wzxy;
		float lo = min(min(d.x, d.y), min(d.z, d.w));
		float hi = max(max(d.x, d.y), max(d.z, d.w));
		atomicMin(s_min_revz, floatBitsToUint(max(lo, 0.0)));
		float z = ((id.x + id.y) & 1) == 0 ? hi : lo;
		int idx = d.x == z ? 0 : (d.y == z ? 1 : (d.z == z ? 2 : 3));
		px = min(px + ivec2(idx & 1, idx >> 1), ivec2(size) - 1);
		if (hi - lo <= 0.025 * hi) {
			idx = 4;
			z = (d.x + d.y + d.z + d.w) * 0.25;
		}
		vec2 uv = fog_sample_uv(id, size, vec2(1.0, float(idx)));
		vec4 a = view.inv_projection * vec4(uv * 2.0 - 1.0, 1.0, 1.0);
		vec3 near_point = a.xyz / a.w;
		if (view.drift.y > 0.5) {
			origin_view.xy = near_point.xy;
			view_ray.z = -1.0;
		} else {
			view_ray = normalize(near_point);
		}
		scene = scene_distance(uv, z, view.camera[3].xyz + mat3(view.camera) * origin_view);
		imageStore(distances, id, vec4(scene, float(idx), 0, 0));
	}
	barrier();
	if (lane == 0u) {
		s_probe_ambient = 0.006 * texelFetch(weather_probe, ivec2(0), 0).rgb;
		float lo = uintBitsToFloat(s_min_revz);
		// Reverse Z is monotone for the standard perspective and orthographic
		// projections. Keep the next bin at rounding boundaries. Sky, oblique
		// depth planes and singular far planes retain the full mask.
		vec2 zw = view.inv_projection[2].zw * lo + view.inv_projection[3].zw;
		if (lo > 0.0 && zw.y > 0.0 && zw.x < 0.0 &&
				view.inv_projection[0].zw == vec2(0.0) && view.inv_projection[1].zw == vec2(0.0) &&
				view.inv_projection[2].xy == vec2(0.0) && view.inv_projection[2].z >= 0.0 && view.inv_projection[2].w >= 0.0) {
			s_fog_mask = fog_prefix(s_fog_mask, prefix_offset, min(63u, fog_slice(-zw.x / zw.y) + 1u));
		}
#ifdef LFV_CLOUD_MODE_2
		if ((s_fog_mask.x | s_fog_mask.y) != 0u) {
			prepare_cloud_footprints();
		}
#endif
	}
	barrier();
	if ((s_fog_mask.x | s_fog_mask.y) == 0u) {
		if (inside) {
			imageStore(radiance, id, vec4(0, 0, 0, 1));
		}
		return;
	}
#ifdef LFV_CLOUD_MODE_2
	check_cloud_footprints(int(lane));
#endif
#ifndef LFV_NO_LIGHTS
	if (lane == 0u) {
		// The CPU mask uses the same sorted slot order, including overflow.
		uint count = 0u;
		for (uint lw = 0u; lw < ((fog.grid.w + 31u) >> 5u); ++lw) {
			uint bits = zbin_grid.data[192u + tile * 4u + lw] & fog.light_mask[lw];
			while (bits != 0u && count < 16u) {
				s_light_slots[count++] = lw * 32u + uint(findLSB(bits));
				bits &= bits - 1u;
			}
			if (bits != 0u) {
				++count; // One extra slot suffices to signal overflow.
				break;
			}
		}
		s_light_count = min(count, 16u);
		s_inv_shadow_sz = 1.0 / vec2(textureSize(local_shadows, 0));
#ifndef LFV_NO_OVERFLOW
		s_overflow = uint(count > 16u);
#endif
	}
	barrier();
	// Lanes 0..s_light_count-1 load compact tile light records cooperatively into on-chip LDS.
	if (lane < s_light_count) {
		uint pid = zbin_grid.data[s_light_slots[lane]];
		uint lid = pid & 0x3fffffffu;
		SharedLight sl;
#ifndef LFV_OMNI_ONLY
		if ((pid >> 30u) == 1u) {
			float inv_r = spot_lights.data[lid].inv_radius;
			float size = max(0.4, spot_lights.data[lid].size);
			float ca = spot_lights.data[lid].cone_angle;
			sl.pos_inv_r = vec4(spot_lights.data[lid].position, inv_r);
			sl.inv_r_sq = inv_r * inv_r;
			sl.r_sq = (inv_r > 0.0) ? (1.0 / sl.inv_r_sq) : 0.0;
			sl.color_att = vec4(spot_lights.data[lid].color * spot_lights.data[lid].volumetric_fog_energy, -0.5 * spot_lights.data[lid].attenuation);
			sl.dir_size = vec4(spot_lights.data[lid].direction, size * size);
			sl.cone_shadow = vec4(ca, spot_lights.data[lid].cone_attenuation, spot_lights.data[lid].shadow_opacity, 0.0);
			sl.atlas_rect = spot_lights.data[lid].atlas_rect;
			mat4 sm = spot_lights.data[lid].shadow_matrix;
			sl.sm0 = sm[0];
			sl.sm1 = sm[1];
			sl.sm2 = sm[2];
			sl.sm3 = sm[3];
			sl.inv_om_ca = 1.0 / max(1.0 - ca, 1e-5);
			sl.flags = 1u;
		} else
#endif
		{
			float inv_r = omni_lights.data[lid].inv_radius;
			float size = max(0.4, omni_lights.data[lid].size);
			float r_sq = inv_r > 0.0 ? 1.0 / (inv_r * inv_r) : 0.0;
			float opacity = omni_lights.data[lid].shadow_opacity;
			sl.pos_inv_r = vec4(omni_lights.data[lid].position, inv_r);
			sl.color_att = vec4(omni_lights.data[lid].color * omni_lights.data[lid].volumetric_fog_energy, -0.5 * omni_lights.data[lid].attenuation);
			sl.atlas_rect = omni_lights.data[lid].atlas_rect;
			sl.sm0 = vec4(omni_lights.data[lid].shadow_matrix[0].xyz, r_sq);
			sl.sm1 = vec4(omni_lights.data[lid].shadow_matrix[1].xyz, inv_r * inv_r);
			sl.sm2 = vec4(omni_lights.data[lid].shadow_matrix[2].xyz, 1.0001 + omni_lights.data[lid].shadow_bias * inv_r);
			bool rotation = omni_lights.data[lid].shadow_orthonormal != 0u;
#ifdef LFV_OMNI_ONLY
			sl.dp_flip_size_sh = vec4(omni_lights.data[lid].direction.xy, rotation ? -size * size : size * size, opacity);
#else
			sl.dir_size = vec4(omni_lights.data[lid].direction, size * size);
			sl.cone_shadow = vec4(-2.0, 1.0, opacity, 0.0);
			sl.sm3 = vec4(0.0);
			sl.r_sq = r_sq;
			sl.inv_r_sq = inv_r * inv_r;
			sl.inv_om_ca = 1.0;
			sl.flags = rotation ? 2u : 0u;
#endif
		}
		s_lights[lane] = sl;
	}
	barrier();
#elif defined(LFV_CLOUD_MODE_2)
	barrier();
#endif
	if (!inside) {
		return;
	}
	AirSegment air = integrate_volumes(uvec2(px), tile, prefix_offset,
			fog.grid.x != 0u, fog.cloud, fog.cloud_origin, fog.rect, fog.heights,
			origin_view, view_ray, scene);
	imageStore(radiance, id, vec4(min(air.inscatter * view.settings.x, vec3(64000)), air.transmittance.x));
}
