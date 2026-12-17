#[compute]

#version 450

#VERSION_DEFINES

#define ANGE_STORE_SURFACE_RADIANCE
#define ANGE_LDS_BRICKS
#include "gi_voxel_common_inc.glsl"

layout(local_size_x = 4, local_size_y = 4, local_size_z = 4) in;
layout(set = 0, binding = 2, std430) restrict readonly buffer Lights {
	VoxelLight data[];
}
lights;
layout(set = 0, binding = 3, rgba16f) uniform writeonly image3D lit_faces;
layout(set = 0, binding = 4, std430) restrict writeonly buffer DirectRadiance {
	uint packed_rgb[];
}
direct_radiance;

// If any contributing shadow segment can change, evaluate the entire face
// in the original light order. Otherwise retain both direct-light encodings.
bool local_shadow_hits_dirty(vec3 start, vec3 pos, vec3 n, uint layers) {
	for (uint i = 0u; i < voxel_params.counts.x; i++) {
		VoxelLight l = lights.data[i];
		if ((l.mask.x & layers) == 0u) {
			continue;
		}
		vec3 to_light = l.position_range.xyz - pos;
		float dist_sq = dot(to_light, to_light);
		if (dist_sq >= l.position_range.w * l.position_range.w || dist_sq < 1e-8 || dot(n, to_light) <= 0.0) {
			continue;
		}
		float inv_dist = inversesqrt(dist_sq);
		vec3 dir = to_light * inv_dist;
		float cone = dot(-dir, l.direction_cosine.xyz);
		if ((l.shape.w == 1.0 && cone <= l.direction_cosine.w) || (l.shape.w == 2.0 && cone <= 0.0)) {
			continue;
		}
		if (voxel_ray_hits_dirty(start, dir, dist_sq * inv_dist * voxel_params.origin_scale.w, 0.1)) {
			return true;
		}
	}
	return false;
}

void main() {
	int my_brick = (int(gl_WorkGroupID.z) * (VOXEL_SIZE.y / 4) + int(gl_WorkGroupID.y)) * (VOXEL_SIZE.x / 4) + int(gl_WorkGroupID.x);
	if ((voxels.words[VOXEL_BRICKS + (my_brick >> 5)] & (1u << (my_brick & 31))) == 0u) {
		return;
	}
	bool clean = voxel_params.dirty_bmin.w != 0u && !voxel_dirty_brick(gl_WorkGroupID);
	// All face starts lie within 2.08 cells of the brick center on each axis.
	if (clean && voxel_params.counts.x == 0u &&
			!voxel_ray_hits_dirty(vec3(gl_WorkGroupID) * 4.0 + 2.0, voxel_params.sun_direction.xyz, 1e5, 2.2)) {
		return;
	}
	// Uniform control flow across all 64 lanes of the non-empty 4x4x4 brick: cooperatively
	// preload the 64-word coarse brick bitmask into LDS for trace_voxels() shadow rays.
	s_bricks[gl_LocalInvocationIndex] = voxels.words[VOXEL_BRICKS + int(gl_LocalInvocationIndex)];
	barrier();
	ivec3 cell = ivec3(gl_GlobalInvocationID);
	int idx = voxel_index(cell);
	uint mask = voxel_faces(voxels.words[idx]);
	if (mask == 0u) {
		return;
	}
	while (mask != 0u) {
		int face = findLSB(mask);
		mask &= mask - 1u;
		uvec2 mat = voxel_surface(idx * 6 + face);
		vec3 albedo = vec3(mat.x & 31u, (mat.x >> 5u) & 63u, (mat.x >> 11u) & 31u) / vec3(31, 63, 31);
		albedo *= albedo;
		vec3 n = decode_normal(mat.x, face);
		vec3 start = voxel_face_center(cell, face, mat.y) + n * 0.08;
		vec3 pos = voxel_params.origin_scale.xyz + start / voxel_params.origin_scale.w;
		ivec3 blocker;
		int hit_face;
		float cosine = max(dot(n, voxel_params.sun_direction.xyz), 0.0);
		vec3 direct = vec3(0);
		uint layers = voxels.words[VOXEL_LAYERS + idx * 6 + face];
		bool sun = cosine > 0.0 && (voxel_params.counts.y & layers) != 0u && any(notEqual(voxel_params.sun_power.rgb, vec3(0)));
		if (clean && !(sun && voxel_ray_hits_dirty(start, voxel_params.sun_direction.xyz, 1e5, 0.1)) &&
				!local_shadow_hits_dirty(start, pos, n, layers)) {
			continue;
		}
		if (sun && !trace_voxels(start, voxel_params.sun_direction.xyz, 1e5, blocker, hit_face)) {
			direct = voxel_params.sun_power.rgb * cosine;
		}
		for (uint i = 0u; i < voxel_params.counts.x; i++) {
			VoxelLight l = lights.data[i];
			if ((l.mask.x & layers) == 0u) {
				continue;
			}
			vec3 to_light = l.position_range.xyz - pos;
			float dist_sq = dot(to_light, to_light);
			float range = l.position_range.w;
			if (dist_sq >= range * range || dist_sq < 1e-8) {
				continue;
			}
			float ndot_raw = dot(n, to_light);
			if (ndot_raw <= 0.0) {
				continue;
			}
			float inv_dist = inversesqrt(dist_sq);
			vec3 dir = to_light * inv_dist;
			float cone = dot(-dir, l.direction_cosine.xyz);
			if (l.shape.w == 1.0 && cone <= l.direction_cosine.w) {
				continue;
			}
			if (l.shape.w == 2.0 && cone <= 0.0) {
				continue;
			}
			float dist = dist_sq * inv_dist;
			float ndotl = ndot_raw * inv_dist;
			float d2 = dist_sq / (range * range);
			float window = max(1.0 - d2 * d2, 0.0);
			float decay = l.power_attenuation.w;
			float falloff = (decay == 2.0) ? (1.0 / max(dist_sq, 0.0625)) : pow(max(dist, 0.25), -decay);
			float att = window * window * falloff;
			if (l.shape.w == 1.0) {
				att *= 1.0 - pow(clamp((1.0 - cone) / max(1.0 - l.direction_cosine.w, 1e-5), 0.0, 1.0), l.shape.x);
			} else if (l.shape.w == 2.0) {
				// Projected solid angle of a finite rectangular source at the voxel center.
				float area = 4.0 * l.shape.y * l.shape.z;
				att *= cone * area * dist_sq / (dist_sq + area / 3.141593);
			}
			if (att * ndotl > 0.0 && !trace_voxels(start, dir, max(0.0, dist * voxel_params.origin_scale.w - 0.08), blocker, hit_face)) {
				direct += l.power_attenuation.rgb * (att * ndotl);
			}
		}
		vec3 emission = unpackUnorm4x8(mat.y).rgb;
		vec3 radiance = voxel_params.sun_power.w * 16.0 * emission * emission + albedo * max(direct, vec3(0)) / 3.141593;
		if (voxel_params.counts.z != 0u) {
			direct_radiance.packed_rgb[idx * 6 + face] = encode_surface_radiance(radiance);
		}
		imageStore(lit_faces, voxel_face_texel(cell, face), vec4(radiance, 1));
	}
}
