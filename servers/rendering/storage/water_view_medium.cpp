#include "water_view_medium.h"
#include "water_budget_view.h"
#include "core/os/mutex.h"
#include "core/templates/hash_map.h"

namespace {
struct CameraMedium { RID camera; WaterViewMedium medium; };
Mutex medium_mutex;
HashMap<RID,CameraMedium> media;
struct CameraHeightGrid { RID camera; WaterHeightGrid grid; };
HashMap<RID, CameraHeightGrid> grids;
}
void set_viewport_water_medium(RID target,RID camera,Vector4 waterline,Vector4 extinction,Vector4 scatter) {
  MutexLock lock(medium_mutex);
  if (!extinction.w && scatter.w <= 0) {
    const CameraMedium *old=media.getptr(target);
    if (old && old->camera==camera) media.erase(target);
    return;
  }
  auto &entry=media[target];
  entry.camera=camera;
  for (int i=0;i<4;++i) {
    entry.medium.waterline[i]=waterline[i];
    entry.medium.extinction[i]=extinction[i];
    entry.medium.scatter[i]=scatter[i];
  }
}
WaterViewMedium get_viewport_water_medium(RID target) {
  MutexLock lock(medium_mutex);
  const CameraMedium *entry=media.getptr(target);
  if (!entry) return {};
  auto medium = entry->medium;
  get_water_ray_controls(target, medium.ray_controls);
  if (medium.extinction[3] > 1.5f) medium.ray_controls[1] = 1;
  return medium;
}

void set_viewport_water_height_grid(RID target, RID camera, RID texture, Vector2 origin, float inv_span, Vector4 wind,
                                    RID ocean_normals, Vector2 sea_origin, RID wave_texture) {
  MutexLock lock(medium_mutex);
  if (texture.is_null()) {
    const auto *old = grids.getptr(target);
    if (old && old->camera == camera) grids.erase(target);
    return;
  }
  grids[target] = {camera, {texture, origin, inv_span, wind, ocean_normals, sea_origin, wave_texture}};
}

WaterHeightGrid get_viewport_water_height_grid(RID target) {
  MutexLock lock(medium_mutex);
  const auto *entry = grids.getptr(target);
  return entry ? entry->grid : WaterHeightGrid{};
}
