#[compute]

#version 450

#VERSION_DEFINES

// Clear occupied cells first, then their occupancy bits in the same compute domain.
// After a partial raster, reduce the complete bitmap to recover the tight bounds.
#define ANGE_STORE_SURFACE_RADIANCE
#define ANGE_VOXEL_CLEAR
#include "gi_voxel_common_inc.glsl"

layout(local_size_x = 4, local_size_y = 4, local_size_z = 4) in;
layout(push_constant, std430) uniform ClearPC {
	uint pass_index;
	uint packed_min;
	uint packed_max;
	uint pad2;
}
pc;

shared uint bounds[6];

void main() {
	uint lane = gl_LocalInvocationIndex;
	// Each bitmap word holds two adjacent rows of 16 bricks.
	uint y = (lane & 3u) * 2u;
	uint z = lane >> 2u;
	if (pc.pass_index == 2u) {
		if (lane < 6u) {
			bounds[lane] = 0u;
		}
		barrier();
		uint bits = voxels.words[VOXEL_BRICKS + lane];
		if (bits != 0u) {
			uint xs = (bits | (bits >> 16u)) & 65535u;
			atomicMax(bounds[0], 16u - uint(findLSB(xs)));
			atomicMax(bounds[1], 8u - y - uint((bits & 65535u) == 0u));
			atomicMax(bounds[2], 16u - z);
			atomicMax(bounds[3], uint(findMSB(xs)) + 1u);
			atomicMax(bounds[4], y + 1u + uint((bits >> 16u) != 0u));
			atomicMax(bounds[5], z + 1u);
		}
		barrier();
		if (lane == 0u) {
			uint changed = 0u;
			for (int i = 0; i < 6; i++) {
				changed |= voxels.words[VOXEL_BRICK_AABB + i] ^ bounds[i];
				voxels.words[VOXEL_BRICK_AABB + i] = bounds[i];
			}
			voxels.words[VOXEL_AABB_CHANGED] = changed;
		}
		return;
	}
	uvec3 lo = (uvec3(pc.packed_min) >> uvec3(0, 8, 16)) & 255u;
	if (pc.pass_index == 1u) {
		if ((pc.packed_min >> 24u) == 0u) {
			voxels.words[VOXEL_BRICKS + lane] = 0u;
			if (lane < 6u) {
				voxels.words[VOXEL_BRICK_AABB + lane] = 0u;
			}
		} else {
			uvec3 hi = (uvec3(pc.packed_max) >> uvec3(0, 8, 16)) & 255u;
			if (z >= lo.z && z <= hi.z) {
				uint row = ((1u << (hi.x - lo.x + 1u)) - 1u) << lo.x;
				uint mask = y >= lo.y && y <= hi.y ? row : 0u;
				mask |= y + 1u >= lo.y && y + 1u <= hi.y ? row << 16u : 0u;
				voxels.words[VOXEL_BRICKS + lane] &= ~mask;
			}
		}
		return;
	}
	ivec3 cell = ivec3(gl_GlobalInvocationID + lo * 4u);
	int my_brick = voxel_brick_index(cell);
	if ((voxels.words[VOXEL_BRICKS + (my_brick >> 5)] & (1u << (my_brick & 31))) == 0u) {
		return;
	}
	int idx = voxel_index(cell);
	uint cov = voxels.words[idx];
	if (cov != 0u) {
		voxels.words[idx] = 0u;
		uint mask = voxel_faces(cov);
		while (mask != 0u) {
			int face = findLSB(mask);
			mask &= mask - 1u;
			int slot = idx * 6 + face;
			voxels.words[VOXEL_PAYLOAD + slot] = 0u;
			voxels.words[VOXEL_LAYERS + slot] = 0u;
			voxels.words[VOXEL_SURFACES + 2 * slot] = 0u;
			voxels.words[VOXEL_SURFACES + 2 * slot + 1] = 0u;
		}
	}
}
