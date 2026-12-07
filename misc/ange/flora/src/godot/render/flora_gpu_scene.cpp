#include "godot/render/flora_gpu_scene.h"

#include "godot/render/shaders/flora_hiz_cull.glsl.h"
#include "godot/render/shaders/flora_tile_resolve.glsl.h"
#include "godot/render/shaders/flora_vis_raster.glsl.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <unordered_map>
#include <unordered_set>
#if defined(__APPLE__)
#include <malloc/malloc.h>
#endif

#include <godot_cpp/classes/camera3d.hpp>
#include "godot/builder/staged_jolt_collider.h"
#include <godot_cpp/classes/compositor.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/framebuffer_cache_rd.hpp>
#include <godot_cpp/classes/geometry_instance3d.hpp>
#include <godot_cpp/classes/object.hpp>
#include <godot_cpp/classes/omni_light3d.hpp>
#include <godot_cpp/classes/spot_light3d.hpp>
#include <godot_cpp/classes/rd_framebuffer_pass.hpp>
#include <godot_cpp/classes/rd_pipeline_color_blend_state.hpp>
#include <godot_cpp/classes/rd_pipeline_color_blend_state_attachment.hpp>
#include <godot_cpp/classes/rd_pipeline_depth_stencil_state.hpp>
#include <godot_cpp/classes/rd_pipeline_multisample_state.hpp>
#include <godot_cpp/classes/rd_pipeline_rasterization_state.hpp>
#include <godot_cpp/classes/rd_sampler_state.hpp>
#include <godot_cpp/classes/rd_shader_source.hpp>
#include <godot_cpp/classes/rd_shader_spirv.hpp>
#include <godot_cpp/classes/rd_texture_format.hpp>
#include <godot_cpp/classes/rd_texture_view.hpp>
#include <godot_cpp/classes/rd_uniform.hpp>
#include <godot_cpp/classes/render_scene_buffers_rd.hpp>
#include <godot_cpp/classes/render_scene_data.hpp>
#include <godot_cpp/classes/rendering_device.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/classes/uniform_set_cache_rd.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/classes/world_environment.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/core/object_id.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/plane.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

using namespace godot;
using RD = RenderingDevice;

namespace ANGE {

namespace {

constexpr uint32_t kFloraHizMipCount = 5u;
constexpr uint32_t kMaxGrassTiles = 8192u;
constexpr uint32_t kMaxVisibleShells = 2048u;
constexpr uint32_t kMaxShadowCascades = 4u;
constexpr uint32_t kMaxActiveScreenTiles = 65536u;
constexpr uint32_t kFloraStencilBit = 0x80u;

// Word offset after draw commands, per-bucket offsets, compacted work, and tile counts.
// The compute shader indexes the final two regions relative to Buckets.data.
uint32_t cluster_bucket_resolve_word_offset(uint32_t capacity) {
  const uint32_t tiles = (capacity + 511u) / 512u;
  return 128u * 5u + capacity + tiles * 128u;
}

uint32_t cluster_bucket_dispatch_word_offset(uint32_t capacity) {
  return cluster_bucket_resolve_word_offset(capacity) + 128u * 4u;
}

struct PreEvalVertsPush {
  uint32_t work_base;
  uint32_t map_base;
  uint32_t bucket_id;
  uint32_t cache_slot_base;
  uint32_t cache_slot_limit;
  uint32_t cluster_vec4s;
  uint32_t pad0;
  uint32_t pad1;
};
static_assert(sizeof(PreEvalVertsPush) == 32u);

struct FloraCacheResolvePush {
  uint32_t work_base;
  uint32_t map_base;
  uint32_t cluster_vec4s;
  uint32_t bucket_id;
};
static_assert(sizeof(FloraCacheResolvePush) == 16u);

// Dynamic GPU work-queue bounds (power-of-2, auto-grown from GPU raw_demand).
// Sum of Opaque + Voxel + WoodyCutout + GrassCutout hard ceilings is 3,735,552 <= 2^22
// (VisID 22-bit payload ceiling), and Voxel hard ceiling is 65,536 (16-bit Domain 2).
constexpr uint32_t kMinSurvivingCells = 4096u;
constexpr uint32_t kHardMaxSurvivingCells = 65536u;
constexpr uint32_t kMinSurvivingInstances = 65536u;
constexpr uint32_t kHardMaxSurvivingInstances = 1048576u;
constexpr uint32_t kMinOpaqueClusters = 32768u;
constexpr uint32_t kHardMaxOpaqueClusters = 524288u;
constexpr uint32_t kMinVisibleVoxels = 16384u;
constexpr uint32_t kHardMaxVisibleVoxels = 65536u;
constexpr uint32_t kMinWoodyCutouts = 65536u;
constexpr uint32_t kHardMaxWoodyCutouts = 1048576u;
constexpr uint32_t kMinGrassCutouts = 65536u;
constexpr uint32_t kHardMaxGrassCutouts = 2097152u;
constexpr uint32_t kMinTranslucentClusters = 4096u;
constexpr uint32_t kHardMaxTranslucentClusters = 262144u;
constexpr uint32_t kMinShadowsPerCascade = 8192u;
constexpr uint32_t kHardMaxShadowsPerCascade = 65536u;
constexpr uint32_t kMinCutoutShadowsPerCascade = 8192u;
constexpr uint32_t kHardMaxCutoutShadowsPerCascade = 65536u;

uint32_t next_pow2_u32(uint32_t v) {
  if (v <= 1u) {
    return 1u;
  }
  --v;
  v |= v >> 1u;
  v |= v >> 2u;
  v |= v >> 4u;
  v |= v >> 8u;
  v |= v >> 16u;
  return v + 1u;
}

uint32_t clamp_pow2_u32(uint32_t v, uint32_t lo, uint32_t hi) {
  return std::clamp(next_pow2_u32(std::max(v, lo)), lo, hi);
}

enum FloraDemandIdx : uint32_t {
  kDemandCells = 0u,
  kDemandInstances = 1u,
  kDemandOpaqueClusters = 2u,
  kDemandVoxels = 3u,
  kDemandWoodyCutouts = 4u,
  kDemandGrassCutouts = 5u,
  kDemandShadowOpaque = 6u,
  kDemandShadowCutout = 7u,
  kDemandTranslucent = 8u,
  kDemandCount = 9u,
};

struct DemandReadbackState {
  std::atomic<bool> in_flight{false};
  std::atomic<bool> has_sample{false};
  std::array<std::atomic<uint32_t>, kDemandCount> latest_demand{};
  DemandReadbackState() {
    for (auto &a : latest_demand) {
      a.store(0u, std::memory_order_relaxed);
    }
  }
};

std::mutex &demand_readback_mutex() {
  static auto &m = *new std::mutex();
  return m;
}

std::unordered_map<uint64_t, std::weak_ptr<DemandReadbackState>> &
demand_readback_slots() {
  static auto &s =
      *new std::unordered_map<uint64_t, std::weak_ptr<DemandReadbackState>>();
  return s;
}

uint64_t register_demand_readback_slot(
    const std::shared_ptr<DemandReadbackState> &st) {
  static std::atomic<uint64_t> next_id{1u};
  const uint64_t id = next_id.fetch_add(1u, std::memory_order_relaxed);
  std::lock_guard<std::mutex> lock(demand_readback_mutex());
  demand_readback_slots()[id] = st;
  return id;
}

void unregister_demand_readback_slot(uint64_t id) {
  if (id == 0u) {
    return;
  }
  std::lock_guard<std::mutex> lock(demand_readback_mutex());
  demand_readback_slots().erase(id);
}

void on_flora_demand_readback(const PackedByteArray &data, int64_t slot_id) {
  std::shared_ptr<DemandReadbackState> st;
  {
    std::lock_guard<std::mutex> lock(demand_readback_mutex());
    auto it = demand_readback_slots().find(static_cast<uint64_t>(slot_id));
    if (it != demand_readback_slots().end()) {
      st = it->second.lock();
    }
  }
  if (!st) {
    return;
  }
  if (data.size() >= static_cast<int64_t>(96u * sizeof(uint32_t))) {
    uint32_t w[96];
    std::memcpy(w, data.ptr(), 96u * sizeof(uint32_t));
    const uint32_t max_sh_op = std::max(
        {w[25], w[49], w[53], w[57], w[80u + kDemandShadowOpaque]});
    const uint32_t max_sh_cu = std::max(
        {w[45], w[61], w[65], w[69], w[80u + kDemandShadowCutout]});
    st->latest_demand[kDemandCells].store(
        std::max(w[28], w[80u + kDemandCells]), std::memory_order_relaxed);
    st->latest_demand[kDemandInstances].store(
        w[80u + kDemandInstances], std::memory_order_relaxed);
    st->latest_demand[kDemandOpaqueClusters].store(
        std::max(w[1], w[80u + kDemandOpaqueClusters]),
        std::memory_order_relaxed);
    st->latest_demand[kDemandVoxels].store(
        std::max(w[21], w[80u + kDemandVoxels]), std::memory_order_relaxed);
    st->latest_demand[kDemandWoodyCutouts].store(
        std::max(w[41], w[80u + kDemandWoodyCutouts]),
        std::memory_order_relaxed);
    st->latest_demand[kDemandGrassCutouts].store(
        std::max(w[73], w[80u + kDemandGrassCutouts]),
        std::memory_order_relaxed);
    st->latest_demand[kDemandShadowOpaque].store(
        max_sh_op, std::memory_order_relaxed);
    st->latest_demand[kDemandShadowCutout].store(
        max_sh_cu, std::memory_order_relaxed);
    st->latest_demand[kDemandTranslucent].store(
        std::max(w[77], w[80u + kDemandTranslucent]), std::memory_order_relaxed);
    st->has_sample.store(true, std::memory_order_release);
  }
  st->in_flight.store(false, std::memory_order_release);
}

uint64_t splitmix64_flora_inst(uint64_t x) {
  x += 0x9E3779B97F4A7C15ull;
  x = (x ^ (x >> 30u)) * 0xBF58476D1CE4E5B9ull;
  x = (x ^ (x >> 27u)) * 0x94D049BB133111EBull;
  return x ^ (x >> 31u);
}

void pack_world_transform_to_compact(const Transform3D &wx, uint16_t species_id,
                                     uint64_t seed, Vec3 &out_pos,
                                     FloraInstanceGpu &out_compact,
                                     float &out_scale_xz, float &out_scale_y) {
  out_pos = {wx.origin.x, wx.origin.y, wx.origin.z};
  const Vector3 col0 = wx.basis.get_column(0);
  const Vector3 col1 = wx.basis.get_column(1);
  const Vector3 col2 = wx.basis.get_column(2);
  const float sx = col0.length();
  const float sy = col1.length();
  const float sz = col2.length();
  const float sc_xz = std::clamp(0.5f * (sx + sz), 0.10f, 8.0f);
  const float y_ratio =
      (sc_xz > 1e-4f) ? std::clamp(sy / sc_xz, 0.40f, 2.50f) : 1.0f;
  out_scale_xz = sc_xz;
  out_scale_y = sc_xz * y_ratio;

  float yaw = 0.0f;
  if (sz > 1e-5f && sx > 1e-5f) {
    yaw = std::atan2(col0.z, col0.x);
  }
  float up_x = 0.0f;
  float up_z = 0.0f;
  if (sy > 1e-5f) {
    const Vector3 up = col1 / sy;
    up_x = up.x;
    up_z = up.z;
  }

  const uint64_t h1 = splitmix64_flora_inst(seed);
  const uint64_t h2 = splitmix64_flora_inst(h1);
  const uint16_t cohort_rank = static_cast<uint16_t>(h1 & 0xFFFFu);
  const float tint_01 = float((h1 >> 16u) & 0xFFFFu) * (1.0f / 65535.0f);
  const float wind_phase_01 = float(h2 & 0xFFFFu) * (1.0f / 65535.0f);

  const Vec3 bmin{out_pos.x, out_pos.y, out_pos.z};
  const Vec3 bmax{out_pos.x + 1.0f, out_pos.y + 1.0f, out_pos.z + 1.0f};
  out_compact = pack_flora_instance_sloped(
      out_pos, bmin, bmax, yaw, up_x, up_z, sc_xz, tint_01, species_id,
      wind_phase_01, cohort_rank, y_ratio);
}

struct alignas(16) PreHizModePush {
  uint32_t clear_only;
  uint32_t pad0;
  uint32_t pad1;
  uint32_t pad2;
};
static_assert(sizeof(PreHizModePush) == 16, "PreHizModePush std430 size");

struct alignas(16) HizMipPush {
  int32_t src_size[2];
  int32_t dst1_size[2];
  int32_t dst2_size[2];
  int32_t pad[2];
};
static_assert(sizeof(HizMipPush) == 32, "HizMipPush std430 size");

struct alignas(16) Stage0CullUboData {
  float curr_view_proj[16];
  float prev_inv_view_proj[16];
  float sun_view_proj[16];
  float frustum_planes[24];
  float cam_pos_and_proj_scale[4];
  float clipmap_origin_and_time[4];
  float dist_and_hiz_params[4];
  float hiz_and_prev_time[4];
  uint32_t counts_and_hiz_size[4];
  uint32_t max_limits_0[4];
  uint32_t max_limits_1[4];
  uint32_t max_limits_2[4];
  float thin_profiles[16][4];
  float cascade_view_proj[4][16];
  uint32_t cascade_meta[4];
  float sun_dir_and_cutout_dist[4];
  float cascade_axis_scales[4][4];
};
static_assert(sizeof(Stage0CullUboData) == 1024, "Stage0CullUboData std140 size");

struct alignas(16) ClusterVisPush {
  float view_proj[16];
  float wind_flutter_time[4];
  float cam_pos_world[4];
  float wind_params[4];
  uint32_t bucket_and_ofs[4];
};
static_assert(sizeof(ClusterVisPush) == 128, "ClusterVisPush size");

struct alignas(16) GrassVisPush {
  float view_proj[16];
  uint32_t blade_tier;
  uint32_t blade_offset;
  uint32_t pad1;
  uint32_t pad2;
};
static_assert(sizeof(GrassVisPush) == 80, "GrassVisPush size");

struct alignas(16) ShellVisPush {
  float view_proj[16];
};
static_assert(sizeof(ShellVisPush) == 64, "ShellVisPush size");

struct alignas(16) VoxelVisPush {
  float view_proj[16];
  float cam_pos_world[4];
  uint32_t voxel_work_offset;
  uint32_t pad0;
  uint32_t pad1;
  uint32_t pad2;
};
static_assert(sizeof(VoxelVisPush) == 96, "VoxelVisPush size");

struct alignas(16) ClassifyTilesPush {
  int32_t viewport_size[2];
  uint32_t max_tiles;
  uint32_t pad0;
};
static_assert(sizeof(ClassifyTilesPush) == 16, "ClassifyTilesPush size");

struct alignas(16) ComputeResolvePush {
  uint32_t filter_bucket_enable;
  uint32_t target_bucket;
  uint32_t pad0;
  uint32_t pad1;
};
static_assert(sizeof(ComputeResolvePush) == 16, "ComputeResolvePush size");

struct alignas(16) ResolveParamsUboData {
  float curr_view_proj[16];
  float curr_unjittered_vp[16];
  float prev_unjittered_vp[16];
  float sun_view_proj[4][16];
  float view_matrix[16];
  float inv_view_matrix[16];
  float proj_matrix[16];
  float viewport_and_inv[4];
  float cam_pos_and_time[4];
  float prev_time_and_flags[4];
  float sun_dir_and_energy[4];
  float sun_color_and_base_y[4];
  float sky_ambient[4];
  float bounce_origin_and_ext[4];
  float fog_color_and_density[4];
  float grass_tip_and_velvet[4];
  float shadow_atlas_rect[4][4];
  float shadow_cascade_texel[4];
  float shadow_atlas_inv_size[4];
  float wind_dir_speed_strength[4];
  float terrain_origin_and_inv[4];
  float terrain_shadow_params[4];
  float grass_root_and_blend[4];
  float grass_ground_mix[4];
  float rvt_ring_center_anchor[6][4];
  float rvt_ring_layout[6][4];
  uint32_t rvt_meta[4];
  float tone_map_origin_and_inv[4];
  float bounce_gi_lut[8][4];
  float sun_dir_view_and_inv_ext[4];
  float sun_radiance_pi_and_inv_y[4];
  float world_up_view_and_pad[4];
  uint32_t local_light_counts[4];
  float local_light_grid_rect[4];
  uint32_t local_light_grid[64][4];
  float local_lights[32][3][4];
};
static_assert(sizeof(ResolveParamsUboData) == 3952, "ResolveParamsUboData size");

void store_projection_col_major(const Projection &p, float out[16]) {
  for (int c = 0; c < 4; ++c) {
    for (int r = 0; r < 4; ++r) {
      out[c * 4 + r] = p[c][r];
    }
  }
}

Projection transform_to_projection(const Transform3D &t) {
  Projection m;
  for (int c = 0; c < 3; ++c) {
    m[c] = Vector4(t.basis[0][c], t.basis[1][c], t.basis[2][c], 0.0f);
  }
  m[3] = Vector4(t.origin.x, t.origin.y, t.origin.z, 1.0f);
  return m;
}

void extract_clip_frustum_planes(const float vp[16], float out_planes[24]) {
  // Gribb-Hartmann frustum extraction for Vulkan/Metal clip space:
  //   -w <= x <= w, -w <= y <= w, 0 <= z <= w.
  auto row = [&](int r, int c) -> float { return vp[c * 4 + r]; };
  const float p_raw[6][4] = {
      {row(3, 0) + row(0, 0), row(3, 1) + row(0, 1), row(3, 2) + row(0, 2),
       row(3, 3) + row(0, 3)}, // Left
      {row(3, 0) - row(0, 0), row(3, 1) - row(0, 1), row(3, 2) - row(0, 2),
       row(3, 3) - row(0, 3)}, // Right
      {row(3, 0) + row(1, 0), row(3, 1) + row(1, 1), row(3, 2) + row(1, 2),
       row(3, 3) + row(1, 3)}, // Top/Bottom
      {row(3, 0) - row(1, 0), row(3, 1) - row(1, 1), row(3, 2) - row(1, 2),
       row(3, 3) - row(1, 3)},
      {row(2, 0), row(2, 1), row(2, 2), row(2, 3)}, // Far (z >= 0 in Reversed-Z)
      {row(3, 0) - row(2, 0), row(3, 1) - row(2, 1), row(3, 2) - row(2, 2),
       row(3, 3) - row(2, 3)}, // Near (z <= w)
  };
  for (int i = 0; i < 6; ++i) {
    float len = std::sqrt(p_raw[i][0] * p_raw[i][0] + p_raw[i][1] * p_raw[i][1] +
                          p_raw[i][2] * p_raw[i][2]);
    float inv = (len > 1e-8f) ? (1.0f / len) : 1.0f;
    out_planes[i * 4 + 0] = p_raw[i][0] * inv;
    out_planes[i * 4 + 1] = p_raw[i][1] * inv;
    out_planes[i * 4 + 2] = p_raw[i][2] * inv;
    out_planes[i * 4 + 3] = p_raw[i][3] * inv;
  }
}

template <typename T> PackedByteArray struct_to_pba(const T &pod) {
  PackedByteArray pba;
  pba.resize(static_cast<int64_t>(sizeof(T)));
  std::memcpy(pba.ptrw(), &pod, sizeof(T));
  return pba;
}

PackedByteArray bytes_to_pba(const void *data, size_t nbytes) {
  PackedByteArray pba;
  pba.resize(static_cast<int64_t>(nbytes));
  std::memcpy(pba.ptrw(), data, nbytes);
  return pba;
}

template <typename T>
RID create_or_replace_ssbo(RD *rd, RID &slot, const std::vector<T> &vec,
                           BitField<RD::StorageBufferUsage> usage = 0) {
  if (slot.is_valid()) {
    rd->free_rid(slot);
    slot = RID();
  }
  const size_t raw_bytes = vec.size() * sizeof(T);
  const size_t alloc_bytes = std::max<size_t>((raw_bytes + 15u) & ~size_t(15u), 64u);
  PackedByteArray pba;
  pba.resize(static_cast<int64_t>(alloc_bytes));
  std::memset(pba.ptrw(), 0, alloc_bytes);
  if (raw_bytes > 0u) {
    std::memcpy(pba.ptrw(), vec.data(), raw_bytes);
  }
  slot = rd->storage_buffer_create(static_cast<uint32_t>(alloc_bytes), pba, usage);
  return slot;
}

template <typename T>
void append_to_gpu_ssbo(RD *rd, RID &slot, uint32_t &elem_count,
                        const std::vector<T> &tail_elems) {
  if (tail_elems.empty() && slot.is_valid()) {
    return;
  }
  const uint32_t old_bytes = elem_count * static_cast<uint32_t>(sizeof(T));
  const uint32_t add_bytes =
      static_cast<uint32_t>(tail_elems.size() * sizeof(T));
  const uint32_t total_raw = old_bytes + add_bytes;
  const uint32_t alloc_bytes = std::max<uint32_t>((total_raw + 15u) & ~15u, 64u);

  if (!slot.is_valid() || old_bytes == 0u) {
    if (slot.is_valid()) {
      rd->free_rid(slot);
    }
    PackedByteArray pba;
    pba.resize(static_cast<int64_t>(alloc_bytes));
    std::memset(pba.ptrw(), 0, alloc_bytes);
    if (add_bytes > 0u) {
      std::memcpy(pba.ptrw(), tail_elems.data(), add_bytes);
    }
    slot = rd->storage_buffer_create(alloc_bytes, pba);
  } else {
    RID next_buf = rd->storage_buffer_create(alloc_bytes);
    rd->buffer_copy(slot, next_buf, 0u, 0u, old_bytes);
    if (add_bytes > 0u) {
      PackedByteArray tail_pba;
      tail_pba.resize(static_cast<int64_t>(add_bytes));
      std::memcpy(tail_pba.ptrw(), tail_elems.data(), add_bytes);
      rd->buffer_update(next_buf, old_bytes, add_bytes, tail_pba);
    }
    rd->free_rid(slot);
    slot = next_buf;
  }
  elem_count += static_cast<uint32_t>(tail_elems.size());
}

Vec3 unpack_field_instance_pos(const FloraInstanceGpu &inst, const Vec3 &bmin,
                               const Vec3 &bmax) {
  const float nx = flora_unorm16_to_float(inst.pos_x);
  const float ny = flora_unorm16_to_float(inst.pos_y);
  const float nz = flora_unorm16_to_float(inst.pos_z);
  return {bmin.x + (bmax.x - bmin.x) * nx, bmin.y + (bmax.y - bmin.y) * ny,
          bmin.z + (bmax.z - bmin.z) * nz};
}

bool ray_aabb_slab(const Vec3 &origin, const Vec3 &dir, const Vec3 &bmin,
                   const Vec3 &bmax, float max_t, float &out_t,
                   Vec3 &out_normal) {
  const float o_arr[3] = {origin.x, origin.y, origin.z};
  const float d_arr[3] = {dir.x, dir.y, dir.z};
  const float min_arr[3] = {bmin.x, bmin.y, bmin.z};
  const float max_arr[3] = {bmax.x, bmax.y, bmax.z};
  if (max_arr[0] <= min_arr[0] && max_arr[1] <= min_arr[1] &&
      max_arr[2] <= min_arr[2]) {
    return false;
  }

  constexpr float kSlop = 1e-4f;
  float tmin = -1e30f;
  float tmax = max_t;
  int enter_axis = 0;
  float enter_sign = -1.0f;
  int exit_axis = 0;
  float exit_sign = 1.0f;

  for (int axis = 0; axis < 3; ++axis) {
    const float o = o_arr[axis];
    const float d = d_arr[axis];
    const float min_v = min_arr[axis] - kSlop;
    const float max_v = max_arr[axis] + kSlop;
    if (std::abs(d) < 1e-8f) {
      if (o < min_v || o > max_v) {
        return false;
      }
      continue;
    }
    const float inv_d = 1.0f / d;
    float t1 = (min_v - o) * inv_d;
    float t2 = (max_v - o) * inv_d;
    float s1 = -1.0f;
    float s2 = 1.0f;
    if (t1 > t2) {
      std::swap(t1, t2);
      std::swap(s1, s2);
    }
    if (t1 > tmin) {
      tmin = t1;
      enter_axis = axis;
      enter_sign = s1;
    }
    if (t2 < tmax) {
      tmax = t2;
      exit_axis = axis;
      exit_sign = s2;
    }
    if (tmin > tmax) {
      return false;
    }
  }

  const bool inside = (tmin < 0.0f);
  const float hit_t = inside ? tmax : tmin;
  if (hit_t < 0.0f || hit_t > max_t) {
    return false;
  }
  out_t = hit_t;
  const int n_axis = inside ? exit_axis : enter_axis;
  const float n_sign = inside ? -exit_sign : enter_sign;
  float n[3] = {0.0f, 0.0f, 0.0f};
  n[n_axis] = n_sign;
  if (n[0] * dir.x + n[1] * dir.y + n[2] * dir.z > 0.0f) {
    n[n_axis] = -n[n_axis];
  }
  out_normal = {n[0], n[1], n[2]};
  return true;
}

RID compile_compute_glsl(RD *rd, const String &src, const char *tag) {
  Ref<RDShaderSource> s;
  s.instantiate();
  s->set_language(RD::SHADER_LANGUAGE_GLSL);
  s->set_stage_source(RD::SHADER_STAGE_COMPUTE, src);
  Ref<RDShaderSPIRV> spirv = rd->shader_compile_spirv_from_source(s);
  if (spirv.is_null()) {
    UtilityFunctions::printerr("[FloraGpuScene] null SPIR-V for ", tag);
    return RID();
  }
  String err = spirv->get_stage_compile_error(RD::SHADER_STAGE_COMPUTE);
  if (!err.is_empty()) {
    UtilityFunctions::printerr("[FloraGpuScene] compute compile error (", tag,
                               "): ", err);
    return RID();
  }
  return rd->shader_create_from_spirv(spirv, tag);
}

RID compile_raster_glsl(RD *rd, const String &vs_src, const String &fs_src,
                        const char *tag) {
  Ref<RDShaderSource> s;
  s.instantiate();
  s->set_language(RD::SHADER_LANGUAGE_GLSL);
  s->set_stage_source(RD::SHADER_STAGE_VERTEX, vs_src);
  s->set_stage_source(RD::SHADER_STAGE_FRAGMENT, fs_src);
  Ref<RDShaderSPIRV> spirv = rd->shader_compile_spirv_from_source(s);
  if (spirv.is_null()) {
    UtilityFunctions::printerr("[FloraGpuScene] null raster SPIR-V for ", tag);
    return RID();
  }
  String verr = spirv->get_stage_compile_error(RD::SHADER_STAGE_VERTEX);
  String ferr = spirv->get_stage_compile_error(RD::SHADER_STAGE_FRAGMENT);
  if (!verr.is_empty() || !ferr.is_empty()) {
    UtilityFunctions::printerr("[FloraGpuScene] raster compile error (", tag,
                               "): VS=", verr, " FS=", ferr);
    return RID();
  }
  return rd->shader_create_from_spirv(spirv, tag);
}

String build_vis_vert_source(bool cutout,
                             const char *custom_vis_glsl = nullptr,
                             bool shadow_pass = false) {
  String src = "#version 450\n";
  if (shadow_pass) {
    src += "#define FLORA_SHADOW_PASS 1\n";
  }
  if (custom_vis_glsl) {
    src += "#define FLORA_CUSTOM_VERTEX 1\n";
  }
  src += String(cutout ? kFloraCutoutVisVertBodyGlsl
                       : kFloraClusterVisVertBodyGlsl);
  if (custom_vis_glsl) {
    src += String::utf8(custom_vis_glsl);
    src += "\n";
  }
  src += String(cutout ? kFloraCutoutVisVertMainGlsl
                       : kFloraClusterVisVertMainGlsl);
  return src;
}

String build_custom_cutout_vis_vert_source(const char *custom_vis_cutout_vs) {
  String src = "#version 450\n"
               "#define FLORA_CUSTOM_VERTEX 1\n"
               "#define FLORA_CUSTOM_VIS_CUTOUT 1\n";
  src += String(kFloraCutoutVisVertBodyGlsl);
  src += String::utf8(custom_vis_cutout_vs);
  src += "\n";
  src += String(kFloraCustomCutoutVisVertMainGlsl);
  return src;
}

String build_custom_cutout_vis_frag_source(const char *custom_vis_cutout_fs) {
  String src = "#version 450\n";
  src += String(kFloraCustomCutoutVisFragHeaderGlsl);
  src += String::utf8(custom_vis_cutout_fs);
  src += "\n";
  return src;
}

String build_custom_cutout_vis_vc_vert_source(const char *custom_vis_cutout_fs) {
  String src = "#version 450\n";
  // Extract the _FLORA_VIS_CUTOUT_* liveness defines emitted at the top of custom_vis_cutout_fs
  // so VS and FS share exact compact layout(location = ...) interface slots.
  const char *p = custom_vis_cutout_fs;
  while (p && *p) {
    const char *eol = std::strchr(p, '\n');
    const size_t len = eol ? static_cast<size_t>(eol - p) : std::strlen(p);
    if (len >= 26 && std::strncmp(p, "#define _FLORA_VIS_CUTOUT_", 26) == 0) {
      src += String::utf8(p, static_cast<int>(len));
      src += "\n";
    } else if (len >= 12 && std::strncmp(p, "layout(", 7) == 0) {
      break;
    }
    p = eol ? (eol + 1) : nullptr;
  }
  src += String(kFloraCustomCutoutVisVcVertGlsl);
  return src;
}

String build_translucent_vert_source(const char *custom_vis_glsl = nullptr) {
  String src = "#version 450\n";
  if (custom_vis_glsl) {
    src += "#define FLORA_CUSTOM_VERTEX 1\n";
  }
  src += String(kFloraTranslucentVertBodyGlsl);
  if (custom_vis_glsl) {
    src += String::utf8(custom_vis_glsl);
    src += "\n";
  }
  src += String(kFloraTranslucentVertMainGlsl);
  return src;
}

String build_translucent_frag_source(const char *custom_eval_glsl = nullptr) {
  String src = "#version 450\n";
  if (custom_eval_glsl) {
    src += "#define FLORA_CUSTOM_BUCKET 1\n";
  }
  src += String(kFloraResolveCommonHeaderGlsl);
  src += String(kFloraResolveSharedBindingsGlsl);
  src += "layout(location = 0) flat in uint v_vis_id;\n"
         "layout(location = 0) out vec4 out_color;\n";
  if (custom_eval_glsl) {
    src += String::utf8(custom_eval_glsl);
    src += "\n";
  }
  src += String(kFloraResolveCoreBodyGlsl);
  src += "void main() {\n"
         "    if (v_vis_id == 0u) {\n"
         "        discard;\n"
         "    }\n"
         "    vec3 hdr;\n"
         "    vec2 vel;\n"
         "    float alpha;\n"
         "    evaluate_flora_pixel_alpha(ivec2(gl_FragCoord.xy), v_vis_id, hdr, vel, alpha);\n"
         "    if (alpha <= 1e-4) {\n"
         "        discard;\n"
         "    }\n"
         "    out_color = vec4(hdr / max(pc.prev_time_and_flags.w, 1e-3), clamp(alpha, 0.0, 1.0));\n"
         "}\n";
  return src;
}

enum FloraResolveFeature : uint8_t {
  FloraHasAlbedoLayer = 2u,
  FloraHasNormalLayer = 4u,
  FloraClampUV = 8u,
  FloraHasAlpha = 16u,
  FloraSamplesTerrain = 32u,
  FloraDominantTerrain = 64u,
};

struct FloraResolveBatchFeatures {
  // Nonempty geometry is appended for the lifetime of a Flora runtime. A
  // homogeneous batch can become mixed but cannot become homogeneous again.
  uint8_t seen_enabled = 0;
  uint8_t seen_disabled = 0;
  static constexpr uint8_t all = FloraHasAlbedoLayer | FloraHasNormalLayer | FloraClampUV | FloraHasAlpha | FloraSamplesTerrain | FloraDominantTerrain;

  void observe(uint8_t enabled) {
    seen_enabled |= enabled;
    seen_disabled |= uint8_t(all & ~enabled);
  }

  uint8_t uniform_key() const {
    return (seen_enabled ^ seen_disabled) == all ? uint8_t(seen_enabled + 1u) : 0u;
  }
};

String build_immutable_uniform_defines(const FloraCustomBucketDesc *desc) {
  if (!desc) {
    return String();
  }
  auto fmt_f32 = [](float v) -> String {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.9g", double(v));
    bool has_dot_or_exp = false;
    for (const char *p = buf; *p; ++p) {
      if (*p == '.' || *p == 'e' || *p == 'E') {
        has_dot_or_exp = true;
        break;
      }
    }
    String s(buf);
    if (!has_dot_or_exp) {
      s += ".0";
    }
    return s;
  };
  String out;
  for (const FloraAstUniformSlot &slot : desc->scalar_vec_uniforms) {
    if (slot.array_size != 0 || slot.vec4_offset < 0 ||
        slot.vec4_offset >= kMaxCustomFloraUniformVec4s) {
      continue;
    }
    const float *row = desc->uniform_data[slot.vec4_offset];
    const uint32_t c0 = slot.component_offset & 3u;
    const uint32_t v2c = (slot.component_offset >= 2u) ? 2u : 0u;
    String val;
    switch (slot.kind) {
      case FloraAstUniformKind::Float:
        if (!std::isfinite(row[c0])) continue;
        val = fmt_f32(row[c0]);
        break;
      case FloraAstUniformKind::Bool:
        if (!std::isfinite(row[c0])) continue;
        val = (row[c0] > 0.5f) ? "true" : "false";
        break;
      case FloraAstUniformKind::Int:
        if (!std::isfinite(row[c0])) continue;
        val = String("int(") + String::num_int64(static_cast<int64_t>(std::llround(row[c0]))) + ")";
        break;
      case FloraAstUniformKind::UInt:
        if (!std::isfinite(row[c0])) continue;
        val = String::num_uint64(static_cast<uint64_t>(std::max<double>(std::round(row[c0]), 0.0))) + "u";
        break;
      case FloraAstUniformKind::Vec2:
        if (!std::isfinite(row[v2c]) || !std::isfinite(row[v2c + 1u])) continue;
        val = "vec2(" + fmt_f32(row[v2c]) + ", " + fmt_f32(row[v2c + 1u]) + ")";
        break;
      case FloraAstUniformKind::Vec3:
        if (!std::isfinite(row[0]) || !std::isfinite(row[1]) || !std::isfinite(row[2])) continue;
        val = "vec3(" + fmt_f32(row[0]) + ", " + fmt_f32(row[1]) + ", " + fmt_f32(row[2]) + ")";
        break;
      case FloraAstUniformKind::Vec4:
        if (!std::isfinite(row[0]) || !std::isfinite(row[1]) || !std::isfinite(row[2]) || !std::isfinite(row[3])) continue;
        val = "vec4(" + fmt_f32(row[0]) + ", " + fmt_f32(row[1]) + ", " + fmt_f32(row[2]) + ", " + fmt_f32(row[3]) + ")";
        break;
      default:
        continue;
    }
    out += "#define _u_" + String::utf8(slot.name.c_str()) + "() (" + val + ")\n";
  }
  return out;
}

String build_subpass_resolve_frag_source(
    bool defer_fog, bool has_velocity,
    const char *custom_eval_glsl = nullptr, bool is_msaa = false,
    int32_t msaa_target_bucket = -1, bool mark_coverage = false, bool prefetch_color = false,
    uint8_t feature_key = 0u, bool use_vertex_cache = false,
    bool can_discard_resolve = true,
    const FloraCustomBucketDesc *specialize_desc = nullptr,
    bool has_local_lights = false,
    bool direct_cache_slot = false,
    bool has_terrain_shadow = true,
    bool skip_inline_fog = false) {
  String src = "#version 450\n";
  src += has_local_lights ? "#define FLORA_HAS_LOCAL_LIGHTS 1\n"
                          : "#define FLORA_HAS_LOCAL_LIGHTS 0\n";
  src += has_terrain_shadow ? "#define FLORA_HAS_TERRAIN_SHADOW 1\n"
                            : "#define FLORA_HAS_TERRAIN_SHADOW 0\n";
  src += skip_inline_fog ? "#define FLORA_SKIP_INLINE_FOG 1\n"
                         : "#define FLORA_SKIP_INLINE_FOG 0\n";
  if (!is_msaa) {
    src += "layout(early_fragment_tests) in;\n";
  }
  if (!has_velocity) {
    src += "#define FLORA_SKIP_VELOCITY 1\n";
  }
  if (custom_eval_glsl && !is_msaa) {
    // Single-sample stencil selects only clusters belonging to this material.
    src += "#define FLORA_CLUSTER_RESOLVE 1\n";
  }
  if (custom_eval_glsl) {
    src += "#define FLORA_CUSTOM_BUCKET 1\n";
  }
  if (use_vertex_cache && custom_eval_glsl && !is_msaa && !has_velocity) {
    src += "#define FLORA_USE_VERTEX_CACHE 1\n";
    if (direct_cache_slot) {
      src += "#define FLORA_VIS_DIRECT_CACHE_SLOT 1\n";
    }
  }
  if (is_msaa) {
    src += "layout(input_attachment_index = 0, set = 0, binding = 0) "
           "uniform usubpassInputMS u_vis_input;\n";
  } else {
    src += "layout(input_attachment_index = 0, set = 0, binding = 0) "
           "uniform usubpassInput u_vis_input;\n";
  }
  if (prefetch_color) {
    src += "#define FLORA_PREFETCH_VERTEX_COLOR 1\n";
  }
  if (feature_key != 0u) {
    const uint8_t enabled = feature_key - 1u;
    const auto define_feature = [&](const char *name, FloraResolveFeature bit) {
      src += "#define ";
      src += name;
      src += (enabled & bit) != 0u ? "(original) true\n" : "(original) false\n";
    };
    define_feature("FLORA_BATCH_HAS_ALBEDO", FloraHasAlbedoLayer);
    define_feature("FLORA_BATCH_HAS_NORMAL", FloraHasNormalLayer);
    define_feature("FLORA_BATCH_CLAMP_UV", FloraClampUV);
    define_feature("FLORA_BATCH_HAS_ALPHA", FloraHasAlpha);
    define_feature("FLORA_BATCH_SAMPLE_TERRAIN", FloraSamplesTerrain);
    define_feature("FLORA_BATCH_DOMINANT_TERRAIN", FloraDominantTerrain);
  }
  src += String(kFloraResolveCommonHeaderGlsl);
  src += String(kFloraResolveSharedBindingsGlsl);
  src += "layout(location = 0) out vec4 out_color;\n";
  if (defer_fog) {
    src += "layout(location = 1) out float out_fog_eligibility;\n";
    if (has_velocity) {
      src += "layout(location = 2) out vec4 out_velocity;\n";
    }
  } else if (has_velocity) {
    src += "layout(location = 1) out vec4 out_velocity;\n";
  }
  if (mark_coverage) {
    src += "layout(location = " + String::num_int64(1 + int(defer_fog) + int(has_velocity)) + ") out vec4 out_material_flags;\n";
  }
  if (custom_eval_glsl) {
    if (specialize_desc && !is_msaa) {
      src += build_immutable_uniform_defines(specialize_desc);
    }
    src += String::utf8(custom_eval_glsl);
    src += "\n";
  }
  src += String(kFloraResolveCoreBodyGlsl);
  src += "void main() {\n";
  if (is_msaa) {
    src += "    uint vis_id = subpassLoad(u_vis_input, gl_SampleID).r;\n";
  } else {
    src += "    uint vis_id = subpassLoad(u_vis_input).r;\n";
  }
  const bool stencil_guarantees_vis = (custom_eval_glsl != nullptr && !is_msaa);
  if (!stencil_guarantees_vis) {
    src += "    if (vis_id == 0u) {\n"
           "        discard;\n"
           "    }\n";
  }
  if (is_msaa && msaa_target_bucket >= 0) {
    src += "    {\n"
           "        uint dom = (vis_id >> 29u) & 0x7u;\n"
           "        uint bucket = 0u;\n"
           "        if (dom == 1u) {\n"
           "            uint pay = (vis_id >> 7u) & 0x3FFFFFu;\n"
           "            VisibleWorkItemGpu wi = u_vis_work.items[pay];\n"
           "            bucket = (u_clusters.clusters[wi.resource_index].cone_and_flags.w >> 16u) & 0x7Fu;\n"
           "        }\n"
           "        if (bucket != " +
           String::num_int64(msaa_target_bucket) +
           "u) {\n"
           "            discard;\n"
           "        }\n"
           "    }\n";
  }
  src += "    vec3 hdr;\n"
         "    vec2 vel;\n"
         "    float alpha;\n"
         "    evaluate_flora_pixel_alpha(ivec2(gl_FragCoord.xy), vis_id, hdr, vel, alpha);\n";
  if (is_msaa || custom_eval_glsl == nullptr || can_discard_resolve) {
    src += "    if (alpha < 0.0) {\n"
           "        discard;\n"
           "    }\n";
  }
  src += "    out_color = vec4(hdr / max(pc.prev_time_and_flags.w, 1e-3), 1.0);\n";
  if (mark_coverage) {
    src += "    out_material_flags = vec4(0.0);\n";
  }
  if (defer_fog) {
    src += "    out_fog_eligibility = 1.0;\n";
  }
  if (has_velocity) {
    src += "    out_velocity = vec4(vel, 0.0, 0.0);\n";
  }
  src += "}\n";
  return src;
}

String build_custom_preeval_compute_source(const char *custom_eval_glsl) {
  String src = "#version 450\n"
               "#define FLORA_HAS_LOCAL_LIGHTS 0\n"
               "#define FLORA_NO_IMPLICIT_LOD 1\n"
               "#define FLORA_PREEVAL_COMPUTE 1\n"
               "#define FLORA_CLUSTER_RESOLVE 1\n"
               "#define FLORA_CUSTOM_BUCKET 1\n"
               "layout(local_size_x = 64, local_size_y = 1, local_size_z = 1) in;\n";
  src += String(kFloraResolveCommonHeaderGlsl);
  src += String(kFloraResolveSharedBindingsGlsl);
  src += String::utf8(custom_eval_glsl);
  src += "\n";
  src += String(kFloraPreEvalCustomVertsMainGlsl);
  return src;
}

String build_desktop_compute_resolve_source(
    bool has_velocity, const char *custom_eval_glsl = nullptr) {
  String src = "#version 450\n"
               "#define FLORA_NO_IMPLICIT_LOD 1\n";
  if (custom_eval_glsl) {
    src += "#define FLORA_CUSTOM_BUCKET 1\n";
  }
  src += "layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;\n"
         "layout(set = 0, binding = 0) uniform usampler2D u_vis_tex;\n";
  src += String(kFloraResolveCommonHeaderGlsl);
  src += String(kFloraResolveSharedBindingsGlsl);
  src += "layout(std430, set = 0, binding = 16) readonly buffer ActiveTileBuf {\n"
         "    uint packed_tile_xy[];\n"
         "} u_active_tiles;\n"
         "layout(set = 0, binding = 17) uniform writeonly image2D u_color_img;\n";
  if (has_velocity) {
    src += "layout(rg16f, set = 0, binding = 18) uniform writeonly image2D u_vel_img;\n";
  }
  src += "layout(push_constant, std430) uniform ComputeResolvePush {\n"
         "    uint filter_bucket_enable;\n"
         "    uint target_bucket;\n"
         "    uint pad0;\n"
         "    uint pad1;\n"
         "} r_pc;\n";
  if (custom_eval_glsl) {
    src += String::utf8(custom_eval_glsl);
    src += "\n";
  }
  src += String(kFloraResolveCoreBodyGlsl);
  src += "void main() {\n"
         "    uint packed_xy = u_active_tiles.packed_tile_xy[gl_WorkGroupID.x];\n"
         "    ivec2 tile_origin = ivec2(int(packed_xy & 0xFFFFu), int((packed_xy >> 16u) & 0xFFFFu)) * 8;\n"
         "    ivec2 px = tile_origin + ivec2(gl_LocalInvocationID.xy);\n"
         "    if (px.x >= int(pc.viewport_and_inv.x) || px.y >= int(pc.viewport_and_inv.y)) {\n"
         "        return;\n"
         "    }\n"
         "    uint vis_id = texelFetch(u_vis_tex, px, 0).r;\n"
         "    if (vis_id == 0u) {\n"
         "        return;\n"
         "    }\n"
         "    if (r_pc.filter_bucket_enable != 0u) {\n"
         "        uint dom = (vis_id >> 29u) & 0x7u;\n"
         "        uint bucket = 0u;\n"
         "        if (dom == 1u) {\n"
         "            uint pay = (vis_id >> 7u) & 0x3FFFFFu;\n"
         "            VisibleWorkItemGpu wi = u_vis_work.items[pay];\n"
         "            bucket = (u_clusters.clusters[wi.resource_index].cone_and_flags.w >> 16u) & 0x7Fu;\n"
         "        }\n"
         "        if (bucket != r_pc.target_bucket) {\n"
         "            return;\n"
         "        }\n"
         "    }\n"
         "    vec3 hdr;\n"
         "    vec2 vel;\n"
         "    float alpha;\n"
         "    evaluate_flora_pixel_alpha(px, vis_id, hdr, vel, alpha);\n"
         "    if (alpha < 0.0) {\n"
         "        return;\n"
         "    }\n"
         "    imageStore(u_color_img, px, vec4(hdr / max(pc.prev_time_and_flags.w, 1e-3), 1.0));\n";
  if (has_velocity) {
    src += "    imageStore(u_vel_img, px, vec4(vel, 0.0, 0.0));\n";
  }
  src += "}\n";
  return src;
}

Ref<RDUniform> make_uniform(RD::UniformType type, int binding, const RID &id0,
                            const RID &id1 = RID()) {
  Ref<RDUniform> u;
  u.instantiate();
  u->set_uniform_type(type);
  u->set_binding(binding);
  u->add_id(id0);
  if (id1.is_valid()) {
    u->add_id(id1);
  }
  return u;
}

struct PipelineCacheKey {
  int64_t fb_format = 0;
  int32_t subpass = 0;
  uint32_t variant = 0u;
  bool operator==(const PipelineCacheKey &o) const {
    return fb_format == o.fb_format && subpass == o.subpass &&
           variant == o.variant;
  }
};

struct PipelineCacheKeyHash {
  size_t operator()(const PipelineCacheKey &k) const noexcept {
    size_t h = std::hash<int64_t>{}(k.fb_format);
    h ^= std::hash<int32_t>{}(k.subpass) + 0x9e3779b9u + (h << 6) + (h >> 2);
    h ^= std::hash<uint32_t>{}(k.variant) + 0x9e3779b9u + (h << 6) + (h >> 2);
    return h;
  }
};

} // namespace

struct FloraGpuScene::Runtime {
  RD *rd = nullptr;
  FloraWindGi wind_gi;
  FloraGrassCompute grass;
  FloraMaterialAtlas atlas;

  RID sampler_nearest_clamp;
  RID sampler_nearest_repeat;
  RID sampler_linear_clamp;
  RID fallback_depth_r32f;
  RID fallback_white_2d;
  RID fallback_black_2d;
  RID fallback_transparent_2d;
  RID fallback_normal_2d;

  // Compute shaders & pipelines.
  RID sh_pre_hiz;
  RID pipe_pre_hiz;
  RID sh_hiz_mip;
  RID pipe_hiz_mip;
  RID sh_reset_indirect;
  RID pipe_reset_indirect;
  RID sh_macro_cull;
  RID pipe_macro_cull;
  RID sh_inst_cull;
  RID pipe_inst_cull;
  RID sh_cluster_buckets;
  RID pipe_cluster_buckets;
  RID opaque_buckets;
  uint32_t opaque_bucket_capacity = 0;
  std::array<uint32_t, 128> bucket_vertex_counts{};
  std::array<bool, 128> bucket_has_compact_vertices{};
  std::array<FloraResolveBatchFeatures, 128> bucket_resolve_features{};
  RID bucket_vertex_count_buf;
  uint32_t shadow_cutout_vertices = 0;
  uint32_t shadow_opaque_vertices = 0;
  RID cached_atlas_tex_rid;
  float cached_atlas_min_margin = 0.65f / 256.0f;
  RID cutout_buckets;
  uint32_t cutout_bucket_capacity = 0;
  RID sh_tile_classify;
  RID pipe_tile_classify;
  RID sh_tile_compute_resolve[2]; // [0] no vel, [1] with vel
  RID pipe_tile_compute_resolve[2];

  // Raster shaders (Shadow, Subpass 1a/1b/1c, Subpass 2 variants [0..3]).
  RID sh_shadow_cluster;
  RID sh_shadow_cutout;
  RID sh_vis_cluster;
  RID sh_vis_cluster_vc;
  RID sh_vis_cutout;
  RID sh_vis_grass;
  RID sh_vis_shell;
  RID sh_vis_voxel;
  RID sh_subpass_resolve[16]; // bit0=defer_fog, bit1=has_velocity, bit2=mark_coverage, bit3=has_local_lights
  RID sh_subpass_resolve_msaa; // Lazy-compiled only when an MSAA viewport renders Flora.
  RID sh_translucent_std;      // Lazy-compiled only when StandardFlora translucent clusters exist.
  bool has_active_local_lights = false;
  bool has_terrain_shadow = true;
  bool has_inline_fog = false;
  bool vis_direct_cache_slot = false;
  float cpu_bounce_lut[2][8][4] = {};
  uint32_t cpu_bounce_write = 0u;
  uint32_t cpu_bounce_slice = 0u;
  bool has_any_translucent_clusters = false;
  bool has_std_translucent_mix = false;
  bool has_std_translucent_add = false;

  struct CustomBucketGpu {
    FloraCustomBucketDesc desc;
    // Keep only the binding descriptors. Resolve the live texture views and
    // fallbacks at each use so replacements under an existing RS RID are seen.
    mutable std::array<RID, kMaxCustomFloraTextures * 2 + 1> binding_ids{};
    mutable TypedArray<Ref<RDUniform>> material_bindings;
    // The base set identifies all shared resolve resources, including the viewport input.
    struct ResolveSetEntry {
      RID base_set;
      RID shader;
      RID vc_map_buf;
      RID vc_data_buf;
      RID uniform_set;
    };
    mutable std::array<ResolveSetEntry, 2> resolve_sets{};
    mutable size_t next_resolve_set = 0;
    struct KeyedSetEntry {
      RID shader;
      RID key0;
      RID key1;
      RID key2;
      RID key3;
      RID uniform_set;
    };
    mutable std::array<KeyedSetEntry, 2> preeval_sets{};
    mutable size_t next_preeval_set = 0;
    mutable std::array<KeyedSetEntry, 2> vis_sets{};
    mutable size_t next_vis_set = 0;

    RID mat_ubo;
    RID sh_vis_cluster;
    RID sh_vis_cutout;
    RID sh_vis_cutout_vc;
    RID sh_subpass[32];         // bits 0..3 = variant/prefetch, bit 4 = has_local_lights
    // Only the four marked output variants can use registered material features.
    // The other bit selects the extended vertex color load; bit 3 selects has_local_lights.
    std::array<RID, 16> sh_batch_resolve{};
    uint16_t batch_shader_attempts = 0u;
    RID sh_subpass_vc[64]; // Stage 1.5 VC resolve (bit0=defer_fog, bit1=mark_coverage, bit2=has_local_lights, bit3=direct_cache_slot, bit4=has_terrain_shadow, bit5=skip_inline_fog)
    RID sh_preeval;       // Stage 1.5 per-cluster vertex pre-evaluation compute shader
    RID pipe_preeval;
    bool vertex_cache_ready = false;
    bool can_discard_resolve = true;
    uint32_t cache_vtx_vec4s = 3u;
    RID sh_subpass_msaa;
    RID sh_translucent;
    RID sh_compute[2];
    RID pipe_compute[2];
    bool valid = false;
  };
  std::vector<CustomBucketGpu> custom_buckets;

  // Stage 1.5 Pre-Evaluated Visible-Cluster Vertex Cache runtime buffers.
  RID vert_cache_map_buf;
  RID vert_cache_data_buf;
  RID bucket_screen_bounds_buf; // 128 x uvec4 conservative screen-space resolve AABBs
  uint32_t vert_cache_map_cap = 0u;
  uint32_t vert_cache_op_cap = 2048u;
  uint32_t vert_cache_cu_cap = 4096u;
  uint32_t vert_cache_max_vtx_vec4s = 2u;
  uint32_t vert_cache_cluster_vec4s = 129u;
  uint32_t vert_cache_data_slots_alloc = 0u;
  uint32_t vert_cache_data_vec4s_alloc = 0u;
  bool vert_cache_active = false;
  bool vert_cache_dispatched = false;

  std::unordered_map<int64_t, RID> shadow_pipelines;
  std::unordered_map<int64_t, RID> shadow_cutout_pipelines;
  std::unordered_map<PipelineCacheKey, RID, PipelineCacheKeyHash> vis_pipelines;
  std::unordered_map<PipelineCacheKey, RID, PipelineCacheKeyHash>
      resolve_pipelines;
  std::unordered_map<PipelineCacheKey, RID, PipelineCacheKeyHash>
      translucent_pipelines;

  // Cached keyed uniform-set slots & reusable scratch buffers to eliminate per-frame
  // TypedArray<Ref<RDUniform>> + PackedByteArray heap churn across Stage 0, Shadows, and Vis.
  struct StaticSetCache {
    RID k0;
    RID k1;
    RID k2;
    RID k3;
    RID uniform_set;
  };
  StaticSetCache bucket_set_cutout{};
  StaticSetCache bucket_set_opaque{};
  StaticSetCache shadow_opaque_set{};
  StaticSetCache shadow_cutout_set{};
  StaticSetCache vis_cluster_set{};
  StaticSetCache vis_cluster_vc_set{};
  StaticSetCache hiz_pre_set{};
  StaticSetCache rst_indirect_set{};
  StaticSetCache hiz_mip_sets[2]{};
  StaticSetCache macro_cull_set{};
  StaticSetCache vis_grass_set{};
  StaticSetCache vis_shell_set{};
  StaticSetCache vis_voxel_set{};
  StaticSetCache vis_cutout_set{};
  template <size_t N>
  struct KeyedSetCacheN {
    RID shader;
    std::array<RID, N> keys{};
    RID uniform_set;
  };
  KeyedSetCacheN<10> inst_cull_set{};
  KeyedSetCacheN<18> resolve_base_set{};
  PackedByteArray scratch_pc_16;
  PackedByteArray scratch_pc_32;
  PackedByteArray scratch_pc_64;
  PackedByteArray scratch_pc_80;
  PackedByteArray scratch_pc_96;
  PackedByteArray scratch_pc_128;
  PackedByteArray scratch_cull_ubo;
  PackedByteArray scratch_resolve_ubo;

  template <size_t N, typename BuildFn>
  RID get_cached_keyed_set_n(KeyedSetCacheN<N> &slot, RID shader,
                             const std::array<RID, N> &keys,
                             BuildFn &&build_fn) {
    if (slot.shader == shader && slot.keys == keys &&
        slot.uniform_set.is_valid() &&
        rd->uniform_set_is_valid(slot.uniform_set)) {
      return slot.uniform_set;
    }
    TypedArray<Ref<RDUniform>> bindings;
    build_fn(bindings);
    RID set = UniformSetCacheRD::get_cache(shader, 0, bindings);
    slot.shader = shader;
    slot.keys = keys;
    slot.uniform_set = set;
    return set;
  }

  template <typename T>
  const PackedByteArray &fill_pba_scratch(PackedByteArray &dst, const T &v) {
    return fill_bytes_scratch(dst, &v, sizeof(T));
  }

  const PackedByteArray &fill_bytes_scratch(PackedByteArray &dst,
                                            const void *src, size_t n) {
    if (static_cast<size_t>(dst.size()) != n) {
      dst.resize(static_cast<int64_t>(n));
    }
    if (n > 0) {
      std::memcpy(dst.ptrw(), src, n);
    }
    return dst;
  }

  template <typename BuildFn>
  RID get_cached_static_set(StaticSetCache &slot, RID shader, RID k0, RID k1,
                            RID k2, RID k3, BuildFn &&build_fn) {
    if (slot.k0 == k0 && slot.k1 == k1 && slot.k2 == k2 && slot.k3 == k3 &&
        slot.uniform_set.is_valid() &&
        rd->uniform_set_is_valid(slot.uniform_set)) {
      return slot.uniform_set;
    }
    TypedArray<Ref<RDUniform>> bindings;
    build_fn(bindings);
    RID set = UniformSetCacheRD::get_cache(shader, 0, bindings);
    slot = {k0, k1, k2, k3, set};
    return set;
  }

  // Persistent GPU buffers (consolidated so Fragment Resolve uses <= 8 SSBOs).
  RID shadow_receiver_mask_buf; // 128 x uint32
  RID indirect_cmd_buf;         // 128 x uint32 (DISPATCH_INDIRECT + raw_demand[8])
  RID surviving_cells_buf;
  RID surviving_grass_tiles_buf;
  RID visible_shells_buf;
  RID visible_work_buf;         // [opaque | voxels | woody_cutouts | grass_cutouts]
  RID visible_shadows_buf;
  RID instance_anim_buf;        // [0..cap_surviving_instances)
  RID active_screen_tiles_buf;
  RID cull_params_ubo;
  RID resolve_params_ubo;

  // Dynamic power-of-2 GPU capacities & scene-aware baselines.
  uint32_t cap_surviving_cells = kMinSurvivingCells;
  uint32_t cap_surviving_instances = kMinSurvivingInstances;
  uint32_t cap_opaque_clusters = kMinOpaqueClusters;
  uint32_t cap_voxels = kMinVisibleVoxels;
  uint32_t cap_woody_cutouts = kMinWoodyCutouts;
  uint32_t cap_grass_cutouts = kMinGrassCutouts;
  uint32_t cap_translucent_clusters = kMinTranslucentClusters;
  uint32_t cap_shadows_op_per_casc = kMinShadowsPerCascade;
  uint32_t cap_shadows_cu_per_casc = kMinCutoutShadowsPerCascade;

  uint32_t base_surviving_cells = kMinSurvivingCells;
  uint32_t base_surviving_instances = kMinSurvivingInstances;
  uint32_t base_opaque_clusters = kMinOpaqueClusters;
  uint32_t base_voxels = kMinVisibleVoxels;
  uint32_t base_woody_cutouts = kMinWoodyCutouts;
  uint32_t base_grass_cutouts = kMinGrassCutouts;
  uint32_t base_translucent_clusters = kMinTranslucentClusters;
  uint32_t base_shadows_op_per_casc = kMinShadowsPerCascade;
  uint32_t base_shadows_cu_per_casc = kMinCutoutShadowsPerCascade;

  std::array<uint32_t, kDemandCount> low_demand_frames{};
  std::atomic<uint32_t> queue_resize_count{0u};
  std::shared_ptr<DemandReadbackState> readback_state =
      std::make_shared<DemandReadbackState>();
  uint64_t readback_slot_id = 0u;

  // Packed static/semi-static scene SSBOs.
  RID macro_cell_buf;
  RID instance_buf;
  RID species_table_buf;        // interleaved FloraSpeciesRecordGpu (128B)
  RID cluster_header_buf;
  RID cluster_geom_buf;         // interleaved vertex u32x3 + packed_tri u32
  RID voxel_lookup_buf;
  RID voxel_brick_buf;
  bool gpu_instances_dirty = true;

  uint32_t gpu_species_count = 0u;
  uint32_t gpu_cluster_count = 0u;
  uint32_t gpu_geom_word_count = 0u;
  uint32_t gpu_voxel_lookup_u32_count = 0u;
  uint32_t gpu_voxel_brick_count = 0u;
  uint32_t gpu_cell_count = 0u;
  uint32_t gpu_instance_count = 0u;

  // Transient CPU staging arrays (cleared & shrunk immediately after SSBO upload!).
  std::vector<FloraMacroCellGpu> packed_cells;
  std::vector<FloraInstanceGpu> packed_instances;

  // Per-viewport 1/4 Pre-Hi-Z pyramid + scatter scratch SSBO.
  RID hiz_tex;
  RID hiz_mips[kFloraHizMipCount];
  RID hiz_scratch_buf;
  Vector2i hiz_base_size{0, 0};

  // Frame temporal state.
  std::vector<uint64_t> bound_rb_ids;
  Projection prev_view_proj;
  Projection curr_view_proj;
  Projection curr_unjittered_vp;
  Projection prev_unjittered_vp;
  Projection latest_sun_vp;
  Projection cascade_vp[4];
  Rect2i cascade_rect_px[4];
  float cascade_texel_world[4]{0.05f, 0.15f, 0.45f, 1.2f};
  uint32_t pending_shadow_cascade_mask = 0u;
  uint32_t last_shadow_cascade_mask = 0u;
  uint64_t current_rb_id = 0u;
  ResolveParamsUboData latest_resolve_ubo{};
  bool has_latest_resolve_ubo = false;
  RID active_dir_shadow_tex;
  float curr_wind_params[4]{0.8f, 0.6f, 0.0f, 0.0f};
  float curr_frame_mod = 0.0f;
  Vector3 curr_cam_pos{0.0f, 0.0f, 0.0f};
  Vector3 prev_cam_pos{0.0f, 0.0f, 0.0f};
  Vector3 prev_cam_fwd{0.0f, 0.0f, -1.0f};
  bool has_history_vp = false;
  bool has_sun_vp = false;
  float last_time_sec = 0.0f;
  float prev_time_sec = 0.0f;
  bool initialized = false;
  bool failed = false;

  void sync_shadow_cascades_to_resolve_ubo(RenderSceneBuffersRD *rb,
                                           uint32_t c_mask,
                                           ResolveParamsUboData &ubo) {
    const RID dir_sh = rb ? rb->get_directional_shadow_texture() : RID();
    int active_cascades = 0;
    if (dir_sh.is_valid() && rd && rd->texture_is_valid(dir_sh) &&
        c_mask != 0u) {
      Ref<RDTextureFormat> sfmt = rd->texture_get_format(dir_sh);
      const float atlas_w =
          float(sfmt.is_valid() ? std::max<uint32_t>(sfmt->get_width(), 1u)
                                : 2048u);
      const float atlas_h =
          float(sfmt.is_valid() ? std::max<uint32_t>(sfmt->get_height(), 1u)
                                : 2048u);
      const float inv_aw = 1.0f / atlas_w;
      const float inv_ah = 1.0f / atlas_h;
      ubo.shadow_atlas_inv_size[0] = inv_aw;
      ubo.shadow_atlas_inv_size[1] = inv_ah;
      for (int c = 0; c < 4; ++c) {
        if ((c_mask & (1u << uint32_t(c))) == 0u) {
          continue;
        }
        const int slot = active_cascades++;
        store_projection_col_major(cascade_vp[c], ubo.sun_view_proj[slot]);
        const Rect2i &r = cascade_rect_px[c];
        ubo.shadow_atlas_rect[slot][0] = float(r.position.x) * inv_aw;
        ubo.shadow_atlas_rect[slot][1] = float(r.position.y) * inv_ah;
        ubo.shadow_atlas_rect[slot][2] = float(std::max(r.size.x, 1)) * inv_aw;
        ubo.shadow_atlas_rect[slot][3] = float(std::max(r.size.y, 1)) * inv_ah;
        ubo.shadow_cascade_texel[slot] = cascade_texel_world[c];
      }
      if (active_cascades > 0) {
        for (int s = active_cascades; s < 4; ++s) {
          std::memcpy(ubo.sun_view_proj[s],
                      ubo.sun_view_proj[active_cascades - 1],
                      sizeof(ubo.sun_view_proj[0]));
          std::memcpy(ubo.shadow_atlas_rect[s],
                      ubo.shadow_atlas_rect[active_cascades - 1],
                      sizeof(ubo.shadow_atlas_rect[0]));
          ubo.shadow_cascade_texel[s] =
              ubo.shadow_cascade_texel[active_cascades - 1];
        }
        active_dir_shadow_tex = dir_sh;
      } else {
        active_dir_shadow_tex = fallback_depth_r32f;
      }
    } else {
      active_dir_shadow_tex = fallback_depth_r32f;
    }
    if (active_cascades == 0) {
      for (int s = 0; s < 4; ++s) {
        store_projection_col_major(latest_sun_vp, ubo.sun_view_proj[s]);
        ubo.shadow_atlas_rect[s][0] = 0.0f;
        ubo.shadow_atlas_rect[s][1] = 0.0f;
        ubo.shadow_atlas_rect[s][2] = 1.0f;
        ubo.shadow_atlas_rect[s][3] = 1.0f;
        ubo.shadow_cascade_texel[s] = 0.05f;
      }
      ubo.shadow_atlas_inv_size[0] = 1.0f / 2048.0f;
      ubo.shadow_atlas_inv_size[1] = 1.0f / 2048.0f;
    }
    ubo.prev_time_and_flags[1] = (active_cascades > 0) ? 1.0f : 0.0f;
    ubo.prev_time_and_flags[2] = float(std::max(active_cascades, 1));
  }

  bool ensure_initialized(RD *device) {
    if (initialized) {
      return true;
    }
    if (failed || !device) {
      return false;
    }
    rd = device;

    if (!wind_gi.ensure_initialized(rd)) {
      failed = true;
      return false;
    }
    if (!grass.ensure_initialized(rd, wind_gi.linear_clamp_sampler())) {
      failed = true;
      return false;
    }
    if (!atlas.ensure_initialized(rd)) {
      failed = true;
      return false;
    }

    Ref<RDSamplerState> ns;
    ns.instantiate();
    ns->set_min_filter(RD::SAMPLER_FILTER_NEAREST);
    ns->set_mag_filter(RD::SAMPLER_FILTER_NEAREST);
    ns->set_mip_filter(RD::SAMPLER_FILTER_NEAREST);
    ns->set_repeat_u(RD::SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE);
    ns->set_repeat_v(RD::SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE);
    sampler_nearest_clamp = rd->sampler_create(ns);

    Ref<RDSamplerState> nr;
    nr.instantiate();
    nr->set_min_filter(RD::SAMPLER_FILTER_NEAREST);
    nr->set_mag_filter(RD::SAMPLER_FILTER_NEAREST);
    nr->set_mip_filter(RD::SAMPLER_FILTER_NEAREST);
    nr->set_repeat_u(RD::SAMPLER_REPEAT_MODE_REPEAT);
    nr->set_repeat_v(RD::SAMPLER_REPEAT_MODE_REPEAT);
    sampler_nearest_repeat = rd->sampler_create(nr);

    Ref<RDSamplerState> lc;
    lc.instantiate();
    lc->set_min_filter(RD::SAMPLER_FILTER_LINEAR);
    lc->set_mag_filter(RD::SAMPLER_FILTER_LINEAR);
    lc->set_mip_filter(RD::SAMPLER_FILTER_LINEAR);
    lc->set_repeat_u(RD::SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE);
    lc->set_repeat_v(RD::SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE);
    sampler_linear_clamp = rd->sampler_create(lc);

    {
      Ref<RDTextureFormat> tf;
      tf.instantiate();
      tf->set_texture_type(RD::TEXTURE_TYPE_2D);
      tf->set_width(4);
      tf->set_height(4);
      tf->set_format(RD::DATA_FORMAT_R32_SFLOAT);
      tf->set_usage_bits(RD::TEXTURE_USAGE_SAMPLING_BIT);
      PackedByteArray zero_f;
      zero_f.resize(4 * 4 * sizeof(float));
      std::memset(zero_f.ptrw(), 0, zero_f.size());
      TypedArray<PackedByteArray> init;
      init.push_back(zero_f);
      Ref<RDTextureView> tv;
      tv.instantiate();
      fallback_depth_r32f = rd->texture_create(tf, tv, init);
      active_dir_shadow_tex = fallback_depth_r32f;
    }
    auto create_const_rgba8_tex = [&](uint8_t r, uint8_t g, uint8_t b,
                                      uint8_t a) -> RID {
      Ref<RDTextureFormat> tf;
      tf.instantiate();
      tf->set_texture_type(RD::TEXTURE_TYPE_2D);
      tf->set_width(4);
      tf->set_height(4);
      tf->set_format(RD::DATA_FORMAT_R8G8B8A8_UNORM);
      tf->set_usage_bits(RD::TEXTURE_USAGE_SAMPLING_BIT);
      PackedByteArray px;
      px.resize(4 * 4 * 4);
      uint8_t *dst = px.ptrw();
      for (int i = 0; i < 16; ++i) {
        dst[i * 4 + 0] = r;
        dst[i * 4 + 1] = g;
        dst[i * 4 + 2] = b;
        dst[i * 4 + 3] = a;
      }
      TypedArray<PackedByteArray> init;
      init.push_back(px);
      Ref<RDTextureView> tv;
      tv.instantiate();
      return rd->texture_create(tf, tv, init);
    };
    fallback_white_2d = create_const_rgba8_tex(255, 255, 255, 255);
    fallback_black_2d = create_const_rgba8_tex(0, 0, 0, 255);
    fallback_transparent_2d = create_const_rgba8_tex(0, 0, 0, 0);
    fallback_normal_2d = create_const_rgba8_tex(128, 128, 255, 255);

    // Compile Stage 0 & Desktop Compute shaders.
    const String pre_hiz_body(kFloraPreHizAndShadowMaskBodyGlsl);
    // Workgroup atomics reduce global atomic contention on Qualcomm Adreno GPUs.
    if (rd->get_device_vendor_name() == "Qualcomm") {
      const String grouped_source = String("#version 450\n#define FLORA_GROUPED_REPROJECTION\n") + pre_hiz_body;
      sh_pre_hiz = compile_compute_glsl(rd, grouped_source, "FloraPreHizGrouped");
      if (sh_pre_hiz.is_valid()) {
        pipe_pre_hiz = rd->compute_pipeline_create(sh_pre_hiz);
        if (!pipe_pre_hiz.is_valid()) {
          rd->free_rid(sh_pre_hiz);
          sh_pre_hiz = RID();
        }
      }
    }
    if (!sh_pre_hiz.is_valid()) {
      sh_pre_hiz = compile_compute_glsl(rd, String("#version 450\n") + pre_hiz_body, "FloraPreHiz");
    }
    sh_hiz_mip =
        compile_compute_glsl(rd, String(kFloraHizMipReduceGlsl), "FloraHizMip");
    sh_reset_indirect = compile_compute_glsl(
        rd, String(kFloraResetIndirectComputeGlsl), "FloraResetIndirect");
    sh_macro_cull = compile_compute_glsl(
        rd, String(kFloraMacroCellCullComputeGlsl), "FloraMacroCull");
    sh_inst_cull = compile_compute_glsl(
        rd, String(kFloraInstanceClusterCullComputeGlsl), "FloraInstCull");

    sh_cluster_buckets = compile_compute_glsl(
        rd, String(kFloraClusterBucketsGlsl), "FloraClusterBuckets");

    if (!sh_pre_hiz.is_valid() || !sh_hiz_mip.is_valid() ||
        !sh_reset_indirect.is_valid() || !sh_macro_cull.is_valid() ||
        !sh_inst_cull.is_valid() || !sh_cluster_buckets.is_valid()) {
      release();
      failed = true;
      return false;
    }

    if (!pipe_pre_hiz.is_valid()) {
      pipe_pre_hiz = rd->compute_pipeline_create(sh_pre_hiz);
    }
    pipe_hiz_mip = rd->compute_pipeline_create(sh_hiz_mip);
    pipe_reset_indirect = rd->compute_pipeline_create(sh_reset_indirect);
    pipe_macro_cull = rd->compute_pipeline_create(sh_macro_cull);
    pipe_inst_cull = rd->compute_pipeline_create(sh_inst_cull);
    pipe_cluster_buckets = rd->compute_pipeline_create(sh_cluster_buckets);
    if (!pipe_pre_hiz.is_valid() || !pipe_hiz_mip.is_valid() ||
        !pipe_reset_indirect.is_valid() || !pipe_macro_cull.is_valid() ||
        !pipe_inst_cull.is_valid() || !pipe_cluster_buckets.is_valid()) {
      UtilityFunctions::printerr(
          "[FloraGpuScene] compute_pipeline_create failed: pre_hiz=",
          pipe_pre_hiz.is_valid(), " hiz_mip=", pipe_hiz_mip.is_valid(),
          " reset=", pipe_reset_indirect.is_valid(),
          " macro=", pipe_macro_cull.is_valid(),
          " inst=", pipe_inst_cull.is_valid());
      release();
      failed = true;
      return false;
    }

    // Compile Stage 1 & Stage 2 raster shaders.
    const String shadow_cluster_vs = build_vis_vert_source(false, nullptr, true);
    const String shadow_cutout_vs = build_vis_vert_source(true, nullptr, true);
    const String base_cluster_vs = build_vis_vert_source(false);
    const String base_cutout_vs = build_vis_vert_source(true);
    sh_shadow_cluster = compile_raster_glsl(
        rd, shadow_cluster_vs, String(kFloraShadowEmptyFragGlsl),
        "FloraShadowCluster");
    sh_shadow_cutout = compile_raster_glsl(
        rd, shadow_cutout_vs, String(kFloraCutoutShadowFragGlsl),
        "FloraShadowCutout");
    sh_vis_cluster = compile_raster_glsl(rd, base_cluster_vs,
                                         String(kFloraOpaqueVisFragGlsl),
                                         "FloraVisCluster");
    sh_vis_cluster_vc = compile_raster_glsl(
        rd, String(kFloraClusterVisVcVertGlsl),
        String(kFloraOpaqueVisFragGlsl), "FloraVisClusterVC");
    sh_vis_cutout = compile_raster_glsl(rd, base_cutout_vs,
                                        String(kFloraCutoutVisFragGlsl),
                                        "FloraVisCutout");
    sh_vis_grass =
        compile_raster_glsl(rd, String(kFloraGrassVisVertGlsl),
                            String(kFloraOpaqueVisFragGlsl), "FloraVisGrass");
    sh_vis_shell = compile_raster_glsl(rd, String(kFloraCanopyShellVisVertGlsl),
                                       String(kFloraOpaqueVisFragGlsl),
                                       "FloraVisShell");
    sh_vis_voxel =
        compile_raster_glsl(rd, String(kFloraVoxelHullVertGlsl),
                            String(kFloraVoxelDdaFragGlsl), "FloraVisVoxel");

    sh_subpass_resolve[0] = compile_raster_glsl(
        rd, String(kFloraResolveVertGlsl),
        build_subpass_resolve_frag_source(false, false), "FloraSubpassResolve");
    if (!sh_subpass_resolve[0].is_valid()) {
      release();
      failed = true;
      return false;
    }

    if (!sh_shadow_cluster.is_valid() || !sh_shadow_cutout.is_valid() ||
        !sh_vis_cluster.is_valid() || !sh_vis_cutout.is_valid() ||
        !sh_vis_grass.is_valid() || !sh_vis_shell.is_valid() ||
        !sh_vis_voxel.is_valid()) {
      release();
      failed = true;
      return false;
    }

    // Allocate persistent transient/indirect GPU buffers (all 2x-aligned).
    auto alloc_zero_ssbo = [&](uint32_t bytes,
                               BitField<RD::StorageBufferUsage> usage = 0) {
      PackedByteArray z;
      z.resize(bytes);
      std::memset(z.ptrw(), 0, bytes);
      return rd->storage_buffer_create(bytes, z, usage);
    };

    shadow_receiver_mask_buf = alloc_zero_ssbo(128u * sizeof(uint32_t));
    indirect_cmd_buf = alloc_zero_ssbo(
        128u * sizeof(uint32_t), RD::STORAGE_BUFFER_USAGE_DISPATCH_INDIRECT);
    surviving_cells_buf =
        alloc_zero_ssbo(cap_surviving_cells * sizeof(uint32_t));
    surviving_grass_tiles_buf =
        alloc_zero_ssbo(kMaxGrassTiles * 2u * sizeof(uint32_t));
    visible_shells_buf = alloc_zero_ssbo(kMaxVisibleShells * sizeof(uint32_t));
    visible_work_buf = alloc_zero_ssbo(
        (cap_opaque_clusters + cap_voxels + cap_woody_cutouts +
         cap_grass_cutouts + cap_translucent_clusters) *
        sizeof(FloraVisibleWorkItemGpu));
    visible_shadows_buf = alloc_zero_ssbo(
        kMaxShadowCascades *
        (cap_shadows_op_per_casc + cap_shadows_cu_per_casc) *
        sizeof(FloraVisibleWorkItemGpu));
    instance_anim_buf =
        alloc_zero_ssbo(cap_surviving_instances * 4u * sizeof(uint32_t));
    if (readback_slot_id == 0u) {
      readback_slot_id = register_demand_readback_slot(readback_state);
    }
    // active_screen_tiles_buf is allocated lazily only if desktop_tile_compute is enabled.

    PackedByteArray cull_zero;
    cull_zero.resize(sizeof(Stage0CullUboData));
    std::memset(cull_zero.ptrw(), 0, cull_zero.size());
    cull_params_ubo =
        rd->uniform_buffer_create(sizeof(Stage0CullUboData), cull_zero);

    bucket_vertex_count_buf = rd->storage_buffer_create(
        sizeof(bucket_vertex_counts), struct_to_pba(bucket_vertex_counts));
    bucket_screen_bounds_buf = alloc_zero_ssbo(128u * 4u * sizeof(uint32_t));

    PackedByteArray ubo_zero;
    ubo_zero.resize(sizeof(ResolveParamsUboData));
    std::memset(ubo_zero.ptrw(), 0, ubo_zero.size());
    resolve_params_ubo =
        rd->uniform_buffer_create(sizeof(ResolveParamsUboData), ubo_zero);

    initialized = true;
    return true;
  }

  // Interleave Cutout and Opaque bucket partitioning by phase (Count -> PrefixSum -> Scatter)
  // so disjoint SSBO dispatches overlap and Stage 0 drops from 6 to 3 compute barriers.
  void partition_cluster_buckets_pair(
      int64_t list,
      RID &cutout_buf, uint32_t &cutout_alloc, uint32_t cutout_cap,
      uint32_t cutout_base, uint32_t cutout_cmd,
      RID &opaque_buf, uint32_t &opaque_alloc, uint32_t opaque_cap,
      uint32_t opaque_base, uint32_t opaque_cmd) {
    if (custom_buckets.empty() || gpu_instance_count == 0u) {
      return;
    }
    auto ensure_bucket_buf = [&](RID &buf, uint32_t &alloc, uint32_t cap) {
      if (alloc != cap) {
        if (buf.is_valid()) {
          rd->free_rid(buf);
        }
        const uint32_t words =
            cluster_bucket_dispatch_word_offset(cap) + 128u * 4u;
        buf = rd->storage_buffer_create(
            words * sizeof(uint32_t), PackedByteArray(),
            RD::STORAGE_BUFFER_USAGE_DISPATCH_INDIRECT);
        alloc = cap;
      }
    };
    ensure_bucket_buf(cutout_buf, cutout_alloc, cutout_cap);
    ensure_bucket_buf(opaque_buf, opaque_alloc, opaque_cap);

    auto get_bucket_set = [&](StaticSetCache &cache, RID buf) {
      return get_cached_static_set(
          cache, sh_cluster_buckets, visible_work_buf, cluster_header_buf, buf,
          bucket_vertex_count_buf, [&](TypedArray<Ref<RDUniform>> &bindings) {
            bindings.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 0,
                                            indirect_cmd_buf));
            bindings.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1,
                                            visible_work_buf));
            bindings.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 2,
                                            cluster_header_buf));
            bindings.push_back(
                make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 3, buf));
            bindings.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 4,
                                            bucket_vertex_count_buf));
          });
    };
    const RID set_cu = get_bucket_set(bucket_set_cutout, cutout_buf);
    const RID set_op = get_bucket_set(bucket_set_opaque, opaque_buf);
    const uint32_t tiles_cu = (cutout_cap + 511u) / 512u;
    const uint32_t tiles_op = (opaque_cap + 511u) / 512u;

    rd->compute_list_bind_compute_pipeline(list, pipe_cluster_buckets);
    for (uint32_t phase = 0; phase < 3; ++phase) {
      {
        const std::array<uint32_t, 4> pc = {cutout_base, cutout_cap, phase,
                                            cutout_cmd};
        const PackedByteArray &bytes = fill_pba_scratch(scratch_pc_16, pc);
        rd->compute_list_bind_uniform_set(list, set_cu, 0);
        rd->compute_list_set_push_constant(list, bytes, bytes.size());
        rd->compute_list_dispatch(list, phase == 1 ? 1 : tiles_cu, 1, 1);
      }
      {
        const std::array<uint32_t, 4> pc = {opaque_base, opaque_cap, phase,
                                            opaque_cmd};
        const PackedByteArray &bytes = fill_pba_scratch(scratch_pc_16, pc);
        rd->compute_list_bind_uniform_set(list, set_op, 0);
        rd->compute_list_set_push_constant(list, bytes, bytes.size());
        rd->compute_list_dispatch(list, phase == 1 ? 1 : tiles_op, 1, 1);
      }
      rd->compute_list_add_barrier(list);
    }
  }

  void ensure_work_buffers_capacity() {
    if (!rd) {
      return;
    }
    const bool has_sample =
        readback_state &&
        readback_state->has_sample.exchange(false, std::memory_order_acquire);

    auto adjust_cap = [&](uint32_t &cur, uint32_t base_v, uint32_t hard_max,
                          FloraDemandIdx idx) -> bool {
      uint32_t next = std::max(cur, std::min(base_v, hard_max));
      if (has_sample) {
        const uint32_t dem =
            readback_state->latest_demand[idx].load(std::memory_order_relaxed);
        if (dem > (next * 85u) / 100u) {
          next = clamp_pow2_u32(dem + (dem >> 1u) + 64u, base_v, hard_max);
          low_demand_frames[idx] = 0u;
        } else if (next > base_v && dem < (next / 5u)) {
          if (++low_demand_frames[idx] >= 180u) {
            next = std::max(next >> 1u, base_v);
            low_demand_frames[idx] = 0u;
          }
        } else {
          low_demand_frames[idx] = 0u;
        }
      }
      if (next != cur) {
        cur = next;
        return true;
      }
      return false;
    };

    const bool ch_cells = adjust_cap(
        cap_surviving_cells, base_surviving_cells, kHardMaxSurvivingCells,
        kDemandCells);
    const bool ch_insts = adjust_cap(
        cap_surviving_instances, base_surviving_instances,
        kHardMaxSurvivingInstances, kDemandInstances);
    const bool ch_op = adjust_cap(
        cap_opaque_clusters, base_opaque_clusters, kHardMaxOpaqueClusters,
        kDemandOpaqueClusters);
    const bool ch_vx = adjust_cap(
        cap_voxels, base_voxels, kHardMaxVisibleVoxels, kDemandVoxels);
    const bool ch_wc = adjust_cap(
        cap_woody_cutouts, base_woody_cutouts, kHardMaxWoodyCutouts,
        kDemandWoodyCutouts);
    const bool ch_gc = adjust_cap(
        cap_grass_cutouts, base_grass_cutouts, kHardMaxGrassCutouts,
        kDemandGrassCutouts);
    const bool ch_tr = adjust_cap(
        cap_translucent_clusters, base_translucent_clusters,
        kHardMaxTranslucentClusters, kDemandTranslucent);
    const bool ch_so = adjust_cap(
        cap_shadows_op_per_casc, base_shadows_op_per_casc,
        kHardMaxShadowsPerCascade, kDemandShadowOpaque);
    const bool ch_sc = adjust_cap(
        cap_shadows_cu_per_casc, base_shadows_cu_per_casc,
        kHardMaxCutoutShadowsPerCascade, kDemandShadowCutout);

    auto realloc_ssbo = [&](RID &slot, uint32_t bytes) {
      if (slot.is_valid()) {
        rd->free_rid(slot);
      }
      slot = rd->storage_buffer_create(std::max(bytes, 64u));
      rd->buffer_clear(slot, 0u, std::max(bytes, 64u));
    };

    bool any_resized = false;
    if (ch_cells) {
      realloc_ssbo(surviving_cells_buf, cap_surviving_cells * sizeof(uint32_t));
      any_resized = true;
    }
    if (ch_insts) {
      realloc_ssbo(instance_anim_buf,
                   cap_surviving_instances * 4u * sizeof(uint32_t));
      any_resized = true;
    }
    if (ch_op || ch_vx || ch_wc || ch_gc || ch_tr) {
      realloc_ssbo(visible_work_buf,
                   (cap_opaque_clusters + cap_voxels + cap_woody_cutouts +
                    cap_grass_cutouts + cap_translucent_clusters) *
                       sizeof(FloraVisibleWorkItemGpu));
      any_resized = true;
    }
    if (ch_so || ch_sc) {
      realloc_ssbo(visible_shadows_buf,
                   kMaxShadowCascades *
                       (cap_shadows_op_per_casc + cap_shadows_cu_per_casc) *
                       sizeof(FloraVisibleWorkItemGpu));
      any_resized = true;
    }
    if (any_resized) {
      queue_resize_count.fetch_add(1u, std::memory_order_relaxed);
    }
  }

  void ensure_vertex_cache_buffers() {
    vert_cache_active = false;
    if (!rd || custom_buckets.empty()) {
      return;
    }
    bool any_ready = false;
    uint32_t max_vtx_vec4s = 2u;
    for (const CustomBucketGpu &cb : custom_buckets) {
      if (cb.valid && !cb.desc.is_translucent && cb.vertex_cache_ready &&
          cb.pipe_preeval.is_valid()) {
        any_ready = true;
        max_vtx_vec4s = std::max(max_vtx_vec4s, cb.cache_vtx_vec4s);
      }
    }
    if (!any_ready) {
      return;
    }
    constexpr uint32_t kHardMaxVertCacheClusters = 32768u;
    if (readback_state) {
      const uint32_t dem_op =
          readback_state->latest_demand[kDemandOpaqueClusters].load(
              std::memory_order_relaxed);
      const uint32_t dem_cu =
          readback_state->latest_demand[kDemandWoodyCutouts].load(
              std::memory_order_relaxed);
      if (dem_op > (vert_cache_op_cap * 65u) / 100u) {
        vert_cache_op_cap =
            clamp_pow2_u32(dem_op * 2u + 64u, 2048u, kHardMaxVertCacheClusters);
      }
      if (dem_cu > (vert_cache_cu_cap * 65u) / 100u) {
        vert_cache_cu_cap =
            clamp_pow2_u32(dem_cu * 2u + 64u, 4096u, kHardMaxVertCacheClusters);
      }
      if (dem_op >= vert_cache_op_cap || dem_cu >= vert_cache_cu_cap) {
        return;
      }
    }
    const uint32_t want_map_cap = cap_opaque_clusters + cap_woody_cutouts;
    const uint32_t want_slots = vert_cache_op_cap + vert_cache_cu_cap;
    const uint32_t want_cluster_vec4s = 1u + 64u * max_vtx_vec4s;
    bool reallocated = false;
    if (!vert_cache_map_buf.is_valid() || vert_cache_map_cap != want_map_cap) {
      if (vert_cache_map_buf.is_valid()) {
        rd->free_rid(vert_cache_map_buf);
      }
      const uint32_t map_bytes = std::max(want_map_cap * uint32_t(sizeof(uint32_t)), 64u);
      vert_cache_map_buf = rd->storage_buffer_create(map_bytes);
      vert_cache_map_cap = want_map_cap;
      reallocated = true;
    }
    if (!vert_cache_data_buf.is_valid() ||
        vert_cache_data_slots_alloc != want_slots ||
        vert_cache_data_vec4s_alloc != want_cluster_vec4s) {
      if (vert_cache_data_buf.is_valid()) {
        rd->free_rid(vert_cache_data_buf);
      }
      const uint32_t data_bytes =
          std::max(want_slots * want_cluster_vec4s * 16u, 64u);
      vert_cache_data_buf = rd->storage_buffer_create(data_bytes);
      vert_cache_data_slots_alloc = want_slots;
      vert_cache_data_vec4s_alloc = want_cluster_vec4s;
      reallocated = true;
    }
    if (reallocated) {
      for (CustomBucketGpu &cb : custom_buckets) {
        cb.resolve_sets = {};
        cb.preeval_sets = {};
        cb.vis_sets = {};
      }
    }
    vert_cache_max_vtx_vec4s = max_vtx_vec4s;
    vert_cache_cluster_vec4s = want_cluster_vec4s;
    vert_cache_active =
        vert_cache_map_buf.is_valid() && vert_cache_data_buf.is_valid();
  }

  void ensure_hiz_pyramid(Vector2i internal_size) {
    // 1/4 conservative Pre-Hi-Z rounded to power-of-2 / 2x-aligned dimensions.
    Vector2i target(std::max((internal_size.x + 3) / 4, 16),
                    std::max((internal_size.y + 3) / 4, 16));
    target.x = (target.x + 15) & ~15;
    target.y = (target.y + 15) & ~15;
    if (hiz_tex.is_valid() && hiz_scratch_buf.is_valid() &&
        hiz_base_size == target) {
      return;
    }
    for (RID &m : hiz_mips) {
      if (m.is_valid()) {
        rd->free_rid(m);
        m = RID();
      }
    }
    if (hiz_tex.is_valid()) {
      rd->free_rid(hiz_tex);
      hiz_tex = RID();
    }
    if (hiz_scratch_buf.is_valid()) {
      rd->free_rid(hiz_scratch_buf);
      hiz_scratch_buf = RID();
    }
    hiz_base_size = target;

    const uint32_t scratch_bytes =
        static_cast<uint32_t>(target.x) * static_cast<uint32_t>(target.y) *
        sizeof(uint32_t);
    hiz_scratch_buf = rd->storage_buffer_create(scratch_bytes);
    rd->buffer_clear(hiz_scratch_buf, 0u, scratch_bytes);

    Ref<RDTextureFormat> tf;
    tf.instantiate();
    tf->set_texture_type(RD::TEXTURE_TYPE_2D);
    tf->set_width(static_cast<uint32_t>(target.x));
    tf->set_height(static_cast<uint32_t>(target.y));
    tf->set_mipmaps(kFloraHizMipCount);
    tf->set_format(RD::DATA_FORMAT_R32_SFLOAT);
    tf->set_usage_bits(RD::TEXTURE_USAGE_STORAGE_BIT |
                       RD::TEXTURE_USAGE_SAMPLING_BIT);
    Ref<RDTextureView> tv;
    tv.instantiate();
    hiz_tex = rd->texture_create(tf, tv);
    for (uint32_t mip = 0u; mip < kFloraHizMipCount; ++mip) {
      hiz_mips[mip] = rd->texture_create_shared_from_slice(
          tv, hiz_tex, 0u, mip, 1u, RD::TEXTURE_SLICE_2D);
    }
  }

  void ensure_desktop_tile_buffer() {
    if (active_screen_tiles_buf.is_valid() || !rd) {
      return;
    }
    const uint32_t bytes = kMaxActiveScreenTiles * sizeof(uint32_t);
    PackedByteArray z;
    z.resize(bytes);
    std::memset(z.ptrw(), 0, bytes);
    active_screen_tiles_buf = rd->storage_buffer_create(bytes, z);
  }

  void ensure_dummy_species_buffers() {
    if (!rd || species_table_buf.is_valid()) {
      return;
    }
    std::vector<FloraSpeciesRecordGpu> dummy_sp(1);
    dummy_sp[0].header.aabb_max[0] = dummy_sp[0].header.aabb_max[1] =
        dummy_sp[0].header.aabb_max[2] = 1.0f;
    dummy_sp[0].header.bounding_radius = 1.0f;
    dummy_sp[0].header.lod0_screen_px_threshold = 48.0f;
    create_or_replace_ssbo(rd, species_table_buf, dummy_sp);
    create_or_replace_ssbo(rd, cluster_header_buf,
                           std::vector<FloraClusterHeaderGpu>{});
    create_or_replace_ssbo(rd, cluster_geom_buf, std::vector<uint32_t>{});
    create_or_replace_ssbo(rd, voxel_lookup_buf, std::vector<uint32_t>{});
    create_or_replace_ssbo(rd, voxel_brick_buf,
                           std::vector<SggxVoxelBrickGpu>{});
  }

  void sync_gpu_instance_buffers() {
    if (!gpu_instances_dirty || !rd) {
      return;
    }
    ensure_dummy_species_buffers();
    gpu_cell_count = static_cast<uint32_t>(packed_cells.size());
    gpu_instance_count = static_cast<uint32_t>(packed_instances.size());
    create_or_replace_ssbo(rd, macro_cell_buf, packed_cells);
    create_or_replace_ssbo(rd, instance_buf, packed_instances);
    // Release CPU staging buffers immediately after GPU upload (0 duplicate retention!).
    std::vector<FloraMacroCellGpu>().swap(packed_cells);
    std::vector<FloraInstanceGpu>().swap(packed_instances);
    gpu_instances_dirty = false;
#if defined(__APPLE__)
    malloc_zone_pressure_relief(nullptr, 0);
#endif
  }

  void compile_pending_custom_buckets(
      std::vector<FloraCustomBucketDesc> &pending) {
    if (pending.empty() || !rd) {
      return;
    }
    for (FloraCustomBucketDesc &desc : pending) {
      if (desc.bucket_id == 0u || desc.custom_eval_glsl.empty()) {
        continue;
      }
      CustomBucketGpu cb;
      cb.desc = std::move(desc);
      PackedByteArray ubo_bytes;
      ubo_bytes.resize(sizeof(cb.desc.uniform_data));
      std::memcpy(ubo_bytes.ptrw(), cb.desc.uniform_data,
                  sizeof(cb.desc.uniform_data));
      cb.mat_ubo =
          rd->uniform_buffer_create(sizeof(cb.desc.uniform_data), ubo_bytes);

      bool ok = cb.mat_ubo.is_valid();
      const char *eval_cstr = cb.desc.custom_eval_glsl.c_str();
      const char *vis_cstr =
          (cb.desc.modifies_vertex && !cb.desc.custom_vis_glsl.empty())
              ? cb.desc.custom_vis_glsl.c_str()
              : nullptr;
      const bool has_custom_cutout_vis =
          !cb.desc.is_translucent && cb.desc.has_alpha_cutout &&
          !cb.desc.dither_translucent &&
          !cb.desc.custom_vis_cutout_vert_glsl.empty() &&
          !cb.desc.custom_vis_cutout_frag_glsl.empty();
      if (cb.desc.is_translucent) {
        if (ok) {
          cb.sh_translucent = compile_raster_glsl(
              rd, build_translucent_vert_source(vis_cstr),
              build_translucent_frag_source(eval_cstr),
              "FloraCustomTranslucent");
          ok = cb.sh_translucent.is_valid();
        }
      } else {
        if (ok && has_custom_cutout_vis) {
          cb.sh_vis_cutout = compile_raster_glsl(
              rd,
              build_custom_cutout_vis_vert_source(
                  cb.desc.custom_vis_cutout_vert_glsl.c_str()),
              build_custom_cutout_vis_frag_source(
                  cb.desc.custom_vis_cutout_frag_glsl.c_str()),
              "FloraCustomVisCutout");
          ok = cb.sh_vis_cutout.is_valid();
        } else if (ok && vis_cstr) {
          if (cb.desc.has_alpha_cutout || cb.desc.dither_translucent) {
            cb.sh_vis_cutout = compile_raster_glsl(
                rd, build_vis_vert_source(true, vis_cstr),
                String(kFloraCutoutVisFragGlsl), "FloraCustomVisCutout");
            ok = cb.sh_vis_cutout.is_valid();
          } else {
            cb.sh_vis_cluster = compile_raster_glsl(
                rd, build_vis_vert_source(false, vis_cstr),
                String(kFloraOpaqueVisFragGlsl), "FloraCustomVisCluster");
            ok = cb.sh_vis_cluster.is_valid();
          }
        }
        if (ok && eval_cstr) {
          cb.can_discard_resolve =
              cb.desc.custom_eval_glsl.find(
                  "#define _FLORA_CUSTOM_CAN_DISCARD_RESOLVE 0") ==
              std::string::npos;
          cb.vertex_cache_ready =
              cb.desc.custom_eval_glsl.find(
                  "#define _FLORA_CUSTOM_VERTEX_CACHE_READY 1") !=
              std::string::npos;
          cb.cache_vtx_vec4s =
              (cb.desc.custom_eval_glsl.find(
                   "#define _FLORA_CUSTOM_CACHE_VTX_VEC4S 2") !=
               std::string::npos)
                  ? 2u
                  : 3u;
          cb.sh_subpass[0] = compile_raster_glsl(
              rd, String(kFloraResolveVertGlsl),
              build_subpass_resolve_frag_source(
                  false, false, eval_cstr, false, -1, false, false, 0u, false,
                  cb.can_discard_resolve, &cb.desc),
              "FloraCustomSubpassResolve");
          ok = cb.sh_subpass[0].is_valid();
          if (ok && cb.vertex_cache_ready) {
            cb.sh_preeval = compile_compute_glsl(
                rd, build_custom_preeval_compute_source(eval_cstr),
                "FloraCustomPreEval");
            if (cb.sh_preeval.is_valid()) {
              cb.pipe_preeval = rd->compute_pipeline_create(cb.sh_preeval);
            }
            if (!cb.pipe_preeval.is_valid()) {
              if (cb.sh_preeval.is_valid()) {
                rd->free_rid(cb.sh_preeval);
                cb.sh_preeval = RID();
              }
              cb.vertex_cache_ready = false;
            } else if (has_custom_cutout_vis &&
                       cb.desc.custom_vis_cutout_frag_glsl.find(
                           "#define _FLORA_VIS_CUTOUT_VC_READY 1") !=
                           std::string::npos) {
              cb.sh_vis_cutout_vc = compile_raster_glsl(
                  rd,
                  build_custom_cutout_vis_vc_vert_source(
                      cb.desc.custom_vis_cutout_frag_glsl.c_str()),
                  build_custom_cutout_vis_frag_source(
                      cb.desc.custom_vis_cutout_frag_glsl.c_str()),
                  "FloraCustomVisCutoutVC");
            }
          }
        } else {
          ok = false;
        }
      }

      if (!ok) {
        UtilityFunctions::printerr(
            "[FloraGpuScene] custom bucket ", int(cb.desc.bucket_id),
            " compile failed (ubo=", cb.mat_ubo.is_valid(),
            " vis_cl=", cb.sh_vis_cluster.is_valid(),
            " vis_cu=", cb.sh_vis_cutout.is_valid(),
            " subpass0=", cb.sh_subpass[0].is_valid(),
            " transl=", cb.sh_translucent.is_valid(), ")");
        if (cb.mat_ubo.is_valid())
          rd->free_rid(cb.mat_ubo);
        if (cb.sh_vis_cluster.is_valid())
          rd->free_rid(cb.sh_vis_cluster);
        if (cb.sh_vis_cutout.is_valid())
          rd->free_rid(cb.sh_vis_cutout);
        if (cb.sh_translucent.is_valid())
          rd->free_rid(cb.sh_translucent);
        if (cb.pipe_preeval.is_valid())
          rd->free_rid(cb.pipe_preeval);
        if (cb.sh_preeval.is_valid())
          rd->free_rid(cb.sh_preeval);
        for (RID &s : cb.sh_subpass_vc) {
          if (s.is_valid())
            rd->free_rid(s);
        }
        for (RID &s : cb.sh_subpass) {
          if (s.is_valid())
            rd->free_rid(s);
        }
        continue;
      }
      if (cb.desc.is_translucent) {
        has_any_translucent_clusters = true;
      }
      cb.valid = true;
      custom_buckets.push_back(std::move(cb));
    }
    pending.clear();
  }

  bool ensure_desktop_compute_pipelines(int v_idx) {
    if (!rd) {
      return false;
    }
    if (!pipe_tile_classify.is_valid()) {
      if (!sh_tile_classify.is_valid()) {
        sh_tile_classify = compile_compute_glsl(
            rd, String(kFloraDesktopTileClassifyGlsl), "FloraTileClassify");
      }
      if (sh_tile_classify.is_valid()) {
        pipe_tile_classify = rd->compute_pipeline_create(sh_tile_classify);
      }
    }
    if (!pipe_tile_compute_resolve[v_idx].is_valid()) {
      if (!sh_tile_compute_resolve[v_idx].is_valid()) {
        sh_tile_compute_resolve[v_idx] = compile_compute_glsl(
            rd, build_desktop_compute_resolve_source(v_idx == 1),
            v_idx == 1 ? "FloraTileResolve1" : "FloraTileResolve0");
      }
      if (sh_tile_compute_resolve[v_idx].is_valid()) {
        pipe_tile_compute_resolve[v_idx] =
            rd->compute_pipeline_create(sh_tile_compute_resolve[v_idx]);
      }
    }
    return pipe_tile_classify.is_valid() &&
           pipe_tile_compute_resolve[v_idx].is_valid();
  }

  bool ensure_custom_desktop_compute(CustomBucketGpu &cb, int v_idx) {
    if (!rd || !cb.valid || cb.desc.custom_eval_glsl.empty()) {
      return false;
    }
    if (!cb.pipe_compute[v_idx].is_valid()) {
      if (!cb.sh_compute[v_idx].is_valid()) {
        cb.sh_compute[v_idx] = compile_compute_glsl(
            rd,
            build_desktop_compute_resolve_source(v_idx == 1,
                                                 cb.desc.custom_eval_glsl.c_str()),
            "FloraCustomTileResolve");
      }
      if (cb.sh_compute[v_idx].is_valid()) {
        cb.pipe_compute[v_idx] =
            rd->compute_pipeline_create(cb.sh_compute[v_idx]);
      }
    }
    return cb.pipe_compute[v_idx].is_valid();
  }

  RID get_shadow_pipeline(int64_t fb_format, bool cutout) {
    auto &cache = cutout ? shadow_cutout_pipelines : shadow_pipelines;
    auto it = cache.find(fb_format);
    if (it != cache.end()) {
      return it->second;
    }
    Ref<RDPipelineRasterizationState> rast;
    rast.instantiate();
    rast->set_cull_mode(RD::POLYGON_CULL_DISABLED);
    rast->set_enable_depth_clamp(true);
    rast->set_depth_bias_enabled(false);

    Ref<RDPipelineMultisampleState> ms;
    ms.instantiate();

    Ref<RDPipelineDepthStencilState> ds;
    ds.instantiate();
    ds->set_enable_depth_test(true);
    ds->set_enable_depth_write(true);
    ds->set_depth_compare_operator(RD::COMPARE_OP_GREATER_OR_EQUAL);

    Ref<RDPipelineColorBlendState> cb;
    cb.instantiate();

    const RID sh = cutout ? sh_shadow_cutout : sh_shadow_cluster;
    RID pipe = rd->render_pipeline_create(
        sh, fb_format, RD::INVALID_ID, RD::RENDER_PRIMITIVE_TRIANGLES, rast, ms,
        ds, cb, 0, 0);
    cache[fb_format] = pipe;
    return pipe;
  }

  RID get_vis_pipeline(int64_t fb_format, int32_t subpass, uint32_t variant,
                       const RID &shader, RD::PolygonCullMode cull_mode,
                       uint8_t bucket_id = 0u,
                       RD::TextureSamples samples = RD::TEXTURE_SAMPLES_1) {
    const uint32_t full_variant =
        (variant & 0xFFu) | (uint32_t(bucket_id & 0x7Fu) << 8u) |
        (uint32_t(samples) << 16u);
    const PipelineCacheKey key{fb_format, subpass, full_variant};
    auto it = vis_pipelines.find(key);
    if (it != vis_pipelines.end()) {
      return it->second;
    }
    Ref<RDPipelineRasterizationState> rast;
    rast.instantiate();
    rast->set_cull_mode(cull_mode);

    Ref<RDPipelineMultisampleState> ms;
    ms.instantiate();
    ms->set_sample_count(samples);

    const uint32_t stencil_ref = kFloraStencilBit | uint32_t(bucket_id & 0x7Fu);
    Ref<RDPipelineDepthStencilState> ds;
    ds.instantiate();
    ds->set_enable_depth_test(true);
    ds->set_enable_depth_write(true);
    ds->set_depth_compare_operator(RD::COMPARE_OP_GREATER_OR_EQUAL);
    // Stamp (0x80 | bucket_id) ONLY where Flora passes Reversed-Z depth on single-sample
    // unified Subpass 1/2 (on MSAA PRE_TRANSPARENT we preserve opaque depth without
    // clearing stencil, so VisID==0u discard guards resolve samples instead).
    if (samples == RD::TEXTURE_SAMPLES_1) {
      ds->set_enable_stencil(true);
      ds->set_front_op_compare(RD::COMPARE_OP_ALWAYS);
      ds->set_front_op_pass(RD::STENCIL_OP_REPLACE);
      ds->set_front_op_fail(RD::STENCIL_OP_KEEP);
      ds->set_front_op_depth_fail(RD::STENCIL_OP_KEEP);
      ds->set_front_op_compare_mask(0xFF);
      ds->set_front_op_write_mask(0xFF);
      ds->set_front_op_reference(stencil_ref);
      ds->set_back_op_compare(RD::COMPARE_OP_ALWAYS);
      ds->set_back_op_pass(RD::STENCIL_OP_REPLACE);
      ds->set_back_op_fail(RD::STENCIL_OP_KEEP);
      ds->set_back_op_depth_fail(RD::STENCIL_OP_KEEP);
      ds->set_back_op_compare_mask(0xFF);
      ds->set_back_op_write_mask(0xFF);
      ds->set_back_op_reference(stencil_ref);
    }

    Ref<RDPipelineColorBlendStateAttachment> att;
    att.instantiate();
    att->set_enable_blend(false);
    TypedArray<Ref<RDPipelineColorBlendStateAttachment>> atts;
    atts.push_back(att);
    Ref<RDPipelineColorBlendState> cb;
    cb.instantiate();
    cb->set_attachments(atts);

    RID pipe = rd->render_pipeline_create(
        shader, fb_format, RD::INVALID_ID, RD::RENDER_PRIMITIVE_TRIANGLES, rast,
        ms, ds, cb, 0, subpass);
    if (!pipe.is_valid()) {
      UtilityFunctions::printerr(
          "[FloraGpuScene] vis render_pipeline_create failed (var=",
          int(variant), " bucket=", int(bucket_id), " subpass=", subpass, ")");
    }
    vis_pipelines[key] = pipe;
    return pipe;
  }

  RID ensure_subpass_resolve_shader(uint32_t variant, bool has_local_lights = false) {
    const uint32_t v = (variant & 7u) | (has_local_lights ? 8u : 0u);
    if (!sh_subpass_resolve[v].is_valid() && rd) {
      sh_subpass_resolve[v] = compile_raster_glsl(
          rd, String(kFloraResolveVertGlsl),
          build_subpass_resolve_frag_source((v & 1u) != 0u, (v & 2u) != 0u, nullptr, false, -1, (v & 4u) != 0u, false, 0u, false, true, nullptr, has_local_lights),
          "FloraSubpassResolve");
    }
    return sh_subpass_resolve[v];
  }

  RID ensure_custom_subpass_resolve_shader(CustomBucketGpu &cb,
                                           uint32_t variant, bool prefetch_color = false, uint8_t feature_key = 0u, bool has_local_lights = false) {
    const uint32_t v = (variant & 7u) | (uint32_t(prefetch_color) << 3u) | (has_local_lights ? 16u : 0u);
    const uint32_t batch_slot = (variant & 3u) | (uint32_t(prefetch_color) << 2u) | (has_local_lights ? 8u : 0u);
    RID &shader = feature_key ? cb.sh_batch_resolve[batch_slot] : cb.sh_subpass[v];
    if (feature_key && (cb.batch_shader_attempts & (1u << batch_slot))) {
      return shader;
    }
    if (feature_key) {
      cb.batch_shader_attempts |= uint16_t(1u << batch_slot);
    }
    if (!shader.is_valid() && rd && !cb.desc.custom_eval_glsl.empty()) {
      shader = compile_raster_glsl(
          rd, String(kFloraResolveVertGlsl),
          build_subpass_resolve_frag_source(
              (v & 1u) != 0u, (v & 2u) != 0u, cb.desc.custom_eval_glsl.c_str(),
              false, -1, (v & 4u) != 0u, prefetch_color, feature_key, false,
              cb.can_discard_resolve, &cb.desc, has_local_lights),
          "FloraCustomSubpassResolve");
    }
    return shader;
  }

  RID ensure_custom_vc_subpass_resolve_shader(CustomBucketGpu &cb,
                                              uint32_t variant,
                                              bool has_local_lights = false,
                                              bool direct_slot = false,
                                              bool has_terrain_shadow = true,
                                              bool skip_inline_fog = false) {
    const uint32_t slot = (variant & 1u) | ((variant & 4u) >> 1u) |
                          (has_local_lights ? 4u : 0u) |
                          (direct_slot ? 8u : 0u) |
                          (has_terrain_shadow ? 16u : 0u) |
                          (skip_inline_fog ? 32u : 0u);
    RID &shader = cb.sh_subpass_vc[slot];
    if (!shader.is_valid() && rd && !cb.desc.custom_eval_glsl.empty()) {
      const String bounded_vert = String(kFloraResolveBoundedVertGlsl).replace(
          "#version 450\n",
          has_local_lights
              ? "#version 450\n#define FLORA_HAS_LOCAL_LIGHTS 1\n"
              : "#version 450\n#define FLORA_HAS_LOCAL_LIGHTS 0\n");
      shader = compile_raster_glsl(
          rd, bounded_vert,
          build_subpass_resolve_frag_source(
              (variant & 1u) != 0u, false, cb.desc.custom_eval_glsl.c_str(),
              false, -1, (variant & 4u) != 0u, false, 0u, true,
              cb.can_discard_resolve, &cb.desc, has_local_lights, direct_slot,
              has_terrain_shadow, skip_inline_fog),
          "FloraCustomSubpassResolveVC");
    }
    return shader;
  }

  RID ensure_msaa_resolve_shader() {
    if (!sh_subpass_resolve_msaa.is_valid() && rd) {
      sh_subpass_resolve_msaa = compile_raster_glsl(
          rd, String(kFloraResolveVertGlsl),
          build_subpass_resolve_frag_source(false, false, nullptr, true, 0, false, false, 0u, false, true, nullptr, true),
          "FloraSubpassResolveMSAA");
    }
    return sh_subpass_resolve_msaa;
  }

  RID ensure_custom_msaa_resolve_shader(CustomBucketGpu &cb) {
    if (!cb.sh_subpass_msaa.is_valid() && rd && !cb.desc.custom_eval_glsl.empty()) {
      cb.sh_subpass_msaa = compile_raster_glsl(
          rd, String(kFloraResolveVertGlsl),
          build_subpass_resolve_frag_source(
              false, false, cb.desc.custom_eval_glsl.c_str(), true,
              static_cast<int32_t>(cb.desc.bucket_id), false, false, 0u, false,
              true, nullptr, true),
          "FloraCustomSubpassResolveMSAA");
    }
    return cb.sh_subpass_msaa;
  }

  RID ensure_std_translucent_shader() {
    if (!sh_translucent_std.is_valid() && rd) {
      sh_translucent_std = compile_raster_glsl(
          rd, build_translucent_vert_source(nullptr),
          build_translucent_frag_source(nullptr), "FloraStdTranslucent");
    }
    return sh_translucent_std;
  }

  RID get_translucent_pipeline(
      int64_t fb_format, int32_t subpass, const RID &shader,
      RD::PolygonCullMode cull_mode, bool additive, uint8_t bucket_id = 0u,
      RD::TextureSamples samples = RD::TEXTURE_SAMPLES_1) {
    if (!shader.is_valid()) {
      return RID();
    }
    const uint32_t full_var =
        (additive ? 1u : 0u) |
        ((cull_mode == RD::POLYGON_CULL_BACK) ? 2u : 0u) |
        (uint32_t(bucket_id & 0x7Fu) << 8u) | (uint32_t(samples) << 16u);
    const PipelineCacheKey key{fb_format, subpass, full_var};
    auto it = translucent_pipelines.find(key);
    if (it != translucent_pipelines.end()) {
      return it->second;
    }

    Ref<RDPipelineRasterizationState> rast;
    rast.instantiate();
    rast->set_cull_mode(cull_mode);

    Ref<RDPipelineMultisampleState> ms;
    ms.instantiate();
    ms->set_sample_count(samples);

    Ref<RDPipelineDepthStencilState> ds;
    ds.instantiate();
    ds->set_enable_depth_test(true);
    ds->set_enable_depth_write(false);
    ds->set_depth_compare_operator(RD::COMPARE_OP_GREATER_OR_EQUAL);

    Ref<RDPipelineColorBlendStateAttachment> att;
    att.instantiate();
    att->set_enable_blend(true);
    att->set_src_color_blend_factor(RD::BLEND_FACTOR_SRC_ALPHA);
    att->set_dst_color_blend_factor(
        additive ? RD::BLEND_FACTOR_ONE
                 : RD::BLEND_FACTOR_ONE_MINUS_SRC_ALPHA);
    att->set_color_blend_op(RD::BLEND_OP_ADD);
    att->set_src_alpha_blend_factor(RD::BLEND_FACTOR_ONE);
    att->set_dst_alpha_blend_factor(
        additive ? RD::BLEND_FACTOR_ONE
                 : RD::BLEND_FACTOR_ONE_MINUS_SRC_ALPHA);
    att->set_alpha_blend_op(RD::BLEND_OP_ADD);
    TypedArray<Ref<RDPipelineColorBlendStateAttachment>> atts;
    atts.push_back(att);
    Ref<RDPipelineColorBlendState> cb;
    cb.instantiate();
    cb->set_attachments(atts);

    RID pipe = rd->render_pipeline_create(
        shader, fb_format, RD::INVALID_ID, RD::RENDER_PRIMITIVE_TRIANGLES, rast,
        ms, ds, cb, 0, subpass);
    translucent_pipelines[key] = pipe;
    return pipe;
  }

  RID get_resolve_pipeline(int64_t fb_format, int32_t subpass, bool defer_fog,
                           bool has_velocity, uint8_t bucket_id = 0u,
                           const RID &override_shader = RID(),
                           RD::TextureSamples samples = RD::TEXTURE_SAMPLES_1, bool mark_coverage = false, bool prefetch_color = false, bool batch_features = false, bool use_vertex_cache = false, bool has_local_lights = false, bool direct_slot = false, bool has_terrain_shadow = true, bool skip_inline_fog = false) {
    const uint32_t base_var = (defer_fog ? 1u : 0u) | (has_velocity ? 2u : 0u) | (mark_coverage ? 4u : 0u);
    const uint32_t full_var =
        base_var | (uint32_t(batch_features) << 25u) | (uint32_t(prefetch_color) << 26u) | (uint32_t(use_vertex_cache) << 27u) | (uint32_t(has_local_lights) << 28u) | (uint32_t(direct_slot) << 29u) | (uint32_t(has_terrain_shadow) << 30u) | (uint32_t(skip_inline_fog) << 31u) | (uint32_t(bucket_id & 0x7Fu) << 8u) |
        (uint32_t(samples) << 16u);
    const PipelineCacheKey key{fb_format, subpass, full_var};
    auto it = resolve_pipelines.find(key);
    if (it != resolve_pipelines.end()) {
      return it->second;
    }

    Ref<RDPipelineRasterizationState> rast;
    rast.instantiate();
    rast->set_cull_mode(RD::POLYGON_CULL_DISABLED);

    Ref<RDPipelineMultisampleState> ms;
    ms.instantiate();
    ms->set_sample_count(samples);

    const uint32_t stencil_ref = kFloraStencilBit | uint32_t(bucket_id & 0x7Fu);
    Ref<RDPipelineDepthStencilState> ds;
    ds.instantiate();
    ds->set_enable_depth_test(false);
    ds->set_enable_depth_write(false);
    // Hardware Early-Stencil test == (0x80 | bucket_id) on unified single-sample
    // Subpass 2; MSAA PRE_TRANSPARENT discards vis_id == 0u to keep opaque depth intact.
    if (samples == RD::TEXTURE_SAMPLES_1) {
      ds->set_enable_stencil(true);
      ds->set_front_op_compare(RD::COMPARE_OP_EQUAL);
      ds->set_front_op_pass(RD::STENCIL_OP_KEEP);
      ds->set_front_op_fail(RD::STENCIL_OP_KEEP);
      ds->set_front_op_depth_fail(RD::STENCIL_OP_KEEP);
      ds->set_front_op_compare_mask(0xFF);
      ds->set_front_op_write_mask(0x00);
      ds->set_front_op_reference(stencil_ref);
      ds->set_back_op_compare(RD::COMPARE_OP_EQUAL);
      ds->set_back_op_pass(RD::STENCIL_OP_KEEP);
      ds->set_back_op_fail(RD::STENCIL_OP_KEEP);
      ds->set_back_op_depth_fail(RD::STENCIL_OP_KEEP);
      ds->set_back_op_compare_mask(0xFF);
      ds->set_back_op_write_mask(0x00);
      ds->set_back_op_reference(stencil_ref);
    }

    const int color_count = 1 + (defer_fog ? 1 : 0) + (has_velocity ? 1 : 0) + int(mark_coverage);
    TypedArray<Ref<RDPipelineColorBlendStateAttachment>> atts;
    for (int i = 0; i < color_count; ++i) {
      Ref<RDPipelineColorBlendStateAttachment> att;
      att.instantiate();
      att->set_enable_blend(false);
      atts.push_back(att);
    }
    Ref<RDPipelineColorBlendState> cb;
    cb.instantiate();
    cb->set_attachments(atts);

    const RID sh = override_shader.is_valid()
                       ? override_shader
                       : ((samples != RD::TEXTURE_SAMPLES_1)
                              ? ensure_msaa_resolve_shader()
                              : ensure_subpass_resolve_shader(base_var, has_local_lights));
    if (!sh.is_valid()) {
      return RID();
    }
    RID pipe = rd->render_pipeline_create(
        sh, fb_format, RD::INVALID_ID, RD::RENDER_PRIMITIVE_TRIANGLES, rast, ms,
        ds, cb, 0, subpass);
    if (!pipe.is_valid()) {
      UtilityFunctions::printerr(
          "[FloraGpuScene] resolve render_pipeline_create failed (var=",
          int(base_var), " bucket=", int(bucket_id), " subpass=", subpass, ")");
    }
    resolve_pipelines[key] = pipe;
    return pipe;
  }

  void append_shared_resolve_bindings(TypedArray<Ref<RDUniform>> &list) const {
    const RID shadow_tex =
        (active_dir_shadow_tex.is_valid() && rd &&
         rd->texture_is_valid(active_dir_shadow_tex))
            ? active_dir_shadow_tex
            : fallback_depth_r32f;
    list.push_back(
        make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1, visible_work_buf));
    list.push_back(
        make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 2, cluster_header_buf));
    list.push_back(
        make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 3, cluster_geom_buf));
    list.push_back(
        make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 4, species_table_buf));
    list.push_back(
        make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 5, voxel_brick_buf));
    list.push_back(
        make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 6, instance_anim_buf));
    list.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 7,
                                grass.blades_buffer()));
    list.push_back(
        make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 8, macro_cell_buf));
    list.push_back(make_uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 9,
                                wind_gi.linear_clamp_sampler(),
                                wind_gi.current_bounce_volume()));
    list.push_back(make_uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 10,
                                sampler_nearest_clamp, shadow_tex));
    list.push_back(make_uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 11,
                                wind_gi.linear_clamp_sampler(),
                                grass.terrain_height_texture()));
    list.push_back(
        make_uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 12, resolve_params_ubo));
    list.push_back(make_uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 13,
                                atlas.repeat_mip_sampler(),
                                atlas.albedo_alpha_texture()));
    list.push_back(make_uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 14,
                                atlas.repeat_mip_sampler(),
                                atlas.normal_rough_texture()));
    list.push_back(make_uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 15,
                                grass.repeat_mip_sampler(),
                                grass.rvt_albedo_array()));
    list.push_back(make_uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 26,
                                grass.repeat_mip_sampler(),
                                grass.rvt_normal_array()));
  }

  void update_custom_bucket_bindings(RenderingServer *rs, const CustomBucketGpu &cb) const {
    std::array<RID, kMaxCustomFloraTextures * 2 + 1> ids;
    for (int t = 0; t < kMaxCustomFloraTextures; ++t) {
      const FloraCustomTextureBinding *tb = nullptr;
      for (const FloraCustomTextureBinding &cand : cb.desc.texture_uniforms) {
        if (cand.tex_slot == t) {
          tb = &cand;
          break;
        }
      }
      RID rd_tex;
      if (rs && tb && tb->tex_rs_rid.is_valid()) {
        rd_tex = rs->texture_get_rd_texture(tb->tex_rs_rid, tb->is_srgb);
      }
      if (!rd_tex.is_valid() || !rd || !rd->texture_is_valid(rd_tex)) {
        const FloraAstDefaultTexHint hint =
            tb ? tb->default_hint : FloraAstDefaultTexHint::White;
        switch (hint) {
          case FloraAstDefaultTexHint::Black:
            rd_tex = fallback_black_2d;
            break;
          case FloraAstDefaultTexHint::Transparent:
            rd_tex = fallback_transparent_2d;
            break;
          case FloraAstDefaultTexHint::Normal:
            rd_tex = fallback_normal_2d;
            break;
          case FloraAstDefaultTexHint::White:
          default:
            rd_tex = fallback_white_2d;
            break;
        }
      }
      RID samp = atlas.repeat_mip_sampler();
      if (tb) {
        if (tb->filter_nearest) {
          samp = tb->repeat_enable ? sampler_nearest_repeat
                                   : sampler_nearest_clamp;
        } else {
          samp = tb->repeat_enable ? atlas.repeat_mip_sampler()
                                   : sampler_linear_clamp;
        }
      }
      ids[t * 2] = samp;
      ids[t * 2 + 1] = rd_tex;
    }
    ids.back() = cb.mat_ubo;
    if (cb.material_bindings.is_empty() || ids != cb.binding_ids) {
      TypedArray<Ref<RDUniform>> bindings;
      for (int t = 0; t < kMaxCustomFloraTextures; ++t) {
        bindings.push_back(make_uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 19 + t,
                                        ids[t * 2], ids[t * 2 + 1]));
      }
      bindings.push_back(make_uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 25, cb.mat_ubo));
      cb.material_bindings = bindings;
      cb.binding_ids = ids;
      cb.resolve_sets = {};
      cb.preeval_sets = {};
      cb.vis_sets = {};
    }
  }

  void append_custom_bucket_bindings(RenderingServer *rs,
                                     TypedArray<Ref<RDUniform>> &list,
                                     const CustomBucketGpu &cb) const {
    update_custom_bucket_bindings(rs, cb);
    list.append_array(cb.material_bindings);
  }

  template <typename BuildSharedFn>
  RID get_custom_resolve_set_lazy(RenderingServer *rs, const CustomBucketGpu &cb,
                                  RID shader, RID base_set, RID vc_map_buf,
                                  RID vc_data_buf,
                                  BuildSharedFn &&get_shared) const {
    update_custom_bucket_bindings(rs, cb);
    size_t slot = cb.next_resolve_set;
    for (size_t i = 0; i < cb.resolve_sets.size(); ++i) {
      const auto &entry = cb.resolve_sets[i];
      if (base_set.is_valid() && entry.base_set == base_set &&
          entry.shader == shader && entry.vc_map_buf == vc_map_buf &&
          entry.vc_data_buf == vc_data_buf) {
        if (entry.uniform_set.is_valid() &&
            rd->uniform_set_is_valid(entry.uniform_set)) {
          return entry.uniform_set;
        }
        slot = i;
        break;
      }
    }
    TypedArray<Ref<RDUniform>> bindings = get_shared().duplicate();
    bindings.append_array(cb.material_bindings);
    const RID set = UniformSetCacheRD::get_cache(shader, 0, bindings);
    cb.resolve_sets[slot] = {base_set, shader, vc_map_buf, vc_data_buf, set};
    cb.next_resolve_set = (slot + 1) % cb.resolve_sets.size();
    return set;
  }

  template <typename BuildFn>
  RID get_custom_keyed_set(RenderingServer *rs, const CustomBucketGpu &cb,
                           std::array<CustomBucketGpu::KeyedSetEntry, 2> &cache,
                           size_t &next_slot, RID shader, RID k0, RID k1,
                           RID k2, RID k3, BuildFn &&build_shared) const {
    update_custom_bucket_bindings(rs, cb);
    size_t slot = next_slot;
    for (size_t i = 0; i < cache.size(); ++i) {
      const auto &e = cache[i];
      if (e.shader == shader && e.key0 == k0 && e.key1 == k1 && e.key2 == k2 &&
          e.key3 == k3) {
        if (e.uniform_set.is_valid() && rd->uniform_set_is_valid(e.uniform_set)) {
          return e.uniform_set;
        }
        slot = i;
        break;
      }
    }
    TypedArray<Ref<RDUniform>> bindings;
    build_shared(bindings);
    bindings.append_array(cb.material_bindings);
    const RID set = UniformSetCacheRD::get_cache(shader, 0, bindings);
    cache[slot] = {shader, k0, k1, k2, k3, set};
    next_slot = (slot + 1) % cache.size();
    return set;
  }

  void release() {
    for (uint64_t id : bound_rb_ids) {
      if (auto *rb = Object::cast_to<RenderSceneBuffersRD>(
              ObjectDB::get_instance(id))) {
        rb->set_flora_tile_vis_active(false, false);
        rb->set_flora_pass_callbacks(Callable(), Callable(), Callable());
      }
    }
    bound_rb_ids.clear();

    atlas.release();
    grass.release();
    wind_gi.release();

    if (rd) {
      auto free_safe = [&](RID &r) {
        if (r.is_valid()) {
          rd->free_rid(r);
          r = RID();
        }
      };

      for (auto &kv : shadow_pipelines) {
        if (kv.second.is_valid())
          rd->free_rid(kv.second);
      }
      shadow_pipelines.clear();
      for (auto &kv : shadow_cutout_pipelines) {
        if (kv.second.is_valid())
          rd->free_rid(kv.second);
      }
      shadow_cutout_pipelines.clear();
      for (auto &kv : vis_pipelines) {
        if (kv.second.is_valid())
          rd->free_rid(kv.second);
      }
      vis_pipelines.clear();
      for (auto &kv : resolve_pipelines) {
        if (kv.second.is_valid())
          rd->free_rid(kv.second);
      }
      resolve_pipelines.clear();
      for (auto &kv : translucent_pipelines) {
        if (kv.second.is_valid())
          rd->free_rid(kv.second);
      }
      translucent_pipelines.clear();
      bucket_set_cutout = {};
      bucket_set_opaque = {};
      shadow_opaque_set = {};
      shadow_cutout_set = {};
      vis_cluster_set = {};
      vis_cluster_vc_set = {};
      hiz_pre_set = {};
      rst_indirect_set = {};
      hiz_mip_sets[0] = {};
      hiz_mip_sets[1] = {};
      macro_cull_set = {};
      vis_grass_set = {};
      vis_shell_set = {};
      vis_voxel_set = {};
      vis_cutout_set = {};
      inst_cull_set = {};
      resolve_base_set = {};

      for (CustomBucketGpu &cb : custom_buckets) {
        free_safe(cb.mat_ubo);
        free_safe(cb.sh_vis_cluster);
        free_safe(cb.sh_vis_cutout);
        free_safe(cb.sh_vis_cutout_vc);
        for (RID &s : cb.sh_subpass) {
          free_safe(s);
        }
        for (RID &shader : cb.sh_batch_resolve) {
          free_safe(shader);
        }
        for (RID &s : cb.sh_subpass_vc) {
          free_safe(s);
        }
        free_safe(cb.pipe_preeval);
        free_safe(cb.sh_preeval);
        free_safe(cb.sh_subpass_msaa);
        free_safe(cb.sh_translucent);
        for (int v = 0; v < 2; ++v) {
          free_safe(cb.pipe_compute[v]);
          free_safe(cb.sh_compute[v]);
        }
      }
      custom_buckets.clear();
      free_safe(vert_cache_map_buf);
      free_safe(vert_cache_data_buf);
      free_safe(bucket_screen_bounds_buf);
      vert_cache_map_cap = 0u;
      vert_cache_data_slots_alloc = 0u;
      vert_cache_data_vec4s_alloc = 0u;
      vert_cache_active = false;
      vert_cache_dispatched = false;
      std::memset(cpu_bounce_lut, 0, sizeof(cpu_bounce_lut));
      cpu_bounce_write = 0u;
      cpu_bounce_slice = 0u;
      shadow_opaque_vertices = 0u;
      shadow_cutout_vertices = 0u;
      cached_atlas_tex_rid = RID();
      cached_atlas_min_margin = 0.65f / 256.0f;

      for (RID &m : hiz_mips) {
        free_safe(m);
      }
      free_safe(hiz_tex);
      free_safe(hiz_scratch_buf);

      free_safe(pipe_pre_hiz);
      free_safe(pipe_hiz_mip);
      free_safe(pipe_reset_indirect);
      free_safe(pipe_macro_cull);
      free_safe(pipe_inst_cull);
      free_safe(pipe_cluster_buckets);
      free_safe(sh_cluster_buckets);
      free_safe(opaque_buckets);
      opaque_bucket_capacity = 0;
      free_safe(bucket_vertex_count_buf);
      free_safe(cutout_buckets);
      cutout_bucket_capacity = 0;
      free_safe(pipe_tile_classify);
      free_safe(pipe_tile_compute_resolve[0]);
      free_safe(pipe_tile_compute_resolve[1]);

      free_safe(sh_pre_hiz);
      free_safe(sh_hiz_mip);
      free_safe(sh_reset_indirect);
      free_safe(sh_macro_cull);
      free_safe(sh_inst_cull);
      free_safe(sh_tile_classify);
      free_safe(sh_tile_compute_resolve[0]);
      free_safe(sh_tile_compute_resolve[1]);

      free_safe(sh_shadow_cluster);
      free_safe(sh_shadow_cutout);
      free_safe(sh_vis_cluster);
      free_safe(sh_vis_cluster_vc);
      free_safe(sh_vis_cutout);
      free_safe(sh_vis_grass);
      free_safe(sh_vis_shell);
      free_safe(sh_vis_voxel);
      for (RID &s : sh_subpass_resolve) {
        free_safe(s);
      }
      free_safe(sh_subpass_resolve_msaa);
      free_safe(sh_translucent_std);

      free_safe(shadow_receiver_mask_buf);
      free_safe(indirect_cmd_buf);
      free_safe(surviving_cells_buf);
      free_safe(surviving_grass_tiles_buf);
      free_safe(visible_shells_buf);
      free_safe(visible_work_buf);
      free_safe(visible_shadows_buf);
      free_safe(instance_anim_buf);
      free_safe(active_screen_tiles_buf);
      free_safe(cull_params_ubo);
      free_safe(resolve_params_ubo);

      free_safe(macro_cell_buf);
      free_safe(instance_buf);
      free_safe(species_table_buf);
      free_safe(cluster_header_buf);
      free_safe(cluster_geom_buf);
      free_safe(voxel_lookup_buf);
      free_safe(voxel_brick_buf);

      active_dir_shadow_tex = RID();
      current_rb_id = 0u;
      free_safe(sampler_nearest_clamp);
      free_safe(sampler_nearest_repeat);
      free_safe(sampler_linear_clamp);
      free_safe(fallback_depth_r32f);
      free_safe(fallback_white_2d);
      free_safe(fallback_black_2d);
      free_safe(fallback_transparent_2d);
      free_safe(fallback_normal_2d);
    }
    unregister_demand_readback_slot(readback_slot_id);
    readback_slot_id = 0u;
    has_any_translucent_clusters = false;
    has_std_translucent_mix = false;
    has_std_translucent_add = false;
    rd = nullptr;
    initialized = false;
  }
};

namespace {

struct SceneFloraSlot {
  uint64_t flora_id = 0;
  uint64_t world_env_id = 0;
};

std::mutex &flora_registry_mutex() {
  static auto &m = *new std::mutex();
  return m;
}

std::atomic<uint64_t> &flora_registry_epoch_counter() {
  static auto &e = *new std::atomic<uint64_t>(1u);
  return e;
}

std::unordered_map<uint64_t, SceneFloraSlot> &scene_flora_slots() {
  static auto &s = *new std::unordered_map<uint64_t, SceneFloraSlot>();
  return s;
}

std::unordered_map<const void *, Ref<FloraGpuScene>> &pending_world_flora() {
  static auto &p = *new std::unordered_map<const void *, Ref<FloraGpuScene>>();
  return p;
}

std::unordered_set<const void *> &attached_flora_worlds() {
  static auto &a = *new std::unordered_set<const void *>();
  return a;
}

void unregister_flora_instance(uint64_t flora_id) {
  std::lock_guard<std::mutex> lock(flora_registry_mutex());
  auto &slots = scene_flora_slots();
  bool changed = false;
  for (auto it = slots.begin(); it != slots.end();) {
    if (it->second.flora_id == flora_id ||
        ObjectDB::get_instance(it->first) == nullptr) {
      it = slots.erase(it);
      changed = true;
    } else {
      ++it;
    }
  }
  if (changed) {
    flora_registry_epoch_counter().fetch_add(1u, std::memory_order_release);
  }
}

Node3D *resolve_top_scene_node3d(Node3D *hint) {
  Node3D *cur = hint;
  while (cur) {
    auto *p3d = Object::cast_to<Node3D>(cur->get_parent());
    if (!p3d) {
      break;
    }
    cur = p3d;
  }
  return cur;
}

WorldEnvironment *find_world_environment_fast(Node *root) {
  if (!root || root->is_queued_for_deletion()) {
    return nullptr;
  }
  WorldEnvironment *fallback_bare = nullptr;
  auto accept_we = [&](Node *n) -> WorldEnvironment * {
    auto *we = Object::cast_to<WorldEnvironment>(n);
    if (!we) {
      return nullptr;
    }
    if (we->get_environment().is_valid()) {
      return we;
    }
    if (!fallback_bare) {
      fallback_bare = we;
    }
    return nullptr;
  };
  if (WorldEnvironment *we = accept_we(root)) {
    return we;
  }
  // Shallow 3-level pass first: covers DefaultWorldEnvironment on scene_root_3d,
  // WorldEnvironment on arena, and WorldEnvironment on arena/_layout without
  // touching thousands of .glb sub-meshes or physics colliders.
  const int c0 = root->get_child_count();
  for (int i = 0; i < c0; ++i) {
    Node *n1 = root->get_child(i);
    if (!n1 || n1->is_queued_for_deletion()) continue;
    if (WorldEnvironment *we = accept_we(n1)) return we;
  }
  for (int i = 0; i < c0; ++i) {
    Node *n1 = root->get_child(i);
    if (!n1 || n1->is_queued_for_deletion()) continue;
    const int c1 = n1->get_child_count();
    for (int j = 0; j < c1; ++j) {
      Node *n2 = n1->get_child(j);
      if (!n2 || n2->is_queued_for_deletion()) continue;
      if (WorldEnvironment *we = accept_we(n2)) return we;
      const int c2 = n2->get_child_count();
      for (int k = 0; k < c2; ++k) {
        Node *n3 = n2->get_child(k);
        if (n3 && !n3->is_queued_for_deletion()) {
          if (WorldEnvironment *we = accept_we(n3)) return we;
        }
      }
    }
  }
  // Pure C++ pointer stack fallback (no String::matchn wildcard or TypedArray),
  // pruning static geometry and physics collider subtrees that never host a
  // WorldEnvironment.
  std::vector<Node *> stack;
  stack.push_back(root);
  while (!stack.empty()) {
    Node *cur = stack.back();
    stack.pop_back();
    const int cn = cur->get_child_count();
    for (int i = cn - 1; i >= 0; --i) {
      Node *ch = cur->get_child(i);
      if (!ch || ch->is_queued_for_deletion()) continue;
      if (WorldEnvironment *we = accept_we(ch)) return we;
      if (is_collision_body_node(ch) ||
          Object::cast_to<GeometryInstance3D>(ch)) {
        continue;
      }
      if (ch->get_child_count() > 0) stack.push_back(ch);
    }
  }
  return fallback_bare;
}

Ref<FloraGpuScene> extract_compositor_flora(const Ref<Compositor> &comp) {
  if (comp.is_null()) {
    return {};
  }
  const Array effects = comp->get_compositor_effects();
  for (int i = 0; i < effects.size(); ++i) {
    Ref<CompositorEffect> eff = effects[i];
    if (auto *flora = Object::cast_to<FloraGpuScene>(eff.ptr())) {
      return Ref<FloraGpuScene>(flora);
    }
  }
  return {};
}

void bind_flora_to_world_env(WorldEnvironment *env_node,
                             const Ref<FloraGpuScene> &flora) {
  Ref<Compositor> comp = env_node->get_compositor();
  if (comp.is_null()) {
    comp.instantiate();
  }
  Ref<FloraMsaaPassEffect> bridge = flora->ensure_msaa_bridge();
  TypedArray<CompositorEffect> effects = comp->get_compositor_effects();
  bool has_flora = false;
  bool has_bridge = false;
  for (int i = 0; i < effects.size(); ++i) {
    Ref<CompositorEffect> eff = effects[i];
    if (eff.ptr() == flora.ptr()) {
      has_flora = true;
    } else if (eff.ptr() == bridge.ptr()) {
      has_bridge = true;
    }
  }
  if (!has_flora) {
    effects.push_back(flora);
  }
  if (!has_bridge && bridge.is_valid()) {
    effects.push_back(bridge);
  }
  if (!has_flora || !has_bridge) {
    comp->set_compositor_effects(effects);
    env_node->set_compositor(comp);
  }
  if (Viewport *vp = env_node->get_viewport()) {
    const bool use_msaa = (vp->get_msaa_3d() != Viewport::MSAA_DISABLED);
    flora->_sync_msaa_bridge_enabled(use_msaa);
  }
}

} // namespace

FloraMsaaPassEffect::FloraMsaaPassEffect() {
  set_effect_callback_type(EFFECT_CALLBACK_TYPE_PRE_TRANSPARENT);
  set_access_resolved_color(false);
  set_access_resolved_depth(false);
  set_enabled(false);
}

void FloraMsaaPassEffect::_render_callback(int32_t p_effect_callback_type,
                                           RenderData *p_render_data) {
  const uint64_t fid = flora_object_id_.load(std::memory_order_acquire);
  if (p_effect_callback_type != EFFECT_CALLBACK_TYPE_PRE_TRANSPARENT ||
      !p_render_data || fid == 0u) {
    return;
  }
  if (auto *flora = Object::cast_to<FloraGpuScene>(
          ObjectDB::get_instance(fid))) {
    flora->render_msaa_pre_transparent(p_render_data);
  }
}

FloraGpuScene::FloraGpuScene() : rt_(std::make_unique<Runtime>()) {
  set_effect_callback_type(EFFECT_CALLBACK_TYPE_PRE_OPAQUE);
  set_access_resolved_color(false);
  set_access_resolved_depth(false);
  set_enabled(true);
}

Ref<FloraMsaaPassEffect> FloraGpuScene::ensure_msaa_bridge() {
  if (msaa_bridge_.is_null()) {
    msaa_bridge_.instantiate();
    msaa_bridge_->set_owner_flora_id(get_instance_id());
    msaa_bridge_->set_enabled(msaa_bridge_enabled_.load());
  }
  return msaa_bridge_;
}

void FloraGpuScene::_sync_msaa_bridge_enabled(bool enabled) {
  msaa_bridge_enabled_.store(enabled);
  if (msaa_bridge_.is_valid()) {
    msaa_bridge_->set_enabled(enabled && draw_enabled_.load());
  }
}

FloraGpuScene::~FloraGpuScene() {
  unregister_flora_instance(get_instance_id());
  if (msaa_bridge_.is_valid()) {
    msaa_bridge_->set_owner_flora_id(0u);
    msaa_bridge_->set_enabled(false);
    msaa_bridge_.unref();
  }
  {
    std::lock_guard<std::mutex> lock(mutex_);
    retained_custom_textures_.clear();
    species_grass_covers_.clear();
  }
  if (!rt_) {
    return;
  }
  auto *rs = RenderingServer::get_singleton();
  const int64_t addr =
      static_cast<int64_t>(reinterpret_cast<uintptr_t>(rt_.release()));
  if (rs && rs->get_rendering_device()) {
    rs->call_on_render_thread(
        callable_mp_static(&FloraGpuScene::release_gpu_runtime).bind(addr));
  } else {
    release_gpu_runtime(addr);
  }
}

void FloraGpuScene::release_gpu_runtime(int64_t raw_ptr) {
  std::unique_ptr<Runtime> owned(
      reinterpret_cast<Runtime *>(static_cast<uintptr_t>(raw_ptr))); // NOLINT
  if (owned) {
    owned->release();
  }
}

void FloraGpuScene::_bind_methods() {
  ClassDB::bind_method(
      D_METHOD("_on_shadow_pass", "draw_list", "fb_format", "cascade_index",
               "rect", "proj", "transform", "zfar"),
      &FloraGpuScene::_on_shadow_pass);
  ClassDB::bind_method(D_METHOD("_on_subpass_vis", "draw_list", "fb_format",
                                "subpass", "render_data_obj"),
                       &FloraGpuScene::_on_subpass_vis);
  ClassDB::bind_method(
      D_METHOD("_on_subpass_resolve", "draw_list", "fb_format", "subpass",
               "render_data_obj", "defer_fog", "has_velocity", "mark_coverage"),
      &FloraGpuScene::_on_subpass_resolve, DEFVAL(false));
  ClassDB::bind_method(D_METHOD("_sync_msaa_bridge_enabled", "enabled"),
                       &FloraGpuScene::_sync_msaa_bridge_enabled);
  ClassDB::bind_method(
      D_METHOD("query_route_snapshot", "route_id", "camera_pos"),
      &FloraGpuScene::query_route_snapshot);
  ClassDB::bind_method(D_METHOD("runtime_stats"),
                       &FloraGpuScene::runtime_stats);
  ClassDB::bind_method(D_METHOD("set_desktop_tile_compute_enabled", "enabled"),
                       &FloraGpuScene::set_desktop_tile_compute_enabled);
  ClassDB::bind_method(D_METHOD("is_desktop_tile_compute_enabled"),
                       &FloraGpuScene::is_desktop_tile_compute_enabled);
  ClassDB::bind_method(D_METHOD("set_flora_draw_enabled", "enabled"),
                       &FloraGpuScene::set_flora_draw_enabled);
  ClassDB::bind_method(D_METHOD("is_flora_draw_enabled"),
                       &FloraGpuScene::is_flora_draw_enabled);
}

FloraMaterialAtlas &FloraGpuScene::material_atlas() { return rt_->atlas; }

uint8_t FloraGpuScene::register_custom_shader_bucket(
    const FloraCustomBucketDesc &desc) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!desc.dedup_key.empty()) {
    auto it = custom_bucket_by_key_.find(desc.dedup_key);
    if (it != custom_bucket_by_key_.end()) {
      return it->second;
    }
  }
  if (next_custom_bucket_id_ >= 127u) {
    return 0u;
  }
  const uint8_t id = next_custom_bucket_id_++;
  FloraCustomBucketDesc copy = desc;
  copy.bucket_id = id;
  for (FloraCustomTextureBinding &tb : copy.texture_uniforms) {
    if (tb.tex_ref.is_valid()) {
      retained_custom_textures_.push_back(tb.tex_ref);
      tb.tex_ref.unref();
    }
  }
  pending_custom_buckets_.push_back(std::move(copy));
  if (!desc.dedup_key.empty()) {
    custom_bucket_by_key_[desc.dedup_key] = id;
  }
  return id;
}

uint16_t FloraGpuScene::register_species(const std::string &cache_key,
                                         FloraBakedSpecies &&baked) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!cache_key.empty()) {
    auto it = species_by_key_.find(cache_key);
    if (it != species_by_key_.end()) {
      return it->second;
    }
  }
  const uint16_t id = static_cast<uint16_t>(species_meta_.size());
  uint32_t lod0_tris = 0u;
  for (uint32_t ci = 0u; ci < baked.header.lod0_cluster_count; ++ci) {
    const uint32_t idx = baked.header.lod0_cluster_offset + ci;
    if (idx < baked.clusters.headers.size()) {
      lod0_tris += (baked.clusters.headers[idx].index_offset_and_tris >> 24u) & 0xFFu;
    }
  }
  SpeciesMeta meta;
  meta.header = baked.header;
  meta.material = baked.material;
  meta.lod0_triangles = std::max(lod0_tris, 64u);
  meta.cache_key = cache_key;
  species_meta_.push_back(meta);
  for (const FloraSpeciesMaterialGpu &em : baked.extra_materials) {
    SpeciesMeta extra_meta = meta;
    extra_meta.material = em;
    species_meta_.push_back(extra_meta);
  }
  ++logical_species_count_;
  pending_species_.push_back(std::move(baked));
  if (!cache_key.empty()) {
    species_by_key_[cache_key] = id;
  }
  cpu_instances_dirty_ = true;
  return id;
}

bool FloraGpuScene::find_species(const std::string &cache_key,
                                 uint16_t &out_id) const {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = species_by_key_.find(cache_key);
  if (it == species_by_key_.end()) {
    return false;
  }
  out_id = it->second;
  return true;
}

bool FloraGpuScene::get_species_info(uint16_t species_id, Vec3 &out_min,
                                     Vec3 &out_max,
                                     uint32_t &out_lod0_tris) const {
  std::lock_guard<std::mutex> lock(mutex_);
  if (species_id >= species_meta_.size()) {
    return false;
  }
  const SpeciesMeta &m = species_meta_[species_id];
  out_min = {m.header.aabb_min[0], m.header.aabb_min[1], m.header.aabb_min[2]};
  out_max = {m.header.aabb_max[0], m.header.aabb_max[1], m.header.aabb_max[2]};
  out_lod0_tris = m.lod0_triangles;
  return true;
}

void FloraGpuScene::set_species_grass_cover(uint16_t species_id,
                                            FloraGrassCoverMask &&mask) {
  std::lock_guard<std::mutex> lock(mutex_);
  species_grass_covers_[species_id] = std::move(mask);
}

bool FloraGpuScene::get_species_grass_cover(
    uint16_t species_id, FloraGrassCoverMask &out_mask) const {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = species_grass_covers_.find(species_id);
  if (it == species_grass_covers_.end()) {
    return false;
  }
  out_mask = it->second;
  return true;
}

uint64_t FloraGpuScene::add_instance_field(
    const std::string &route_id, const std::vector<FloraRawInstance> &instances,
    uint32_t model_triangles, float thin_start_m, float thin_end_m,
    uint64_t owner_node_id, bool is_foliage, const std::string &model_hint,
    float cull_far_m) {
  std::lock_guard<std::mutex> lock(mutex_);
  const uint64_t handle = next_field_handle_++;
  FieldRecord rec;
  rec.handle = handle;
  rec.route.route_id = route_id;
  rec.route.canonical_count = static_cast<uint32_t>(instances.size());
  rec.route.model_triangles = model_triangles;
  rec.route.thin_start_m = thin_start_m;
  rec.route.thin_end_m = std::max(thin_end_m, thin_start_m + 1.0f);
  rec.route.cull_far_m = std::max(cull_far_m, 4.0f);
  rec.owner_node_id = owner_node_id;
  rec.is_foliage = is_foliage;
  rec.model_hint = model_hint;
  if (!instances.empty()) {
    rec.route.species_id = instances.front().species_id;
    Vec3 bmin = instances.front().world_pos;
    Vec3 bmax = instances.front().world_pos;
    Vec3 sum{0.0f, 0.0f, 0.0f};
    bool all_species_known = true;
    bool wb_has = false;
    Vec3 wb_min{0.0f, 0.0f, 0.0f};
    Vec3 wb_max{0.0f, 0.0f, 0.0f};
    for (const FloraRawInstance &inst : instances) {
      sum.x += inst.world_pos.x;
      sum.y += inst.world_pos.y;
      sum.z += inst.world_pos.z;
      bmin.x = std::min(bmin.x, inst.world_pos.x);
      bmin.y = std::min(bmin.y, inst.world_pos.y);
      bmin.z = std::min(bmin.z, inst.world_pos.z);
      bmax.x = std::max(bmax.x, inst.world_pos.x);
      bmax.y = std::max(bmax.y, inst.world_pos.y);
      bmax.z = std::max(bmax.z, inst.world_pos.z);

      if (inst.species_id < species_meta_.size()) {
        const FloraSpeciesHeaderGpu &hdr = species_meta_[inst.species_id].header;
        const float sc = std::clamp(inst.uniform_scale, 0.10f, 8.0f);
        const float sc_y =
            sc * std::clamp(inst.scale_y_ratio, 0.40f, 2.50f);
        const float max_ax =
            std::max(std::abs(hdr.aabb_min[0]), std::abs(hdr.aabb_max[0]));
        const float max_az =
            std::max(std::abs(hdr.aabb_min[2]), std::abs(hdr.aabb_max[2]));
        const float r_xz = std::sqrt(max_ax * max_ax + max_az * max_az) * sc;
        const float y0 = inst.world_pos.y + hdr.aabb_min[1] * sc_y;
        const float y1 = inst.world_pos.y + hdr.aabb_max[1] * sc_y;
        const float x0 = inst.world_pos.x - r_xz;
        const float x1 = inst.world_pos.x + r_xz;
        const float z0 = inst.world_pos.z - r_xz;
        const float z1 = inst.world_pos.z + r_xz;
        if (!wb_has) {
          wb_has = true;
          wb_min = {x0, y0, z0};
          wb_max = {x1, y1, z1};
        } else {
          wb_min.x = std::min(wb_min.x, x0);
          wb_min.y = std::min(wb_min.y, y0);
          wb_min.z = std::min(wb_min.z, z0);
          wb_max.x = std::max(wb_max.x, x1);
          wb_max.y = std::max(wb_max.y, y1);
          wb_max.z = std::max(wb_max.z, z1);
        }
      } else {
        all_species_known = false;
      }
    }
    if (all_species_known && wb_has) {
      rec.world_bounds_min = wb_min;
      rec.world_bounds_max = wb_max;
      rec.world_bounds_valid = true;
    }
    bmax.x = std::max(bmax.x, bmin.x + 1e-2f);
    bmax.y = std::max(bmax.y, bmin.y + 1e-2f);
    bmax.z = std::max(bmax.z, bmin.z + 1e-2f);
    rec.aabb_min = bmin;
    rec.aabb_max = bmax;

    const float inv = 1.0f / float(instances.size());
    rec.route.field_center = {sum.x * inv, sum.y * inv, sum.z * inv};
    float max_r = 0.0f;
    rec.compact_instances.reserve(instances.size());
    for (const FloraRawInstance &inst : instances) {
      float dx = inst.world_pos.x - rec.route.field_center.x;
      float dy = inst.world_pos.y - rec.route.field_center.y;
      float dz = inst.world_pos.z - rec.route.field_center.z;
      max_r = std::max(max_r, std::sqrt(dx * dx + dy * dy + dz * dz));
      if (std::fabs(inst.up_x) > 1e-4f || std::fabs(inst.up_z) > 1e-4f) {
        rec.compact_instances.push_back(pack_flora_instance_sloped(
            inst.world_pos, bmin, bmax, inst.yaw_radians, inst.up_x, inst.up_z,
            inst.uniform_scale, inst.tint_01, inst.species_id,
            inst.wind_phase_01, inst.cohort_rank, inst.scale_y_ratio));
      } else {
        rec.compact_instances.push_back(pack_flora_instance(
            inst.world_pos, bmin, bmax, inst.yaw_radians, inst.tilt_radians,
            inst.uniform_scale, inst.tint_01, inst.species_id,
            inst.wind_phase_01, inst.cohort_rank, inst.scale_y_ratio));
      }
    }
    rec.route.field_radius = max_r;
  }
  fields_[handle] = std::move(rec);
  cpu_instances_dirty_ = true;
  return handle;
}

bool FloraGpuScene::raycast_instances(const Vec3 &ray_origin,
                                      const Vec3 &ray_dir, float max_distance,
                                      FloraRaycastHit &out_hit) const {
  out_hit = FloraRaycastHit{};
  if (!draw_enabled_.load() || max_distance <= 0.0f) {
    return false;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  float best_t = max_distance;
  bool hit_any = false;
  constexpr float kTwoPi = 6.283185307179586f;

  auto test_single_compact = [&](const FloraInstanceGpu &ci, const Vec3 &wp,
                                 uint32_t ii, uint64_t owner_id, bool is_fol,
                                 bool is_ent, const std::string &r_id,
                                 const std::string &m_hint) {
    if (ci.species_id >= species_meta_.size()) {
      return;
    }
    const SpeciesMeta &sp = species_meta_[ci.species_id];
    const Vec3 sp_min{sp.header.aabb_min[0], sp.header.aabb_min[1],
                      sp.header.aabb_min[2]};
    const Vec3 sp_max{sp.header.aabb_max[0], sp.header.aabb_max[1],
                      sp.header.aabb_max[2]};
    if (sp_max.x <= sp_min.x && sp_max.y <= sp_min.y && sp_max.z <= sp_min.z) {
      return;
    }

    const float yaw = float(ci.yaw_tilt & 0xFFu) * (kTwoPi / 255.0f);
    const float sc_xz = std::max(flora_unpack_scale_u10(ci.scale_tint), 0.05f);
    const float sc_y = std::max(
        sc_xz * flora_unpack_scale_y_ratio_u6(ci.wind_and_rank >> 10u), 0.05f);
    const float inv_xz = 1.0f / sc_xz;
    const float inv_y = 1.0f / sc_y;
    const float cy = std::cos(yaw);
    const float sy = std::sin(yaw);

    const Vec3 ro_rel{(ray_origin.x - wp.x) * inv_xz,
                      (ray_origin.y - wp.y) * inv_y,
                      (ray_origin.z - wp.z) * inv_xz};
    const Vec3 local_o{ro_rel.x * cy + ro_rel.z * sy, ro_rel.y,
                       -ro_rel.x * sy + ro_rel.z * cy};
    const Vec3 local_d{(ray_dir.x * cy + ray_dir.z * sy) * inv_xz,
                       ray_dir.y * inv_y,
                       (-ray_dir.x * sy + ray_dir.z * cy) * inv_xz};

    float hit_t = best_t;
    Vec3 local_n{};
    if (!ray_aabb_slab(local_o, local_d, sp_min, sp_max, best_t, hit_t,
                       local_n)) {
      return;
    }

    best_t = hit_t;
    hit_any = true;
    out_hit.hit = true;
    out_hit.distance = hit_t;
    out_hit.world_pos = {ray_origin.x + ray_dir.x * hit_t,
                         ray_origin.y + ray_dir.y * hit_t,
                         ray_origin.z + ray_dir.z * hit_t};

    Vec3 wn{(local_n.x * cy - local_n.z * sy) * inv_xz, local_n.y * inv_y,
            (local_n.x * sy + local_n.z * cy) * inv_xz};
    const float wn_len = std::sqrt(wn.x * wn.x + wn.y * wn.y + wn.z * wn.z);
    if (wn_len > 1e-6f) {
      const float inv_l = 1.0f / wn_len;
      wn = {wn.x * inv_l, wn.y * inv_l, wn.z * inv_l};
    } else {
      wn = {0.0f, 1.0f, 0.0f};
    }
    if (wn.x * ray_dir.x + wn.y * ray_dir.y + wn.z * ray_dir.z > 0.0f) {
      wn = {-wn.x, -wn.y, -wn.z};
    }
    out_hit.world_normal = wn;

    out_hit.instance_world_pos = wp;
    out_hit.instance_yaw_rad = yaw;
    out_hit.instance_scale = sc_xz;

    bool w_init = false;
    Vec3 inst_min{};
    Vec3 inst_max{};
    for (int corner = 0; corner < 8; ++corner) {
      const float lx = ((corner & 1) ? sp_max.x : sp_min.x) * sc_xz;
      const float ly = ((corner & 2) ? sp_max.y : sp_min.y) * sc_y;
      const float lz = ((corner & 4) ? sp_max.z : sp_min.z) * sc_xz;
      const Vec3 cw{wp.x + (lx * cy - lz * sy), wp.y + ly,
                    wp.z + (lx * sy + lz * cy)};
      if (!w_init) {
        w_init = true;
        inst_min = cw;
        inst_max = cw;
      } else {
        inst_min.x = std::min(inst_min.x, cw.x);
        inst_min.y = std::min(inst_min.y, cw.y);
        inst_min.z = std::min(inst_min.z, cw.z);
        inst_max.x = std::max(inst_max.x, cw.x);
        inst_max.y = std::max(inst_max.y, cw.y);
        inst_max.z = std::max(inst_max.z, cw.z);
      }
    }
    out_hit.world_aabb_min = inst_min;
    out_hit.world_aabb_max = inst_max;

    out_hit.instance_index = ii;
    out_hit.species_id = ci.species_id;
    out_hit.owner_node_id = owner_id;
    out_hit.is_foliage = is_fol;
    out_hit.is_entity_instance = is_ent;
    out_hit.route_id = r_id;
    out_hit.model_hint = !m_hint.empty() ? m_hint : sp.cache_key;
  };

  for (const auto &kv : fields_) {
    const FieldRecord &rec = kv.second;
    if (rec.compact_instances.empty()) {
      continue;
    }
    if (rec.world_bounds_valid) {
      float dummy_t = best_t;
      Vec3 dummy_n{};
      if (!ray_aabb_slab(ray_origin, ray_dir, rec.world_bounds_min,
                         rec.world_bounds_max, best_t, dummy_t, dummy_n)) {
        continue;
      }
    }
    for (uint32_t ii = 0u; ii < rec.compact_instances.size(); ++ii) {
      const FloraInstanceGpu &ci = rec.compact_instances[ii];
      const Vec3 wp = unpack_field_instance_pos(ci, rec.aabb_min, rec.aabb_max);
      test_single_compact(ci, wp, ii, rec.owner_node_id, rec.is_foliage, false,
                          rec.route.route_id, rec.model_hint);
    }
  }

  for (const auto &kv : entities_) {
    const EntityRecord &er = kv.second;
    if (!er.visible || er.parts.empty()) {
      continue;
    }
    if (er.world_bounds_valid) {
      float dummy_t = best_t;
      Vec3 dummy_n{};
      if (!ray_aabb_slab(ray_origin, ray_dir, er.world_bounds_min,
                         er.world_bounds_max, best_t, dummy_t, dummy_n)) {
        continue;
      }
    }
    for (uint32_t pi = 0u; pi < er.parts.size(); ++pi) {
      const EntityPartCompact &pt = er.parts[pi];
      if (!pt.has_transform) {
        continue;
      }
      test_single_compact(pt.compact, pt.world_pos, pi, er.owner_node_id, false,
                          true, {}, er.model_hint);
    }
  }

  return hit_any;
}

void FloraGpuScene::remove_instance_field(uint64_t field_handle) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (fields_.erase(field_handle) > 0u) {
    cpu_instances_dirty_ = true;
  }
}

void FloraGpuScene::clear_all_fields() {
  std::lock_guard<std::mutex> lock(mutex_);
  fields_.clear();
  entities_.clear();
  pending_entity_ids_.clear();
  has_pending_entities_.store(false, std::memory_order_release);
  stat_entity_instances_.store(0u, std::memory_order_relaxed);
  cpu_instances_dirty_ = true;
}

void FloraGpuScene::stage_entity_visual(uint64_t owner_node_id,
                                        std::vector<FloraEntityPart> &&parts,
                                        float cull_far_m,
                                        const std::string &model_hint) {
  if (owner_node_id == 0u || parts.empty()) {
    return;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  EntityRecord rec;
  rec.owner_node_id = owner_node_id;
  rec.cull_far_m = std::max(cull_far_m, 16.0f);
  rec.model_hint = model_hint;
  rec.visible = true;
  rec.parts.reserve(parts.size());
  for (const FloraEntityPart &src : parts) {
    EntityPartCompact dst;
    dst.species_id = src.species_id;
    dst.mesh_instance_id = src.mesh_instance_id;
    dst.fallback_local_xform = src.fallback_local_xform;
    dst.model_triangles = src.model_triangles;
    rec.parts.push_back(dst);
  }
  entities_[owner_node_id] = std::move(rec);
  pending_entity_ids_.push_back(owner_node_id);
  has_pending_entities_.store(true, std::memory_order_release);
}

void FloraGpuScene::sync_pending_entity_nodes() {
  if (!has_pending_entities_.load(std::memory_order_acquire)) {
    return;
  }

  struct PendingSnapshot {
    uint64_t owner_id = 0u;
    std::vector<EntityPartCompact> parts;
  };
  std::vector<PendingSnapshot> work;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (pending_entity_ids_.empty()) {
      has_pending_entities_.store(false, std::memory_order_release);
      return;
    }
    std::vector<uint64_t> ids;
    ids.swap(pending_entity_ids_);
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    work.reserve(ids.size());
    for (uint64_t id : ids) {
      auto it = entities_.find(id);
      if (it != entities_.end()) {
        work.push_back({id, it->second.parts});
      }
    }
  }

  struct ResolvedEntity {
    uint64_t owner_id = 0u;
    bool dead = false;
    bool still_pending = false;
    bool visible = true;
    std::vector<EntityPartCompact> parts;
    std::vector<std::pair<float, float>> scales;
  };
  std::vector<ResolvedEntity> resolved;
  resolved.reserve(work.size());

  for (PendingSnapshot &item : work) {
    ResolvedEntity res;
    res.owner_id = item.owner_id;
    auto *owner = Object::cast_to<Node3D>(ObjectDB::get_instance(item.owner_id));
    if (!owner || owner->is_queued_for_deletion()) {
      res.dead = true;
      resolved.push_back(std::move(res));
      continue;
    }
    if (!owner->is_inside_tree()) {
      res.still_pending = true;
      resolved.push_back(std::move(res));
      continue;
    }
    owner->set_meta("_ange_flora_committed", true);
    res.visible = owner->is_visible_in_tree();
    const Transform3D owner_wx = owner->get_global_transform();
    res.parts = std::move(item.parts);
    res.scales.reserve(res.parts.size());
    for (size_t pi = 0u; pi < res.parts.size(); ++pi) {
      EntityPartCompact &pt = res.parts[pi];
      auto *mi = Object::cast_to<Node3D>(
          ObjectDB::get_instance(pt.mesh_instance_id));
      Transform3D wx = owner_wx * pt.fallback_local_xform;
      if (mi && mi->is_inside_tree()) {
        wx = mi->get_global_transform();
        Node3D *cur = Object::cast_to<Node3D>(mi->get_parent());
        while (cur && cur != owner) {
          if (!cur->is_visible()) {
            res.visible = false;
            break;
          }
          cur = Object::cast_to<Node3D>(cur->get_parent());
        }
      }
      float sc_xz = 1.0f;
      float sc_y = 1.0f;
      pack_world_transform_to_compact(
          wx, pt.species_id, item.owner_id ^ uint64_t(pi * 0x9E3779B9ull),
          pt.world_pos, pt.compact, sc_xz, sc_y);
      pt.has_transform = true;
      res.scales.push_back({sc_xz, sc_y});
    }
    resolved.push_back(std::move(res));
  }

  {
    std::lock_guard<std::mutex> lock(mutex_);
    bool dirty = false;
    for (ResolvedEntity &res : resolved) {
      if (res.dead) {
        if (entities_.erase(res.owner_id) > 0u) {
          dirty = true;
        }
        continue;
      }
      if (res.still_pending) {
        pending_entity_ids_.push_back(res.owner_id);
        continue;
      }
      auto it = entities_.find(res.owner_id);
      if (it == entities_.end()) {
        continue;
      }
      EntityRecord &er = it->second;
      er.visible = res.visible;
      er.parts = std::move(res.parts);
      bool wb_has = false;
      Vec3 wb_min{}, wb_max{};
      for (size_t pi = 0u; pi < er.parts.size(); ++pi) {
        const EntityPartCompact &pt = er.parts[pi];
        if (pt.species_id < species_meta_.size()) {
          const FloraSpeciesHeaderGpu &hdr =
              species_meta_[pt.species_id].header;
          const float sc_xz = res.scales[pi].first;
          const float sc_y = res.scales[pi].second;
          const float max_ax =
              std::max(std::abs(hdr.aabb_min[0]), std::abs(hdr.aabb_max[0]));
          const float max_az =
              std::max(std::abs(hdr.aabb_min[2]), std::abs(hdr.aabb_max[2]));
          const float r_xz = std::sqrt(max_ax * max_ax + max_az * max_az) * sc_xz;
          const Vec3 p0{pt.world_pos.x - r_xz,
                        pt.world_pos.y + hdr.aabb_min[1] * sc_y,
                        pt.world_pos.z - r_xz};
          const Vec3 p1{pt.world_pos.x + r_xz,
                        pt.world_pos.y + hdr.aabb_max[1] * sc_y,
                        pt.world_pos.z + r_xz};
          if (!wb_has) {
            wb_has = true;
            wb_min = p0;
            wb_max = p1;
          } else {
            wb_min.x = std::min(wb_min.x, p0.x);
            wb_min.y = std::min(wb_min.y, p0.y);
            wb_min.z = std::min(wb_min.z, p0.z);
            wb_max.x = std::max(wb_max.x, p1.x);
            wb_max.y = std::max(wb_max.y, p1.y);
            wb_max.z = std::max(wb_max.z, p1.z);
          }
        }
      }
      er.world_bounds_valid = wb_has;
      er.world_bounds_min = wb_min;
      er.world_bounds_max = wb_max;
      dirty = true;
    }
    has_pending_entities_.store(!pending_entity_ids_.empty(),
                                std::memory_order_release);
    if (dirty) {
      cpu_instances_dirty_ = true;
    }
  }
}

void FloraGpuScene::refresh_entity_node(Node3D *owner_node) {
  if (!owner_node || owner_node->is_queued_for_deletion() ||
      !owner_node->is_inside_tree()) {
    return;
  }
  const uint64_t owner_id = owner_node->get_instance_id();
  std::vector<EntityPartCompact> parts_copy;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = entities_.find(owner_id);
    if (it == entities_.end()) {
      return;
    }
    parts_copy = it->second.parts;
  }
  owner_node->set_meta("_ange_flora_committed", true);
  bool vis = owner_node->is_visible_in_tree();
  const Transform3D owner_wx = owner_node->get_global_transform();
  std::vector<std::pair<float, float>> scales;
  scales.reserve(parts_copy.size());
  for (size_t pi = 0u; pi < parts_copy.size(); ++pi) {
    EntityPartCompact &pt = parts_copy[pi];
    auto *mi = Object::cast_to<Node3D>(
        ObjectDB::get_instance(pt.mesh_instance_id));
    Transform3D wx = owner_wx * pt.fallback_local_xform;
    if (mi && mi->is_inside_tree()) {
      wx = mi->get_global_transform();
      Node3D *cur = Object::cast_to<Node3D>(mi->get_parent());
      while (cur && cur != owner_node) {
        if (!cur->is_visible()) {
          vis = false;
          break;
        }
        cur = Object::cast_to<Node3D>(cur->get_parent());
      }
    }
    float sc_xz = 1.0f;
    float sc_y = 1.0f;
    pack_world_transform_to_compact(
        wx, pt.species_id, owner_id ^ uint64_t(pi * 0x9E3779B9ull),
        pt.world_pos, pt.compact, sc_xz, sc_y);
    pt.has_transform = true;
    scales.push_back({sc_xz, sc_y});
  }

  std::lock_guard<std::mutex> lock(mutex_);
  auto it = entities_.find(owner_id);
  if (it == entities_.end()) {
    return;
  }
  EntityRecord &er = it->second;
  bool changed = (er.visible != vis) || (er.parts.size() != parts_copy.size());
  if (!changed) {
    for (size_t pi = 0u; pi < parts_copy.size(); ++pi) {
      const EntityPartCompact &a = er.parts[pi];
      const EntityPartCompact &b = parts_copy[pi];
      if (!a.has_transform ||
          std::fabs(a.world_pos.x - b.world_pos.x) > 1e-4f ||
          std::fabs(a.world_pos.y - b.world_pos.y) > 1e-4f ||
          std::fabs(a.world_pos.z - b.world_pos.z) > 1e-4f ||
          a.compact.yaw_tilt != b.compact.yaw_tilt ||
          a.compact.scale_tint != b.compact.scale_tint ||
          a.compact.wind_and_rank != b.compact.wind_and_rank) {
        changed = true;
        break;
      }
    }
  }
  if (!changed) {
    return;
  }
  er.visible = vis;
  er.parts = std::move(parts_copy);
  bool wb_has = false;
  Vec3 wb_min{}, wb_max{};
  for (size_t pi = 0u; pi < er.parts.size(); ++pi) {
    const EntityPartCompact &pt = er.parts[pi];
    if (pt.species_id < species_meta_.size()) {
      const FloraSpeciesHeaderGpu &hdr = species_meta_[pt.species_id].header;
      const float sc_xz = scales[pi].first;
      const float sc_y = scales[pi].second;
      const float max_ax =
          std::max(std::abs(hdr.aabb_min[0]), std::abs(hdr.aabb_max[0]));
      const float max_az =
          std::max(std::abs(hdr.aabb_min[2]), std::abs(hdr.aabb_max[2]));
      const float r_xz = std::sqrt(max_ax * max_ax + max_az * max_az) * sc_xz;
      const Vec3 p0{pt.world_pos.x - r_xz,
                    pt.world_pos.y + hdr.aabb_min[1] * sc_y,
                    pt.world_pos.z - r_xz};
      const Vec3 p1{pt.world_pos.x + r_xz,
                    pt.world_pos.y + hdr.aabb_max[1] * sc_y,
                    pt.world_pos.z + r_xz};
      if (!wb_has) {
        wb_has = true;
        wb_min = p0;
        wb_max = p1;
      } else {
        wb_min.x = std::min(wb_min.x, p0.x);
        wb_min.y = std::min(wb_min.y, p0.y);
        wb_min.z = std::min(wb_min.z, p0.z);
        wb_max.x = std::max(wb_max.x, p1.x);
        wb_max.y = std::max(wb_max.y, p1.y);
        wb_max.z = std::max(wb_max.z, p1.z);
      }
    }
  }
  er.world_bounds_valid = wb_has;
  er.world_bounds_min = wb_min;
  er.world_bounds_max = wb_max;
  cpu_instances_dirty_ = true;
}

void FloraGpuScene::set_entity_instance_visible(uint64_t owner_node_id,
                                                bool visible) {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = entities_.find(owner_node_id);
  if (it != entities_.end() && it->second.visible != visible) {
    it->second.visible = visible;
    cpu_instances_dirty_ = true;
  }
}

void FloraGpuScene::remove_entity_instance(uint64_t owner_node_id) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (entities_.erase(owner_node_id) > 0u) {
    cpu_instances_dirty_ = true;
  }
}

void FloraGpuScene::configure_grass_field(
    const Ref<Image> &height_img, const Ref<Image> &mask_img,
    const Ref<Image> &rvt_albedo_img, const FloraGrassTerrainBinding &binding) {
  std::lock_guard<std::mutex> lock(mutex_);
  pending_grass_.dirty = true;
  pending_grass_.clear = false;
  pending_grass_.height_img = height_img;
  pending_grass_.mask_img = mask_img;
  pending_grass_.rvt_img = rvt_albedo_img;
  pending_grass_.binding = binding;
  pending_grass_.binding.active = true;
  cpu_instances_dirty_ = true;
}

void FloraGpuScene::clear_grass_field() {
  std::lock_guard<std::mutex> lock(mutex_);
  pending_grass_ = PendingGrassUpload{};
  pending_grass_.dirty = true;
  pending_grass_.clear = true;
  cpu_instances_dirty_ = true;
}

void FloraGpuScene::update_terrain_rvt(const TerrainRvtGpuSnapshot &snapshot) {
  std::lock_guard<std::mutex> lock(mutex_);
  terrain_rvt_ = snapshot;
}

void FloraGpuScene::clear_terrain_rvt() {
  std::lock_guard<std::mutex> lock(mutex_);
  terrain_rvt_ = TerrainRvtGpuSnapshot{};
}

void FloraGpuScene::set_tone_map_frame(const Vector2 &origin_xz,
                                       const Vector2 &span_xz,
                                       uint16_t default_tone_layer) {
  if (std::fabs(span_xz.x) < 1e-3f || std::fabs(span_xz.y) < 1e-3f) {
    return;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  tone_map_state_.origin_x = origin_xz.x;
  tone_map_state_.origin_z = origin_xz.y;
  tone_map_state_.inv_span_x = 1.0f / span_xz.x;
  tone_map_state_.inv_span_z = 1.0f / span_xz.y;
  if (default_tone_layer != kFloraInvalidTexLayer) {
    tone_map_state_.default_layer = default_tone_layer;
  }
}

void FloraGpuScene::update_lighting_and_wind(
    const Vector3 &sun_dir, const Vector3 &sun_color, float sun_energy,
    const Vector3 &sky_ambient, const Vector3 &fog_color, float fog_density,
    const Vector2 &wind_dir_xz, float wind_speed, float gust_strength,
    const std::vector<FloraInteractorState> &interactors,
    float shadow_max_dist) {
  std::lock_guard<std::mutex> lock(mutex_);
  env_state_.sun_dir = sun_dir.normalized();
  env_state_.sun_color = sun_color;
  env_state_.sun_energy = std::max(sun_energy, 0.0f);
  env_state_.sky_ambient = sky_ambient;
  env_state_.fog_color = fog_color;
  env_state_.fog_density = std::max(fog_density, 0.0f);
  env_state_.wind_dir_xz = wind_dir_xz;
  env_state_.wind_speed = std::max(wind_speed, 0.0f);
  env_state_.gust_strength = std::clamp(gust_strength, 0.0f, 2.0f);
  env_state_.shadow_max_dist = std::clamp(shadow_max_dist, 24.0f, 200.0f);
  env_state_.interactors = interactors;
}

void FloraGpuScene::set_local_lights(
    const std::vector<FloraLocalLightDesc> &lights) {
  std::lock_guard<std::mutex> lock(mutex_);
  local_lights_ = lights;
}

void FloraGpuScene::sync_local_lights_from_scene(Node3D *scene_root,
                                                 bool allow_point_lights,
                                                 bool allow_spot_lights) {
  std::vector<uint64_t> ids;
  collect_flora_local_light_nodes(scene_root, ids);
  std::vector<FloraLocalLightDesc> active;
  active.reserve(ids.size());
  for (uint64_t id : ids) {
    auto *ln = Object::cast_to<Node3D>(ObjectDB::get_instance(id));
    if (!ln || ln->is_queued_for_deletion() || !ln->is_visible_in_tree()) {
      continue;
    }
    bool is_spot = false;
    FloraLocalLightDesc desc = extract_flora_local_light_desc(ln, is_spot);
    if ((is_spot ? !allow_spot_lights : !allow_point_lights) ||
        desc.range <= 1e-3f ||
        desc.linear_color_energy.length_squared() <= 1e-8f) {
      continue;
    }
    active.push_back(desc);
  }
  set_local_lights(active);
}

void FloraGpuScene::set_desktop_tile_compute_enabled(bool enabled) {
  desktop_tile_compute_.store(enabled);
}

void FloraGpuScene::set_flora_draw_enabled(bool enabled) {
  draw_enabled_.store(enabled);
  set_enabled(enabled);
  if (msaa_bridge_.is_valid()) {
    msaa_bridge_->set_enabled(enabled && msaa_bridge_enabled_.load());
  }
}

Dictionary FloraGpuScene::query_route_snapshot(const String &route_id,
                                               const Vector3 &camera_pos) const {
  std::lock_guard<std::mutex> lock(mutex_);
  Dictionary snap;
  snap["found"] = false;
  const std::string want = route_id.utf8().get_data();

  uint64_t canonical = 0u;
  uint64_t visible = 0u;
  uint64_t rendered_tris = 0u;
  uint32_t model_tris = 0u;
  float thin_start = 45.0f;
  float thin_end = 180.0f;
  uint32_t lod0_cnt = 0u;
  uint32_t lod1_cnt = 0u;
  uint32_t voxel_cnt = 0u;

  bool matched = false;
  for (const auto &kv : fields_) {
    const FieldRecord &rec = kv.second;
    if (!want.empty() && rec.route.route_id != want) {
      continue;
    }
    matched = true;
    canonical += rec.compact_instances.size();
    model_tris = std::max(model_tris, rec.route.model_triangles);
    thin_start = rec.route.thin_start_m;
    thin_end = rec.route.thin_end_m;
    const float cull_far = rec.route.cull_far_m;
    const float drop_amt =
        (thin_start >= cull_far - 0.5f) ? 0.0f : 0.72f;

    for (const FloraInstanceGpu &inst : rec.compact_instances) {
      const Vec3 wp =
          unpack_field_instance_pos(inst, rec.aabb_min, rec.aabb_max);
      const float dx = wp.x - camera_pos.x;
      const float dy = wp.y - camera_pos.y;
      const float dz = wp.z - camera_pos.z;
      const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);

      float keep_prob = 1.0f;
      if (drop_amt > 1e-4f && dist > thin_start) {
        float t = std::clamp(
            (dist - thin_start) / std::max(thin_end - thin_start, 1.0f), 0.0f,
            1.0f);
        keep_prob = 1.0f - drop_amt * t * t;
      }
      const uint16_t cohort_rank =
          static_cast<uint16_t>((inst.wind_and_rank >> 16u) & 0xFFFFu);
      const float rank_01 = float(cohort_rank) / 65535.0f;
      if (dist > cull_far || rank_01 > keep_prob) {
        continue;
      }
      visible++;
      if (dist < 32.0f) {
        lod0_cnt++;
        rendered_tris += std::max<uint32_t>(model_tris, 64u);
      } else if (dist < 80.0f) {
        lod1_cnt++;
        rendered_tris += std::max<uint32_t>((model_tris * 45u) / 100u, 32u);
      } else {
        voxel_cnt++;
        rendered_tris += 12u; // 12-Tri SGGX Voxel Hull!
      }
    }
  }

  if (!matched) {
    return snap;
  }
  snap["found"] = true;
  snap["route_id"] = route_id;
  snap["canonical_count"] = static_cast<int64_t>(canonical);
  snap["visible_count"] = static_cast<int64_t>(visible);
  snap["model_triangles"] = static_cast<int64_t>(model_tris);
  snap["rendered_triangles"] = static_cast<int64_t>(rendered_tris);
  snap["thin_start_m"] = thin_start;
  snap["thin_end_m"] = thin_end;
  snap["lod0_count"] = static_cast<int64_t>(lod0_cnt);
  snap["lod1_count"] = static_cast<int64_t>(lod1_cnt);
  snap["voxel_count"] = static_cast<int64_t>(voxel_cnt);
  return snap;
}

Dictionary FloraGpuScene::runtime_stats() const {
  Dictionary d;
  d["macro_cells"] = static_cast<int64_t>(stat_macro_cells_.load());
  d["instances"] = static_cast<int64_t>(stat_instances_.load());
  d["entity_instances"] = static_cast<int64_t>(stat_entity_instances_.load());
  d["species"] = static_cast<int64_t>(stat_species_.load());
  d["clusters"] = static_cast<int64_t>(stat_clusters_.load());
  d["voxel_bricks"] = static_cast<int64_t>(stat_voxel_bricks_.load());
  d["desktop_tile_compute"] = desktop_tile_compute_.load();
  d["draw_enabled"] = draw_enabled_.load();
  if (rt_) {
    d["cap_surviving_cells"] = static_cast<int64_t>(rt_->cap_surviving_cells);
    d["cap_surviving_instances"] =
        static_cast<int64_t>(rt_->cap_surviving_instances);
    d["cap_opaque_clusters"] = static_cast<int64_t>(rt_->cap_opaque_clusters);
    d["cap_voxels"] = static_cast<int64_t>(rt_->cap_voxels);
    d["cap_woody_cutouts"] = static_cast<int64_t>(rt_->cap_woody_cutouts);
    d["cap_grass_cutouts"] = static_cast<int64_t>(rt_->cap_grass_cutouts);
    d["queue_resizes"] = static_cast<int64_t>(
        rt_->queue_resize_count.load(std::memory_order_relaxed));
    if (rt_->readback_state) {
      d["demand_opaque_clusters"] = static_cast<int64_t>(
          rt_->readback_state->latest_demand[kDemandOpaqueClusters].load(
              std::memory_order_relaxed));
      d["demand_woody_cutouts"] = static_cast<int64_t>(
          rt_->readback_state->latest_demand[kDemandWoodyCutouts].load(
              std::memory_order_relaxed));
      d["demand_grass_cutouts"] = static_cast<int64_t>(
          rt_->readback_state->latest_demand[kDemandGrassCutouts].load(
              std::memory_order_relaxed));
      d["demand_shadow_opaque"] = static_cast<int64_t>(
          rt_->readback_state->latest_demand[kDemandShadowOpaque].load(
              std::memory_order_relaxed));
      d["demand_shadow_cutout"] = static_cast<int64_t>(
          rt_->readback_state->latest_demand[kDemandShadowCutout].load(
              std::memory_order_relaxed));
      d["demand_translucent"] = static_cast<int64_t>(
          rt_->readback_state->latest_demand[kDemandTranslucent].load(
              std::memory_order_relaxed));
    }
    d["shadow_cascade_mask"] =
        static_cast<int64_t>(rt_->last_shadow_cascade_mask);
  }
  return d;
}

void FloraGpuScene::rebuild_packed_scene_locked() {
  if (!rt_) {
    return;
  }

  // 1. Drain newly baked species directly into GPU SSBOs and immediately free
  //    their CPU cluster/vertex/triangle/voxel arrays (0 bytes retained on CPU!).
  if (!pending_species_.empty() && rt_->rd) {
    // If dummy placeholder buffers were created before the first real species,
    // reset them so real species start cleanly at index 0.
    if (rt_->gpu_species_count == 0u && rt_->species_table_buf.is_valid()) {
      for (RID *r : {&rt_->species_table_buf, &rt_->cluster_header_buf,
                     &rt_->cluster_geom_buf, &rt_->voxel_lookup_buf,
                     &rt_->voxel_brick_buf}) {
        if (r->is_valid()) {
          rt_->rd->free_rid(*r);
          *r = RID();
        }
      }
    }

    std::vector<FloraSpeciesRecordGpu> add_species;
    std::vector<FloraClusterHeaderGpu> add_clusters;
    std::vector<uint32_t> add_geom_words;
    std::vector<uint32_t> add_lookup_u32;
    std::vector<SggxVoxelBrickGpu> add_bricks;

    const auto previous_vertex_counts = rt_->bucket_vertex_counts;
    add_species.reserve(pending_species_.size());

    for (FloraBakedSpecies &sp : pending_species_) {
      const uint32_t sp_global_slot0 =
          rt_->gpu_species_count + static_cast<uint32_t>(add_species.size());
      const uint32_t cl_base =
          rt_->gpu_cluster_count + static_cast<uint32_t>(add_clusters.size());
      const bool sp_has_ext_array =
          (sp.clusters.ext_vertex_words.size() ==
           sp.clusters.vertices.size() * 2u);
      std::unordered_map<uint64_t, uint32_t> vofs_word_map;
      vofs_word_map.reserve(sp.clusters.headers.size());
      for (const FloraClusterHeaderGpu &ch : sp.clusters.headers) {
        const bool cl_ext =
            sp_has_ext_array &&
            ((ch.flags_and_lod & kFloraClusterFlagExtendedVertex) != 0u);
        const uint64_t map_key =
            (uint64_t(ch.vertex_offset) << 1u) | (cl_ext ? 1ull : 0ull);
        if (vofs_word_map.find(map_key) != vofs_word_map.end()) {
          continue;
        }
        const uint32_t gpu_word_ofs =
            rt_->gpu_geom_word_count +
            static_cast<uint32_t>(add_geom_words.size());
        vofs_word_map[map_key] = gpu_word_ofs;
        const uint32_t v0 = ch.vertex_offset;
        const uint32_t v_end = std::min<uint32_t>(
            v0 + kFloraClusterMaxVertices,
            static_cast<uint32_t>(sp.clusters.vertices.size()));
        for (uint32_t vi = v0; vi < v0 + kFloraClusterMaxVertices; ++vi) {
          uint32_t base4[4] = {0u, 0u, 0u, 0u};
          if (vi < v_end) {
            std::memcpy(base4, &sp.clusters.vertices[vi], sizeof(base4));
          }
          add_geom_words.insert(add_geom_words.end(), base4, base4 + 4);
          if (cl_ext) {
            const uint32_t ew0 =
                (vi < v_end)
                    ? sp.clusters.ext_vertex_words[size_t(vi) * 2u + 0u]
                    : 0xFFFFFFFFu;
            const uint32_t ew1 =
                (vi < v_end)
                    ? sp.clusters.ext_vertex_words[size_t(vi) * 2u + 1u]
                    : 0u;
            add_geom_words.push_back(ew0);
            add_geom_words.push_back(ew1);
          }
        }
      }
      const uint32_t sp_tri_word_base =
          rt_->gpu_geom_word_count + static_cast<uint32_t>(add_geom_words.size());
      add_geom_words.insert(add_geom_words.end(),
                            sp.clusters.packed_triangles.begin(),
                            sp.clusters.packed_triangles.end());

      const uint32_t brick_base =
          rt_->gpu_voxel_brick_count + static_cast<uint32_t>(add_bricks.size());
      const uint32_t lookup_u16_base =
          (rt_->gpu_voxel_lookup_u32_count +
           static_cast<uint32_t>(add_lookup_u32.size())) *
          2u;

      FloraSpeciesHeaderGpu hdr = sp.header;
      hdr.lod0_cluster_offset += cl_base;
      hdr.lod1_cluster_offset += cl_base;
      hdr.shadow_cluster_offset += cl_base;
      hdr.voxel_brick_offset =
          (brick_base & 0xFFFFu) | ((lookup_u16_base & 0xFFFFu) << 16u);
      add_species.push_back({hdr, sp.material});
      for (const FloraSpeciesMaterialGpu &em : sp.extra_materials) {
        add_species.push_back({FloraSpeciesHeaderGpu{}, em});
      }

      const uint32_t max_local_slot =
          static_cast<uint32_t>(sp.extra_materials.size());
      for (FloraClusterHeaderGpu ch : sp.clusters.headers) {
        const bool cl_ext =
            sp_has_ext_array &&
            ((ch.flags_and_lod & kFloraClusterFlagExtendedVertex) != 0u);
        if (!cl_ext) {
          ch.flags_and_lod &= ~kFloraClusterFlagExtendedVertex;
        }
        const uint64_t map_key =
            (uint64_t(ch.vertex_offset) << 1u) | (cl_ext ? 1ull : 0ull);
        ch.vertex_offset = vofs_word_map[map_key];
        const uint32_t local_tri_ofs = ch.index_offset_and_tris & 0xFFFFFFu;
        const uint32_t tri_cnt = (ch.index_offset_and_tris >> 24u) & 0xFFu;
        ch.index_offset_and_tris =
            ((local_tri_ofs + sp_tri_word_base) & 0xFFFFFFu) | (tri_cnt << 24u);
        const uint32_t local_mat_slot = ch.material_and_cutout & 0xFFFFu;
        const uint32_t global_mat_slot =
            sp_global_slot0 + std::min(local_mat_slot, max_local_slot);
        ch.material_and_cutout =
            (ch.material_and_cutout & 0xFFFF0000u) | (global_mat_slot & 0xFFFFu);
        if ((ch.flags_and_lod & kFloraClusterFlagTranslucent) != 0u) {
          rt_->has_any_translucent_clusters = true;
          const uint32_t cl_bkt = (ch.material_and_cutout >> 16u) & 0x7Fu;
          if (cl_bkt == 0u) {
            if ((ch.flags_and_lod & kFloraClusterFlagAdditive) != 0u) {
              rt_->has_std_translucent_add = true;
            } else {
              rt_->has_std_translucent_mix = true;
            }
            rt_->ensure_std_translucent_shader();
          }
        }
        const uint32_t bucket = (ch.material_and_cutout >> 16u) & 0x7Fu;
        if (tri_cnt != 0u && bucket != 0u) {
          FloraResolveBatchFeatures &features = rt_->bucket_resolve_features[bucket];
          if (global_mat_slot > 0xffffu) {
            // The GPU indexes the low 16 bits, so local material metadata is ambiguous.
            features.seen_enabled = features.seen_disabled = FloraResolveBatchFeatures::all;
          } else {
            const uint32_t slot = std::min(local_mat_slot, max_local_slot);
            const auto &material = slot == 0u ? sp.material : sp.extra_materials[slot - 1u];
            const uint32_t layers = material.tex_and_flags[0];
            const bool grass = (material.tex_and_flags[1] & 0xffu) == 1u;
            uint8_t bits = 0u;
            if ((layers & 0xffffu) != kFloraInvalidTexLayer) {
              bits |= FloraHasAlbedoLayer;
            }
            if ((layers >> 16u) != kFloraInvalidTexLayer && !grass) {
              bits |= FloraHasNormalLayer;
            }
            if (ch.flags_and_lod & kFloraClusterFlagClampUv) {
              bits |= FloraClampUV;
            }
            if (ch.flags_and_lod & kFloraClusterFlagTranslucent) {
              bits |= FloraHasAlpha;
            }
            const float blend = float((material.tex_and_flags[1] >> 8u) & 0xffu) * (1.0f / 255.0f);
            if (blend > kFloraRvtSampleMin || grass) {
              bits |= FloraSamplesTerrain;
            }
            if (blend >= kFloraRvtDominantMin) {
              bits |= FloraDominantTerrain;
            }
            features.observe(bits);
          }
        }
        if (tri_cnt != 0u && !cl_ext) {
          rt_->bucket_has_compact_vertices[bucket] = true;
        }
        rt_->bucket_vertex_counts[bucket] =
            std::max(rt_->bucket_vertex_counts[bucket], tri_cnt * 3u);
        rt_->shadow_opaque_vertices =
            std::max(rt_->shadow_opaque_vertices, tri_cnt * 3u);
        if ((ch.flags_and_lod & (kFloraClusterFlagAlphaCutout |
                                 kFloraClusterFlagDitherAlpha)) != 0u) {
          rt_->shadow_cutout_vertices =
              std::max(rt_->shadow_cutout_vertices, tri_cnt * 3u);
        }
        add_clusters.push_back(ch);
      }

      std::vector<uint16_t> &lk = sp.voxel_bricks.brick_lookup;
      if ((lk.size() & 1u) != 0u) {
        lk.push_back(0xFFFFu);
      }
      for (size_t i = 0; i < lk.size(); i += 2u) {
        add_lookup_u32.push_back(uint32_t(lk[i]) |
                                 (uint32_t(lk[i + 1u]) << 16u));
      }
      add_bricks.insert(add_bricks.end(), sp.voxel_bricks.bricks.begin(),
                        sp.voxel_bricks.bricks.end());

      // Release per-species CPU vectors immediately after staging.
      sp = FloraBakedSpecies{};
    }
    std::vector<FloraBakedSpecies>().swap(pending_species_);
    if (rt_->bucket_vertex_counts != previous_vertex_counts) {
      rt_->rd->buffer_update(rt_->bucket_vertex_count_buf, 0,
                             sizeof(rt_->bucket_vertex_counts),
                             struct_to_pba(rt_->bucket_vertex_counts));
    }

    append_to_gpu_ssbo(rt_->rd, rt_->species_table_buf, rt_->gpu_species_count,
                       add_species);
    append_to_gpu_ssbo(rt_->rd, rt_->cluster_header_buf, rt_->gpu_cluster_count,
                       add_clusters);
    append_to_gpu_ssbo(rt_->rd, rt_->cluster_geom_buf, rt_->gpu_geom_word_count,
                       add_geom_words);
    append_to_gpu_ssbo(rt_->rd, rt_->voxel_lookup_buf,
                       rt_->gpu_voxel_lookup_u32_count, add_lookup_u32);
    append_to_gpu_ssbo(rt_->rd, rt_->voxel_brick_buf,
                       rt_->gpu_voxel_brick_count, add_bricks);

    stat_species_.store(logical_species_count_);
    stat_clusters_.store(rt_->gpu_cluster_count);
    stat_voxel_bricks_.store(rt_->gpu_voxel_brick_count);
  }

  if (!cpu_instances_dirty_) {
    return;
  }

  // 2. Spatial bucketing into 32m x 32m world-space Macro-Cells from 16B compact records.
  active_thin_profiles_.fill({320.0f, 321.0f, 320.0f, 0.0f});
  active_thin_profile_count_ = 0u;
  max_cull_far_m_ = 320.0f;

  auto resolve_thin_profile = [&](const FloraRouteMetadata &rt_meta) -> uint8_t {
    const float ts = rt_meta.thin_start_m;
    const float te = std::max(rt_meta.thin_end_m, ts + 1.0f);
    const float cf = std::max(rt_meta.cull_far_m, 4.0f);
    const float drop = (ts >= cf - 0.5f) ? 0.0f : 0.72f;
    max_cull_far_m_ = std::max(max_cull_far_m_, cf);

    for (uint32_t pi = 0u; pi < active_thin_profile_count_; ++pi) {
      const ThinningProfile &p = active_thin_profiles_[pi];
      if (std::fabs(p.thin_start_m - ts) <= 0.5f &&
          std::fabs(p.thin_end_m - te) <= 0.5f &&
          std::fabs(p.cull_far_m - cf) <= 0.5f &&
          std::fabs(p.drop_amount - drop) <= 0.02f) {
        return static_cast<uint8_t>(pi);
      }
    }
    if (active_thin_profile_count_ < 16u) {
      const uint8_t idx = static_cast<uint8_t>(active_thin_profile_count_++);
      active_thin_profiles_[idx] = {ts, te, cf, drop};
      return idx;
    }
    uint8_t best_idx = 0u;
    float best_err = 1e30f;
    for (uint32_t pi = 0u; pi < 16u; ++pi) {
      const ThinningProfile &p = active_thin_profiles_[pi];
      const float err = std::fabs(p.thin_start_m - ts) +
                        std::fabs(p.thin_end_m - te) +
                        std::fabs(p.cull_far_m - cf) * 1.5f;
      if (err < best_err) {
        best_err = err;
        best_idx = static_cast<uint8_t>(pi);
      }
    }
    return best_idx;
  };

  struct CellInstRef {
    const FloraInstanceGpu *inst = nullptr;
    uint8_t thin_profile = 0u;
    Vec3 world_pos{};
  };
  struct CellBuild {
    int32_t cx = 0;
    int32_t cz = 0;
    float min_y = 1e9f;
    float max_y = -1e9f;
    bool has_grass = false;
    std::vector<CellInstRef> insts;
  };
  auto pack_cell_key = [](int32_t cx, int32_t cz) -> int64_t {
    return (int64_t(cx) << 32) | uint32_t(cz);
  };
  std::unordered_map<int64_t, CellBuild> cell_map;

  const FloraGrassTerrainBinding &gb =
      pending_grass_.dirty ? pending_grass_.binding : rt_->grass.binding();
  const bool grass_active = !pending_grass_.clear && gb.active;

  if (grass_active) {
    const int32_t gx0 = static_cast<int32_t>(
        std::floor(gb.terrain_min_xz.x / float(kFloraMacroCellMeters)));
    const int32_t gz0 = static_cast<int32_t>(
        std::floor(gb.terrain_min_xz.y / float(kFloraMacroCellMeters)));
    const int32_t gx1 = static_cast<int32_t>(std::floor(
        (gb.terrain_min_xz.x + gb.terrain_size_xz.x) /
        float(kFloraMacroCellMeters)));
    const int32_t gz1 = static_cast<int32_t>(std::floor(
        (gb.terrain_min_xz.y + gb.terrain_size_xz.y) /
        float(kFloraMacroCellMeters)));
    for (int32_t cz = gz0; cz <= gz1; ++cz) {
      for (int32_t cx = gx0; cx <= gx1; ++cx) {
        CellBuild &cb = cell_map[pack_cell_key(cx, cz)];
        cb.cx = cx;
        cb.cz = cz;
        cb.has_grass = true;
        cb.min_y = std::min(cb.min_y, gb.height_min - 0.5f);
        cb.max_y =
            std::max(cb.max_y, gb.height_min + gb.height_range + 1.0f);
      }
    }
  }

  uint64_t total_woody_insts = 0u;
  uint64_t total_grass_insts = 0u;
  uint64_t total_est_opaque_cl = 0u;
  uint64_t total_est_woody_cu = 0u;
  uint64_t total_est_grass_cu = 0u;

  auto insert_compact_inst = [&](const FloraInstanceGpu &ci, const Vec3 &wp,
                                 uint8_t prof_id) {
    const int32_t cx =
        static_cast<int32_t>(std::floor(wp.x / float(kFloraMacroCellMeters)));
    const int32_t cz =
        static_cast<int32_t>(std::floor(wp.z / float(kFloraMacroCellMeters)));
    CellBuild &cb = cell_map[pack_cell_key(cx, cz)];
    cb.cx = cx;
    cb.cz = cz;
    const float sc_xz = flora_unpack_scale_u10(ci.scale_tint);
    const float sc_y =
        sc_xz * flora_unpack_scale_y_ratio_u6(ci.wind_and_rank >> 10u);
    float sp_h0 = -0.5f;
    float sp_h1 = 8.0f;
    if (ci.species_id < species_meta_.size()) {
      const SpeciesMeta &sm = species_meta_[ci.species_id];
      sp_h0 = std::min(sm.header.aabb_min[1] * sc_y, 0.0f) - 0.5f;
      sp_h1 = std::max(sm.header.aabb_max[1] * sc_y, 1.0f) + 0.5f;
      const uint32_t shade_m = sm.material.tex_and_flags[1] & 0xFFu;
      const uint32_t cl_cnt = std::max(sm.header.lod0_cluster_count, 1u);
      if (shade_m == FLORA_SHADE_TERRAIN_GRASS) {
        ++total_grass_insts;
        total_est_grass_cu += cl_cnt;
      } else {
        ++total_woody_insts;
        total_est_woody_cu += cl_cnt;
        total_est_opaque_cl += std::max(cl_cnt >> 1u, 1u);
      }
    }
    cb.min_y = std::min(cb.min_y, wp.y + sp_h0);
    cb.max_y = std::max(cb.max_y, wp.y + sp_h1);
    cb.insts.push_back({&ci, prof_id, wp});
  };

  for (const auto &kv : fields_) {
    const FieldRecord &rec = kv.second;
    const uint8_t prof_id = resolve_thin_profile(rec.route);
    for (uint32_t ii = 0u; ii < rec.compact_instances.size(); ++ii) {
      const FloraInstanceGpu &ci = rec.compact_instances[ii];
      const Vec3 wp = unpack_field_instance_pos(ci, rec.aabb_min, rec.aabb_max);
      insert_compact_inst(ci, wp, prof_id);
    }
  }

  uint32_t active_entity_parts = 0u;
  for (const auto &kv : entities_) {
    const EntityRecord &er = kv.second;
    if (!er.visible || er.parts.empty()) {
      continue;
    }
    FloraRouteMetadata er_route{};
    er_route.thin_start_m = er.cull_far_m;
    er_route.thin_end_m = er.cull_far_m + 1.0f;
    er_route.cull_far_m = er.cull_far_m;
    const uint8_t prof_id = resolve_thin_profile(er_route);
    for (const EntityPartCompact &pt : er.parts) {
      if (!pt.has_transform) {
        continue;
      }
      insert_compact_inst(pt.compact, pt.world_pos, prof_id);
      ++active_entity_parts;
    }
  }
  stat_entity_instances_.store(active_entity_parts, std::memory_order_release);

  std::vector<int64_t> sorted_keys;
  sorted_keys.reserve(cell_map.size());
  for (const auto &kv : cell_map) {
    sorted_keys.push_back(kv.first);
  }
  std::sort(sorted_keys.begin(), sorted_keys.end());

  rt_->packed_cells.clear();
  rt_->packed_instances.clear();
  rt_->packed_cells.reserve(sorted_keys.size());

  for (int64_t key : sorted_keys) {
    CellBuild &cb = cell_map[key];
    const float x0 = float(cb.cx) * float(kFloraMacroCellMeters);
    const float z0 = float(cb.cz) * float(kFloraMacroCellMeters);
    const float x1 = x0 + float(kFloraMacroCellMeters);
    const float z1 = z0 + float(kFloraMacroCellMeters);
    const float y0 = (cb.min_y <= cb.max_y) ? cb.min_y : -1.0f;
    const float y1 = (cb.min_y <= cb.max_y) ? std::max(cb.max_y, y0 + 1.0f) : 4.0f;
    const float inv_x = 1.0f / std::max(x1 - x0, 1e-4f);
    const float inv_y = 1.0f / std::max(y1 - y0, 1e-4f);
    const float inv_z = 1.0f / std::max(z1 - z0, 1e-4f);

    uint32_t tall_trees = 0u;
    for (const CellInstRef &ref : cb.insts) {
      const FloraInstanceGpu &ci = *ref.inst;
      if (ci.species_id < species_meta_.size()) {
        const float sc_xz = flora_unpack_scale_u10(ci.scale_tint);
        const float sc_y =
            sc_xz * flora_unpack_scale_y_ratio_u6(ci.wind_and_rank >> 10u);
        if (species_meta_[ci.species_id].header.aabb_max[1] * sc_y >= 6.0f) {
          ++tall_trees;
        }
      }
    }
    const bool has_shell = tall_trees >= 36u;

    if (cb.insts.empty()) {
      FloraMacroCellGpu mc{};
      mc.aabb_min[0] = x0;
      mc.aabb_min[1] = y0;
      mc.aabb_min[2] = z0;
      mc.instance_offset = static_cast<uint32_t>(rt_->packed_instances.size());
      mc.aabb_max[0] = x1;
      mc.aabb_max[1] = y1;
      mc.aabb_max[2] = z1;
      mc.count_and_flags = (cb.has_grass ? (1u << 24u) : 0u);
      rt_->packed_cells.push_back(mc);
      continue;
    }

    std::stable_sort(cb.insts.begin(), cb.insts.end(),
                     [](const CellInstRef &a, const CellInstRef &b) {
                       return a.thin_profile < b.thin_profile;
                     });

    bool first_subcell = true;
    size_t run_begin = 0u;
    while (run_begin < cb.insts.size()) {
      const uint8_t prof = cb.insts[run_begin].thin_profile;
      size_t run_end = run_begin + 1u;
      while (run_end < cb.insts.size() &&
             cb.insts[run_end].thin_profile == prof) {
        ++run_end;
      }
      const uint32_t cnt = std::min<uint32_t>(
          static_cast<uint32_t>(run_end - run_begin), 0xFFFFFFu);

      FloraMacroCellGpu mc{};
      mc.aabb_min[0] = x0;
      mc.aabb_min[1] = y0;
      mc.aabb_min[2] = z0;
      mc.instance_offset = static_cast<uint32_t>(rt_->packed_instances.size());
      mc.aabb_max[0] = x1;
      mc.aabb_max[1] = y1;
      mc.aabb_max[2] = z1;
      mc.count_and_flags =
          cnt | ((first_subcell && cb.has_grass) ? (1u << 24u) : 0u) |
          ((first_subcell && has_shell) ? (1u << 25u) : 0u) |
          (uint32_t(prof & 0xFu) << 26u);
      rt_->packed_cells.push_back(mc);
      first_subcell = false;

      for (uint32_t i = 0u; i < cnt; ++i) {
        const CellInstRef &ref = cb.insts[run_begin + i];
        FloraInstanceGpu out = *ref.inst;
        out.pos_x = flora_float_to_unorm16((ref.world_pos.x - x0) * inv_x);
        out.pos_y = flora_float_to_unorm16((ref.world_pos.y - y0) * inv_y);
        out.pos_z = flora_float_to_unorm16((ref.world_pos.z - z0) * inv_z);
        rt_->packed_instances.push_back(out);
      }
      run_begin = run_end;
    }
  }

  stat_macro_cells_.store(static_cast<uint32_t>(rt_->packed_cells.size()));
  stat_instances_.store(static_cast<uint32_t>(rt_->packed_instances.size()));

  // Update scene-aware baseline capacities so dense worlds pre-size on Frame 0.
  const uint32_t n_cells = static_cast<uint32_t>(rt_->packed_cells.size());
  const uint64_t total_insts = total_woody_insts + total_grass_insts;
  rt_->base_surviving_cells = clamp_pow2_u32(
      n_cells + 128u, kMinSurvivingCells, kHardMaxSurvivingCells);
  rt_->base_surviving_instances = clamp_pow2_u32(
      static_cast<uint32_t>(std::min<uint64_t>(total_insts / 2u + 1024u, 524288u)),
      kMinSurvivingInstances, 524288u);
  rt_->base_opaque_clusters = clamp_pow2_u32(
      static_cast<uint32_t>(std::min<uint64_t>(total_est_opaque_cl / 3u, 262144u)),
      kMinOpaqueClusters, 262144u);
  rt_->base_voxels = clamp_pow2_u32(
      static_cast<uint32_t>(std::min<uint64_t>(total_woody_insts / 2u, kHardMaxVisibleVoxels)),
      kMinVisibleVoxels, kHardMaxVisibleVoxels);
  rt_->base_woody_cutouts = clamp_pow2_u32(
      static_cast<uint32_t>(std::min<uint64_t>(total_est_woody_cu / 3u, 524288u)),
      kMinWoodyCutouts, 524288u);
  rt_->base_grass_cutouts = clamp_pow2_u32(
      static_cast<uint32_t>(std::min<uint64_t>(total_est_grass_cu / 3u, 524288u)),
      kMinGrassCutouts, 524288u);
  rt_->base_shadows_op_per_casc = clamp_pow2_u32(
      static_cast<uint32_t>(std::min<uint64_t>(total_est_opaque_cl / 4u, 32768u)),
      kMinShadowsPerCascade, 32768u);
  rt_->base_shadows_cu_per_casc = clamp_pow2_u32(
      static_cast<uint32_t>(std::min<uint64_t>(total_est_woody_cu / 4u, 32768u)),
      kMinCutoutShadowsPerCascade, 32768u);

  rt_->gpu_instances_dirty = true;
  cpu_instances_dirty_ = false;
}

void FloraGpuScene::_render_callback(int32_t p_effect_callback_type,
                                     RenderData *p_render_data) {
  if (p_effect_callback_type != EFFECT_CALLBACK_TYPE_PRE_OPAQUE ||
      !p_render_data || !rt_) {
    return;
  }

  auto *rb = Object::cast_to<RenderSceneBuffersRD>(
      p_render_data->get_render_scene_buffers().ptr());
  auto *scene = p_render_data->get_render_scene_data();
  if (!rb || !scene) {
    return;
  }

  if (!draw_enabled_.load()) {
    rb->set_flora_tile_vis_active(false, false);
    return;
  }

  auto *rs = RenderingServer::get_singleton();
  RD *rd = rs ? rs->get_rendering_device() : nullptr;
  if (!rt_->ensure_initialized(rd)) {
    rb->set_flora_tile_vis_active(false, false);
    return;
  }

  EnvState env_copy;
  std::vector<FloraLocalLightDesc> local_lights_copy;
  TerrainRvtGpuSnapshot rvt_copy;
  ToneMapState tone_map_copy;
  std::vector<FloraCustomBucketDesc> pending_custom_copy;
  std::array<ThinningProfile, 16> thin_profiles_copy{};
  float max_cull_far_copy = 320.0f;
  uint32_t cell_count = 0u;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (pending_grass_.dirty) {
      if (pending_grass_.clear) {
        rt_->grass.clear_terrain_maps();
      } else {
        rt_->grass.upload_terrain_maps(pending_grass_.height_img,
                                       pending_grass_.mask_img,
                                       pending_grass_.rvt_img,
                                       pending_grass_.binding);
      }
      // Drop CPU Image references immediately after GPU texture upload!
      pending_grass_.height_img.unref();
      pending_grass_.mask_img.unref();
      pending_grass_.rvt_img.unref();
      pending_grass_.dirty = false;
    }
    rebuild_packed_scene_locked();
    rt_->sync_gpu_instance_buffers();
    if (!pending_custom_buckets_.empty()) {
      pending_custom_copy.swap(pending_custom_buckets_);
    }
    env_copy = env_state_;
    local_lights_copy = local_lights_;
    rvt_copy = terrain_rvt_;
    tone_map_copy = tone_map_state_;
    thin_profiles_copy = active_thin_profiles_;
    max_cull_far_copy = max_cull_far_m_;
    cell_count = rt_->gpu_cell_count;
  }

  rt_->atlas.sync_gpu();
  rt_->compile_pending_custom_buckets(pending_custom_copy);
  rt_->ensure_work_buffers_capacity();
  rt_->ensure_vertex_cache_buffers();
  rt_->vert_cache_dispatched = false;

  if (cell_count == 0u && !rt_->grass.is_active()) {
    rb->set_flora_tile_vis_active(false, false);
    return;
  }

  // Update live Terrain RVT snapshot & UBO on the render thread outside open
  // compute lists so both grass AND .glb trees/shrubs sample live 6-ring RVT!
  rt_->grass.update_rvt_state(rvt_copy);

  const Vector2i internal_size = rb->get_internal_size();
  if (internal_size.x <= 0 || internal_size.y <= 0) {
    return;
  }

  const uint64_t rb_id = rb->get_instance_id();
  if (std::find(rt_->bound_rb_ids.begin(), rt_->bound_rb_ids.end(), rb_id) ==
      rt_->bound_rb_ids.end()) {
    rt_->bound_rb_ids.push_back(rb_id);
  }
  const bool use_msaa =
      (rb->get_msaa_3d() != RenderingServer::VIEWPORT_MSAA_DISABLED);
  if (use_msaa != msaa_bridge_enabled_.load()) {
    msaa_bridge_enabled_.store(use_msaa);
    call_deferred("_sync_msaa_bridge_enabled", use_msaa);
  }
  if (use_msaa) {
    // Godot's single-sample FloraTileVis subpass skips MSAA viewports (FloraTileVis::is_supported
    // checks !p_use_msaa and valid vis/resolve callbacks); keep flora_tile_vis_active=true with
    // only the shadow callback bound so RenderForwardMobile::_render_shadow_end still invokes
    // _on_shadow_pass under MSAA, while FloraMsaaPassEffect handles PRE_TRANSPARENT shading.
    // Ensure MSAA color & depth survive Render Opaque -> PRE_TRANSPARENT on TBDR Metal/Vulkan.
    const RID color_msaa = rb->get_color_layer(0, true);
    if (color_msaa.is_valid()) {
      rd->texture_set_discardable(color_msaa, false);
    }
    const RID depth_msaa = rb->get_depth_layer(0, true);
    if (depth_msaa.is_valid()) {
      rd->texture_set_discardable(depth_msaa, false);
    }
    rb->set_flora_tile_vis_active(true, false);
    rb->set_flora_pass_callbacks(Callable(this, "_on_shadow_pass"), Callable(),
                                 Callable());
  } else {
    rb->set_flora_tile_vis_active(true, desktop_tile_compute_.load());
    rb->set_flora_pass_callbacks(
        Callable(this, "_on_shadow_pass"), Callable(this, "_on_subpass_vis"),
        Callable(this, "_on_subpass_resolve"));
    if (rb->has_method("set_flora_coverage_resolve_callback")) {
      rb->call("set_flora_coverage_resolve_callback", Callable(this, "_on_subpass_resolve").bind(true));
    }
  }

  rt_->ensure_hiz_pyramid(internal_size);

  // Camera & temporal matrices.
  const Transform3D cam_xform = scene->get_cam_transform();
  const Projection view_mat = transform_to_projection(cam_xform.affine_inverse());
  const Projection jittered_proj = scene->get_view_projection(0);
  const Projection curr_vp = jittered_proj * view_mat;

  // Strip sub-pixel jitter from columns[2][0..1] for unjittered motion vectors.
  Projection unjit_proj = jittered_proj;
  unjit_proj[2][0] = 0.0f;
  unjit_proj[2][1] = 0.0f;
  const Projection curr_unjit_vp = unjit_proj * view_mat;

  if (!rt_->has_history_vp) {
    rt_->prev_view_proj = curr_vp;
    rt_->prev_unjittered_vp = curr_unjit_vp;
  }
  rt_->curr_view_proj = curr_vp;
  rt_->curr_unjittered_vp = curr_unjit_vp;
  rt_->curr_cam_pos = cam_xform.origin;

  const float now_sec =
      float(Time::get_singleton()->get_ticks_usec()) * 1e-6f;
  const float dt_sec =
      rt_->has_history_vp ? std::clamp(now_sec - rt_->last_time_sec, 0.001f, 0.1f)
                          : (1.0f / 60.0f);
  rt_->prev_time_sec = rt_->has_history_vp ? rt_->last_time_sec : now_sec;
  rt_->last_time_sec = now_sec;

  // Approximate light-space orthographic projection around camera if shadow pass
  // has not fired yet.
  if (!rt_->has_sun_vp) {
    Vector3 L = env_copy.sun_dir.normalized();
    if (L.length_squared() < 1e-4f) {
      L = Vector3(0.35f, 0.82f, 0.45f).normalized();
    }
    Vector3 up = (std::fabs(L.y) > 0.95f) ? Vector3(0.0f, 0.0f, 1.0f)
                                          : Vector3(0.0f, 1.0f, 0.0f);
    Transform3D light_xf = Transform3D().looking_at(-L, up);
    light_xf.origin = cam_xform.origin + L * 80.0f;
    Projection ortho = Projection::create_orthogonal(-64.0f, 64.0f, -64.0f,
                                                     64.0f, 1.0f, 220.0f);
    rt_->latest_sun_vp = Projection::create_depth_correction(false) * ortho *
                         transform_to_projection(light_xf.affine_inverse());
  }

  // Match Godot Forward Mobile's luminance_multiplier: 2.0 for UNORM RGB10A2, 1.0 for float HDR.
  float lum_mult = 1.0f;
  {
    const RID color_1x = rb->get_color_layer(0, false);
    if (color_1x.is_valid()) {
      Ref<RDTextureFormat> cfmt = rd->texture_get_format(color_1x);
      if (cfmt.is_valid() &&
          cfmt->get_format() == RD::DATA_FORMAT_A2B10G10R10_UNORM_PACK32) {
        lum_mult = 2.0f;
      }
    }
  }

  // Update ResolveParamsUbo once per frame before Subpass 2 / Compute Resolve.
  {
    const auto scale_mode = rb->get_scaling_3d_mode();
    const bool has_temporal_aa =
        rb->get_use_taa() ||
        scale_mode == RenderingServer::VIEWPORT_SCALING_3D_MODE_FSR2 ||
        scale_mode ==
            RenderingServer::VIEWPORT_SCALING_3D_MODE_METALFX_TEMPORAL ||
        scale_mode == RenderingServer::VIEWPORT_SCALING_3D_MODE_TAAU;
    const float frame_mod =
        has_temporal_aa
            ? float(Engine::get_singleton()
                        ? (Engine::get_singleton()->get_frames_drawn() & 63)
                        : 0)
            : 0.0f;
    rt_->curr_frame_mod = frame_mod;
    Vector2 wdir = env_copy.wind_dir_xz;
    if (wdir.length_squared() < 1e-6f) {
      wdir = Vector2(0.8f, 0.6f);
    } else {
      wdir = wdir.normalized();
    }
    const float wind_strength_rad =
        (env_copy.wind_speed > 0.01f)
            ? std::clamp((0.06f + env_copy.gust_strength * 0.14f) *
                             std::min(env_copy.wind_speed * 0.45f, 1.8f),
                         0.0f, 0.38f)
            : 0.0f;
    rt_->curr_wind_params[0] = wdir.x;
    rt_->curr_wind_params[1] = wdir.y;
    rt_->curr_wind_params[2] = env_copy.wind_speed;
    rt_->curr_wind_params[3] = wind_strength_rad;

    ResolveParamsUboData ubo{};
    store_projection_col_major(curr_vp, ubo.curr_view_proj);
    store_projection_col_major(curr_unjit_vp, ubo.curr_unjittered_vp);
    store_projection_col_major(rt_->prev_unjittered_vp, ubo.prev_unjittered_vp);
    store_projection_col_major(view_mat, ubo.view_matrix);
    store_projection_col_major(transform_to_projection(cam_xform),
                               ubo.inv_view_matrix);
    store_projection_col_major(unjit_proj, ubo.proj_matrix);

    rt_->current_rb_id = rb_id;
    rt_->pending_shadow_cascade_mask = 0u;
    ubo.prev_time_and_flags[0] = rt_->prev_time_sec;
    ubo.prev_time_and_flags[3] = lum_mult;
    rt_->sync_shadow_cascades_to_resolve_ubo(
        rb, rt_->last_shadow_cascade_mask, ubo);

    ubo.viewport_and_inv[0] = float(internal_size.x);
    ubo.viewport_and_inv[1] = float(internal_size.y);
    ubo.viewport_and_inv[2] = 1.0f / float(internal_size.x);
    ubo.viewport_and_inv[3] = 1.0f / float(internal_size.y);

    ubo.cam_pos_and_time[0] = cam_xform.origin.x;
    ubo.cam_pos_and_time[1] = cam_xform.origin.y;
    ubo.cam_pos_and_time[2] = cam_xform.origin.z;
    ubo.cam_pos_and_time[3] = now_sec;

    ubo.sun_dir_and_energy[0] = env_copy.sun_dir.x;
    ubo.sun_dir_and_energy[1] = env_copy.sun_dir.y;
    ubo.sun_dir_and_energy[2] = env_copy.sun_dir.z;
    ubo.sun_dir_and_energy[3] = env_copy.sun_energy;

    const float bounce_base_y =
        rt_->grass.is_active() ? rt_->grass.binding().height_min
                               : (cam_xform.origin.y - 8.0f);
    ubo.sun_color_and_base_y[0] = env_copy.sun_color.x;
    ubo.sun_color_and_base_y[1] = env_copy.sun_color.y;
    ubo.sun_color_and_base_y[2] = env_copy.sun_color.z;
    ubo.sun_color_and_base_y[3] = bounce_base_y;

    ubo.sky_ambient[0] = env_copy.sky_ambient.x;
    ubo.sky_ambient[1] = env_copy.sky_ambient.y;
    ubo.sky_ambient[2] = env_copy.sky_ambient.z;
    ubo.sky_ambient[3] = frame_mod;

    ubo.fog_color_and_density[0] = env_copy.fog_color.x;
    ubo.fog_color_and_density[1] = env_copy.fog_color.y;
    ubo.fog_color_and_density[2] = env_copy.fog_color.z;
    ubo.fog_color_and_density[3] = env_copy.fog_density;

    const FloraGrassTerrainBinding &gb = rt_->grass.binding();
    ubo.grass_tip_and_velvet[0] = gb.tip_albedo.x;
    ubo.grass_tip_and_velvet[1] = gb.tip_albedo.y;
    ubo.grass_tip_and_velvet[2] = gb.tip_albedo.z;
    ubo.grass_tip_and_velvet[3] = 0.44f;

    std::memcpy(ubo.wind_dir_speed_strength, rt_->curr_wind_params,
                sizeof(ubo.wind_dir_speed_strength));

    ubo.terrain_origin_and_inv[0] = gb.terrain_min_xz.x;
    ubo.terrain_origin_and_inv[1] = gb.terrain_min_xz.y;
    ubo.terrain_origin_and_inv[2] =
        1.0f / std::max(gb.terrain_size_xz.x, 1.0f);
    ubo.terrain_origin_and_inv[3] =
        1.0f / std::max(gb.terrain_size_xz.y, 1.0f);

    ubo.terrain_shadow_params[0] = gb.height_min;
    ubo.terrain_shadow_params[1] = gb.height_range;
    ubo.terrain_shadow_params[2] =
        gb.height_min + std::max(gb.height_range, 0.0f) - 0.35f;
    ubo.terrain_shadow_params[3] = rt_->grass.is_active() ? 1.0f : 0.0f;

    ubo.grass_root_and_blend[0] = gb.root_albedo.x;
    ubo.grass_root_and_blend[1] = gb.root_albedo.y;
    ubo.grass_root_and_blend[2] = gb.root_albedo.z;
    ubo.grass_root_and_blend[3] = gb.root_ground_blend;

    ubo.grass_ground_mix[0] = gb.tip_ground_influence;
    ubo.grass_ground_mix[1] = rt_->grass.has_live_rvt() ? 1.0f : 0.0f;
    ubo.grass_ground_mix[2] = rvt_copy.weather_wetness;
    ubo.grass_ground_mix[3] = 0.0f;

    if (rt_->grass.has_live_rvt()) {
      std::memcpy(ubo.rvt_ring_center_anchor, rvt_copy.ring_center_anchor,
                  sizeof(ubo.rvt_ring_center_anchor));
      std::memcpy(ubo.rvt_ring_layout, rvt_copy.ring_layout,
                  sizeof(ubo.rvt_ring_layout));
      ubo.rvt_meta[0] = rvt_copy.ready_mask;
      ubo.rvt_meta[1] = 1u;
    }
    ubo.rvt_meta[2] = uint32_t(tone_map_copy.default_layer);
    ubo.rvt_meta[3] = rt_->cap_opaque_clusters;
    ubo.tone_map_origin_and_inv[0] = tone_map_copy.origin_x;
    ubo.tone_map_origin_and_inv[1] = tone_map_copy.origin_z;
    ubo.tone_map_origin_and_inv[2] = tone_map_copy.inv_span_x;
    ubo.tone_map_origin_and_inv[3] = tone_map_copy.inv_span_z;

    float curr_frustum_planes[24];
    extract_clip_frustum_planes(ubo.curr_view_proj, curr_frustum_planes);
    if (!local_lights_copy.empty()) {
      auto sphere_in_vp = [&](const Vector3 &c, float r) -> bool {
        for (int pi = 0; pi < 6; ++pi) {
          const float d = curr_frustum_planes[pi * 4 + 0] * c.x +
                          curr_frustum_planes[pi * 4 + 1] * c.y +
                          curr_frustum_planes[pi * 4 + 2] * c.z +
                          curr_frustum_planes[pi * 4 + 3];
          if (d < -r) {
            return false;
          }
        }
        return true;
      };
      std::vector<FloraLocalLightDesc> vis_lights;
      vis_lights.reserve(local_lights_copy.size());
      for (const FloraLocalLightDesc &lt : local_lights_copy) {
        if (lt.range > 1e-3f &&
            lt.linear_color_energy.length_squared() > 1e-8f &&
            sphere_in_vp(lt.world_pos, lt.range)) {
          vis_lights.push_back(lt);
        }
      }
      if (vis_lights.size() > kMaxFloraLocalLights) {
        std::partial_sort(
            vis_lights.begin(), vis_lights.begin() + kMaxFloraLocalLights,
            vis_lights.end(),
            [&](const FloraLocalLightDesc &a, const FloraLocalLightDesc &b) {
              const float da = std::max(
                  0.0f, cam_xform.origin.distance_to(a.world_pos) - a.range);
              const float db = std::max(
                  0.0f, cam_xform.origin.distance_to(b.world_pos) - b.range);
              return da < db;
            });
        vis_lights.resize(kMaxFloraLocalLights);
      }
      const uint32_t lcnt = static_cast<uint32_t>(vis_lights.size());
      if (lcnt > 0u) {
        float max_reach = 16.0f;
        for (uint32_t li = 0u; li < lcnt; ++li) {
          const auto &lt = vis_lights[li];
          max_reach = std::max(
              max_reach,
              std::fabs(lt.world_pos.x - cam_xform.origin.x) + lt.range);
          max_reach = std::max(
              max_reach,
              std::fabs(lt.world_pos.z - cam_xform.origin.z) + lt.range);
        }
        const float cell_sz = std::max(16.0f, std::ceil(max_reach / 7.5f));
        const float inv_cell = 1.0f / cell_sz;
        const float gx0 = cam_xform.origin.x - 8.0f * cell_sz;
        const float gz0 = cam_xform.origin.z - 8.0f * cell_sz;
        ubo.local_light_counts[0] = lcnt;
        ubo.local_light_grid_rect[0] = gx0;
        ubo.local_light_grid_rect[1] = gz0;
        ubo.local_light_grid_rect[2] = inv_cell;
        ubo.local_light_grid_rect[3] = cell_sz;

        uint32_t flat_masks[256]{};
        for (uint32_t li = 0u; li < lcnt; ++li) {
          const auto &lt = vis_lights[li];
          const float r = std::max(lt.range, 0.001f);
          const float inv_spot_att =
              std::clamp(lt.inv_spot_attenuation, 1e-3f, 1024.0f);
          Vector3 sdir = lt.spot_dir;
          if (sdir.length_squared() < 1e-8f) {
            sdir = Vector3(0.0f, -1.0f, 0.0f);
          } else {
            sdir = sdir.normalized();
          }
          ubo.local_lights[li][0][0] = lt.world_pos.x;
          ubo.local_lights[li][0][1] = lt.world_pos.y;
          ubo.local_lights[li][0][2] = lt.world_pos.z;
          ubo.local_lights[li][0][3] = 1.0f / r;

          ubo.local_lights[li][1][0] = sdir.x * inv_spot_att;
          ubo.local_lights[li][1][1] = sdir.y * inv_spot_att;
          ubo.local_lights[li][1][2] = sdir.z * inv_spot_att;
          ubo.local_lights[li][1][3] = lt.cos_spot_angle;

          ubo.local_lights[li][2][0] = lt.linear_color_energy.x;
          ubo.local_lights[li][2][1] = lt.linear_color_energy.y;
          ubo.local_lights[li][2][2] = lt.linear_color_energy.z;
          ubo.local_lights[li][2][3] = lt.attenuation;

          float min_x = lt.world_pos.x - r;
          float max_x = lt.world_pos.x + r;
          float min_z = lt.world_pos.z - r;
          float max_z = lt.world_pos.z + r;
          if (lt.cos_spot_angle > 0.0f && lt.cos_spot_angle <= 1.0f) {
            const float sin_a = std::sqrt(
                std::max(0.0f, 1.0f - lt.cos_spot_angle * lt.cos_spot_angle));
            const float rad_perp = r * sin_a;
            const float end_x = lt.world_pos.x + sdir.x * r;
            const float end_z = lt.world_pos.z + sdir.z * r;
            min_x = std::max(min_x, std::min(lt.world_pos.x, end_x) - rad_perp);
            max_x = std::min(max_x, std::max(lt.world_pos.x, end_x) + rad_perp);
            min_z = std::max(min_z, std::min(lt.world_pos.z, end_z) - rad_perp);
            max_z = std::min(max_z, std::max(lt.world_pos.z, end_z) + rad_perp);
          }
          const int cx0 = std::clamp(
              static_cast<int>(std::floor((min_x - gx0) * inv_cell)), 0, 15);
          const int cx1 = std::clamp(
              static_cast<int>(std::floor((max_x - gx0) * inv_cell)), 0, 15);
          const int cz0 = std::clamp(
              static_cast<int>(std::floor((min_z - gz0) * inv_cell)), 0, 15);
          const int cz1 = std::clamp(
              static_cast<int>(std::floor((max_z - gz0) * inv_cell)), 0, 15);
          const uint32_t bit = (1u << li);
          for (int cz = cz0; cz <= cz1; ++cz) {
            for (int cx = cx0; cx <= cx1; ++cx) {
              flat_masks[cz * 16 + cx] |= bit;
            }
          }
        }
        std::memcpy(ubo.local_light_grid, flat_masks, sizeof(flat_masks));
      }
    }

    // Step 0a: Wind Clipmap + 1/8-slice Canopy Bounce GI (exact 8-entry CPU LUT mirror).
    rt_->wind_gi.update(cam_xform.origin, env_copy.wind_dir_xz,
                        env_copy.wind_speed, env_copy.gust_strength,
                        env_copy.sun_dir, env_copy.sun_color,
                        env_copy.sun_energy, env_copy.sky_ambient,
                        Vector3(0.16f, 0.17f, 0.12f), 1.0f, bounce_base_y,
                        now_sec, dt_sec, env_copy.interactors);

    const float bounce_ext_xz = rt_->wind_gi.bounce_extent_xz();
    const float bounce_ext_y = rt_->wind_gi.bounce_extent_y();
    ubo.bounce_origin_and_ext[0] = rt_->wind_gi.bounce_origin_xz().x;
    ubo.bounce_origin_and_ext[1] = rt_->wind_gi.bounce_origin_xz().y;
    ubo.bounce_origin_and_ext[2] = bounce_ext_xz;
    ubo.bounce_origin_and_ext[3] = bounce_ext_y;

    {
      const uint32_t src_b = rt_->cpu_bounce_write;
      const uint32_t dst_b = 1u - rt_->cpu_bounce_write;
      const uint32_t sy = rt_->cpu_bounce_slice & 7u;
      const float h_frac = (float(sy) + 0.5f) / 8.0f;
      const float sun_elev = std::max(env_copy.sun_dir.y, 0.05f);
      const float optical_path = (1.0f - h_frac) / std::max(sun_elev, 0.22f);
      const float direct_trans = std::exp(-optical_path * 1.35f);
      const float multi_scatter =
          std::exp(-optical_path * 0.48f) * (1.0f - direct_trans);
      const float gain = 0.12f * direct_trans + 0.28f * multi_scatter;
      const float sr_r = env_copy.sun_color.x * env_copy.sun_energy * 0.16f * gain;
      const float sr_g = env_copy.sun_color.y * env_copy.sun_energy * 0.17f * gain;
      const float sr_b = env_copy.sun_color.z * env_copy.sun_energy * 0.12f * gain;
      const float sky_vis = 0.45f + 0.55f * h_frac;
      const float *prev_s = rt_->cpu_bounce_lut[src_b][sy];
      float *dst_s = rt_->cpu_bounce_lut[dst_b][sy];
      dst_s[0] = prev_s[0] + (sr_r - prev_s[0]) * 0.25f;
      dst_s[1] = prev_s[1] + (sr_g - prev_s[1]) * 0.25f;
      dst_s[2] = prev_s[2] + (sr_b - prev_s[2]) * 0.25f;
      dst_s[3] = prev_s[3] + (sky_vis - prev_s[3]) * 0.25f;
      rt_->cpu_bounce_slice = (rt_->cpu_bounce_slice + 1u) & 7u;
      if (rt_->cpu_bounce_slice == 0u) {
        rt_->cpu_bounce_write = dst_b;
      }
      std::memcpy(ubo.bounce_gi_lut, rt_->cpu_bounce_lut[rt_->cpu_bounce_write],
                  sizeof(ubo.bounce_gi_lut));

      // Precompute view-space sun vector, sun radiance * PI, and view-space world up.
      const float *vm = ubo.view_matrix;
      const float sx = env_copy.sun_dir.x;
      const float sy_v = env_copy.sun_dir.y;
      const float sz = env_copy.sun_dir.z;
      float svx = vm[0] * sx + vm[4] * sy_v + vm[8] * sz;
      float svy = vm[1] * sx + vm[5] * sy_v + vm[9] * sz;
      float svz = vm[2] * sx + vm[6] * sy_v + vm[10] * sz;
      const float sv_len = std::sqrt(svx * svx + svy * svy + svz * svz);
      if (sv_len > 1e-6f) {
        svx /= sv_len;
        svy /= sv_len;
        svz /= sv_len;
      }
      ubo.sun_dir_view_and_inv_ext[0] = svx;
      ubo.sun_dir_view_and_inv_ext[1] = svy;
      ubo.sun_dir_view_and_inv_ext[2] = svz;
      ubo.sun_dir_view_and_inv_ext[3] = 1.0f / std::max(bounce_ext_xz, 1.0f);

      constexpr float kPiF = 3.14159265359f;
      ubo.sun_radiance_pi_and_inv_y[0] = env_copy.sun_color.x * env_copy.sun_energy * kPiF;
      ubo.sun_radiance_pi_and_inv_y[1] = env_copy.sun_color.y * env_copy.sun_energy * kPiF;
      ubo.sun_radiance_pi_and_inv_y[2] = env_copy.sun_color.z * env_copy.sun_energy * kPiF;
      ubo.sun_radiance_pi_and_inv_y[3] = 1.0f / std::max(bounce_ext_y, 1.0f);

      // Row 1 of inv_view_rot (= cam_xform.basis row 1): dot(world_up_view, view_nrm) == world_nrm.y.
      ubo.world_up_view_and_pad[0] = ubo.inv_view_matrix[1];
      ubo.world_up_view_and_pad[1] = ubo.inv_view_matrix[5];
      ubo.world_up_view_and_pad[2] = ubo.inv_view_matrix[9];
      ubo.world_up_view_and_pad[3] = 0.0f;
    }

    // Under Forward Mobile MSAA, depth_layer(0, false) (1x resolved depth) is unpopulated
    // unless depth resolve runs; skip Pre-Hi-Z reprojection so ShadowReceiverMask stays full.
    RID prev_depth = use_msaa ? RID() : rb->get_depth_layer(0, false);
    const bool valid_prev_depth =
        !use_msaa && rt_->has_history_vp && prev_depth.is_valid();
    if (!prev_depth.is_valid()) {
      prev_depth = rt_->fallback_depth_r32f;
    }

    const float proj_y_abs = std::max(std::fabs(unjit_proj[1][1]), 0.25f);

    // Upload Stage0CullUboData & ResolveParamsUboData outside open compute lists.
    Stage0CullUboData cull_ubo{};
    store_projection_col_major(curr_vp, cull_ubo.curr_view_proj);
    store_projection_col_major(rt_->prev_view_proj.inverse(),
                               cull_ubo.prev_inv_view_proj);
    store_projection_col_major(rt_->latest_sun_vp, cull_ubo.sun_view_proj);
    std::memcpy(cull_ubo.frustum_planes, curr_frustum_planes,
                sizeof(curr_frustum_planes));
    cull_ubo.cam_pos_and_proj_scale[0] = cam_xform.origin.x;
    cull_ubo.cam_pos_and_proj_scale[1] = cam_xform.origin.y;
    cull_ubo.cam_pos_and_proj_scale[2] = cam_xform.origin.z;
    cull_ubo.cam_pos_and_proj_scale[3] = 0.5f * float(internal_size.y) * proj_y_abs;
    cull_ubo.clipmap_origin_and_time[0] = rt_->wind_gi.clipmap_origin_xz().x;
    cull_ubo.clipmap_origin_and_time[1] = rt_->wind_gi.clipmap_origin_xz().y;
    cull_ubo.clipmap_origin_and_time[2] = 1.0f / rt_->wind_gi.clipmap_size_m();
    cull_ubo.clipmap_origin_and_time[3] = now_sec;
    cull_ubo.dist_and_hiz_params[0] = std::max(420.0f, max_cull_far_copy + 48.0f);
    cull_ubo.dist_and_hiz_params[1] = 26.0f;
    cull_ubo.dist_and_hiz_params[2] = 285.0f;
    cull_ubo.dist_and_hiz_params[3] = env_copy.shadow_max_dist;
    cull_ubo.hiz_and_prev_time[0] = rt_->prev_time_sec;
    cull_ubo.hiz_and_prev_time[1] = float(kFloraHizMipCount - 1u);
    cull_ubo.hiz_and_prev_time[2] = valid_prev_depth ? 1.0f : 0.0f;
    cull_ubo.hiz_and_prev_time[3] = valid_prev_depth ? 1.0f : 0.0f;
    cull_ubo.counts_and_hiz_size[0] = static_cast<uint32_t>(rt_->hiz_base_size.x);
    cull_ubo.counts_and_hiz_size[1] = static_cast<uint32_t>(rt_->hiz_base_size.y);
    cull_ubo.counts_and_hiz_size[2] = cell_count;
    cull_ubo.counts_and_hiz_size[3] = rt_->cap_surviving_cells;
    cull_ubo.max_limits_0[0] = kMaxGrassTiles;
    cull_ubo.max_limits_0[1] = kMaxVisibleShells;
    cull_ubo.max_limits_0[2] = rt_->cap_opaque_clusters;
    cull_ubo.max_limits_0[3] = rt_->cap_voxels;
    cull_ubo.max_limits_1[0] = kMaxShadowCascades * rt_->cap_shadows_op_per_casc;
    cull_ubo.max_limits_1[1] = kMaxShadowCascades * rt_->cap_shadows_cu_per_casc;
    cull_ubo.max_limits_1[2] = rt_->cap_surviving_instances;
    cull_ubo.max_limits_1[3] = rt_->cap_woody_cutouts;
    cull_ubo.max_limits_2[0] = rt_->cap_grass_cutouts;
    cull_ubo.max_limits_2[1] = static_cast<uint32_t>(internal_size.x);
    cull_ubo.max_limits_2[2] = static_cast<uint32_t>(internal_size.y);
    cull_ubo.max_limits_2[3] = rt_->cap_translucent_clusters;
    for (int pi = 0; pi < 16; ++pi) {
      cull_ubo.thin_profiles[pi][0] = thin_profiles_copy[pi].thin_start_m;
      cull_ubo.thin_profiles[pi][1] = thin_profiles_copy[pi].thin_end_m;
      cull_ubo.thin_profiles[pi][2] = thin_profiles_copy[pi].cull_far_m;
      cull_ubo.thin_profiles[pi][3] = thin_profiles_copy[pi].drop_amount;
    }
    const Vector3 cam_fwd = -cam_xform.basis.get_column(2).normalized();
    const float cam_move_m =
        rt_->has_history_vp ? cam_xform.origin.distance_to(rt_->prev_cam_pos) : 0.0f;
    const float fwd_cos =
        rt_->has_history_vp ? cam_fwd.dot(rt_->prev_cam_fwd) : -1.0f;
    const bool stable_cascades = rt_->has_history_vp &&
                                 rt_->last_shadow_cascade_mask != 0u &&
                                 cam_move_m < 8.0f && fwd_cos >= 0.975f;
    const uint32_t active_c_mask =
        stable_cascades ? (rt_->last_shadow_cascade_mask & 0xFu) : 0u;
    const float sun_cells_per_m = 32.0f * std::max({
        std::hypot(cull_ubo.sun_view_proj[0], cull_ubo.sun_view_proj[1]),
        std::hypot(cull_ubo.sun_view_proj[4], cull_ubo.sun_view_proj[5]),
        std::hypot(cull_ubo.sun_view_proj[8], cull_ubo.sun_view_proj[9]),
    });
    for (int ci = 0; ci < 4; ++ci) {
      const Projection &src_vp =
          ((active_c_mask & (1u << uint32_t(ci))) != 0u) ? rt_->cascade_vp[ci]
                                                         : rt_->latest_sun_vp;
      store_projection_col_major(src_vp, cull_ubo.cascade_view_proj[ci]);
      const float *m = cull_ubo.cascade_view_proj[ci];
      cull_ubo.cascade_axis_scales[ci][0] =
          std::sqrt(m[0] * m[0] + m[4] * m[4] + m[8] * m[8]);
      cull_ubo.cascade_axis_scales[ci][1] =
          std::sqrt(m[1] * m[1] + m[5] * m[5] + m[9] * m[9]);
      cull_ubo.cascade_axis_scales[ci][2] =
          std::sqrt(m[2] * m[2] + m[6] * m[6] + m[10] * m[10]);
      cull_ubo.cascade_axis_scales[ci][3] = sun_cells_per_m;
    }
    const float rot_sin =
        (fwd_cos > -0.99f && fwd_cos < 1.0f)
            ? std::sqrt(std::max(0.0f, 1.0f - fwd_cos * fwd_cos))
            : 0.0f;
    const float pad_m =
        std::clamp(1.5f + cam_move_m * 1.5f + rot_sin * 12.0f, 1.5f, 12.0f);
    cull_ubo.cascade_meta[0] = active_c_mask;
    cull_ubo.cascade_meta[1] = rt_->cap_shadows_op_per_casc;
    cull_ubo.cascade_meta[2] = rt_->cap_shadows_cu_per_casc;
    cull_ubo.cascade_meta[3] = static_cast<uint32_t>(pad_m * 100.0f + 0.5f);
    Vector3 cull_sun = env_copy.sun_dir;
    if (cull_sun.length_squared() < 1e-6f) {
      cull_sun = Vector3(0.0f, 1.0f, 0.0f);
    } else {
      cull_sun = cull_sun.normalized();
    }
    cull_ubo.sun_dir_and_cutout_dist[0] = cull_sun.x;
    cull_ubo.sun_dir_and_cutout_dist[1] = cull_sun.y;
    cull_ubo.sun_dir_and_cutout_dist[2] = cull_sun.z;
    cull_ubo.sun_dir_and_cutout_dist[3] = 18.0f;

    const PackedByteArray &cull_pba =
        rt_->fill_pba_scratch(rt_->scratch_cull_ubo, cull_ubo);
    rd->buffer_update(rt_->cull_params_ubo, 0, sizeof(Stage0CullUboData),
                      cull_pba);

    rt_->latest_resolve_ubo = ubo;
    rt_->has_latest_resolve_ubo = true;
    rt_->has_active_local_lights = (ubo.local_light_counts[0] > 0u);
    rt_->has_terrain_shadow = (ubo.terrain_shadow_params[3] > 0.5f);
    rt_->has_inline_fog = (ubo.fog_color_and_density[3] > 1e-6f);
    const size_t resolve_ubo_bytes =
        rt_->has_active_local_lights
            ? sizeof(ResolveParamsUboData)
            : offsetof(ResolveParamsUboData, local_light_grid);
    const PackedByteArray &ubo_pba = rt_->fill_bytes_scratch(
        rt_->scratch_resolve_ubo, &ubo, resolve_ubo_bytes);
    rd->buffer_update(rt_->resolve_params_ubo, 0, resolve_ubo_bytes, ubo_pba);

    // Clear conservative per-bucket screen bounds outside the compute list before Pre-Eval.
    if (rt_->bucket_screen_bounds_buf.is_valid()) {
      rd->buffer_clear(rt_->bucket_screen_bounds_buf, 0u,
                       128u * 4u * sizeof(uint32_t));
    }

    // Step 0b: 1/4 Reprojected Pre-Hi-Z + 64x64 ShadowReceiverMask.
    const int64_t cl = rd->compute_list_begin();

    RID hiz_uset = rt_->get_cached_static_set(
        rt_->hiz_pre_set, rt_->sh_pre_hiz, prev_depth, rt_->hiz_mips[0],
        rt_->hiz_scratch_buf, rt_->cull_params_ubo,
        [&](TypedArray<Ref<RDUniform>> &hiz_u) {
          hiz_u.push_back(make_uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0,
                                       rt_->sampler_nearest_clamp, prev_depth));
          hiz_u.push_back(
              make_uniform(RD::UNIFORM_TYPE_IMAGE, 1, rt_->hiz_mips[0]));
          hiz_u.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 2,
                                       rt_->shadow_receiver_mask_buf));
          hiz_u.push_back(make_uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 3,
                                       rt_->cull_params_ubo));
          hiz_u.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 4,
                                       rt_->hiz_scratch_buf));
        });

    const uint32_t hiz_gx =
        static_cast<uint32_t>((rt_->hiz_base_size.x + 7) / 8);
    const uint32_t hiz_gy =
        static_cast<uint32_t>((rt_->hiz_base_size.y + 7) / 8);

    // Clear 128 x u32 ShadowReceiverMask + Hi-Z reprojection scratch buffer, and
    // overlap disjoint IndirectCmdBuffer reset in the same barrier wave (saves 1 GPU compute barrier).
    PreHizModePush hiz_clear_pc{1u, 0u, 0u, 0u};
    const PackedByteArray &hiz_clear_pba =
        rt_->fill_pba_scratch(rt_->scratch_pc_16, hiz_clear_pc);
    rd->compute_list_bind_compute_pipeline(cl, rt_->pipe_pre_hiz);
    rd->compute_list_bind_uniform_set(cl, hiz_uset, 0);
    rd->compute_list_set_push_constant(cl, hiz_clear_pba, hiz_clear_pba.size());
    rd->compute_list_dispatch(cl, hiz_gx, hiz_gy, 1u);

    RID rst_uset = rt_->get_cached_static_set(
        rt_->rst_indirect_set, rt_->sh_reset_indirect, rt_->indirect_cmd_buf,
        RID(), RID(), RID(), [&](TypedArray<Ref<RDUniform>> &rst_u) {
          rst_u.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 0,
                                       rt_->indirect_cmd_buf));
        });
    rd->compute_list_bind_compute_pipeline(cl, rt_->pipe_reset_indirect);
    rd->compute_list_bind_uniform_set(cl, rst_uset, 0);
    const std::array<uint32_t, 4> reset_pc = {rt_->shadow_cutout_vertices,
                                              rt_->shadow_opaque_vertices, 0u, 0u};
    const PackedByteArray &reset_params =
        rt_->fill_pba_scratch(rt_->scratch_pc_16, reset_pc);
    rd->compute_list_set_push_constant(cl, reset_params, reset_params.size());
    rd->compute_list_dispatch(cl, 1u, 1u, 1u);
    rd->compute_list_add_barrier(cl);

    // Scatter reprojected conservative 2x2 depth + ShadowReceiverMask.
    PreHizModePush hiz_run_pc{0u, 0u, 0u, 0u};
    const PackedByteArray &hiz_run_pba =
        rt_->fill_pba_scratch(rt_->scratch_pc_16, hiz_run_pc);
    rd->compute_list_bind_compute_pipeline(cl, rt_->pipe_pre_hiz);
    rd->compute_list_bind_uniform_set(cl, hiz_uset, 0);
    rd->compute_list_set_push_constant(cl, hiz_run_pba, hiz_run_pba.size());
    rd->compute_list_dispatch(cl, hiz_gx, hiz_gy, 1u);
    rd->compute_list_add_barrier(cl);

    // Resolve scattered scratch depth into Pre-Hi-Z Mip 0 when history exists.
    if (valid_prev_depth) {
      PreHizModePush hiz_res_pc{2u, 0u, 0u, 0u};
      const PackedByteArray &hiz_res_pba =
          rt_->fill_pba_scratch(rt_->scratch_pc_16, hiz_res_pc);
      rd->compute_list_bind_compute_pipeline(cl, rt_->pipe_pre_hiz);
      rd->compute_list_bind_uniform_set(cl, hiz_uset, 0);
      rd->compute_list_set_push_constant(cl, hiz_res_pba, hiz_res_pba.size());
      rd->compute_list_dispatch(cl, hiz_gx, hiz_gy, 1u);
      rd->compute_list_add_barrier(cl);
    }

    // Reduce Hi-Z mips 1..4 in 2 LDS-fused passes (0->1,2 and 2->3,4; -50% dispatches & barriers).
    Vector2i src_sz = rt_->hiz_base_size;
    rd->compute_list_bind_compute_pipeline(cl, rt_->pipe_hiz_mip);
    for (uint32_t pass = 0u; pass < 2u; ++pass) {
      const uint32_t src_mip = pass * 2u;
      Vector2i dst1_sz(std::max(src_sz.x >> 1, 1), std::max(src_sz.y >> 1, 1));
      Vector2i dst2_sz(std::max(dst1_sz.x >> 1, 1), std::max(dst1_sz.y >> 1, 1));
      RID mip_uset = rt_->get_cached_static_set(
          rt_->hiz_mip_sets[pass], rt_->sh_hiz_mip, rt_->hiz_mips[src_mip],
          rt_->hiz_mips[src_mip + 1u], rt_->hiz_mips[src_mip + 2u], RID(),
          [&](TypedArray<Ref<RDUniform>> &mip_u) {
            mip_u.push_back(make_uniform(RD::UNIFORM_TYPE_IMAGE, 0,
                                         rt_->hiz_mips[src_mip]));
            mip_u.push_back(make_uniform(RD::UNIFORM_TYPE_IMAGE, 1,
                                         rt_->hiz_mips[src_mip + 1u]));
            mip_u.push_back(make_uniform(RD::UNIFORM_TYPE_IMAGE, 2,
                                         rt_->hiz_mips[src_mip + 2u]));
          });
      HizMipPush mpc{{src_sz.x, src_sz.y},
                     {dst1_sz.x, dst1_sz.y},
                     {dst2_sz.x, dst2_sz.y},
                     {0, 0}};
      const PackedByteArray &mpba =
          rt_->fill_pba_scratch(rt_->scratch_pc_32, mpc);
      rd->compute_list_bind_uniform_set(cl, mip_uset, 0);
      rd->compute_list_set_push_constant(cl, mpba, mpba.size());
      rd->compute_list_dispatch(cl, static_cast<uint32_t>((dst1_sz.x + 15) / 16),
                                static_cast<uint32_t>((dst1_sz.y + 15) / 16),
                                1u);
      rd->compute_list_add_barrier(cl);
      src_sz = dst2_sz;
    }

    // Step 0d: 32m x 32m Macro-Cell Funnel.
    if (cell_count > 0u) {
      RID mc_uset = rt_->get_cached_static_set(
          rt_->macro_cull_set, rt_->sh_macro_cull, rt_->macro_cell_buf,
          rt_->surviving_cells_buf, rt_->visible_shells_buf, rt_->hiz_tex,
          [&](TypedArray<Ref<RDUniform>> &mc_u) {
            mc_u.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 0,
                                        rt_->macro_cell_buf));
            mc_u.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1,
                                        rt_->indirect_cmd_buf));
            mc_u.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 2,
                                        rt_->surviving_cells_buf));
            mc_u.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 3,
                                        rt_->surviving_grass_tiles_buf));
            mc_u.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 4,
                                        rt_->visible_shells_buf));
            mc_u.push_back(make_uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE,
                                        5, rt_->sampler_nearest_clamp,
                                        rt_->hiz_tex));
            mc_u.push_back(make_uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 6,
                                        rt_->cull_params_ubo));
          });

      rd->compute_list_bind_compute_pipeline(cl, rt_->pipe_macro_cull);
      rd->compute_list_bind_uniform_set(cl, mc_uset, 0);
      rd->compute_list_dispatch(cl, (cell_count + 63u) / 64u, 1u, 1u);
      rd->compute_list_add_barrier(cl);

      // Step 0e: DispatchIndirect Instance/Cluster Cull + <35m Wind + ShadowReceiverMask.
      const RID wind_clip = rt_->wind_gi.current_wind_clipmap();
      const std::array<RID, 10> ic_keys = {
          rt_->surviving_cells_buf, rt_->macro_cell_buf,
          rt_->instance_buf,        rt_->species_table_buf,
          rt_->cluster_header_buf,  rt_->visible_work_buf,
          rt_->visible_shadows_buf, rt_->instance_anim_buf,
          rt_->hiz_tex,             wind_clip};
      RID ic_uset = rt_->get_cached_keyed_set_n(
          rt_->inst_cull_set, rt_->sh_inst_cull, ic_keys,
          [&](TypedArray<Ref<RDUniform>> &ic_u) {
            ic_u.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 0,
                                        rt_->surviving_cells_buf));
            ic_u.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1,
                                        rt_->macro_cell_buf));
            ic_u.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 2,
                                        rt_->instance_buf));
            ic_u.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 3,
                                        rt_->species_table_buf));
            ic_u.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 4,
                                        rt_->cluster_header_buf));
            ic_u.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 5,
                                        rt_->shadow_receiver_mask_buf));
            ic_u.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 6,
                                        rt_->indirect_cmd_buf));
            ic_u.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 7,
                                        rt_->visible_work_buf));
            ic_u.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 8,
                                        rt_->visible_shadows_buf));
            ic_u.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 9,
                                        rt_->instance_anim_buf));
            ic_u.push_back(make_uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE,
                                        10, rt_->sampler_nearest_clamp,
                                        rt_->hiz_tex));
            ic_u.push_back(make_uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE,
                                        11, rt_->wind_gi.linear_clamp_sampler(),
                                        wind_clip));
            ic_u.push_back(make_uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 12,
                                        rt_->cull_params_ubo));
          });

      rd->compute_list_bind_compute_pipeline(cl, rt_->pipe_inst_cull);
      rd->compute_list_bind_uniform_set(cl, ic_uset, 0);
      rd->compute_list_dispatch_indirect(cl, rt_->indirect_cmd_buf,
                                         28u * sizeof(uint32_t));
      rd->compute_list_add_barrier(cl);

      // Step 0f: DispatchIndirect 2m x 2m Curved Single-Blade Grass Emission.
      if (rt_->grass.is_active()) {
        const float inv_vp_proj_y =
            2.0f / std::max(float(internal_size.y) * proj_y_abs, 1.0f);
        rt_->grass.dispatch_visible_blades(
            cl, rt_->surviving_grass_tiles_buf, rt_->indirect_cmd_buf,
            rt_->wind_gi.current_wind_clipmap(),
            rt_->wind_gi.clipmap_origin_xz(), rt_->wind_gi.clipmap_size_m(),
            cam_xform.origin, inv_vp_proj_y, now_sec, rt_->prev_time_sec);
      }
    }

    rt_->partition_cluster_buckets_pair(
        cl, rt_->cutout_buckets, rt_->cutout_bucket_capacity,
        rt_->cap_woody_cutouts, rt_->cap_opaque_clusters + rt_->cap_voxels, 40u,
        rt_->opaque_buckets, rt_->opaque_bucket_capacity,
        rt_->cap_opaque_clusters, 0u, 0u);

    // Stage 1.5 Pre-Evaluated Visible-Cluster Vertex Cache:
    // Evaluates custom vertex() + uniform varyings ONCE per visible cluster vertex
    // via 100% GPU-driven DispatchIndirect (0 workgroups for off-screen buckets),
    // eliminating 3x per-pixel vertex recomputation in Subpass 2 Resolve.
    // Only encode direct cache_slot into v_vis_id when no velocity buffer is present
    // (when velocity is active, Subpass 2 falls back to non-VC resolve which expects work_idx,
    // while PreEval STILL accelerates Subpass 1 vertex shaders!).
    const bool rb_has_vel =
        rb && rb->has_texture(StringName("render_buffers"), StringName("velocity"));
    rt_->vis_direct_cache_slot = !rb_has_vel;
    if (!use_msaa && !desktop_tile_compute_.load() && rt_->vert_cache_active &&
        rt_->gpu_instance_count > 0u) {
      auto *rs = RenderingServer::get_singleton();
      for (const Runtime::CustomBucketGpu &cb : rt_->custom_buckets) {
        if (!cb.valid || cb.desc.is_translucent || !cb.vertex_cache_ready ||
            !cb.pipe_preeval.is_valid()) {
          continue;
        }
        const bool cutout =
            cb.desc.has_alpha_cutout || cb.desc.dither_translucent;
        const RID bucket_buf =
            cutout ? rt_->cutout_buckets : rt_->opaque_buckets;
        const uint32_t capacity = cutout ? rt_->cutout_bucket_capacity
                                         : rt_->opaque_bucket_capacity;
        if (!bucket_buf.is_valid()) {
          continue;
        }
        const RID rvt_tex = rt_->grass.rvt_albedo_array();
        RID pre_uset = rt_->get_custom_keyed_set(
            rs, cb, cb.preeval_sets, cb.next_preeval_set, cb.sh_preeval,
            bucket_buf, rt_->visible_work_buf, rt_->vert_cache_data_buf,
            rvt_tex, [&](TypedArray<Ref<RDUniform>> &pre_u) {
              pre_u.push_back(
                  make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 0, bucket_buf));
              pre_u.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1,
                                           rt_->visible_work_buf));
              pre_u.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 2,
                                           rt_->cluster_header_buf));
              pre_u.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 3,
                                           rt_->cluster_geom_buf));
              pre_u.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 5,
                                           rt_->vert_cache_map_buf));
              pre_u.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 6,
                                           rt_->instance_anim_buf));
              pre_u.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 7,
                                           rt_->vert_cache_data_buf));
              pre_u.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 8,
                                           rt_->bucket_screen_bounds_buf));
              pre_u.push_back(make_uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 12,
                                           rt_->resolve_params_ubo));
              pre_u.push_back(make_uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE,
                                           15, rt_->grass.repeat_mip_sampler(),
                                           rvt_tex));
            });
        if (!pre_uset.is_valid()) {
          continue;
        }
        PreEvalVertsPush epc{};
        epc.work_base =
            cutout ? (rt_->cap_opaque_clusters + rt_->cap_voxels) : 0u;
        epc.map_base = cutout ? rt_->cap_opaque_clusters : 0u;
        epc.bucket_id = cb.desc.bucket_id;
        epc.cache_slot_base = cutout ? rt_->vert_cache_op_cap : 0u;
        epc.cache_slot_limit =
            cutout ? (rt_->vert_cache_op_cap + rt_->vert_cache_cu_cap)
                   : rt_->vert_cache_op_cap;
        epc.cluster_vec4s = rt_->vert_cache_cluster_vec4s;
        const PackedByteArray &epba =
            rt_->fill_pba_scratch(rt_->scratch_pc_32, epc);
        rd->compute_list_bind_compute_pipeline(cl, cb.pipe_preeval);
        rd->compute_list_bind_uniform_set(cl, pre_uset, 0);
        rd->compute_list_set_push_constant(cl, epba, epba.size());
        const uint32_t disp_word =
            cluster_bucket_dispatch_word_offset(capacity) +
            uint32_t(cb.desc.bucket_id) * 4u;
        rd->compute_list_dispatch_indirect(cl, bucket_buf,
                                           disp_word * sizeof(uint32_t));
      }
      rt_->vert_cache_dispatched = true;
    }
    rd->compute_list_end();

    if (cell_count > 0u && rt_->readback_slot_id != 0u && rt_->readback_state &&
        !rt_->readback_state->in_flight.exchange(true,
                                                 std::memory_order_acq_rel)) {
      const Error rb_err = rd->buffer_get_data_async(
          rt_->indirect_cmd_buf,
          callable_mp_static(&on_flora_demand_readback)
              .bind(static_cast<int64_t>(rt_->readback_slot_id)),
          0u, 96u * sizeof(uint32_t));
      if (rb_err != OK) {
        rt_->readback_state->in_flight.store(false, std::memory_order_release);
      }
    }
  }

  rt_->prev_view_proj = curr_vp;
  rt_->prev_unjittered_vp = curr_unjit_vp;
  rt_->prev_cam_pos = cam_xform.origin;
  rt_->prev_cam_fwd = -cam_xform.basis.get_column(2).normalized();
  rt_->has_history_vp = true;
}

void FloraGpuScene::_on_shadow_pass(int64_t p_draw_list, int64_t p_fb_format,
                                    int32_t p_cascade_index,
                                    const Rect2i &p_rect,
                                    const Projection &p_proj,
                                    const Transform3D &p_transform,
                                    double /*p_zfar*/) {
  if (!rt_ || !rt_->initialized || !rt_->rd || !draw_enabled_.load()) {
    return;
  }

  // Post-shadow sentinel emitted at the end of RenderForwardMobile::_render_shadow_end
  // outside all open draw lists: immediately upload Frame N's exact shadow cascade
  // matrices, rects, and texel sizes into ResolveParamsUbo for zero-lag shadow resolve!
  if (p_draw_list < 0 && p_cascade_index < 0) {
    const uint32_t c_mask = rt_->pending_shadow_cascade_mask;
    rt_->pending_shadow_cascade_mask = 0u;
    rt_->last_shadow_cascade_mask = c_mask;
    if (rt_->has_latest_resolve_ubo) {
      auto *rb_cur =
          (rt_->current_rb_id != 0u)
              ? Object::cast_to<RenderSceneBuffersRD>(
                    ObjectDB::get_instance(rt_->current_rb_id))
              : nullptr;
      rt_->sync_shadow_cascades_to_resolve_ubo(
          rb_cur, c_mask, rt_->latest_resolve_ubo);
      // Partial UBO update covering only sun_view_proj..shadow_atlas_inv_size (688 B vs 3952 B).
      constexpr size_t kShadowUboOffset = offsetof(ResolveParamsUboData, sun_view_proj);
      constexpr size_t kShadowUboBytes =
          offsetof(ResolveParamsUboData, wind_dir_speed_strength) - kShadowUboOffset;
      const uint8_t *src_ptr =
          reinterpret_cast<const uint8_t *>(&rt_->latest_resolve_ubo) + kShadowUboOffset;
      const PackedByteArray &ubo_pba = rt_->fill_bytes_scratch(
          rt_->scratch_resolve_ubo, src_ptr, kShadowUboBytes);
      rt_->rd->buffer_update(rt_->resolve_params_ubo, kShadowUboOffset,
                             kShadowUboBytes, ubo_pba);
    }
    return;
  }

  // Record cascade transforms + both X/Y atlas texel sizes (2-split cascades are 2048x1024!).
  const Projection shadow_vp =
      Projection::create_depth_correction(false) * p_proj *
      transform_to_projection(p_transform.affine_inverse());
  if (p_cascade_index >= 0 && p_cascade_index < 4) {
    rt_->cascade_vp[p_cascade_index] = shadow_vp;
    rt_->cascade_rect_px[p_cascade_index] = p_rect;
    const float ortho_span_x =
        2.0f / std::max(std::fabs(p_proj[0][0]), 1e-4f);
    const float ortho_span_y =
        2.0f / std::max(std::fabs(p_proj[1][1]), 1e-4f);
    rt_->cascade_texel_world[p_cascade_index] = std::max(
        ortho_span_x / float(std::max(p_rect.size.x, 1)),
        ortho_span_y / float(std::max(p_rect.size.y, 1)));
    rt_->pending_shadow_cascade_mask |= (1u << uint32_t(p_cascade_index));
  }
  if (p_cascade_index == 0) {
    rt_->latest_sun_vp = shadow_vp;
    rt_->has_sun_vp = true;
  }

  if (rt_->gpu_instance_count == 0u) {
    return;
  }

  RD *rd = rt_->rd;

  RID pipe_opaque = rt_->get_shadow_pipeline(p_fb_format, false);
  if (!pipe_opaque.is_valid()) {
    return;
  }

  const uint32_t c_idx =
      static_cast<uint32_t>(std::clamp<int32_t>(p_cascade_index, 0, 3));
  const uint32_t opaque_cmd_word =
      (c_idx == 0u) ? 24u : (48u + (c_idx - 1u) * 4u);
  const uint32_t cutout_cmd_word =
      (c_idx == 0u) ? 44u : (60u + (c_idx - 1u) * 4u);

  // 1. 0-discard opaque trunk / branch shadow clusters (per-cascade partition).
  {
    RID uset = rt_->get_cached_static_set(
        rt_->shadow_opaque_set, rt_->sh_shadow_cluster,
        rt_->visible_shadows_buf, rt_->cluster_header_buf,
        rt_->cluster_geom_buf, rt_->instance_anim_buf,
        [&](TypedArray<Ref<RDUniform>> &sh_u) {
          sh_u.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 0,
                                      rt_->visible_shadows_buf));
          sh_u.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1,
                                      rt_->cluster_header_buf));
          sh_u.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 2,
                                      rt_->cluster_geom_buf));
          sh_u.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 3,
                                      rt_->instance_anim_buf));
          sh_u.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 9,
                                      rt_->visible_shadows_buf));
        });

    ClusterVisPush pc{};
    store_projection_col_major(shadow_vp, pc.view_proj);
    pc.wind_flutter_time[0] = rt_->last_time_sec;
    pc.wind_flutter_time[1] = 0.06f;
    pc.wind_flutter_time[2] = 1.0f;
    std::memcpy(pc.wind_params, rt_->curr_wind_params, sizeof(pc.wind_params));
    pc.bucket_and_ofs[0] = c_idx * rt_->cap_shadows_op_per_casc;
    const PackedByteArray &pba =
        rt_->fill_pba_scratch(rt_->scratch_pc_128, pc);

    rd->draw_list_bind_render_pipeline(p_draw_list, pipe_opaque);
    rd->draw_list_bind_uniform_set(p_draw_list, uset, 0);
    rd->draw_list_set_push_constant(p_draw_list, pba, pba.size());
    rd->draw_list_draw_indirect(p_draw_list, false, rt_->indirect_cmd_buf,
                                opaque_cmd_word * sizeof(uint32_t), 1u, 16u);
  }

  // 2. Alpha-tested shadow casters in this cascade's cutout partition.
  if (rt_->shadow_cutout_vertices != 0u) {
    RID pipe_cutout = rt_->get_shadow_pipeline(p_fb_format, true);
    if (pipe_cutout.is_valid()) {
      const RID atlas_tex = rt_->atlas.albedo_alpha_texture();
      RID uset_cu = rt_->get_cached_static_set(
          rt_->shadow_cutout_set, rt_->sh_shadow_cutout,
          rt_->visible_shadows_buf, rt_->cluster_geom_buf,
          rt_->instance_anim_buf, atlas_tex,
          [&](TypedArray<Ref<RDUniform>> &sh_cu) {
            sh_cu.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 0,
                                         rt_->visible_shadows_buf));
            sh_cu.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1,
                                         rt_->cluster_header_buf));
            sh_cu.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 2,
                                         rt_->cluster_geom_buf));
            sh_cu.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 3,
                                         rt_->instance_anim_buf));
            sh_cu.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 4,
                                         rt_->species_table_buf));
            sh_cu.push_back(make_uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE,
                                         5, rt_->atlas.repeat_mip_sampler(),
                                         atlas_tex));
            sh_cu.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 9,
                                         rt_->visible_shadows_buf));
          });

      if (atlas_tex != rt_->cached_atlas_tex_rid && atlas_tex.is_valid()) {
        rt_->cached_atlas_tex_rid = atlas_tex;
        Ref<RDTextureFormat> afmt = rd->texture_get_format(atlas_tex);
        const float aw = afmt.is_valid() ? std::max(float(afmt->get_width()), 64.0f) : 256.0f;
        rt_->cached_atlas_min_margin = 0.65f / aw;
      }
      ClusterVisPush pc{};
      store_projection_col_major(shadow_vp, pc.view_proj);
      pc.wind_flutter_time[0] = rt_->last_time_sec;
      pc.wind_flutter_time[1] = 0.06f;
      pc.wind_flutter_time[2] = 1.0f;
      pc.wind_flutter_time[3] = rt_->cached_atlas_min_margin;
      std::memcpy(pc.wind_params, rt_->curr_wind_params, sizeof(pc.wind_params));
      pc.bucket_and_ofs[0] =
          kMaxShadowCascades * rt_->cap_shadows_op_per_casc +
          c_idx * rt_->cap_shadows_cu_per_casc;
      const PackedByteArray &pba =
          rt_->fill_pba_scratch(rt_->scratch_pc_128, pc);

      rd->draw_list_bind_render_pipeline(p_draw_list, pipe_cutout);
      rd->draw_list_bind_uniform_set(p_draw_list, uset_cu, 0);
      rd->draw_list_set_push_constant(p_draw_list, pba, pba.size());
      rd->draw_list_draw_indirect(p_draw_list, false, rt_->indirect_cmd_buf,
                                  cutout_cmd_word * sizeof(uint32_t), 1u, 16u);
    }
  }
}

void FloraGpuScene::_on_subpass_vis(int64_t p_draw_list, int64_t p_fb_format,
                                    int64_t p_subpass,
                                    Object * /*p_render_data_obj*/) {
  record_vis_subpass(p_draw_list, p_fb_format, static_cast<int32_t>(p_subpass),
                     RD::TEXTURE_SAMPLES_1);
}

void FloraGpuScene::record_vis_subpass(int64_t p_draw_list, int64_t p_fb_format,
                                       int32_t subpass,
                                       RD::TextureSamples samples) {
  if (!rt_ || !rt_->initialized || !rt_->rd || !draw_enabled_.load()) {
    return;
  }
  RD *rd = rt_->rd;
  auto *rs = RenderingServer::get_singleton();
  const bool has_custom = !rt_->custom_buckets.empty();
  const float frame_mod = rt_->curr_frame_mod;

  // 1. Subpass 1a: Pure-3D Opaque Tree / Shrub / Flower Clusters (0 discard).
  if (rt_->gpu_instance_count > 0u) {
    const RID bucket_buffer =
        has_custom ? rt_->opaque_buckets : rt_->visible_work_buf;
    RID uset_cl = rt_->get_cached_static_set(
        rt_->vis_cluster_set, rt_->sh_vis_cluster, rt_->visible_work_buf,
        rt_->cluster_geom_buf, rt_->instance_anim_buf, bucket_buffer,
        [&](TypedArray<Ref<RDUniform>> &u_cl) {
          u_cl.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 0,
                                      rt_->visible_work_buf));
          u_cl.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1,
                                      rt_->cluster_header_buf));
          u_cl.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 2,
                                      rt_->cluster_geom_buf));
          u_cl.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 3,
                                      rt_->instance_anim_buf));
          u_cl.push_back(
              make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 9, bucket_buffer));
        });

    const bool vis_vc_ready =
        (samples == RD::TEXTURE_SAMPLES_1) && rt_->vert_cache_active &&
        rt_->vert_cache_dispatched && rt_->vert_cache_data_buf.is_valid();
    RID uset_cl_vc;
    if (vis_vc_ready && has_custom && rt_->sh_vis_cluster_vc.is_valid()) {
      uset_cl_vc = rt_->get_cached_static_set(
          rt_->vis_cluster_vc_set, rt_->sh_vis_cluster_vc, bucket_buffer,
          rt_->cluster_geom_buf, rt_->vert_cache_data_buf, RID(),
          [&](TypedArray<Ref<RDUniform>> &u_vc) {
            u_vc.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 9,
                                        bucket_buffer));
            u_vc.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 2,
                                        rt_->cluster_geom_buf));
            u_vc.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 7,
                                        rt_->vert_cache_data_buf));
          });
    }

    auto draw_opaque_bucket = [&](uint8_t bucket_id, bool grouped,
                                  const Runtime::CustomBucketGpu *custom_cb) {
      const bool use_vc_vs =
          vis_vc_ready && grouped && custom_cb && custom_cb->vertex_cache_ready &&
          custom_cb->desc.modifies_vertex && custom_cb->pipe_preeval.is_valid() &&
          rt_->sh_vis_cluster_vc.is_valid() && uset_cl_vc.is_valid();
      const bool use_custom_vs =
          !use_vc_vs && custom_cb && custom_cb->desc.modifies_vertex &&
          custom_cb->sh_vis_cluster.is_valid();
      const RID sh_cl = use_vc_vs
                            ? rt_->sh_vis_cluster_vc
                            : (use_custom_vs ? custom_cb->sh_vis_cluster
                                             : rt_->sh_vis_cluster);
      const RD::PolygonCullMode cull_m =
          (!custom_cb || custom_cb->desc.cull_disabled)
              ? RD::POLYGON_CULL_DISABLED
              : RD::POLYGON_CULL_BACK;
      const uint32_t var_tag =
          use_vc_vs ? ((cull_m == RD::POLYGON_CULL_BACK) ? 10u : 11u)
                    : ((cull_m == RD::POLYGON_CULL_BACK) ? 8u : 0u);
      RID pipe_cl = rt_->get_vis_pipeline(
          p_fb_format, subpass, var_tag, sh_cl, cull_m, bucket_id, samples);
      if (!pipe_cl.is_valid()) {
        return;
      }
      RID bind_uset = use_vc_vs ? uset_cl_vc : uset_cl;
      if (use_custom_vs) {
        const RID rvt_tex = rt_->grass.rvt_albedo_array();
        bind_uset = rt_->get_custom_keyed_set(
            rs, *custom_cb, custom_cb->vis_sets, custom_cb->next_vis_set, sh_cl,
            bucket_buffer, rt_->visible_work_buf, rt_->instance_anim_buf,
            rvt_tex, [&](TypedArray<Ref<RDUniform>> &cu_cl) {
              cu_cl.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 0,
                                           rt_->visible_work_buf));
              cu_cl.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1,
                                           rt_->cluster_header_buf));
              cu_cl.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 2,
                                           rt_->cluster_geom_buf));
              cu_cl.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 3,
                                           rt_->instance_anim_buf));
              cu_cl.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 9,
                                           bucket_buffer));
              cu_cl.push_back(make_uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 12,
                                           rt_->resolve_params_ubo));
              cu_cl.push_back(make_uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE,
                                           15, rt_->grass.repeat_mip_sampler(),
                                           rvt_tex));
            });
      }
      ClusterVisPush pc{};
      store_projection_col_major(rt_->curr_view_proj, pc.view_proj);
      pc.wind_flutter_time[0] = rt_->last_time_sec;
      pc.wind_flutter_time[1] = 0.08f;
      pc.wind_flutter_time[3] = frame_mod;
      pc.cam_pos_world[0] = rt_->curr_cam_pos.x;
      pc.cam_pos_world[1] = rt_->curr_cam_pos.y;
      pc.cam_pos_world[2] = rt_->curr_cam_pos.z;
      if (use_vc_vs) {
        const uint32_t vc_cfg[4] = {0u, rt_->vert_cache_op_cap,
                                    rt_->vert_cache_cluster_vec4s,
                                    custom_cb->cache_vtx_vec4s};
        std::memcpy(pc.wind_params, vc_cfg, sizeof(vc_cfg));
      } else {
        std::memcpy(pc.wind_params, rt_->curr_wind_params,
                    sizeof(pc.wind_params));
      }
      pc.bucket_and_ofs[0] = 0u;
      pc.bucket_and_ofs[1] =
          (grouped ? 1u : 0u) |
          ((use_vc_vs && rt_->vis_direct_cache_slot) ? 2u : 0u);
      pc.bucket_and_ofs[2] = bucket_id;
      pc.bucket_and_ofs[3] = 0u;
      const PackedByteArray &pba =
          rt_->fill_pba_scratch(rt_->scratch_pc_128, pc);
      rd->draw_list_bind_render_pipeline(p_draw_list, pipe_cl);
      rd->draw_list_bind_uniform_set(p_draw_list, bind_uset, 0);
      rd->draw_list_set_push_constant(p_draw_list, pba, pba.size());
      rd->draw_list_draw_indirect(
          p_draw_list, false, grouped ? bucket_buffer : rt_->indirect_cmd_buf,
          grouped ? uint32_t(bucket_id) * 16u : 0u, 1u, 16u);
    };

    draw_opaque_bucket(0u, has_custom, nullptr);
    for (const Runtime::CustomBucketGpu &cb : rt_->custom_buckets) {
      if (cb.valid && !cb.desc.is_translucent && !cb.desc.has_alpha_cutout &&
          !cb.desc.dither_translucent) {
        draw_opaque_bucket(cb.desc.bucket_id, true, &cb);
      }
    }
  }

  // 2. Subpass 1a: Procedural 5-Tri, 2-Tri, 1-Tri Curved Single-Blade Grass.
  if (rt_->grass.is_active()) {
    RID pipe_gr = rt_->get_vis_pipeline(
        p_fb_format, subpass, 1u, rt_->sh_vis_grass, RD::POLYGON_CULL_DISABLED,
        0u, samples);
    if (pipe_gr.is_valid()) {
      const uint32_t blade_offsets[3] = {FloraGrassCompute::kBladeOffset5Tri,
                                         FloraGrassCompute::kBladeOffset2Tri,
                                         FloraGrassCompute::kBladeOffset1Tri};
      const uint32_t cmd_words[3] = {4u, 8u, 12u};

      const RID blades_buf = rt_->grass.blades_buffer();
      RID uset_gr = rt_->get_cached_static_set(
          rt_->vis_grass_set, rt_->sh_vis_grass, blades_buf, RID(), RID(),
          RID(), [&](TypedArray<Ref<RDUniform>> &u_gr) {
            u_gr.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 0,
                                        blades_buf));
          });

      GrassVisPush gpc{};
      store_projection_col_major(rt_->curr_view_proj, gpc.view_proj);

      rd->draw_list_bind_render_pipeline(p_draw_list, pipe_gr);
      rd->draw_list_bind_uniform_set(p_draw_list, uset_gr, 0);
      for (uint32_t tier = 0u; tier < 3u; ++tier) {
        gpc.blade_tier = tier;
        gpc.blade_offset = blade_offsets[tier];
        const PackedByteArray &gpba =
            rt_->fill_pba_scratch(rt_->scratch_pc_80, gpc);
        rd->draw_list_set_push_constant(p_draw_list, gpba, gpba.size());
        rd->draw_list_draw_indirect(p_draw_list, false, rt_->indirect_cmd_buf,
                                    cmd_words[tier] * sizeof(uint32_t), 1u, 16u);
      }
    }
  }

  // 3. Subpass 1a: >175m Horizon Canopy Shells, Subpass 1b: 12-Tri SGGX Voxel
  //    Hulls, & Subpass 1c: Alpha-Cutout / Dithered Foliage Clusters.
  if (rt_->gpu_instance_count > 0u) {
    RID pipe_sh = rt_->get_vis_pipeline(
        p_fb_format, subpass, 2u, rt_->sh_vis_shell, RD::POLYGON_CULL_DISABLED,
        0u, samples);
    if (pipe_sh.is_valid()) {
      RID uset_sh = rt_->get_cached_static_set(
          rt_->vis_shell_set, rt_->sh_vis_shell, rt_->visible_shells_buf,
          rt_->macro_cell_buf, RID(), RID(),
          [&](TypedArray<Ref<RDUniform>> &u_sh) {
            u_sh.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 0,
                                        rt_->visible_shells_buf));
            u_sh.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1,
                                        rt_->macro_cell_buf));
          });
      ShellVisPush spc{};
      store_projection_col_major(rt_->curr_view_proj, spc.view_proj);
      const PackedByteArray &spba =
          rt_->fill_pba_scratch(rt_->scratch_pc_64, spc);
      rd->draw_list_bind_render_pipeline(p_draw_list, pipe_sh);
      rd->draw_list_bind_uniform_set(p_draw_list, uset_sh, 0);
      rd->draw_list_set_push_constant(p_draw_list, spba, spba.size());
      rd->draw_list_draw_indirect(p_draw_list, false, rt_->indirect_cmd_buf,
                                  16u * sizeof(uint32_t), 1u, 16u);
    }

    // Subpass 1b: 12-Tri SGGX Voxel Hulls (front-face cull off so inside-hull rays work).
    RID pipe_vx = rt_->get_vis_pipeline(
        p_fb_format, subpass, 3u, rt_->sh_vis_voxel, RD::POLYGON_CULL_BACK,
        0u, samples);
    if (pipe_vx.is_valid()) {
      RID uset_vx = rt_->get_cached_static_set(
          rt_->vis_voxel_set, rt_->sh_vis_voxel, rt_->visible_work_buf,
          rt_->instance_anim_buf, rt_->voxel_lookup_buf, rt_->voxel_brick_buf,
          [&](TypedArray<Ref<RDUniform>> &u_vx) {
            u_vx.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 0,
                                        rt_->visible_work_buf));
            u_vx.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1,
                                        rt_->species_table_buf));
            u_vx.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 2,
                                        rt_->instance_anim_buf));
            u_vx.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 3,
                                        rt_->voxel_lookup_buf));
            u_vx.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 4,
                                        rt_->voxel_brick_buf));
          });

      VoxelVisPush vpc{};
      store_projection_col_major(rt_->curr_view_proj, vpc.view_proj);
      vpc.cam_pos_world[0] = rt_->curr_cam_pos.x;
      vpc.cam_pos_world[1] = rt_->curr_cam_pos.y;
      vpc.cam_pos_world[2] = rt_->curr_cam_pos.z;
      vpc.cam_pos_world[3] = 1.0f;
      vpc.voxel_work_offset = rt_->cap_opaque_clusters;
      const PackedByteArray &vpba =
          rt_->fill_pba_scratch(rt_->scratch_pc_96, vpc);
      rd->draw_list_bind_render_pipeline(p_draw_list, pipe_vx);
      rd->draw_list_bind_uniform_set(p_draw_list, uset_vx, 0);
      rd->draw_list_set_push_constant(p_draw_list, vpba, vpba.size());
      rd->draw_list_draw_indirect(p_draw_list, false, rt_->indirect_cmd_buf,
                                  20u * sizeof(uint32_t), 1u, 16u);
    }

    // Subpass 1c: Alpha-Cutout & IGN Dithered Botanical Clusters (isolated after
    // 100% of 0-discard Subpass 1a Early-Z occluders have written depth!).
    // Partitioned into Woody/Foliage Cutout (cmd word 40) and Terrain Grass Cutout
    // (cmd word 72) so dense ground tufts never starve trees or shrubs.
    const RID atlas_tex = rt_->atlas.albedo_alpha_texture();
    const RID bucket_buffer =
        has_custom ? rt_->cutout_buckets : rt_->visible_work_buf;
    auto append_base_cu_bindings = [&](TypedArray<Ref<RDUniform>> &dst) {
      dst.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 0,
                                 rt_->visible_work_buf));
      dst.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1,
                                 rt_->cluster_header_buf));
      dst.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 2,
                                 rt_->cluster_geom_buf));
      dst.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 3,
                                 rt_->instance_anim_buf));
      dst.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 4,
                                 rt_->species_table_buf));
      dst.push_back(make_uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 5,
                                 rt_->atlas.repeat_mip_sampler(), atlas_tex));
      dst.push_back(
          make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 9, bucket_buffer));
    };
    RID uset_cu = rt_->get_cached_static_set(
        rt_->vis_cutout_set, rt_->sh_vis_cutout, rt_->visible_work_buf,
        rt_->instance_anim_buf, atlas_tex, bucket_buffer,
        append_base_cu_bindings);

    const uint32_t woody_cutout_ofs =
        rt_->cap_opaque_clusters + rt_->cap_voxels;
    const uint32_t grass_cutout_ofs =
        woody_cutout_ofs + rt_->cap_woody_cutouts;

    const bool vis_cu_vc_ready =
        (samples == RD::TEXTURE_SAMPLES_1) && rt_->vert_cache_active &&
        rt_->vert_cache_dispatched && rt_->vert_cache_data_buf.is_valid();

    auto draw_cutout_bucket = [&](uint8_t bucket_id, bool filter_en,
                                  const Runtime::CustomBucketGpu *custom_cb,
                                  uint32_t work_ofs, uint32_t cmd_word) {
      const bool use_custom_vis_cutout_vc =
          vis_cu_vc_ready && filter_en && custom_cb &&
          custom_cb->vertex_cache_ready &&
          custom_cb->sh_vis_cutout_vc.is_valid();
      const bool use_custom_vis_cutout =
          !use_custom_vis_cutout_vc && custom_cb &&
          !custom_cb->desc.dither_translucent &&
          !custom_cb->desc.custom_vis_cutout_frag_glsl.empty() &&
          custom_cb->sh_vis_cutout.is_valid();
      const bool use_custom_vs =
          !use_custom_vis_cutout_vc && !use_custom_vis_cutout && custom_cb &&
          custom_cb->desc.modifies_vertex &&
          custom_cb->sh_vis_cutout.is_valid();
      const RID sh_cu =
          use_custom_vis_cutout_vc
              ? custom_cb->sh_vis_cutout_vc
              : ((use_custom_vis_cutout || use_custom_vs)
                     ? custom_cb->sh_vis_cutout
                     : rt_->sh_vis_cutout);
      const RD::PolygonCullMode cull_m =
          (!custom_cb || custom_cb->desc.cull_disabled)
              ? RD::POLYGON_CULL_DISABLED
              : RD::POLYGON_CULL_BACK;
      const uint32_t var_tag =
          use_custom_vis_cutout_vc
              ? ((cull_m == RD::POLYGON_CULL_BACK) ? 14u : 15u)
              : ((cull_m == RD::POLYGON_CULL_BACK) ? 12u : 4u);
      RID pipe_cu = rt_->get_vis_pipeline(
          p_fb_format, subpass, var_tag, sh_cu, cull_m, bucket_id, samples);
      if (!pipe_cu.is_valid()) {
        return;
      }
      RID bind_uset = uset_cu;
      if (use_custom_vis_cutout_vc) {
        const RID rvt_tex = rt_->grass.rvt_albedo_array();
        bind_uset = rt_->get_custom_keyed_set(
            rs, *custom_cb, custom_cb->vis_sets, custom_cb->next_vis_set, sh_cu,
            bucket_buffer, rt_->vert_cache_data_buf, rt_->cluster_geom_buf,
            rvt_tex, [&](TypedArray<Ref<RDUniform>> &cu_cu) {
              cu_cu.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 9,
                                           bucket_buffer));
              cu_cu.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 2,
                                           rt_->cluster_geom_buf));
              cu_cu.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 7,
                                           rt_->vert_cache_data_buf));
              cu_cu.push_back(make_uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 12,
                                           rt_->resolve_params_ubo));
              cu_cu.push_back(make_uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE,
                                           15, rt_->grass.repeat_mip_sampler(),
                                           rvt_tex));
            });
      } else if (use_custom_vis_cutout) {
        const RID rvt_tex = rt_->grass.rvt_albedo_array();
        bind_uset = rt_->get_custom_keyed_set(
            rs, *custom_cb, custom_cb->vis_sets, custom_cb->next_vis_set, sh_cu,
            bucket_buffer, rt_->visible_work_buf, rt_->instance_anim_buf,
            rvt_tex, [&](TypedArray<Ref<RDUniform>> &cu_cu) {
              cu_cu.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 9,
                                           bucket_buffer));
              cu_cu.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 0,
                                           rt_->visible_work_buf));
              cu_cu.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1,
                                           rt_->cluster_header_buf));
              cu_cu.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 2,
                                           rt_->cluster_geom_buf));
              cu_cu.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 3,
                                           rt_->instance_anim_buf));
              cu_cu.push_back(make_uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 12,
                                           rt_->resolve_params_ubo));
              cu_cu.push_back(make_uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE,
                                           15, rt_->grass.repeat_mip_sampler(),
                                           rvt_tex));
            });
      } else if (use_custom_vs) {
        const RID rvt_tex = rt_->grass.rvt_albedo_array();
        bind_uset = rt_->get_custom_keyed_set(
            rs, *custom_cb, custom_cb->vis_sets, custom_cb->next_vis_set, sh_cu,
            bucket_buffer, rt_->visible_work_buf, rt_->instance_anim_buf,
            rvt_tex, [&](TypedArray<Ref<RDUniform>> &cu_cu) {
              append_base_cu_bindings(cu_cu);
              cu_cu.push_back(make_uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 12,
                                           rt_->resolve_params_ubo));
              cu_cu.push_back(make_uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE,
                                           15, rt_->grass.repeat_mip_sampler(),
                                           rvt_tex));
            });
      }
      if (atlas_tex != rt_->cached_atlas_tex_rid && atlas_tex.is_valid()) {
        rt_->cached_atlas_tex_rid = atlas_tex;
        Ref<RDTextureFormat> afmt = rd->texture_get_format(atlas_tex);
        const float aw = afmt.is_valid() ? std::max(float(afmt->get_width()), 64.0f) : 256.0f;
        rt_->cached_atlas_min_margin = 0.65f / aw;
      }
      ClusterVisPush pc{};
      store_projection_col_major(rt_->curr_view_proj, pc.view_proj);
      pc.wind_flutter_time[0] = rt_->last_time_sec;
      pc.wind_flutter_time[1] = 0.08f;
      pc.wind_flutter_time[3] = frame_mod;
      pc.cam_pos_world[0] = rt_->curr_cam_pos.x;
      pc.cam_pos_world[1] = rt_->curr_cam_pos.y;
      pc.cam_pos_world[2] = rt_->curr_cam_pos.z;
      pc.cam_pos_world[3] = rt_->cached_atlas_min_margin;
      if (use_custom_vis_cutout_vc) {
        const uint32_t vc_cfg[4] = {
            rt_->vert_cache_op_cap,
            rt_->vert_cache_op_cap + rt_->vert_cache_cu_cap,
            rt_->vert_cache_cluster_vec4s,
            custom_cb->cache_vtx_vec4s};
        std::memcpy(pc.wind_params, vc_cfg, sizeof(vc_cfg));
      } else {
        std::memcpy(pc.wind_params, rt_->curr_wind_params,
                    sizeof(pc.wind_params));
      }
      pc.bucket_and_ofs[0] = work_ofs;
      pc.bucket_and_ofs[1] =
          (filter_en ? 1u : 0u) |
          ((use_custom_vis_cutout_vc && rt_->vis_direct_cache_slot) ? 2u : 0u);
      pc.bucket_and_ofs[2] = bucket_id;
      pc.bucket_and_ofs[3] = work_ofs;
      const PackedByteArray &pba =
          rt_->fill_pba_scratch(rt_->scratch_pc_128, pc);
      rd->draw_list_bind_render_pipeline(p_draw_list, pipe_cu);
      rd->draw_list_bind_uniform_set(p_draw_list, bind_uset, 0);
      rd->draw_list_set_push_constant(p_draw_list, pba, pba.size());
      rd->draw_list_draw_indirect(
          p_draw_list, false, filter_en ? bucket_buffer : rt_->indirect_cmd_buf,
          (filter_en ? uint32_t(bucket_id) * 4u : cmd_word) * sizeof(uint32_t),
          1u, 16u);
    };

    draw_cutout_bucket(0u, has_custom, nullptr, woody_cutout_ofs, 40u);
    for (const Runtime::CustomBucketGpu &cb : rt_->custom_buckets) {
      if (cb.valid && !cb.desc.is_translucent &&
          (cb.desc.has_alpha_cutout || cb.desc.dither_translucent)) {
        draw_cutout_bucket(cb.desc.bucket_id, true, &cb, woody_cutout_ofs, 40u);
      }
    }
    draw_cutout_bucket(0u, false, nullptr, grass_cutout_ofs, 72u);
  }
}

void FloraGpuScene::record_resolve_subpass(
    int64_t p_draw_list, int64_t p_fb_format, int32_t subpass,
    const RID &vis_layer, bool p_defer_fog, bool p_has_velocity,
    RD::TextureSamples samples, bool p_mark_coverage) {
  if (!rt_ || !rt_->initialized || !rt_->rd || !draw_enabled_.load() ||
      !vis_layer.is_valid()) {
    return;
  }
  RD *rd = rt_->rd;
  auto *rs = RenderingServer::get_singleton();
  const bool is_msaa = (samples != RD::TEXTURE_SAMPLES_1);
  const uint32_t variant =
      (p_defer_fog ? 1u : 0u) | (p_has_velocity ? 2u : 0u) | (p_mark_coverage ? 4u : 0u);

  const bool has_local_lights = rt_->has_active_local_lights;
  const RID base_sh = is_msaa
                          ? rt_->ensure_msaa_resolve_shader()
                          : rt_->ensure_subpass_resolve_shader(variant, has_local_lights);
  RID pipe = rt_->get_resolve_pipeline(p_fb_format, subpass, p_defer_fog,
                                       p_has_velocity, 0u, base_sh, samples, p_mark_coverage,
                                       false, false, false, has_local_lights);
  if (!pipe.is_valid() || !base_sh.is_valid()) {
    return;
  }

  const RID shadow_tex =
      (rt_->active_dir_shadow_tex.is_valid() && rd &&
       rd->texture_is_valid(rt_->active_dir_shadow_tex))
          ? rt_->active_dir_shadow_tex
          : rt_->fallback_depth_r32f;
  const std::array<RID, 18> resolve_keys = {
      vis_layer,
      rt_->visible_work_buf,
      rt_->cluster_header_buf,
      rt_->cluster_geom_buf,
      rt_->species_table_buf,
      rt_->voxel_brick_buf,
      rt_->instance_anim_buf,
      rt_->grass.blades_buffer(),
      rt_->macro_cell_buf,
      rt_->wind_gi.current_bounce_volume(),
      shadow_tex,
      rt_->grass.terrain_height_texture(),
      rt_->resolve_params_ubo,
      rt_->atlas.albedo_alpha_texture(),
      rt_->atlas.normal_rough_texture(),
      rt_->grass.rvt_albedo_array(),
      rt_->grass.rvt_normal_array(),
      RID()};
  bool u_list_built = false;
  TypedArray<Ref<RDUniform>> u_list;
  auto ensure_u_list = [&]() -> const TypedArray<Ref<RDUniform>> & {
    if (!u_list_built) {
      u_list.push_back(
          make_uniform(RD::UNIFORM_TYPE_INPUT_ATTACHMENT, 0, vis_layer));
      rt_->append_shared_resolve_bindings(u_list);
      u_list_built = true;
    }
    return u_list;
  };
  RID uset = rt_->get_cached_keyed_set_n(
      rt_->resolve_base_set, base_sh, resolve_keys,
      [&](TypedArray<Ref<RDUniform>> &out_u) { out_u = ensure_u_list(); });

  rd->draw_list_bind_render_pipeline(p_draw_list, pipe);
  rd->draw_list_bind_uniform_set(p_draw_list, uset, 0);
  rd->draw_list_draw(p_draw_list, false, 1u, 3u);

  bool u_list_vc_built = false;
  TypedArray<Ref<RDUniform>> u_list_vc;
  const bool can_use_vc =
      !is_msaa && !p_has_velocity && rt_->vert_cache_active &&
      rt_->vert_cache_dispatched && rt_->vert_cache_map_buf.is_valid() &&
      rt_->vert_cache_data_buf.is_valid() &&
      rt_->bucket_screen_bounds_buf.is_valid() && rt_->gpu_instance_count > 0u;
  auto ensure_u_list_vc = [&]() -> const TypedArray<Ref<RDUniform>> & {
    if (!u_list_vc_built) {
      u_list_vc = ensure_u_list().duplicate();
      for (int i = 0; i < u_list_vc.size(); ++i) {
        Ref<RDUniform> u = u_list_vc[i];
        if (u.is_valid()) {
          if (u->get_binding() == 5) {
            u_list_vc[i] = make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 5,
                                        rt_->vert_cache_map_buf);
          } else if (u->get_binding() == 7) {
            u_list_vc[i] = make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 7,
                                        rt_->vert_cache_data_buf);
          }
        }
      }
      u_list_vc.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 16,
                                       rt_->bucket_screen_bounds_buf));
      u_list_vc_built = true;
    }
    return u_list_vc;
  };

  for (Runtime::CustomBucketGpu &cb : rt_->custom_buckets) {
    if (!cb.valid || cb.desc.is_translucent) {
      continue;
    }
    RID csh;
    RID cpipe;
    const uint32_t bucket_id = cb.desc.bucket_id;
    const bool cutout = cb.desc.has_alpha_cutout || cb.desc.dither_translucent;
    const RID buckets = cutout ? rt_->cutout_buckets : rt_->opaque_buckets;
    const uint32_t capacity = cutout ? rt_->cutout_bucket_capacity : rt_->opaque_bucket_capacity;
    bool using_vc = false;
    if (can_use_vc && cb.vertex_cache_ready && cb.pipe_preeval.is_valid() &&
        buckets.is_valid()) {
      const bool direct_slot =
          rt_->vis_direct_cache_slot &&
          (cutout ? cb.sh_vis_cutout_vc.is_valid()
                  : (cb.desc.modifies_vertex && rt_->sh_vis_cluster_vc.is_valid()));
      const bool has_terr_sh = rt_->has_terrain_shadow;
      const bool skip_fog = !rt_->has_inline_fog;
      RID vc_sh = rt_->ensure_custom_vc_subpass_resolve_shader(
          cb, variant, has_local_lights, direct_slot, has_terr_sh, skip_fog);
      if (vc_sh.is_valid()) {
        RID vc_pipe = rt_->get_resolve_pipeline(
            p_fb_format, subpass, p_defer_fog, false, cb.desc.bucket_id, vc_sh,
            samples, p_mark_coverage, false, false, true, has_local_lights,
            direct_slot, has_terr_sh, skip_fog);
        if (vc_pipe.is_valid()) {
          csh = vc_sh;
          cpipe = vc_pipe;
          using_vc = true;
        }
      }
    }
    if (!using_vc) {
      const bool prefetch_color = p_mark_coverage && !is_msaa &&
          bucket_id < rt_->bucket_vertex_counts.size() && rt_->bucket_vertex_counts[bucket_id] != 0u &&
          !rt_->bucket_has_compact_vertices[bucket_id];
      const bool use_batch = p_mark_coverage && !is_msaa && bucket_id < rt_->bucket_resolve_features.size();
      const uint8_t features = use_batch ? rt_->bucket_resolve_features[bucket_id].uniform_key() : 0u;
      auto get_custom_pipeline = [&](bool prefetch, uint8_t feature_key) -> RID {
        csh = is_msaa ? rt_->ensure_custom_msaa_resolve_shader(cb)
                      : rt_->ensure_custom_subpass_resolve_shader(cb, variant, prefetch, feature_key, has_local_lights);
        if (!csh.is_valid()) {
          return RID();
        }
        return rt_->get_resolve_pipeline(p_fb_format, subpass, p_defer_fog, p_has_velocity,
            cb.desc.bucket_id, csh, samples, p_mark_coverage, prefetch, feature_key != 0u, false, has_local_lights);
      };
      cpipe = get_custom_pipeline(prefetch_color, features);
      if (features && !cpipe.is_valid()) {
        cpipe = get_custom_pipeline(prefetch_color, 0u);
      }
      if (prefetch_color && !cpipe.is_valid()) {
        cpipe = get_custom_pipeline(false, 0u);
      }
    }
    if (!cpipe.is_valid()) {
      continue;
    }
    RID cuset = rt_->get_custom_resolve_set_lazy(
        rs, cb, csh, uset, using_vc ? rt_->vert_cache_map_buf : RID(),
        using_vc ? rt_->vert_cache_data_buf : RID(),
        [&]() -> const TypedArray<Ref<RDUniform>> & {
          return using_vc ? ensure_u_list_vc() : ensure_u_list();
        });
    rd->draw_list_bind_render_pipeline(p_draw_list, cpipe);
    rd->draw_list_bind_uniform_set(p_draw_list, cuset, 0);
    if (using_vc) {
      FloraCacheResolvePush fcpc{};
      fcpc.work_base =
          cutout ? (rt_->cap_opaque_clusters + rt_->cap_voxels) : 0u;
      fcpc.map_base = cutout ? rt_->cap_opaque_clusters : 0u;
      fcpc.cluster_vec4s = rt_->vert_cache_cluster_vec4s;
      fcpc.bucket_id = cb.desc.bucket_id;
      const PackedByteArray &fpba =
          rt_->fill_pba_scratch(rt_->scratch_pc_16, fcpc);
      rd->draw_list_set_push_constant(p_draw_list, fpba, fpba.size());
    }
    if (!is_msaa && buckets.is_valid() && rt_->gpu_instance_count > 0u) {
      const uint32_t word = cluster_bucket_resolve_word_offset(capacity) + uint32_t(cb.desc.bucket_id) * 4u;
      rd->draw_list_draw_indirect(p_draw_list, false, buckets, word * sizeof(uint32_t), 1u, 16u);
    } else {
      rd->draw_list_draw(p_draw_list, false, 1u, using_vc ? 6u : 3u);
    }
  }
}

void FloraGpuScene::render_msaa_pre_transparent(RenderData *p_render_data) {
  if (!rt_ || !rt_->initialized || !rt_->rd || !draw_enabled_.load() ||
      !p_render_data) {
    return;
  }
  if (rt_->gpu_cell_count == 0u && !rt_->grass.is_active()) {
    return;
  }
  auto *rb = Object::cast_to<RenderSceneBuffersRD>(
      p_render_data->get_render_scene_buffers().ptr());
  if (!rb || rb->get_msaa_3d() == RenderingServer::VIEWPORT_MSAA_DISABLED) {
    return;
  }

  RD *rd = rt_->rd;
  const RD::TextureSamples samples = rb->get_texture_samples();
  if (samples == RD::TEXTURE_SAMPLES_1) {
    return;
  }
  const RID color_msaa = rb->get_color_layer(0, true);
  const RID depth_msaa = rb->get_depth_layer(0, true);
  const RID color_1x = rb->get_color_layer(0, false);
  if (!color_msaa.is_valid() || !depth_msaa.is_valid() || !color_1x.is_valid()) {
    return;
  }

  const StringName vis_ctx("flora_msaa");
  const StringName vis_name("vis_id");
  RID vis_msaa;
  if (rb->has_texture(vis_ctx, vis_name)) {
    Ref<RDTextureFormat> existing_fmt = rb->get_texture_format(vis_ctx, vis_name);
    if (existing_fmt.is_null() || existing_fmt->get_samples() != samples) {
      rb->clear_context(vis_ctx);
    } else {
      vis_msaa = rb->get_texture_slice(vis_ctx, vis_name, 0, 0, 1, 1);
    }
  }
  if (!vis_msaa.is_valid()) {
    const uint32_t vis_usage = RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT |
                               RD::TEXTURE_USAGE_INPUT_ATTACHMENT_BIT;
    rb->create_texture(vis_ctx, vis_name, RD::DATA_FORMAT_R32_UINT, vis_usage,
                       samples, Vector2i(), 1, 1, true, true);
    if (rb->has_texture(vis_ctx, vis_name)) {
      vis_msaa = rb->get_texture_slice(vis_ctx, vis_name, 0, 0, 1, 1);
    }
  }
  if (!vis_msaa.is_valid()) {
    return;
  }

  TypedArray<RID> textures;
  textures.push_back(color_msaa); // 0: color MSAA (color_idx 0)
  textures.push_back(depth_msaa); // 1: depth+stencil MSAA
  textures.push_back(vis_msaa);   // 2: R32_UINT vis MSAA (color_idx 1)
  textures.push_back(color_1x);   // 3: resolved 1x color (color_idx 2)

  Ref<RDFramebufferPass> pass0;
  pass0.instantiate();
  {
    PackedInt32Array c0;
    c0.push_back(2);
    pass0->set_color_attachments(c0);
    pass0->set_depth_attachment(1);
    PackedInt32Array p0;
    p0.push_back(0);
    pass0->set_preserve_attachments(p0);
  }

  Ref<RDFramebufferPass> pass1;
  pass1.instantiate();
  {
    PackedInt32Array in1;
    in1.push_back(2);
    pass1->set_input_attachments(in1);
    PackedInt32Array c1;
    c1.push_back(0);
    pass1->set_color_attachments(c1);
    PackedInt32Array r1;
    r1.push_back(3);
    pass1->set_resolve_attachments(r1);
    pass1->set_depth_attachment(1);
  }

  TypedArray<Ref<RDFramebufferPass>> passes;
  passes.push_back(pass0);
  passes.push_back(pass1);

  const RID fb = FramebufferCacheRD::get_cache_multipass(textures, passes, 1);
  if (!fb.is_valid()) {
    return;
  }
  const int64_t fb_fmt = rd->framebuffer_get_format(fb);

  PackedColorArray clear_colors;
  clear_colors.push_back(Color(0, 0, 0, 0));
  clear_colors.push_back(Color(0, 0, 0, 0));
  clear_colors.push_back(Color(0, 0, 0, 0));
  const BitField<RD::DrawFlags> clear_flags =
      RD::DRAW_CLEAR_COLOR_1 | RD::DRAW_IGNORE_COLOR_2;

  rd->draw_command_begin_label("Flora MSAA Vis+Resolve",
                               Color(0.2f, 0.7f, 0.3f, 1.0f));
  int64_t dl = rd->draw_list_begin(fb, clear_flags, clear_colors, 0.0f, 0);
  record_vis_subpass(dl, fb_fmt, 0, samples);
  dl = rd->draw_list_switch_to_next_pass();
  record_resolve_subpass(dl, fb_fmt, 1, vis_msaa, false, false, samples);
  if (rt_->has_any_translucent_clusters && rt_->gpu_instance_count > 0u) {
    record_translucent_pass(dl, fb_fmt, 1, samples);
  }
  rd->draw_list_end();
  rd->draw_command_end_label();
}

void FloraGpuScene::record_translucent_pass(int64_t p_draw_list,
                                            int64_t p_fb_format,
                                            int32_t subpass,
                                            RD::TextureSamples samples) {
  if (!rt_ || !rt_->initialized || !rt_->rd || !draw_enabled_.load() ||
      !rt_->has_any_translucent_clusters || rt_->gpu_instance_count == 0u) {
    return;
  }
  RD *rd = rt_->rd;
  auto *rs = RenderingServer::get_singleton();
  const float frame_mod = rt_->curr_frame_mod;
  const uint32_t translucent_work_ofs =
      rt_->cap_opaque_clusters + rt_->cap_voxels + rt_->cap_woody_cutouts +
      rt_->cap_grass_cutouts;

  TypedArray<Ref<RDUniform>> shared_u;
  rt_->append_shared_resolve_bindings(shared_u);

  auto draw_translucent_bucket =
      [&](uint8_t bucket_id, bool additive,
          const Runtime::CustomBucketGpu *custom_cb) {
        const RID sh = custom_cb ? custom_cb->sh_translucent
                                 : rt_->ensure_std_translucent_shader();
        if (!sh.is_valid()) {
          return;
        }
        const RD::PolygonCullMode cull_m =
            (!custom_cb || custom_cb->desc.cull_disabled)
                ? RD::POLYGON_CULL_DISABLED
                : RD::POLYGON_CULL_BACK;
        RID pipe = rt_->get_translucent_pipeline(
            p_fb_format, subpass, sh, cull_m, additive, bucket_id, samples);
        if (!pipe.is_valid()) {
          return;
        }
        TypedArray<Ref<RDUniform>> u_list =
            custom_cb ? shared_u.duplicate() : shared_u;
        if (custom_cb) {
          rt_->append_custom_bucket_bindings(rs, u_list, *custom_cb);
        }
        RID bind_uset = UniformSetCacheRD::get_cache(sh, 0, u_list);
        if (!bind_uset.is_valid()) {
          return;
        }

        ClusterVisPush pc{};
        store_projection_col_major(rt_->curr_view_proj, pc.view_proj);
        pc.wind_flutter_time[0] = rt_->last_time_sec;
        pc.wind_flutter_time[1] = 0.08f;
        pc.wind_flutter_time[3] = frame_mod;
        pc.cam_pos_world[0] = rt_->curr_cam_pos.x;
        pc.cam_pos_world[1] = rt_->curr_cam_pos.y;
        pc.cam_pos_world[2] = rt_->curr_cam_pos.z;
        std::memcpy(pc.wind_params, rt_->curr_wind_params,
                    sizeof(pc.wind_params));
        pc.bucket_and_ofs[0] = translucent_work_ofs;
        pc.bucket_and_ofs[1] = additive ? 1u : 0u;
        pc.bucket_and_ofs[2] = bucket_id;
        pc.bucket_and_ofs[3] = translucent_work_ofs;
        const PackedByteArray &pba =
            rt_->fill_pba_scratch(rt_->scratch_pc_128, pc);
        rd->draw_list_bind_render_pipeline(p_draw_list, pipe);
        rd->draw_list_bind_uniform_set(p_draw_list, bind_uset, 0);
        rd->draw_list_set_push_constant(p_draw_list, pba, pba.size());
        rd->draw_list_draw_indirect(p_draw_list, false, rt_->indirect_cmd_buf,
                                    76u * sizeof(uint32_t), 1u, 16u);
      };

  if (rt_->has_std_translucent_mix) {
    draw_translucent_bucket(0u, false, nullptr);
  }
  for (const Runtime::CustomBucketGpu &cb : rt_->custom_buckets) {
    if (cb.valid && cb.desc.is_translucent && !cb.desc.blend_additive) {
      draw_translucent_bucket(cb.desc.bucket_id, false, &cb);
    }
  }
  if (rt_->has_std_translucent_add) {
    draw_translucent_bucket(0u, true, nullptr);
  }
  for (const Runtime::CustomBucketGpu &cb : rt_->custom_buckets) {
    if (cb.valid && cb.desc.is_translucent && cb.desc.blend_additive) {
      draw_translucent_bucket(cb.desc.bucket_id, true, &cb);
    }
  }
}

void FloraGpuScene::_on_subpass_resolve(int64_t p_draw_list,
                                        int64_t p_fb_format, int64_t p_subpass,
                                        Object *p_render_data_obj,
                                        bool p_defer_fog, bool p_has_velocity, bool p_mark_coverage) {
  if (!rt_ || !rt_->initialized || !rt_->rd || !draw_enabled_.load()) {
    return;
  }
  auto *render_data = Object::cast_to<RenderData>(p_render_data_obj);
  if (!render_data) {
    return;
  }
  auto *rb = Object::cast_to<RenderSceneBuffersRD>(
      render_data->get_render_scene_buffers().ptr());
  if (!rb) {
    return;
  }

  RD *rd = rt_->rd;
  if (p_subpass <= -2) {
    if (!rt_->has_any_translucent_clusters || rt_->gpu_instance_count == 0u) {
      return;
    }
    if (p_draw_list > 0) {
      record_translucent_pass(p_draw_list, p_fb_format,
                              static_cast<int32_t>(-p_subpass - 2),
                              RD::TEXTURE_SAMPLES_1);
      return;
    }
    const RID color_1x = rb->get_color_layer(0, false);
    const RID depth_1x = rb->get_depth_layer(0, false);
    if (!color_1x.is_valid() || !depth_1x.is_valid()) {
      return;
    }
    TypedArray<RID> tr_tex;
    tr_tex.push_back(color_1x);
    tr_tex.push_back(depth_1x);
    Ref<RDFramebufferPass> tr_pass;
    tr_pass.instantiate();
    PackedInt32Array tr_col;
    tr_col.push_back(0);
    tr_pass->set_color_attachments(tr_col);
    tr_pass->set_depth_attachment(1);
    TypedArray<Ref<RDFramebufferPass>> tr_passes;
    tr_passes.push_back(tr_pass);
    const RID tr_fb = FramebufferCacheRD::get_cache_multipass(
        tr_tex, tr_passes, rb->get_view_count());
    if (!tr_fb.is_valid()) {
      return;
    }
    const int64_t tr_fmt = rd->framebuffer_get_format(tr_fb);
    rd->draw_command_begin_label("Flora Translucent Pass",
                                 Color(0.3f, 0.8f, 0.5f, 1.0f));
    const int64_t dl = rd->draw_list_begin(tr_fb);
    if (dl > 0) {
      record_translucent_pass(dl, tr_fmt, 0, RD::TEXTURE_SAMPLES_1);
      rd->draw_list_end();
    }
    rd->draw_command_end_label();
    return;
  }

  const RID vis_layer = rb->get_flora_vis_layer(0);
  if (!vis_layer.is_valid()) {
    return;
  }

  if (p_subpass >= 0) {
    record_resolve_subpass(p_draw_list, p_fb_format,
                           static_cast<int32_t>(p_subpass), vis_layer,
                           p_defer_fog, p_has_velocity, RD::TEXTURE_SAMPLES_1, p_mark_coverage);
    return;
  }

  auto *rs = RenderingServer::get_singleton();

  // Desktop IMR 8x8 Tile VisID Bitmask DispatchIndirect Compute Resolve.
  rt_->ensure_desktop_tile_buffer();
  const Vector2i sz = rb->get_internal_size();
  const RID color_layer = rb->get_color_layer(0, false);
  const RID vel_layer =
      p_has_velocity ? rb->get_velocity_layer(0, false) : RID();
  const bool use_vel = p_has_velocity && vel_layer.is_valid();
  const int v_idx = use_vel ? 1 : 0;
  if (!color_layer.is_valid() || !rt_->ensure_desktop_compute_pipelines(v_idx)) {
    return;
  }
  for (Runtime::CustomBucketGpu &cb : rt_->custom_buckets) {
    if (cb.valid && !cb.desc.is_translucent) {
      rt_->ensure_custom_desktop_compute(cb, v_idx);
    }
  }

  const int64_t cl = rd->compute_list_begin();

  // Pass A: Classify 8x8 tiles containing >= 1 non-zero VisID pixel.
  TypedArray<Ref<RDUniform>> cls_u;
  cls_u.push_back(make_uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0,
                               rt_->sampler_nearest_clamp, vis_layer));
  cls_u.push_back(
      make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1, rt_->indirect_cmd_buf));
  cls_u.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 2,
                               rt_->active_screen_tiles_buf));
  RID cls_uset =
      UniformSetCacheRD::get_cache(rt_->sh_tile_classify, 0, cls_u);

  ClassifyTilesPush cpc{{sz.x, sz.y}, kMaxActiveScreenTiles, 0u};
  const PackedByteArray &cpba =
      rt_->fill_pba_scratch(rt_->scratch_pc_16, cpc);
  rd->compute_list_bind_compute_pipeline(cl, rt_->pipe_tile_classify);
  rd->compute_list_bind_uniform_set(cl, cls_uset, 0);
  rd->compute_list_set_push_constant(cl, cpba, cpba.size());
  rd->compute_list_dispatch(cl, static_cast<uint32_t>((sz.x + 7) / 8),
                            static_cast<uint32_t>((sz.y + 7) / 8), 1u);
  rd->compute_list_add_barrier(cl);

  // Pass B: DispatchIndirect Resolve ONLY on active Flora 8x8 tiles!
  const bool has_custom = !rt_->custom_buckets.empty();
  {
    TypedArray<Ref<RDUniform>> res_u;
    res_u.push_back(make_uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0,
                                 rt_->sampler_nearest_clamp, vis_layer));
    rt_->append_shared_resolve_bindings(res_u);
    res_u.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 16,
                                 rt_->active_screen_tiles_buf));
    res_u.push_back(make_uniform(RD::UNIFORM_TYPE_IMAGE, 17, color_layer));
    if (use_vel) {
      res_u.push_back(make_uniform(RD::UNIFORM_TYPE_IMAGE, 18, vel_layer));
    }
    RID res_uset = UniformSetCacheRD::get_cache(
        rt_->sh_tile_compute_resolve[v_idx], 0, res_u);

    ComputeResolvePush rpc{has_custom ? 1u : 0u, 0u, 0u, 0u};
    const PackedByteArray &rpba =
        rt_->fill_pba_scratch(rt_->scratch_pc_16, rpc);
    rd->compute_list_bind_compute_pipeline(
        cl, rt_->pipe_tile_compute_resolve[v_idx]);
    rd->compute_list_bind_uniform_set(cl, res_uset, 0);
    rd->compute_list_set_push_constant(cl, rpba, rpba.size());
    rd->compute_list_dispatch_indirect(cl, rt_->indirect_cmd_buf,
                                       36u * sizeof(uint32_t));
  }

  for (const Runtime::CustomBucketGpu &cb : rt_->custom_buckets) {
    if (!cb.valid || cb.desc.is_translucent ||
        !cb.pipe_compute[v_idx].is_valid()) {
      continue;
    }
    rd->compute_list_add_barrier(cl);
    TypedArray<Ref<RDUniform>> cres_u;
    cres_u.push_back(make_uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0,
                                  rt_->sampler_nearest_clamp, vis_layer));
    rt_->append_shared_resolve_bindings(cres_u);
    cres_u.push_back(make_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 16,
                                  rt_->active_screen_tiles_buf));
    cres_u.push_back(make_uniform(RD::UNIFORM_TYPE_IMAGE, 17, color_layer));
    if (use_vel) {
      cres_u.push_back(make_uniform(RD::UNIFORM_TYPE_IMAGE, 18, vel_layer));
    }
    rt_->append_custom_bucket_bindings(rs, cres_u, cb);
    RID cres_uset =
        UniformSetCacheRD::get_cache(cb.sh_compute[v_idx], 0, cres_u);

    ComputeResolvePush crpc{1u, cb.desc.bucket_id, 0u, 0u};
    const PackedByteArray &crpba =
        rt_->fill_pba_scratch(rt_->scratch_pc_16, crpc);
    rd->compute_list_bind_compute_pipeline(cl, cb.pipe_compute[v_idx]);
    rd->compute_list_bind_uniform_set(cl, cres_uset, 0);
    rd->compute_list_set_push_constant(cl, crpba, crpba.size());
    rd->compute_list_dispatch_indirect(cl, rt_->indirect_cmd_buf,
                                       36u * sizeof(uint32_t));
  }

  rd->compute_list_end();
}

uint64_t flora_registry_epoch() noexcept {
  return flora_registry_epoch_counter().load(std::memory_order_acquire);
}

namespace {
std::atomic<uint64_t> &flora_light_epoch_counter() {
  static std::atomic<uint64_t> c{1u};
  return c;
}
} // namespace

uint64_t flora_light_node_epoch() noexcept {
  return flora_light_epoch_counter().load(std::memory_order_acquire);
}

void notify_flora_light_nodes_changed() noexcept {
  flora_light_epoch_counter().fetch_add(1u, std::memory_order_release);
}

void collect_flora_local_light_nodes(Node *root,
                                     std::vector<uint64_t> &out_ids) {
  out_ids.clear();
  if (!root || root->is_queued_for_deletion()) {
    return;
  }
  std::vector<Node *> stack;
  stack.reserve(64u);
  stack.push_back(root);
  while (!stack.empty()) {
    Node *cur = stack.back();
    stack.pop_back();
    if (!cur || cur->is_queued_for_deletion()) {
      continue;
    }
    if (cur != root && cur->get_class() == "EcsWorld") {
      continue;
    }
    if (is_collision_body_node(cur)) {
      continue;
    }
    if (Object::cast_to<OmniLight3D>(cur) || Object::cast_to<SpotLight3D>(cur)) {
      out_ids.push_back(cur->get_instance_id());
    }
    const int n = cur->get_child_count();
    for (int i = n - 1; i >= 0; --i) {
      if (Node *ch = cur->get_child(i)) {
        stack.push_back(ch);
      }
    }
  }
}

FloraLocalLightDesc extract_flora_local_light_desc(Node3D *light_node,
                                                   bool &out_is_spot) {
  out_is_spot = false;
  FloraLocalLightDesc desc{};
  auto *l3d = Object::cast_to<Light3D>(light_node);
  if (!l3d) {
    desc.range = 0.0f;
    return desc;
  }
  const Transform3D xf = l3d->get_global_transform();
  desc.world_pos = xf.origin;
  desc.range = std::max(l3d->get_param(Light3D::PARAM_RANGE), 0.0f);
  const Color lc = l3d->get_color().srgb_to_linear();
  const float e = std::max(l3d->get_param(Light3D::PARAM_ENERGY), 0.0f);
  desc.linear_color_energy = Vector3(lc.r * e, lc.g * e, lc.b * e);
  desc.attenuation =
      std::clamp(l3d->get_param(Light3D::PARAM_ATTENUATION), 0.0f, 16.0f);
  if (Object::cast_to<SpotLight3D>(l3d)) {
    out_is_spot = true;
    Vector3 d = -xf.basis.get_column(2);
    desc.spot_dir = (d.length_squared() > 1e-8f) ? d.normalized()
                                                 : Vector3(0.0f, -1.0f, 0.0f);
    const float ang_deg =
        std::clamp(l3d->get_param(Light3D::PARAM_SPOT_ANGLE), 0.05f, 179.9f);
    desc.cos_spot_angle = std::cos(Math::deg_to_rad(ang_deg));
    const float spot_att = std::clamp(
        l3d->get_param(Light3D::PARAM_SPOT_ATTENUATION), 1e-3f, 64.0f);
    desc.inv_spot_attenuation = 1.0f / spot_att;
  } else {
    desc.spot_dir = Vector3(0.0f, -1.0f, 0.0f);
    desc.cos_spot_angle = -2.0f;
    desc.inv_spot_attenuation = 1.0f;
  }
  return desc;
}

Ref<FloraGpuScene> find_flora_gpu_scene(Node3D *scene_root,
                                        uint64_t *out_world_env_id) {
  if (!scene_root) {
    return {};
  }
  Node3D *top = resolve_top_scene_node3d(scene_root);
  const uint64_t top_id = top->get_instance_id();
  std::lock_guard<std::mutex> lock(flora_registry_mutex());
  auto &slots = scene_flora_slots();
  auto it = slots.find(top_id);
  if (it == slots.end()) {
    return {};
  }
  auto *flora =
      Object::cast_to<FloraGpuScene>(ObjectDB::get_instance(it->second.flora_id));
  auto *we = Object::cast_to<WorldEnvironment>(
      ObjectDB::get_instance(it->second.world_env_id));
  if (!flora || !we || we->is_queued_for_deletion()) {
    slots.erase(it);
    flora_registry_epoch_counter().fetch_add(1u, std::memory_order_release);
    return {};
  }
  if (out_world_env_id) {
    *out_world_env_id = it->second.world_env_id;
  }
  return Ref<FloraGpuScene>(flora);
}

Ref<FloraGpuScene> mount_flora_gpu_scene(Node3D *scene_root,
                                         const void *world_owner) {
  if (!scene_root && !world_owner) {
    return {};
  }
  if (scene_root && scene_root->is_inside_tree()) {
    Ref<FloraGpuScene> existing = find_flora_gpu_scene(scene_root);
    if (existing.is_valid()) {
      return existing;
    }
  }
  // Blueprint / async_loader slice build phase: coalesce all sibling blueprints
  // (Terrain, _layout scatter, ChunkStream, etc.) into one per-WorldLoader
  // FloraGpuScene until attach_world_flora_to_scene_root runs AFTER
  // ensure_default_lighting — even when scene_root is already inside SceneTree
  // during async_loader frame slices!
  if (world_owner) {
    std::lock_guard<std::mutex> lock(flora_registry_mutex());
    if (attached_flora_worlds().count(world_owner) == 0u) {
      Ref<FloraGpuScene> &slot = pending_world_flora()[world_owner];
      if (slot.is_null()) {
        slot.instantiate();
      }
      return slot;
    }
  }

  if (!scene_root) {
    return {};
  }
  Node3D *top = resolve_top_scene_node3d(scene_root);
  Ref<FloraGpuScene> existing = find_flora_gpu_scene(top);
  if (existing.is_valid()) {
    return existing;
  }

  WorldEnvironment *env_node = find_world_environment_fast(top);
  if (!env_node) {
    env_node = memnew(WorldEnvironment);
    env_node->set_name("WorldEnvironment");
    top->add_child(env_node);
  }

  Ref<FloraGpuScene> flora =
      extract_compositor_flora(env_node->get_compositor());
  if (flora.is_null()) {
    std::lock_guard<std::mutex> lock(flora_registry_mutex());
    if (world_owner) {
      auto pit = pending_world_flora().find(world_owner);
      if (pit != pending_world_flora().end()) {
        flora = pit->second;
        pending_world_flora().erase(pit);
      }
    }
    if (flora.is_null()) {
      flora.instantiate();
    }
  }
  bind_flora_to_world_env(env_node, flora);
  {
    std::lock_guard<std::mutex> lock(flora_registry_mutex());
    scene_flora_slots()[top->get_instance_id()] = {
        flora->get_instance_id(), env_node->get_instance_id()};
    flora_registry_epoch_counter().fetch_add(1u, std::memory_order_release);
  }
  return flora;
}

void attach_world_flora_to_scene_root(const void *world_owner,
                                      Node3D *scene_root) {
  if (!world_owner || !scene_root) {
    return;
  }
  Ref<FloraGpuScene> pending;
  {
    std::lock_guard<std::mutex> lock(flora_registry_mutex());
    attached_flora_worlds().insert(world_owner);
    auto pit = pending_world_flora().find(world_owner);
    if (pit == pending_world_flora().end()) {
      return;
    }
    pending = pit->second;
    pending_world_flora().erase(pit);
  }
  if (pending.is_null()) {
    return;
  }
  Node3D *top = resolve_top_scene_node3d(scene_root);
  WorldEnvironment *env_node = find_world_environment_fast(top);
  if (!env_node) {
    env_node = memnew(WorldEnvironment);
    env_node->set_name("WorldEnvironment");
    top->add_child(env_node);
  }
  bind_flora_to_world_env(env_node, pending);
  {
    std::lock_guard<std::mutex> lock(flora_registry_mutex());
    scene_flora_slots()[top->get_instance_id()] = {
        pending->get_instance_id(), env_node->get_instance_id()};
    flora_registry_epoch_counter().fetch_add(1u, std::memory_order_release);
  }
  pending->sync_pending_entity_nodes();
}

void forget_flora_world_owner(const void *world_owner) {
  if (!world_owner) {
    return;
  }
  std::lock_guard<std::mutex> lock(flora_registry_mutex());
  pending_world_flora().erase(world_owner);
  attached_flora_worlds().erase(world_owner);
}

} // namespace ANGE
