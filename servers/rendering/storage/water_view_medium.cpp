#include "water_view_medium.h"
#include "water_budget_view.h"
#include "core/os/mutex.h"
#include "core/templates/hash_map.h"

namespace {
struct CameraMedium { RID camera; WaterViewMedium medium; };
Mutex medium_mutex;
HashMap<RID,CameraMedium> media;
}
void set_viewport_water_medium(RID target,RID camera,Vector4 waterline,Vector4 extinction,Vector4 scatter) {
  MutexLock lock(medium_mutex);
  if (!extinction.w) {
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
