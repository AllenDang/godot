/**************************************************************************/
/*  water_view_medium.cpp                                                 */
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

#include "water_view_medium.h"

#include "core/os/mutex.h"
#include "core/templates/hash_map.h"
#include "servers/rendering/storage/water_budget_view.h"

namespace {
struct CameraMedium {
	RID camera;
	WaterViewMedium medium;
	WaterNearSource source;
};
Mutex medium_mutex;
HashMap<RID, CameraMedium> media;
struct CameraHeightGrid {
	RID camera;
	WaterHeightGrid grid;
};
HashMap<RID, CameraHeightGrid> grids;
} //namespace
void set_viewport_water_medium(RID target, RID camera, Vector4 waterline, Vector4 extinction, Vector4 scatter,
		const PackedFloat32Array &profile, Vector4 control, Vector4 endpoints,
		Vector4 domain, Vector4 wake, RID displacement, RID bed, RID wave) {
	MutexLock lock(medium_mutex);
	if (!extinction.w && scatter.w <= 0) {
		const CameraMedium *old = media.getptr(target);
		if (old && old->camera == camera) {
			media.erase(target);
		}
		return;
	}
	auto &entry = media[target];
	entry.camera = camera;
	entry.source = { endpoints, domain, wake, displacement, bed, wave };
	entry.medium.profile = {};
	if (extinction.w && profile.size() == 32) {
		memcpy(entry.medium.profile.samples, profile.ptr(), sizeof(entry.medium.profile.samples));
		for (int i = 0; i < 4; ++i) {
			entry.medium.profile.control[i] = control[i];
		}
	}
	for (int i = 0; i < 4; ++i) {
		entry.medium.optics.waterline[i] = waterline[i];
		entry.medium.optics.extinction[i] = extinction[i];
		entry.medium.optics.scatter[i] = scatter[i];
	}
}
WaterViewMedium get_viewport_water_medium(RID target, WaterNearSource *source) {
	MutexLock lock(medium_mutex);
	const CameraMedium *entry = media.getptr(target);
	if (!entry) {
		return {};
	}
	if (source) {
		*source = entry->source;
	}
	auto medium = entry->medium;
	get_water_ray_controls(target, medium.optics.ray_controls);
	if (medium.optics.extinction[3] > 1.5f) {
		medium.optics.ray_controls[1] = 1;
	}
	return medium;
}

void set_viewport_water_height_grid(RID target, RID camera, RID texture, Vector2 origin, float inv_span, Vector4 wind,
		RID ocean_normals, Vector2 sea_origin, RID wave_texture) {
	MutexLock lock(medium_mutex);
	if (texture.is_null()) {
		const auto *old = grids.getptr(target);
		if (old && old->camera == camera) {
			grids.erase(target);
		}
		return;
	}
	grids[target] = { camera, { texture, origin, inv_span, wind, ocean_normals, sea_origin, wave_texture } };
}

bool is_viewport_water_height_grid(RID texture) {
	MutexLock lock(medium_mutex);
	for (const auto &entry : grids) {
		if (entry.value.grid.texture == texture) {
			return true;
		}
	}
	return false;
}

WaterHeightGrid get_viewport_water_height_grid(RID target) {
	MutexLock lock(medium_mutex);
	const auto *entry = grids.getptr(target);
	return entry ? entry->grid : WaterHeightGrid{};
}
