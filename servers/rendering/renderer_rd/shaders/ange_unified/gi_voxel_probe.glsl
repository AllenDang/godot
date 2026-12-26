#[compute]

#version 450

#extension GL_EXT_control_flow_attributes : require

#VERSION_DEFINES

// Pure gather pass over cached hit texels written by gi_voxel_trace.glsl.
// Keeps spatially coherent 4x4x4 workgroups for 3D image/texture locality.
#include "../half_inc.glsl"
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

void write_probe_face(ivec3 probe, int f, float s_inv, vec4 sum_f, vec4 env_f, bool is_first, float confidence) {
	ivec3 q = probe + ivec3(0, 0, f * 32);
	vec4 delta = sum_f * s_inv;
	vec4 aperture = is_first ? (env_f * s_inv) : vec4(0.0);
	if (is_first) {
		imageStore(probe_lobes, q + ivec3(32, 0, 0), aperture * confidence);
	}
	if (pc.last == 0u) {
		// Boundary radiance first has to reflect from a captured material.
		imageStore(next_incident, q, vec4((delta.rgb + aperture.rgb) * confidence, confidence));
	}
	vec4 accumulated = is_first ? vec4(0.0) : imageLoad(probe_lobes, q);
	vec4 result = accumulated + delta * confidence;
	// The +Y lobe's sky escape equals aperture.a, and the -Y lobe's
	// upper-hemisphere escape is zero. Reuse that redundant component.
	if ((f >> 1) == 1) {
		result.a = confidence;
	}
	imageStore(probe_lobes, q, result);
}

void main() {
	ivec3 probe = ivec3(gl_GlobalInvocationID) + ivec3(0, 0, pc.z_offset);
	ivec3 world_probe = probe + ivec3(voxel_params.origin_scale.xyz);
	int pattern = (world_probe.x + 5 * world_probe.y + 3 * world_probe.z) & 7;
	// Adjacent invocations gather the same ray index together from the
	// contiguous hit block written by gi_voxel_trace.glsl.
	uvec3 group = gl_WorkGroupID;
	group.z += pc.z_offset / gl_WorkGroupSize.z;
	uint group_index = (group.z * 4u + group.y) * uint(ANGE_WORLD_PROBE_RAYS) * 8u + group.x;
	const uint group_size = gl_WorkGroupSize.x * gl_WorkGroupSize.y * gl_WorkGroupSize.z;
	const uint ray_stride = 8u * group_size;
	uint base = group_index * group_size + gl_LocalInvocationIndex;
	// The weighted sums and SSBO sky radiance can exceed FP16 range.
	// Use explicit scalar vec4 accumulators instead of vec4[6] arrays to avoid 192B thread-stack spills on Metal.
	vec4 sum0 = vec4(0.0), sum1 = vec4(0.0), sum2 = vec4(0.0), sum3 = vec4(0.0), sum4 = vec4(0.0), sum5 = vec4(0.0);
	vec4 env0 = vec4(0.0), env1 = vec4(0.0), env2 = vec4(0.0), env3 = vec4(0.0), env4 = vec4(0.0), env5 = vec4(0.0);
	vec3 normalization = vec3(0.0);
	uint backfaces = 0u;
	bool is_first = trace_primary && pc.first != 0u;
	int pat_base = pattern * ANGE_WORLD_PROBE_RAYS;
	if (is_first) {
		for (int i = 0; i < ANGE_WORLD_PROBE_RAYS / 2; i++) {
			vec3 axis = boundary.rays[pat_base + i * 2].direction.xyz;
			vec3 a_abs = abs(axis);
			normalization += a_abs;

			uint h0 = hits.texels[base + uint(i * 2) * ray_stride];
			uint h1 = hits.texels[base + uint(i * 2 + 1) * ray_stride];
			backfaces += uint(h0 == BACKFACE) + uint(h1 == BACKFACE);

			// Only select unfiltered RGBA16F texels in half. Widen before weighting.
			hvec4 inc0 = hvec4(0.0);
			hvec4 inc1 = hvec4(0.0);
			if (h0 < BACKFACE) {
				inc0.rgb = hvec3(texelFetch(lit_faces, ivec3(h0 & 255u, (h0 >> 8u) & 255u, h0 >> 16u), 0).rgb);
			}
			if (h1 < BACKFACE) {
				inc1.rgb = hvec3(texelFetch(lit_faces, ivec3(h1 & 255u, (h1 >> 8u) & 255u, h1 >> 16u), 0).rgb);
			}
			vec4 sky0 = vec4(0.0);
			vec4 sky1 = vec4(0.0);
			if (h0 == ESCAPE) {
				inc0.a = axis.y > 0.0 ? half(1.0) : half(0.0);
				sky0 = vec4(boundary.rays[pat_base + i * 2].radiance.rgb, 1.0);
			}
			if (h1 == ESCAPE) {
				inc1.a = (-axis.y) > 0.0 ? half(1.0) : half(0.0);
				sky1 = vec4(boundary.rays[pat_base + i * 2 + 1].radiance.rgb, 1.0);
			}
			vec4 inc0_f = vec4(inc0);
			vec4 inc1_f = vec4(inc1);
			{
				bool pos = axis.x >= 0.0;
				sum0 += (pos ? inc0_f : inc1_f) * a_abs.x;
				sum1 += (pos ? inc1_f : inc0_f) * a_abs.x;
				env0 += (pos ? sky0 : sky1) * a_abs.x;
				env1 += (pos ? sky1 : sky0) * a_abs.x;
			}
			{
				bool pos = axis.y >= 0.0;
				sum2 += (pos ? inc0_f : inc1_f) * a_abs.y;
				sum3 += (pos ? inc1_f : inc0_f) * a_abs.y;
				env2 += (pos ? sky0 : sky1) * a_abs.y;
				env3 += (pos ? sky1 : sky0) * a_abs.y;
			}
			{
				bool pos = axis.z >= 0.0;
				sum4 += (pos ? inc0_f : inc1_f) * a_abs.z;
				sum5 += (pos ? inc1_f : inc0_f) * a_abs.z;
				env4 += (pos ? sky0 : sky1) * a_abs.z;
				env5 += (pos ? sky1 : sky0) * a_abs.z;
			}
		}
	} else {
		for (int i = 0; i < ANGE_WORLD_PROBE_RAYS / 2; i++) {
			vec3 axis = boundary.rays[pat_base + i * 2].direction.xyz;
			vec3 a_abs = abs(axis);
			normalization += a_abs;

			uint h0 = hits.texels[base + uint(i * 2) * ray_stride];
			uint h1 = hits.texels[base + uint(i * 2 + 1) * ray_stride];
			backfaces += uint(h0 == BACKFACE) + uint(h1 == BACKFACE);

			if (h0 < BACKFACE || h1 < BACKFACE) {
				vec3 inc0 = h0 < BACKFACE ? vec3(hvec3(texelFetch(lit_faces, ivec3(h0 & 255u, (h0 >> 8u) & 255u, h0 >> 16u), 0).rgb)) : vec3(0.0);
				vec3 inc1 = h1 < BACKFACE ? vec3(hvec3(texelFetch(lit_faces, ivec3(h1 & 255u, (h1 >> 8u) & 255u, h1 >> 16u), 0).rgb)) : vec3(0.0);
				{
					bool pos = axis.x >= 0.0;
					sum0.rgb += (pos ? inc0 : inc1) * a_abs.x;
					sum1.rgb += (pos ? inc1 : inc0) * a_abs.x;
				}
				{
					bool pos = axis.y >= 0.0;
					sum2.rgb += (pos ? inc0 : inc1) * a_abs.y;
					sum3.rgb += (pos ? inc1 : inc0) * a_abs.y;
				}
				{
					bool pos = axis.z >= 0.0;
					sum4.rgb += (pos ? inc0 : inc1) * a_abs.z;
					sum5.rgb += (pos ? inc1 : inc0) * a_abs.z;
				}
			}
		}
	}
	// A probe in free space sees the front of closed surfaces. Reduce its
	// interpolation support as it moves into a shell. One ray of support
	// keeps a fully enclosed interpolation footprint finite and normalized.
	float confidence = max(1.0 / float(ANGE_WORLD_PROBE_RAYS), 1.0 - 2.0 * float(backfaces) / float(ANGE_WORLD_PROBE_RAYS));
	vec3 inv_norm = 1.0 / normalization;
	write_probe_face(probe, 0, inv_norm.x, sum0, env0, is_first, confidence);
	write_probe_face(probe, 1, inv_norm.x, sum1, env1, is_first, confidence);
	write_probe_face(probe, 2, inv_norm.y, sum2, env2, is_first, confidence);
	write_probe_face(probe, 3, inv_norm.y, sum3, env3, is_first, confidence);
	write_probe_face(probe, 4, inv_norm.z, sum4, env4, is_first, confidence);
	write_probe_face(probe, 5, inv_norm.z, sum5, env5, is_first, confidence);
}
