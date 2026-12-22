/**************************************************************************/
/*  water_budget_view.cpp                                                 */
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

#include "water_budget_view.h"

#include "core/object/class_db.h"
#include "core/os/mutex.h"
#include "core/templates/hash_map.h"

namespace {
Mutex budget_mutex;
HashMap<RID, WaterBudgetView *> views;
HashMap<RID, RID> viewport_targets;
WaterBudgetView **lookup(RID viewport) {
	const RID *target = viewport_targets.getptr(viewport);
	return target ? views.getptr(*target) : nullptr;
}

Dictionary budget_state(RID viewport) {
	MutexLock lock(budget_mutex);
	Dictionary result;
	auto view = lookup(viewport);
	if (!view) {
		return result;
	}
	const auto &s = (*view)->governor;
	result["ppr_dispatches"] = (*view)->ppr_dispatches;
	result["rt_active"] = (*view)->tlas_instances > 0;
	result["tlas_instances"] = (*view)->tlas_instances;
	result["coverage"] = s.coverage;
	result["pyramid_active"] = s.pyramid.active;
	result["high_fx_active"] = s.high_fx.active;
	result["budget_level"] = s.budget_level;
	result["ssr_steps"] = (*view)->tlas_instances ? 8 : s.ssr_steps();
	result["low_absorption"] = s.budget_level == 4 || s.screen_quality == 0;
	result["ema_frame_gpu_ms"] = s.ema_frame_gpu_ms;
	result["ema_water_gpu_ms"] = s.ema_water_gpu_ms;
	result["ema_water_upper_ms"] = s.ema_water_upper_ms;
	result["hot_frames"] = s.hot_frames;
	result["cool_frames"] = s.cool_frames;
	result["pyramid_switches"] = s.pyramid.switches;
	result["high_fx_switches"] = s.high_fx.switches;
	result["budget_switches"] = s.budget_switches;
	return result;
}

int budget_level(RID viewport) {
	MutexLock lock(budget_mutex);
	auto view = lookup(viewport);
	return view ? (*view)->governor.budget_level : 0;
}

void freeze_budget(RID viewport, bool frozen) {
	MutexLock lock(budget_mutex);
	if (auto view = lookup(viewport)) {
		(*view)->frozen = frozen;
		if (frozen) {
			(*view)->governor.reset_timing();
		}
	}
}

void record_sample(RID viewport, double coverage, double frame_ms, double water_ms) {
	MutexLock lock(budget_mutex);
	auto entry = lookup(viewport);
	ERR_FAIL_NULL(entry);
	auto &v = **entry;
	ERR_FAIL_COND(!std::isfinite(coverage) || coverage > 1);
	v.injected = coverage >= 0;
	if (v.injected) {
		if (!v.frozen) {
			v.governor.sample(frame_ms, water_ms);
		}
		v.governor.route(coverage * v.viewport_pixels, v.viewport_pixels, v.eligible, v.governor.screen_quality);
	}
}
} // namespace

void register_water_budget_target(RID viewport, RID target) {
	MutexLock lock(budget_mutex);
	if (target.is_valid()) {
		viewport_targets[viewport] = target;
	} else {
		viewport_targets.erase(viewport);
	}
}

void invalidate_water_budget_camera(RID target) {
	MutexLock lock(budget_mutex);
	if (auto entry = views.getptr(target)) {
		(*entry)->governor.initialized = false;
		(*entry)->frozen = false;
	}
}

void bind_water_budget_methods() {
	ClassDB::bind_static_method("RenderingServer", D_METHOD("viewport_get_water_budget_state", "viewport"), &budget_state);
	ClassDB::bind_static_method("RenderingServer", D_METHOD("viewport_get_water_budget_level", "viewport"), &budget_level);
	ClassDB::bind_static_method("RenderingServer", D_METHOD("viewport_set_water_budget_frozen", "viewport", "frozen"), &freeze_budget);
	ClassDB::bind_static_method("RenderingServer", D_METHOD("viewport_record_water_budget_sample", "viewport", "coverage", "frame_ms", "water_ms"), &record_sample);
}

void WaterBudgetView::traced_water(uint32_t p_instances) {
	MutexLock lock(budget_mutex);
	tlas_instances = p_instances;
}

void WaterBudgetView::lake_projected() {
	MutexLock lock(budget_mutex);
	ppr_dispatches = 2;
}
void get_water_ray_controls(RID target, float *controls) {
	MutexLock lock(budget_mutex);
	auto view = views.getptr(target);
	controls[0] = view ? (*view)->ray_strength : 1.0f;
	controls[1] = view && (*view)->frozen;
}
void WaterBudgetView::detach() {
	MutexLock lock(budget_mutex);
	if (auto entry = views.getptr(target); entry && *entry == this) {
		views.erase(target);
	}
	target = RID();
	governor = {};
	frozen = injected = false;
	last_readback = UINT64_MAX;
}

WaterBudgetGovernor WaterBudgetView::update(RID p_target, double pixels, double size, bool can_split, int quality, bool cut,
		double frame_target, double water_target, double frame_ms, double water_ms, double upper_ms, bool completed) {
	MutexLock lock(budget_mutex);
	if (target != p_target) {
		if (auto entry = views.getptr(target); entry && *entry == this) {
			views.erase(target);
		}
		target = p_target;
		views[target] = this;
		marker = "Water viewport " + itos(target.get_id());
	}
	governor.target_frame_ms = frame_target;
	governor.target_water_ms = water_target;
	if (cut) {
		governor.initialized = false;
	}
	viewport_pixels = size;
	eligible = can_split;
	if (frozen || !eligible || quality < 1 || pixels < 256) {
		governor.reset_timing();
	} else if (!injected && completed) {
		governor.sample(frame_ms, water_ms, upper_ms);
	}
	governor.route(pixels, size, eligible, quality);
	const float target_strength = governor.budget_level >= 2 ? 0.0f : governor.budget_level == 1 ? 0.5f
																								 : 1.0f;
	ray_strength += std::clamp(target_strength - ray_strength, -0.1f, 0.1f);
	ppr_dispatches = 0;
	tlas_instances = 0;
	return governor;
}
