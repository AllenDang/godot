/**************************************************************************/
/*  water_budget_view.h                                                   */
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

#include "core/string/ustring.h"
#include "core/templates/rid.h"
#include "servers/rendering/renderer_rd/ange_unified/water_budget_governor.h"

// Owned by the render buffer. Queries and test injection share its lifetime.
struct WaterBudgetView {
	RID target;
	String marker;
	WaterBudgetGovernor governor;
	double viewport_pixels = 1;
	bool eligible = false;
	bool frozen = false;
	bool injected = false;
	uint64_t last_readback = UINT64_MAX;

	float ray_strength = 1.0f;
	int ppr_dispatches = 0;
	uint32_t tlas_instances = 0;
	void traced_water(uint32_t p_instances);
	void lake_projected();
	void detach();
	WaterBudgetGovernor update(RID p_target, double pixels, double size, bool can_split, int quality, bool cut,
			double frame_target, double water_target, double frame_ms, double water_ms, double upper_ms, bool completed);
};

void get_water_ray_controls(RID target, float *controls);
void bind_water_budget_methods();
void register_water_budget_target(RID viewport, RID target);
void invalidate_water_budget_camera(RID target);
