#[compute]

#version 450

#VERSION_DEFINES

// Sparse dirty-brick clear for WorldVoxelGI geometry SSBO.
// Pass 0 (pc.clear_bricks == 0, 16x8x16 WGs): clears cells/face slots of occupied bricks.
// Pass 1 (pc.clear_bricks != 0, 1x1x1 WG, 64 lanes): clears the 64-word VOXEL_BRICKS bitmask
// in the same coherent compute domain (avoids subrange vkCmdFillBuffer cache issues on Adreno).
#define ANGE_STORE_SURFACE_RADIANCE
#define ANGE_VOXEL_CLEAR
#include "gi_voxel_common_inc.glsl"

layout(local_size_x = 4, local_size_y = 4, local_size_z = 4) in;
layout(push_constant, std430) uniform ClearPC {
	uint clear_bricks;
	uint pad0;
	uint pad1;
	uint pad2;
} pc;

void main() {
	if (pc.clear_bricks != 0u) {
		voxels.words[VOXEL_BRICKS + int(gl_LocalInvocationIndex)] = 0u;
		if (gl_LocalInvocationIndex < 6u) {
			voxels.words[VOXEL_BRICK_AABB + int(gl_LocalInvocationIndex)] = 0u;
		}
		return;
	}
	int my_brick = (int(gl_WorkGroupID.z) * (VOXEL_SIZE.y / 4) + int(gl_WorkGroupID.y)) * (VOXEL_SIZE.x / 4) + int(gl_WorkGroupID.x);
	if ((voxels.words[VOXEL_BRICKS + (my_brick >> 5)] & (1u << (my_brick & 31))) == 0u) {
		return;
	}
	ivec3 cell = ivec3(gl_GlobalInvocationID);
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
			voxels.words[VOXEL_SURFACES + 2 * slot] = 0u;
			voxels.words[VOXEL_SURFACES + 2 * slot + 1] = 0u;
		}
	}
}
