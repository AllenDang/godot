#[compute]
#version 450
#VERSION_DEFINES
#include "../half_inc.glsl"
#include "../light_data_inc.glsl"
#include "near_volumetric_view_inc.glsl"
layout(set = 0, binding = 1, std140) uniform Sun {
	DirectionalLightData light;
}
sun;
layout(set = 0, binding = 2) uniform sampler2DShadow csm;
layout(set = 0, binding = 3) uniform sampler2D cloud_map;
layout(set = 0, binding = 14) uniform sampler2D weather_probe;
#define CLOUD_SAMPLE(uv) textureLod(cloud_map, uv, 0.0)
#define CLOUD_SIZE textureSize(cloud_map, 0)
#include "../directional_cloud_shadow_inc.glsl"
#undef CLOUD_SIZE
#undef CLOUD_SAMPLE

float sun_visibility(vec3 pos, vec3 world, vec3 world_sun_dir) {
	if (v.screen.w < 1.0) {
		return 1.0;
	}
	float visibility = 1.0;
	float d = -pos.z;
	float sh_op = sun.light.shadow_opacity;
	vec4 splits = sun.light.shadow_split_offsets;
	if (sh_op > 0.0 && d < splits.w) {
		vec3 uvz;
		if (d < splits.x) {
			uvz = mat3(sun.light.shadow_matrix1) * pos + sun.light.shadow_matrix1[3].xyz;
		} else if (d < splits.y) {
			uvz = mat3(sun.light.shadow_matrix2) * pos + sun.light.shadow_matrix2[3].xyz;
		} else if (d < splits.z) {
			uvz = mat3(sun.light.shadow_matrix3) * pos + sun.light.shadow_matrix3[3].xyz;
		} else {
			uvz = mat3(sun.light.shadow_matrix4) * pos + sun.light.shadow_matrix4[3].xyz;
		}
		float hw_pcf = textureLod(csm, vec3(uvz.xy, uvz.z + 0.0001), 0.0);
		visibility = mix(1.0, hw_pcf, sh_op);
	}
	if (visibility <= 0.001) {
		return 0.0;
	}
	if (v.cloud.x >= 0.5) {
		visibility *= unified_plate_transmittance(world, world_sun_dir, v.cloud, v.cloud_origin);
	}
	return visibility;
}
float ign(vec2 pixel) {
	return fract(52.9829189 * fract(dot(pixel, vec2(0.06711056, 0.00583715))));
}

#ifdef QUARTER_SHAFT
layout(local_size_x = 8, local_size_y = 8) in;
layout(rg16f, set = 0, binding = 4) uniform writeonly image2D shafts;
layout(set = 0, binding = 5) uniform sampler2D depth_map;
layout(set = 0, binding = 6) uniform sampler2D previous_shafts;
void main() {
	ivec2 id = ivec2(gl_GlobalInvocationID.xy), size = imageSize(shafts);
	if (any(greaterThanEqual(id, size))) {
		return;
	}
	vec2 uv = (vec2(id) + 0.5) / vec2(size);
	float z = 65000.0;
	if (v.settings.z == 1.0) {
		z = textureLod(depth_map, uv, 0.0).r;
	} else if (v.settings.z == 2.0) {
		// The tile renderer's last resolved reverse-Z buffer supplies the quarter Hi-Z if GI is off.
		ivec2 src_size = textureSize(depth_map, 0);
		float raw = 0.0;
		for (int y = 0; y < 4; ++y) {
			for (int x = 0; x < 4; ++x) {
				raw = max(raw, texelFetch(depth_map, min(id * 4 + ivec2(x, y), src_size - 1), 0).r);
			}
		}
		vec4 p = v.inv_proj * vec4(uv * 2.0 - 1.0, raw, 1);
		if (raw > 0.0) {
			z = -p.z / p.w;
		}
	}
	vec3 o, ray;
	view_ray(uv, o, ray);
	float distance_m = min(max(z, 0.0) / max(-ray.z, 1e-4), 64.0);
	float jitter = ign(vec2(id) + v.wind_time.w);
	vec3 world_sun_dir = mat3(v.camera) * sun.light.direction;
	float sum = 0.0;
	for (int i = 0; i < 8; ++i) {
		vec3 p = o + ray * (float(i) + jitter) * distance_m / 8.0;
		sum += sun_visibility(p, (v.camera * vec4(p, 1)).xyz, world_sun_dir);
	}
	float visibility = sum / 8.0;
	if (v.settings.y < 1.0) {
		vec3 pos = o + ray * min(z, 65000.0) / max(-ray.z, 1e-4);
		vec4 world = v.camera * vec4(pos, 1), clip = v.previous_vp * world;
		vec2 prev_uv = clip.xy / clip.w * 0.5 + 0.5;
		if (clip.w > 0.0 && all(greaterThanEqual(prev_uv, vec2(0))) && all(lessThanEqual(prev_uv, vec2(1)))) {
			vec2 old = textureLod(previous_shafts, prev_uv, 0).rg;
			float prev_z = -(v.previous_view * world).z;
			if (abs(prev_z - old.y) < max(0.5, 0.03 * prev_z)) {
				visibility = mix(clamp(old.x, visibility - 0.125, visibility + 0.125), visibility, v.settings.y);
			}
		}
	}
	float flash = 0.006 * texelFetch(weather_probe, ivec2(0), 0).g;
	imageStore(shafts, id, vec4(mix(1.0, visibility + flash, clamp(v.settings.x, 0.0, 1.0)), clamp(z, 0.0, 65000.0), 0, 0));
}
#else
layout(local_size_x = 8, local_size_y = 4, local_size_z = 4) in;
layout(rgba16f, set = 0, binding = 4) uniform writeonly image3D injection;
layout(set = 0, binding = 5) uniform sampler3D history_map;
layout(set = 0, binding = 6) uniform sampler3D erosion;
layout(set = 0, binding = 7) uniform sampler3D gi_l0;
#ifndef NO_LOCAL_LIGHTS
layout(set = 0, binding = 8, std430) readonly buffer Grid {
	uint data[];
}
zbin_grid;
layout(set = 0, binding = 11, std430) readonly buffer Points {
	LightData data[];
}
points;
layout(set = 0, binding = 12, std430) readonly buffer Spots {
	LightData data[];
}
spots;
layout(set = 0, binding = 13) uniform sampler2DShadow local_shadows;
#endif
layout(set = 0, binding = 15) uniform sampler2D blue_noise;
shared hvec4 neighborhood[128];
#define VOLUME_PCF (v.volume.y >= 64.0)
#ifndef NO_LOCAL_LIGHTS
struct SharedFroxelLight {
	vec4 pos_inv_r;   // xyz = view-space position, w = inv_radius (0 if vol_e <= 0)
	vec4 color_att;   // rgb = color * volumetric_fog_energy, w = attenuation
	vec4 dir_pad;     // xyz = spot dir (or omni dp_flip in xy)
	vec4 cone_shadow; // x = cone_angle, y = cone_attenuation, z = shadow_opacity, w = shadow_bias
	vec4 atlas_rect;  // xyzw = shadow atlas rect
	// Stored as vec4 columns (no mat4/fp16 in shared struct: avoids Adreno 730 QGLC colSize assertion).
	vec4 sm0;
	vec4 sm1;
	vec4 sm2;
#ifndef FROXEL_OMNI_ONLY
	vec4 sm3;
	uint flags;       // bit 0 = is_spot
#endif
	float inv_r_sq;   // precomputed inv_radius * inv_radius
};
shared uint s_wg_bits[4];
shared uint s_light_count;
#ifndef FROXEL_NO_OVERFLOW
shared uint s_overflow;
#endif
shared uint s_packed_ids[16];
shared SharedFroxelLight s_lights[16];
#ifndef FROXEL_NO_OVERFLOW
#define LFV_OMNI_LIGHTS points.data
#define LFV_SPOT_LIGHTS spots.data
#include "../environment/fog_light_shadow_inc.glsl"
#endif

hvec3 eval_shared_froxel_light(uint li, vec3 p, vec3 ray, vec2 inv_shadow_sz) {
	vec4 pos_ir = s_lights[li].pos_inv_r;
	if (pos_ir.w <= 0.0) {
		return hvec3(0.0);
	}
	vec3 delta = pos_ir.xyz - p;
	float d2 = dot(delta, delta);
	float r2 = d2 * s_lights[li].inv_r_sq;
	if (r2 >= 1.0) {
		return hvec3(0.0);
	}
	float inv_dist = inversesqrt(max(d2, 0.0025));
	float dist = d2 * inv_dist;
	float fade = 1.0 - r2 * r2;
	vec4 col_att = s_lights[li].color_att;
	float latt = col_att.w;
	float falloff = (latt == 2.0) ? (1.0 / max(d2, 0.0025)) : ((latt == 1.0) ? inv_dist : exp2(-latt * log2(dist)));
	float attenuation = (fade * fade) * falloff;
	vec3 dir = delta * inv_dist;
	vec4 dir_p = s_lights[li].dir_pad;
	vec4 cs = s_lights[li].cone_shadow;
#ifndef FROXEL_OMNI_ONLY
	bool spot = (s_lights[li].flags & 1u) != 0u;
	if (spot) {
		float cone = dot(-dir, dir_p.xyz);
		float ca = cs.x;
		if (cone <= ca) {
			return hvec3(0.0);
		}
		attenuation *= 1.0 - exp2(cs.y * log2(max((1.0 - cone) / max(1.0 - ca, 1e-5), 0.0001)));
	}
#endif
	if (attenuation <= 1e-4) {
		return hvec3(0.0);
	}
	float sh_op = cs.z;
	if (sh_op > 0.0) {
		vec4 rect = s_lights[li].atlas_rect;
		vec3 uvz;
#ifndef FROXEL_OMNI_ONLY
		if (spot) {
			vec4 local = s_lights[li].sm0 * p.x + s_lights[li].sm1 * p.y + s_lights[li].sm2 * p.z + s_lights[li].sm3;
			uvz = local.xyz / local.w;
		} else
#endif
		{
			vec3 local_xyz = s_lights[li].sm0.xyz * (-delta.x) + s_lights[li].sm1.xyz * (-delta.y) + s_lights[li].sm2.xyz * (-delta.z);
			float ldist2 = dot(local_xyz, local_xyz);
			float inv_ldist = inversesqrt(max(ldist2, 1e-12));
			float ldist = ldist2 * inv_ldist;
			vec3 n = local_xyz * inv_ldist;
			if (n.z >= 0.0) {
				rect.xy += dir_p.xy;
			}
			uvz = vec3(0.5 + 0.5 * n.xy / (1.0 + abs(n.z)), 1.0 - (ldist - cs.w) * pos_ir.w);
		}
		vec2 uv = clamp(rect.xy + uvz.xy * rect.zw, rect.xy + 0.5 * inv_shadow_sz, rect.xy + rect.zw - 0.5 * inv_shadow_sz);
		float vis = textureLod(local_shadows, vec3(uv, uvz.z + 0.0001), 0.0);
		attenuation *= mix(1.0, vis, sh_op);
	}
	return hvec3(col_att.rgb * (attenuation * fog_dual_hg(dot(ray, dir), v.volume.w)));
}

#ifndef FROXEL_NO_OVERFLOW
vec3 local_lighting_overflow(vec2 uv, vec3 p, vec3 ray, vec2 inv_shadow_sz) {
	vec3 result = vec3(0);
	uint tile = tile_index(uv);
	uint slice = uint(clamp(floor(log2(max(-p.z, 0.05)) * v.zbin.x + v.zbin.y), 0.0, 63.0));
	uint first = zbin_grid.data[128u + 2u * slice];
	uint last = zbin_grid.data[129u + 2u * slice];
	if (first > last) {
		return result;
	}
	uint seen = 0u;
	for (uint word = 0u; word < 4u; ++word) {
		uint bits = s_wg_bits[word];
		uint tbits = zbin_grid.data[256u + 4u * tile + word];
		while (bits != 0u) {
			uint slot = 32u * word + uint(findLSB(bits));
			bits &= bits - 1u;
			uint pid = zbin_grid.data[slot];
			uint type = pid >> 30u;
			if (type > 1u) {
				continue;
			}
			if (seen++ < 16u) {
				continue;
			}
			if (slot < first || slot > last || (tbits & (1u << (slot & 31u))) == 0u) {
				continue;
			}
			uint id = pid & 0x3fffffffu;
			bool spot = type == 1u;
			float vol_e = spot ? spots.data[id].volumetric_fog_energy : points.data[id].volumetric_fog_energy;
			if (vol_e <= 0.0) {
				continue;
			}
			vec3 lpos = spot ? spots.data[id].position : points.data[id].position;
			float linv_r = spot ? spots.data[id].inv_radius : points.data[id].inv_radius;
			vec3 delta = lpos - p;
			float d2 = dot(delta, delta);
			float r2 = d2 * linv_r * linv_r;
			if (r2 >= 1.0) {
				continue;
			}
			float inv_dist = inversesqrt(max(d2, 0.0025));
			float dist = d2 * inv_dist;
			float fade = 1.0 - r2 * r2;
			float latt = spot ? spots.data[id].attenuation : points.data[id].attenuation;
			float falloff = (latt == 2.0) ? (1.0 / max(d2, 0.0025)) : ((latt == 1.0) ? inv_dist : exp2(-latt * log2(dist)));
			float attenuation = (fade * fade) * falloff;
			vec3 dir = delta * inv_dist;
			if (spot) {
				float cone = dot(-dir, spots.data[id].direction);
				float ca = spots.data[id].cone_angle;
				if (cone <= ca) {
					continue;
				}
				attenuation *= 1.0 - exp2(spots.data[id].cone_attenuation * log2(max((1.0 - cone) / max(1.0 - ca, 1e-5), 0.0001)));
			}
			if (attenuation <= 1e-4) {
				continue;
			}
			vec3 lcol = spot ? spots.data[id].color : points.data[id].color;
			result += lcol * (attenuation * vol_e * local_shadow_at(id, spot, p, inv_shadow_sz) * fog_dual_hg(dot(ray, dir), v.volume.w));
		}
	}
	return result;
}
#endif
#endif
float halton(uint index, uint base) {
	float value = 0.0, scale = 1.0;
	while (index != 0u) {
		scale /= float(base);
		value += scale * float(index % base);
		index /= base;
	}
	return value;
}
void main() {
#ifdef NO_LOCAL_LIGHTS
	if (v.terrain_rect.w >= 0.0) {
		uvec3 wg = gl_WorkGroupID;
		uvec3 bmin = uvec3(v.terrain_rect.xyz);
		uvec3 bmax = uvec3(uint(v.terrain_rect.w), uint(v.terrain_heights.x), uint(v.terrain_heights.y));
		if (all(greaterThanEqual(wg, bmin)) && all(lessThanEqual(wg, bmax))) {
			return;
		}
	}
	ivec3 raw_id = ivec3(gl_GlobalInvocationID);
#else
	ivec3 wg_ofs = (v.terrain_rect.w >= 0.0) ? (ivec3(v.terrain_rect.xyz) * ivec3(8, 4, 4)) : ivec3(0);
	ivec3 raw_id = ivec3(gl_GlobalInvocationID) + wg_ofs;
#endif
	// Pad the last workgroup with copies of the edge so every lane
	// reaches all workgroup barriers, including rows 90 and 91.
	ivec3 dim = imageSize(injection);
	ivec3 id = min(raw_id, dim - 1);
	uint lane = gl_LocalInvocationIndex;
	float log_far2 = log2(2.0 * v.volume.x);
	float inv_log_far2 = 1.0 / log_far2;
	float slice_log_step = log_far2 / v.volume.y;

	uint frame = uint(v.wind_time.w) % 64u + 1u;
	vec3 jitter;
	if (VOLUME_PCF) {
		float rank = texelFetch(blue_noise, (id.xy + id.z * ivec2(7, 13)) & 31, 0).r;
		jitter = fract(vec3(rank, rank * 2.0, rank * 3.0) + vec3(0.25, 0.75, 0.25) * float(frame & 3u));
	} else {
		jitter = vec3(halton(frame, 2u), halton(frame, 3u), fract(ign(vec2(id.xy)) + halton(frame, 5u)));
	}
	vec2 uv = (vec2(id.xy) + jitter.xy) / vec2(dim.xy);
	vec3 o, ray;
	view_ray(uv, o, ray);
	float a = id.z == 0 ? 0.0 : (0.5 * exp2(float(id.z) * slice_log_step));
	float b = 0.5 * exp2(float(id.z + 1) * slice_log_step);
	float d = mix(a, b, jitter.z);
	vec3 p = o + d * ray;
	vec3 world = mat3(v.camera) * p + v.camera[3].xyz;
	float density = 0.0;
	if (v.fog.control.w > 0.0 && d >= v.fog.density.w) {
		density = v.fog.density.x * exp2(clamp(-1.44269504 * v.fog.density.y * (world.y - v.fog.density.z), -86.0, 57.0));
		if (v.fog.secondary.x > 0.0) {
			density += v.fog.secondary.x * exp2(clamp(-1.44269504 * v.fog.secondary.y * (world.y - v.fog.secondary.z), -86.0, 57.0));
		}
		density *= v.volume.z;
	}

#ifndef NO_LOCAL_LIGHTS
	// Cooperative 128-lane parallel LDS light discovery & cache for lit froxel workgroups.
	if (v.grid.w > 0u) {
		if (lane < 4u) {
			s_wg_bits[lane] = 0u;
		}
		if (lane == 0u) {
			s_light_count = 0u;
#ifndef FROXEL_NO_OVERFLOW
			s_overflow = 0u;
#endif
		}
		barrier();
		if (density > 1e-6) {
			uint slice = uint(clamp(floor(log2(max(-p.z, 0.05)) * v.zbin.x + v.zbin.y), 0.0, 63.0));
			uint first = zbin_grid.data[128u + 2u * slice];
			uint last = zbin_grid.data[129u + 2u * slice];
			if (first <= last) {
				uint tile = tile_index(uv);
				uint w0 = first >> 5u;
				uint w1 = min(last, 127u) >> 5u;
				for (uint word = w0; word <= w1; ++word) {
					uint bits = zbin_grid.data[256u + 4u * tile + word];
					if (word == w0) {
						bits &= (~0u << (first & 31u));
					}
					if (word == w1) {
						uint top_bit = min(last, 127u) & 31u;
						if (top_bit < 31u) {
							bits &= ((1u << (top_bit + 1u)) - 1u);
						}
					}
					if (bits != 0u) {
						atomicOr(s_wg_bits[word], bits);
					}
				}
			}
		}
		barrier();
		if ((s_wg_bits[0] | s_wg_bits[1] | s_wg_bits[2] | s_wg_bits[3]) != 0u) {
			if (lane == 0u) {
				uint count = 0u;
				for (uint word = 0u; word < 4u; ++word) {
					uint bits = s_wg_bits[word];
					while (bits != 0u) {
						uint slot = 32u * word + uint(findLSB(bits));
						bits &= bits - 1u;
						uint pid = zbin_grid.data[slot];
#ifdef FROXEL_OMNI_ONLY
						if ((pid >> 30u) != 0u) {
							continue;
						}
#else
						if ((pid >> 30u) > 1u) {
							continue;
						}
#endif
						if (count < 16u) {
							s_packed_ids[count++] = pid;
						}
#ifndef FROXEL_NO_OVERFLOW
						else {
							s_overflow = 1u;
						}
#endif
					}
				}
				s_light_count = count;
			}
			barrier();
			if (lane < s_light_count) {
				uint pid = s_packed_ids[lane];
				uint lid = pid & 0x3fffffffu;
				SharedFroxelLight sl;
#ifndef FROXEL_OMNI_ONLY
				bool spot = (pid >> 30u) == 1u;
				if (spot) {
					float vol_e = spots.data[lid].volumetric_fog_energy;
					float inv_r = vol_e > 0.0 ? spots.data[lid].inv_radius : 0.0;
					sl.pos_inv_r = vec4(spots.data[lid].position, inv_r);
					sl.color_att = vec4(spots.data[lid].color * vol_e, spots.data[lid].attenuation);
					sl.dir_pad = vec4(spots.data[lid].direction, 0.0);
					sl.cone_shadow = vec4(spots.data[lid].cone_angle, spots.data[lid].cone_attenuation, spots.data[lid].shadow_opacity, spots.data[lid].shadow_bias);
					sl.atlas_rect = spots.data[lid].atlas_rect;
					mat4 sm = spots.data[lid].shadow_matrix;
					sl.sm0 = sm[0];
					sl.sm1 = sm[1];
					sl.sm2 = sm[2];
					sl.sm3 = sm[3];
					sl.inv_r_sq = inv_r * inv_r;
					sl.flags = 1u;
				} else
#endif
				{
					float vol_e = points.data[lid].volumetric_fog_energy;
					float inv_r = vol_e > 0.0 ? points.data[lid].inv_radius : 0.0;
					sl.pos_inv_r = vec4(points.data[lid].position, inv_r);
					sl.color_att = vec4(points.data[lid].color * vol_e, points.data[lid].attenuation);
					sl.dir_pad = vec4(points.data[lid].direction, 0.0);
					sl.cone_shadow = vec4(-2.0, 1.0, points.data[lid].shadow_opacity, points.data[lid].shadow_bias);
					sl.atlas_rect = points.data[lid].atlas_rect;
					mat4 sm = points.data[lid].shadow_matrix;
					sl.sm0 = sm[0];
					sl.sm1 = sm[1];
					sl.sm2 = sm[2];
#ifndef FROXEL_OMNI_ONLY
					sl.sm3 = sm[3];
					sl.flags = 0u;
#endif
					sl.inv_r_sq = inv_r * inv_r;
				}
				s_lights[lane] = sl;
			}
			barrier();
		}
	}
#endif

	vec3 source = vec3(0.0);
	float noisy_density = 0.0;
	if (density > 1e-6) {
		source = v.fog.source.rgb;
		if (v.screen.w > 0.0) {
			vec3 world_sun_dir = mat3(v.camera) * sun.light.direction;
			source += sun.light.color * sun.light.energy * sun_visibility(p, world, world_sun_dir) * fog_dual_hg(dot(ray, sun.light.direction), v.volume.w);
		}
		if (v.settings.w > 0.0) {
			for (int c = 0; c < 3; ++c) {
				vec3 q = (world - v.cascade[c].xyz) * v.cascade[c].w;
				if (v.cascade[c].w > 0.0 && all(greaterThanEqual(q, vec3(0.5))) && all(lessThan(q, vec3(31.5, 15.5, 31.5)))) {
					float multiple_scatter = (1.0 + 0.35 * (1.0 - exp2(-1.44269504 * density * (b - a)))) / (4.0 * 3.14159265);
					source += multiple_scatter * v.settings.w * textureLod(gi_l0, (q + vec3(0, 0, 32 * c)) / vec3(32, 16, 96), 0.0).rgb;
					break;
				}
			}
		}
#ifndef NO_LOCAL_LIGHTS
		if (v.grid.w > 0u) {
			uint lcount = s_light_count;
			if (lcount > 0u) {
				vec2 inv_shadow_sz = v.terrain_heights.zw;
				hvec3 loc = hvec3(0.0);
				for (uint li = 0u; li < lcount; ++li) {
					loc += eval_shared_froxel_light(li, p, ray, inv_shadow_sz);
				}
				source += vec3(loc);
#ifndef FROXEL_NO_OVERFLOW
				if (s_overflow != 0u) {
					source += local_lighting_overflow(uv, p, ray, inv_shadow_sz);
				}
#endif
			}
		}
#endif
		vec3 wind = vec3(v.wind_time.x, 0, v.wind_time.y) * v.wind_time.z;
		vec3 advected = (world - wind) * (1.0 / 24.0);
		float noise = 0.7 * textureLod(erosion, advected, 0.0).r + 0.3 * textureLod(erosion, advected * 2.0, 0.0).r;
		noisy_density = min(density * mix(0.65, 1.35, noise), 65000.0);
		source += 0.006 * texelFetch(weather_probe, ivec2(0), 0).rgb;
	}
	hvec4 sample_value = hvec4(min(source * v.settings.x, vec3(65000.0)), noisy_density);
	neighborhood[lane] = sample_value;
	barrier();
	if (any(greaterThanEqual(raw_id, dim))) return;
	if (v.settings.y < 1.0 && noisy_density > 0.0) {
		vec4 clip = v.previous_vp * vec4(world, 1);
		vec3 previous = mat3(v.previous_view) * world + v.previous_view[3].xyz;
		float depth = v.screen.z > 0.0 ? -previous.z : length(previous);
		vec3 coord = vec3(clip.xy / clip.w * 0.5 + 0.5, clamp(log2(max(depth, 0.5) * 2.0) * inv_log_far2, 0.0, 1.0));
		if (clip.w > 0.0 && previous.z < 0.0 && depth <= v.volume.x && all(greaterThanEqual(coord.xy, vec2(0))) && all(lessThanEqual(coord.xy, vec2(1)))) {
			hvec4 lo = sample_value, hi = sample_value;
			for (uint j = 0u; j < 3u; ++j) {
				uint bit = j == 0u ? 1u : (j == 1u ? 8u : 32u);
				hvec4 nb = neighborhood[lane ^ bit];
				if (nb.a > half(0.0)) {
					lo = min(lo, nb);
					hi = max(hi, nb);
				} else {
					lo.a = min(lo.a, nb.a);
				}
			}
			hvec4 old = hvec4(textureLod(history_map, coord, 0));
			sample_value = mix(clamp(old, lo, hi), sample_value, half(v.settings.y));
		}
	}
	imageStore(injection, id, vec4(sample_value));
}
#endif
