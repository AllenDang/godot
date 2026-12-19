/**************************************************************************/
/*  flora_hiz_cull.glsl.h                                                 */
/**************************************************************************/
/*                         This file is part of:                          */
/*                             GODOT ENGINE                               */
/*                        https://godotengine.org                         */
/**************************************************************************/
/* Copyright (c) 2014-present Godot Engine contributors (see AUTHORS.md). */
/* Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.                  */
/*                                                                        */
/* Permission is hereby granted, free of charge, to any person obtaining  */
/* a copy of this software and associated documentation files (the        */
/* "Software"), to deal in the Software without restriction, including    */
/* without limitation the rights to use, copy, modify, merge, publish,    */
/* distribute, sublicense, and/or sell copies of the Software, and to     */
/* permit persons to whom the Software is furnished to do so, subject to  */
/* the following conditions:                                              */
/*                                                                        */
/* The above copyright notice and this permission notice shall be         */
/* included in all copies or substantial portions of the Software.        */
/*                                                                        */
/* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,        */
/* EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF     */
/* MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. */
/* IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY   */
/* CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,   */
/* TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE      */
/* SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.                 */
/**************************************************************************/

#pragma once

// Stage 0b/0c 4D Visibility-Only GPU Culling Shaders (#version 450):
//   1. kFloraPreHizAndShadowMaskGlsl: 1/4 Reprojected Conservative Pre-Hi-Z +
//      64x64 Light-Space Shadow Receiver Bitmask.
//   2. kFloraHizMipReduceGlsl: Conservative Reversed-Z min-depth mip reducer.
//   3. kFloraResetIndirectComputeGlsl: Zero-CPU-sync indirect command reset.
//   4. kFloraMacroCellCullComputeGlsl: 32m x 32m Macro-Cell funnel (0 instance
//      reads & 0 grass micro-tiles for off-frustum / occluded cells).
//   5. kFloraInstanceClusterCullComputeGlsl: 16B Instance + 64v/96t Cluster cone
//      & Hi-Z cull + post-cull <35m Tree Pivot Wind + ShadowReceiverMask cull.

namespace ANGE {

// Shared std140 Stage-0 UBO snippet (zero >128B push constants on Vulkan/Metal/D3D12).
#define FLORA_STAGE0_CULL_UBO_DECL(BINDING_IDX) \
	layout(std140, set = 0, binding = BINDING_IDX) uniform Stage0CullUbo { \
		mat4 curr_view_proj; \
		mat4 prev_inv_view_proj; \
		mat4 sun_view_proj; \
		vec4 frustum_planes[6]; \
		vec4 cam_pos_and_proj_scale; \
		vec4 clipmap_origin_and_time; \
		vec4 dist_and_hiz_params; \
		vec4 hiz_and_prev_time; \
		uvec4 counts_and_hiz_size; \
		uvec4 max_limits_0; \
		uvec4 max_limits_1; \
		uvec4 max_limits_2; \
		vec4 thin_profiles[16]; \
		mat4 cascade_view_proj[4]; \
		uvec4 cascade_meta; \
	} \
	u_cull;

static constexpr const char *kFloraPreHizAndShadowMaskBodyGlsl = R"GLSL(
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

layout(set = 0, binding = 0) uniform sampler2D u_prev_depth;
layout(r32f, set = 0, binding = 1) uniform restrict writeonly image2D u_hiz_mip0;

layout(std430, set = 0, binding = 2) buffer ShadowReceiverMaskBuf {
    uint bits[128]; // 64x64 = 4096 bits = 128 x uint32
} u_shadow_mask;

layout(std140, set = 0, binding = 3) uniform Stage0CullUbo {
    mat4 curr_view_proj;
    mat4 prev_inv_view_proj;
    mat4 sun_view_proj;
    vec4 frustum_planes[6];
    vec4 cam_pos_and_proj_scale;
    vec4 clipmap_origin_and_time;
    vec4 dist_and_hiz_params;
    vec4 hiz_and_prev_time;
    uvec4 counts_and_hiz_size;
    uvec4 max_limits_0;
    uvec4 max_limits_1;
    uvec4 max_limits_2;
    vec4 thin_profiles[16];
    mat4 cascade_view_proj[4];
    uvec4 cascade_meta;
    vec4 sun_dir_and_cutout_dist;
} u_cull;

layout(std430, set = 0, binding = 4) buffer HizScratchBuf {
    uint words[];
} u_hiz_scratch;

layout(push_constant, std430) uniform PreHizModePush {
    uint clear_only;
    uint pad0;
    uint pad1;
    uint pad2;
} pc;

#ifdef FLORA_GROUPED_REPROJECTION
shared uint receiver_bits[128];
shared uint nearby_depth[100];

// An 8x8 source tile with a one-texel border. Moving-camera samples can
// reproject arbitrarily far outside this region.
ivec2 nearby_origin() {
    return ivec2(gl_WorkGroupID.xy) * 8 - ivec2(1);
}
#endif

void scatter_hiz_2x2(vec2 curr_uv, vec2 valid_grid, ivec2 hiz_size, uint d_bits) {
    vec2 g = curr_uv * valid_grid - vec2(0.5);
    ivec2 b = ivec2(floor(g));
    for (int dy = 0; dy <= 1; dy++) {
        int py = b.y + dy;
        if (py < 0 || py >= hiz_size.y) {
            continue;
        }
        for (int dx = 0; dx <= 1; dx++) {
            int px = b.x + dx;
            if (px < 0 || px >= hiz_size.x) {
                continue;
            }
#ifdef FLORA_GROUPED_REPROJECTION
            ivec2 offset = ivec2(px, py) - nearby_origin();
            if (all(greaterThanEqual(offset, ivec2(0))) && all(lessThan(offset, ivec2(10)))) {
                atomicMin(nearby_depth[offset.y * 10 + offset.x], d_bits);
                continue;
            }
#endif
            atomicMin(u_hiz_scratch.words[uint(py * hiz_size.x + px)], d_bits);
        }
    }
}

#ifdef FLORA_GROUPED_REPROJECTION
void process_pixel() {
#else
void main() {
#endif
    ivec2 hiz_size = ivec2(int(u_cull.counts_and_hiz_size.x), int(u_cull.counts_and_hiz_size.y));
    ivec2 dst = ivec2(gl_GlobalInvocationID.xy);
    uint flat_tid = gl_GlobalInvocationID.y * uint(max(hiz_size.x, 1)) + gl_GlobalInvocationID.x;
    if (pc.clear_only == 1u) {
        if (flat_tid < 128u) {
            u_shadow_mask.bits[flat_tid] = 0u;
        }
        if (dst.x < hiz_size.x && dst.y < hiz_size.y) {
            u_hiz_scratch.words[uint(dst.y * hiz_size.x + dst.x)] = 0x7F000000u;
        }
        return;
    }

    if (dst.x >= hiz_size.x || dst.y >= hiz_size.y) {
        return;
    }

    if (pc.clear_only == 2u) {
        uint raw_u = u_hiz_scratch.words[uint(dst.y * hiz_size.x + dst.x)];
        float final_d = (raw_u >= 0x40000000u) ? 0.0 : uintBitsToFloat(raw_u);
        imageStore(u_hiz_mip0, dst, vec4(final_d));
        return;
    }

    if (u_cull.hiz_and_prev_time.w < 0.5) {
        // Conservative far-plane (0.0 in Reversed-Z) when no history depth exists.
        imageStore(u_hiz_mip0, dst, vec4(0.0));
        // Mark all shadow receiver tiles active on frame 0 so first frame has full shadows.
        if (dst.x < 64 && dst.y < 64) {
            uint bit_idx = uint(dst.y * 64 + dst.x);
            atomicOr(u_shadow_mask.bits[bit_idx >> 5u], 1u << (bit_idx & 31u));
        }
        return;
    }

    vec2 internal_sz = vec2(max(u_cull.max_limits_2.yz, uvec2(1u)));
    vec2 valid_grid = internal_sz * 0.25;
    vec2 px_center = (vec2(dst) + 0.5) * 4.0;
    if (px_center.x >= internal_sz.x + 2.0 || px_center.y >= internal_sz.y + 2.0) {
        return;
    }
    vec2 uv = clamp(px_center / internal_sz, vec2(0.001), vec2(0.999));
    vec2 duv = 1.0 / internal_sz;

    // Sample 4 corners in previous depth; take Reversed-Z conservative minimum (furthest).
    float d0 = textureLod(u_prev_depth, clamp(uv + vec2(-duv.x, -duv.y), vec2(0.001), vec2(0.999)), 0.0).r;
    float d1 = textureLod(u_prev_depth, clamp(uv + vec2( duv.x, -duv.y), vec2(0.001), vec2(0.999)), 0.0).r;
    float d2 = textureLod(u_prev_depth, clamp(uv + vec2(-duv.x,  duv.y), vec2(0.001), vec2(0.999)), 0.0).r;
    float d3 = textureLod(u_prev_depth, clamp(uv + vec2( duv.x,  duv.y), vec2(0.001), vec2(0.999)), 0.0).r;
    float min_prev_d = min(min(d0, d1), min(d2, d3));
    float max_prev_d = max(max(d0, d1), max(d2, d3));

    float sample_d = (min_prev_d > 1e-5) ? min_prev_d : 1e-4;
    vec4 prev_ndc = vec4(uv * 2.0 - 1.0, sample_d, 1.0);
    vec4 world_p = u_cull.prev_inv_view_proj * prev_ndc;
    bool world_p_valid = abs(world_p.w) > 1e-6;
    if (world_p_valid) {
        world_p /= world_p.w;
        vec4 curr_clip = u_cull.curr_view_proj * vec4(world_p.xyz, 1.0);
        if (curr_clip.w > 0.05) {
            vec2 curr_uv = (curr_clip.xy / curr_clip.w) * 0.5 + 0.5;
            if (all(greaterThanEqual(curr_uv, vec2(0.0))) && all(lessThanEqual(curr_uv, vec2(1.0)))) {
                float reproj_d = (min_prev_d > 1e-5)
                    ? clamp((curr_clip.z / curr_clip.w) * 0.985 - 0.0005, 0.0, 1.0)
                    : 0.0;
                scatter_hiz_2x2(curr_uv, valid_grid, hiz_size, floatBitsToUint(reproj_d));
            }
        }
    }

    // Mark ShadowReceiverMask whenever ANY corner in the 4x4 block hit geometry (even on sky horizons).
    // Reuse world_p directly when min_prev_d > 1e-5 (avoids redundant mat4*vec4 + divide on ~90% of pixels).
    if (max_prev_d > 1e-5) {
        vec3 rec_world_xyz;
        bool rec_valid;
        if (min_prev_d > 1e-5) {
            rec_world_xyz = world_p.xyz;
            rec_valid = world_p_valid;
        } else {
            vec4 rec_world = u_cull.prev_inv_view_proj * vec4(uv * 2.0 - 1.0, max_prev_d, 1.0);
            rec_valid = abs(rec_world.w) > 1e-6;
            rec_world_xyz = rec_valid ? (rec_world.xyz / rec_world.w) : vec3(0.0);
        }
        if (rec_valid) {
            // u_cull.sun_view_proj is strictly orthographic (w === 1.0).
            vec2 sun_uv = (u_cull.sun_view_proj * vec4(rec_world_xyz, 1.0)).xy * 0.5 + 0.5;
            if (all(greaterThanEqual(sun_uv, vec2(0.0))) && all(lessThanEqual(sun_uv, vec2(1.0)))) {
                ivec2 st = clamp(ivec2(sun_uv * 64.0), ivec2(0), ivec2(63));
                uint bit_idx = uint(st.y * 64 + st.x);
#ifdef FLORA_GROUPED_REPROJECTION
                atomicOr(receiver_bits[bit_idx >> 5u], 1u << (bit_idx & 31u));
#else
                atomicOr(u_shadow_mask.bits[bit_idx >> 5u], 1u << (bit_idx & 31u));
#endif
            }
        }
    }
}

#ifdef FLORA_GROUPED_REPROJECTION
void main() {
    if (pc.clear_only != 0u || u_cull.hiz_and_prev_time.w < 0.5) {
        process_pixel();
        return;
    }
    uint lane = gl_LocalInvocationIndex;
    receiver_bits[lane] = 0u;
    receiver_bits[lane + 64u] = 0u;
    const uint empty_depth = 0x7f000000u;
    nearby_depth[lane] = empty_depth;
    if (lane + 64u < 100u) {
        nearby_depth[lane + 64u] = empty_depth;
    }
    barrier();
    process_pixel();
    barrier();

    for (uint i = lane; i < 128u; i += 64u) {
        uint bits = receiver_bits[i];
        if (bits != 0u) {
            atomicOr(u_shadow_mask.bits[i], bits);
        }
    }
    for (uint i = lane; i < 100u; i += 64u) {
        uint depth = nearby_depth[i];
        if (depth != empty_depth) {
            ivec2 p = nearby_origin() + ivec2(i % 10u, i / 10u);
            atomicMin(u_hiz_scratch.words[p.y * int(u_cull.counts_and_hiz_size.x) + p.x], depth);
        }
    }
}
#endif
)GLSL";

static constexpr const char *kFloraHizMipReduceGlsl = R"GLSL(#version 450

layout(local_size_x = 16, local_size_y = 16, local_size_z = 1) in;

layout(r32f, set = 0, binding = 0) uniform readonly image2D u_src_mip;
layout(r32f, set = 0, binding = 1) uniform restrict writeonly image2D u_dst1_mip;
layout(r32f, set = 0, binding = 2) uniform restrict writeonly image2D u_dst2_mip;

layout(push_constant, std430) uniform MipParams {
    ivec2 src_size;
    ivec2 dst1_size;
    ivec2 dst2_size;
    ivec2 pad;
} pc;

shared float s_m1[17][17];

float hiz_reduce8_src(ivec2 base, ivec2 max_s) {
    float d0 = imageLoad(u_src_mip, min(base + ivec2(0, 0), max_s)).r;
    float d1 = imageLoad(u_src_mip, min(base + ivec2(1, 0), max_s)).r;
    float d2 = imageLoad(u_src_mip, min(base + ivec2(0, 1), max_s)).r;
    float d3 = imageLoad(u_src_mip, min(base + ivec2(1, 1), max_s)).r;
    // Dilate by 1 extra texel for conservative odd-size & single-tap Hi-Z occlusion tests.
    float d4 = imageLoad(u_src_mip, min(base + ivec2(2, 0), max_s)).r;
    float d5 = imageLoad(u_src_mip, min(base + ivec2(2, 1), max_s)).r;
    float d6 = imageLoad(u_src_mip, min(base + ivec2(0, 2), max_s)).r;
    float d7 = imageLoad(u_src_mip, min(base + ivec2(1, 2), max_s)).r;
    return min(min(min(d0, d1), min(d2, d3)), min(min(d4, d5), min(d6, d7)));
}

void main() {
    ivec2 max_s0 = pc.src_size - ivec2(1);
    ivec2 max_s1 = pc.dst1_size - ivec2(1);
    ivec2 wg_base = ivec2(gl_WorkGroupID.xy) * 16;
    ivec2 lid = ivec2(gl_LocalInvocationID.xy);
    ivec2 dst1 = wg_base + lid;

    float m1 = hiz_reduce8_src(min(dst1, max_s1) * 2, max_s0);
    s_m1[lid.y][lid.x] = m1;
    if (dst1.x < pc.dst1_size.x && dst1.y < pc.dst1_size.y) {
        imageStore(u_dst1_mip, dst1, vec4(m1));
    }
    if (lid.x == 0) {
        s_m1[lid.y][16] = hiz_reduce8_src(min(wg_base + ivec2(16, lid.y), max_s1) * 2, max_s0);
    }
    if (lid.y == 0) {
        s_m1[16][lid.x] = hiz_reduce8_src(min(wg_base + ivec2(lid.x, 16), max_s1) * 2, max_s0);
    }
    if (lid.x == 0 && lid.y == 0) {
        s_m1[16][16] = hiz_reduce8_src(min(wg_base + ivec2(16, 16), max_s1) * 2, max_s0);
    }
    barrier();

    if (lid.x < 8 && lid.y < 8) {
        ivec2 dst2 = ivec2(gl_WorkGroupID.xy) * 8 + lid;
        if (dst2.x < pc.dst2_size.x && dst2.y < pc.dst2_size.y) {
            int bx = lid.x * 2;
            int by = lid.y * 2;
            float a0 = s_m1[by + 0][bx + 0];
            float a1 = s_m1[by + 0][bx + 1];
            float a2 = s_m1[by + 1][bx + 0];
            float a3 = s_m1[by + 1][bx + 1];
            float a4 = s_m1[by + 0][bx + 2];
            float a5 = s_m1[by + 1][bx + 2];
            float a6 = s_m1[by + 2][bx + 0];
            float a7 = s_m1[by + 2][bx + 1];
            float d_min = min(min(min(a0, a1), min(a2, a3)), min(min(a4, a5), min(a6, a7)));
            imageStore(u_dst2_mip, dst2, vec4(d_min));
        }
    }
}
)GLSL";

static constexpr const char *kFloraResetIndirectComputeGlsl = R"GLSL(#version 450

layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;

// DrawIndirect layout (non-indexed): vertex_count, instance_count, first_vertex, first_instance (4 x uint32).
// Commands:
//   [0..3]   Subpass 1a Opaque Tree Clusters (vertex_count = 288 = 96*3)
//   [4..7]   Subpass 1a Grass 5-Tri          (vertex_count = 15)
//   [8..11]  Subpass 1a Grass 2-Tri          (vertex_count = 6)
//   [12..15] Subpass 1a Grass 1-Tri          (vertex_count = 3)
//   [16..19] Subpass 1a Canopy Shells        (vertex_count = 1536 = 16*16*6)
//   [20..23] Subpass 1b Voxel Hulls          (vertex_count = 36 = 12*3)
//   [24..27] Shadow Opaque Clusters          (vertex_count = 288 = 96*3)
// DispatchIndirect commands (x, y, z, count):
//   [28..31] InstanceCull dispatch           (x = surviving_cell_count, y = 1, z = 1, count = surviving_cells)
//   [32..35] GrassBladeEmit dispatch         (x = surviving_grass_tiles, y = 1, z = 1, count = pivot_counter)
//   [36..39] Desktop TileResolve disp        (x = active_screen_tiles, y = 1, z = 1, count = surviving_insts)
// Cutout / Dither Indirect Draws + Per-Cascade Shadow Draws:
//   [40..43] Subpass 1c Woody/Foliage Cutouts(vertex_count = 288 = 96*3)
//   [44..47] Shadow Cutout Clusters (Casc 0, uploaded cutout vertex bound)
//   [48..59] Shadow Opaque Clusters (Casc 1..3)
//   [60..71] Shadow Cutout Clusters (Casc 1..3)
//   [72..75] Subpass 1c Terrain Grass Cutouts (visible cutout vertex bound)
//   [80..87] Unclamped GPU demand watermarks (cells, insts, opaque, voxels, woody_cut, grass_cut, sh_op_casc, sh_cut_casc)
layout(std430, set = 0, binding = 0) buffer IndirectCmdBuffer {
    uint words[96];
} u_cmds;

layout(push_constant, std430) uniform ResetParams {
    uint shadow_cutout_vertices;
    uint shadow_opaque_vertices;
    uint pad0;
    uint pad1;
} pc;

void main() {
    // Opaque tree clusters
    u_cmds.words[0] = 288u; u_cmds.words[1] = 0u; u_cmds.words[2] = 0u; u_cmds.words[3] = 0u;
    // Grass 5-Tri, 2-Tri, 1-Tri
    u_cmds.words[4] = 15u;  u_cmds.words[5] = 0u; u_cmds.words[6] = 0u; u_cmds.words[7] = 0u;
    u_cmds.words[8] = 6u;   u_cmds.words[9] = 0u; u_cmds.words[10] = 0u; u_cmds.words[11] = 0u;
    u_cmds.words[12] = 3u;  u_cmds.words[13] = 0u; u_cmds.words[14] = 0u; u_cmds.words[15] = 0u;
    // Canopy shells (64x64 grid = 4096 quads -> subsampled 16x16 = 256 quads * 6 = 1536 verts)
    u_cmds.words[16] = 1536u; u_cmds.words[17] = 0u; u_cmds.words[18] = 0u; u_cmds.words[19] = 0u;
    // Voxel 12-Tri box hulls
    u_cmds.words[20] = 36u; u_cmds.words[21] = 0u; u_cmds.words[22] = 0u; u_cmds.words[23] = 0u;
    // Directional shadow opaque clusters (Cascade 0)
    u_cmds.words[24] = pc.shadow_opaque_vertices; u_cmds.words[25] = 0u; u_cmds.words[26] = 0u; u_cmds.words[27] = 0u;
    // DispatchIndirect: InstanceCull, GrassBladeEmit, TileResolve
    u_cmds.words[28] = 0u; u_cmds.words[29] = 1u; u_cmds.words[30] = 1u; u_cmds.words[31] = 0u;
    u_cmds.words[32] = 0u; u_cmds.words[33] = 1u; u_cmds.words[34] = 1u; u_cmds.words[35] = 0u;
    u_cmds.words[36] = 0u; u_cmds.words[37] = 1u; u_cmds.words[38] = 1u; u_cmds.words[39] = 0u;
    // Subpass 1c Woody Cutout clusters & Stage 1 Cutout shadow clusters (Cascade 0)
    u_cmds.words[40] = 288u; u_cmds.words[41] = 0u; u_cmds.words[42] = 0u; u_cmds.words[43] = 0u;
    u_cmds.words[44] = pc.shadow_cutout_vertices; u_cmds.words[45] = 0u; u_cmds.words[46] = 0u; u_cmds.words[47] = 0u;
    // Per-cascade directional shadow opaque & cutout clusters (Cascades 1..3)
    for (uint ci = 0u; ci < 6u; ci++) {
        uint base = 48u + ci * 4u;
        u_cmds.words[base + 0u] = ci < 3u ? pc.shadow_opaque_vertices : pc.shadow_cutout_vertices;
        u_cmds.words[base + 1u] = 0u;
        u_cmds.words[base + 2u] = 0u;
        u_cmds.words[base + 3u] = 0u;
    }
    // Subpass 1c Terrain Grass Cutout clusters (isolated from woody/bush cutouts!)
    u_cmds.words[72] = 0u; u_cmds.words[73] = 0u; u_cmds.words[74] = 0u; u_cmds.words[75] = 0u;
    // Subpass 3 Translucent clusters (blend_mix / blend_add)
    u_cmds.words[76] = 288u; u_cmds.words[77] = 0u; u_cmds.words[78] = 0u; u_cmds.words[79] = 0u;
    for (uint wi = 80u; wi < 96u; wi++) {
        u_cmds.words[wi] = 0u;
    }
}
)GLSL";

static constexpr const char *kFloraMacroCellCullComputeGlsl = R"GLSL(#version 450

layout(local_size_x = 64, local_size_y = 1, local_size_z = 1) in;

struct MacroCellGpu {
    vec4 min_and_ofs; // xyz = aabb_min, w = uintBitsToFloat(instance_offset)
    vec4 max_and_cnt; // xyz = aabb_max, w = uintBitsToFloat(count_and_flags)
};

layout(std430, set = 0, binding = 0) readonly buffer MacroCellBuf {
    MacroCellGpu cells[];
} u_cells;

layout(std430, set = 0, binding = 1) buffer IndirectCmdBuffer {
    uint words[96];
} u_cmds;

layout(std430, set = 0, binding = 2) writeonly buffer SurvivingCellBuf {
    uint cell_indices[];
} u_surviving_cells;

// Packed grass micro-tile: x_m, z_m (half2), base_y_and_max_y (half2) -> uvec2
layout(std430, set = 0, binding = 3) writeonly buffer SurvivingGrassTileBuf {
    uvec2 grass_tiles[];
} u_grass_tiles;

layout(std430, set = 0, binding = 4) writeonly buffer VisibleShellBuf {
    uint shell_cells[];
} u_visible_shells;

layout(set = 0, binding = 5) uniform sampler2D u_hiz_tex;

layout(std140, set = 0, binding = 6) uniform Stage0CullUbo {
    mat4 curr_view_proj;
    mat4 prev_inv_view_proj;
    mat4 sun_view_proj;
    vec4 frustum_planes[6];
    vec4 cam_pos_and_proj_scale;
    vec4 clipmap_origin_and_time;
    vec4 dist_and_hiz_params;     // x = max_flora_dist, y = max_grass_dist, z = shell_start_dist, w = shadow_max_dist
    vec4 hiz_and_prev_time;       // x = prev_time_sec, y = hiz_mip_max, z = enable_hiz, w = has_prev_depth
    uvec4 counts_and_hiz_size;    // x = hiz_w, y = hiz_h, z = macro_cell_count, w = max_surviving_cells
    uvec4 max_limits_0;           // x = max_grass_tiles, y = max_shells, z = max_vis_clusters, w = max_vis_voxels
    uvec4 max_limits_1;           // x = max_vis_shadows, y = max_cutout_shadows, z = max_surv_inst, w = max_woody_cutouts
    uvec4 max_limits_2;           // x = max_grass_cutouts, y = internal_w, z = internal_h, w = 0
    vec4 thin_profiles[16];
    mat4 cascade_view_proj[4];
    uvec4 cascade_meta;           // x = active_mask, y = max_op_per_casc, z = max_cu_per_casc, w = motion_pad_cm
    vec4 sun_dir_and_cutout_dist; // xyz = toward_sun, w = cutout_shadow_max_dist
    vec4 cascade_axis_scales[4];  // xyz = length(row0..2) of cascade_view_proj[c], w = c0 sun cells_per_m
} u_cull;

vec4 load_frustum_plane(int i) {
    if (i == 0) return u_cull.frustum_planes[0];
    if (i == 1) return u_cull.frustum_planes[1];
    if (i == 2) return u_cull.frustum_planes[2];
    if (i == 3) return u_cull.frustum_planes[3];
    if (i == 4) return u_cull.frustum_planes[4];
    return u_cull.frustum_planes[5];
}

mat4 load_cascade_vp(uint c) {
    if (c == 0u) return u_cull.cascade_view_proj[0];
    if (c == 1u) return u_cull.cascade_view_proj[1];
    if (c == 2u) return u_cull.cascade_view_proj[2];
    return u_cull.cascade_view_proj[3];
}

vec3 load_cascade_axis_scale(uint c) {
    if (c == 0u) return u_cull.cascade_axis_scales[0].xyz;
    if (c == 1u) return u_cull.cascade_axis_scales[1].xyz;
    if (c == 2u) return u_cull.cascade_axis_scales[2].xyz;
    return u_cull.cascade_axis_scales[3].xyz;
}

bool sphere_can_cast_into_frustum(vec3 c, float r) {
    vec3 ray_dir = -u_cull.sun_dir_and_cutout_dist.xyz;
    float r_pad = r + 1.5;
    for (int i = 0; i < 6; i++) {
        vec4 pl = load_frustum_plane(i);
        if (dot(pl.xyz, c) + pl.w < -r_pad && dot(pl.xyz, ray_dir) <= 0.0) {
            return false;
        }
    }
    return true;
}

bool sphere_in_any_cascade_ortho(vec3 world_pos, float radius) {
    uint mask = u_cull.cascade_meta.x;
    if (mask == 0u) {
        return true;
    }
    float pad_m = radius * 1.12 + float(u_cull.cascade_meta.w) * 0.01;
    for (uint c = 0u; c < 4u; c++) {
        if ((mask & (1u << c)) == 0u) {
            continue;
        }
        mat4 vp = load_cascade_vp(c);
        vec4 sc = vp * vec4(world_pos, 1.0);
        if (abs(sc.w) < 1e-5) {
            return true;
        }
        float inv_w = 1.0 / sc.w;
        vec3 ndc = sc.xyz * inv_w;
        vec3 asc = load_cascade_axis_scale(c) * (pad_m * abs(inv_w));
        float rx = asc.x + 0.08;
        float ry = asc.y + 0.08;
        float rz = asc.z + 0.05;
        if (abs(ndc.x) <= 1.0 + rx && abs(ndc.y) <= 1.0 + ry && ndc.z + rz >= 0.0) {
            return true;
        }
    }
    return false;
}

bool aabb_in_frustum(vec3 bmin, vec3 bmax) {
    for (int i = 0; i < 6; i++) {
        vec4 pl = load_frustum_plane(i);
        vec3 p = vec3(
            pl.x >= 0.0 ? bmax.x : bmin.x,
            pl.y >= 0.0 ? bmax.y : bmin.y,
            pl.z >= 0.0 ? bmax.z : bmin.z);
        if (dot(pl.xyz, p) + pl.w < 0.0) {
            return false;
        }
    }
    return true;
}

bool sphere_occluded_hiz(vec3 center, float radius) {
    if (u_cull.hiz_and_prev_time.z < 0.5) {
        return false;
    }
    vec3 to_cam = u_cull.cam_pos_and_proj_scale.xyz - center;
    float dist = length(to_cam);
    if (dist <= max(radius * 2.0 + 2.0, 5.0)) {
        return false;
    }
    vec3 closest_pt = center + (to_cam / dist) * radius;
    vec4 clip = u_cull.curr_view_proj * vec4(closest_pt, 1.0);
    if (clip.w <= 0.1) {
        return false;
    }
    vec2 uv = (clip.xy / clip.w) * 0.5 + 0.5;
    if (any(lessThan(uv, vec2(0.02))) || any(greaterThan(uv, vec2(0.98)))) {
        return false;
    }
    vec2 hiz_scale = vec2(max(u_cull.max_limits_2.yz, uvec2(1u))) /
                     vec2(max(u_cull.counts_and_hiz_size.xy * 4u, uvec2(1u)));
    float closest_ndc_z = clip.z / clip.w;
    float proj_uv_rad = radius / max(clip.w, 0.5);
    float mip = clamp(ceil(log2(max(proj_uv_rad * 128.0, 1.0))), 0.0, u_cull.hiz_and_prev_time.y);
    float occluder_z = textureLod(u_hiz_tex, uv * hiz_scale, mip).r;
    float dz_tol = max(0.0035, occluder_z * ((radius * 2.0 + 0.5) / max(dist - radius, 0.5)) + 0.002);
    // Reversed-Z: smaller Z is further away.
    return occluder_z > 0.0001 && (closest_ndc_z + dz_tol < occluder_z);
}

void main() {
    uint cid = gl_GlobalInvocationID.x;
    if (cid >= u_cull.counts_and_hiz_size.z) {
        return;
    }

    vec4 mn = u_cells.cells[cid].min_and_ofs;
    vec4 mx = u_cells.cells[cid].max_and_cnt;
    vec3 bmin = mn.xyz;
    vec3 bmax = mx.xyz;
    uint count_flags = floatBitsToUint(mx.w);
    uint inst_count = count_flags & 0xFFFFFFu;
    bool has_grass = (count_flags & (1u << 24u)) != 0u;
    bool has_shell = (count_flags & (1u << 25u)) != 0u;

    vec3 center = 0.5 * (bmin + bmax);
    vec3 half_ext = 0.5 * (bmax - bmin);
    float radius = length(half_ext);
    float dist = max(0.0, length(center - u_cull.cam_pos_and_proj_scale.xyz) - radius);
    if (dist > u_cull.dist_and_hiz_params.x) {
        return;
    }

    bool in_frustum = aabb_in_frustum(bmin, bmax);
    bool cam_vis = in_frustum && !sphere_occluded_hiz(center, radius);
    bool shadow_cand = (inst_count > 0u) &&
                       (dist <= u_cull.dist_and_hiz_params.w + 24.0) &&
                       (in_frustum || sphere_can_cast_into_frustum(center, radius)) &&
                       sphere_in_any_cascade_ortho(center, radius);
    if (!cam_vis && !shadow_cand) {
        // Zero instance bytes read and zero 2m grass tiles spawned!
        return;
    }

    uint max_surviving = u_cull.counts_and_hiz_size.w;
    uint max_grass_tiles = u_cull.max_limits_0.x;
    uint max_shells = u_cull.max_limits_0.y;
    float max_grass_dist = u_cull.dist_and_hiz_params.y;
    float shell_start_dist = u_cull.dist_and_hiz_params.z;

    if ((cam_vis && inst_count > 0u && (dist <= shell_start_dist + 32.0 || !has_shell)) || shadow_cand) {
        uint slot = atomicAdd(u_cmds.words[28], 1u);
        if (slot >= (max_surviving >> 1u)) {
            atomicMax(u_cmds.words[80], slot + 1u);
        }
        if (slot < max_surviving) {
            u_surviving_cells.cell_indices[slot] = cid;
        } else {
            atomicMin(u_cmds.words[28], max_surviving);
        }
    }

    if (cam_vis && has_shell && dist >= shell_start_dist - 16.0) {
        uint s_slot = atomicAdd(u_cmds.words[17], 1u);
        if (s_slot < max_shells) {
            u_visible_shells.shell_cells[s_slot] = cid;
        } else {
            atomicMin(u_cmds.words[17], max_shells);
        }
    }

    // Spawn visible 2m x 2m grass micro-tiles strictly inside surviving close-range cells.
    if (cam_vis && has_grass && dist <= max_grass_dist) {
        for (uint tz = 0u; tz < 16u; tz++) {
            for (uint tx = 0u; tx < 16u; tx++) {
                vec3 tmin = vec3(bmin.x + float(tx) * 2.0, bmin.y, bmin.z + float(tz) * 2.0);
                vec3 tmax = vec3(tmin.x + 2.0, bmax.y + 0.8, tmin.z + 2.0);
                vec3 tc = 0.5 * (tmin + tmax);
                float td = length(tc.xz - u_cull.cam_pos_and_proj_scale.xz);
                if (td > max_grass_dist) {
                    continue;
                }
                if (!aabb_in_frustum(tmin, tmax) || sphere_occluded_hiz(tc, 1.6)) {
                    continue;
                }
                uint g_slot = atomicAdd(u_cmds.words[32], 1u);
                if (g_slot < max_grass_tiles) {
                    uint p0 = packHalf2x16(tmin.xz - u_cull.cam_pos_and_proj_scale.xz);
                    uint p1 = packHalf2x16(vec2(bmin.y, bmax.y));
                    u_grass_tiles.grass_tiles[g_slot] = uvec2(p0, p1);
                } else {
                    atomicMin(u_cmds.words[32], max_grass_tiles);
                }
            }
        }
    }
}
)GLSL";

static constexpr const char *kFloraInstanceClusterCullComputeGlsl = R"GLSL(#version 450

// Each workgroup processes 1 surviving 32m Macro-Cell in parallel across 64 threads.
layout(local_size_x = 64, local_size_y = 1, local_size_z = 1) in;

struct MacroCellGpu {
    vec4 min_and_ofs;
    vec4 max_and_cnt;
};

struct SpeciesHeaderGpu {
    vec4 min_and_rad;      // xyz = aabb_min, w = bounding_radius
    vec4 max_and_lod0_px;  // xyz = aabb_max, w = lod0_screen_px_threshold
    uvec4 cluster_ranges;  // x = lod0_ofs, y = lod0_cnt, z = lod1_ofs, w = lod1_cnt
    uvec4 shadow_and_vox;  // x = sh_ofs, y = sh_cnt, z = vox_ofs, w = vox_cnt_and_grid
};

struct SpeciesMaterialGpu {
    vec4 base_color_and_rough;
    vec4 trans_and_velvet;
    vec4 tone_and_normal;
    uvec4 tex_and_flags;
};

struct SpeciesRecordGpu {
    SpeciesHeaderGpu header;
    SpeciesMaterialGpu material;
};

struct ClusterHeaderGpu {
    vec4 min_and_vofs;
    vec4 ext_and_iofs;
    vec4 sphere;           // xyz = center, w = radius
    uvec4 cone_and_flags;  // x = packed_cone_axis_cutoff, y = lod_bounds, z = flags, w = mat_and_cutout
};

struct VisibleWorkItemGpu {
    uint instance_index;
    uint resource_index;
    uint species_and_flags;
    uint pivot_state_offset;
};

layout(std430, set = 0, binding = 0) readonly buffer SurvivingCellBuf {
    uint cell_indices[];
} u_surviving_cells;

layout(std430, set = 0, binding = 1) readonly buffer MacroCellBuf {
    MacroCellGpu cells[];
} u_cells;

layout(std430, set = 0, binding = 2) readonly buffer InstanceBuf {
    uvec4 instances[]; // 16-Byte FloraInstanceGpu
} u_instances;

layout(std430, set = 0, binding = 3) readonly buffer SpeciesTableBuf {
    SpeciesRecordGpu records[];
} u_species_table;

layout(std430, set = 0, binding = 4) readonly buffer ClusterBuf {
    ClusterHeaderGpu clusters[];
} u_clusters;

layout(std430, set = 0, binding = 5) readonly buffer ShadowReceiverMaskBuf {
    uint bits[128];
} u_shadow_mask;

layout(std430, set = 0, binding = 6) buffer IndirectCmdBuffer {
    uint words[96];
} u_cmds;

// Unified visible work buffer (4 isolated regions):
//   [0 .. max_vis_clusters)                                                        opaque clusters
//   [max_vis_clusters .. +max_vis_voxels)                                          voxel hulls
//   [max_vis_clusters + max_vis_voxels .. +max_woody_cutouts)                      woody/bush/flower cutouts
//   [max_vis_clusters + max_vis_voxels + max_woody_cutouts .. +max_grass_cutouts)  terrain grass cutouts
layout(std430, set = 0, binding = 7) writeonly buffer VisibleWorkBuf {
    VisibleWorkItemGpu items[];
} u_vis_work;

layout(std430, set = 0, binding = 8) writeonly buffer VisibleShadowBuf {
    VisibleWorkItemGpu items[];
} u_vis_shadows;

// Unified instance animation buffer: [0 .. max_surv_inst) world_pos_and_packed.
layout(std430, set = 0, binding = 9) writeonly buffer InstanceAnimBuf {
    uvec4 data[];
} u_inst_anim;

layout(set = 0, binding = 10) uniform sampler2D u_hiz_tex;
layout(set = 0, binding = 11) uniform sampler2D u_wind_clipmap;

layout(std140, set = 0, binding = 12) uniform Stage0CullUbo {
    mat4 curr_view_proj;
    mat4 prev_inv_view_proj;
    mat4 sun_view_proj;
    vec4 frustum_planes[6];
    vec4 cam_pos_and_proj_scale;
    vec4 clipmap_origin_and_time;
    vec4 dist_and_hiz_params;     // x = max_flora_dist, y = max_grass_dist, z = shell_start_dist, w = shadow_max_dist
    vec4 hiz_and_prev_time;       // x = prev_time_sec, y = hiz_mip_max, z = enable_hiz, w = has_prev_depth
    uvec4 counts_and_hiz_size;    // x = hiz_w, y = hiz_h, z = macro_cell_count, w = max_surviving_cells
    uvec4 max_limits_0;           // x = max_grass_tiles, y = max_shells, z = max_vis_clusters, w = max_vis_voxels
    uvec4 max_limits_1;           // x = max_vis_shadows, y = max_cutout_shadows, z = max_surv_inst, w = max_woody_cutouts
    uvec4 max_limits_2;           // x = max_grass_cutouts, y = internal_w, z = internal_h, w = 0
    vec4 thin_profiles[16];       // x = thin_start_m, y = thin_end_m, z = cull_far_m, w = drop_amount
    mat4 cascade_view_proj[4];
    uvec4 cascade_meta;           // x = active_mask, y = max_op_per_casc, z = max_cu_per_casc, w = motion_pad_cm
    vec4 sun_dir_and_cutout_dist; // xyz = toward_sun, w = cutout_shadow_max_dist
    vec4 cascade_axis_scales[4];  // xyz = length(row0..2) of cascade_view_proj[c], w = c0 sun cells_per_m
} u_cull;

vec4 load_frustum_plane(int i) {
    if (i == 0) return u_cull.frustum_planes[0];
    if (i == 1) return u_cull.frustum_planes[1];
    if (i == 2) return u_cull.frustum_planes[2];
    if (i == 3) return u_cull.frustum_planes[3];
    if (i == 4) return u_cull.frustum_planes[4];
    return u_cull.frustum_planes[5];
}

mat4 load_cascade_vp(uint c) {
    if (c == 0u) return u_cull.cascade_view_proj[0];
    if (c == 1u) return u_cull.cascade_view_proj[1];
    if (c == 2u) return u_cull.cascade_view_proj[2];
    return u_cull.cascade_view_proj[3];
}

vec3 load_cascade_axis_scale(uint c) {
    if (c == 0u) return u_cull.cascade_axis_scales[0].xyz;
    if (c == 1u) return u_cull.cascade_axis_scales[1].xyz;
    if (c == 2u) return u_cull.cascade_axis_scales[2].xyz;
    return u_cull.cascade_axis_scales[3].xyz;
}

bool sphere_can_cast_into_frustum(vec3 c, float r) {
    vec3 ray_dir = -u_cull.sun_dir_and_cutout_dist.xyz;
    float r_pad = r + 1.5;
    for (int i = 0; i < 6; i++) {
        vec4 pl = load_frustum_plane(i);
        if (dot(pl.xyz, c) + pl.w < -r_pad && dot(pl.xyz, ray_dir) <= 0.0) {
            return false;
        }
    }
    return true;
}

mat3 unpack_flora_basis(uint yaw_tilt) {
    float yaw = float(yaw_tilt & 0xFFu) * (6.28318530718 / 255.0);
    float up_x = float(bitfieldExtract(int(yaw_tilt), 8, 4)) * (0.65 / 7.0);
    float up_z = float(bitfieldExtract(int(yaw_tilt), 12, 4)) * (0.65 / 7.0);
    float up_y = sqrt(max(1.0 - up_x * up_x - up_z * up_z, 0.04));
    vec3 up = normalize(vec3(up_x, up_y, up_z));
    vec3 yaw_x = vec3(cos(yaw), 0.0, sin(yaw));
    vec3 axis_z = normalize(cross(yaw_x, up));
    vec3 axis_x = cross(up, axis_z);
    return mat3(axis_x, up, axis_z);
}

bool sphere_in_frustum(vec3 c, float r) {
    for (int i = 0; i < 6; i++) {
        vec4 pl = load_frustum_plane(i);
        if (dot(pl.xyz, c) + pl.w < -r) {
            return false;
        }
    }
    return true;
}

bool sphere_occluded(vec3 c, float r) {
    if (u_cull.hiz_and_prev_time.z < 0.5) {
        return false;
    }
    vec3 to_cam = u_cull.cam_pos_and_proj_scale.xyz - c;
    float d = length(to_cam);
    if (d <= max(r * 3.5 + 2.5, 5.0)) {
        return false;
    }
    vec4 clip = u_cull.curr_view_proj * vec4(c + (to_cam / d) * r, 1.0);
    if (clip.w <= 0.1) {
        return false;
    }
    vec2 uv = (clip.xy / clip.w) * 0.5 + 0.5;
    if (any(lessThan(uv, vec2(0.02))) || any(greaterThan(uv, vec2(0.98)))) {
        return false;
    }
    vec2 hiz_scale = vec2(max(u_cull.max_limits_2.yz, uvec2(1u))) /
                     vec2(max(u_cull.counts_and_hiz_size.xy * 4u, uvec2(1u)));
    float z = clip.z / clip.w;
    float mip = clamp(ceil(log2(max((r / max(clip.w, 0.5)) * 128.0, 1.0))), 0.0, u_cull.hiz_and_prev_time.y);
    float occ_z = textureLod(u_hiz_tex, uv * hiz_scale, mip).r;
    float dz_tol = max(0.0035, occ_z * ((r * 2.4 + 0.35) / max(d - r, 0.5)) + 0.002);
    return occ_z > 0.0001 && (z + dz_tol < occ_z);
}

bool sphere_in_cascade_ortho(uint c, vec3 world_pos, float radius) {
    mat4 vp = load_cascade_vp(c);
    vec4 sc = vp * vec4(world_pos, 1.0);
    if (abs(sc.w) < 1e-5) {
        return true;
    }
    float inv_w = 1.0 / sc.w;
    vec3 ndc = sc.xyz * inv_w;
    float pad_m = radius * 1.12 + float(u_cull.cascade_meta.w) * 0.01;
    vec3 asc = load_cascade_axis_scale(c) * (pad_m * abs(inv_w));
    float rx = asc.x + 0.06;
    float ry = asc.y + 0.06;
    float rz = asc.z + 0.04;
    if (abs(ndc.x) > 1.0 + rx || abs(ndc.y) > 1.0 + ry) {
        return false;
    }
    return (ndc.z + rz >= 0.0);
}

uint shadow_opaque_cmd_instance_word(uint c) {
    return (c == 0u) ? 25u : (49u + (c - 1u) * 4u);
}

uint shadow_cutout_cmd_instance_word(uint c) {
    return (c == 0u) ? 45u : (61u + (c - 1u) * 4u);
}

bool shadow_footprint_visible_c0(vec3 world_pos, float radius) {
    if (u_cull.hiz_and_prev_time.w < 0.5 || u_cull.cascade_meta.x == 0u || u_cull.cascade_meta.w > 300u) {
        return true;
    }
    vec4 sc = u_cull.sun_view_proj * vec4(world_pos, 1.0);
    if (abs(sc.w) < 1e-5) {
        return true;
    }
    vec2 suv = (sc.xy / sc.w) * 0.5 + 0.5;
    float cells_per_m = u_cull.cascade_axis_scales[0].w;
    float uv_rad = (radius * max(cells_per_m, 0.5) + 4.0) / 64.0;
    if (any(lessThan(suv - vec2(uv_rad), vec2(0.0))) ||
        any(greaterThan(suv + vec2(uv_rad), vec2(1.0)))) {
        return true;
    }
    int span = clamp(int(ceil(radius * max(cells_per_m, 0.5))) + 5, 4, 26);
    ivec2 center = ivec2(suv * 64.0);
    int x0 = clamp(center.x - span, 0, 63);
    int x1 = clamp(center.x + span, 0, 63);
    int y0 = clamp(center.y - span, 0, 63);
    int y1 = clamp(center.y + span, 0, 63);
    if (x0 > x1 || y0 > y1) {
        return false;
    }

    uint mask_lo = 0u;
    if (x0 <= 31) {
        int b1 = min(x1, 31);
        uint cnt = uint(b1 - x0 + 1);
        mask_lo = (cnt >= 32u) ? 0xFFFFFFFFu : (((1u << cnt) - 1u) << uint(x0));
    }
    uint mask_hi = 0u;
    if (x1 >= 32) {
        int b0 = max(x0, 32) - 32;
        int b1 = x1 - 32;
        uint cnt = uint(b1 - b0 + 1);
        mask_hi = (cnt >= 32u) ? 0xFFFFFFFFu : (((1u << cnt) - 1u) << uint(b0));
    }
    for (int ty = y0; ty <= y1; ty++) {
        uint row_base = uint(ty) * 2u;
        if (((u_shadow_mask.bits[row_base] & mask_lo) |
             (u_shadow_mask.bits[row_base + 1u] & mask_hi)) != 0u) {
            return true;
        }
    }
    return false;
}

void write_vis_work_item(uint slot, uint inst_i, uint res_i, uint sp_flags, uint w_meta) {
    u_vis_work.items[slot].instance_index = inst_i;
    u_vis_work.items[slot].resource_index = res_i;
    u_vis_work.items[slot].species_and_flags = sp_flags;
    u_vis_work.items[slot].pivot_state_offset = w_meta;
}

void write_vis_shadow_item(uint slot, uint inst_i, uint res_i, uint sp_flags, uint w_meta) {
    u_vis_shadows.items[slot].instance_index = inst_i;
    u_vis_shadows.items[slot].resource_index = res_i;
    u_vis_shadows.items[slot].species_and_flags = sp_flags;
    u_vis_shadows.items[slot].pivot_state_offset = w_meta;
}

vec4 load_thin_profile(uint idx) {
    switch (idx) {
        case 0u: return u_cull.thin_profiles[0];
        case 1u: return u_cull.thin_profiles[1];
        case 2u: return u_cull.thin_profiles[2];
        case 3u: return u_cull.thin_profiles[3];
        case 4u: return u_cull.thin_profiles[4];
        case 5u: return u_cull.thin_profiles[5];
        case 6u: return u_cull.thin_profiles[6];
        case 7u: return u_cull.thin_profiles[7];
        case 8u: return u_cull.thin_profiles[8];
        case 9u: return u_cull.thin_profiles[9];
        case 10u: return u_cull.thin_profiles[10];
        case 11u: return u_cull.thin_profiles[11];
        case 12u: return u_cull.thin_profiles[12];
        case 13u: return u_cull.thin_profiles[13];
        case 14u: return u_cull.thin_profiles[14];
        default: return u_cull.thin_profiles[15];
    }
}

shared uint s_surv_cnt;
shared uint s_surv_base;
shared uint s_vox_cnt;
shared uint s_vox_base;
shared uint s_max_gvtx;

void main() {
    uint lane = gl_LocalInvocationID.x;
    uint cell_slot = gl_WorkGroupID.x;
    uint cid = u_surviving_cells.cell_indices[cell_slot];
    vec4 mn = u_cells.cells[cid].min_and_ofs;
    vec4 mx = u_cells.cells[cid].max_and_cnt;
    uint inst_ofs = floatBitsToUint(mn.w);
    uint cell_flags = floatBitsToUint(mx.w);
    uint inst_cnt = cell_flags & 0xFFFFFFu;
    uint thin_profile = (cell_flags >> 26u) & 0xFu;
    vec4 thin_cfg = load_thin_profile(thin_profile);
    uint max_vis_clusters = u_cull.max_limits_0.z;
    uint max_vis_voxels = u_cull.max_limits_0.w;
    uint max_vis_shadows = u_cull.max_limits_1.x;
    uint max_vis_cutouts = u_cull.max_limits_1.w;
    uint max_grass_cutouts = u_cull.max_limits_2.x;
    uint max_translucent = u_cull.max_limits_2.w;
    uint max_surv_inst = u_cull.max_limits_1.z;
    uint cutout_work_base = max_vis_clusters + max_vis_voxels;
    uint grass_work_base = cutout_work_base + max_vis_cutouts;
    uint translucent_work_base = grass_work_base + max_grass_cutouts;

    uint local_max_gvtx = 0u;
    if (lane == 0u) {
        s_max_gvtx = 0u;
    }

    for (uint batch = 0u; batch < inst_cnt; batch += 64u) {
        if (lane == 0u) {
            s_surv_cnt = 0u;
            s_vox_cnt = 0u;
        }
        barrier();

        uint local_i = batch + lane;
        bool survived = false;
        bool cam_vis = false;
        bool is_voxel = false;
        uint cascade_hit_mask = 0u;
        vec3 world_pos = vec3(0.0);
        mat3 inst_rot = mat3(1.0);
        vec3 scale3 = vec3(1.0);
        float max_scale = 1.0;
        uint species_id = 0u;
        uint yaw_tilt = 0u;
        uint scale_tint = 0u;
        uint q_scale_xz = 0u;
        uint q_scale_yr = 0u;
        uint wind_rank = 0u;
        vec4 sp_min_and_rad = vec4(0.0);
        vec4 sp_max_and_lod0_px = vec4(0.0);
        uvec4 sp_cluster_ranges = uvec4(0u);
        uvec4 sp_shadow_and_vox = uvec4(0u);
        uint sp_shade_mode = 0u;
        float world_rad = 0.25;
        float dist = 0.5;
        float proj_px = 0.0;

        if (local_i < inst_cnt) {
            uint inst_idx = inst_ofs + local_i;
            uvec4 raw = u_instances.instances[inst_idx];

            uint pos_xy = raw.x;
            uint pos_z_yaw = raw.y;
            uint scale_sp = raw.z;
            wind_rank = raw.w;

            vec3 norm_pos = vec3(
                float(pos_xy & 0xFFFFu),
                float((pos_xy >> 16u) & 0xFFFFu),
                float(pos_z_yaw & 0xFFFFu)) * (1.0 / 65535.0);
            world_pos = mix(mn.xyz, mx.xyz, norm_pos);

            yaw_tilt = (pos_z_yaw >> 16u) & 0xFFFFu;
            scale_tint = scale_sp & 0xFFFFu;
            q_scale_xz = scale_tint & 0x3FFu;
            q_scale_yr = (wind_rank >> 10u) & 0x3Fu;
            float scale_xz = 0.10 + float(q_scale_xz) * (7.90 / 1023.0);
            float scale_y = scale_xz * ((q_scale_yr == 0u) ? 1.0 : (0.40 + float(q_scale_yr - 1u) * (2.10 / 62.0)));
            scale3 = vec3(scale_xz, scale_y, scale_xz);
            max_scale = max(scale_xz, scale_y);
            species_id = (scale_sp >> 16u) & 0xFFFFu;

            sp_min_and_rad = u_species_table.records[species_id].header.min_and_rad;
            sp_max_and_lod0_px = u_species_table.records[species_id].header.max_and_lod0_px;
            sp_shade_mode = u_species_table.records[species_id].material.tex_and_flags.y & 0xFFu;
            vec3 sp_center = 0.5 * (sp_min_and_rad.xyz + sp_max_and_lod0_px.xyz) * scale3;
            float rank_01 = float((wind_rank >> 16u) & 0xFFFFu) * (1.0 / 65535.0);

            // Conservative pre-basis distance & thinning reject (inst_rot is orthonormal,
            // so |world_center - cam| >= |world_pos - cam| - |sp_center| always holds).
            float dist_lo = max(length(world_pos - u_cull.cam_pos_and_proj_scale.xyz) - length(sp_center), 0.5);
            bool maybe_alive = true;
            if (sp_shade_mode == 1u) {
                float gf_end = clamp(thin_cfg.z, 16.0, 56.0);
                float gf_start = min(thin_cfg.x, gf_end * 0.60);
                if (dist_lo > gf_end || rank_01 > (1.0 - smoothstep(gf_start, gf_end, dist_lo))) {
                    maybe_alive = false;
                }
            } else {
                if (dist_lo > thin_cfg.z) {
                    maybe_alive = false;
                } else if (thin_cfg.w > 1e-4 && dist_lo > thin_cfg.x) {
                    float t_lo = clamp((dist_lo - thin_cfg.x) / max(thin_cfg.y - thin_cfg.x, 1.0), 0.0, 1.0);
                    if (rank_01 > (1.0 - thin_cfg.w * (t_lo * t_lo))) {
                        maybe_alive = false;
                    }
                }
            }

            if (maybe_alive) {
                inst_rot = unpack_flora_basis(yaw_tilt);
                sp_cluster_ranges = u_species_table.records[species_id].header.cluster_ranges;
                sp_shadow_and_vox = u_species_table.records[species_id].header.shadow_and_vox;
                vec3 world_center = world_pos + (inst_rot * sp_center);
                world_rad = max(sp_min_and_rad.w * max_scale, 0.25);

                dist = max(length(world_center - u_cull.cam_pos_and_proj_scale.xyz), 0.5);
                bool dist_ok = true;
                if (sp_shade_mode == 1u) {
                    float gf_end = clamp(thin_cfg.z, 16.0, 56.0);
                    float gf_start = min(thin_cfg.x, gf_end * 0.60);
                    if (dist > gf_end) {
                        dist_ok = false;
                    } else {
                        float keep_prob = 1.0 - smoothstep(gf_start, gf_end, dist);
                        if (rank_01 > keep_prob) {
                            dist_ok = false;
                        }
                    }
                } else {
                    if (dist > thin_cfg.z) {
                        dist_ok = false;
                    } else if (thin_cfg.w > 1e-4 && dist > thin_cfg.x) {
                        float t_thin = clamp((dist - thin_cfg.x) / max(thin_cfg.y - thin_cfg.x, 1.0), 0.0, 1.0);
                        float keep_prob = 1.0 - thin_cfg.w * (t_thin * t_thin);
                        if (rank_01 > keep_prob) {
                            dist_ok = false;
                        }
                    }
                }

                if (dist_ok) {
                    bool in_frustum = sphere_in_frustum(world_center, world_rad);
                    cam_vis = in_frustum && !sphere_occluded(world_center, world_rad);
                    bool can_cast_shadow = (sp_shadow_and_vox.y > 0u) &&
                                           (dist < u_cull.dist_and_hiz_params.w + world_rad * 2.0) &&
                                           (in_frustum || sphere_can_cast_into_frustum(world_center, world_rad));
                    if (cam_vis || can_cast_shadow) {
                        if (can_cast_shadow) {
                            uint active_mask = u_cull.cascade_meta.x;
                            if (active_mask == 0u) {
                                cascade_hit_mask = 0xFu;
                            } else {
                                for (uint c = 0u; c < 4u; c++) {
                                    if ((active_mask & (1u << c)) == 0u) {
                                        continue;
                                    }
                                    if (!sphere_in_cascade_ortho(c, world_center, world_rad)) {
                                        continue;
                                    }
                                    if (c == 0u && !shadow_footprint_visible_c0(world_center, world_rad)) {
                                        continue;
                                    }
                                    cascade_hit_mask |= (1u << c);
                                }
                            }
                        }
                        if (cam_vis || cascade_hit_mask != 0u) {
                            survived = true;
                        }
                    }
                }
            }
        }

        // Workgroup-coalesced surviving-instance slot allocation (1 global atomicAdd per 64-lane batch).
        uint local_surv_slot = 0u;
        if (survived) {
            local_surv_slot = atomicAdd(s_surv_cnt, 1u);
        }
        barrier();
        if (s_surv_cnt == 0u) {
            continue;
        }
        if (lane == 0u) {
            s_surv_base = atomicAdd(u_cmds.words[39], s_surv_cnt);
            uint end_surv = s_surv_base + s_surv_cnt;
            if (end_surv > (max_surv_inst >> 1u)) {
                atomicMax(u_cmds.words[81], end_surv);
            }
            if (end_surv > max_surv_inst) {
                atomicMin(u_cmds.words[39], max_surv_inst);
            }
        }
        barrier();

        uint surv_slot = s_surv_base + local_surv_slot;
        bool emit_ok = survived && (surv_slot < max_surv_inst);
        uint local_vox_slot = 0u;
        if (emit_ok && cam_vis) {
            proj_px = (world_rad * 2.0 * u_cull.cam_pos_and_proj_scale.w) / dist;
            bool has_voxels = (sp_shadow_and_vox.w & 0xFFFFu) != 0u;
            if (!(proj_px >= 18.0 || dist < 115.0 || !has_voxels) && proj_px >= 2.5) {
                is_voxel = true;
                local_vox_slot = atomicAdd(s_vox_cnt, 1u);
            }
        }
        barrier();
        if (lane == 0u && s_vox_cnt > 0u) {
            s_vox_base = atomicAdd(u_cmds.words[21], s_vox_cnt);
            uint end_vox = s_vox_base + s_vox_cnt;
            if (end_vox > (max_vis_voxels >> 1u)) {
                atomicMax(u_cmds.words[83], end_vox);
            }
            if (end_vox > max_vis_voxels) {
                atomicMin(u_cmds.words[21], max_vis_voxels);
            }
        }
        barrier();

        if (!emit_ok) {
            continue;
        }

        uint packed_ys = (yaw_tilt & 0xFFFFu) | (q_scale_xz << 16u) | (q_scale_yr << 26u);
        u_inst_anim.data[surv_slot] = uvec4(floatBitsToUint(world_pos), packed_ys);

        // Pack species local height + wind phase + tuft flag directly into VisibleWorkItemGpu
        // (0-slot analytical travelling wind wave for 100% of surviving trees & grass!).
        float phase_01 = float(wind_rank & 0x3FFu) * (1.0 / 1023.0);
        float sp_height = max(sp_max_and_lod0_px.y - min(sp_min_and_rad.y, 0.0), 0.35);
        bool is_tuft = (sp_shade_mode == 1u) || (sp_height * scale3.y < 1.8);
        float signed_phase = is_tuft ? -(phase_01 + 0.01) : (phase_01 + 0.01);
        uint wind_meta = packHalf2x16(vec2(sp_height, signed_phase));
        uint rank_u8_bits = (((wind_rank >> 16u) >> 8u) & 0xFFu) << 24u;

        if (cam_vis) {
            bool has_voxels = (sp_shadow_and_vox.w & 0xFFFFu) != 0u;
            if (proj_px >= 18.0 || dist < 115.0 || !has_voxels) {
                bool use_lod0 = (dist < 38.0 && proj_px >= sp_max_and_lod0_px.w) || (sp_cluster_ranges.w == 0u);
                uint c_ofs = use_lod0 ? sp_cluster_ranges.x : sp_cluster_ranges.z;
                uint c_cnt = use_lod0 ? sp_cluster_ranges.y : sp_cluster_ranges.w;
                if (!use_lod0 && proj_px < 40.0 && dist >= 68.0) {
                    c_cnt = max((c_cnt + 1u) >> 1u, min(c_cnt, 2u));
                }

                for (uint ci = 0u; ci < c_cnt; ci++) {
                    uint cl_idx = c_ofs + ci;
                    vec4 ch_sphere = u_clusters.clusters[cl_idx].sphere;
                    uvec4 ch_cone_and_flags = u_clusters.clusters[cl_idx].cone_and_flags;
                    vec3 lc = ch_sphere.xyz * scale3;
                    vec3 wc = world_pos + (inst_rot * lc);
                    float wr = ch_sphere.w * max_scale;

                    // Cluster cone backface cull (for single-sided bark & opaque canopy core).
                    vec4 cone = unpackSnorm4x8(ch_cone_and_flags.x);
                    if (cone.w > -0.95) {
                        vec3 world_axis = normalize(inst_rot * vec3(cone.x * scale3.y, cone.y * scale3.x, cone.z * scale3.y));
                        vec3 view_dir = normalize(wc - u_cull.cam_pos_and_proj_scale.xyz);
                        if (dot(view_dir, world_axis) > cone.w + 0.08) {
                            continue;
                        }
                    }

                    if (!sphere_in_frustum(wc, wr) || sphere_occluded(wc, wr)) {
                        continue;
                    }

                    uint item_spf = species_id | ((scale_tint >> 10u) << 16u) | rank_u8_bits;

                    bool is_translucent = (ch_cone_and_flags.z & (1u << 16u)) != 0u;
                    bool is_cutout = (ch_cone_and_flags.z & ((1u << 12u) | (1u << 13u))) != 0u;
                    uint cl_bucket = (ch_cone_and_flags.w >> 16u) & 0x7Fu;
                    if (is_translucent) {
                        uint out_idx = atomicAdd(u_cmds.words[77], 1u);
                        if (out_idx >= (max_translucent >> 1u)) {
                            atomicMax(u_cmds.words[88], out_idx + 1u);
                        }
                        if (out_idx < max_translucent) {
                            write_vis_work_item(translucent_work_base + out_idx, surv_slot, cl_idx, item_spf, wind_meta);
                        } else {
                            atomicMin(u_cmds.words[77], max_translucent);
                        }
                    } else if (!is_cutout) {
                        uint out_idx = atomicAdd(u_cmds.words[1], 1u);
                        if (out_idx >= (max_vis_clusters >> 1u)) {
                            atomicMax(u_cmds.words[82], out_idx + 1u);
                        }
                        if (out_idx < max_vis_clusters) {
                            write_vis_work_item(out_idx, surv_slot, cl_idx, item_spf, wind_meta);
                        } else {
                            atomicMin(u_cmds.words[1], max_vis_clusters);
                        }
                    } else if (sp_shade_mode == 1u && cl_bucket == 0u) {
                        uint out_idx = atomicAdd(u_cmds.words[73], 1u);
                        if (out_idx >= (max_grass_cutouts >> 1u)) {
                            atomicMax(u_cmds.words[85], out_idx + 1u);
                        }
                        if (out_idx < max_grass_cutouts) {
                            uint triangles = floatBitsToUint(u_clusters.clusters[cl_idx].ext_and_iofs.w) >> 24u;
                            local_max_gvtx = max(local_max_gvtx, triangles * 3u);
                            write_vis_work_item(grass_work_base + out_idx, surv_slot, cl_idx, item_spf, wind_meta);
                        } else {
                            atomicMin(u_cmds.words[73], max_grass_cutouts);
                        }
                    } else {
                        uint out_idx = atomicAdd(u_cmds.words[41], 1u);
                        if (out_idx >= (max_vis_cutouts >> 1u)) {
                            atomicMax(u_cmds.words[84], out_idx + 1u);
                        }
                        if (out_idx < max_vis_cutouts) {
                            write_vis_work_item(cutout_work_base + out_idx, surv_slot, cl_idx, item_spf, wind_meta);
                        } else {
                            atomicMin(u_cmds.words[41], max_vis_cutouts);
                        }
                    }
                }
            } else if (is_voxel) {
                uint v_idx = s_vox_base + local_vox_slot;
                if (v_idx < max_vis_voxels) {
                    write_vis_work_item(
                        max_vis_clusters + v_idx,
                        surv_slot,
                        (sp_shadow_and_vox.z >> 16u) & 0xFFFFu,
                        species_id | ((scale_tint >> 10u) << 16u) | rank_u8_bits,
                        wind_meta);
                }
            }
        }

        // Per-cascade directional shadow emission:
        if (cascade_hit_mask != 0u) {
            uint max_op_per_casc = max(u_cull.cascade_meta.y, 1024u);
            uint max_cu_per_casc = max(u_cull.cascade_meta.z, 1024u);
            float cutout_sh_dist = u_cull.sun_dir_and_cutout_dist.w;
            bool allow_cutout_c0 = (dist < cutout_sh_dist + world_rad);
            if (sp_shade_mode == 1u && !allow_cutout_c0) {
                cascade_hit_mask = 0u;
            }
            bool has_active_casc = (u_cull.cascade_meta.x != 0u);
            uint sh_ofs = sp_shadow_and_vox.x;
            uint sh_cnt_full = sp_shadow_and_vox.y;
            uint sh_cnt_far = max((sh_cnt_full + 1u) >> 1u, min(sh_cnt_full, 2u));
            if (cascade_hit_mask != 0u && (world_rad >= 0.85 || dist < 24.0)) {
                for (uint si = 0u; si < sh_cnt_full; si++) {
                    bool in_far_subset = (si < sh_cnt_far);
                    uint cl_c_mask = in_far_subset ? cascade_hit_mask : (cascade_hit_mask & (allow_cutout_c0 ? 1u : 0u));
                    if (cl_c_mask == 0u) {
                        break;
                    }
                    uint sh_cl_idx = sh_ofs + si;
                    vec4 sh_sphere = u_clusters.clusters[sh_cl_idx].sphere;
                    uvec4 sh_cf = u_clusters.clusters[sh_cl_idx].cone_and_flags;
                    bool sh_cutout = (sh_cf.z & ((1u << 12u) | (1u << 13u))) != 0u;
                    vec3 sh_wc = world_pos + (inst_rot * (sh_sphere.xyz * scale3));
                    float sh_wr = sh_sphere.w * max_scale;
                    uint sh_spf = species_id | rank_u8_bits;
                    for (uint c = 0u; c < 4u; c++) {
                        if ((cl_c_mask & (1u << c)) == 0u) {
                            continue;
                        }
                        if (has_active_casc && !sphere_in_cascade_ortho(c, sh_wc, sh_wr)) {
                            continue;
                        }
                        // Preserve the far caster subset and the terrain-grass policy.
                        bool emit_as_cutout = sh_cutout && (c == 0u ? allow_cutout_c0 : sp_shade_mode != 1u);
                        if (sh_cutout && !emit_as_cutout && !in_far_subset) {
                            continue;
                        }
                        if (!emit_as_cutout) {
                            uint cmd_w = shadow_opaque_cmd_instance_word(c);
                            uint s_out = atomicAdd(u_cmds.words[cmd_w], 1u);
                            if (s_out >= (max_op_per_casc >> 1u)) {
                                atomicMax(u_cmds.words[86], s_out + 1u);
                            }
                            if (s_out < max_op_per_casc) {
                                write_vis_shadow_item(c * max_op_per_casc + s_out, surv_slot, sh_cl_idx, sh_spf, wind_meta);
                            } else {
                                atomicMin(u_cmds.words[cmd_w], max_op_per_casc);
                            }
                        } else {
                            uint cmd_w = shadow_cutout_cmd_instance_word(c);
                            uint s_out = atomicAdd(u_cmds.words[cmd_w], 1u);
                            if (s_out >= (max_cu_per_casc >> 1u)) {
                                atomicMax(u_cmds.words[87], s_out + 1u);
                            }
                            if (s_out < max_cu_per_casc) {
                                write_vis_shadow_item(max_vis_shadows + c * max_cu_per_casc + s_out, surv_slot, sh_cl_idx, sh_spf, wind_meta);
                            } else {
                                atomicMin(u_cmds.words[cmd_w], max_cu_per_casc);
                            }
                        }
                    }
                }
            }
        }
    }

    if (local_max_gvtx > 0u) {
        atomicMax(s_max_gvtx, local_max_gvtx);
    }
    barrier();
    if (lane == 0u && s_max_gvtx > 0u) {
        atomicMax(u_cmds.words[72], s_max_gvtx);
    }
}
)GLSL";

// Stable material partition of the woody cutout work list. Draws retain the
// original slot for VisID and keep equal-depth fragments in submission order.
static constexpr const char *kFloraClusterBucketsGlsl = R"GLSL(#version 450
layout(local_size_x = 128) in;
layout(std430, binding = 0) readonly buffer Commands { uint words[]; } input_cmd;
layout(std430, binding = 1) readonly buffer Work { uvec4 items[]; } work;
layout(std430, binding = 2) readonly buffer Clusters { uvec4 words[]; } clusters;
layout(std430, binding = 3) buffer Buckets {
    uvec4 draw[128];
    uint first[128];
    uint data[];
} buckets;
layout(std430, binding = 4) readonly buffer BucketVertexCounts { uint values[]; } vertex_counts;
layout(push_constant, std430) uniform Params { uint base, capacity, phase, cmd_word; } pc;
shared uint b_mask[128][16];
shared uint counts[128];
void main() {
    uint lane = gl_LocalInvocationID.x;
    uint tile = gl_WorkGroupID.x;
    uint work_count = min(input_cmd.words[pc.cmd_word + 1u], pc.capacity);
    uint tiles = (work_count + 511u) / 512u;
    // One lane per material converts tile counts into stable output offsets.
    if (pc.phase == 1u) {
        uint total = 0u;
        for (uint i = 0u; i < tiles; ++i) {
            uint word = pc.capacity + i * 128u + lane;
            uint count = buckets.data[word];
            buckets.data[word] = total;
            total += count;
        }
        counts[lane] = total;
        buckets.draw[lane] = uvec4(vertex_counts.values[lane], total, 0u, 0u);
        // One conservative screen-space resolve quad (6 verts) per populated custom bucket;
        // fullscreen triangle fallback ignores vertex indices >= 3.
        uint command = pc.capacity + ((pc.capacity + 511u) / 512u) * 128u + lane * 4u;
        buckets.data[command] = 6u;
        buckets.data[command + 1u] = total > 0u ? 1u : 0u;
        buckets.data[command + 2u] = 0u;
        buckets.data[command + 3u] = 0u;
        // One Stage 1.5 Pre-Eval DispatchIndirectCommand (x = total visible clusters, y = 1, z = 1).
        uint disp_cmd = command + 128u * 4u;
        buckets.data[disp_cmd] = total;
        buckets.data[disp_cmd + 1u] = 1u;
        buckets.data[disp_cmd + 2u] = 1u;
        buckets.data[disp_cmd + 3u] = 0u;
        barrier();
        uint offset = 0u;
        for (uint i = 0u; i < lane; ++i) {
            offset += counts[i];
        }
        buckets.first[lane] = offset;
        return;
    }
    if (tile >= tiles) {
        return;
    }
    uint size = min(512u, work_count - tile * 512u);
    uint word = pc.capacity + tile * 128u + lane;
    if (pc.phase == 0u) {
        counts[lane] = 0u;
        barrier();
        for (uint i = lane; i < size; i += 128u) {
            uint cluster = work.items[pc.base + tile * 512u + i].y;
            uint bucket = (clusters.words[cluster * 4u + 3u].w >> 16u) & 127u;
            atomicAdd(counts[bucket], 1u);
        }
        barrier();
        buckets.data[word] = counts[lane];
    } else {
        for (uint w = 0u; w < 16u; ++w) {
            b_mask[lane][w] = 0u;
        }
        barrier();
        uint base_idx = tile * 512u;
        for (uint i = lane; i < size; i += 128u) {
            uint cluster = work.items[pc.base + base_idx + i].y;
            uint bucket = (clusters.words[cluster * 4u + 3u].w >> 16u) & 127u;
            atomicOr(b_mask[bucket][i >> 5u], 1u << (i & 31u));
        }
        barrier();
        uint dst = buckets.first[lane] + buckets.data[word];
        for (uint w = 0u; w < 16u; ++w) {
            uint m = b_mask[lane][w];
            while (m != 0u) {
                uint bit = uint(findLSB(m));
                m &= (m - 1u);
                buckets.data[dst++] = base_idx + (w << 5u) + bit;
            }
        }
    }
}
)GLSL";

} // namespace ANGE
