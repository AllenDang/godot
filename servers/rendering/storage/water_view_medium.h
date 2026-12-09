#pragma once
#include "core/math/vector4.h"
#include "core/templates/rid.h"

// std140 layout consumed by the unified material, tile lighting and sky.
struct WaterViewMedium {
  float waterline[4]{};
  float extinction[4]{};
  float scatter[4]{};
  float ray_controls[4]{}; // gain and diagnostic time freeze
};
void set_viewport_water_medium(RID target, RID camera, Vector4 waterline,
                              Vector4 extinction, Vector4 scatter);
WaterViewMedium get_viewport_water_medium(RID target);
