#[compute]

#version 450

#VERSION_DEFINES

#define ANGE_STORE_SURFACE_RADIANCE
#include "gi_voxel_common_inc.glsl"

layout(local_size_x = 4, local_size_y = 4, local_size_z = 4) in;
layout(set = 0, binding = 2) uniform sampler3D first_bounce;
layout(set = 0, binding = 3, rgba16f) uniform writeonly image3D lit_faces;

void main() {
	ivec3 cell = ivec3(gl_GlobalInvocationID);
	int idx = voxel_index(cell);
	uint mask = voxel_faces(voxels.words[idx]);
	while (mask != 0u) {
		int face = findLSB(mask);
		mask &= mask - 1u;
		uvec2 mat = voxel_surface(idx * 6 + face);
		vec3 n = decode_normal(mat.x, face);
		vec3 p = clamp(0.5 * voxel_face_center(cell, face, mat.y) + n * 0.7, vec3(0.5), vec3(31.5, 15.5, 31.5));
		vec3 irradiance = vec3(0);
		for (int k = 0; k < 3; k++) {
			int lobe = k * 2 + int(n[k] < 0.0);
			vec3 uv = vec3(p.xy / vec2(32, 16), (p.z + float(lobe * 32)) / 192.0);
			vec4 incident = textureLod(first_bounce, uv, 0);
			irradiance += incident.rgb * (n[k] * n[k] / max(incident.a, 1.0 / 64.0));
		}
		vec3 albedo = vec3(mat.x & 31u, (mat.x >> 5u) & 63u, (mat.x >> 11u) & 31u) / vec3(31, 63, 31);
		ivec3 q = voxel_face_texel(cell, face);
		vec3 delta = albedo * albedo * irradiance;
		int slot = idx * 6 + face;
		if (voxel_params.counts.z != 0u) {
			voxels.words[VOXEL_PAYLOAD + slot] = encode_surface_radiance(decode_surface_radiance(voxels.words[VOXEL_PAYLOAD + slot]) + delta);
		}
		imageStore(lit_faces, q, vec4(delta, 1));
	}
}
