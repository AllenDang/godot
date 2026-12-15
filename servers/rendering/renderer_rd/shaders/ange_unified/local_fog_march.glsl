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
layout(set=0, binding=2) uniform sampler2D csm;
layout(set=0, binding=3) uniform sampler2D cloud_map;
layout(set=0, binding=4) uniform sampler2D terrain_map;
layout(set=0, binding=5) uniform sampler3D noise_tex;
layout(set=0, binding=6) uniform sampler2D depth_tex;
layout(set=0, binding=7, std430) readonly buffer Grid { uint data[]; } zbin_grid;
layout(set=0, binding=9, std430) readonly buffer Volumes { LocalFogVolumeGPU volumes[]; } lfv;
layout(rgba32f, set=0, binding=10) uniform writeonly image2D distances;
layout(set=0, binding=11, std430) readonly buffer Omni { LightData data[]; } omni_lights;
layout(set=0, binding=12, std430) readonly buffer Spot { LightData data[]; } spot_lights;
layout(set=0, binding=13) uniform sampler2DShadow local_shadows;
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
#define LFV_SHADOW(uv) textureLod(csm, uv, 0.0).r
#define LFV_TERRAIN(uv) textureLod(terrain_map, uv, 0.0).r
#define LFV_OMNI_LIGHTS omni_lights.data
#define LFV_SPOT_LIGHTS spot_lights.data
#include "../environment/fog_light_shadow_inc.glsl"
#include "../environment/local_fog_density_inc.glsl"
#include "volume_sun_inc.glsl"
#include "../environment/local_fog_column_inc.glsl"

// An 8x8 half-resolution workgroup covers exactly one 16x16 full-res Z-bin tile.
// Cache the tile's active local lights ONCE cooperatively in on-chip LDS SRAM so
// the 16-step raymarch loop has ZERO private-memory register spilling and ZERO SSBO traffic.
struct SharedLight {
	vec4 pos_inv_r;    // xyz = view-space position, w = inv_radius
	vec4 color_att;    // rgb = color * volumetric_fog_energy, w = attenuation
	vec4 dir_size;     // xyz = spot dir (or omni dp_flip in xy), w = max(0.4, size)
	vec4 cone_shadow;  // x = cone_angle, y = cone_attenuation, z = shadow_opacity, w = shadow_bias
	vec4 atlas_rect;   // xyzw = shadow atlas rect
	mat4 shadow_matrix;
	uint flags;        // bit 0 = is_spot
};

shared uvec2 s_fog_mask;
shared uint s_light_count;
shared uint s_overflow;
shared uint s_packed_ids[16];
shared SharedLight s_lights[16];

hvec3 eval_shared_light(uint li, vec3 pos, vec3 view_ray, float g, vec2 inv_shadow_sz) {
	vec4 pos_ir = s_lights[li].pos_inv_r;
	vec3 delta = pos_ir.xyz - pos;
	float d2 = dot(delta, delta);
	float r2 = d2 * pos_ir.w * pos_ir.w;
	if (r2 >= 1.0) return hvec3(0.0);
	float d = max(sqrt(d2), 0.001);
	vec3 dir = delta / d;
	vec4 col_att = s_lights[li].color_att;
	vec4 dir_sz = s_lights[li].dir_size;
	float fade = 1.0 - r2 * r2;
	float att = (fade * fade) * pow(max(d, dir_sz.w), -col_att.w);
	bool spot = (s_lights[li].flags & 1u) != 0u;
	vec4 cs = s_lights[li].cone_shadow;
	if (spot) {
		float cone = dot(-dir, dir_sz.xyz);
		if (cone <= cs.x) return hvec3(0.0);
		att *= 1.0 - pow(max((1.0 - cone) / max(1.0 - cs.x, 1e-5), 0.0001), cs.y);
	}
	if (cs.z > 0.0) {
		vec4 local = s_lights[li].shadow_matrix * vec4(pos, 1.0);
		vec4 rect = s_lights[li].atlas_rect;
		vec3 uvz;
		if (spot) {
			uvz = local.xyz / local.w;
		} else {
			float ldist = length(local.xyz);
			vec3 n = local.xyz / max(ldist, 1e-6);
			if (n.z >= 0.0) {
				rect.xy += dir_sz.xy;
			}
			uvz = vec3(0.5 + 0.5 * n.xy / (1.0 + abs(n.z)), 1.0 - (ldist - cs.w) * pos_ir.w);
		}
		vec2 uv = clamp(rect.xy + uvz.xy * rect.zw, rect.xy + 0.5 * inv_shadow_sz, rect.xy + rect.zw - 0.5 * inv_shadow_sz);
		float vis = textureLod(local_shadows, vec3(uv, uvz.z + 0.0001), 0.0);
		att *= mix(1.0, vis, cs.z);
	}
	return hvec3(col_att.rgb) * half(att * fog_dual_hg(dot(view_ray, dir), g));
}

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
	vec3 sun_dir = has_sun ? mat3(inv_view) * LFV_SUN.direction : vec3(0.0);
	hvec3 probe_ambient = hvec3(0.006 * texelFetch(weather_probe, ivec2(0), 0).rgb);
	vec2 inv_shadow_sz = s_light_count > 0u ? (1.0 / vec2(textureSize(local_shadows, 0))) : vec2(0.0);

	for (uint w = 0u; w < 2u; ++w) {
		uint bits = mask[w];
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
			float mu = dot(ray, sun_dir);
			float scatter = fog_dual_hg(mu, g);
			scatter += 0.34 * (1.0 - exp(-0.5 * span * medium.x)) * fog_dual_hg(mu, g * g);
			hvec3 sun = has_sun ? hvec3(LFV_SUN.color * (LFV_SUN.energy * scatter * vec3(1.16, 1.02, 0.84))) : hvec3(0.0);

			// Pure-register 16-bit mask of LDS-cached lights intersecting this ray segment [hit.x, hit.y].
			uint active_mask = 0u;
			uint lcount = s_light_count;
			for (uint li = 0u; li < lcount; ++li) {
				vec4 pos_ir = s_lights[li].pos_inv_r;
				if (pos_ir.w <= 0.0) continue;
				float proj_t = clamp(dot(pos_ir.xyz - origin_view, view_ray), hit.x, hit.y);
				vec3 closest = origin_view + view_ray * proj_t - pos_ir.xyz;
				if (dot(closest, closest) * pos_ir.w * pos_ir.w < 1.0) {
					active_mask |= (1u << li);
				}
			}

			float ds = span / float(steps);
			for (int i = 0; i < steps && tr > half(0.002); ++i) {
				float phase = fract(jitter + float(i) * 0.618034);
				float t = hit.x + (float(i) + phase) * ds;
				vec3 world = origin.xyz + ray * t;
				float sigma = lfv_density(o + d * t, world, box, terrain, medium, softness, base, rect, heights.xy);
				if (sigma <= 0.0) continue;
				sigma *= lfv_turbulence(world, noise_phase.xyz, heights.w, fog.wind);
				if (sigma <= 0.0) continue;
				vec3 pos = origin_view + view_ray * t;
				half step_tr = half(exp2(-1.44269504 * sigma * ds));
				hvec3 direct = hvec3(0.0);
				if (has_sun) {
					float visibility = lfv_sun_visibility(pos);
					if (visibility > 0.001) {
						visibility *= unified_plate_transmittance(world, sun_dir, cloud, cloud_origin);
						direct = sun * half(visibility);
					}
				}
				uint lm = active_mask;
				while (lm != 0u) {
					uint li = uint(findLSB(lm));
					lm &= lm - 1u;
					direct += eval_shared_light(li, pos, view_ray, g, inv_shadow_sz);
				}
				if (s_overflow != 0u) {
					uint p_slice = uint(clamp(floor(log2(max(0.05, -pos.z)) * depth_params.x + depth_params.y), 0.0, 63.0));
					uint p_first = zbin_grid.data[128u + 2u * p_slice], p_last = zbin_grid.data[129u + 2u * p_slice];
					uint seen = 0u;
					for (uint lw = 0u; lw < 4u; ++lw) {
						uint lbits = zbin_grid.data[256u + tile * 4u + lw];
						while (lbits != 0u) {
							uint slot = lw * 32u + uint(findLSB(lbits));
							lbits &= lbits - 1u;
							if (seen++ < 16u) continue;
							if (slot < p_first || slot > p_last) continue;
							uint pid = zbin_grid.data[slot];
							if ((pid >> 30u) <= 1u) {
								direct += hvec3(lfv_eval_light(pid, pos, view_ray, g, inv_shadow_sz));
							}
						}
					}
				}
				acc_rad += tr * (half(1.0) - step_tr) * (ambient + albedo * direct);
				tr *= step_tr;
			}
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
		s_light_count = 0u;
		s_overflow = 0u;
		if ((s_fog_mask.x | s_fog_mask.y) != 0u && fog.grid.w > 0u) {
			uint count = 0u;
			for (uint lw = 0u; lw < 4u; ++lw) {
				uint lbits = zbin_grid.data[256u + tile * 4u + lw];
				while (lbits != 0u) {
					uint slot = lw * 32u + uint(findLSB(lbits));
					lbits &= lbits - 1u;
					uint pid = zbin_grid.data[slot];
					uint ltype = pid >> 30u;
					if (ltype > 1u) continue;
					if (count < 16u) {
						s_packed_ids[count++] = pid;
					} else {
						s_overflow = 1u;
					}
				}
			}
			s_light_count = count;
		}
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

	// Lanes 0..s_light_count-1 load compact tile light records cooperatively into on-chip LDS.
	if (lane < s_light_count) {
		uint pid = s_packed_ids[lane];
		bool spot = (pid >> 30u) == 1u;
		uint lid = pid & 0x3fffffffu;
		SharedLight sl;
		if (spot) {
			float vol_e = spot_lights.data[lid].volumetric_fog_energy;
			sl.pos_inv_r = vec4(spot_lights.data[lid].position, vol_e > 0.0 ? spot_lights.data[lid].inv_radius : 0.0);
			sl.color_att = vec4(spot_lights.data[lid].color * vol_e, spot_lights.data[lid].attenuation);
			sl.dir_size = vec4(spot_lights.data[lid].direction, max(0.4, spot_lights.data[lid].size));
			sl.cone_shadow = vec4(spot_lights.data[lid].cone_angle, spot_lights.data[lid].cone_attenuation,
					spot_lights.data[lid].shadow_opacity, spot_lights.data[lid].shadow_bias);
			sl.atlas_rect = spot_lights.data[lid].atlas_rect;
			sl.shadow_matrix = spot_lights.data[lid].shadow_matrix;
			sl.flags = 1u;
		} else {
			float vol_e = omni_lights.data[lid].volumetric_fog_energy;
			sl.pos_inv_r = vec4(omni_lights.data[lid].position, vol_e > 0.0 ? omni_lights.data[lid].inv_radius : 0.0);
			sl.color_att = vec4(omni_lights.data[lid].color * vol_e, omni_lights.data[lid].attenuation);
			sl.dir_size = vec4(omni_lights.data[lid].direction, max(0.4, omni_lights.data[lid].size));
			sl.cone_shadow = vec4(-2.0, 1.0, omni_lights.data[lid].shadow_opacity, omni_lights.data[lid].shadow_bias);
			sl.atlas_rect = omni_lights.data[lid].atlas_rect;
			sl.shadow_matrix = omni_lights.data[lid].shadow_matrix;
			sl.flags = 0u;
		}
		s_lights[lane] = sl;
	}
	barrier();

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
