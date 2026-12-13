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
void water_budget_frame_begin();
void water_budget_frame_end();
bool request_water_gpu_timing();
