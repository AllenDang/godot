/**************************************************************************/
/*  water_view_medium.h                                                   */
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
#include "core/math/vector2.h"
#include "core/math/vector4.h"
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
	float control[4]{}; // Valid, amplitude/wavelength (then distance bounds), near-column depth.

	// Match water_view_distance_bounds for views drawn before or without GPU projection.
	void set_distance_bounds(const float *corners) {
		float lo = MIN(MIN(corners[0], corners[1]), MIN(corners[2], corners[3]));
		float hi = MAX(MAX(corners[0], corners[1]), MAX(corners[2], corners[3]));
		if (control[0] >= 0.5f) {
			float p_min = samples[0], p_max = samples[0];
			for (float sample : samples) {
				p_min = MIN(p_min, sample);
				p_max = MAX(p_max, sample);
			}
			lo = lo + p_min - 0.005f;
			hi = hi + p_max + 0.005f;
		}
		control[1] = lo;
		control[2] = hi;
	}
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
