#pragma once

#include "core/math/transform_3d.h"

#include "core/math/color.h"
#include "core/math/vector3.h"
#include "core/templates/rid.h"

// Environment-local directional radiance and transmittance. Noise and the default
// envelope are immutable RD textures shared by all active cloud environments.
namespace HemioctCloudCache {
float thickness(float base_m);
void update(RID env, const Transform3D &camera, const Vector3 &sun, const Color &light, float energy, double time, uint64_t frame);
void release(RID env);
void shutdown();
RID texture(RID env);
RID erosion_texture();
Vector3 origin(RID env);
uint64_t generation(RID env);
} //namespace HemioctCloudCache
