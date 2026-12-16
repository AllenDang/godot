#pragma once

#include "core/math/transform_3d.h"

#include "core/math/color.h"
#include "core/math/vector2.h"
#include "core/math/vector3.h"
#include "core/math/vector4.h"
#include "core/templates/rid.h"

// Environment-local directional radiance and transmittance. Noise volumes are immutable RD textures shared by all active cloud environments.
namespace HemioctCloudCache {
struct Field {
	RID params, base, erosion, weather, sky, transmittance, repeat, clamp;
	Vector4 drift;
	RID probe;
	bool reset_history = false;
	bool flashing = false;
	RID weather_max, nearest_repeat;
	Vector2 shell_km;
};
const Field &field(RID env);
void init_rainbow();
RID rainbow_lut();
RID weather_probe(RID env);
Vector2 wind_offset(RID env, const Vector4 &wind, float time);
RID shadow(RID env, float *control = nullptr, float *origin = nullptr);
void update(RID env, const Transform3D &camera, const Vector3 &sun, const Color &light, float energy, double time, uint64_t frame);
void release(RID env);
void shutdown();
RID texture(RID env);
RID erosion_texture();
RID fog_noise_texture();
RID erosion_curl_texture();
Vector3 origin(RID env);
uint64_t generation(RID env);
} //namespace HemioctCloudCache
