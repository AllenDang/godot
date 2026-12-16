#[compute]

#version 450

#VERSION_DEFINES

// Pure gather pass over cached hit texels written by gi_voxel_trace.glsl.
// Keeps spatially coherent 4x4x4 workgroups for 3D image/texture locality.
#include "gi_voxel_common_inc.glsl"
#include "gi_voxel_directions_inc.glsl"

layout(constant_id = 0) const bool trace_primary = true;

layout(local_size_x = 4, local_size_y = 4, local_size_z = 4) in;
layout(set = 0, binding = 2) uniform sampler3D lit_faces;
layout(set = 0, binding = 3, rgba16f) uniform image3D probe_lobes;

layout(set = 0, binding = 4, std430) restrict readonly buffer Boundary {
	SkyRay rays[];
}
boundary;
layout(set = 0, binding = 5, std430) restrict readonly buffer RayHits {
	uint texels[];
}
hits;
layout(set = 0, binding = 6, rgba16f) uniform writeonly image3D next_incident;
layout(push_constant, std430) uniform Gather {
	uint first;
	uint last;
	uint z_offset;
	uint pad;
}
pc;

const uint ESCAPE = 0xffffffffu;
const uint BACKFACE = 0xfffffffeu;

void main() {
	ivec3 probe = ivec3(gl_GlobalInvocationID) + ivec3(0, 0, pc.z_offset);
	ivec3 world_probe = probe + ivec3(voxel_params.origin_scale.xyz);
	int pattern = (world_probe.x + 5 * world_probe.y + 3 * world_probe.z) & 7;
	// Adjacent invocations gather the same ray index together from the
	// contiguous hit block written by gi_voxel_trace.glsl.
	uvec3 group = gl_WorkGroupID;
	group.z += pc.z_offset / gl_WorkGroupSize.z;
	uint group_index = (group.z * gl_NumWorkGroups.y + group.y) * gl_NumWorkGroups.x + group.x;
	const uint group_size = gl_WorkGroupSize.x * gl_WorkGroupSize.y * gl_WorkGroupSize.z;
	uint base = group_index * (group_size * uint(ANGE_WORLD_PROBE_RAYS)) + gl_LocalInvocationIndex;
	vec3 normalization = vec3(0.0);
	uint backfaces = 0u;
	bool is_first = trace_primary && pc.first != 0u;
	int pat_base = pattern * ANGE_WORLD_PROBE_RAYS;
	if (is_first) {
		vec4 sum[6];
		vec4 environment[6];
		for (int f = 0; f < 6; f++) {
			sum[f] = vec4(0.0);
			environment[f] = vec4(0.0);
		}
		for (int i = 0; i < ANGE_WORLD_PROBE_RAYS / 2; i++) {
			vec3 axis = boundary.rays[pat_base + i * 2].direction.xyz;
			vec3 a_abs = abs(axis);
			normalization += a_abs;

			uint h0 = hits.texels[base + uint(i * 2) * group_size];
			uint h1 = hits.texels[base + uint(i * 2 + 1) * group_size];
			backfaces += uint(h0 == BACKFACE) + uint(h1 == BACKFACE);

			vec4 inc0 = vec4(0.0);
			vec4 inc1 = vec4(0.0);
			if (h0 < BACKFACE) {
				inc0.rgb = texelFetch(lit_faces, ivec3(h0 & 255u, (h0 >> 8u) & 255u, h0 >> 16u), 0).rgb;
			}
			if (h1 < BACKFACE) {
				inc1.rgb = texelFetch(lit_faces, ivec3(h1 & 255u, (h1 >> 8u) & 255u, h1 >> 16u), 0).rgb;
			}
			vec4 sky0 = vec4(0.0);
			vec4 sky1 = vec4(0.0);
			if (h0 == ESCAPE) {
				inc0.a = axis.y > 0.0 ? 1.0 : 0.0;
				sky0 = vec4(boundary.rays[pat_base + i * 2].radiance.rgb, 1.0);
			}
			if (h1 == ESCAPE) {
				inc1.a = (-axis.y) > 0.0 ? 1.0 : 0.0;
				sky1 = vec4(boundary.rays[pat_base + i * 2 + 1].radiance.rgb, 1.0);
			}
			for (int k = 0; k < 3; k++) {
				bool positive = axis[k] >= 0.0;
				float wk = a_abs[k];
				sum[2 * k] += (positive ? inc0 : inc1) * wk;
				sum[2 * k + 1] += (positive ? inc1 : inc0) * wk;
				environment[2 * k] += (positive ? sky0 : sky1) * wk;
				environment[2 * k + 1] += (positive ? sky1 : sky0) * wk;
			}
		}
		float confidence = max(1.0 / float(ANGE_WORLD_PROBE_RAYS), 1.0 - 2.0 * float(backfaces) / float(ANGE_WORLD_PROBE_RAYS));
		vec3 inv_norm = 1.0 / normalization;
		for (int f = 0; f < 6; f++) {
			ivec3 q = probe + ivec3(0, 0, f * 32);
			float s_inv = inv_norm[f >> 1];
			vec4 delta = sum[f] * s_inv;
			vec4 aperture = environment[f] * s_inv;
			imageStore(probe_lobes, q + ivec3(32, 0, 0), aperture * confidence);
			if (pc.last == 0u) {
				// Boundary radiance first has to reflect from a captured material.
				imageStore(next_incident, q, vec4((delta.rgb + aperture.rgb) * confidence, confidence));
			}
			vec4 result = delta * confidence;
			// The +Y lobe's sky escape equals aperture.a, and the -Y lobe's
			// upper-hemisphere escape is zero. Reuse that redundant component.
			if ((f >> 1) == 1) {
				result.a = confidence;
			}
			imageStore(probe_lobes, q, result);
		}
	} else {
		// Bounce passes never touch environment[6] or sum[f].a (18 vs 48 live GPRs).
		vec3 sum[6];
		for (int f = 0; f < 6; f++) {
			sum[f] = vec3(0.0);
		}
		for (int i = 0; i < ANGE_WORLD_PROBE_RAYS / 2; i++) {
			vec3 axis = boundary.rays[pat_base + i * 2].direction.xyz;
			vec3 a_abs = abs(axis);
			normalization += a_abs;

			uint h0 = hits.texels[base + uint(i * 2) * group_size];
			uint h1 = hits.texels[base + uint(i * 2 + 1) * group_size];
			backfaces += uint(h0 == BACKFACE) + uint(h1 == BACKFACE);

			if (h0 < BACKFACE || h1 < BACKFACE) {
				vec3 inc0 = h0 < BACKFACE ? texelFetch(lit_faces, ivec3(h0 & 255u, (h0 >> 8u) & 255u, h0 >> 16u), 0).rgb : vec3(0.0);
				vec3 inc1 = h1 < BACKFACE ? texelFetch(lit_faces, ivec3(h1 & 255u, (h1 >> 8u) & 255u, h1 >> 16u), 0).rgb : vec3(0.0);
				for (int k = 0; k < 3; k++) {
					bool positive = axis[k] >= 0.0;
					float wk = a_abs[k];
					sum[2 * k] += (positive ? inc0 : inc1) * wk;
					sum[2 * k + 1] += (positive ? inc1 : inc0) * wk;
				}
			}
		}
		float confidence = max(1.0 / float(ANGE_WORLD_PROBE_RAYS), 1.0 - 2.0 * float(backfaces) / float(ANGE_WORLD_PROBE_RAYS));
		vec3 inv_norm = 1.0 / normalization;
		for (int f = 0; f < 6; f++) {
			ivec3 q = probe + ivec3(0, 0, f * 32);
			vec3 delta = sum[f] * inv_norm[f >> 1];
			if (pc.last == 0u) {
				imageStore(next_incident, q, vec4(delta * confidence, confidence));
			}
			vec4 accumulated = imageLoad(probe_lobes, q);
			vec4 result = vec4(accumulated.rgb + delta * confidence, (f >> 1) == 1 ? confidence : accumulated.a);
			imageStore(probe_lobes, q, result);
		}
	}
}
