#pragma once
#include "core/math/vector4.h"
#include "core/math/vector2.h"
#include "core/templates/rid.h"
#include "core/variant/variant.h"

// std140 layout consumed by the unified material, tile lighting and sky.
struct WaterViewOptics {
  float waterline[4]{};
  float extinction[4]{};
  float scatter[4]{};
  float ray_controls[4]{}; // gain, diagnostic time freeze, unified primary sun XZ
};
struct WaterNearProfile {
  float samples[32]{}; // Signed residual relative to the four-corner plane.
  float control[4]{}; // Valid, amplitude, wavelength, near-column depth.
};
struct WaterViewMedium {
  WaterViewOptics optics;
  WaterNearProfile profile;
};
static_assert(offsetof(WaterViewMedium, profile) == 64);
static_assert(sizeof(WaterViewMedium) == 64 + 144);
struct WaterNearSource {
  Vector4 endpoints; // Left/right world XZ
  Vector4 domain; // Water origin XZ, ocean span XZ
  Vector4 wake; // SWE origin XZ and blend
  RID displacement, bed, wave;
};
void set_viewport_water_medium(RID target, RID camera, Vector4 waterline, Vector4 extinction, Vector4 scatter,
                               const PackedFloat32Array &profile, Vector4 control, Vector4 endpoints,
                               Vector4 domain, Vector4 wake, RID displacement, RID bed, RID wave);
WaterViewMedium get_viewport_water_medium(RID target, WaterNearSource *source = nullptr);

struct WaterHeightGrid {
  RID texture;
  Vector2 origin;
  float inv_span = 0;
  Vector4 wind;
  RID ocean_normals;
  Vector2 sea_origin;
  RID wave_texture;
};
void set_viewport_water_height_grid(RID target, RID camera, RID texture, Vector2 origin, float inv_span, Vector4 wind,
                                    RID ocean_normals, Vector2 sea_origin, RID wave_texture);
WaterHeightGrid get_viewport_water_height_grid(RID target);
bool is_viewport_water_height_grid(RID texture);
