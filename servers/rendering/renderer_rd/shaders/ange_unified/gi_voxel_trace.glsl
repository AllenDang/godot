#[compute]

#version 450

#VERSION_DEFINES

// Dedicated pattern-coherent primary raytrace pass: 1 invocation = 1 (probe, ray).
// Every 64-lane workgroup shares an identical (pattern, ray) direction and preloads
// the full 256-byte brick occupancy bitmap + tight occupied-brick AABB in LDS.
#define ANGE_LDS_BRICKS
#include "gi_voxel_common_inc.glsl"
#include "gi_voxel_directions_inc.glsl"

layout(local_size_x = 64, local_size_y = 1, local_size_z = 1) in;
layout(set = 0, binding = 4, std430) restrict readonly buffer Boundary { SkyRay rays[]; } boundary;
layout(set = 0, binding = 5, std430) restrict writeonly buffer RayHits { uint texels[]; } hits;
layout(push_constant, std430) uniform Gather { uint first; uint last; uint z_offset; uint pad; } pc;

const uint ESCAPE = 0xffffffffu;
const uint BACKFACE = 0xfffffffeu;

shared uint s_bmin_x, s_bmin_y, s_bmin_z;
shared uint s_bmax_x, s_bmax_y, s_bmax_z;

void main() {
	uint lid = gl_LocalInvocationIndex;
	uint bw = voxels.words[VOXEL_BRICKS + lid];
	s_bricks[lid] = bw;
	if (lid == 0u) {
		s_bmin_x = 16u;
		s_bmin_y = 8u;
		s_bmin_z = 16u;
		s_bmax_x = 0u;
		s_bmax_y = 0u;
		s_bmax_z = 0u;
	}
	barrier();
	if (bw != 0u) {
		uint bz = lid >> 2u;
		uint by_base = (lid & 3u) << 1u;
		uint lo = bw & 0xFFFFu;
		uint hi = bw >> 16u;
		uint xmask = lo | hi;
		uint x0 = uint(findLSB(xmask));
		uint x1 = uint(findMSB(xmask));
		uint y0 = lo != 0u ? by_base : (by_base + 1u);
		uint y1 = hi != 0u ? (by_base + 1u) : by_base;
		atomicMin(s_bmin_x, x0);
		atomicMax(s_bmax_x, x1);
		atomicMin(s_bmin_y, y0);
		atomicMax(s_bmax_y, y1);
		atomicMin(s_bmin_z, bz);
		atomicMax(s_bmax_z, bz);
	}
	barrier();

	uint pattern = gl_WorkGroupID.x & 7u;
	uint ray = gl_WorkGroupID.x >> 3u;
	uint y_group = gl_WorkGroupID.y;
	uint z_group = gl_WorkGroupID.z + (pc.z_offset >> 2u);

	uint bx = lid & 3u;
	uint dy = (lid >> 2u) & 3u;
	uint dz = lid >> 4u;

	ivec3 orig_i = ivec3(voxel_params.origin_scale.xyz);
	int py = int((y_group << 2u) + dy);
	int pz = int((z_group << 2u) + dz);
	int px = ((int(pattern) - orig_i.x - 5 * (py + orig_i.y) - 3 * (pz + orig_i.z)) & 7) + int(bx << 3u);
	vec3 origin = vec3(ivec3(px, py, pz) * 2 + 1);

	vec3 axis = boundary.rays[int(pattern) * ANGE_WORLD_PROBE_RAYS + int(ray & ~1u)].direction.xyz;
	vec3 dir = (ray & 1u) == 0u ? axis : -axis;

	vec3 ray_start = origin + 0.001 * dir;
	float max_t = 160.0;
	uint hit = ESCAPE;
	bool do_trace = s_bmin_x <= s_bmax_x;

	if (do_trace) {
		vec3 bmin = vec3(s_bmin_x, s_bmin_y, s_bmin_z) * 4.0;
		vec3 bmax = vec3(s_bmax_x + 1u, s_bmax_y + 1u, s_bmax_z + 1u) * 4.0;
		vec3 inv_d = 1.0 / mix(dir, vec3(1e-7), lessThan(abs(dir), vec3(1e-7)));
		vec3 t0 = (bmin - ray_start) * inv_d;
		vec3 t1 = (bmax - ray_start) * inv_d;
		vec3 tmin_v = min(t0, t1);
		vec3 tmax_v = max(t0, t1);
		float t_enter = max(max(tmin_v.x, tmin_v.y), max(tmin_v.z, 0.0));
		float t_exit = min(min(tmax_v.x, tmax_v.y), min(tmax_v.z, max_t));
		if (t_exit < t_enter) {
			do_trace = false;
		} else {
			max_t = min(max_t, t_exit + 0.05);
			if (t_enter > 0.02) {
				float adv = t_enter - 0.01;
				ray_start += dir * adv;
				max_t -= adv;
			}
		}
	}

	if (do_trace) {
		ivec3 cell;
		int face;
		float hit_t;
		float hit_denom;
		if (trace_voxels_ex(ray_start, dir, max_t, cell, face, hit_t, hit_denom)) {
			if (hit_denom >= 0.0) {
				hit = BACKFACE;
			} else {
				ivec3 p = voxel_face_texel(cell, face);
				hit = uint(p.x | (p.y << 8) | (p.z << 16));
			}
		}
	}

	// Write directly into spatially-coherent 4x4x4 probe-group layout consumed by gi_voxel_probe.glsl.
	uint gx = uint(px) >> 2u;
	uint gy = uint(py) >> 2u;
	uint gz = uint(pz) >> 2u;
	uint group_idx = (gz * 4u + gy) * 8u + gx;
	uint local_idx = ((uint(pz) & 3u) << 4u) | ((uint(py) & 3u) << 2u) | (uint(px) & 3u);
	uint dst_idx = (group_idx * uint(ANGE_WORLD_PROBE_RAYS) + ray) * 64u + local_idx;
	hits.texels[dst_idx] = hit;
}
