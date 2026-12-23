#[compute]
#version 460
#VERSION_DEFINES
#ifdef WATER_RAY_QUERY
#extension GL_EXT_ray_query : require
#define MAX_VIEWS 2
#include "../light_data_inc.glsl"
#include "../oct_inc.glsl"
#include "../scene_data_inc.glsl"
#endif
#include "gi_screen_common_inc.glsl"
#include "unified_params_inc.glsl"

layout(local_size_x = 8, local_size_y = 8) in;
layout(push_constant, std430) uniform TracePush {
	ivec2 size;
	ivec2 hiz_size;
	int max_lod;
	int sky_max_lod;
	ivec2 shadow_size;
}
pc;
layout(set = 0, binding = 2, std140) uniform Unified {
	AngeUnifiedParams data;
}
unified;
#define ange_unified unified.data
layout(set = 0, binding = 3) uniform sampler2D water_pre_depth;
layout(set = 0, binding = 5) uniform sampler2D water_pre_normal_rough;
layout(set = 0, binding = 6) uniform sampler2D water_hiz;
layout(set = 0, binding = 7) uniform sampler2D water_radiance;
layout(set = 0, binding = 19) uniform sampler2D water_scene_color_full;
layout(set = 0, binding = 20) uniform sampler2D water_lake_ppr;
layout(set = 0, binding = 21) uniform sampler2D scene_exposure;
#ifdef WATER_RAY_QUERY
#ifdef USE_RADIANCE_OCTMAP_ARRAY
layout(set = 0, binding = 8) uniform texture2DArray radiance_octmap;
layout(set = 0, binding = 9) uniform texture2DArray radiance_octmap_next;
#else
layout(set = 0, binding = 8) uniform texture2D radiance_octmap;
layout(set = 0, binding = 9) uniform texture2D radiance_octmap_next;
#endif
layout(set = 0, binding = 10) uniform accelerationStructureEXT water_tlas;
struct InstanceRTData {
	vec4 albedo_roughness;
	vec4 emission_metallic;
};
layout(set = 0, binding = 11, std430) restrict readonly buffer Materials {
	InstanceRTData data[];
}
rt_instances;
layout(set = 0, binding = 14) uniform sampler sky_sampler;
layout(set = 0, binding = 15, std140) uniform CameraData {
	SceneData data;
}
scene_data_block;
layout(set = 0, binding = 16, std140) uniform Sun {
	DirectionalLightData sun;
};
layout(set = 0, binding = 17) uniform sampler2DShadow pssm;
layout(set = 0, binding = 18) uniform sampler3D world_probes;
#define DEFAULT_SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP sky_sampler
#define SKY_RADIANCE_SAMPLE_ONLY
#include "../environment/mobile_fog_transport_inc.glsl"
#else
layout(set = 0, binding = 8) uniform texture2D gi_screen_linear_depth;
layout(set = 0, binding = 9) uniform texture2D gi_surface_radiance;
layout(set = 0, binding = 10) uniform sampler SAMPLER_NEAREST_CLAMP;
layout(set = 0, binding = 11) uniform sampler SAMPLER_LINEAR_CLAMP;
#endif
layout(set = 0, binding = 12, rgba16f) uniform writeonly image2D water_refl_raw;
layout(set = 0, binding = 13, r16f) uniform writeonly image2D water_refl_hit_dist;

#define ANGE_WATER_TRACE
#define ANGE_SAMPLE_WORLD_REFLECTION
#include "gi_voxel_common_inc.glsl"
#ifndef WATER_RAY_QUERY
#include "local_reflection_inc.glsl"
#endif

vec2 water_project(vec3 position) {
	vec4 clip = params.proj * vec4(position, 1.0);
	return clip.xy / clip.w * 0.5 + 0.5;
}

vec3 water_hit_color(vec2 uv, float roughness) {
	// The snapshot is attachment-exposed. The Hi-Z pyramid stores linear radiance.
	float blend = smoothstep(0.06, 0.12, roughness);
	vec3 crisp = vec3(0.0);
	if (blend < 1.0) {
		crisp = textureLod(water_scene_color_full, uv, 0.0).rgb * (params.luminance_multiplier / max(texelFetch(scene_exposure, ivec2(0), 0).r, 1e-6));
	}
	if (blend == 0.0) {
		return crisp;
	}
	float lod = roughness * float(pc.max_lod);
	return mix(crisp, textureLod(water_radiance, uv, lod).rgb, blend);
}

vec4 water_trace(vec3 surface, vec3 bias, vec3 direction, float roughness, int steps, inout float hit_dist) {
	vec3 origin = surface + bias;
	ivec2 size = pc.hiz_size;
	// Project a finite water_dir; march in screen coordinates with perspective-correct
	// depth. Advance to a cell boundary on a miss; on coarse-mip overlap advance analytically
	// to the conservative min-depth plane before descending so sloped surfaces never stall.
	float ray_length = direction.z > 0.0 ? min(160.0, (-origin.z - 0.01) / direction.z) : 160.0;
	if (ray_length <= 0.01) {
		return vec4(0.0);
	}
	vec3 end = origin + ray_length * direction;
	vec2 start_uv = water_project(origin);
	vec2 span = water_project(end) - start_uv;
	float pixels = length(span * vec2(size));
	if (pixels < 1.0) {
		return vec4(0.0);
	}
	vec2 safe_span = mix(span, vec2(1e-7), lessThan(abs(span), vec2(1e-7)));
	vec2 inv_safe_span = 1.0 / safe_span;
	float inv_pixels = 1.0 / pixels;
	bool ortho = params.proj[3][3] > 0.5;
	float inv_oz = ortho ? origin.z : (1.0 / origin.z);
	float inv_ez = ortho ? end.z : (1.0 / end.z);
	float inv_dz = inv_ez - inv_oz;
	float rcp_dz = abs(inv_dz) > 1e-12 ? (1.0 / inv_dz) : 0.0;
	float t = inv_pixels;
	int max_mip = min(pc.max_lod, 5);
	int mip = min(1, max_mip);
	int climb_hold = 0;
	for (int i = 0; i < steps && t < 1.0; ++i) {
		vec2 uv = start_uv + span * t;
		if (any(lessThanEqual(uv, vec2(0.0))) || any(greaterThanEqual(uv, vec2(1.0)))) {
			break;
		}
		vec2 extent = vec2(max(size >> mip, ivec2(1)));
		vec2 cell = floor(uv * extent);
		vec2 next = ((cell + step(vec2(0.0), safe_span)) / extent - uv) * inv_safe_span;
		float exit_t = min(1.0, t + max(0.0, min(next.x, next.y)) + 0.02 * inv_pixels);
		vec2 tt = vec2(t, exit_t);
		vec2 depth = ortho ? -mix(vec2(inv_oz), vec2(inv_ez), tt)
						   : -1.0 / mix(vec2(inv_oz), vec2(inv_ez), tt);
		float z = texelFetch(water_hiz, ivec2(cell), mip).r;
		if (max(depth.x, depth.y) >= z && mip > 0) {
			if (depth.x < z && depth.y > depth.x && rcp_dz != 0.0) {
				// water_hiz stores conservative cell min-depth, so [t, t_plane) is strictly empty.
				float target_inv_z = ortho ? -z : (-1.0 / z);
				float t_plane = (target_inv_z - inv_oz) * rcp_dz;
				t = clamp(t_plane, t, exit_t);
				climb_hold = 1;
			} else {
				climb_hold = 2;
			}
			--mip;
			continue;
		}
		float error = max(0.0, min(depth.x, depth.y) - z);
		float thickness = clamp(z * 0.075, 0.22, 6.0);
		if (max(depth.x, depth.y) >= z && error < thickness) {
			// Refine the interval in perspective-correct water_dir distance.
			float lo = t, hi = max(t, exit_t - 0.021 * inv_pixels);
			for (int b = 0; b < 3; b++) {
				float mid = (lo + hi) * 0.5;
				float d = ortho ? -mix(inv_oz, inv_ez, mid) : -1.0 / mix(inv_oz, inv_ez, mid);
				float scene_z = textureLod(water_hiz, start_uv + span * mid, 0.0).r;
				if (depth.y >= depth.x ? d >= scene_z : d <= scene_z) {
					hi = mid;
				} else {
					lo = mid;
				}
			}
			uv = start_uv + span * hi;
			float travel = ray_length * (ortho ? hi : hi * origin.z / mix(end.z, origin.z, hi));
			hit_dist = length(bias + direction * travel);
			vec2 edge = min(uv, 1.0 - uv);
			float confidence = smoothstep(0.0, 0.07, min(edge.x, edge.y)) * (1.0 - smoothstep(0.0, thickness, error));
			vec3 color = water_hit_color(uv, roughness);
			return vec4(color, confidence);
		}
		t = exit_t;
		if (climb_hold > 0) {
			--climb_hold;
		} else {
			mip = min(mip + 1, max_mip);
		}
	}
	return vec4(0.0);
}

#ifdef WATER_RAY_QUERY
float water_sun_visibility(vec3 view, vec3 normal) {
	float z = -view.z;
	if (sun.shadow_opacity <= 0.0 || z <= 0.0 || z >= sun.shadow_split_offsets.w) {
		return 1.0;
	}
	vec4 splits = sun.shadow_split_offsets;
	int c = z < splits.x ? 0 : (z < splits.y ? 1 : (z < splits.z ? 2 : 3));
	vec4 biased = vec4(view + sun.direction * sun.shadow_bias[c] +
					normal * sun.shadow_normal_bias[c] * (1.0 - abs(dot(normal, sun.direction))),
			1.0);
	vec3 coord;
	if (c == 0) {
		coord = (sun.shadow_matrix1 * biased).xyz;
	} else if (c == 1) {
		coord = (sun.shadow_matrix2 * biased).xyz;
	} else if (c == 2) {
		coord = (sun.shadow_matrix3 * biased).xyz;
	} else {
		coord = (sun.shadow_matrix4 * biased).xyz;
	}
	// A hit outside the camera frustum may project into another cascade or sun.
	vec2 origin = vec2(sun.atlas_tile.x & 65535u, sun.atlas_tile.x >> 16u);
	vec2 extent = vec2(sun.atlas_tile.y & 65535u, sun.atlas_tile.y >> 16u);
	origin += (splits.y == splits.w ? vec2(0, c) : vec2(c & 1, c >> 1)) * extent;
	vec2 texel = coord.xy * vec2(pc.shadow_size) - origin;
	if (coord.z <= 0.0 || coord.z >= 1.0 || any(lessThan(texel, vec2(0.5))) || any(greaterThan(texel, extent - 0.5))) {
		return 1.0;
	}
	float fade = smoothstep(-sun.fade_from, -sun.fade_to, z);
	return mix(1.0, textureLod(pssm, coord, 0.0), sun.shadow_opacity * (1.0 - fade));
}

vec3 water_sky(vec3 water_dir, float roughness) {
	vec3 dir = scene_data_block.data.radiance_inverse_xform * (transpose(mat3(params.camera_to_world)) * water_dir);
#ifdef USE_RADIANCE_OCTMAP_ARRAY
	float layer = roughness * float(pc.sky_max_lod);
	vec3 color = sample_sky_radiance(dir, floor(layer + 0.5), 0.0).rgb;
#else
	vec3 color = sample_sky_radiance(dir, 0.0, roughness * float(pc.sky_max_lod)).rgb;
#endif
	return color * scene_data_block.data.IBL_exposure_normalization * scene_data_block.data.ambient_light_color_energy.a;
}

// KHR_ray_query alone has no triangle position fetch. Recover a local normal
// from the facing voxel sheet and its cosine-integrated indirect light lobe.
vec3 water_indirect(vec3 pos, vec3 water_dir, inout vec3 normal) {
	if (ange_unified.gi_cascade_scroll_offset[0].x < 0.5) {
		return vec3(0.0);
	}
	vec3 grid = (pos - voxel_params.origin_scale.xyz) * voxel_params.origin_scale.w;
	ivec3 cell = ivec3(floor(grid));
	if (!inside_voxels(cell)) {
		return vec3(0.0);
	}
	int index = voxel_index(cell);
	uint faces = voxel_faces(voxels.words[index]);
	float best = 0.0;
	while (faces != 0u) {
		int f = findLSB(faces);
		faces &= faces - 1u;
		uvec2 sheet = voxel_surface(index * 6 + f);
		vec3 n = decode_normal(sheet.x, f);
		float offset = abs(dot(voxel_face_center(cell, f, sheet.y) - grid, n));
		float score = -dot(water_dir, n) * max(0.0, 1.0 - offset);
		if (score > best) {
			normal = n;
			best = score;
		}
	}
	if ((uint(ange_unified.gi_cascade_scroll_offset[0].z) & 8u) != 0u) {
		return vec3(0.0);
	}
	int axis = voxel_axis(normal);
	int face = axis * 2 + int(normal[axis] < 0.0);
	vec3 q = clamp(grid * 0.5 + normal * 0.6, vec3(0.5), vec3(31.5, 15.5, 31.5));
	q.z += float(face * 32);
	vec4 lobe = textureLod(world_probes, q / vec3(64, 16, 192), 0.0);
	return lobe.rgb * (ange_unified.gi_params0.x / max(lobe.a, 1.0 / 64.0));
}

vec3 water_hardware_hit(vec3 origin, vec3 water_dir, float roughness, out float distance_m) {
	// Keep rayQueryEXT in a tight inner scope so the Metal intersector/result
	// registers die immediately before texture/shadow/BRDF evaluation.
	bool hit_geom = false;
	uint inst_idx = 0u;
	vec3 axis = vec3(0.0, 1.0, 0.0);
	distance_m = 160.0;
	{
		rayQueryEXT query;
		rayQueryInitializeEXT(query, water_tlas, gl_RayFlagsOpaqueEXT, 0xff, origin, 0.05, water_dir, 160.0);
		while (rayQueryProceedEXT(query)) {
		}
		if (rayQueryGetIntersectionTypeEXT(query, true) != gl_RayQueryCommittedIntersectionNoneEXT) {
			hit_geom = true;
			distance_m = rayQueryGetIntersectionTEXT(query, true);
			inst_idx = rayQueryGetIntersectionInstanceCustomIndexEXT(query, true);
			axis = rayQueryGetIntersectionObjectToWorldEXT(query, true)[1];
		}
	}
	if (!hit_geom) {
		if ((scene_data_block.data.flags & SCENE_DATA_FLAGS_USE_REFLECTION_CUBEMAP) == 0u) {
			return ange_unified.flat_reflection;
		}
		return water_sky(water_dir, roughness);
	}
	vec3 pos = origin + distance_m * water_dir;
	mat3 rotation = transpose(mat3(params.camera_to_world));
	vec3 view = rotation * (pos - params.camera_to_world[3].xyz);
	if (view.z < -0.01) {
		vec2 uv = water_project(view);
		if (all(greaterThan(uv, vec2(0.0))) && all(lessThan(uv, vec2(1.0))) &&
				abs(textureLod(water_hiz, uv, 0.0).r + view.z) < clamp(-view.z * 0.02, 0.025, 0.2)) {
			return water_hit_color(uv, roughness);
		}
	}
	// Instance basis is portable across KHR and Metal. A facing voxel
	// sheet overrides this smooth fallback, without triangle position fetch.
	vec3 up = axis * inversesqrt(max(dot(axis, axis), 1e-8));
	vec3 normal = normalize(0.64 * up * sign(-dot(up, water_dir)) - water_dir);
	vec3 indirect = water_indirect(pos, water_dir, normal);
	float sun_vis = scene_data_block.data.directional_light_count > 0u ? water_sun_visibility(view, rotation * normal) : 0.0;
	InstanceRTData material = rt_instances.data[inst_idx];
	vec3 hemi = scene_data_block.data.ambient_light_color_energy.rgb *
			mix(vec3(0.72, 0.65, 0.58), vec3(1.10, 1.12, 1.16), normal.y * 0.5 + 0.5);
	if ((scene_data_block.data.flags & SCENE_DATA_FLAGS_USE_AMBIENT_CUBEMAP) != 0u) {
		hemi = mix(hemi, water_sky(normal, 1.0), scene_data_block.data.ambient_color_sky_mix);
	}
	if ((scene_data_block.data.flags & SCENE_DATA_FLAGS_USE_AMBIENT_LIGHT) == 0u) {
		hemi = vec3(0.0);
	}
	vec3 base = material.albedo_roughness.rgb;
	float metal = clamp(material.emission_metallic.w, 0.0, 1.0);
	float r = clamp(material.albedo_roughness.w, 0.16, 1.0);
	vec3 f0 = mix(vec3(0.04), base, metal);
	float nv = max(dot(normal, -water_dir), 0.001);
	float onv = 1.0 - min(nv, 1.0);
	float onv2 = onv * onv;
	vec3 fresnel = mix(f0, vec3(1.0), onv2 * onv2 * onv);
	vec3 specular = fresnel * (hemi + indirect) * (1.0 - 0.55 * r);
	vec3 irradiance = hemi + indirect;
	if (scene_data_block.data.directional_light_count > 0u) {
		vec3 n = rotation * normal;
		vec3 v = -rotation * water_dir;
		float nl = max(dot(n, sun.direction), 0.0);
		vec3 flux = sun.color * sun.energy * sun_vis;
		irradiance += flux * (nl / 3.14159265);
		vec3 h = v + sun.direction;
		h *= inversesqrt(max(dot(h, h), 1e-6));
		float nh = clamp(dot(n, h), 0.0, 1.0);
		float r2 = r * r;
		float a2 = r2 * r2;
		float d = 1.0 + (a2 - 1.0) * nh * nh;
		float vis = 0.5 / max(mix(2.0 * nl * nv, nl + nv, r2), 0.001);
		float ovh = 1.0 - clamp(dot(v, h), 0.0, 1.0);
		float ovh2 = ovh * ovh;
		vec3 f = mix(f0, vec3(1.0), ovh2 * ovh2 * ovh);
		specular += flux * f * min(4.0, nl * vis * a2 / (3.14159265 * d * d));
	}
	vec3 diffuse = base * (1.0 - metal) * (1.0 - fresnel) * irradiance;
	return diffuse + specular + material.emission_metallic.rgb * scene_data_block.data.emissive_exposure_normalization;
}
#endif

void main() {
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	ivec2 size = pc.size;
	if (any(greaterThanEqual(p, size))) {
		return;
	}
	float raw_z = texelFetch(water_pre_depth, p, 0).r;
	if (raw_z == 0.0) {
		// water_reflect_denoise skips all raw_z == 0.0 pixels and neighbors, so avoid dead stores.
		return;
	}
	bool is_lake = raw_z < 0.0;
	float z = abs(raw_z);
	vec2 uv = (vec2(p) + 0.5) / vec2(size);
	vec4 nr = texelFetch(water_pre_normal_rough, p, 0);
	vec3 n = normalize(nr.xyz);
	if (is_lake && n.y >= 0.96 && min(min(uv.x, 1.0 - uv.x), min(uv.y, 1.0 - uv.y)) > 0.018) {
		// 4 bilinear taps at (+-1.5, +-1.5) half-res px verify full 4x4 neighborhood coverage.
		// When lake PPR covers the entire ripple/filter footprint, full-res shading skips
		// water_sample_reflection; bypass SSR/RT + denoise while storing exact PPR radiance for border neighbors.
		vec2 texel = 1.0 / vec2(size);
		float a0 = textureLod(water_lake_ppr, uv + vec2(-1.5, -1.5) * texel, 0.0).a;
		float a1 = textureLod(water_lake_ppr, uv + vec2(1.5, -1.5) * texel, 0.0).a;
		float a2 = textureLod(water_lake_ppr, uv + vec2(-1.5, 1.5) * texel, 0.0).a;
		float a3 = textureLod(water_lake_ppr, uv + vec2(1.5, 1.5) * texel, 0.0).a;
		if (min(min(a0, a1), min(a2, a3)) >= 0.995) {
			vec4 ppr = textureLod(water_lake_ppr, uv, 0.0);
			imageStore(water_refl_raw, p, vec4(ppr.rgb, 1.0));
			imageStore(water_refl_hit_dist, p, vec4(-1.0));
			return;
		}
	}
	vec4 pos = params.inv_proj * vec4(uv * 2.0 - 1.0, z, 1.0);
	vec3 surface = pos.xyz / pos.w;
	vec3 world_pos = (params.camera_to_world * vec4(surface, 1.0)).xyz;
	bool ortho = params.proj[3][3] > 0.5;
	vec3 incident = mat3(params.camera_to_world) * (ortho ? vec3(0, 0, -1) : normalize(surface));
	// Geometry-to-BRDF grazing transition: when a half-res pixel footprint spans meters of
	// foreshortened horizontal waves, relax sub-pixel macro tilt toward the mean horizon plane
	// and transfer the damped slope variance into reflection roughness to prevent Nyquist blocks.
	float px_angle = ortho ? 0.0 : (2.0 / (abs(params.proj[1][1]) * float(size.y)));
	float ndv_raw = max(abs(dot(-incident, n)), 0.03);
	float footprint_m = (-surface.z * px_angle) / ndv_raw;
	float horizon_relax = smoothstep(0.55, 3.2, footprint_m) * smoothstep(0.72, 0.90, n.y);
	vec3 n_trace = normalize(mix(n, vec3(0.0, 1.0, 0.0), horizon_relax * 0.82));
	float damped_var = max(0.0, 1.0 - dot(n, n_trace));
	float trace_rough = clamp(sqrt(nr.w * nr.w + damped_var * 2.2), nr.w, 0.42);
	vec3 water_dir = reflect(incident, n_trace);
	if (n_trace.y > 0.5 && incident.y < 0.0) {
		water_dir = normalize(vec3(water_dir.x, max(water_dir.y, 0.035), water_dir.z));
	}
	float dist = 200.0;
	vec4 hit = vec4(0.0);
#ifdef WATER_RAY_QUERY
	const int steps = 8;
#else
	int steps = int(ange_unified.water_budget.x);
#endif
	if (steps > 0) {
		mat3 world_to_view = transpose(mat3(params.camera_to_world));
		hit = water_trace(surface, world_to_view * n_trace * max(0.03, -surface.z * 0.0008), world_to_view * water_dir, trace_rough, steps, dist);
	}
#ifdef WATER_RAY_QUERY
	if (hit.a < 0.25) {
		vec3 color = water_hardware_hit(world_pos + n_trace * 0.04, water_dir, trace_rough, dist);
		hit = vec4(mix(color, hit.rgb, hit.a), 1.0);
	} else {
		hit.a = 1.0;
	}
#else
	hit.rgb *= hit.a;
	if (hit.a < 1.0) {
		float ssr_weight = hit.a;
		float fresnel = mix(0.02037, 1.0, pow(1.0 - clamp(dot(-incident, n_trace), 0.0, 1.0), 5.0));
		float voxel_dist = ange_reflect_world(world_pos, n_trace, water_dir, trace_rough, 0.02037, fresnel, 1.0, vec4(0.0), hit);
		if (hit.a - ssr_weight > ssr_weight) {
			dist = voxel_dist;
		}
		if (hit.a <= 0.0) {
			dist = 200.0;
		}
	}
#endif
	imageStore(water_refl_raw, p, hit);
	imageStore(water_refl_hit_dist, p, vec4(dist));
}
