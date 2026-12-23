/**************************************************************************/
/*  hemioct_cloud_cache.h                                                 */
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

#include "core/math/color.h"
#include "core/math/transform_3d.h"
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
