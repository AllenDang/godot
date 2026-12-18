/**************************************************************************/
/*  flora_tile_resolve.glsl.h                                             */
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

// Stage 2 Subpass 2 & Desktop 8x8 Tile VisID Bitmask Compute Resolve (#version 450):
//   - Zero instructions on non-flora pixels (Mobile: Hardware Early-Stencil == 0x80;
//     Desktop IMR: 8x8 Tile VisID Bitmask DispatchIndirect skipping sky/building/ground tiles).
//   - Single-sample (1.0x) analytical clip-space Cramer barycentrics + derivatives.
//   - FP16 SGGX Microflake specular + grazing velvet + Beer-Lambert chlorophyll
//     dual-lobe transmittance + dynamic BentNormal self-shadow + Canopy Bounce GI
//     + exact wind + camera RG16F motion vectors.

#define ANGE_FLORA_STR_INNER(value) #value
#define ANGE_FLORA_STR(value) ANGE_FLORA_STR_INNER(value)
#define ANGE_FLORA_RVT_SAMPLE_MIN 0.01
#define ANGE_FLORA_RVT_DOMINANT_MIN 0.95

namespace ANGE {
static constexpr float kFloraRvtSampleMin = float(ANGE_FLORA_RVT_SAMPLE_MIN);
static constexpr float kFloraRvtDominantMin = float(ANGE_FLORA_RVT_DOMINANT_MIN);

static constexpr const char *kFloraResolveVertGlsl = R"GLSL(#version 450

void main() {
    if (gl_VertexIndex >= 3) {
        gl_Position = vec4(0.0, 0.0, 0.0, 1.0);
        return;
    }
    // ARM Mali Vulkan 1.3 fullscreen-triangle bug-safe vertex generator.
    vec2 v;
    if (gl_VertexIndex == 0) {
        v = vec2(-1.0, -1.0);
    } else if (gl_VertexIndex == 1) {
        v = vec2(-1.0, 3.0);
    } else {
        v = vec2(3.0, -1.0);
    }
    gl_Position = vec4(v, 0.0, 1.0);
}
)GLSL";

// GPU-driven conservative per-bucket screen-space bounding quad (6 vertices = 2 tris).
// Reads exact screen AABB accumulated in Stage 1.5 Pre-Eval so sparse buckets skip
// off-bounds tiles & early-stencil work while preserving 100% pixel coverage.
static constexpr const char *kFloraResolveBoundedVertGlsl = R"GLSL(#version 450

layout(std430, set = 0, binding = 16) readonly buffer BucketScreenBoundsIn {
    uvec4 bounds[128];
} u_bucket_bounds;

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
#ifndef FLORA_HAS_LOCAL_LIGHTS
#define FLORA_HAS_LOCAL_LIGHTS 1
#endif
    uvec4 local_light_counts;
    vec4 local_light_grid_rect;
#if FLORA_HAS_LOCAL_LIGHTS
    uvec4 local_light_grid[64];
    vec4 local_lights[96];
#endif
} pc_v;

layout(push_constant, std430) uniform FloraCachePushVert {
    uint work_base;
    uint map_base;
    uint cluster_vec4s;
    uint bucket_id;
} fcpc_v;

void main() {
    uvec4 b = u_bucket_bounds.bounds[fcpc_v.bucket_id];
    if (b.x == 0u || b.z == 0u) {
        gl_Position = vec4(0.0, 0.0, 0.0, 1.0);
        return;
    }
    vec2 pad = pc_v.viewport_and_inv.zw * 2.5;
    vec2 uv_min = max(vec2(float(65536u - b.x), float(65536u - b.y)) * (1.0 / 65535.0) - pad, vec2(0.0));
    vec2 uv_max = min(vec2(float(b.z - 1u), float(b.w - 1u)) * (1.0 / 65535.0) + pad, vec2(1.0));
    vec2 ndc_min = uv_min * 2.0 - 1.0;
    vec2 ndc_max = uv_max * 2.0 - 1.0;
    vec2 p;
    if (gl_VertexIndex == 0 || gl_VertexIndex == 3) {
        p = vec2(ndc_min.x, ndc_min.y);
    } else if (gl_VertexIndex == 1) {
        p = vec2(ndc_max.x, ndc_min.y);
    } else if (gl_VertexIndex == 2 || gl_VertexIndex == 4) {
        p = vec2(ndc_max.x, ndc_max.y);
    } else {
        p = vec2(ndc_min.x, ndc_max.y);
    }
    gl_Position = vec4(p, 0.0, 1.0);
}
)GLSL";

// Shared GLSL body included by both Subpass 2 Fragment Resolve and Desktop Compute Resolve.
static constexpr const char *kFloraResolveCommonHeaderGlsl = R"GLSL(
#extension GL_EXT_control_flow_attributes : enable
struct VisibleWorkItemGpu {
    uint instance_index;
    uint resource_index;
    uint species_and_flags;
    uint pivot_state_offset;
};

#ifndef FLORA_BATCH_HAS_ALBEDO
#define FLORA_BATCH_HAS_ALBEDO(original) (original)
#endif
#ifndef FLORA_BATCH_HAS_NORMAL
#define FLORA_BATCH_HAS_NORMAL(original) (original)
#endif
#ifndef FLORA_BATCH_CLAMP_UV
#define FLORA_BATCH_CLAMP_UV(original) (original)
#endif
#ifndef FLORA_BATCH_HAS_ALPHA
#define FLORA_BATCH_HAS_ALPHA(original) (original)
#endif
#ifndef FLORA_BATCH_SAMPLE_TERRAIN
#define FLORA_BATCH_SAMPLE_TERRAIN(original) (original)
#endif
#ifndef FLORA_BATCH_DOMINANT_TERRAIN
#define FLORA_BATCH_DOMINANT_TERRAIN(original) (original)
#endif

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

struct SggxVoxelBrickGpu {
    uvec4 occ_and_mat;
    uvec4 sggx_and_pos;
};

struct EmittedBladeGpu {
    uvec4 root_and_yaw;
    uvec4 shape_wind_color;
};

struct MacroCellGpu {
    vec4 min_and_ofs;
    vec4 max_and_cnt;
};

#ifndef FLORA_USE_VERTEX_CACHE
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
#endif

struct CramerBary {
    vec3 lambda;
    vec2 dl1;
    vec2 dl2;
    bool valid;
};

CramerBary solve_clip_barycentrics(vec4 c0, vec4 c1, vec4 c2, vec2 ndc, vec2 two_over_vp) {
    CramerBary res;
    res.lambda = vec3(1.0, 0.0, 0.0);
    res.dl1 = vec2(0.0);
    res.dl2 = vec2(0.0);
    res.valid = false;

    if (min(abs(c0.w), min(abs(c1.w), abs(c2.w))) < 1e-6) {
        return res;
    }
    float iw0 = 1.0 / c0.w;
    float iw1 = 1.0 / c1.w;
    float iw2 = 1.0 / c2.w;

    vec2 p0 = c0.xy * iw0;
    vec2 p1 = c1.xy * iw1;
    vec2 p2 = c2.xy * iw2;

    vec2 e1 = p1 - p0;
    vec2 e2 = p2 - p0;
    float det = e1.x * e2.y - e1.y * e2.x;
    if (abs(det) < 1e-11) {
        return res;
    }
    float inv_det = 1.0 / det;
    vec2 d = ndc - p0;
    float s1 = (d.x * e2.y - d.y * e2.x) * inv_det;
    float s2 = (e1.x * d.y - e1.y * d.x) * inv_det;
    float s0 = 1.0 - s1 - s2;

    vec2 ds1 = vec2(e2.y, -e2.x) * inv_det * two_over_vp;
    vec2 ds2 = vec2(-e1.y, e1.x) * inv_det * two_over_vp;
    vec2 ds0 = -ds1 - ds2;

    float w0 = s0 * iw0;
    float w1 = s1 * iw1;
    float w2 = s2 * iw2;
    float denom = w0 + w1 + w2;
    if (abs(denom) < 1e-11) {
        return res;
    }
    float inv_denom = 1.0 / denom;
    res.lambda = clamp(vec3(w0, w1, w2) * inv_denom, vec3(0.0), vec3(1.0));
    float lsum = max(res.lambda.x + res.lambda.y + res.lambda.z, 1e-6);
    res.lambda /= lsum;

    vec2 ddenom = ds0 * iw0 + ds1 * iw1 + ds2 * iw2;
    res.dl1 = (ds1 * iw1 - res.lambda.y * ddenom) * inv_denom;
    res.dl2 = (ds2 * iw2 - res.lambda.z * ddenom) * inv_denom;
    res.valid = true;
    return res;
}

#ifndef FLORA_USE_VERTEX_CACHE
// Closed-form SGGX microflake + Beer-Lambert botanical shading aligned with Godot Forward Mobile BRDF.
vec3 shade_flora_surface(
    vec3 world_pos,
    vec3 n,
    vec3 bent_n,
    float cone_open,
    vec3 base_albedo,
    float roughness,
    vec3 trans_rgb,
    float velvet_strength,
    float thickness,
    bool flip_backface,
    float wrap_amount,
    float bounce_weight,
    vec3 cam_pos,
    vec3 sun_dir,
    vec3 sun_radiance,
    vec3 sky_ambient,
    vec4 bounce_gi,
    float shadow_vis,
    vec4 fog_color_density)
{
    vec3 v = normalize(cam_pos - world_pos);
    // Only flip thin double-sided cards without spherical outward crown normals.
    if (flip_backface && dot(n, v) < 0.0) {
        n = -n;
    }

    float ndl = dot(n, sun_dir);
    float wrap_diff = (wrap_amount > 1e-4)
        ? clamp((ndl + wrap_amount) / (1.0 + wrap_amount), 0.0, 1.0)
        : max(ndl, 0.0);

    // Dynamic directional BentNormal + ConeAngle self-shadowing (rotates live with sun!).
    // Ground-fused matte grass (cone_open >= 0.995) bypasses canopy self-shadowing so root
    // diffuse + ambient matches Godot Forward Mobile diffuse_lambert ground 1:1.
    float direct_vis = shadow_vis;
    if (cone_open < 0.995) {
        float bent_dot = dot(bent_n, sun_dir);
        float self_shadow = smoothstep(-cone_open * 0.45, max(cone_open * 0.85, 0.12), bent_dot);
        direct_vis = shadow_vis * mix(0.35, 1.0, self_shadow);
    }

    // SGGX Microflake specular (disabled on matte roughness >= 0.985 surfaces) + grazing velvet.
    float spec = 0.0;
    if (roughness < 0.985 && ndl > 0.0) {
        vec3 h = normalize(v + sun_dir);
        float ndh = max(dot(n, h), 0.0);
        float a2 = max(roughness * roughness * roughness * roughness, 0.008);
        float denom_s = ndh * ndh * (a2 - 1.0) + 1.0;
        float d_ggx = a2 / max(3.14159265 * denom_s * denom_s, 1e-4);
        float fresnel = 0.04 + 0.96 * pow(1.0 - max(dot(v, h), 0.0), 5.0);
        spec = min(d_ggx * fresnel * 0.20, 1.8) * ndl;
    }
    float ndv = max(dot(n, v), 0.02);
    float grazing_velvet = pow(1.0 - ndv, 3.0) * velvet_strength;

    // Physical GGX-lobe forward & back-transmittance matching source_foliage_light.gdshaderinc.
    vec3 transmitted = vec3(0.0);
    if (dot(trans_rgb, vec3(1.0)) > 1e-4) {
        float trans_wrap = clamp((-ndl + 0.5) * 0.44444445, 0.0, 1.0);
        float nh_back = clamp(dot(v, -sun_dir), 0.0, 1.0);
        float d_t = (nh_back * 0.36 - nh_back) * nh_back + 1.0;
        float scatter = 0.36 / max(3.14159265 * d_t * d_t, 1e-4);
        vec3 beer_atten = exp(-max(vec3(1.0) - trans_rgb, vec3(0.05)) * thickness * 1.4);
        transmitted = sun_radiance * trans_rgb * beer_atten * (trans_wrap * scatter) * shadow_vis;
    }

    vec3 direct_lit = sun_radiance * (base_albedo * wrap_diff + vec3(spec) + base_albedo * grazing_velvet * 0.18) * direct_vis;

    // Hemisphere ambient matching Godot Forward Mobile ambient_light * albedo * ao + subtle canopy bounce.
    float hemi = 0.5 + 0.5 * n.y;
    float base_ao = (cone_open >= 0.995) ? 1.0 : clamp(cone_open * 0.80 + 0.20, 0.25, 1.0);
    float ambient_occl = base_ao * mix(1.0, bounce_gi.a, bounce_weight);
    vec3 indirect_lit = base_albedo * (sky_ambient * mix(0.68, 1.0, hemi) * ambient_occl + bounce_gi.rgb * (0.16 * bounce_weight));
    indirect_lit += sky_ambient * grazing_velvet * ambient_occl * 0.14;

    vec3 hdr = direct_lit + transmitted + indirect_lit;

    // Exponential aerial perspective / height fog blend.
    if (fog_color_density.w > 1e-6) {
        float dist = length(cam_pos - world_pos);
        float fog_f = 1.0 - exp(-dist * fog_color_density.w);
        hdr = mix(hdr, fog_color_density.rgb, clamp(fog_f, 0.0, 1.0));
    }

    return max(hdr, vec3(0.0));
}
#endif
)GLSL";

static constexpr const char *kFloraResolveCoreBodyGlsl = R"GLSL(
#ifndef FLORA_USE_VERTEX_CACHE
vec3 eval_blade_pos_resolve(EmittedBladeGpu b, float t, float side_sign, bool use_prev_wind) {
    vec2 hw_pair = unpackHalf2x16(b.shape_wind_color.x);
    float h = hw_pair.x;
    float hw = hw_pair.y * (1.0 - 0.72 * t * t);
    vec2 bend = unpackHalf2x16(use_prev_wind ? b.shape_wind_color.z : b.shape_wind_color.y);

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

void grass_tri_ts(uint tier, uint local_tri, out vec3 t_v, out vec3 s_v) {
    if (tier == 0u) {
        if (local_tri == 0u)      { t_v = vec3(0.0, 0.0, 0.36);  s_v = vec3(-1.0, 1.0, -1.0); }
        else if (local_tri == 1u) { t_v = vec3(0.0, 0.36, 0.36); s_v = vec3(1.0, 1.0, -1.0); }
        else if (local_tri == 2u) { t_v = vec3(0.36, 0.36, 0.72); s_v = vec3(-1.0, 1.0, -1.0); }
        else if (local_tri == 3u) { t_v = vec3(0.36, 0.72, 0.72); s_v = vec3(1.0, 1.0, -1.0); }
        else                      { t_v = vec3(0.72, 0.72, 1.0);  s_v = vec3(-1.0, 1.0, 0.0); }
    } else if (tier == 1u) {
        if (local_tri == 0u)      { t_v = vec3(0.0, 0.0, 0.52);  s_v = vec3(-1.0, 1.0, -1.0); }
        else                      { t_v = vec3(0.0, 0.52, 1.0);  s_v = vec3(1.0, -1.0, 0.0); }
    } else {
        t_v = vec3(0.0, 0.0, 1.0);
        s_v = vec3(-1.0, 1.0, 0.0);
    }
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
#endif

#ifndef FLORA_HAS_TERRAIN_SHADOW
#define FLORA_HAS_TERRAIN_SHADOW 1
#endif

vec4 sample_flora_bounce_gi(vec3 world_pos) {
    vec2 b_xz = (world_pos.xz - pc.bounce_origin_and_ext.xy) * pc.sun_dir_view_and_inv_ext.w + 0.5;
    float b_y = (world_pos.y - pc.sun_color_and_base_y.w) * pc.sun_radiance_pi_and_inv_y.w;
    if (b_xz.x < 0.0 || b_xz.x > 1.0 || b_xz.y < 0.0 || b_xz.y > 1.0 || b_y < 0.0 || b_y > 1.0) {
        return vec4(0.0, 0.0, 0.0, 1.0);
    }
    float ty = clamp(b_y * 8.0 - 0.5, 0.0, 7.0);
    int i0 = int(floor(ty));
    int i1 = min(i0 + 1, 7);
    return mix(pc.bounce_gi_lut[i0], pc.bounce_gi_lut[i1], ty - float(i0));
}

float sample_long_range_terrain_shadow(vec3 world_pos) {
#if !FLORA_HAS_TERRAIN_SHADOW
    return 1.0;
#else
    if (pc.terrain_shadow_params.w < 0.5) {
        return 1.0;
    }
    vec3 step_dir = pc.sun_dir_and_energy.xyz;
    if (step_dir.y <= 0.02) {
        return 0.35;
    }
    // Since step_dir.y > 0.02 > 0, ray p.y strictly increases with i and terrain height <= h_min + h_range.
    float h_max_cut = pc.terrain_shadow_params.z;
    if (world_pos.y >= h_max_cut) {
        return 1.0;
    }
    // 4-step terrain heightfield horizon raymarch for > 45m dawn/dusk long shadows.
    float step_len = 8.0;
    for (int i = 1; i <= 4; i++) {
        vec3 p = world_pos + step_dir * (step_len * float(i));
        if (p.y >= h_max_cut) {
            break;
        }
        vec2 tuv = (p.xz - pc.terrain_origin_and_inv.xy) * pc.terrain_origin_and_inv.zw;
        if (any(lessThan(tuv, vec2(0.0))) || any(greaterThan(tuv, vec2(1.0)))) {
            break;
        }
        float th = pc.terrain_shadow_params.x + textureLod(u_terrain_height, tuv, 0.0).r * pc.terrain_shadow_params.y;
        if (th > p.y + 0.35) {
            return 0.28;
        }
        step_len *= 1.8;
    }
    return 1.0;
#endif
}

vec3 rvt_decode_normal(vec2 enc) {
    vec2 hemi = enc * 2.0 - 1.0;
    vec2 p = vec2(hemi.x + hemi.y, hemi.x - hemi.y) * 0.5;
    return normalize(vec3(p.x, 1.0 - abs(p.x) - abs(p.y), p.y));
}

bool sample_terrain_rvt_ground(vec2 world_xz, out vec3 out_albedo_lin, out vec3 out_world_normal) {
    uint ready = pc.rvt_meta.x;
    if (pc.rvt_meta.y == 0u || ready == 0u) {
        out_albedo_lin = vec3(0.0);
        out_world_normal = vec3(0.0, 1.0, 0.0);
        return false;
    }
    int ring = -1;
    float cheb_norm = 0.0;
    for (int i = 0; i < 6; i++) {
        if (((ready >> uint(i)) & 1u) == 0u) {
            continue;
        }
        vec4 ca = load_resolve_rvt_ca(i);
        float d = max(abs(world_xz.x - ca.x), abs(world_xz.y - ca.y)) * load_resolve_rvt_ly(i).x;
        if (i == 5 || d < 0.45) {
            ring = i;
            cheb_norm = d;
            break;
        }
    }
    if (ring < 0) {
        out_albedo_lin = vec3(0.0);
        out_world_normal = vec3(0.0, 1.0, 0.0);
        return false;
    }
    vec4 ca0 = load_resolve_rvt_ca(ring);
    vec4 ly0 = load_resolve_rvt_ly(ring);
    vec2 uv0 = fract((world_xz - ca0.zw) * ly0.x);
    vec4 ar = textureLod(u_rvt_albedo_rough, vec3(uv0, ly0.z), ly0.w);
    vec4 na = textureLod(u_rvt_normal_ao, vec3(uv0, ly0.z), ly0.w);

    float blend = (ring < 5) ? smoothstep(0.35, 0.45, cheb_norm) : 0.0;
    if (blend > 0.001) {
        int next_ring = -1;
        for (int j = ring + 1; j < 6; j++) {
            if (((ready >> uint(j)) & 1u) != 0u) {
                next_ring = j;
                break;
            }
        }
        if (next_ring >= 0) {
            vec4 ca1 = load_resolve_rvt_ca(next_ring);
            vec4 ly1 = load_resolve_rvt_ly(next_ring);
            vec2 uv1 = fract((world_xz - ca1.zw) * ly1.x);
            vec4 ar1 = textureLod(u_rvt_albedo_rough, vec3(uv1, ly1.z), ly1.w);
            vec4 na1 = textureLod(u_rvt_normal_ao, vec3(uv1, ly1.z), ly1.w);
            ar = mix(ar, ar1, blend);
            na = mix(na, na1, blend);
        }
    }

    vec3 alb = ar.rgb * ar.rgb;
    float rough = ar.a;
    vec3 wn = rvt_decode_normal(na.rg);
    float rvt_wet = na.a;
    float weather_wet = pc.grass_ground_mix.z;
    if (weather_wet > 0.002) {
        float rain = clamp(weather_wet * (1.0 - rvt_wet), 0.0, 1.0);
        float porous = clamp(rough * 1.1 - 0.1, 0.2, 1.0);
        alb *= (1.0 - rain * 0.36 * porous);
        wn = normalize(mix(wn, vec3(0.0, 1.0, 0.0), rain * 0.25));
    }
    out_albedo_lin = alb;
    out_world_normal = wn;
    return true;
}

bool sample_terrain_rvt_tone(vec2 world_xz, out vec3 out_albedo_lin) {
    vec3 dummy_n;
    return sample_terrain_rvt_ground(world_xz, out_albedo_lin, dummy_n);
}

#ifndef FLORA_USE_VERTEX_CACHE
bool sample_authored_tone_map(vec2 root_xz, uint tone_layer, out vec3 out_albedo_lin) {
    if (tone_layer == 0xFFFFu || pc.tone_map_origin_and_inv.z <= 0.0 || pc.tone_map_origin_and_inv.w <= 0.0) {
        return false;
    }
    vec2 tuv = clamp((root_xz - pc.tone_map_origin_and_inv.xy) * pc.tone_map_origin_and_inv.zw, vec2(0.001), vec2(0.999));
    vec3 s = textureLod(u_flora_albedo_alpha_arr, vec3(tuv, float(tone_layer)), 0.0).rgb;
    vec3 lin = s * s; // FloraMaterialAtlas stores sqrt(linear) Gamma 2.0
    if (dot(lin, vec3(1.0)) < 1e-4) {
        return false;
    }
    out_albedo_lin = lin;
    return true;
}
#endif

float load_shadow_cascade_texel(int c) {
    if (c == 0) return pc.shadow_cascade_texel.x;
    if (c == 1) return pc.shadow_cascade_texel.y;
    if (c == 2) return pc.shadow_cascade_texel.z;
    return pc.shadow_cascade_texel.w;
}

mat4 load_sun_view_proj(int c) {
    if (c == 0) return pc.sun_view_proj[0];
    if (c == 1) return pc.sun_view_proj[1];
    if (c == 2) return pc.sun_view_proj[2];
    return pc.sun_view_proj[3];
}

vec4 load_shadow_atlas_rect(int c) {
    if (c == 0) return pc.shadow_atlas_rect[0];
    if (c == 1) return pc.shadow_atlas_rect[1];
    if (c == 2) return pc.shadow_atlas_rect[2];
    return pc.shadow_atlas_rect[3];
}

float sample_single_cascade_pcf_fast(
    int c, mat4 sun_vp, vec4 rect, float cascade_texel,
    vec3 world_pos, vec3 geo_n, float cr, float sr)
{
    float texel_world = max(cascade_texel, 0.008);
    vec3 sun_dir = pc.sun_dir_and_energy.xyz;
    float ndl_raw = dot(sun_dir, geo_n);
    float ndl_pos = max(0.0, ndl_raw);
    // Orthogonal receiver normal bias matching Godot Forward Mobile BIAS_FUNC, plus
    // slope-scaled toward-sun offset covering the 4-tap Vogel PCF kernel on sloped terrain.
    vec3 n_bias = geo_n * ((1.0 - ndl_pos) * texel_world * 1.35);
    n_bias -= sun_dir * dot(sun_dir, n_bias);
    float cos_sun = clamp(abs(ndl_raw), 0.22, 1.0);
    float slope_tan = min(sqrt(max(1.0 - cos_sun * cos_sun, 0.0)) / cos_sun, 2.2);
    vec3 sun_bias = sun_dir * (texel_world * (1.25 + 0.85 * slope_tan));

    // Directional sun_view_proj cascades are strictly orthographic (w === 1.0).
    vec3 ndc = (sun_vp * vec4(world_pos + n_bias + sun_bias, 1.0)).xyz;
    vec2 suv = ndc.xy * 0.5 + 0.5;
    vec2 pad = pc.shadow_atlas_inv_size.xy * 1.5;
    vec2 uv_min = rect.xy + pad;
    vec2 uv_max = rect.xy + rect.zw - pad;
    vec2 base_uv = rect.xy + suv * rect.zw;

    float ref_z = clamp(ndc.z, 0.0, 1.0) + 0.00004;
    vec2 radius_uv = pc.shadow_atlas_inv_size.xy * mix(1.65, 1.10, float(c) * 0.3333);
    vec2 rx = vec2(cr, -sr) * radius_uv;
    vec2 ry = vec2(sr,  cr) * radius_uv;

    // Issue independent atlas reads before accumulating visibility on mobile GPUs.
    vec2 uv0 = clamp(base_uv + rx *  0.353553, uv_min, uv_max);
    float depth0 = textureLod(u_dir_shadow_atlas, uv0, 0.0).r;
    vec2 uv1 = clamp(base_uv + rx * -0.453064 + ry *  0.399912, uv_min, uv_max);
    float depth1 = textureLod(u_dir_shadow_atlas, uv1, 0.0).r;
    vec2 uv2 = clamp(base_uv + rx *  0.067250 + ry * -0.787130, uv_min, uv_max);
    float depth2 = textureLod(u_dir_shadow_atlas, uv2, 0.0).r;
    vec2 uv3 = clamp(base_uv + rx *  0.579850 + ry *  0.768920, uv_min, uv_max);
    float depth3 = textureLod(u_dir_shadow_atlas, uv3, 0.0).r;

    float lit = 0.0;
    lit += (ref_z >= depth0) ? 1.0 : 0.0;
    lit += (ref_z >= depth1) ? 1.0 : 0.0;
    lit += (ref_z >= depth2) ? 1.0 : 0.0;
    lit += (ref_z >= depth3) ? 1.0 : 0.0;
    return lit * 0.25;
}

float sample_directional_csm_shadow(ivec2 px, vec3 world_pos, vec3 geo_n) {
    if (pc.prev_time_and_flags.y < 0.5) {
        return sample_long_range_terrain_shadow(world_pos);
    }
    int num_cascades = clamp(int(pc.prev_time_and_flags.z + 0.5), 1, 4);

    // Direct Cascade 0 interior fast-path (orthographic w === 1.0; avoids dynamic
    // cascade switch, cascade-1 load, and skips terrain horizon march when s0 <= 0.28).
    vec3 ndc0 = (pc.sun_view_proj[0] * vec4(world_pos, 1.0)).xyz;
    float edge0 = max(abs(ndc0.x), abs(ndc0.y));
    bool c0_z_valid = (ndc0.z >= -0.02 && ndc0.z <= 1.02);
    if (edge0 < 0.80 && c0_z_valid) {
        float ign = fract(52.9829189 * fract(dot(vec2(px) + vec2(pc.sky_ambient.w * 5.588238), vec2(0.06711056, 0.00583715)))) * 6.28318530718;
        float s0 = sample_single_cascade_pcf_fast(
            0, pc.sun_view_proj[0], pc.shadow_atlas_rect[0], pc.shadow_cascade_texel.x,
            world_pos, geo_n, cos(ign), sin(ign));
#if FLORA_HAS_TERRAIN_SHADOW
        if (s0 <= 0.28) {
            return s0;
        }
        return min(sample_long_range_terrain_shadow(world_pos), s0);
#else
        return s0;
#endif
    }

    int chosen = -1;
    float chosen_edge = 0.0;
    mat4 chosen_vp = pc.sun_view_proj[0];
    if (edge0 < 0.97 && c0_z_valid) {
        chosen = 0;
        chosen_edge = edge0;
    } else {
        for (int c = 1; c < num_cascades; c++) {
            mat4 vp = load_sun_view_proj(c);
            vec3 ndc = (vp * vec4(world_pos, 1.0)).xyz;
            float edge = max(abs(ndc.x), abs(ndc.y));
            if (edge < 0.97 && ndc.z >= -0.02 && ndc.z <= 1.02) {
                chosen = c;
                chosen_edge = edge;
                chosen_vp = vp;
                break;
            }
        }
    }
    if (chosen < 0) {
        return sample_long_range_terrain_shadow(world_pos);
    }

    float ign = fract(52.9829189 * fract(dot(vec2(px) + vec2(pc.sky_ambient.w * 5.588238), vec2(0.06711056, 0.00583715)))) * 6.28318530718;
    float cr = cos(ign);
    float sr = sin(ign);
    float s0 = sample_single_cascade_pcf_fast(
        chosen, chosen_vp, load_shadow_atlas_rect(chosen), load_shadow_cascade_texel(chosen),
        world_pos, geo_n, cr, sr);
    if (chosen_edge > 0.80) {
        float t_blend = smoothstep(0.80, 0.97, chosen_edge);
        if (chosen + 1 < num_cascades) {
            mat4 vp_next = load_sun_view_proj(chosen + 1);
            vec3 ndc_next = (vp_next * vec4(world_pos, 1.0)).xyz;
            if (max(abs(ndc_next.x), abs(ndc_next.y)) < 0.98 && ndc_next.z >= -0.02 && ndc_next.z <= 1.02) {
                float s1 = sample_single_cascade_pcf_fast(
                    chosen + 1, vp_next, load_shadow_atlas_rect(chosen + 1), load_shadow_cascade_texel(chosen + 1),
                    world_pos, geo_n, cr, sr);
                s0 = mix(s0, s1, t_blend);
            }
        } else {
            float terrain_sh = sample_long_range_terrain_shadow(world_pos);
            s0 = mix(s0, terrain_sh, t_blend);
            return min(terrain_sh, s0);
        }
    }
#if FLORA_HAS_TERRAIN_SHADOW
    if (s0 <= 0.28) {
        return s0;
    }
    return min(sample_long_range_terrain_shadow(world_pos), s0);
#else
    return s0;
#endif
}

#ifdef FLORA_CUSTOM_BUCKET
#ifndef _FLORA_CUSTOM_MODIFIES_VERTEX
#define _FLORA_CUSTOM_MODIFIES_VERTEX 0
#endif
#ifndef _FLORA_CUSTOM_HANDLES_LIGHT
#define _FLORA_CUSTOM_HANDLES_LIGHT 0
#endif
#ifndef _FLORA_CUSTOM_WRITES_SURFACE
#define _FLORA_CUSTOM_WRITES_SURFACE 0
#endif
#ifndef _FLORA_CUSTOM_USES_TANGENT
#define _FLORA_CUSTOM_USES_TANGENT 1
#endif
#ifndef _FLORA_CUSTOM_VERTEX_USES_TANGENT
#define _FLORA_CUSTOM_VERTEX_USES_TANGENT 1
#endif
#ifndef _FLORA_CUSTOM_READS_COLOR
#define _FLORA_CUSTOM_READS_COLOR 1
#endif
#ifndef _FLORA_CUSTOM_READS_UV2
#define _FLORA_CUSTOM_READS_UV2 1
#endif
#ifndef _FLORA_CUSTOM_CAN_DISCARD_RESOLVE
#define _FLORA_CUSTOM_CAN_DISCARD_RESOLVE 1
#endif
#ifndef _FLORA_CUSTOM_HAS_UNIFORM_VARYINGS
#define _FLORA_CUSTOM_HAS_UNIFORM_VARYINGS 0
#endif
#ifndef _FLORA_CUSTOM_VERTEX_TAKES_NORMAL_MAT
#define _FLORA_CUSTOM_VERTEX_TAKES_NORMAL_MAT 0
#endif
#ifndef _FLORA_CUSTOM_HAS_SPLIT_SURFACE
#define _FLORA_CUSTOM_HAS_SPLIT_SURFACE 0
#endif
#ifndef _FLORA_CUSTOM_VERTEX_CACHE_READY
#define _FLORA_CUSTOM_VERTEX_CACHE_READY 0
#endif
#ifndef _FLORA_CUSTOM_CACHE_VTX_VEC4S
#define _FLORA_CUSTOM_CACHE_VTX_VEC4S 3
#endif
#if defined(FLORA_CLUSTER_RESOLVE) && !defined(FLORA_TRANSLUCENT_PASS) && _FLORA_CUSTOM_HANDLES_LIGHT && _FLORA_CUSTOM_WRITES_SURFACE && !_FLORA_CUSTOM_CAN_DISCARD_RESOLVE
#define _FLORA_CUSTOM_SKIP_STD_MAT 1
#else
#define _FLORA_CUSTOM_SKIP_STD_MAT 0
#endif
#else
#define _FLORA_CUSTOM_SKIP_STD_MAT 0
#endif

void evaluate_flora_pixel_alpha(ivec2 px, uint vis_id, out vec3 out_hdr, out vec2 out_vel, out float out_alpha) {
    out_alpha = 1.0;
#ifdef FLORA_USE_VERTEX_CACHE
    // Stage 1.5 Pre-Evaluated Visible-Cluster Vertex Cache fast path (domain == 1u):
    // Zero per-pixel custom vertex eval, zero instance basis unpack, zero uniform-varying texture fetch!
    uint payload = (vis_id >> 7u) & 0x3FFFFFu;
    uint prim = vis_id & 0x7Fu;
    vec2 uv = (vec2(px) + 0.5) * pc.viewport_and_inv.zw;
    vec2 ndc = uv * 2.0 - 1.0;
    vec2 two_over_vp = pc.viewport_and_inv.zw * 2.0;

#if defined(FLORA_VIS_DIRECT_CACHE_SLOT) && FLORA_VIS_DIRECT_CACHE_SLOT
    uint cache_slot = payload;
#else
    uint local_work = payload - fcpc.work_base;
    uint cache_slot = u_cache_map.slots[fcpc.map_base + local_work];
#endif
    uint cbase = cache_slot * fcpc.cluster_vec4s;
    uvec4 chdr = u_cache_data.data[cbase];
    uint tri_ofs = chdr.x & 0xFFFFFFu;
    _FloraUniformVaryings custom_uvar = _flora_unpack_uvar(chdr.yzw);
    uint packed_tri = u_cluster_geom.words[tri_ofs + prim];
    uvec3 lv = uvec3(packed_tri & 0x3Fu, (packed_tri >> 8u) & 0x3Fu, (packed_tri >> 16u) & 0x3Fu);

    vec3 wpos_v[3];
    vec3 nrm_v[3];
    vec2 uv_v[3];
    _FloraVaryings custom_var_v0;
    _FloraVaryings custom_var_v1;
    _FloraVaryings custom_var_v2;
    [[unroll]] for (int k = 0; k < 3; k++) {
        uint vin = cbase + 1u + lv[k] * uint(_FLORA_CUSTOM_CACHE_VTX_VEC4S);
        uvec4 vd0 = u_cache_data.data[vin + 0u];
        uvec4 vd1 = u_cache_data.data[vin + 1u];
#if _FLORA_CUSTOM_CACHE_VTX_VEC4S >= 3
        uvec4 vd2 = u_cache_data.data[vin + 2u];
#else
        uvec4 vd2 = uvec4(0u);
#endif
        wpos_v[k] = uintBitsToFloat(vd0.xyz);
        uv_v[k] = unpackHalf2x16(vd0.w);
        nrm_v[k] = uintBitsToFloat(vd1.xyz);
        _FloraVaryings cv_var = _flora_unpack_vvar(wpos_v[k], nrm_v[k], vd1.w, vd2);
        if (k == 0) custom_var_v0 = cv_var;
        else if (k == 1) custom_var_v1 = cv_var;
        else custom_var_v2 = cv_var;
    }

    CramerBary cb = solve_clip_barycentrics(
        pc.curr_view_proj * vec4(wpos_v[0], 1.0),
        pc.curr_view_proj * vec4(wpos_v[1], 1.0),
        pc.curr_view_proj * vec4(wpos_v[2], 1.0),
        ndc, two_over_vp);

    vec3 b = cb.lambda;
    vec3 world_pos = wpos_v[0] * b.x + wpos_v[1] * b.y + wpos_v[2] * b.z;
    vec3 shading_n = normalize(nrm_v[0] * b.x + nrm_v[1] * b.y + nrm_v[2] * b.z);
    vec3 shadow_geo_n = shading_n;
    vec2 custom_c_uv = uv_v[0] * b.x + uv_v[1] * b.y + uv_v[2] * b.z;
    vec2 custom_duv_dx = (uv_v[1] - uv_v[0]) * cb.dl1.x + (uv_v[2] - uv_v[0]) * cb.dl2.x;
    vec2 custom_duv_dy = (uv_v[1] - uv_v[0]) * cb.dl1.y + (uv_v[2] - uv_v[0]) * cb.dl2.y;
    vec3 custom_world_tan = vec3(1.0, 0.0, 0.0);
    vec3 custom_world_bin = vec3(0.0, 0.0, 1.0);
#if _FLORA_CUSTOM_USES_TANGENT
    {
        vec3 dp1_t = wpos_v[1] - wpos_v[0];
        vec3 dp2_t = wpos_v[2] - wpos_v[0];
        vec2 duv1_t = uv_v[1] - uv_v[0];
        vec2 duv2_t = uv_v[2] - uv_v[0];
        float det_t = duv1_t.x * duv2_t.y - duv1_t.y * duv2_t.x;
        if (abs(det_t) > 1e-7) {
            vec3 T_raw = (dp1_t * duv2_t.y - dp2_t * duv1_t.y) / det_t;
            T_raw -= shading_n * dot(shading_n, T_raw);
            float tl = length(T_raw);
            if (tl > 1e-5) {
                custom_world_tan = T_raw / tl;
                custom_world_bin = cross(shading_n, custom_world_tan) * ((det_t < 0.0) ? -1.0 : 1.0);
            } else {
                custom_world_tan = normalize(abs(shading_n.y) < 0.99 ? cross(vec3(0.0, 1.0, 0.0), shading_n) : vec3(1.0, 0.0, 0.0));
                custom_world_bin = cross(shading_n, custom_world_tan);
            }
        } else {
            custom_world_tan = normalize(abs(shading_n.y) < 0.99 ? cross(vec3(0.0, 1.0, 0.0), shading_n) : vec3(1.0, 0.0, 0.0));
            custom_world_bin = cross(shading_n, custom_world_tan);
        }
    }
#endif
    vec3 albedo = vec3(0.0);
    float roughness = 0.5;
    vec3 trans_rgb = vec3(0.0);
    float cone_open = 1.0;
    vec3 c_emission = vec3(0.0);
    vec4 custom_pbr_extra = vec4(0.0, 0.5, 0.0, 0.5);
    _FloraSurfaceState custom_surf;
    _flora_eval_custom_surface(
        0, vec4(0.0), mat4(1.0),
        world_pos, vec3(0.0), vec3(0.0),
        custom_c_uv, custom_duv_dx, custom_duv_dy,
        vec2(0.0), vec2(0.0), vec2(0.0),
        vec4(1.0), vec4(0.0), vec4(0.0),
        custom_var_v0, custom_var_v1, custom_var_v2, custom_uvar,
        b, vec3(0.0), vec3(0.0),
        custom_world_tan, custom_world_bin,
        shading_n, albedo, roughness, trans_rgb, cone_open, c_emission,
        custom_pbr_extra, out_alpha, custom_surf);

#if defined(_FLORA_CUSTOM_UNSHADED) && _FLORA_CUSTOM_UNSHADED
    vec4 bounce_gi = vec4(0.0, 0.0, 0.0, 1.0);
    float shadow_vis = 1.0;
#else
    vec4 bounce_gi = sample_flora_bounce_gi(world_pos);
    float shadow_vis = sample_directional_csm_shadow(px, world_pos, shadow_geo_n);
#endif
    out_hdr = _flora_eval_custom_light(world_pos, shadow_vis, bounce_gi, custom_surf);
    out_vel = vec2(0.0);
#else
#ifdef FLORA_CLUSTER_RESOLVE
    const uint domain = 1u;
#else
    uint domain = (vis_id >> 29u) & 0x7u;
#endif
    uint payload = (vis_id >> 7u) & 0x3FFFFFu;
    uint prim = vis_id & 0x7Fu;

    vec2 uv = (vec2(px) + 0.5) * pc.viewport_and_inv.zw;
    vec2 ndc = uv * 2.0 - 1.0;
    vec2 two_over_vp = pc.viewport_and_inv.zw * 2.0;

    vec3 world_pos = pc.cam_pos_and_time.xyz;
    vec3 prev_world_pos = world_pos;
    vec3 shading_n = vec3(0.0, 1.0, 0.0);
    vec3 shadow_geo_n = vec3(0.0, 1.0, 0.0);
    vec3 bent_n = vec3(0.0, 1.0, 0.0);
    float cone_open = 0.75;
    vec3 albedo = vec3(0.16, 0.30, 0.10);
    float roughness = 0.55;
    vec3 trans_rgb = vec3(0.22, 0.42, 0.08);
    float velvet = 0.40;
    float thickness = 0.45;
    bool flip_backface = true;
    float wrap_amount = 0.0;
    float bounce_weight = 1.0;
    vec3 c_emission = vec3(0.0);

    bool custom_is_domain1 = false;
    int custom_inst_id = 0;
    vec4 custom_inst_custom = vec4(0.0);
    mat4 custom_model_mat = mat4(1.0);
    vec2 custom_c_uv = vec2(0.0);
    vec2 custom_duv_dx = vec2(0.0);
    vec2 custom_duv_dy = vec2(0.0);
    vec2 custom_c_uv2 = vec2(0.0);
    vec2 custom_duv2_dx = vec2(0.0);
    vec2 custom_duv2_dy = vec2(0.0);
    vec3 custom_dwpos_dx = vec3(0.0);
    vec3 custom_dwpos_dy = vec3(0.0);
    vec4 custom_c_color = vec4(1.0);
    vec4 custom_dcol_dx = vec4(0.0);
    vec4 custom_dcol_dy = vec4(0.0);
    vec3 custom_bary = vec3(1.0, 0.0, 0.0);
    vec3 custom_dbary_dx = vec3(0.0);
    vec3 custom_dbary_dy = vec3(0.0);
    vec3 custom_world_tan = vec3(1.0, 0.0, 0.0);
    vec3 custom_world_bin = vec3(0.0, 0.0, 1.0);
    vec4 custom_pbr_extra = vec4(0.0, 0.5, 0.0, 0.5);
#ifdef FLORA_CUSTOM_BUCKET
    _FloraVaryings custom_var_v0;
    _FloraVaryings custom_var_v1;
    _FloraVaryings custom_var_v2;
#if _FLORA_CUSTOM_HAS_UNIFORM_VARYINGS
    _FloraUniformVaryings custom_uvar;
#endif
#if _FLORA_CUSTOM_HAS_SPLIT_SURFACE && defined(FLORA_CLUSTER_RESOLVE)
    _FloraSurfaceState custom_surf;
    bool custom_surf_ok = false;
#endif
#endif

    if (domain == 1u) {
        // Pure-3D & Cutout Tree / Shrub / Flower Cluster (procedural + multi-surface .glb).
        VisibleWorkItemGpu item = u_vis_work.items[payload];
        ClusterHeaderGpu ch = u_clusters.clusters[item.resource_index];
        float inst_tint = float((item.species_and_flags >> 16u) & 0x3Fu) * (1.0 / 63.0);
        float rank_01 = float((item.species_and_flags >> 24u) & 0xFFu) * (1.0 / 255.0);
        float phase_01 = clamp(abs(unpackHalf2x16(item.pivot_state_offset).y) - 0.01, 0.0, 1.0);
#if !_FLORA_CUSTOM_SKIP_STD_MAT
        uint mat_slot = ch.cone_and_flags.w & 0xFFFFu;
        SpeciesMaterialGpu mat = u_species_table.records[mat_slot].material;
#endif

        uint tri_ofs = floatBitsToUint(ch.ext_and_iofs.w) & 0xFFFFFFu;
        uint packed_tri = u_cluster_geom.words[tri_ofs + prim];
        uvec3 lv = uvec3(packed_tri & 0x3Fu, (packed_tri >> 8u) & 0x3Fu, (packed_tri >> 16u) & 0x3Fu);
        bool has_ext_vtx = (ch.cone_and_flags.z & (1u << 14u)) != 0u;
        uint vtx_stride = has_ext_vtx ? 6u : 4u;
        uint vbase = floatBitsToUint(ch.min_and_vofs.w);

        uvec4 raw_inst = u_inst_anim.data[item.instance_index];
        vec3 inst_pos = uintBitsToFloat(raw_inst.xyz);
        mat3 inst_rot = unpack_flora_basis(raw_inst.w & 0xFFFFu);
        vec2 sc2 = unpack_flora_scales(raw_inst.w);
        vec3 scale3 = vec3(sc2.x, sc2.y, sc2.x);
        float scale = sc2.y;
#if !_FLORA_CUSTOM_SKIP_STD_MAT
        uint shade_mode = mat.tex_and_flags.y & 0xFFu;
#endif

        custom_is_domain1 = true;
        custom_inst_id = int(item.instance_index);
        custom_inst_custom = vec4(phase_01, inst_tint, rank_01, sc2.x);
        custom_model_mat = mat4(
            vec4(inst_rot[0] * sc2.x, 0.0),
            vec4(inst_rot[1] * sc2.y, 0.0),
            vec4(inst_rot[2] * sc2.x, 0.0),
            vec4(inst_pos, 1.0));

        vec3 wpos_v[3];
#ifndef FLORA_SKIP_VELOCITY
        vec3 prev_v[3];
#endif
        vec3 nrm_v[3];
        vec3 bent_v[3];
        vec2 uv_v[3];
        vec2 uv2_v[3];
        vec4 col_v[3];
        float cone_v[3];
        float ao_v[3];
        float wind_v[3];
        uint surf_tag = 2u;

        bool is_cutout_cl = (ch.cone_and_flags.z & ((1u << 12u) | (1u << 13u))) != 0u;
        [[unroll]] for (int k = 0; k < 3; k++) {
            uint idx_base = vbase + lv[k] * vtx_stride;
            uint w0 = u_cluster_geom.words[idx_base + 0u];
            uint w1 = u_cluster_geom.words[idx_base + 1u];
            uint w2 = u_cluster_geom.words[idx_base + 2u];
#if !(defined(FLORA_CUSTOM_BUCKET) && _FLORA_CUSTOM_HANDLES_LIGHT)
            uint w3 = u_cluster_geom.words[idx_base + 3u];
#endif

            vec3 q_pos = vec3(float(w0 & 0x3FFu), float((w0 >> 10u) & 0x3FFu), float((w0 >> 20u) & 0x3FFu)) * (1.0 / 1023.0);
            if (k == 0) {
                surf_tag = (w0 >> 30u) & 0x3u;
            }
            uv_v[k] = unpackHalf2x16(w1);
            vec3 raw_lp = ch.min_and_vofs.xyz + q_pos * ch.ext_and_iofs.xyz;
#if _FLORA_CUSTOM_SKIP_STD_MAT
            vec3 lp = raw_lp;
#else
            vec3 lp = (shade_mode == 1u && is_cutout_cl)
                ? apply_terrain_grass_tuft_shaping(raw_lp, uv_v[k], inst_pos.xz)
                : raw_lp;
#endif
            vec3 base_w = inst_pos + (inst_rot * (lp * scale3));
            vec3 ln = unpack_oct_normal16(w2 & 0xFFFFu);

            ao_v[k] = float((w2 >> 16u) & 0xFFu) * (1.0 / 255.0);
            wind_v[k] = float((w2 >> 24u) & 0xFFu) * (1.0 / 255.0);
#if defined(FLORA_CUSTOM_BUCKET) && !_FLORA_CUSTOM_READS_UV2
            uv2_v[k] = vec2(0.0);
#else
            uv2_v[k] = has_ext_vtx ? unpackHalf2x16(u_cluster_geom.words[idx_base + 5u]) : uv_v[k];
#endif
#if defined(FLORA_CUSTOM_BUCKET) && !_FLORA_CUSTOM_READS_COLOR
            col_v[k] = vec4(1.0);
#elif defined(FLORA_PREFETCH_VERTEX_COLOR)
            // Issue the color-word load before selecting the authored vertex color.
            uint color_word = u_cluster_geom.words[idx_base + (has_ext_vtx ? 4u : 2u)];
            col_v[k] = has_ext_vtx
                ? unpackUnorm4x8(color_word)
                : vec4(ao_v[k], inst_tint, wind_v[k], 1.0);
#else
            col_v[k] = has_ext_vtx
                ? unpackUnorm4x8(u_cluster_geom.words[idx_base + 4u])
                : vec4(ao_v[k], inst_tint, wind_v[k], 1.0);
#endif

#if defined(FLORA_CUSTOM_BUCKET) && _FLORA_CUSTOM_MODIFIES_VERTEX
            vec3 curr_w = base_w;
#ifndef FLORA_SKIP_VELOCITY
            vec3 prev_w = base_w;
#endif
            vec3 world_nrm_k = vec3(0.0, 1.0, 0.0);
#else
            vec3 curr_w = base_w + eval_flora_wind_sway(
                inst_pos, lp, scale, surf_tag, wind_v[k],
                item.pivot_state_offset, pc.wind_dir_speed_strength, pc.cam_pos_and_time.w);
#ifndef FLORA_SKIP_VELOCITY
            vec3 prev_w = base_w + eval_flora_wind_sway(
                inst_pos, lp, scale, surf_tag, wind_v[k],
                item.pivot_state_offset, pc.wind_dir_speed_strength, pc.prev_time_and_flags.x);
#endif
            vec3 world_nrm_k = normalize(inst_rot * vec3(ln.x * sc2.y, ln.y * sc2.x, ln.z * sc2.y));
#endif

#ifdef FLORA_CUSTOM_BUCKET
            {
#if _FLORA_CUSTOM_VERTEX_USES_TANGENT
                vec3 lt = normalize(abs(ln.y) < 0.99 ? cross(vec3(0.0, 1.0, 0.0), ln) : vec3(1.0, 0.0, 0.0));
                vec3 lb_t = cross(ln, lt);
#else
                vec3 lt = vec3(1.0, 0.0, 0.0);
                vec3 lb_t = vec3(0.0, 0.0, 1.0);
#endif
                vec3 cv_w = curr_w;
                vec3 cv_n = world_nrm_k;
                _FloraVaryings cv_var;
                _flora_eval_custom_vertex(
                    custom_inst_id, custom_inst_custom, custom_model_mat,
#if _FLORA_CUSTOM_VERTEX_TAKES_NORMAL_MAT
                    inst_rot,
#endif
                    pc.view_matrix, pc.inv_view_matrix, pc.proj_matrix,
                    pc.cam_pos_and_time.xyz, pc.viewport_and_inv.xy, pc.cam_pos_and_time.w,
                    lp, ln, lt, lb_t, uv_v[k], uv2_v[k], col_v[k], cv_w, cv_n, cv_var);
                if (k == 0) {
                    custom_var_v0 = cv_var;
                } else if (k == 1) {
                    custom_var_v1 = cv_var;
                } else {
                    custom_var_v2 = cv_var;
                }
#if _FLORA_CUSTOM_MODIFIES_VERTEX
                curr_w = cv_w;
                world_nrm_k = cv_n;
#ifndef FLORA_SKIP_VELOCITY
                vec2 p_uv = unpackHalf2x16(w1);
                vec2 p_uv2 = has_ext_vtx ? unpackHalf2x16(u_cluster_geom.words[idx_base + 5u]) : p_uv;
                vec4 p_col = col_v[k];
                vec3 pv_n;
                _FloraVaryings pv_var;
                _flora_eval_custom_vertex(
                    custom_inst_id, custom_inst_custom, custom_model_mat,
#if _FLORA_CUSTOM_VERTEX_TAKES_NORMAL_MAT
                    inst_rot,
#endif
                    pc.view_matrix, pc.inv_view_matrix, pc.proj_matrix,
                    pc.cam_pos_and_time.xyz, pc.viewport_and_inv.xy, pc.prev_time_and_flags.x,
                    lp, ln, lt, lb_t, p_uv, p_uv2, p_col, prev_w, pv_n, pv_var);
#endif
#endif
            }
#endif

            wpos_v[k] = curr_w;
#ifndef FLORA_SKIP_VELOCITY
            prev_v[k] = prev_w;
#endif
            nrm_v[k] = world_nrm_k;
#if defined(FLORA_CUSTOM_BUCKET) && _FLORA_CUSTOM_HANDLES_LIGHT
            bent_v[k] = vec3(0.0, 1.0, 0.0);
            cone_v[k] = 1.0;
#else
            vec4 bc = unpackSnorm4x8(w3);
            vec3 lb = normalize(bc.xyz);
            bent_v[k] = normalize(inst_rot * lb);
            cone_v[k] = clamp(bc.w * 0.5 + 0.5, 0.12, 0.98);
#endif
        }

        CramerBary cb = solve_clip_barycentrics(
            pc.curr_view_proj * vec4(wpos_v[0], 1.0),
            pc.curr_view_proj * vec4(wpos_v[1], 1.0),
            pc.curr_view_proj * vec4(wpos_v[2], 1.0),
            ndc, two_over_vp);

        vec3 b = cb.lambda;
        world_pos = wpos_v[0] * b.x + wpos_v[1] * b.y + wpos_v[2] * b.z;
#ifndef FLORA_SKIP_VELOCITY
        prev_world_pos = prev_v[0] * b.x + prev_v[1] * b.y + prev_v[2] * b.z;
#endif
        shading_n = normalize(nrm_v[0] * b.x + nrm_v[1] * b.y + nrm_v[2] * b.z);
#if !(defined(FLORA_CUSTOM_BUCKET) && _FLORA_CUSTOM_HANDLES_LIGHT)
        bent_n = normalize(bent_v[0] * b.x + bent_v[1] * b.y + bent_v[2] * b.z);
        cone_open = cone_v[0] * b.x + cone_v[1] * b.y + cone_v[2] * b.z;
#endif

        vec2 c_uv = uv_v[0] * b.x + uv_v[1] * b.y + uv_v[2] * b.z;
        custom_bary = b;
        custom_c_uv = c_uv;
        custom_c_uv2 = uv2_v[0] * b.x + uv2_v[1] * b.y + uv2_v[2] * b.z;
        custom_c_color = col_v[0] * b.x + col_v[1] * b.y + col_v[2] * b.z;
#if defined(FLORA_CUSTOM_BUCKET) && _FLORA_CUSTOM_USES_TANGENT
        {
            vec3 dp1_t = wpos_v[1] - wpos_v[0];
            vec3 dp2_t = wpos_v[2] - wpos_v[0];
            vec2 duv1_t = uv_v[1] - uv_v[0];
            vec2 duv2_t = uv_v[2] - uv_v[0];
            float det_t = duv1_t.x * duv2_t.y - duv1_t.y * duv2_t.x;
            if (abs(det_t) > 1e-7) {
                vec3 T_raw = (dp1_t * duv2_t.y - dp2_t * duv1_t.y) / det_t;
                T_raw -= shading_n * dot(shading_n, T_raw);
                float tl = length(T_raw);
                if (tl > 1e-5) {
                    custom_world_tan = T_raw / tl;
                    custom_world_bin = cross(shading_n, custom_world_tan) * ((det_t < 0.0) ? -1.0 : 1.0);
                } else {
                    custom_world_tan = normalize(abs(shading_n.y) < 0.99 ? cross(vec3(0.0, 1.0, 0.0), shading_n) : vec3(1.0, 0.0, 0.0));
                    custom_world_bin = cross(shading_n, custom_world_tan);
                }
            } else {
                custom_world_tan = normalize(abs(shading_n.y) < 0.99 ? cross(vec3(0.0, 1.0, 0.0), shading_n) : vec3(1.0, 0.0, 0.0));
                custom_world_bin = cross(shading_n, custom_world_tan);
            }
        }
#endif
        float vtx_ao = ao_v[0] * b.x + ao_v[1] * b.y + ao_v[2] * b.z;
        float vtx_wind = wind_v[0] * b.x + wind_v[1] * b.y + wind_v[2] * b.z;
        vec2 duv_dx = (uv_v[1] - uv_v[0]) * cb.dl1.x + (uv_v[2] - uv_v[0]) * cb.dl2.x;
        vec2 duv_dy = (uv_v[1] - uv_v[0]) * cb.dl1.y + (uv_v[2] - uv_v[0]) * cb.dl2.y;
        custom_dbary_dx = vec3(-(cb.dl1.x + cb.dl2.x), cb.dl1.x, cb.dl2.x);
        custom_dbary_dy = vec3(-(cb.dl1.y + cb.dl2.y), cb.dl1.y, cb.dl2.y);
        custom_duv_dx = duv_dx;
        custom_duv_dy = duv_dy;
        custom_duv2_dx = (uv2_v[1] - uv2_v[0]) * cb.dl1.x + (uv2_v[2] - uv2_v[0]) * cb.dl2.x;
        custom_duv2_dy = (uv2_v[1] - uv2_v[0]) * cb.dl1.y + (uv2_v[2] - uv2_v[0]) * cb.dl2.y;
        custom_dwpos_dx = (wpos_v[1] - wpos_v[0]) * cb.dl1.x + (wpos_v[2] - wpos_v[0]) * cb.dl2.x;
        custom_dwpos_dy = (wpos_v[1] - wpos_v[0]) * cb.dl1.y + (wpos_v[2] - wpos_v[0]) * cb.dl2.y;
        custom_dcol_dx = (col_v[1] - col_v[0]) * cb.dl1.x + (col_v[2] - col_v[0]) * cb.dl2.x;
        custom_dcol_dy = (col_v[1] - col_v[0]) * cb.dl1.y + (col_v[2] - col_v[0]) * cb.dl2.y;

#if _FLORA_CUSTOM_SKIP_STD_MAT
        shadow_geo_n = shading_n;
#else
        uint alb_layer = mat.tex_and_flags.x & 0xFFFFu;
        uint nrm_layer = (mat.tex_and_flags.x >> 16u) & 0xFFFFu;
        float rvt_blend = float((mat.tex_and_flags.y >> 8u) & 0xFFu) * (1.0 / 255.0);
        float power_or_under = float((mat.tex_and_flags.y >> 16u) & 0xFFu) * (1.0 / 255.0);
        bool clamp_uv = FLORA_BATCH_CLAMP_UV((ch.cone_and_flags.z & (1u << 15u)) != 0u);

        float pix_dist = length(world_pos - pc.cam_pos_and_time.xyz);
        float max_tex_dist = (surf_tag == 0u) ? 55.0 : 72.0;
        float fade_start_dist = (surf_tag == 0u) ? 38.0 : 42.0;
        float dist_fade = smoothstep(fade_start_dist, max_tex_dist, pix_dist);

        vec2 sample_uv = c_uv;
        if (clamp_uv) {
            float inv_res = 1.0 / max(float(textureSize(u_flora_albedo_alpha_arr, 0).x), 64.0);
            vec2 grad_span = max(abs(duv_dx) + abs(duv_dy), vec2(inv_res));
            vec2 margin = clamp(max(grad_span * 0.75, vec2(inv_res * 0.65)), vec2(inv_res * 0.65), vec2(0.08));
            sample_uv = clamp(sample_uv, margin, vec2(1.0) - margin);
        }

        vec3 tex_lin_rgb = vec3(1.0);
        float tex_alpha = 1.0;
        bool sampled_alb = false;
        if (FLORA_BATCH_HAS_ALBEDO(alb_layer != 0xFFFFu) && pix_dist < max_tex_dist) {
            vec4 t_alb = (pix_dist < 34.0)
                ? textureGrad(u_flora_albedo_alpha_arr, vec3(sample_uv, float(alb_layer)), duv_dx, duv_dy)
                : textureLod(u_flora_albedo_alpha_arr, vec3(sample_uv, float(alb_layer)), clamp(mix(1.5, 4.0, (pix_dist - 34.0) * (1.0 / 38.0)), 1.5, 4.0));
            tex_lin_rgb = t_alb.rgb * t_alb.rgb;
            tex_alpha = t_alb.a;
            sampled_alb = true;
        }
        if (FLORA_BATCH_HAS_ALPHA((ch.cone_and_flags.z & (1u << 16u)) != 0u)) {
            float base_a = float((mat.tex_and_flags.w >> 24u) & 0xFFu) * (1.0 / 255.0);
            out_alpha = clamp(base_a * tex_alpha, 0.0, 1.0);
        }

        // Organic 3D crown clumping & AO modulation so >42m untextured foliage
        // retains rich sub-crown depth instead of posterized flat paint!
        float crown_dapple = 0.84 + 0.32 * (0.5 + 0.5 * sin(world_pos.x * 1.35 + world_pos.y * 1.15) * cos(world_pos.z * 1.25 - world_pos.y * 0.85));
        float crown_occ_mod = clamp(mix(0.74, 1.10, clamp(vtx_ao, 0.0, 1.0)) * crown_dapple, 0.45, 1.25);

        roughness = clamp(mat.base_color_and_rough.a, 0.05, 0.98);
        if (FLORA_BATCH_HAS_NORMAL(nrm_layer != 0xFFFFu && shade_mode != 1u) && pix_dist < max_tex_dist) {
            vec4 t_nrm = textureGrad(u_flora_normal_rough_arr, vec3(sample_uv, float(nrm_layer)), duv_dx, duv_dy);
            float nrm_weight = 1.0 - dist_fade;
            roughness = mix(roughness, clamp(t_nrm.b, 0.05, 0.98), nrm_weight);
            vtx_ao *= mix(1.0, clamp(t_nrm.a, 0.15, 1.0), nrm_weight);

            vec3 dp1 = wpos_v[1] - wpos_v[0];
            vec3 dp2 = wpos_v[2] - wpos_v[0];
            vec2 duv1 = uv_v[1] - uv_v[0];
            vec2 duv2 = uv_v[2] - uv_v[0];
            float uv_det = duv1.x * duv2.y - duv1.y * duv2.x;
            if (abs(uv_det) > 1e-7) {
                float inv_uv_det = 1.0 / uv_det;
                vec3 T = (dp1 * duv2.y - dp2 * duv1.y) * inv_uv_det;
                T = T - shading_n * dot(shading_n, T);
                float t_len = length(T);
                if (t_len > 1e-5) {
                    T /= t_len;
                    vec3 B = cross(shading_n, T) * ((uv_det < 0.0) ? -1.0 : 1.0);
                    vec2 ts_xy = (t_nrm.rg * 2.0 - 1.0) * mat.tone_and_normal.a * nrm_weight;
                    float ts_z = sqrt(max(1.0 - dot(ts_xy, ts_xy), 0.02));
                    shading_n = normalize(T * ts_xy.x + B * ts_xy.y + shading_n * ts_z);
                }
            }
        }

        float tint_mul = mix(0.84, 1.16, inst_tint);
        vec3 rvt_lin = vec3(0.0);
        vec3 rvt_nrm = inst_rot[1];
        bool has_rvt_tone = (FLORA_BATCH_SAMPLE_TERRAIN(rvt_blend > )GLSL" ANGE_FLORA_STR(ANGE_FLORA_RVT_SAMPLE_MIN) R"GLSL( || shade_mode == 1u)) &&
                            sample_terrain_rvt_ground(world_pos.xz, rvt_lin, rvt_nrm);
        shadow_geo_n = shading_n;

        if (shade_mode == 1u) {
            // Engine terrain_grass fast path: live Terrain RVT ground albedo & normal first;
            // authored ground_albedo fallback only when RVT inactive.
            float h_blend = smoothstep(0.08, 0.92, clamp(1.0 - c_uv.y, 0.0, 1.0));
            vec3 auth_tone = vec3(0.0);
            bool has_auth = !has_rvt_tone && sample_authored_tone_map(inst_pos.xz, nrm_layer, auth_tone);
            vec3 g_c = has_rvt_tone ? rvt_lin : (has_auth ? auth_tone : mat.tone_and_normal.rgb);
            vec3 terrain_n = has_rvt_tone ? rvt_nrm : inst_rot[1];
            float clump_mul = mix(1.0, mix(0.95, 1.05, inst_tint), h_blend);
            albedo = g_c * mix(1.0, 1.10, h_blend) * clump_mul;
            shading_n = normalize(mix(terrain_n, shading_n, 0.56 * h_blend));
            bent_n = terrain_n;
            shadow_geo_n = terrain_n;
            cone_open = 1.0;
            vtx_ao = 1.0;
            roughness = 1.0;
            velvet = 0.0;
            trans_rgb = albedo * 0.10 * (h_blend * h_blend);
            thickness = 0.45;
            flip_backface = false;
            wrap_amount = 0.0;
            bounce_weight = 0.0;
        } else {
            // Standard PBR / procedural species.
            vec3 far_tone = (surf_tag == 0u) ? mat.tone_and_normal.rgb : (mat.tone_and_normal.rgb * crown_occ_mod);
            vec3 base_c = sampled_alb
                ? mix(tex_lin_rgb * mat.base_color_and_rough.rgb, far_tone, dist_fade)
                : ((alb_layer != 0xFFFFu)
                       ? far_tone
                       : ((FLORA_BATCH_DOMINANT_TERRAIN(rvt_blend >= )GLSL" ANGE_FLORA_STR(ANGE_FLORA_RVT_DOMINANT_MIN) R"GLSL()) ? mat.tone_and_normal.rgb : (mat.base_color_and_rough.rgb * ((surf_tag == 0u) ? 1.0 : crown_occ_mod))));
            if (FLORA_BATCH_DOMINANT_TERRAIN(rvt_blend >= )GLSL" ANGE_FLORA_STR(ANGE_FLORA_RVT_DOMINANT_MIN) R"GLSL()) {
                float h_blend = smoothstep(0.08, 0.92, clamp(1.0 - c_uv.y, 0.0, 1.0));
                vec3 g_c = has_rvt_tone ? rvt_lin : mat.tone_and_normal.rgb;
                base_c = g_c * mix(1.0, 1.10, h_blend);
                tint_mul = mix(1.0, mix(0.95, 1.05, inst_tint), h_blend);
                shadow_geo_n = has_rvt_tone ? rvt_nrm : inst_rot[1];
            } else if (has_rvt_tone) {
                base_c = mix(base_c, rvt_lin * 0.92, rvt_blend * 0.55);
            }
            if (surf_tag == 0u) {
                albedo = base_c * mix(0.92, 1.08, inst_tint);
                trans_rgb = vec3(0.0);
                velvet = 0.0;
                thickness = 4.0;
                flip_backface = false;
                wrap_amount = 0.0;
                bounce_weight = 0.15;
            } else if (surf_tag == 1u) {
                albedo = base_c * 0.58 * tint_mul;
                roughness = min(roughness + 0.18, 0.96);
                trans_rgb = mat.trans_and_velvet.rgb * 0.35;
                velvet = mat.trans_and_velvet.w * 0.5;
                thickness = 1.6;
                flip_backface = true;
                wrap_amount = 0.08;
                bounce_weight = 0.35;
            } else {
                albedo = base_c * tint_mul;
                trans_rgb = mat.trans_and_velvet.rgb;
                velvet = mat.trans_and_velvet.w;
                thickness = 0.38;
                flip_backface = (dot(trans_rgb, vec3(1.0)) > 1e-4);
                wrap_amount = flip_backface ? 0.08 : 0.0;
                bounce_weight = flip_backface ? 0.35 : 0.10;
            }
        }
        cone_open *= clamp(vtx_ao, 0.22, 1.0);
#endif
#if defined(FLORA_CUSTOM_BUCKET) && _FLORA_CUSTOM_HAS_UNIFORM_VARYINGS
        _flora_eval_custom_uniform_varyings(
            custom_inst_id, custom_inst_custom, custom_model_mat, inst_rot,
            pc.view_matrix, pc.inv_view_matrix, pc.proj_matrix,
            pc.cam_pos_and_time.xyz, pc.viewport_and_inv.xy, pc.cam_pos_and_time.w,
            custom_uvar);
#endif
#if defined(FLORA_CUSTOM_BUCKET) && _FLORA_CUSTOM_HAS_SPLIT_SURFACE && defined(FLORA_CLUSTER_RESOLVE)
        custom_surf_ok = _flora_eval_custom_surface(
            custom_inst_id, custom_inst_custom, custom_model_mat,
            world_pos, custom_dwpos_dx, custom_dwpos_dy,
            custom_c_uv, custom_duv_dx, custom_duv_dy,
            custom_c_uv2, custom_duv2_dx, custom_duv2_dy,
            custom_c_color, custom_dcol_dx, custom_dcol_dy,
            custom_var_v0, custom_var_v1, custom_var_v2, custom_uvar,
            custom_bary, custom_dbary_dx, custom_dbary_dy,
            custom_world_tan, custom_world_bin,
            shading_n, albedo, roughness, trans_rgb, cone_open, c_emission,
            custom_pbr_extra, out_alpha, custom_surf);
        if (!custom_surf_ok || out_alpha < 0.0) {
            out_hdr = vec3(0.0);
            out_vel = vec2(0.0);
            return;
        }
#endif
    } else if (domain == 2u) {
        // LOD 2 4x4x4 uvec2 SGGX Sparse Voxel Brick.
        uint work_idx = (payload >> 6u) & 0xFFFFu;
        uint local_brick = payload & 0x3Fu;
        VisibleWorkItemGpu item = u_vis_work.items[pc.rvt_meta.w + work_idx];
        uint species_id = item.species_and_flags & 0xFFFFu;
        float inst_tint = float((item.species_and_flags >> 16u) & 0x3Fu) * (1.0 / 63.0);
        SpeciesHeaderGpu sp = u_species_table.records[species_id].header;
        SpeciesMaterialGpu mat = u_species_table.records[species_id].material;
        SggxVoxelBrickGpu brk = u_bricks.bricks[(sp.shadow_and_vox.z & 0xFFFFu) + local_brick];

        uint bx = brk.sggx_and_pos.z & 0xFFu;
        uint by = (brk.sggx_and_pos.z >> 8u) & 0xFFu;
        uint bz = (brk.sggx_and_pos.z >> 16u) & 0xFFu;
        uvec3 lv = uvec3(prim & 3u, (prim >> 2u) & 3u, (prim >> 4u) & 3u);
        uint gx = bx * 4u + lv.x;
        uint gy = by * 4u + lv.y;
        uint gz = bz * 4u + lv.z;
        uint grid_xz = max((sp.shadow_and_vox.w >> 16u) & 0xFFu, 1u);
        uint grid_y = max((sp.shadow_and_vox.w >> 24u) & 0xFFu, 1u);

        vec3 norm_v = (vec3(float(gx), float(gy), float(gz)) + 0.5) / vec3(float(grid_xz * 4u), float(grid_y * 4u), float(grid_xz * 4u));
        vec3 lp = mix(sp.min_and_rad.xyz, sp.max_and_lod0_px.xyz, norm_v);

        uvec4 raw_inst = u_inst_anim.data[item.instance_index];
        vec3 inst_pos = uintBitsToFloat(raw_inst.xyz);
        mat3 inst_rot = unpack_flora_basis(raw_inst.w & 0xFFFFu);
        vec2 sc2 = unpack_flora_scales(raw_inst.w);
        world_pos = inst_pos + (inst_rot * (lp * vec3(sc2.x, sc2.y, sc2.x)));
        prev_world_pos = world_pos;

        vec4 ar = unpackUnorm4x8(brk.occ_and_mat.z);
        vec4 td = unpackUnorm4x8(brk.occ_and_mat.w);
        vec4 bc = unpackSnorm4x8(brk.sggx_and_pos.y);
        vec3 lb = normalize(bc.xyz);
        bent_n = normalize(inst_rot * lb);
        vec3 crown_c = mix(sp.min_and_rad.xyz, sp.max_and_lod0_px.xyz, vec3(0.5, 0.58, 0.5));
        vec3 radial_l = lp - crown_c;
        vec3 radial_n = (dot(radial_l, radial_l) > 1e-5) ? normalize(inst_rot * radial_l) : bent_n;
        shading_n = normalize(mix(bent_n, radial_n, 0.58));
        shadow_geo_n = shading_n;
        cone_open = clamp(bc.w * 0.5 + 0.5, 0.14, 0.96);
        uint vhash = (gx * 73856093u) ^ (gy * 19349663u) ^ (gz * 83492791u);
        float v_dapple = 0.88 + 0.24 * float(vhash & 0xFFu) * (1.0 / 255.0);
        vec3 vox_c = ar.rgb * v_dapple;
        float rvt_blend = float((mat.tex_and_flags.y >> 8u) & 0xFFu) * (1.0 / 255.0);
        vec3 rvt_lin = vec3(0.0);
        if (rvt_blend > )GLSL" ANGE_FLORA_STR(ANGE_FLORA_RVT_SAMPLE_MIN) R"GLSL( && sample_terrain_rvt_tone(world_pos.xz, rvt_lin)) {
            float lum = dot(vox_c, vec3(0.2126, 0.7152, 0.0722));
            vox_c = mix(vox_c, rvt_lin * mix(0.55, 0.96, clamp(lum * 1.8, 0.0, 1.0)), rvt_blend * 0.75);
        }
        albedo = vox_c * mix(0.86, 1.14, inst_tint);
        roughness = ar.a;
        trans_rgb = td.rgb;
        velvet = mat.trans_and_velvet.w;
        thickness = mix(0.45, 1.8, td.a);
    } else if (domain == 4u) {
        // Procedural 5/2/1-Tri Curved Single-Blade Grass.
        uint tier = (payload >> 20u) & 0x3u;
        uint blade_idx = payload & 0xFFFFFu;
        uint tier_ofs = (tier == 0u) ? 0u : ((tier == 1u) ? 32768u : 98304u);
        EmittedBladeGpu bl = u_blades.blades[tier_ofs + blade_idx];

        vec3 t_v, s_v;
        grass_tri_ts(tier, prim, t_v, s_v);
        vec3 wp0 = eval_blade_pos_resolve(bl, t_v.x, s_v.x, false);
        vec3 wp1 = eval_blade_pos_resolve(bl, t_v.y, s_v.y, false);
        vec3 wp2 = eval_blade_pos_resolve(bl, t_v.z, s_v.z, false);

#ifndef FLORA_SKIP_VELOCITY
        vec3 pp0 = eval_blade_pos_resolve(bl, t_v.x, s_v.x, true);
        vec3 pp1 = eval_blade_pos_resolve(bl, t_v.y, s_v.y, true);
        vec3 pp2 = eval_blade_pos_resolve(bl, t_v.z, s_v.z, true);
#endif


        CramerBary cb = solve_clip_barycentrics(
            pc.curr_view_proj * vec4(wp0, 1.0),
            pc.curr_view_proj * vec4(wp1, 1.0),
            pc.curr_view_proj * vec4(wp2, 1.0),
            ndc, two_over_vp);

        vec3 b = cb.lambda;
        world_pos = wp0 * b.x + wp1 * b.y + wp2 * b.z;
#ifndef FLORA_SKIP_VELOCITY
        prev_world_pos = pp0 * b.x + pp1 * b.y + pp2 * b.z;
#endif

        float blade_t = dot(t_v, b);
        float blade_s = dot(s_v, b);
        vec3 face_n = normalize(cross(wp1 - wp0, wp2 - wp0));
        // Cylindrical V-cupping across blade width gives single blades crisp specular ribs!
        uint packed_yw_gn = bl.root_and_yaw.w;
        float yaw = float(packed_yw_gn & 0xFFFFu) * (6.28318530718 / 65535.0);
        vec3 ground_n = unpack_oct_normal16(packed_yw_gn >> 16u);
        vec3 side_dir = vec3(-sin(yaw), 0.0, cos(yaw));
        vec3 blade_n = normalize(face_n + side_dir * (blade_s * 0.35) + vec3(0.0, 0.45, 0.0));

        float has_rvt = pc.grass_ground_mix.y;
        float cam_dist_blade = length(world_pos - pc.cam_pos_and_time.xyz);
        float far_merge = smoothstep(16.0, 25.5, cam_dist_blade);
        float blade_n_weight = smoothstep(0.08, 0.72, blade_t) * (1.0 - far_merge * 0.80);
        shading_n = (has_rvt > 0.5) ? normalize(mix(ground_n, blade_n, blade_n_weight)) : blade_n;
        shadow_geo_n = ground_n;
        bent_n = normalize(mix(
            ground_n,
            vec3(shading_n.x * 0.4, 0.92, shading_n.z * 0.4),
            (has_rvt > 0.5) ? smoothstep(0.05, 0.60, blade_t) : 1.0));
        cone_open = mix(0.28, 0.95, blade_t);

        vec4 root_col_e = unpackUnorm4x8(bl.shape_wind_color.w);
        vec3 ground_lin = root_col_e.rgb * root_col_e.rgb; // Gamma 2.0 decode
        vec3 species_root = pc.grass_root_and_blend.rgb;
        vec3 species_tip = pc.grass_tip_and_velvet.rgb;
        vec3 root_col = (has_rvt > 0.5)
            ? mix(species_root, ground_lin, pc.grass_root_and_blend.w)
            : ground_lin;
        vec3 tip_col = (has_rvt > 0.5)
            ? mix(species_tip, ground_lin * 1.28, pc.grass_ground_mix.x)
            : species_tip;
        // Root-to-tip botanical gradient + sub-pixel coverage energy conservation
        // + seamless 16-26m far-field fade into RVT terrain surface!
        albedo = mix(root_col, tip_col, smoothstep(0.05, 0.88, blade_t));
        albedo = mix(root_col, albedo, root_col_e.a);
        if (has_rvt > 0.5) {
            albedo = mix(albedo, ground_lin, far_merge * 0.72);
        }
        roughness = mix(0.68, 0.42, blade_t);
        trans_rgb = tip_col * 1.15;
        velvet = pc.grass_tip_and_velvet.w * blade_t * (1.0 - far_merge * 0.5 * has_rvt);
        thickness = mix(0.85, 0.22, blade_t);
    } else {
        // Domain 3: > 175m Horizon Canopy Shell.
        MacroCellGpu cell = u_cells.cells[payload];
        world_pos = 0.5 * (cell.min_and_ofs.xyz + cell.max_and_cnt.xyz);
        prev_world_pos = world_pos;
        shading_n = vec3(0.0, 1.0, 0.0);
        bent_n = vec3(0.0, 1.0, 0.0);
        cone_open = 0.72;
        vec3 shell_rvt = vec3(0.0);
        albedo = sample_terrain_rvt_tone(world_pos.xz, shell_rvt)
            ? (shell_rvt * 0.78)
            : (pc.grass_tip_and_velvet.rgb * 0.72);
        roughness = 0.68;
        trans_rgb = albedo * 0.6;
        velvet = 0.22;
        thickness = 1.4;
    }

#if defined(FLORA_CUSTOM_BUCKET) && defined(_FLORA_CUSTOM_UNSHADED) && _FLORA_CUSTOM_UNSHADED && _FLORA_CUSTOM_HAS_SPLIT_SURFACE && defined(FLORA_CLUSTER_RESOLVE)
    vec4 bounce_gi = vec4(0.0, 0.0, 0.0, 1.0);
    float shadow_vis = 1.0;
#else
    // Sample 8-entry CPU-computed Canopy Bounce GI LUT (mathematically identical to 32x8x32 3D volume).
    vec4 bounce_gi = sample_flora_bounce_gi(world_pos);

    // Native 4-cascade Directional Shadow Atlas PCF + long-range terrain heightfield shadow.
    float shadow_vis = sample_directional_csm_shadow(px, world_pos, shadow_geo_n);
#endif

    bool custom_lit_done = false;
#ifdef FLORA_CUSTOM_BUCKET
#if _FLORA_CUSTOM_HAS_SPLIT_SURFACE && defined(FLORA_CLUSTER_RESOLVE)
    out_hdr = _flora_eval_custom_light(world_pos, shadow_vis, bounce_gi, custom_surf);
    custom_lit_done = true;
#else
    if (custom_is_domain1) {
        vec3 custom_hdr = vec3(0.0);
        custom_lit_done = _flora_eval_custom_resolve(
            custom_inst_id, custom_inst_custom, custom_model_mat,
            world_pos, custom_dwpos_dx, custom_dwpos_dy,
            custom_c_uv, custom_duv_dx, custom_duv_dy,
            custom_c_uv2, custom_duv2_dx, custom_duv2_dy,
            custom_c_color, custom_dcol_dx, custom_dcol_dy,
            custom_var_v0, custom_var_v1, custom_var_v2,
#if _FLORA_CUSTOM_HAS_UNIFORM_VARYINGS
            custom_uvar,
#endif
            custom_bary, custom_dbary_dx, custom_dbary_dy,
            custom_world_tan, custom_world_bin, shadow_vis, bounce_gi,
            shading_n, albedo, roughness, trans_rgb, cone_open, c_emission,
            custom_pbr_extra, out_alpha, custom_hdr);
        if (out_alpha < 0.0) {
            out_hdr = vec3(0.0);
            out_vel = vec2(0.0);
            return;
        }
        if (custom_lit_done) {
            out_hdr = custom_hdr;
        }
    }
#endif
#endif

#if !(defined(FLORA_CUSTOM_BUCKET) && _FLORA_CUSTOM_HANDLES_LIGHT && defined(FLORA_CLUSTER_RESOLVE))
    if (!custom_lit_done) {
        out_hdr = shade_flora_surface_pbr(
            world_pos, shading_n, bent_n, cone_open,
            albedo, roughness, trans_rgb, velvet, thickness,
            flip_backface, wrap_amount, bounce_weight,
            custom_pbr_extra, c_emission,
            pc.cam_pos_and_time.xyz,
            pc.sun_dir_and_energy.xyz,
            pc.sun_color_and_base_y.rgb * pc.sun_dir_and_energy.w,
            pc.sky_ambient.rgb,
            bounce_gi,
            shadow_vis,
            pc.fog_color_and_density);
    }
#endif

    // Exact unjittered UV-space motion vector (prev_uv - curr_uv) including wind + camera!
#ifdef FLORA_SKIP_VELOCITY
    out_vel = vec2(0.0);
#else
    vec4 curr_unjit = pc.curr_unjittered_vp * vec4(world_pos, 1.0);
    vec4 prev_unjit = pc.prev_unjittered_vp * vec4(prev_world_pos, 1.0);
    if (abs(curr_unjit.w) > 1e-5 && abs(prev_unjit.w) > 1e-5) {
        vec2 curr_u = (curr_unjit.xy / curr_unjit.w) * 0.5 + 0.5;
        vec2 prev_u = (prev_unjit.xy / prev_unjit.w) * 0.5 + 0.5;
        out_vel = prev_u - curr_u;
    } else {
        out_vel = vec2(0.0);
    }
#endif
#endif
}

void evaluate_flora_pixel(ivec2 px, uint vis_id, out vec3 out_hdr, out vec2 out_vel) {
    float unused_alpha;
    evaluate_flora_pixel_alpha(px, vis_id, out_hdr, out_vel, unused_alpha);
}
)GLSL";

// Helper to assemble the uniform block shared by Subpass 2 & Compute Resolve.
// Consolidated to 8 SSBOs (bindings 1..8) so even mid-range Android Vulkan GPUs
// (maxPerStageDescriptorStorageBuffers >= 8) fuse all subpasses in Tile/GMEM!
static constexpr const char *kFloraResolveSharedBindingsGlsl = R"GLSL(
layout(std430, set = 0, binding = 1) readonly buffer VisibleWorkBuf    { VisibleWorkItemGpu items[]; } u_vis_work;
layout(std430, set = 0, binding = 2) readonly buffer ClusterHeaderBuf  { ClusterHeaderGpu clusters[]; } u_clusters;
layout(std430, set = 0, binding = 3) readonly buffer ClusterGeomBuf    { uint words[]; } u_cluster_geom;
#ifdef FLORA_PREEVAL_COMPUTE
layout(std430, set = 0, binding = 5) writeonly buffer VertCacheMapOut  { uint slots[]; } u_cache_map_out;
layout(std430, set = 0, binding = 6) readonly buffer InstanceAnimBuf   { uvec4 data[]; } u_inst_anim;
layout(std430, set = 0, binding = 7) writeonly buffer VertCacheDataOut { uvec4 data[]; } u_cache_data_out;
#elif defined(FLORA_USE_VERTEX_CACHE)
layout(std430, set = 0, binding = 4) readonly buffer SpeciesTableBuf   { SpeciesRecordGpu records[]; } u_species_table;
layout(std430, set = 0, binding = 5) readonly buffer VertCacheMapBuf   { uint slots[]; } u_cache_map;
layout(std430, set = 0, binding = 6) readonly buffer InstanceAnimBuf   { uvec4 data[]; } u_inst_anim;
layout(std430, set = 0, binding = 7) readonly buffer VertCacheDataBuf  { uvec4 data[]; } u_cache_data;
layout(std430, set = 0, binding = 8) readonly buffer MacroCellBuf      { MacroCellGpu cells[]; } u_cells;
layout(push_constant, std430) uniform FloraCachePush {
    uint work_base;
    uint map_base;
    uint cluster_vec4s;
    uint bucket_id;
} fcpc;
#else
layout(std430, set = 0, binding = 4) readonly buffer SpeciesTableBuf   { SpeciesRecordGpu records[]; } u_species_table;
layout(std430, set = 0, binding = 5) readonly buffer VoxelBrickBuf     { SggxVoxelBrickGpu bricks[]; } u_bricks;
layout(std430, set = 0, binding = 6) readonly buffer InstanceAnimBuf   { uvec4 data[]; } u_inst_anim;
layout(std430, set = 0, binding = 7) readonly buffer GrassBladeBuf     { EmittedBladeGpu blades[]; } u_blades;
layout(std430, set = 0, binding = 8) readonly buffer MacroCellBuf      { MacroCellGpu cells[]; } u_cells;
#endif

#ifndef FLORA_PREEVAL_COMPUTE
layout(set = 0, binding = 9)  uniform sampler3D u_bounce_vol;
layout(set = 0, binding = 10) uniform sampler2D u_dir_shadow_atlas;
layout(set = 0, binding = 11) uniform sampler2D u_terrain_height;
#endif

layout(std140, set = 0, binding = 12) uniform ResolveParamsUbo {
    mat4 curr_view_proj;
    mat4 curr_unjittered_vp;
    mat4 prev_unjittered_vp;
    mat4 sun_view_proj[4];
    mat4 view_matrix;
    mat4 inv_view_matrix;
    mat4 proj_matrix;
    vec4 viewport_and_inv;        // xy = size, zw = 1.0 / size
    vec4 cam_pos_and_time;        // xyz = cam_pos, w = curr_time
    vec4 prev_time_and_flags;     // x = prev_time, y = has_dir_shadow, z = active_cascades, w = lum_mult
    vec4 sun_dir_and_energy;      // xyz = toward_sun, w = energy
    vec4 sun_color_and_base_y;    // rgb = sun_color, w = bounce_base_y
    vec4 sky_ambient;             // rgb = sky_ambient_linear, w = frame_mod
    vec4 bounce_origin_and_ext;   // xy = origin_xz, z = ext_xz, w = ext_y
    vec4 fog_color_and_density;   // rgb = fog_linear, w = density
    vec4 grass_tip_and_velvet;    // rgb = grass_tip_rgb, w = grass_velvet
    vec4 shadow_atlas_rect[4];    // per-cascade: xy = offset_uv, zw = size_uv
    vec4 shadow_cascade_texel;    // x..w = world_meters_per_texel
    vec4 shadow_atlas_inv_size;   // xy = 1.0 / atlas_size, z = 0, w = 0
    vec4 wind_dir_speed_strength; // xy = wind_dir_xz, z = wind_speed, w = wind_strength_rad
    vec4 terrain_origin_and_inv;  // xy = min_xz, zw = 1.0 / size_xz
    vec4 terrain_shadow_params;   // x = h_min, y = h_range, z = 0, w = enable_terrain_shadow
    vec4 grass_root_and_blend;    // rgb = species_root_lin, w = root_ground_blend
    vec4 grass_ground_mix;        // x = tip_ground_influence, y = has_live_rvt, z = 0, w = 0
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
    uvec4 rvt_meta;               // x = ready_mask, y = active_flag, z = default_tone_layer, w = 0
    vec4 tone_map_origin_and_inv; // xy = origin_xz, zw = 1.0 / span_xz
    vec4 bounce_gi_lut[8];        // 8-entry vertical Canopy Bounce GI LUT (exact match to 32x8x32 volume)
    vec4 sun_dir_view_and_inv_ext;  // xyz = normalize(view_rot * sun_dir), w = 1.0 / bounce_ext_xz
    vec4 sun_radiance_pi_and_inv_y; // rgb = sun_color * sun_energy * PI, w = 1.0 / bounce_ext_y
    vec4 world_up_view_and_pad;   // xyz = row1(inv_view_rot) = view-space world up, w = 0
#ifndef FLORA_HAS_LOCAL_LIGHTS
#define FLORA_HAS_LOCAL_LIGHTS 1
#endif
    uvec4 local_light_counts;     // x = active_local_light_count (<=32)
    vec4 local_light_grid_rect;   // xy = origin_xz, z = inv_cell_size, w = cell_size
#if FLORA_HAS_LOCAL_LIGHTS
    uvec4 local_light_grid[64];   // 16x16 = 256 x uint32 per-cell light bitmasks
    vec4 local_lights[96];        // 32 x (pos_inv_range, scaled_dir_spot_cos, color_energy_atten)
#endif
} pc;

vec4 load_resolve_rvt_ca(int idx) {
    if (idx == 0) return pc.rvt_ca0;
    if (idx == 1) return pc.rvt_ca1;
    if (idx == 2) return pc.rvt_ca2;
    if (idx == 3) return pc.rvt_ca3;
    if (idx == 4) return pc.rvt_ca4;
    return pc.rvt_ca5;
}

vec4 load_resolve_rvt_ly(int idx) {
    if (idx == 0) return pc.rvt_ly0;
    if (idx == 1) return pc.rvt_ly1;
    if (idx == 2) return pc.rvt_ly2;
    if (idx == 3) return pc.rvt_ly3;
    if (idx == 4) return pc.rvt_ly4;
    return pc.rvt_ly5;
}

#if FLORA_HAS_LOCAL_LIGHTS
uint sample_flora_local_light_mask(vec2 world_xz) {
    if (pc.local_light_counts.x == 0u) {
        return 0u;
    }
    vec2 gc = (world_xz - pc.local_light_grid_rect.xy) * pc.local_light_grid_rect.z;
    if (gc.x < 0.0 || gc.y < 0.0 || gc.x >= 16.0 || gc.y >= 16.0) {
        return 0u;
    }
    uint cidx = uint(gc.y) * 16u + uint(gc.x);
    uvec4 row = pc.local_light_grid[cidx >> 2u];
    uint lane = cidx & 3u;
    return (lane == 0u) ? row.x : ((lane == 1u) ? row.y : ((lane == 2u) ? row.z : row.w));
}

bool eval_flora_local_light_raw(
    uint li,
    vec3 world_pos,
    out vec3 out_to_light_dir,
    out vec3 out_color_energy,
    out float out_attenuation)
{
    uint base = li * 3u;
    vec4 p_ir = pc.local_lights[base + 0u];
    vec3 rel = p_ir.xyz - world_pos;
    float dist = length(rel);
    float nd = dist * p_ir.w;
    if (nd >= 1.0) {
        out_to_light_dir = vec3(0.0, 1.0, 0.0);
        out_color_energy = vec3(0.0);
        out_attenuation = 0.0;
        return false;
    }
    vec3 l_dir = rel / max(dist, 1e-5);
    vec4 d_cos = pc.local_lights[base + 1u];
    vec4 c_att = pc.local_lights[base + 2u];
    float nd2 = nd * nd;
    float win = max(1.0 - nd2 * nd2, 0.0);
    float att = (win * win) * pow(max(dist, 0.0001), -c_att.w);
    if (d_cos.w >= -1.0) {
        float inv_spot_att = length(d_cos.xyz);
        vec3 spot_dir = d_cos.xyz / max(inv_spot_att, 1e-5);
        float cos_ang = dot(-l_dir, spot_dir);
        if (cos_ang <= d_cos.w) {
            out_to_light_dir = l_dir;
            out_color_energy = vec3(0.0);
            out_attenuation = 0.0;
            return false;
        }
        float spot_rim = max(1e-4, (1.0 - cos_ang) / max(1.0 - d_cos.w, 1e-4));
        att *= max(1.0 - pow(spot_rim, inv_spot_att), 0.0);
    }
    if (att <= 1e-5) {
        out_to_light_dir = l_dir;
        out_color_energy = vec3(0.0);
        out_attenuation = 0.0;
        return false;
    }
    out_to_light_dir = l_dir;
    out_color_energy = c_att.rgb;
    out_attenuation = att;
    return true;
}
#endif

#ifndef FLORA_USE_VERTEX_CACHE
vec3 shade_flora_surface_pbr(
    vec3 world_pos,
    vec3 n,
    vec3 bent_n,
    float cone_open,
    vec3 base_albedo,
    float roughness,
    vec3 trans_rgb,
    float velvet_strength,
    float thickness,
    bool flip_backface,
    float wrap_amount,
    float bounce_weight,
    vec4 pbr_extra,
    vec3 emission_rgb,
    vec3 cam_pos,
    vec3 sun_dir,
    vec3 sun_radiance,
    vec3 sky_ambient,
    vec4 bounce_gi,
    float shadow_vis,
    vec4 fog_color_density)
{
    vec3 v = normalize(cam_pos - world_pos);
    if (flip_backface && dot(n, v) < 0.0) {
        n = -n;
    }

    float metallic = clamp(pbr_extra.x, 0.0, 1.0);
    float spec_scale = clamp(pbr_extra.y, 0.0, 1.0);
    float rim = max(pbr_extra.z, 0.0);
    float rim_tint = clamp(pbr_extra.w, 0.0, 1.0);
    vec3 diff_albedo = base_albedo * (1.0 - metallic);
    vec3 f0_rgb = mix(vec3(0.16 * spec_scale * spec_scale), base_albedo, metallic);
    float a2 = max(roughness * roughness * roughness * roughness, 0.008);

    float ndl = dot(n, sun_dir);
    float wrap_diff = (wrap_amount > 1e-4)
        ? clamp((ndl + wrap_amount) / (1.0 + wrap_amount), 0.0, 1.0)
        : max(ndl, 0.0);

    float direct_vis = shadow_vis;
    if (cone_open < 0.995) {
        float bent_dot = dot(bent_n, sun_dir);
        float self_shadow = smoothstep(-cone_open * 0.45, max(cone_open * 0.85, 0.12), bent_dot);
        direct_vis = shadow_vis * mix(0.35, 1.0, self_shadow);
    }

    vec3 spec_rgb = vec3(0.0);
    if (roughness < 0.985 && ndl > 0.0 && (spec_scale > 1e-4 || metallic > 1e-4)) {
        vec3 h = normalize(v + sun_dir);
        float ndh = max(dot(n, h), 0.0);
        float denom_s = ndh * ndh * (a2 - 1.0) + 1.0;
        float d_ggx = a2 / max(3.14159265 * denom_s * denom_s, 1e-4);
        float f_om = 1.0 - max(dot(v, h), 0.0);
        float f_om2 = f_om * f_om;
        vec3 fresnel = f0_rgb + (vec3(1.0) - f0_rgb) * (f_om2 * f_om2 * f_om);
        spec_rgb = min(fresnel * (d_ggx * 0.20), vec3(1.8)) * ndl;
    }
    float ndv = max(dot(n, v), 0.02);
    float om_ndv = 1.0 - ndv;
    float grazing_velvet = (om_ndv * om_ndv * om_ndv) * velvet_strength;
    vec3 rim_rgb = (rim > 1e-4)
        ? (pow(max(1e-4, 1.0 - ndv), max(0.0, (1.0 - roughness) * 16.0)) * rim * mix(vec3(1.0), base_albedo, rim_tint))
        : vec3(0.0);

    bool has_trans = dot(trans_rgb, vec3(1.0)) > 1e-4;
    vec3 beer_atten = has_trans ? exp(-max(vec3(1.0) - trans_rgb, vec3(0.05)) * thickness * 1.4) : vec3(0.0);
    vec3 transmitted = vec3(0.0);
    if (has_trans) {
        float trans_wrap = clamp((-ndl + 0.5) * 0.44444445, 0.0, 1.0);
        float nh_back = clamp(dot(v, -sun_dir), 0.0, 1.0);
        float d_t = (nh_back * 0.36 - nh_back) * nh_back + 1.0;
        float scatter = 0.36 / max(3.14159265 * d_t * d_t, 1e-4);
        transmitted = sun_radiance * trans_rgb * beer_atten * (trans_wrap * scatter) * shadow_vis;
    }

    vec3 direct_lit = sun_radiance * (diff_albedo * wrap_diff + spec_rgb + diff_albedo * grazing_velvet * 0.18 + rim_rgb * max(ndl, 0.0)) * direct_vis;

#if FLORA_HAS_LOCAL_LIGHTS
    // Evaluate up to 32 active local OmniLight3D / SpotLight3D lights via 16x16 grid bitmask
    // (0 instructions when local_light_counts.x == 0; strictly <= 1 evaluation per screen pixel!).
    uint lmask = sample_flora_local_light_mask(world_pos.xz);
    while (lmask != 0u) {
        int li = findLSB(lmask);
        lmask &= (lmask - 1u);
        vec3 l_dir;
        vec3 l_col_e;
        float l_att;
        if (!eval_flora_local_light_raw(uint(li), world_pos, l_dir, l_col_e, l_att)) {
            continue;
        }
        vec3 l_rad = l_col_e * l_att;
        float l_ndl = dot(n, l_dir);
        float l_diff = (wrap_amount > 1e-4)
            ? clamp((l_ndl + wrap_amount) / (1.0 + wrap_amount), 0.0, 1.0)
            : max(l_ndl, 0.0);
        vec3 l_spec = vec3(0.0);
        if (roughness < 0.985 && l_ndl > 0.0 && (spec_scale > 1e-4 || metallic > 1e-4)) {
            vec3 lh = normalize(v + l_dir);
            float l_ndh = max(dot(n, lh), 0.0);
            float denom_l = l_ndh * l_ndh * (a2 - 1.0) + 1.0;
            float d_l = a2 / max(3.14159265 * denom_l * denom_l, 1e-4);
            float fl_om = 1.0 - max(dot(v, lh), 0.0);
            float fl_om2 = fl_om * fl_om;
            vec3 f_l = f0_rgb + (vec3(1.0) - f0_rgb) * (fl_om2 * fl_om2 * fl_om);
            l_spec = min(f_l * (d_l * 0.20), vec3(1.8)) * l_ndl;
        }
        vec3 l_trans = vec3(0.0);
        if (has_trans) {
            float tw_l = clamp((-l_ndl + 0.5) * 0.44444445, 0.0, 1.0);
            float nh_l = clamp(dot(v, -l_dir), 0.0, 1.0);
            float dt_l = (nh_l * 0.36 - nh_l) * nh_l + 1.0;
            float sc_l = 0.36 / max(3.14159265 * dt_l * dt_l, 1e-4);
            l_trans = l_rad * trans_rgb * beer_atten * (tw_l * sc_l);
        }
        direct_lit += l_rad * (diff_albedo * l_diff + l_spec + diff_albedo * grazing_velvet * 0.12 + rim_rgb * max(l_ndl, 0.0));
        transmitted += l_trans;
    }
#endif

    float hemi = 0.5 + 0.5 * n.y;
    float base_ao = (cone_open >= 0.995) ? 1.0 : clamp(cone_open * 0.80 + 0.20, 0.25, 1.0);
    float ambient_occl = base_ao * mix(1.0, bounce_gi.a, bounce_weight);
    vec3 indirect_lit = diff_albedo * (sky_ambient * mix(0.68, 1.0, hemi) * ambient_occl + bounce_gi.rgb * (0.16 * bounce_weight));
    indirect_lit += sky_ambient * grazing_velvet * ambient_occl * 0.14;

    vec3 hdr = direct_lit + transmitted + indirect_lit + emission_rgb;
#if !defined(FLORA_SKIP_INLINE_FOG) || !FLORA_SKIP_INLINE_FOG
    if (fog_color_density.w > 1e-6) {
        float dist = length(cam_pos - world_pos);
        float fog_f = 1.0 - exp(-dist * fog_color_density.w);
        hdr = mix(hdr, fog_color_density.rgb, clamp(fog_f, 0.0, 1.0));
    }
#endif
    return max(hdr, vec3(0.0));
}
#endif

#ifndef FLORA_PREEVAL_COMPUTE
layout(set = 0, binding = 13) uniform sampler2DArray u_flora_albedo_alpha_arr;
layout(set = 0, binding = 14) uniform sampler2DArray u_flora_normal_rough_arr;
#endif
layout(set = 0, binding = 15) uniform sampler2DArray u_rvt_albedo_rough;
#ifndef FLORA_PREEVAL_COMPUTE
layout(set = 0, binding = 26) uniform sampler2DArray u_rvt_normal_ao;
#endif

#ifdef FLORA_CUSTOM_BUCKET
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
)GLSL";

// Stage 1.5 Pre-Evaluation Compute Shader (#version 450):
// Evaluates custom vertex() + uniform varyings ONCE per visible cluster vertex
// (local_size_x = 64, 1 workgroup = 1 visible cluster) and packs FP32 world_pos,
// world_nrm, UV, and per-vertex/uniform varyings into vectorized 128-bit uvec4
// cache slots, eliminating 3x per-pixel custom vertex recomputation in Resolve.
static constexpr const char *kFloraPreEvalCustomVertsMainGlsl = R"GLSL(
layout(std430, set = 0, binding = 0) readonly buffer ClusterBucketsBuf {
    uvec4 draw[128];
    uint first[128];
    uint data[];
} u_buckets;

layout(std430, set = 0, binding = 8) buffer BucketScreenBoundsOut {
    uvec4 bounds[128];
} u_bucket_bounds;

layout(push_constant, std430) uniform PreEvalPush {
    uint work_base;
    uint map_base;
    uint bucket_id;
    uint cache_slot_base;
    uint cache_slot_limit;
    uint cluster_vec4s;
    uint pad0;
    uint pad1;
} epc;

shared uint s_min_x;
shared uint s_min_y;
shared uint s_max_x;
shared uint s_max_y;
shared uint s_inst_idx;
shared uint s_tri_ofs;
shared uint s_vbase;
shared uint s_vtx_stride;
shared uint s_has_ext_vtx;
shared float s_inst_tint;
shared vec3 s_ch_min;
shared vec3 s_ch_ext;
shared vec4 s_inst_custom;
shared mat3 s_inst_rot;
shared mat4 s_model_mat;

void main() {
    uint wg = gl_WorkGroupID.x;
    uint b_count = u_buckets.draw[epc.bucket_id].y;
    if (wg >= b_count) {
        return;
    }
    uint b_first = u_buckets.first[epc.bucket_id];
    uint cache_slot = epc.cache_slot_base + b_first + wg;
    if (cache_slot >= epc.cache_slot_limit) {
        if (gl_LocalInvocationID.x == 0u) {
            u_bucket_bounds.bounds[epc.bucket_id] = uvec4(65536u, 65536u, 65536u, 65536u);
        }
        return;
    }
    uint lv = gl_LocalInvocationID.x;
    uint cbase = cache_slot * epc.cluster_vec4s;
    if (lv == 0u) {
        uint local_work = u_buckets.data[b_first + wg];
        uint payload = epc.work_base + local_work;

        VisibleWorkItemGpu item = u_vis_work.items[payload];
        ClusterHeaderGpu ch = u_clusters.clusters[item.resource_index];
        uint iofs_and_cnt = floatBitsToUint(ch.ext_and_iofs.w);
        uint tri_ofs = iofs_and_cnt & 0xFFFFFFu;
        uint has_ext_vtx = ((ch.cone_and_flags.z & (1u << 14u)) != 0u) ? 1u : 0u;
        uint vtx_stride = (has_ext_vtx != 0u) ? 6u : 4u;
        uint vbase = floatBitsToUint(ch.min_and_vofs.w);

        uvec4 raw_inst = u_inst_anim.data[item.instance_index];
        vec3 inst_pos = uintBitsToFloat(raw_inst.xyz);
        mat3 inst_rot = unpack_flora_basis(raw_inst.w & 0xFFFFu);
        vec2 sc2 = unpack_flora_scales(raw_inst.w);
        mat4 custom_model_mat = mat4(
            vec4(inst_rot[0] * sc2.x, 0.0),
            vec4(inst_rot[1] * sc2.y, 0.0),
            vec4(inst_rot[2] * sc2.x, 0.0),
            vec4(inst_pos, 1.0));
        float inst_tint = float((item.species_and_flags >> 16u) & 0x3Fu) * (1.0 / 63.0);
        float rank_01 = float((item.species_and_flags >> 24u) & 0xFFu) * (1.0 / 255.0);
        float phase_01 = clamp(abs(unpackHalf2x16(item.pivot_state_offset).y) - 0.01, 0.0, 1.0);
        vec4 custom_inst_custom = vec4(phase_01, inst_tint, rank_01, sc2.x);

        s_inst_idx = item.instance_index;
        s_tri_ofs = tri_ofs;
        s_vbase = vbase;
        s_vtx_stride = vtx_stride;
        s_has_ext_vtx = has_ext_vtx;
        s_inst_tint = inst_tint;
        s_ch_min = ch.min_and_vofs.xyz;
        s_ch_ext = ch.ext_and_iofs.xyz;
        s_inst_custom = custom_inst_custom;
        s_inst_rot = inst_rot;
        s_model_mat = custom_model_mat;

        s_min_x = 0xFFFFFFFFu;
        s_min_y = 0xFFFFFFFFu;
        s_max_x = 0u;
        s_max_y = 0u;
        u_cache_map_out.slots[epc.map_base + local_work] = cache_slot;
        _FloraUniformVaryings uvar;
        _flora_eval_custom_uniform_varyings(
            int(item.instance_index), custom_inst_custom, custom_model_mat, inst_rot,
            pc.view_matrix, pc.inv_view_matrix, pc.proj_matrix,
            pc.cam_pos_and_time.xyz, pc.viewport_and_inv.xy, pc.cam_pos_and_time.w,
            uvar);
        u_cache_data_out.data[cbase] = uvec4(iofs_and_cnt, _flora_pack_uvar(uvar));
    }
    barrier();

    uint vtx_stride = s_vtx_stride;
    uint idx_base = s_vbase + lv * vtx_stride;
    if (idx_base + vtx_stride <= s_tri_ofs) {
        bool has_ext_vtx = (s_has_ext_vtx != 0u);
        uint w0 = u_cluster_geom.words[idx_base + 0u];
        uint w1 = u_cluster_geom.words[idx_base + 1u];
        uint w2 = u_cluster_geom.words[idx_base + 2u];
        vec3 q_pos = vec3(float(w0 & 0x3FFu), float((w0 >> 10u) & 0x3FFu), float((w0 >> 20u) & 0x3FFu)) * (1.0 / 1023.0);
        vec2 v_uv = unpackHalf2x16(w1);
#if _FLORA_CUSTOM_READS_UV2
        vec2 v_uv2 = has_ext_vtx ? unpackHalf2x16(u_cluster_geom.words[idx_base + 5u]) : v_uv;
#else
        vec2 v_uv2 = vec2(0.0);
#endif
        vec3 lp = s_ch_min + q_pos * s_ch_ext;
        vec3 ln = unpack_oct_normal16(w2 & 0xFFFFu);
#if _FLORA_CUSTOM_READS_COLOR
        vec4 v_col = has_ext_vtx
            ? unpackUnorm4x8(u_cluster_geom.words[idx_base + 4u])
            : vec4(float((w2 >> 16u) & 0xFFu) * (1.0 / 255.0), s_inst_tint, float((w2 >> 24u) & 0xFFu) * (1.0 / 255.0), 1.0);
#else
        vec4 v_col = vec4(1.0);
#endif
#if _FLORA_CUSTOM_VERTEX_USES_TANGENT
        vec3 lt = normalize(abs(ln.y) < 0.99 ? cross(vec3(0.0, 1.0, 0.0), ln) : vec3(1.0, 0.0, 0.0));
        vec3 lb_t = cross(ln, lt);
#else
        vec3 lt = vec3(1.0, 0.0, 0.0);
        vec3 lb_t = vec3(0.0, 0.0, 1.0);
#endif

        vec3 cv_w;
        vec3 cv_n;
        _FloraVaryings cv_var;
        _flora_eval_custom_vertex(
            int(s_inst_idx), s_inst_custom, s_model_mat, s_inst_rot,
            pc.view_matrix, pc.inv_view_matrix, pc.proj_matrix,
            pc.cam_pos_and_time.xyz, pc.viewport_and_inv.xy, pc.cam_pos_and_time.w,
            lp, ln, lt, lb_t, v_uv, v_uv2, v_col, cv_w, cv_n, cv_var);

        uint vw0;
        uvec4 vw1;
        _flora_pack_vvar(cv_var, vw0, vw1);
        uint vout = cbase + 1u + lv * uint(_FLORA_CUSTOM_CACHE_VTX_VEC4S);
        u_cache_data_out.data[vout + 0u] = uvec4(floatBitsToUint(cv_w.x), floatBitsToUint(cv_w.y), floatBitsToUint(cv_w.z), packHalf2x16(v_uv));
        u_cache_data_out.data[vout + 1u] = uvec4(floatBitsToUint(cv_n.x), floatBitsToUint(cv_n.y), floatBitsToUint(cv_n.z), vw0);
#if _FLORA_CUSTOM_CACHE_VTX_VEC4S >= 3
        u_cache_data_out.data[vout + 2u] = vw1;
#endif

        vec4 clip_b = pc.curr_view_proj * vec4(cv_w, 1.0);
        if (clip_b.w <= 1e-4) {
            atomicMin(s_min_x, 0u);
            atomicMin(s_min_y, 0u);
            atomicMax(s_max_x, 65535u);
            atomicMax(s_max_y, 65535u);
        } else {
            vec2 uv01 = clamp((clip_b.xy / clip_b.w) * 0.5 + 0.5, vec2(0.0), vec2(1.0));
            atomicMin(s_min_x, uint(floor(uv01.x * 65535.0)));
            atomicMin(s_min_y, uint(floor(uv01.y * 65535.0)));
            atomicMax(s_max_x, uint(ceil(uv01.x * 65535.0)));
            atomicMax(s_max_y, uint(ceil(uv01.y * 65535.0)));
        }
    }
    barrier();

    if (lv == 0u && s_min_x <= s_max_x && s_min_y <= s_max_y) {
        atomicMax(u_bucket_bounds.bounds[epc.bucket_id].x, 65536u - s_min_x);
        atomicMax(u_bucket_bounds.bounds[epc.bucket_id].y, 65536u - s_min_y);
        atomicMax(u_bucket_bounds.bounds[epc.bucket_id].z, s_max_x + 1u);
        atomicMax(u_bucket_bounds.bounds[epc.bucket_id].w, s_max_y + 1u);
    }
}
)GLSL";

// Desktop IMR 8x8 Tile VisID Bitmask Classifier (#version 450):
// Skips 100% of Sky / Building / Bare-Terrain 8x8 tiles (0 resolve invocations).
static constexpr const char *kFloraDesktopTileClassifyGlsl = R"GLSL(#version 450

layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

layout(set = 0, binding = 0) uniform usampler2D u_vis_tex;

layout(std430, set = 0, binding = 1) buffer IndirectCmdBuffer {
    uint words[96];
} u_cmds;

layout(std430, set = 0, binding = 2) writeonly buffer ActiveTileBuf {
    uint packed_tile_xy[]; // (tile_y << 16) | tile_x
} u_active_tiles;

layout(push_constant, std430) uniform ClassifyPush {
    ivec2 viewport_size;
    uint max_tiles;
    uint pad0;
} pc;

shared uint s_has_flora;

void main() {
    if (gl_LocalInvocationIndex == 0u) {
        s_has_flora = 0u;
    }
    barrier();

    ivec2 px = ivec2(gl_GlobalInvocationID.xy);
    if (px.x < pc.viewport_size.x && px.y < pc.viewport_size.y) {
        uint vis = texelFetch(u_vis_tex, px, 0).r;
        if (vis != 0u) {
            atomicOr(s_has_flora, 1u);
        }
    }
    barrier();

    if (gl_LocalInvocationIndex == 0u && s_has_flora != 0u) {
        uint slot = atomicAdd(u_cmds.words[36], 1u);
        if (slot < pc.max_tiles) {
            u_active_tiles.packed_tile_xy[slot] = (gl_WorkGroupID.y << 16u) | (gl_WorkGroupID.x & 0xFFFFu);
        } else {
            atomicMin(u_cmds.words[36], pc.max_tiles);
        }
    }
}
)GLSL";

} // namespace ANGE

#undef ANGE_FLORA_RVT_DOMINANT_MIN
#undef ANGE_FLORA_RVT_SAMPLE_MIN
#undef ANGE_FLORA_STR
#undef ANGE_FLORA_STR_INNER
