#[compute]

#version 450

#VERSION_DEFINES

#define ANGE_STORE_SURFACE_RADIANCE
#include "gi_voxel_common_inc.glsl"

layout(local_size_x = 4, local_size_y = 4, local_size_z = 4) in;
layout(set = 0, binding = 2) uniform sampler3D first_bounce;
layout(set = 0, binding = 3, rgba16f) uniform writeonly image3D bounce_faces;
layout(set = 0, binding = 4, std430) restrict readonly buffer DirectRadiance {
	uint packed_rgb[];
}
direct_radiance;
layout(push_constant, std430) uniform Bounce {
	uint first;
	uint last;
	uint pad1;
	uint pad2;
}
pc;

void main() {
	int my_brick = (int(gl_WorkGroupID.z) * (VOXEL_SIZE.y / 4) + int(gl_WorkGroupID.y)) * (VOXEL_SIZE.x / 4) + int(gl_WorkGroupID.x);
	if ((voxels.words[VOXEL_BRICKS + (my_brick >> 5)] & (1u << (my_brick & 31))) == 0u) {
		return;
	}
	ivec3 cell = ivec3(gl_GlobalInvocationID);
	int idx = voxel_index(cell);
	uint mask = voxel_faces(voxels.words[idx]);
	while (mask != 0u) {
		int face = findLSB(mask);
		mask &= mask - 1u;
		int slot = idx * 6 + face;
		uvec2 mat = voxel_surface(slot);
		vec3 n = decode_normal(mat.x, face);
		vec3 p = clamp(0.5 * voxel_face_center(cell, face, mat.y) + n * 0.7, vec3(0.5), vec3(31.5, 15.5, 31.5));
		vec3 n2 = n * n;
		vec2 uv_xy = p.xy * vec2(1.0 / 32.0, 1.0 / 16.0);
		vec3 irradiance = vec3(0.0);
		if (n2.x > 1e-4) {
			int lobe = int(n.x < 0.0);
			vec4 incident = textureLod(first_bounce, vec3(uv_xy, (p.z + float(lobe * 32)) * (1.0 / 192.0)), 0.0);
			irradiance += incident.rgb * (n2.x / max(incident.a, 1.0 / 64.0));
		}
		if (n2.y > 1e-4) {
			int lobe = 2 + int(n.y < 0.0);
			vec4 incident = textureLod(first_bounce, vec3(uv_xy, (p.z + float(lobe * 32)) * (1.0 / 192.0)), 0.0);
			irradiance += incident.rgb * (n2.y / max(incident.a, 1.0 / 64.0));
		}
		if (n2.z > 1e-4) {
			int lobe = 4 + int(n.z < 0.0);
			vec4 incident = textureLod(first_bounce, vec3(uv_xy, (p.z + float(lobe * 32)) * (1.0 / 192.0)), 0.0);
			irradiance += incident.rgb * (n2.z / max(incident.a, 1.0 / 64.0));
		}
		vec3 albedo = vec3(mat.x & 31u, (mat.x >> 5u) & 63u, (mat.x >> 11u) & 31u) * vec3(1.0 / 31.0, 1.0 / 63.0, 1.0 / 31.0);
		vec3 albedo_lin = albedo * albedo;
		ivec3 q = voxel_face_texel(cell, face);
		vec3 delta = albedo_lin * irradiance;
		if (pc.last != 0u) {
			// Energy-conserving geometric-series infinite-bounce tail (bounces >= 4).
			// Strictly caps effective reflectance (< 0.85 * 0.62 = 0.527) so deep
			// corridors recover multi-bounce warmth matching 8-bounce path tracing
			// without energy explosion or ringing.
			vec3 rho_eff = min(albedo_lin, vec3(0.85)) * 0.62;
			delta += delta * (rho_eff / (vec3(1.0) - rho_eff));
		}
		if (voxel_params.counts.z != 0u) {
			// Seed the first scatter with direct light, never last frame's accumulated payload.
			uint seed = pc.first != 0u ? direct_radiance.packed_rgb[slot] : voxels.words[VOXEL_PAYLOAD + slot];
			voxels.words[VOXEL_PAYLOAD + slot] = encode_surface_radiance(decode_surface_radiance(seed) + delta);
		}
		imageStore(bounce_faces, q, vec4(delta, 1.0));
	}
}
