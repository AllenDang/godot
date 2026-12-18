/**************************************************************************/
/*  flora_vis_raster.glsl.h                                               */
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

// Stage 1 (Shadow) & Stage 2 Subpass 1 (Visibility Buffer) Shaders (#version 450):
//   - Subpass 1a: Pure-opaque 3D Clusters, 5/2/1-Tri Grass Blades, Canopy Shells (0 discard!)
//   - Subpass 1b: 12-Tri Tight Voxel Hull with 20-step bitwise uvec2 3D DDA
//   - Subpass 1c: Alpha-cutout / IGN blue-noise dithered 3D foliage clusters (1 coverage-mip fetch)
//   - Shadow Pass: Depth-only 0-discard opaque clusters + <38m cutout leaf shadows

namespace ANGE {

static constexpr const char *kFloraOpaqueVisFragGlsl = R"GLSL(#version 450

layout(location = 0) flat in uint v_vis_id;
layout(location = 0) out uint out_vis_id;

void main() {
    out_vis_id = v_vis_id;
}
)GLSL";

static constexpr const char *kFloraShadowEmptyFragGlsl = R"GLSL(#version 450

void main() {
}
)GLSL";

static constexpr const char *kFloraClusterVisVertBodyGlsl = R"GLSL(
struct VisibleWorkItemGpu {
    uint instance_index;
    uint resource_index;
    uint species_and_flags;
    uint pivot_state_offset;
};

struct ClusterHeaderGpu {
    vec4 min_and_vofs;
    vec4 ext_and_iofs;
    vec4 sphere;
    uvec4 cone_and_flags;
};

layout(std430, set=0, binding=9) readonly buffer OpaqueBuckets {
    uvec4 draw[128];
    uint first[128];
    uint indices[];
} opaque_buckets;
layout(std430, set = 0, binding = 0) readonly buffer VisibleClusterBuf {
    VisibleWorkItemGpu items[];
} u_vis_items;

layout(std430, set = 0, binding = 1) readonly buffer ClusterHeaderBuf {
    ClusterHeaderGpu clusters[];
} u_clusters;

layout(std430, set = 0, binding = 2) readonly buffer ClusterGeomBuf {
    uint words[];
} u_cluster_geom;

layout(std430, set = 0, binding = 3) readonly buffer InstanceAnimBuf {
    uvec4 data[];
} u_inst_anim;

#ifdef FLORA_CUSTOM_VERTEX
layout(std140, set = 0, binding = 12) uniform ResolveParamsUbo {
    mat4 curr_view_proj;
    mat4 curr_unjittered_vp;
    mat4 prev_unjittered_vp;
    mat4 sun_view_proj[4];
    mat4 view_matrix;
    mat4 inv_view_matrix;
    mat4 proj_matrix;
    vec4 viewport_and_inv;
    vec4 cam_pos_and_time;
    vec4 prev_time_and_flags;
    vec4 sun_dir_and_energy;
    vec4 sun_color_and_base_y;
    vec4 sky_ambient;
    vec4 bounce_origin_and_ext;
    vec4 fog_color_and_density;
    vec4 grass_tip_and_velvet;
    vec4 shadow_atlas_rect[4];
    vec4 shadow_cascade_texel;
    vec4 shadow_atlas_inv_size;
    vec4 wind_dir_speed_strength;
    vec4 terrain_origin_and_inv;
    vec4 terrain_shadow_params;
    vec4 grass_root_and_blend;
    vec4 grass_ground_mix;
    vec4 rvt_ca0;
    vec4 rvt_ca1;
    vec4 rvt_ca2;
    vec4 rvt_ca3;
    vec4 rvt_ca4;
    vec4 rvt_ca5;
    vec4 rvt_ly0;
    vec4 rvt_ly1;
    vec4 rvt_ly2;
    vec4 rvt_ly3;
    vec4 rvt_ly4;
    vec4 rvt_ly5;
    uvec4 rvt_meta;
    vec4 tone_map_origin_and_inv;
    vec4 bounce_gi_lut[8];
    vec4 sun_dir_view_and_inv_ext;
    vec4 sun_radiance_pi_and_inv_y;
    vec4 world_up_view_and_pad;
    uvec4 local_light_counts;
    vec4 local_light_grid_rect;
    uvec4 local_light_grid[64];
    vec4 local_lights[96];
} u_res_ubo;
vec4 load_resolve_rvt_ca(int idx) {
    if (idx == 0) return u_res_ubo.rvt_ca0;
    if (idx == 1) return u_res_ubo.rvt_ca1;
    if (idx == 2) return u_res_ubo.rvt_ca2;
    if (idx == 3) return u_res_ubo.rvt_ca3;
    if (idx == 4) return u_res_ubo.rvt_ca4;
    return u_res_ubo.rvt_ca5;
}
vec4 load_resolve_rvt_ly(int idx) {
    if (idx == 0) return u_res_ubo.rvt_ly0;
    if (idx == 1) return u_res_ubo.rvt_ly1;
    if (idx == 2) return u_res_ubo.rvt_ly2;
    if (idx == 3) return u_res_ubo.rvt_ly3;
    if (idx == 4) return u_res_ubo.rvt_ly4;
    return u_res_ubo.rvt_ly5;
}
layout(set = 0, binding = 15) uniform sampler2DArray u_rvt_albedo_rough;
layout(set = 0, binding = 19) uniform sampler2D u_custom_tex0;
layout(set = 0, binding = 20) uniform sampler2D u_custom_tex1;
layout(set = 0, binding = 21) uniform sampler2D u_custom_tex2;
layout(set = 0, binding = 22) uniform sampler2D u_custom_tex3;
layout(set = 0, binding = 23) uniform sampler2D u_custom_tex4;
layout(set = 0, binding = 24) uniform sampler2D u_custom_tex5;
layout(std140, set = 0, binding = 25) uniform CustomFloraMatUbo {
    vec4 params[32];
} u_custom_mat;
#endif

layout(push_constant, std430) uniform ClusterVisPush {
    mat4 view_proj;
    vec4 wind_flutter_time; // x = time_sec, y = flutter_amp, z = is_shadow, w = frame_mod
    vec4 cam_pos_world;     // xyz = cam_pos, w = 0
    vec4 wind_params;       // xy = wind_dir_xz, z = wind_speed, w = wind_strength_rad
    uvec4 bucket_and_ofs;   // x = work_offset, y = filter_bucket_enable, z = target_bucket, w = vis_payload_offset
} pc;

#ifndef FLORA_SHADOW_PASS
layout(location = 0) flat out uint v_vis_id;
#endif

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

vec2 unpack_flora_scales(uint packed_w) {
    uint q_xz = (packed_w >> 16u) & 0x3FFu;
    uint q_yr = (packed_w >> 26u) & 0x3Fu;
    float sxz = max(0.10 + float(q_xz) * (7.90 / 1023.0), 0.05);
    float sy = sxz * ((q_yr == 0u) ? 1.0 : (0.40 + float(q_yr - 1u) * (2.10 / 62.0)));
    return vec2(sxz, max(sy, 0.05));
}

vec3 unpack_oct_normal16_vis(uint packed) {
    int sx = bitfieldExtract(int(packed), 0, 8);
    int sy = bitfieldExtract(int(packed), 8, 8);
    vec2 o = clamp(vec2(float(sx), float(sy)) * (1.0 / 127.0), vec2(-1.0), vec2(1.0));
    vec3 n = vec3(o.x, o.y, 1.0 - abs(o.x) - abs(o.y));
    float t = max(-n.z, 0.0);
    n.x += (n.x >= 0.0) ? -t : t;
    n.y += (n.y >= 0.0) ? -t : t;
    return normalize(n);
}

float flora_wind_hash(vec2 p) {
    return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453);
}

float flora_wind_noise(vec2 p) {
    vec2 i = floor(p);
    vec2 f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    float a = flora_wind_hash(i);
    float b = flora_wind_hash(i + vec2(1.0, 0.0));
    float c = flora_wind_hash(i + vec2(0.0, 1.0));
    float d = flora_wind_hash(i + vec2(1.0, 1.0));
    return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}

vec3 eval_flora_wind_sway(
    vec3 inst_pos,
    vec3 local_pos,
    float scale,
    uint surf_tag,
    float v_tip,
    uint packed_wind_meta,
    vec4 wind_dir_speed_strength,
    float time_sec)
{
    float strength_rad = wind_dir_speed_strength.w;
    if (strength_rad <= 1e-4 || local_pos.y <= 1e-3) {
        return vec3(0.0);
    }
    vec2 dir = normalize(wind_dir_speed_strength.xy + vec2(1e-5, 0.0));
    float wind_speed = max(wind_dir_speed_strength.z, 0.1);
    vec2 hm = unpackHalf2x16(packed_wind_meta);
    float sp_height = max(hm.x, 0.35);
    bool is_tuft = (hm.y < 0.0);
    float phase = clamp(abs(hm.y) - 0.01, 0.0, 1.0);

    float wind_scale = is_tuft ? 0.12 : 0.055;
    vec2 sample_at = inst_pos.xz * wind_scale - dir * (time_sec * wind_speed * 0.42);
    float gust = mix(-0.2, 1.0, flora_wind_noise(sample_at));

    float t = clamp(local_pos.y / sp_height, 0.0, 1.0);
    float w = is_tuft ? (t * t) : (t * sqrt(t));
    float bend = strength_rad * (gust + (2.0 * phase - 1.0) * 0.15) * w;
    float flutter = (surf_tag >= 2u)
        ? (strength_rad * 0.35 *
           sin(time_sec * wind_speed * 2.4 + phase * 6.28318530718 +
               local_pos.x * 1.9 + local_pos.z * 1.7) *
           w * mix(0.35, 1.0, v_tip))
        : 0.0;
    float a = clamp(bend + flutter, -0.65, 0.65);

    float y_world = max(local_pos.y * scale, 0.0);
    vec2 lean_xz = dir * (y_world * sin(a));
    float drop_y = -y_world * (1.0 - cos(a));
    return vec3(lean_xz.x, drop_y, lean_xz.y);
}

vec3 apply_terrain_grass_tuft_shaping(vec3 lp, vec2 uv, vec2 root_xz) {
    float seed = fract(sin(dot(root_xz, vec2(39.3468, 11.1351))) * 42537.157);
    float bh = clamp(1.0 - uv.y, 0.0, 1.0);
    vec3 p = lp;
    p.xz *= mix(0.92, 1.12, seed);
    float lr = fract(sin(dot(floor(p.xz * 22.0 + 0.5) + floor(root_xz * 3.1), vec2(127.1, 311.7))) * 43758.5453123);
    vec2 bd = (length(p.xz) > 0.008) ? normalize(p.xz) : vec2(cos(seed * 6.2831853), sin(seed * 6.2831853));
    float tr = (lr - 0.5) * 1.25 + (seed - 0.5) * 0.65;
    float ct = cos(tr);
    float st = sin(tr);
    vec2 ad = normalize(mat2(vec2(ct, st), vec2(-st, ct)) * bd + vec2(0.22, 0.15));
    p.xz += ad * max(p.y, 0.0) * mix(bh, bh * bh, 0.58) * mix(0.22, 0.48, fract(seed * 5.71 + lr * 0.63));
    return p;
}
)GLSL";

static constexpr const char *kFloraClusterVisVertMainGlsl = R"GLSL(
void main() {
    uint work_idx = uint(gl_InstanceIndex);
    uint vert_slot = uint(gl_VertexIndex);
    uint local_tri = vert_slot / 3u;
    uint corner = vert_slot - local_tri * 3u;

#ifndef FLORA_SHADOW_PASS
    if (pc.bucket_and_ofs.y != 0u) {
        work_idx = opaque_buckets.indices[opaque_buckets.first[pc.bucket_and_ofs.z] + work_idx];
    }
#endif
    VisibleWorkItemGpu item = u_vis_items.items[pc.bucket_and_ofs.x + work_idx];
    ClusterHeaderGpu ch = u_clusters.clusters[item.resource_index];

    uint iofs_and_cnt = floatBitsToUint(ch.ext_and_iofs.w);
    uint tri_ofs = iofs_and_cnt & 0xFFFFFFu;
    uint tri_cnt = (iofs_and_cnt >> 24u) & 0xFFu;

    if (local_tri >= tri_cnt) {
        gl_Position = vec4(0.0, 0.0, 0.0, 0.0);
#ifndef FLORA_SHADOW_PASS
        v_vis_id = 0u;
#endif
        return;
    }

    uint packed_tri = u_cluster_geom.words[tri_ofs + local_tri];
    uint local_vtx = (packed_tri >> (corner * 8u)) & 0x3Fu;
    bool has_ext_vtx = (ch.cone_and_flags.z & (1u << 14u)) != 0u;
    uint vtx_stride = has_ext_vtx ? 6u : 4u;
    uint vtx_base = floatBitsToUint(ch.min_and_vofs.w) + local_vtx * vtx_stride;

    uint w0 = u_cluster_geom.words[vtx_base + 0u];
#if !defined(FLORA_SHADOW_PASS) || defined(FLORA_CUSTOM_VERTEX)
    uint w1 = u_cluster_geom.words[vtx_base + 1u];
#endif
    uint w2 = u_cluster_geom.words[vtx_base + 2u];

    vec3 q_pos = vec3(
        float(w0 & 0x3FFu),
        float((w0 >> 10u) & 0x3FFu),
        float((w0 >> 20u) & 0x3FFu)) * (1.0 / 1023.0);
    uint surf_tag = (w0 >> 30u) & 0x3u;
    vec3 local_pos = ch.min_and_vofs.xyz + q_pos * ch.ext_and_iofs.xyz;

    uvec4 raw_inst = u_inst_anim.data[item.instance_index];
    vec3 inst_pos = uintBitsToFloat(raw_inst.xyz);
    mat3 inst_rot = unpack_flora_basis(raw_inst.w & 0xFFFFu);
    vec2 sc2 = unpack_flora_scales(raw_inst.w);
    vec3 scale3 = vec3(sc2.x, sc2.y, sc2.x);
    float scale = sc2.y;

    vec3 world_p = inst_pos + (inst_rot * (local_pos * scale3));
#ifdef FLORA_CUSTOM_VERTEX
    {
        float inst_tint = float((item.species_and_flags >> 16u) & 0x3Fu) * (1.0 / 63.0);
        float rank_01 = float((item.species_and_flags >> 24u) & 0xFFu) * (1.0 / 255.0);
        float phase_01 = clamp(abs(unpackHalf2x16(item.pivot_state_offset).y) - 0.01, 0.0, 1.0);
        vec4 inst_custom = vec4(phase_01, inst_tint, rank_01, sc2.x);
        mat4 model_mat = mat4(
            vec4(inst_rot[0] * sc2.x, 0.0),
            vec4(inst_rot[1] * sc2.y, 0.0),
            vec4(inst_rot[2] * sc2.x, 0.0),
            vec4(inst_pos, 1.0));
        vec3 ln = unpack_oct_normal16_vis(w2 & 0xFFFFu);
        vec3 lt = normalize(abs(ln.y) < 0.99 ? cross(vec3(0.0, 1.0, 0.0), ln) : vec3(1.0, 0.0, 0.0));
        vec3 lb = cross(ln, lt);
        vec2 c_uv = unpackHalf2x16(w1);
        vec2 c_uv2 = has_ext_vtx ? unpackHalf2x16(u_cluster_geom.words[vtx_base + 5u]) : c_uv;
        vec4 c_col = has_ext_vtx
            ? unpackUnorm4x8(u_cluster_geom.words[vtx_base + 4u])
            : vec4(float((w2 >> 16u) & 0xFFu) * (1.0 / 255.0), inst_tint, float((w2 >> 24u) & 0xFFu) * (1.0 / 255.0), 1.0);
        vec3 unused_wn;
        _FloraVaryings unused_var;
        _flora_eval_custom_vertex(
            int(item.instance_index), inst_custom, model_mat,
            u_res_ubo.view_matrix, u_res_ubo.inv_view_matrix, u_res_ubo.proj_matrix,
            pc.cam_pos_world.xyz, u_res_ubo.viewport_and_inv.xy, pc.wind_flutter_time.x,
            local_pos, ln, lt, lb, c_uv, c_uv2, c_col, world_p, unused_wn, unused_var);
    }
#else
    float v_tip = float((w2 >> 24u) & 0xFFu) * (1.0 / 255.0);
    world_p += eval_flora_wind_sway(
        inst_pos, local_pos, scale, surf_tag, v_tip,
        item.pivot_state_offset, pc.wind_params, pc.wind_flutter_time.x);
#endif

    gl_Position = pc.view_proj * vec4(world_p, 1.0);
#ifdef FLORA_SHADOW_PASS
    gl_Position.z = min(gl_Position.z, gl_Position.w * 0.9999);
#else
    if (pc.wind_flutter_time.z > 0.5) {
        gl_Position.z = min(gl_Position.z, gl_Position.w * 0.9999);
    }
    uint payload = (pc.bucket_and_ofs.w + work_idx) & 0x3FFFFFu;
    v_vis_id = (1u << 29u) | (payload << 7u) | (local_tri & 0x7Fu);
#endif
}
)GLSL";

// Round 6A: Ultra-lean Stage 1.5 Vertex-Cache Subpass 0 Opaque VisVS.
// Reads pre-evaluated FP32 world_p directly from VertCacheDataBuf (3 SSBOs total,
// zero custom vertex() / basis unpack / wind recomputation across 288x Binning+Render VS!).
static constexpr const char *kFloraClusterVisVcVertGlsl = R"GLSL(#version 450

layout(std430, set = 0, binding = 9) readonly buffer OpaqueBuckets {
    uvec4 draw[128];
    uint first[128];
    uint indices[];
} opaque_buckets;

layout(std430, set = 0, binding = 2) readonly buffer ClusterGeomBuf {
    uint words[];
} u_cluster_geom;

layout(std430, set = 0, binding = 7) readonly buffer VertCacheDataBuf {
    uvec4 data[];
} u_cache_data;

layout(push_constant, std430) uniform ClusterVisPush {
    mat4 view_proj;
    vec4 wind_flutter_time;
    vec4 cam_pos_world;
    vec4 wind_params;     // bitcast uvec4(slot_base, slot_limit, cluster_vec4s, vtx_vec4s)
    uvec4 bucket_and_ofs; // x = work_offset, y = filter_bucket_enable, z = target_bucket, w = vis_payload_offset
} pc;

#ifndef FLORA_SHADOW_PASS
layout(location = 0) flat out uint v_vis_id;
#endif

void main() {
    uint inst_idx = uint(gl_InstanceIndex);
    uint vert_slot = uint(gl_VertexIndex);
    uint local_tri = vert_slot / 3u;
    uint corner = vert_slot - local_tri * 3u;

    uint b_first = opaque_buckets.first[pc.bucket_and_ofs.z];
    uvec4 vc_cfg = floatBitsToUint(pc.wind_params);
    uint cache_slot = vc_cfg.x + b_first + inst_idx;
    if (cache_slot >= vc_cfg.y) {
        gl_Position = vec4(0.0, 0.0, 0.0, 0.0);
        v_vis_id = 0u;
        return;
    }

    uint cbase = cache_slot * vc_cfg.z;
    uint iofs_and_cnt = u_cache_data.data[cbase].x;
    uint tri_ofs = iofs_and_cnt & 0xFFFFFFu;
    uint tri_cnt = (iofs_and_cnt >> 24u) & 0xFFu;
    if (local_tri >= tri_cnt) {
        gl_Position = vec4(0.0, 0.0, 0.0, 0.0);
        v_vis_id = 0u;
        return;
    }

    uint packed_tri = u_cluster_geom.words[tri_ofs + local_tri];
    uint local_vtx = (packed_tri >> (corner * 8u)) & 0x3Fu;
    uvec4 vd0 = u_cache_data.data[cbase + 1u + local_vtx * vc_cfg.w];
    vec3 world_p = uintBitsToFloat(vd0.xyz);

    gl_Position = pc.view_proj * vec4(world_p, 1.0);
    uint payload = ((pc.bucket_and_ofs.y & 2u) != 0u)
        ? cache_slot
        : (pc.bucket_and_ofs.w + opaque_buckets.indices[b_first + inst_idx]);
    v_vis_id = (1u << 29u) | ((payload & 0x3FFFFFu) << 7u) | (local_tri & 0x7Fu);
}
)GLSL";

// Subpass 3 GPU-culled Translucent Cluster Vertex Puller (shares set=0 bindings
// 1,2,3,6,12,15,19..25 with kFloraResolveSharedBindingsGlsl so VS+FS use 1 uset!).
static constexpr const char *kFloraTranslucentVertBodyGlsl = R"GLSL(
struct VisibleWorkItemGpu {
    uint instance_index;
    uint resource_index;
    uint species_and_flags;
    uint pivot_state_offset;
};

struct ClusterHeaderGpu {
    vec4 min_and_vofs;
    vec4 ext_and_iofs;
    vec4 sphere;
    uvec4 cone_and_flags;
};

layout(std430, set = 0, binding = 1) readonly buffer VisibleWorkBuf {
    VisibleWorkItemGpu items[];
} u_vis_work;

layout(std430, set = 0, binding = 2) readonly buffer ClusterHeaderBuf {
    ClusterHeaderGpu clusters[];
} u_clusters;

layout(std430, set = 0, binding = 3) readonly buffer ClusterGeomBuf {
    uint words[];
} u_cluster_geom;

layout(std430, set = 0, binding = 6) readonly buffer InstanceAnimBuf {
    uvec4 data[];
} u_inst_anim;

#ifdef FLORA_CUSTOM_VERTEX
layout(std140, set = 0, binding = 12) uniform ResolveParamsUbo {
    mat4 curr_view_proj;
    mat4 curr_unjittered_vp;
    mat4 prev_unjittered_vp;
    mat4 sun_view_proj[4];
    mat4 view_matrix;
    mat4 inv_view_matrix;
    mat4 proj_matrix;
    vec4 viewport_and_inv;
    vec4 cam_pos_and_time;
    vec4 prev_time_and_flags;
    vec4 sun_dir_and_energy;
    vec4 sun_color_and_base_y;
    vec4 sky_ambient;
    vec4 bounce_origin_and_ext;
    vec4 fog_color_and_density;
    vec4 grass_tip_and_velvet;
    vec4 shadow_atlas_rect[4];
    vec4 shadow_cascade_texel;
    vec4 shadow_atlas_inv_size;
    vec4 wind_dir_speed_strength;
    vec4 terrain_origin_and_inv;
    vec4 terrain_shadow_params;
    vec4 grass_root_and_blend;
    vec4 grass_ground_mix;
    vec4 rvt_ca0;
    vec4 rvt_ca1;
    vec4 rvt_ca2;
    vec4 rvt_ca3;
    vec4 rvt_ca4;
    vec4 rvt_ca5;
    vec4 rvt_ly0;
    vec4 rvt_ly1;
    vec4 rvt_ly2;
    vec4 rvt_ly3;
    vec4 rvt_ly4;
    vec4 rvt_ly5;
    uvec4 rvt_meta;
    vec4 tone_map_origin_and_inv;
    vec4 bounce_gi_lut[8];
    vec4 sun_dir_view_and_inv_ext;
    vec4 sun_radiance_pi_and_inv_y;
    vec4 world_up_view_and_pad;
    uvec4 local_light_counts;
    vec4 local_light_grid_rect;
    uvec4 local_light_grid[64];
    vec4 local_lights[96];
} u_res_ubo;
vec4 load_resolve_rvt_ca(int idx) {
    if (idx == 0) return u_res_ubo.rvt_ca0;
    if (idx == 1) return u_res_ubo.rvt_ca1;
    if (idx == 2) return u_res_ubo.rvt_ca2;
    if (idx == 3) return u_res_ubo.rvt_ca3;
    if (idx == 4) return u_res_ubo.rvt_ca4;
    return u_res_ubo.rvt_ca5;
}
vec4 load_resolve_rvt_ly(int idx) {
    if (idx == 0) return u_res_ubo.rvt_ly0;
    if (idx == 1) return u_res_ubo.rvt_ly1;
    if (idx == 2) return u_res_ubo.rvt_ly2;
    if (idx == 3) return u_res_ubo.rvt_ly3;
    if (idx == 4) return u_res_ubo.rvt_ly4;
    return u_res_ubo.rvt_ly5;
}
layout(set = 0, binding = 15) uniform sampler2DArray u_rvt_albedo_rough;
layout(set = 0, binding = 19) uniform sampler2D u_custom_tex0;
layout(set = 0, binding = 20) uniform sampler2D u_custom_tex1;
layout(set = 0, binding = 21) uniform sampler2D u_custom_tex2;
layout(set = 0, binding = 22) uniform sampler2D u_custom_tex3;
layout(set = 0, binding = 23) uniform sampler2D u_custom_tex4;
layout(set = 0, binding = 24) uniform sampler2D u_custom_tex5;
layout(std140, set = 0, binding = 25) uniform CustomFloraMatUbo {
    vec4 params[32];
} u_custom_mat;
#endif

layout(push_constant, std430) uniform ClusterVisPush {
    mat4 view_proj;
    vec4 wind_flutter_time;
    vec4 cam_pos_world;
    vec4 wind_params;
    uvec4 bucket_and_ofs; // x = translucent_work_ofs, y = want_additive, z = target_bucket, w = payload_ofs
} pc;

#ifndef FLORA_SHADOW_PASS
layout(location = 0) flat out uint v_vis_id;
#endif

mat3 unpack_flora_basis_tr(uint yaw_tilt) {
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

vec2 unpack_flora_scales_tr(uint packed_w) {
    uint q_xz = (packed_w >> 16u) & 0x3FFu;
    uint q_yr = (packed_w >> 26u) & 0x3Fu;
    float sxz = max(0.10 + float(q_xz) * (7.90 / 1023.0), 0.05);
    float sy = sxz * ((q_yr == 0u) ? 1.0 : (0.40 + float(q_yr - 1u) * (2.10 / 62.0)));
    return vec2(sxz, max(sy, 0.05));
}

vec3 unpack_oct_normal16_tr(uint packed) {
    int sx = bitfieldExtract(int(packed), 0, 8);
    int sy = bitfieldExtract(int(packed), 8, 8);
    vec2 o = clamp(vec2(float(sx), float(sy)) * (1.0 / 127.0), vec2(-1.0), vec2(1.0));
    vec3 n = vec3(o.x, o.y, 1.0 - abs(o.x) - abs(o.y));
    float t = max(-n.z, 0.0);
    n.x += (n.x >= 0.0) ? -t : t;
    n.y += (n.y >= 0.0) ? -t : t;
    return normalize(n);
}

float flora_wind_hash_tr(vec2 p) {
    return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453);
}

float flora_wind_noise_tr(vec2 p) {
    vec2 i = floor(p);
    vec2 f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    float a = flora_wind_hash_tr(i);
    float b = flora_wind_hash_tr(i + vec2(1.0, 0.0));
    float c = flora_wind_hash_tr(i + vec2(0.0, 1.0));
    float d = flora_wind_hash_tr(i + vec2(1.0, 1.0));
    return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}

vec3 eval_flora_wind_sway_tr(
    vec3 inst_pos, vec3 local_pos, float scale, uint surf_tag, float v_tip,
    uint packed_wind_meta, vec4 wind_dir_speed_strength, float time_sec)
{
    float strength_rad = wind_dir_speed_strength.w;
    if (strength_rad <= 1e-4 || local_pos.y <= 1e-3) {
        return vec3(0.0);
    }
    vec2 dir = normalize(wind_dir_speed_strength.xy + vec2(1e-5, 0.0));
    float wind_speed = max(wind_dir_speed_strength.z, 0.1);
    vec2 hm = unpackHalf2x16(packed_wind_meta);
    float sp_height = max(hm.x, 0.35);
    bool is_tuft = (hm.y < 0.0);
    float phase = clamp(abs(hm.y) - 0.01, 0.0, 1.0);
    float wind_scale = is_tuft ? 0.12 : 0.055;
    vec2 sample_at = inst_pos.xz * wind_scale - dir * (time_sec * wind_speed * 0.42);
    float gust = mix(-0.2, 1.0, flora_wind_noise_tr(sample_at));
    float t = clamp(local_pos.y / sp_height, 0.0, 1.0);
    float w = is_tuft ? (t * t) : (t * sqrt(t));
    float bend = strength_rad * (gust + (2.0 * phase - 1.0) * 0.15) * w;
    float flutter = (surf_tag >= 2u)
        ? (strength_rad * 0.35 * sin(time_sec * wind_speed * 2.4 + phase * 6.28318530718 + local_pos.x * 1.9 + local_pos.z * 1.7) * w * mix(0.35, 1.0, v_tip))
        : 0.0;
    float a = clamp(bend + flutter, -0.65, 0.65);
    float y_world = max(local_pos.y * scale, 0.0);
    vec2 lean_xz = dir * (y_world * sin(a));
    float drop_y = -y_world * (1.0 - cos(a));
    return vec3(lean_xz.x, drop_y, lean_xz.y);
}
)GLSL";

static constexpr const char *kFloraTranslucentVertMainGlsl = R"GLSL(
void main() {
    uint work_idx = uint(gl_InstanceIndex);
    uint vert_slot = uint(gl_VertexIndex);
    uint local_tri = vert_slot / 3u;
    uint corner = vert_slot - local_tri * 3u;

    VisibleWorkItemGpu item = u_vis_work.items[pc.bucket_and_ofs.x + work_idx];
    ClusterHeaderGpu ch = u_clusters.clusters[item.resource_index];
    uint cl_bucket = (ch.cone_and_flags.w >> 16u) & 0x7Fu;
    uint cl_additive = ((ch.cone_and_flags.z & (1u << 17u)) != 0u) ? 1u : 0u;
    if (cl_bucket != pc.bucket_and_ofs.z || cl_additive != pc.bucket_and_ofs.y) {
        gl_Position = vec4(0.0, 0.0, 0.0, 0.0);
        v_vis_id = 0u;
        return;
    }

    uint iofs_and_cnt = floatBitsToUint(ch.ext_and_iofs.w);
    uint tri_ofs = iofs_and_cnt & 0xFFFFFFu;
    uint tri_cnt = (iofs_and_cnt >> 24u) & 0xFFu;
    if (local_tri >= tri_cnt) {
        gl_Position = vec4(0.0, 0.0, 0.0, 0.0);
        v_vis_id = 0u;
        return;
    }

    uint packed_tri = u_cluster_geom.words[tri_ofs + local_tri];
    uint local_vtx = (packed_tri >> (corner * 8u)) & 0x3Fu;
    bool has_ext_vtx = (ch.cone_and_flags.z & (1u << 14u)) != 0u;
    uint vtx_stride = has_ext_vtx ? 6u : 4u;
    uint vtx_base = floatBitsToUint(ch.min_and_vofs.w) + local_vtx * vtx_stride;

    uint w0 = u_cluster_geom.words[vtx_base + 0u];
    uint w1 = u_cluster_geom.words[vtx_base + 1u];
    uint w2 = u_cluster_geom.words[vtx_base + 2u];
    vec3 q_pos = vec3(float(w0 & 0x3FFu), float((w0 >> 10u) & 0x3FFu), float((w0 >> 20u) & 0x3FFu)) * (1.0 / 1023.0);
    uint surf_tag = (w0 >> 30u) & 0x3u;
    vec3 local_pos = ch.min_and_vofs.xyz + q_pos * ch.ext_and_iofs.xyz;

    uvec4 raw_inst = u_inst_anim.data[item.instance_index];
    vec3 inst_pos = uintBitsToFloat(raw_inst.xyz);
    mat3 inst_rot = unpack_flora_basis_tr(raw_inst.w & 0xFFFFu);
    vec2 sc2 = unpack_flora_scales_tr(raw_inst.w);
    vec3 scale3 = vec3(sc2.x, sc2.y, sc2.x);

    vec3 world_p = inst_pos + (inst_rot * (local_pos * scale3));
#ifdef FLORA_CUSTOM_VERTEX
    {
        float inst_tint = float((item.species_and_flags >> 16u) & 0x3Fu) * (1.0 / 63.0);
        float rank_01 = float((item.species_and_flags >> 24u) & 0xFFu) * (1.0 / 255.0);
        float phase_01 = clamp(abs(unpackHalf2x16(item.pivot_state_offset).y) - 0.01, 0.0, 1.0);
        vec4 inst_custom = vec4(phase_01, inst_tint, rank_01, sc2.x);
        mat4 model_mat = mat4(
            vec4(inst_rot[0] * sc2.x, 0.0),
            vec4(inst_rot[1] * sc2.y, 0.0),
            vec4(inst_rot[2] * sc2.x, 0.0),
            vec4(inst_pos, 1.0));
        vec3 ln = unpack_oct_normal16_tr(w2 & 0xFFFFu);
        vec3 lt = normalize(abs(ln.y) < 0.99 ? cross(vec3(0.0, 1.0, 0.0), ln) : vec3(1.0, 0.0, 0.0));
        vec3 lb = cross(ln, lt);
        vec2 c_uv = unpackHalf2x16(w1);
        vec2 c_uv2 = has_ext_vtx ? unpackHalf2x16(u_cluster_geom.words[vtx_base + 5u]) : c_uv;
        vec4 c_col = has_ext_vtx
            ? unpackUnorm4x8(u_cluster_geom.words[vtx_base + 4u])
            : vec4(float((w2 >> 16u) & 0xFFu) * (1.0 / 255.0), inst_tint, float((w2 >> 24u) & 0xFFu) * (1.0 / 255.0), 1.0);
        vec3 unused_wn;
        _FloraVaryings unused_var;
        _flora_eval_custom_vertex(
            int(item.instance_index), inst_custom, model_mat,
            u_res_ubo.view_matrix, u_res_ubo.inv_view_matrix, u_res_ubo.proj_matrix,
            pc.cam_pos_world.xyz, u_res_ubo.viewport_and_inv.xy, pc.wind_flutter_time.x,
            local_pos, ln, lt, lb, c_uv, c_uv2, c_col, world_p, unused_wn, unused_var);
    }
#else
    float v_tip = float((w2 >> 24u) & 0xFFu) * (1.0 / 255.0);
    world_p += eval_flora_wind_sway_tr(
        inst_pos, local_pos, sc2.y, surf_tag, v_tip,
        item.pivot_state_offset, pc.wind_params, pc.wind_flutter_time.x);
#endif

    gl_Position = pc.view_proj * vec4(world_p, 1.0);
    uint payload = (pc.bucket_and_ofs.w + work_idx) & 0x3FFFFFu;
    v_vis_id = (1u << 29u) | (payload << 7u) | (local_tri & 0x7Fu);
}
)GLSL";

static constexpr const char *kFloraCutoutVisVertBodyGlsl = R"GLSL(
layout(std430, set=0, binding=9) readonly buffer CutoutBuckets {
    uvec4 draw[128];
    uint first[128];
    uint indices[];
} cutout_buckets;
struct VisibleWorkItemGpu {
    uint instance_index;
    uint resource_index;
    uint species_and_flags;
    uint pivot_state_offset;
};

struct ClusterHeaderGpu {
    vec4 min_and_vofs;
    vec4 ext_and_iofs;
    vec4 sphere;
    uvec4 cone_and_flags;
};

struct SpeciesHeaderGpu {
    vec4 min_and_rad;
    vec4 max_and_lod0_px;
    uvec4 cluster_ranges;
    uvec4 shadow_and_vox;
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

layout(std430, set = 0, binding = 0) readonly buffer VisibleClusterBuf {
    VisibleWorkItemGpu items[];
} u_vis_items;

layout(std430, set = 0, binding = 1) readonly buffer ClusterHeaderBuf {
    ClusterHeaderGpu clusters[];
} u_clusters;

layout(std430, set = 0, binding = 2) readonly buffer ClusterGeomBuf {
    uint words[];
} u_cluster_geom;

layout(std430, set = 0, binding = 3) readonly buffer InstanceAnimBuf {
    uvec4 data[];
} u_inst_anim;

#ifndef FLORA_CUSTOM_VIS_CUTOUT
layout(std430, set = 0, binding = 4) readonly buffer SpeciesTableBuf {
    SpeciesRecordGpu records[];
} u_species_table;

layout(set = 0, binding = 5) uniform sampler2DArray u_flora_albedo_alpha_arr;
#endif

#ifdef FLORA_CUSTOM_VERTEX
layout(std140, set = 0, binding = 12) uniform ResolveParamsUbo {
    mat4 curr_view_proj;
    mat4 curr_unjittered_vp;
    mat4 prev_unjittered_vp;
    mat4 sun_view_proj[4];
    mat4 view_matrix;
    mat4 inv_view_matrix;
    mat4 proj_matrix;
    vec4 viewport_and_inv;
    vec4 cam_pos_and_time;
    vec4 prev_time_and_flags;
    vec4 sun_dir_and_energy;
    vec4 sun_color_and_base_y;
    vec4 sky_ambient;
    vec4 bounce_origin_and_ext;
    vec4 fog_color_and_density;
    vec4 grass_tip_and_velvet;
    vec4 shadow_atlas_rect[4];
    vec4 shadow_cascade_texel;
    vec4 shadow_atlas_inv_size;
    vec4 wind_dir_speed_strength;
    vec4 terrain_origin_and_inv;
    vec4 terrain_shadow_params;
    vec4 grass_root_and_blend;
    vec4 grass_ground_mix;
    vec4 rvt_ca0;
    vec4 rvt_ca1;
    vec4 rvt_ca2;
    vec4 rvt_ca3;
    vec4 rvt_ca4;
    vec4 rvt_ca5;
    vec4 rvt_ly0;
    vec4 rvt_ly1;
    vec4 rvt_ly2;
    vec4 rvt_ly3;
    vec4 rvt_ly4;
    vec4 rvt_ly5;
    uvec4 rvt_meta;
    vec4 tone_map_origin_and_inv;
    vec4 bounce_gi_lut[8];
    vec4 sun_dir_view_and_inv_ext;
    vec4 sun_radiance_pi_and_inv_y;
    vec4 world_up_view_and_pad;
    uvec4 local_light_counts;
    vec4 local_light_grid_rect;
    uvec4 local_light_grid[64];
    vec4 local_lights[96];
} u_res_ubo;
vec4 load_resolve_rvt_ca(int idx) {
    if (idx == 0) return u_res_ubo.rvt_ca0;
    if (idx == 1) return u_res_ubo.rvt_ca1;
    if (idx == 2) return u_res_ubo.rvt_ca2;
    if (idx == 3) return u_res_ubo.rvt_ca3;
    if (idx == 4) return u_res_ubo.rvt_ca4;
    return u_res_ubo.rvt_ca5;
}
vec4 load_resolve_rvt_ly(int idx) {
    if (idx == 0) return u_res_ubo.rvt_ly0;
    if (idx == 1) return u_res_ubo.rvt_ly1;
    if (idx == 2) return u_res_ubo.rvt_ly2;
    if (idx == 3) return u_res_ubo.rvt_ly3;
    if (idx == 4) return u_res_ubo.rvt_ly4;
    return u_res_ubo.rvt_ly5;
}
layout(set = 0, binding = 15) uniform sampler2DArray u_rvt_albedo_rough;
layout(set = 0, binding = 19) uniform sampler2D u_custom_tex0;
layout(set = 0, binding = 20) uniform sampler2D u_custom_tex1;
layout(set = 0, binding = 21) uniform sampler2D u_custom_tex2;
layout(set = 0, binding = 22) uniform sampler2D u_custom_tex3;
layout(set = 0, binding = 23) uniform sampler2D u_custom_tex4;
layout(set = 0, binding = 24) uniform sampler2D u_custom_tex5;
layout(std140, set = 0, binding = 25) uniform CustomFloraMatUbo {
    vec4 params[32];
} u_custom_mat;
#endif

layout(push_constant, std430) uniform ClusterVisPush {
    mat4 view_proj;
    vec4 wind_flutter_time; // x = time_sec, y = flutter_amp, z = is_shadow, w = frame_mod
    vec4 cam_pos_world;     // xyz = cam_pos, w = 0
    vec4 wind_params;       // xy = wind_dir_xz, z = wind_speed, w = wind_strength_rad
    uvec4 bucket_and_ofs;   // x = work_offset, y = filter_bucket_enable, z = target_bucket, w = vis_payload_offset
} pc;

#ifndef FLORA_CUSTOM_VIS_CUTOUT
#ifdef FLORA_SHADOW_PASS
layout(location = 0) flat out uint v_shadow_meta;
layout(location = 1) out vec2 v_uv;
#else
layout(location = 0) flat out uvec3 v_cutout_meta;
layout(location = 1) out vec2 v_uv;
layout(location = 2) out vec3 v_edge_dist_root;
#endif
#endif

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

vec2 unpack_flora_scales(uint packed_w) {
    uint q_xz = (packed_w >> 16u) & 0x3FFu;
    uint q_yr = (packed_w >> 26u) & 0x3Fu;
    float sxz = max(0.10 + float(q_xz) * (7.90 / 1023.0), 0.05);
    float sy = sxz * ((q_yr == 0u) ? 1.0 : (0.40 + float(q_yr - 1u) * (2.10 / 62.0)));
    return vec2(sxz, max(sy, 0.05));
}

vec3 unpack_oct_normal16(uint packed) {
    int sx = bitfieldExtract(int(packed), 0, 8);
    int sy = bitfieldExtract(int(packed), 8, 8);
    vec2 o = clamp(vec2(float(sx), float(sy)) * (1.0 / 127.0), vec2(-1.0), vec2(1.0));
    vec3 n = vec3(o.x, o.y, 1.0 - abs(o.x) - abs(o.y));
    float t = max(-n.z, 0.0);
    n.x += (n.x >= 0.0) ? -t : t;
    n.y += (n.y >= 0.0) ? -t : t;
    return normalize(n);
}

float flora_wind_hash(vec2 p) {
    return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453);
}

float flora_wind_noise(vec2 p) {
    vec2 i = floor(p);
    vec2 f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    float a = flora_wind_hash(i);
    float b = flora_wind_hash(i + vec2(1.0, 0.0));
    float c = flora_wind_hash(i + vec2(0.0, 1.0));
    float d = flora_wind_hash(i + vec2(1.0, 1.0));
    return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}

vec3 eval_flora_wind_sway(
    vec3 inst_pos,
    vec3 local_pos,
    float scale,
    uint surf_tag,
    float v_tip,
    uint packed_wind_meta,
    vec4 wind_dir_speed_strength,
    float time_sec)
{
    float strength_rad = wind_dir_speed_strength.w;
    if (strength_rad <= 1e-4 || local_pos.y <= 1e-3) {
        return vec3(0.0);
    }
    vec2 dir = normalize(wind_dir_speed_strength.xy + vec2(1e-5, 0.0));
    float wind_speed = max(wind_dir_speed_strength.z, 0.1);
    vec2 hm = unpackHalf2x16(packed_wind_meta);
    float sp_height = max(hm.x, 0.35);
    bool is_tuft = (hm.y < 0.0);
    float phase = clamp(abs(hm.y) - 0.01, 0.0, 1.0);

    float wind_scale = is_tuft ? 0.12 : 0.055;
    vec2 sample_at = inst_pos.xz * wind_scale - dir * (time_sec * wind_speed * 0.42);
    float gust = mix(-0.2, 1.0, flora_wind_noise(sample_at));

    float t = clamp(local_pos.y / sp_height, 0.0, 1.0);
    float w = is_tuft ? (t * t) : (t * sqrt(t));
    float bend = strength_rad * (gust + (2.0 * phase - 1.0) * 0.15) * w;
    float flutter = (surf_tag >= 2u)
        ? (strength_rad * 0.35 *
           sin(time_sec * wind_speed * 2.4 + phase * 6.28318530718 +
               local_pos.x * 1.9 + local_pos.z * 1.7) *
           w * mix(0.35, 1.0, v_tip))
        : 0.0;
    float a = clamp(bend + flutter, -0.65, 0.65);

    float y_world = max(local_pos.y * scale, 0.0);
    vec2 lean_xz = dir * (y_world * sin(a));
    float drop_y = -y_world * (1.0 - cos(a));
    return vec3(lean_xz.x, drop_y, lean_xz.y);
}

vec3 apply_terrain_grass_tuft_shaping(vec3 lp, vec2 uv, vec2 root_xz) {
    float seed = fract(sin(dot(root_xz, vec2(39.3468, 11.1351))) * 42537.157);
    float bh = clamp(1.0 - uv.y, 0.0, 1.0);
    vec3 p = lp;
    p.xz *= mix(0.92, 1.12, seed);
    float lr = fract(sin(dot(floor(p.xz * 22.0 + 0.5) + floor(root_xz * 3.1), vec2(127.1, 311.7))) * 43758.5453123);
    vec2 bd = (length(p.xz) > 0.008) ? normalize(p.xz) : vec2(cos(seed * 6.2831853), sin(seed * 6.2831853));
    float tr = (lr - 0.5) * 1.25 + (seed - 0.5) * 0.65;
    float ct = cos(tr);
    float st = sin(tr);
    vec2 ad = normalize(mat2(vec2(ct, st), vec2(-st, ct)) * bd + vec2(0.22, 0.15));
    p.xz += ad * max(p.y, 0.0) * mix(bh, bh * bh, 0.58) * mix(0.22, 0.48, fract(seed * 5.71 + lr * 0.63));
    return p;
}
)GLSL";

static constexpr const char *kFloraCutoutVisVertMainGlsl = R"GLSL(
void main() {
    uint work_idx = uint(gl_InstanceIndex);
#ifndef FLORA_SHADOW_PASS
    if (pc.bucket_and_ofs.y != 0u) {
        work_idx = cutout_buckets.indices[cutout_buckets.first[pc.bucket_and_ofs.z] + work_idx];
    }
#endif
    uint vert_slot = uint(gl_VertexIndex);
    uint local_tri = vert_slot / 3u;
    uint corner = vert_slot - local_tri * 3u;

    VisibleWorkItemGpu item = u_vis_items.items[pc.bucket_and_ofs.x + work_idx];
    ClusterHeaderGpu ch = u_clusters.clusters[item.resource_index];

    uint iofs_and_cnt = floatBitsToUint(ch.ext_and_iofs.w);
    uint tri_ofs = iofs_and_cnt & 0xFFFFFFu;
    uint tri_cnt = (iofs_and_cnt >> 24u) & 0xFFu;
    if (local_tri >= tri_cnt) {
        gl_Position = vec4(0.0, 0.0, 0.0, 0.0);
#ifdef FLORA_SHADOW_PASS
        v_shadow_meta = 0u;
        v_uv = vec2(0.0);
#else
        v_cutout_meta = uvec3(0u);
        v_uv = vec2(0.0);
        v_edge_dist_root = vec3(0.0);
#endif
        return;
    }

    uint packed_tri = u_cluster_geom.words[tri_ofs + local_tri];
    uint local_vtx = (packed_tri >> (corner * 8u)) & 0x3Fu;
    bool has_ext_vtx = (ch.cone_and_flags.z & (1u << 14u)) != 0u;
    uint vtx_stride = has_ext_vtx ? 6u : 4u;
    uint vtx_base = floatBitsToUint(ch.min_and_vofs.w) + local_vtx * vtx_stride;

    uint w0 = u_cluster_geom.words[vtx_base + 0u];
    uint w1 = u_cluster_geom.words[vtx_base + 1u];
    uint w2 = u_cluster_geom.words[vtx_base + 2u];

    vec3 q_pos = vec3(
        float(w0 & 0x3FFu),
        float((w0 >> 10u) & 0x3FFu),
        float((w0 >> 20u) & 0x3FFu)) * (1.0 / 1023.0);
    uint surf_tag = (w0 >> 30u) & 0x3u;
    vec3 local_pos = ch.min_and_vofs.xyz + q_pos * ch.ext_and_iofs.xyz;

    uvec4 raw_inst = u_inst_anim.data[item.instance_index];
    vec3 inst_pos = uintBitsToFloat(raw_inst.xyz);
    mat3 inst_rot = unpack_flora_basis(raw_inst.w & 0xFFFFu);
    vec2 sc2 = unpack_flora_scales(raw_inst.w);
    vec3 scale3 = vec3(sc2.x, sc2.y, sc2.x);
    float scale = sc2.y;

    uint mat_slot = ch.cone_and_flags.w & 0xFFFFu;
    SpeciesMaterialGpu mat = u_species_table.records[mat_slot].material;
    vec2 falloff_flutter = unpackHalf2x16(mat.tex_and_flags.z);
    uint shade_mode = mat.tex_and_flags.y & 0xFFu;

    vec2 out_uv = unpackHalf2x16(w1);
    vec3 shaped_lp = (shade_mode == 1u)
        ? apply_terrain_grass_tuft_shaping(local_pos, out_uv, inst_pos.xz)
        : local_pos;
    vec3 world_p = inst_pos + (inst_rot * (shaped_lp * scale3));
#ifdef FLORA_CUSTOM_VERTEX
    {
        float inst_tint = float((item.species_and_flags >> 16u) & 0x3Fu) * (1.0 / 63.0);
        float rank_01 = float((item.species_and_flags >> 24u) & 0xFFu) * (1.0 / 255.0);
        float phase_01 = clamp(abs(unpackHalf2x16(item.pivot_state_offset).y) - 0.01, 0.0, 1.0);
        vec4 inst_custom = vec4(phase_01, inst_tint, rank_01, sc2.x);
        mat4 model_mat = mat4(
            vec4(inst_rot[0] * sc2.x, 0.0),
            vec4(inst_rot[1] * sc2.y, 0.0),
            vec4(inst_rot[2] * sc2.x, 0.0),
            vec4(inst_pos, 1.0));
        vec3 ln = unpack_oct_normal16(w2 & 0xFFFFu);
        vec3 lt = normalize(abs(ln.y) < 0.99 ? cross(vec3(0.0, 1.0, 0.0), ln) : vec3(1.0, 0.0, 0.0));
        vec3 lb = cross(ln, lt);
        vec2 c_uv2 = has_ext_vtx ? unpackHalf2x16(u_cluster_geom.words[vtx_base + 5u]) : out_uv;
        vec4 c_col = has_ext_vtx
            ? unpackUnorm4x8(u_cluster_geom.words[vtx_base + 4u])
            : vec4(float((w2 >> 16u) & 0xFFu) * (1.0 / 255.0), inst_tint, float((w2 >> 24u) & 0xFFu) * (1.0 / 255.0), 1.0);
        vec3 unused_wn;
        _FloraVaryings unused_var;
        _flora_eval_custom_vertex(
            int(item.instance_index), inst_custom, model_mat,
            u_res_ubo.view_matrix, u_res_ubo.inv_view_matrix, u_res_ubo.proj_matrix,
            pc.cam_pos_world.xyz, u_res_ubo.viewport_and_inv.xy, pc.wind_flutter_time.x,
            shaped_lp, ln, lt, lb, out_uv, c_uv2, c_col, world_p, unused_wn, unused_var);
    }
#else
    float v_tip = float((w2 >> 24u) & 0xFFu) * (1.0 / 255.0);
    world_p += eval_flora_wind_sway(
        inst_pos, shaped_lp, scale, surf_tag, v_tip,
        item.pivot_state_offset, pc.wind_params, pc.wind_flutter_time.x);
#endif

#ifdef FLORA_SHADOW_PASS
    gl_Position = pc.view_proj * vec4(world_p, 1.0);
    gl_Position.z = min(gl_Position.z, gl_Position.w * 0.9999);
    uint tex_layer = mat.tex_and_flags.x & 0xFFFFu;
    uint cutoff_u8 = (ch.cone_and_flags.w >> 24u) & 0xFFu;
    uint clamp_uv = (ch.cone_and_flags.z >> 15u) & 1u;
    v_shadow_meta = (1u << 31u) | tex_layer | (cutoff_u8 << 16u) | (clamp_uv << 25u);
    v_uv = out_uv;
#else
    vec3 to_cam = pc.cam_pos_world.xyz - world_p;
    float cam_dist = length(to_cam);
    float edge_factor = 1.0;
    if (falloff_flutter.x > 0.01 && pc.wind_flutter_time.z < 0.5) {
        vec3 ln_u = unpack_oct_normal16(w2 & 0xFFFFu);
        vec3 wn = normalize(inst_rot * vec3(ln_u.x * sc2.y, ln_u.y * sc2.x, ln_u.z * sc2.y));
        vec3 vdir = to_cam / max(cam_dist, 1e-4);
        float edge_offset = unpackHalf2x16(mat.tex_and_flags.w & 0xFFFFu).x;
        float e = pow(clamp(abs(dot(wn, vdir)) + edge_offset, 0.0, 1.0), falloff_flutter.x);
        edge_factor = max(e, 0.48);
    }

    gl_Position = pc.view_proj * vec4(world_p, 1.0);
    if (pc.wind_flutter_time.z > 0.5) {
        gl_Position.z = min(gl_Position.z, gl_Position.w * 0.9999);
    }
    uint payload = (pc.bucket_and_ofs.w + work_idx) & 0x3FFFFFu;
    uint vis_id = (1u << 29u) | (payload << 7u) | (local_tri & 0x7Fu);
    uint tex_layer = mat.tex_and_flags.x & 0xFFFFu;
    float sp_h = max(unpackHalf2x16(item.pivot_state_offset).x, 0.25);
    float root_fade = (shade_mode == 1u)
        ? smoothstep(0.0, clamp(sp_h * sc2.y * 0.12, 0.016, 0.036), max(shaped_lp.y, 0.0) * sc2.y)
        : 1.0;
    uint cutoff_u8 = (ch.cone_and_flags.w >> 24u) & 0xFFu;
    uint is_dither = (ch.cone_and_flags.z >> 13u) & 1u;
    uint clamp_uv = (ch.cone_and_flags.z >> 15u) & 1u;
    uint meta_y = tex_layer | (cutoff_u8 << 16u) | (is_dither << 24u) | (clamp_uv << 25u);
    uint dither_alpha_u8 = (mat.tex_and_flags.w >> 24u) & 0xFFu;
    v_cutout_meta = uvec3(vis_id, meta_y, dither_alpha_u8);
    v_uv = out_uv;
    v_edge_dist_root = vec3(edge_factor, cam_dist, root_fade);
#endif
}
)GLSL";

static constexpr const char *kFloraCustomCutoutVisVertMainGlsl = R"GLSL(
void main() {
    uint work_idx = uint(gl_InstanceIndex);
    if (pc.bucket_and_ofs.y != 0u) {
        work_idx = cutout_buckets.indices[cutout_buckets.first[pc.bucket_and_ofs.z] + work_idx];
    }
    uint vert_slot = uint(gl_VertexIndex);
    uint local_tri = vert_slot / 3u;
    uint corner = vert_slot - local_tri * 3u;

    VisibleWorkItemGpu item = u_vis_items.items[pc.bucket_and_ofs.x + work_idx];
    ClusterHeaderGpu ch = u_clusters.clusters[item.resource_index];

    uint iofs_and_cnt = floatBitsToUint(ch.ext_and_iofs.w);
    uint tri_ofs = iofs_and_cnt & 0xFFFFFFu;
    uint tri_cnt = (iofs_and_cnt >> 24u) & 0xFFu;
    if (local_tri >= tri_cnt) {
        gl_Position = vec4(0.0, 0.0, 0.0, 0.0);
#if _FLORA_VIS_CUTOUT_NEEDS_INST_IDX
        v_vis_inst = uvec2(0u);
#else
        v_vis_id = 0u;
#endif
#if _FLORA_VIS_CUTOUT_SEPARATE_UV
        v_uv = vec2(0.0);
#endif
#if _FLORA_VIS_CUTOUT_READS_WPOS
        v_wpos_u = vec4(0.0);
#endif
#if _FLORA_VIS_CUTOUT_READS_WNRM
        v_wnrm_v = vec4(0.0);
#endif
#if _FLORA_VIS_CUTOUT_READS_INST_CUSTOM
        v_inst_custom = vec4(0.0);
#endif
#if _FLORA_VIS_CUTOUT_READS_COLOR
        v_color = vec4(0.0);
#endif
#if _FLORA_VIS_CUTOUT_READS_UV2
        v_uv2 = vec2(0.0);
#endif
        _flora_zero_vis_varyings();
        return;
    }

    uint packed_tri = u_cluster_geom.words[tri_ofs + local_tri];
    uint local_vtx = (packed_tri >> (corner * 8u)) & 0x3Fu;
    bool has_ext_vtx = (ch.cone_and_flags.z & (1u << 14u)) != 0u;
    uint vtx_stride = has_ext_vtx ? 6u : 4u;
    uint vtx_base = floatBitsToUint(ch.min_and_vofs.w) + local_vtx * vtx_stride;

    uint w0 = u_cluster_geom.words[vtx_base + 0u];
    uint w1 = u_cluster_geom.words[vtx_base + 1u];
    uint w2 = u_cluster_geom.words[vtx_base + 2u];

    vec3 q_pos = vec3(
        float(w0 & 0x3FFu),
        float((w0 >> 10u) & 0x3FFu),
        float((w0 >> 20u) & 0x3FFu)) * (1.0 / 1023.0);
    uint surf_tag = (w0 >> 30u) & 0x3u;
    vec3 local_pos = ch.min_and_vofs.xyz + q_pos * ch.ext_and_iofs.xyz;

    uvec4 raw_inst = u_inst_anim.data[item.instance_index];
    vec3 inst_pos = uintBitsToFloat(raw_inst.xyz);
    mat3 inst_rot = unpack_flora_basis(raw_inst.w & 0xFFFFu);
    vec2 sc2 = unpack_flora_scales(raw_inst.w);
    vec3 scale3 = vec3(sc2.x, sc2.y, sc2.x);
    float scale = sc2.y;

    float inst_tint = float((item.species_and_flags >> 16u) & 0x3Fu) * (1.0 / 63.0);
    float rank_01 = float((item.species_and_flags >> 24u) & 0xFFu) * (1.0 / 255.0);
    float phase_01 = clamp(abs(unpackHalf2x16(item.pivot_state_offset).y) - 0.01, 0.0, 1.0);
    vec4 inst_custom = vec4(phase_01, inst_tint, rank_01, sc2.x);
    mat4 model_mat = mat4(
        vec4(inst_rot[0] * sc2.x, 0.0),
        vec4(inst_rot[1] * sc2.y, 0.0),
        vec4(inst_rot[2] * sc2.x, 0.0),
        vec4(inst_pos, 1.0));

    vec2 out_uv = unpackHalf2x16(w1);
    vec2 c_uv2 = has_ext_vtx ? unpackHalf2x16(u_cluster_geom.words[vtx_base + 5u]) : out_uv;
    float v_tip = float((w2 >> 24u) & 0xFFu) * (1.0 / 255.0);
    vec4 c_col = has_ext_vtx
        ? unpackUnorm4x8(u_cluster_geom.words[vtx_base + 4u])
        : vec4(float((w2 >> 16u) & 0xFFu) * (1.0 / 255.0), inst_tint, v_tip, 1.0);

    vec3 ln = unpack_oct_normal16(w2 & 0xFFFFu);
    vec3 lt = normalize(abs(ln.y) < 0.99 ? cross(vec3(0.0, 1.0, 0.0), ln) : vec3(1.0, 0.0, 0.0));
    vec3 lb = cross(ln, lt);

    vec3 world_p = inst_pos + (inst_rot * (local_pos * scale3));
    vec3 world_n = normalize(inst_rot * vec3(ln.x * sc2.y, ln.y * sc2.x, ln.z * sc2.y));
    vec3 cv_w = world_p;
    vec3 cv_n = world_n;
    _FloraVaryings cv_var;
    _flora_eval_custom_vertex(
        int(item.instance_index), inst_custom, model_mat,
        u_res_ubo.view_matrix, u_res_ubo.inv_view_matrix, u_res_ubo.proj_matrix,
        pc.cam_pos_world.xyz, u_res_ubo.viewport_and_inv.xy, pc.wind_flutter_time.x,
        local_pos, ln, lt, lb, out_uv, c_uv2, c_col, cv_w, cv_n, cv_var);
#if _FLORA_CUSTOM_MODIFIES_VERTEX
    world_p = cv_w;
    world_n = cv_n;
#else
    world_p += eval_flora_wind_sway(
        inst_pos, local_pos, scale, surf_tag, v_tip,
        item.pivot_state_offset, pc.wind_params, pc.wind_flutter_time.x);
#endif

    gl_Position = pc.view_proj * vec4(world_p, 1.0);
    uint payload = (pc.bucket_and_ofs.w + work_idx) & 0x3FFFFFu;
    uint vis_id = (1u << 29u) | (payload << 7u) | (local_tri & 0x7Fu);
#if _FLORA_VIS_CUTOUT_NEEDS_INST_IDX
    v_vis_inst = uvec2(vis_id, item.instance_index);
#else
    v_vis_id = vis_id;
#endif
#if _FLORA_VIS_CUTOUT_SEPARATE_UV
    v_uv = out_uv;
#endif
#if _FLORA_VIS_CUTOUT_READS_WPOS
    v_wpos_u = vec4(world_p, out_uv.x);
#endif
#if _FLORA_VIS_CUTOUT_READS_WNRM
    v_wnrm_v = vec4(world_n, out_uv.y);
#endif
#if _FLORA_VIS_CUTOUT_READS_INST_CUSTOM
    v_inst_custom = inst_custom;
#endif
#if _FLORA_VIS_CUTOUT_READS_COLOR
    v_color = c_col;
#endif
#if _FLORA_VIS_CUTOUT_READS_UV2
    v_uv2 = c_uv2;
#endif
    _flora_export_vis_varyings(cv_var);
}
)GLSL";

// Round 6A+6B: Ultra-lean Stage 1.5 Vertex-Cache Subpass 0 Custom Cutout VisVS.
// Prepended with _FLORA_VIS_CUTOUT_* liveness defines extracted from custom_vis_cutout_frag_glsl.
static constexpr const char *kFloraCustomCutoutVisVcVertGlsl = R"GLSL(
layout(std430, set = 0, binding = 9) readonly buffer CutoutBuckets {
    uvec4 draw[128];
    uint first[128];
    uint indices[];
} cutout_buckets;

layout(std430, set = 0, binding = 2) readonly buffer ClusterGeomBuf {
    uint words[];
} u_cluster_geom;

layout(std430, set = 0, binding = 7) readonly buffer VertCacheDataBuf {
    uvec4 data[];
} u_cache_data;

layout(push_constant, std430) uniform ClusterVisPush {
    mat4 view_proj;
    vec4 wind_flutter_time;
    vec4 cam_pos_world;
    vec4 wind_params;     // bitcast uvec4(slot_base, slot_limit, cluster_vec4s, vtx_vec4s)
    uvec4 bucket_and_ofs; // x = work_offset, y = filter_bucket_enable, z = target_bucket, w = vis_payload_offset
} pc;

#ifndef FLORA_SHADOW_PASS
layout(location = 0) flat out uint v_vis_id;
#endif
#if _FLORA_VIS_CUTOUT_SEPARATE_UV
layout(location = 1) out vec2 v_uv;
#if _FLORA_VIS_CUTOUT_READS_WPOS
layout(location = 2) out vec4 v_wpos_u;
#if _FLORA_VIS_CUTOUT_READS_WNRM
layout(location = 3) out vec4 v_wnrm_v;
#endif
#elif _FLORA_VIS_CUTOUT_READS_WNRM
layout(location = 2) out vec4 v_wnrm_v;
#endif
#else
#if _FLORA_VIS_CUTOUT_READS_WPOS
layout(location = 1) out vec4 v_wpos_u;
#if _FLORA_VIS_CUTOUT_READS_WNRM
layout(location = 2) out vec4 v_wnrm_v;
#endif
#elif _FLORA_VIS_CUTOUT_READS_WNRM
layout(location = 1) out vec4 v_wnrm_v;
#endif
#endif

void main() {
    uint inst_idx = uint(gl_InstanceIndex);
    uint vert_slot = uint(gl_VertexIndex);
    uint local_tri = vert_slot / 3u;
    uint corner = vert_slot - local_tri * 3u;

    uint b_first = cutout_buckets.first[pc.bucket_and_ofs.z];
    uvec4 vc_cfg = floatBitsToUint(pc.wind_params);
    uint cache_slot = vc_cfg.x + b_first + inst_idx;
    if (cache_slot >= vc_cfg.y) {
        gl_Position = vec4(0.0, 0.0, 0.0, 0.0);
        v_vis_id = 0u;
#if _FLORA_VIS_CUTOUT_SEPARATE_UV
        v_uv = vec2(0.0);
#endif
#if _FLORA_VIS_CUTOUT_READS_WPOS
        v_wpos_u = vec4(0.0);
#endif
#if _FLORA_VIS_CUTOUT_READS_WNRM
        v_wnrm_v = vec4(0.0);
#endif
        return;
    }

    uint cbase = cache_slot * vc_cfg.z;
    uint iofs_and_cnt = u_cache_data.data[cbase].x;
    uint tri_ofs = iofs_and_cnt & 0xFFFFFFu;
    uint tri_cnt = (iofs_and_cnt >> 24u) & 0xFFu;
    if (local_tri >= tri_cnt) {
        gl_Position = vec4(0.0, 0.0, 0.0, 0.0);
        v_vis_id = 0u;
#if _FLORA_VIS_CUTOUT_SEPARATE_UV
        v_uv = vec2(0.0);
#endif
#if _FLORA_VIS_CUTOUT_READS_WPOS
        v_wpos_u = vec4(0.0);
#endif
#if _FLORA_VIS_CUTOUT_READS_WNRM
        v_wnrm_v = vec4(0.0);
#endif
        return;
    }

    uint packed_tri = u_cluster_geom.words[tri_ofs + local_tri];
    uint local_vtx = (packed_tri >> (corner * 8u)) & 0x3Fu;
    uint vin = cbase + 1u + local_vtx * vc_cfg.w;
    uvec4 vd0 = u_cache_data.data[vin + 0u];
    vec3 world_p = uintBitsToFloat(vd0.xyz);
#if _FLORA_VIS_CUTOUT_READS_UV
    vec2 out_uv = unpackHalf2x16(vd0.w);
#else
    vec2 out_uv = vec2(0.0);
#endif

    gl_Position = pc.view_proj * vec4(world_p, 1.0);
    uint payload = ((pc.bucket_and_ofs.y & 2u) != 0u)
        ? cache_slot
        : (pc.bucket_and_ofs.w + cutout_buckets.indices[b_first + inst_idx]);
    v_vis_id = (1u << 29u) | ((payload & 0x3FFFFFu) << 7u) | (local_tri & 0x7Fu);
#if _FLORA_VIS_CUTOUT_SEPARATE_UV
    v_uv = out_uv;
#endif
#if _FLORA_VIS_CUTOUT_READS_WPOS
    v_wpos_u = vec4(world_p, out_uv.x);
#endif
#if _FLORA_VIS_CUTOUT_READS_WNRM
    uvec4 vd1 = u_cache_data.data[vin + 1u];
    v_wnrm_v = vec4(uintBitsToFloat(vd1.xyz), out_uv.y);
#endif
}
)GLSL";

static constexpr const char *kFloraCustomCutoutVisFragHeaderGlsl = R"GLSL(
layout(std140, set = 0, binding = 12) uniform ResolveParamsUbo {
    mat4 curr_view_proj;
    mat4 curr_unjittered_vp;
    mat4 prev_unjittered_vp;
    mat4 sun_view_proj[4];
    mat4 view_matrix;
    mat4 inv_view_matrix;
    mat4 proj_matrix;
    vec4 viewport_and_inv;
    vec4 cam_pos_and_time;
    vec4 prev_time_and_flags;
    vec4 sun_dir_and_energy;
    vec4 sun_color_and_base_y;
    vec4 sky_ambient;
    vec4 bounce_origin_and_ext;
    vec4 fog_color_and_density;
    vec4 grass_tip_and_velvet;
    vec4 shadow_atlas_rect[4];
    vec4 shadow_cascade_texel;
    vec4 shadow_atlas_inv_size;
    vec4 wind_dir_speed_strength;
    vec4 terrain_origin_and_inv;
    vec4 terrain_shadow_params;
    vec4 grass_root_and_blend;
    vec4 grass_ground_mix;
    vec4 rvt_ca0;
    vec4 rvt_ca1;
    vec4 rvt_ca2;
    vec4 rvt_ca3;
    vec4 rvt_ca4;
    vec4 rvt_ca5;
    vec4 rvt_ly0;
    vec4 rvt_ly1;
    vec4 rvt_ly2;
    vec4 rvt_ly3;
    vec4 rvt_ly4;
    vec4 rvt_ly5;
    uvec4 rvt_meta;
    vec4 tone_map_origin_and_inv;
    vec4 bounce_gi_lut[8];
    vec4 sun_dir_view_and_inv_ext;
    vec4 sun_radiance_pi_and_inv_y;
    vec4 world_up_view_and_pad;
    uvec4 local_light_counts;
    vec4 local_light_grid_rect;
    uvec4 local_light_grid[64];
    vec4 local_lights[96];
} u_res_ubo;

vec4 load_resolve_rvt_ca(int idx) {
    if (idx == 0) return u_res_ubo.rvt_ca0;
    if (idx == 1) return u_res_ubo.rvt_ca1;
    if (idx == 2) return u_res_ubo.rvt_ca2;
    if (idx == 3) return u_res_ubo.rvt_ca3;
    if (idx == 4) return u_res_ubo.rvt_ca4;
    return u_res_ubo.rvt_ca5;
}

vec4 load_resolve_rvt_ly(int idx) {
    if (idx == 0) return u_res_ubo.rvt_ly0;
    if (idx == 1) return u_res_ubo.rvt_ly1;
    if (idx == 2) return u_res_ubo.rvt_ly2;
    if (idx == 3) return u_res_ubo.rvt_ly3;
    if (idx == 4) return u_res_ubo.rvt_ly4;
    return u_res_ubo.rvt_ly5;
}

layout(set = 0, binding = 15) uniform sampler2DArray u_rvt_albedo_rough;
layout(set = 0, binding = 19) uniform sampler2D u_custom_tex0;
layout(set = 0, binding = 20) uniform sampler2D u_custom_tex1;
layout(set = 0, binding = 21) uniform sampler2D u_custom_tex2;
layout(set = 0, binding = 22) uniform sampler2D u_custom_tex3;
layout(set = 0, binding = 23) uniform sampler2D u_custom_tex4;
layout(set = 0, binding = 24) uniform sampler2D u_custom_tex5;
layout(std140, set = 0, binding = 25) uniform CustomFloraMatUbo {
    vec4 params[32];
} u_custom_mat;

layout(push_constant, std430) uniform ClusterVisPush {
    mat4 view_proj;
    vec4 wind_flutter_time;
    vec4 cam_pos_world;
    vec4 wind_params;
    uvec4 bucket_and_ofs;
} pc;

layout(location = 0) out uint out_vis_id;
)GLSL";

static constexpr const char *kFloraCutoutVisFragGlsl = R"GLSL(#version 450

layout(set = 0, binding = 5) uniform sampler2DArray u_flora_albedo_alpha_arr;

layout(push_constant, std430) uniform ClusterVisPush {
    mat4 view_proj;
    vec4 wind_flutter_time;
    vec4 cam_pos_world;
    vec4 wind_params;
    uvec4 bucket_and_ofs;
} pc;

layout(location = 0) flat in uvec3 v_cutout_meta;
layout(location = 1) in vec2 v_uv;
layout(location = 2) in vec3 v_edge_dist_root;

layout(location = 0) out uint out_vis_id;

void main() {
    if (v_cutout_meta.x == 0u) {
        discard;
    }
    uint tex_layer = v_cutout_meta.y & 0xFFFFu;
    float alpha = 1.0;
    if (tex_layer != 0xFFFFu) {
        vec2 sample_uv = v_uv;
        if ((v_cutout_meta.y & (1u << 25u)) != 0u) {
            float min_m = (pc.cam_pos_world.w > 0.0)
                ? pc.cam_pos_world.w
                : (0.65 / max(float(textureSize(u_flora_albedo_alpha_arr, 0).x), 64.0));
            vec2 margin = clamp(fwidth(v_uv) * 0.75, vec2(min_m), vec2(0.08));
            sample_uv = clamp(sample_uv, margin, vec2(1.0) - margin);
        }
        alpha = texture(u_flora_albedo_alpha_arr, vec3(sample_uv, float(tex_layer))).a;
    }
    alpha *= v_edge_dist_root.x * v_edge_dist_root.z;

    if ((v_cutout_meta.y & (1u << 24u)) != 0u) {
        float opac = (v_cutout_meta.z > 0u) ? (float(v_cutout_meta.z) * (1.0 / 255.0)) : 0.65;
        float ign = fract(52.9829189 * fract(dot(gl_FragCoord.xy + vec2(pc.wind_flutter_time.w * 5.588238), vec2(0.06711056, 0.00583715))));
        if (alpha * opac < ign) {
            discard;
        }
    } else {
        float base_cut = max(float((v_cutout_meta.y >> 16u) & 0xFFu) * (1.0 / 255.0), 0.05);
        float far_t = smoothstep(28.0, 135.0, v_edge_dist_root.y);
        float uv_jit = (far_t > 0.0)
            ? (fract(52.9829189 * fract(dot(floor(v_uv * 256.0) + float(v_cutout_meta.x & 0x7Fu), vec2(0.06711056, 0.00583715)))) - 0.5)
            : 0.0;
        float cutoff = max(base_cut * mix(1.0, 0.54, far_t) + uv_jit * 0.08 * far_t, 0.04);
        if (alpha < cutoff) {
            discard;
        }
    }
    out_vis_id = v_cutout_meta.x;
}
)GLSL";

static constexpr const char *kFloraCutoutShadowFragGlsl = R"GLSL(#version 450

layout(set = 0, binding = 5) uniform sampler2DArray u_flora_albedo_alpha_arr;

layout(push_constant, std430) uniform ClusterVisPush {
    mat4 view_proj;
    vec4 wind_flutter_time;
    vec4 cam_pos_world;
    vec4 wind_params;
    uvec4 bucket_and_ofs;
} pc;

layout(location = 0) flat in uint v_shadow_meta;
layout(location = 1) in vec2 v_uv;

void main() {
    if (v_shadow_meta == 0u) {
        discard;
    }
    uint tex_layer = v_shadow_meta & 0xFFFFu;
    float alpha = 1.0;
    if (tex_layer != 0xFFFFu) {
        vec2 sample_uv = v_uv;
        if ((v_shadow_meta & (1u << 25u)) != 0u) {
            float min_m = (pc.wind_flutter_time.w > 0.0)
                ? pc.wind_flutter_time.w
                : (0.65 / max(float(textureSize(u_flora_albedo_alpha_arr, 0).x), 64.0));
            vec2 margin = clamp(fwidth(v_uv) * 0.75, vec2(min_m), vec2(0.08));
            sample_uv = clamp(sample_uv, margin, vec2(1.0) - margin);
        }
        alpha = texture(u_flora_albedo_alpha_arr, vec3(sample_uv, float(tex_layer))).a;
    }
    float cutoff = max(float((v_shadow_meta >> 16u) & 0xFFu) * (1.0 / 255.0), 0.08);
    if (alpha < cutoff) {
        discard;
    }
}
)GLSL";

static constexpr const char *kFloraGrassVisVertGlsl = R"GLSL(#version 450

struct EmittedBladeGpu {
    uvec4 root_and_yaw;
    uvec4 shape_wind_color;
};

layout(std430, set = 0, binding = 0) readonly buffer BladeBuf {
    EmittedBladeGpu blades[];
} u_blades;

layout(push_constant, std430) uniform GrassVisPush {
    mat4 view_proj;
    uint blade_tier;   // 0 = 5-Tri (15v), 1 = 2-Tri (6v), 2 = 1-Tri (3v)
    uint blade_offset; // 0, 32768, 98304
    uint pad1;
    uint pad2;
} pc;

#ifndef FLORA_SHADOW_PASS
layout(location = 0) flat out uint v_vis_id;
#endif

vec3 eval_blade_vertex(EmittedBladeGpu b, float t, float side_sign) {
    vec2 hw_pair = unpackHalf2x16(b.shape_wind_color.x);
    float h = hw_pair.x;
    float hw = hw_pair.y * (1.0 - 0.72 * t * t);
    vec2 bend = unpackHalf2x16(b.shape_wind_color.y);

    float yaw = float(b.root_and_yaw.w & 0xFFFFu) * (6.28318530718 / 65535.0);
    vec3 side_dir = vec3(-sin(yaw), 0.0, cos(yaw));

    vec2 b_norm = bend / max(h, 1e-3);
    float tip_y = h * sqrt(max(0.25, 1.0 - min(dot(b_norm, b_norm) * 0.65, 0.75)));
    vec3 p0 = uintBitsToFloat(b.root_and_yaw.xyz);
    vec3 p1 = p0 + vec3(bend.x * 0.35, h * 0.54, bend.y * 0.35);
    vec3 p2 = p0 + vec3(bend.x, tip_y, bend.y);

    float u = 1.0 - t;
    vec3 spine = p0 * (u * u) + p1 * (2.0 * u * t) + p2 * (t * t);
    return spine + side_dir * (side_sign * hw);
}

void main() {
    uint blade_idx = uint(gl_InstanceIndex);
    uint vid = uint(gl_VertexIndex);
    uint local_tri = vid / 3u;
    uint corner = vid - local_tri * 3u;

    EmittedBladeGpu b = u_blades.blades[pc.blade_offset + blade_idx];
    float t = 0.0;
    float s = 0.0;

    if (pc.blade_tier == 0u) {
        // 5-Tri curved ribbon: 2 lower quads (tris 0..3) + pointed tip (tri 4).
        if (local_tri == 0u) {
            t = (corner == 2u) ? 0.36 : 0.0;
            s = (corner == 1u) ? 1.0 : -1.0;
        } else if (local_tri == 1u) {
            t = (corner == 0u) ? 0.0 : 0.36;
            s = (corner == 2u) ? -1.0 : 1.0;
        } else if (local_tri == 2u) {
            t = (corner == 2u) ? 0.72 : 0.36;
            s = (corner == 1u) ? 1.0 : -1.0;
        } else if (local_tri == 3u) {
            t = (corner == 0u) ? 0.36 : 0.72;
            s = (corner == 2u) ? -1.0 : 1.0;
        } else {
            t = (corner == 2u) ? 1.0 : 0.72;
            s = (corner == 0u) ? -1.0 : ((corner == 1u) ? 1.0 : 0.0);
        }
    } else if (pc.blade_tier == 1u) {
        // 2-Tri curved blade: lower quad-half + upper pointed triangle.
        if (local_tri == 0u) {
            t = (corner == 2u) ? 0.52 : 0.0;
            s = (corner == 1u) ? 1.0 : -1.0;
        } else {
            t = (corner == 0u) ? 0.0 : ((corner == 1u) ? 0.52 : 1.0);
            s = (corner == 0u) ? 1.0 : ((corner == 1u) ? -1.0 : 0.0);
        }
    } else {
        // 1-Tri single tapered curved blade.
        t = (corner == 2u) ? 1.0 : 0.0;
        s = (corner == 0u) ? -1.0 : ((corner == 1u) ? 1.0 : 0.0);
    }

    vec3 world_p = eval_blade_vertex(b, t, s);
    gl_Position = pc.view_proj * vec4(world_p, 1.0);

    uint payload = ((pc.blade_tier & 0x3u) << 20u) | (blade_idx & 0xFFFFFu);
    v_vis_id = (4u << 29u) | ((payload & 0x3FFFFFu) << 7u) | (local_tri & 0x7Fu);
}
)GLSL";

static constexpr const char *kFloraCanopyShellVisVertGlsl = R"GLSL(#version 450

struct MacroCellGpu {
    vec4 min_and_ofs;
    vec4 max_and_cnt;
};

layout(std430, set = 0, binding = 0) readonly buffer VisibleShellBuf {
    uint shell_cells[];
} u_visible_shells;

layout(std430, set = 0, binding = 1) readonly buffer MacroCellBuf {
    MacroCellGpu cells[];
} u_cells;

layout(push_constant, std430) uniform ShellVisPush {
    mat4 view_proj;
} pc;

#ifndef FLORA_SHADOW_PASS
layout(location = 0) flat out uint v_vis_id;
#endif

void main() {
    uint shell_slot = uint(gl_InstanceIndex);
    uint cid = u_visible_shells.shell_cells[shell_slot];
    MacroCellGpu cell = u_cells.cells[cid];

    // 16x16 subsampled canopy dome over the 32m x 32m forest chunk (256 quads * 6 = 1536 verts).
    uint quad_id = uint(gl_VertexIndex) / 6u;
    uint corner = uint(gl_VertexIndex) - quad_id * 6u;
    uint qx = quad_id & 15u;
    uint qz = quad_id >> 4u;

    uvec2 c_ofs;
    if (corner == 0u) c_ofs = uvec2(0u, 0u);
    else if (corner == 1u) c_ofs = uvec2(1u, 0u);
    else if (corner == 2u) c_ofs = uvec2(1u, 1u);
    else if (corner == 3u) c_ofs = uvec2(0u, 0u);
    else if (corner == 4u) c_ofs = uvec2(1u, 1u);
    else c_ofs = uvec2(0u, 1u);

    vec2 uv = vec2(uvec2(qx, qz) + c_ofs) * (1.0 / 16.0);
    vec2 edge = min(uv, 1.0 - uv) * 4.0;
    float dome = clamp(min(edge.x, edge.y), 0.0, 1.0);
    float world_y = mix(cell.min_and_ofs.y, cell.max_and_cnt.y * 0.92, dome);
    vec3 world_p = vec3(
        mix(cell.min_and_ofs.x, cell.max_and_cnt.x, uv.x),
        world_y,
        mix(cell.min_and_ofs.z, cell.max_and_cnt.z, uv.y));

    gl_Position = pc.view_proj * vec4(world_p, 1.0);
    uint local_tri = uint(gl_VertexIndex) / 3u;
    v_vis_id = (3u << 29u) | ((cid & 0x3FFFFFu) << 7u) | (local_tri & 0x7Fu);
}
)GLSL";

static constexpr const char *kFloraVoxelHullVertGlsl = R"GLSL(#version 450

struct VisibleWorkItemGpu {
    uint instance_index;
    uint resource_index;
    uint species_and_flags;
    uint pivot_state_offset;
};

struct SpeciesHeaderGpu {
    vec4 min_and_rad;
    vec4 max_and_lod0_px;
    uvec4 cluster_ranges;
    uvec4 shadow_and_vox;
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

layout(std430, set = 0, binding = 0) readonly buffer VisibleWorkBuf {
    VisibleWorkItemGpu items[];
} u_vis_work;

layout(std430, set = 0, binding = 1) readonly buffer SpeciesTableBuf {
    SpeciesRecordGpu records[];
} u_species_table;

layout(std430, set = 0, binding = 2) readonly buffer InstanceAnimBuf {
    uvec4 data[];
} u_inst_anim;

layout(push_constant, std430) uniform VoxelVisPush {
    mat4 view_proj;
    vec4 cam_pos_world;
    uint voxel_work_offset;
    uint pad0;
    uint pad1;
    uint pad2;
} pc;

layout(location = 0) flat out uint v_work_idx;
layout(location = 1) out vec3 v_local_pos;
layout(location = 2) flat out vec3 v_local_cam;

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

vec2 unpack_flora_scales(uint packed_w) {
    uint q_xz = (packed_w >> 16u) & 0x3FFu;
    uint q_yr = (packed_w >> 26u) & 0x3Fu;
    float sxz = max(0.10 + float(q_xz) * (7.90 / 1023.0), 0.05);
    float sy = sxz * ((q_yr == 0u) ? 1.0 : (0.40 + float(q_yr - 1u) * (2.10 / 62.0)));
    return vec2(sxz, max(sy, 0.05));
}

void main() {
    uint work_idx = uint(gl_InstanceIndex);
    VisibleWorkItemGpu item = u_vis_work.items[pc.voxel_work_offset + work_idx];
    uint species_id = item.species_and_flags & 0xFFFFu;
    SpeciesHeaderGpu sp = u_species_table.records[species_id].header;

    // 12-Triangle unit cube indices (36 vertices, outward CCW).
    const int kCubeTri[36] = int[36](
        0, 2, 1, 0, 3, 2,  4, 5, 6, 4, 6, 7,
        0, 1, 5, 0, 5, 4,  2, 3, 7, 2, 7, 6,
        0, 4, 7, 0, 7, 3,  1, 2, 6, 1, 6, 5
    );
    int c_id = kCubeTri[gl_VertexIndex % 36];
    vec3 uvw = vec3(float(c_id & 1), float((c_id >> 1) & 1), float((c_id >> 2) & 1));
    vec3 local_p = mix(sp.min_and_rad.xyz, sp.max_and_lod0_px.xyz, uvw);

    uvec4 raw_inst = u_inst_anim.data[item.instance_index];
    vec3 inst_pos = uintBitsToFloat(raw_inst.xyz);
    mat3 inst_rot = unpack_flora_basis(raw_inst.w & 0xFFFFu);
    vec2 sc2 = unpack_flora_scales(raw_inst.w);
    vec3 scale3 = vec3(sc2.x, sc2.y, sc2.x);

    vec3 world_p = inst_pos + (inst_rot * (local_p * scale3));
    vec3 rel_cam = pc.cam_pos_world.xyz - inst_pos;
    vec3 local_cam = (transpose(inst_rot) * rel_cam) / scale3;

    gl_Position = pc.view_proj * vec4(world_p, 1.0);
    v_work_idx = work_idx;
    v_local_pos = local_p;
    v_local_cam = local_cam;
}
)GLSL";

static constexpr const char *kFloraVoxelDdaFragGlsl = R"GLSL(#version 450

struct VisibleWorkItemGpu {
    uint instance_index;
    uint resource_index;
    uint species_and_flags;
    uint pivot_state_offset;
};

struct SpeciesHeaderGpu {
    vec4 min_and_rad;
    vec4 max_and_lod0_px;
    uvec4 cluster_ranges;
    uvec4 shadow_and_vox;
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

struct SggxVoxelBrickGpu {
    uvec4 occ_and_mat;  // x = occ_lo, y = occ_hi, z = albedo_rough, w = trans_density
    uvec4 sggx_and_pos; // x = sggx, y = bent_cone, z = coord_flags, w = wind_tint
};

layout(std430, set = 0, binding = 0) readonly buffer VisibleWorkBuf {
    VisibleWorkItemGpu items[];
} u_vis_work;

layout(std430, set = 0, binding = 1) readonly buffer SpeciesTableBuf {
    SpeciesRecordGpu records[];
} u_species_table;

layout(std430, set = 0, binding = 2) readonly buffer InstanceAnimBuf {
    uvec4 data[];
} u_inst_anim;

layout(std430, set = 0, binding = 3) readonly buffer VoxelLookupBuf {
    uint lookup_pairs[]; // 2 x uint16 per u32
} u_voxel_lookup;

layout(std430, set = 0, binding = 4) readonly buffer VoxelBrickBuf {
    SggxVoxelBrickGpu bricks[];
} u_bricks;

layout(push_constant, std430) uniform VoxelVisPush {
    mat4 view_proj;
    vec4 cam_pos_world;
    uint voxel_work_offset;
    uint pad0;
    uint pad1;
    uint pad2;
} pc;

layout(location = 0) flat in uint v_work_idx;
layout(location = 1) in vec3 v_local_pos;
layout(location = 2) flat in vec3 v_local_cam;

layout(location = 0) out uint out_vis_id;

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

vec2 unpack_flora_scales(uint packed_w) {
    uint q_xz = (packed_w >> 16u) & 0x3FFu;
    uint q_yr = (packed_w >> 26u) & 0x3Fu;
    float sxz = max(0.10 + float(q_xz) * (7.90 / 1023.0), 0.05);
    float sy = sxz * ((q_yr == 0u) ? 1.0 : (0.40 + float(q_yr - 1u) * (2.10 / 62.0)));
    return vec2(sxz, max(sy, 0.05));
}

uint fetch_brick_u16(uint flat_idx) {
    uint word = u_voxel_lookup.lookup_pairs[flat_idx >> 1u];
    return ((flat_idx & 1u) == 0u) ? (word & 0xFFFFu) : ((word >> 16u) & 0xFFFFu);
}

void main() {
    VisibleWorkItemGpu item = u_vis_work.items[pc.voxel_work_offset + v_work_idx];
    uint species_id = item.species_and_flags & 0xFFFFu;
    SpeciesHeaderGpu sp = u_species_table.records[species_id].header;

    vec3 bmin = sp.min_and_rad.xyz;
    vec3 bmax = sp.max_and_lod0_px.xyz;
    vec3 ray_dir = normalize(v_local_pos - v_local_cam);
    vec3 inv_d = 1.0 / ( sign(ray_dir) * max(abs(ray_dir), vec3(1e-6)) );

    vec3 t0 = (bmin - v_local_cam) * inv_d;
    vec3 t1 = (bmax - v_local_cam) * inv_d;
    vec3 tmin_v = min(t0, t1);
    vec3 tmax_v = max(t0, t1);
    float t_enter = max(0.0, max(tmin_v.x, max(tmin_v.y, tmin_v.z)));
    float t_exit = min(tmax_v.x, min(tmax_v.y, tmax_v.z));
    if (t_enter > t_exit) {
        discard;
    }

    uint grid_xz = (sp.shadow_and_vox.w >> 16u) & 0xFFu;
    uint grid_y = (sp.shadow_and_vox.w >> 24u) & 0xFFu;
    ivec3 vdim = ivec3(int(grid_xz * 4u), int(grid_y * 4u), int(grid_xz * 4u));
    vec3 cell_sz = (bmax - bmin) / vec3(vdim);

    vec3 start_p = (v_local_cam + ray_dir * (t_enter + 1e-4) - bmin) / cell_sz;
    ivec3 iv = clamp(ivec3(floor(start_p)), ivec3(0), vdim - ivec3(1));
    ivec3 step_i = ivec3(ray_dir.x >= 0.0 ? 1 : -1, ray_dir.y >= 0.0 ? 1 : -1, ray_dir.z >= 0.0 ? 1 : -1);
    vec3 t_delta = abs(cell_sz * inv_d);
    vec3 next_b = bmin + (vec3(iv) + vec3(greaterThanEqual(ray_dir, vec3(0.0)))) * cell_sz;
    vec3 t_max = (next_b - v_local_cam) * inv_d;

    float t_curr = t_enter;
    uint lookup_base = item.resource_index;
    uint brick_base = sp.shadow_and_vox.z & 0xFFFFu;
    uint last_flat_b = 0xFFFFFFFFu;
    uint cached_brick = 0xFFFFu;
    uvec2 cached_occ = uvec2(0u);

    for (int iter = 0; iter < 38; iter++) {
        if (any(lessThan(iv, ivec3(0))) || any(greaterThanEqual(iv, vdim)) || t_curr > t_exit) {
            break;
        }
        uvec3 bc = uvec3(iv) >> 2u;
        uint flat_b = lookup_base + (bc.z * grid_y + bc.y) * grid_xz + bc.x;
        if (flat_b != last_flat_b) {
            last_flat_b = flat_b;
            cached_brick = fetch_brick_u16(flat_b);
            if (cached_brick != 0xFFFFu) {
                cached_occ = u_bricks.bricks[brick_base + cached_brick].occ_and_mat.xy;
            }
        }
        if (cached_brick != 0xFFFFu) {
            uvec3 lv = uvec3(iv) & 3u;
            uint bit = lv.x + 4u * lv.y + 16u * lv.z;
            uint mask_word = (bit < 32u) ? cached_occ.x : cached_occ.y;
            uint shift = bit & 31u;
            if (((mask_word >> shift) & 1u) != 0u) {
                vec3 hit_local = v_local_cam + ray_dir * t_curr;
                uvec4 raw_inst = u_inst_anim.data[item.instance_index];
                vec3 inst_pos = uintBitsToFloat(raw_inst.xyz);
                mat3 inst_rot = unpack_flora_basis(raw_inst.w & 0xFFFFu);
                vec2 sc2 = unpack_flora_scales(raw_inst.w);
                vec3 hit_world = inst_pos + (inst_rot * (hit_local * vec3(sc2.x, sc2.y, sc2.x)));
                vec4 hit_clip = pc.view_proj * vec4(hit_world, 1.0);
                gl_FragDepth = clamp(hit_clip.z / max(hit_clip.w, 1e-5), 0.0, 1.0);

                uint payload = ((v_work_idx & 0xFFFFu) << 6u) | (cached_brick & 0x3Fu);
                out_vis_id = (2u << 29u) | ((payload & 0x3FFFFFu) << 7u) | (bit & 0x3Fu);
                return;
            }
        }

        if (t_max.x < t_max.y) {
            if (t_max.x < t_max.z) {
                t_curr = t_max.x; t_max.x += t_delta.x; iv.x += step_i.x;
            } else {
                t_curr = t_max.z; t_max.z += t_delta.z; iv.z += step_i.z;
            }
        } else {
            if (t_max.y < t_max.z) {
                t_curr = t_max.y; t_max.y += t_delta.y; iv.y += step_i.y;
            } else {
                t_curr = t_max.z; t_max.z += t_delta.z; iv.z += step_i.z;
            }
        }
    }

    discard;
}
)GLSL";

} // namespace ANGE
