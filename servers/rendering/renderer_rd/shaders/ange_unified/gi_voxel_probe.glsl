#[compute]

#version 450

#VERSION_DEFINES

#include "gi_voxel_common_inc.glsl"
#include "gi_voxel_directions_inc.glsl"

layout(local_size_x = 4, local_size_y = 4, local_size_z = 4) in;
layout(set = 0, binding = 2) uniform sampler3D lit_faces;
layout(set = 0, binding = 3, rgba16f) uniform image3D probe_lobes;

layout(set = 0, binding = 4, std430) restrict readonly buffer Boundary { SkyRay rays[]; } boundary;
layout(set = 0, binding = 5, std430) restrict buffer RayHits { uint texels[]; } hits;
layout(set = 0, binding = 6, rgba16f) uniform writeonly image3D next_incident;
layout(push_constant, std430) uniform Gather { uint first; uint last; uvec2 pad; } pc;

const uint ESCAPE = 0xffffffffu;
const uint BACKFACE = 0xfffffffeu;

// Cache the actual hit, including backfaces. A backface absorbs the ray and
// cannot expose the sky or the bright front of a thin wall.
uint first_hit(vec3 origin, vec3 dir) {
	ivec3 cell;
	int face;
	if (!trace_voxels(origin + 0.001 * dir, dir, 160.0, cell, face)) {
		return ESCAPE;
	}
	uint mat = voxel_surface(voxel_index(cell) * 6 + face).x;
	if (dot(-dir, decode_normal(mat, face)) <= 0.0) {
		return BACKFACE;
	}
	ivec3 p = voxel_face_texel(cell, face);
	return uint(p.x | (p.y << 8) | (p.z << 16));
}

void main() {
	ivec3 probe = ivec3(gl_GlobalInvocationID);
	vec3 origin = vec3(probe * 2 + 1);
	ivec3 world_probe = probe + ivec3(voxel_params.origin_scale.xyz);
	int pattern = (world_probe.x + 5 * world_probe.y + 3 * world_probe.z) & 7;
	// Adjacent invocations gather the same ray index together. Keep their
	// hit words in one contiguous block for all subsequent bounces.
	uvec3 group = gl_WorkGroupID;
	uint group_index = (group.z * gl_NumWorkGroups.y + group.y) * gl_NumWorkGroups.x + group.x;
	uint base = group_index * (64u * uint(ANGE_WORLD_PROBE_RAYS)) + gl_LocalInvocationIndex;
	vec4 sum[6];
	vec4 environment[6];
	vec3 normalization = vec3(0);
	uint backfaces = 0u;
	for (int f = 0; f < 6; f++) {
		sum[f] = vec4(0);
		environment[f] = vec4(0);
	}
	for (int i = 0; i < ANGE_WORLD_PROBE_RAYS / 2; i++) {
		vec3 axis = boundary.rays[pattern * ANGE_WORLD_PROBE_RAYS + i * 2].direction.xyz;
		normalization += abs(axis);
		for (int s = 0; s < 2; s++) {
			vec3 dir = s == 0 ? axis : -axis;
			int ray = i * 2 + s;
			uint hit;
			if (pc.first != 0u) {
				hit = first_hit(origin, dir);
				hits.texels[base + uint(ray) * 64u] = hit;
			} else {
				hit = hits.texels[base + uint(ray) * 64u];
			}
			backfaces += uint(hit == BACKFACE);
			vec4 incoming = vec4(0);
			vec4 sky = vec4(0);
			if (hit < BACKFACE) {
				ivec3 p = ivec3(hit & 255u, (hit >> 8u) & 255u, hit >> 16u);
				incoming.rgb = texelFetch(lit_faces, p, 0).rgb;
			} else if (pc.first != 0u && hit == ESCAPE) {
				incoming.a = dir.y > 0.0 ? 1.0 : 0.0;
				sky = vec4(boundary.rays[pattern * ANGE_WORLD_PROBE_RAYS + ray].radiance.rgb, 1.0);
			}
			for (int k = 0; k < 3; k++) {
				int lobe = 2 * k + int(dir[k] < 0.0);
				sum[lobe] += incoming * abs(dir[k]);
				if (pc.first != 0u) {
					environment[lobe] += sky * abs(dir[k]);
				}
			}
		}
	}
	// A probe in free space sees the front of closed surfaces. Reduce its
	// interpolation support as it moves into a shell. One ray of support
	// keeps a fully enclosed interpolation footprint finite and normalized.
	float confidence = max(1.0 / float(ANGE_WORLD_PROBE_RAYS), 1.0 - 2.0 * float(backfaces) / float(ANGE_WORLD_PROBE_RAYS));
	for (int f = 0; f < 6; f++) {
		ivec3 q = probe + ivec3(0, 0, f * 32);
		vec4 delta = sum[f] / normalization[f / 2];
		vec4 aperture = environment[f] / normalization[f / 2];
		if (pc.first != 0u) {
			imageStore(probe_lobes, q + ivec3(32, 0, 0), aperture * confidence);
		}
		if (pc.last == 0u) {
			// Boundary radiance first has to reflect from a captured material.
			imageStore(next_incident, q, vec4((delta.rgb + aperture.rgb) * confidence, confidence));
		}
		vec4 accumulated = pc.first != 0u ? vec4(0) : imageLoad(probe_lobes, q);
		vec4 result = accumulated + delta * confidence;
		// The +Y lobe's sky escape equals aperture.a, and the -Y lobe's
		// upper-hemisphere escape is zero. Reuse that redundant component.
		if (f / 2 == 1) {
			result.a = confidence;
		}
		imageStore(probe_lobes, q, result);
	}
}
