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

#if defined(ANGE_VOXEL_SDF_X)
layout(local_size_x = 64, local_size_y = 1, local_size_z = 1) in;
shared uint s_occ[2];
shared uint s_sdf_dl[64];
shared uint s_sdf_dr[64];
void main() {
	int x = int(gl_LocalInvocationID.x);
	int y = int(gl_WorkGroupID.y);
	int z = int(gl_WorkGroupID.z);
	if (x < 2) {
		s_occ[x] = 0u;
	}
	int brick_row_word = ((z >> 2) * 8 + (y >> 2)) >> 1;
	uint row_bits = (voxels.words[VOXEL_BRICKS + brick_row_word] >> ((y & 4) << 2)) & 0xFFFFu;
	if (row_bits == 0u) {
		if (x < 16) {
			int w = (z * 32 + y) * 16 + x;
			voxels.words[VOXEL_SDF + w] = 0x40404040u;
			voxels.words[VOXEL_SDF + 4 * VOXEL_SDF_STRIDE + w] = 0x40404040u;
		}
		return;
	}
	barrier();
	if ((row_bits & (1u << (x >> 2))) != 0u && voxel_faces(voxels.words[voxel_index(ivec3(x, y, z))]) != 0u) {
		atomicOr(s_occ[x >> 5], 1u << (x & 31));
	}
	barrier();
	uint lo = s_occ[0];
	uint hi = s_occ[1];
	if ((lo | hi) == 0u) {
		if (x < 16) {
			int w = (z * 32 + y) * 16 + x;
			voxels.words[VOXEL_SDF + w] = 0x40404040u;
			voxels.words[VOXEL_SDF + 4 * VOXEL_SDF_STRIDE + w] = 0x40404040u;
		}
		return;
	}
	uint dl = 64u;
	uint dr = 64u;
	if (x < 32) {
		uint lmask = lo << (31 - x);
		if (lmask != 0u) {
			dl = uint(31 - findMSB(lmask));
		}
		uint rmask = lo >> x;
		if (rmask != 0u) {
			dr = uint(findLSB(rmask));
		} else if (hi != 0u) {
			dr = uint(32 - x + findLSB(hi));
		}
	} else {
		int k = x - 32;
		uint lmask = hi << (31 - k);
		if (lmask != 0u) {
			dl = uint(31 - findMSB(lmask));
		} else if (lo != 0u) {
			dl = uint(x - findMSB(lo));
		}
		uint rmask = hi >> k;
		if (rmask != 0u) {
			dr = uint(findLSB(rmask));
		}
	}
	s_sdf_dl[x] = dl;
	s_sdf_dr[x] = dr;
	barrier();
	if (x < 16) {
		int w = (z * 32 + y) * 16 + x;
		voxels.words[VOXEL_SDF + w] = s_sdf_dl[4 * x] | (s_sdf_dl[4 * x + 1] << 8u) | (s_sdf_dl[4 * x + 2] << 16u) | (s_sdf_dl[4 * x + 3] << 24u);
		voxels.words[VOXEL_SDF + 4 * VOXEL_SDF_STRIDE + w] = s_sdf_dr[4 * x] | (s_sdf_dr[4 * x + 1] << 8u) | (s_sdf_dr[4 * x + 2] << 16u) | (s_sdf_dr[4 * x + 3] << 24u);
	}
}
#elif defined(ANGE_VOXEL_SDF_Y)
layout(local_size_x = 32, local_size_y = 1, local_size_z = 1) in;
shared uvec4 s_sdf_col[32];
shared uint s_any;
void main() {
	int y = int(gl_LocalInvocationID.x);
	int x4 = int(gl_WorkGroupID.x);
	int base = VOXEL_SDF + (int(gl_WorkGroupID.y) << 2) * VOXEL_SDF_STRIDE;
	int z = int(gl_WorkGroupID.z);
	if (y == 0) {
		s_any = 0u;
	}
	int w = (z * 32 + y) * 16 + x4;
	uint p = voxels.words[base + w];
	barrier();
	if (p != 0x40404040u) {
		atomicOr(s_any, 1u);
	}
	barrier();
	if (s_any == 0u) {
		voxels.words[base + 2 * VOXEL_SDF_STRIDE + w] = 0x40404040u;
		return;
	}
	s_sdf_col[y] = uvec4(p, p >> 8u, p >> 16u, p >> 24u) & 255u;
	barrier();
	uvec4 best_dn = s_sdf_col[y];
	uvec4 best_up = best_dn;
	int lim = min(32, int(max(max(best_dn.x, best_dn.y), max(best_dn.z, best_dn.w))));
	for (int r = 1; r < lim; r++) {
		uvec4 rv = uvec4(uint(r));
		if (y >= r) {
			best_dn = min(best_dn, max(rv, s_sdf_col[y - r]));
		}
		if (y + r < 32) {
			best_up = min(best_up, max(rv, s_sdf_col[y + r]));
		}
	}
	voxels.words[base + w] = best_dn.x | (best_dn.y << 8u) | (best_dn.z << 16u) | (best_dn.w << 24u);
	voxels.words[base + 2 * VOXEL_SDF_STRIDE + w] = best_up.x | (best_up.y << 8u) | (best_up.z << 16u) | (best_up.w << 24u);
}
#elif defined(ANGE_VOXEL_SDF_Z)
layout(local_size_x = 64, local_size_y = 1, local_size_z = 1) in;
shared uvec4 s_sdf_col[64];
shared uint s_any;
void main() {
	int z = int(gl_LocalInvocationID.x);
	int x4 = int(gl_WorkGroupID.x);
	int y = int(gl_WorkGroupID.y);
	int base = VOXEL_SDF + (int(gl_WorkGroupID.z) << 1) * VOXEL_SDF_STRIDE;
	if (z == 0) {
		s_any = 0u;
	}
	int w = (z * 32 + y) * 16 + x4;
	uint p = voxels.words[base + w];
	barrier();
	if (p != 0x40404040u) {
		atomicOr(s_any, 1u);
	}
	barrier();
	if (s_any == 0u) {
		voxels.words[base + VOXEL_SDF_STRIDE + w] = 0x40404040u;
		return;
	}
	s_sdf_col[z] = uvec4(p, p >> 8u, p >> 16u, p >> 24u) & 255u;
	barrier();
	uvec4 best_zn = s_sdf_col[z];
	uvec4 best_zp = best_zn;
	int lim = min(64, int(max(max(best_zn.x, best_zn.y), max(best_zn.z, best_zn.w))));
	for (int r = 1; r < lim; r++) {
		uvec4 rv = uvec4(uint(r));
		if (z >= r) {
			best_zn = min(best_zn, max(rv, s_sdf_col[z - r]));
		}
		if (z + r < 64) {
			best_zp = min(best_zp, max(rv, s_sdf_col[z + r]));
		}
	}
	voxels.words[base + w] = best_zn.x | (best_zn.y << 8u) | (best_zn.z << 16u) | (best_zn.w << 24u);
	voxels.words[base + VOXEL_SDF_STRIDE + w] = best_zp.x | (best_zp.y << 8u) | (best_zp.z << 16u) | (best_zp.w << 24u);
}
#else
layout(local_size_x = 4, local_size_y = 4, local_size_z = 4) in;
layout(push_constant, std430) uniform ClearPC {
	uint clear_bricks;
	uint pad0;
	uint pad1;
	uint pad2;
}
pc;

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
#endif
