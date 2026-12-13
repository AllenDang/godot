#pragma once
#include "core/math/vector4.h"
#include "core/math/vector2.h"
#include "core/templates/rid.h"

// std140 layout consumed by the unified material, tile lighting and sky.
struct WaterViewMedium {
  float waterline[4]{};
  float extinction[4]{};
  float scatter[4]{};
  float ray_controls[4]{}; // gain, diagnostic time freeze, unified primary sun XZ
};
void set_viewport_water_medium(RID target, RID camera, Vector4 waterline,
                              Vector4 extinction, Vector4 scatter);
WaterViewMedium get_viewport_water_medium(RID target);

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
