/**************************************************************************/
/*  water_budget_governor.h                                               */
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

#include <algorithm>
#include <cmath>
#include <cstdint>

// Render-thread policy. Coverage and time are independent clocks: one sample
// per visible frame and one per completed GPU frame, respectively.
struct WaterBudgetGovernor {
	struct Route {
		bool active = false;
		int streak = 0;
		uint32_t switches = 0;

		void set(bool next) {
			switches += active != next;
			active = next;
			streak = 0;
		}

		void update(double area, double enter, double exit, int on_frames, int off_frames, bool first) {
			if (first) {
				set(area >= enter);
			} else if (active ? area <= exit : area >= enter) {
				if (++streak == (active ? off_frames : on_frames)) {
					set(!active);
				}
			} else {
				streak = 0;
			}
		}
	};

	Route pyramid, high_fx;
	bool initialized = false;
	double coverage = 0;
	int screen_quality = -1;
	int budget_level = 0;
	int hot_frames = 0, cool_frames = 0;
	uint32_t budget_switches = 0;
	double ema_frame_gpu_ms = 0, ema_water_gpu_ms = 0;
	double ema_water_upper_ms = 0; // Exact samples or a measured containing-pass upper bound.
	double target_frame_ms = 16.67, target_water_ms = 2.0;

	void route(double projected_pixels, double viewport_pixels, bool eligible, int quality) {
		bool first = !initialized || quality != screen_quality;
		// A camera cut invalidates the old view's cost just as it invalidates
		// coverage. In particular a fused pass may never isolate water for recovery.
		if (!initialized && screen_quality >= 0) {
			reset_timing();
		}
		screen_quality = quality;
		coverage = std::clamp(projected_pixels / viewport_pixels, 0.0, 1.0);
		if (!eligible || quality < 1 || projected_pixels < 256.0) {
			pyramid.set(false);
			high_fx.set(false);
			// A previously valid camera still needs three frames to re-enter.
			if (first) {
				initialized = false;
			}
			return;
		}
		initialized = true;
		if (budget_level < 4) {
			pyramid.update(coverage, 0.04, 0.02, 3, 8, first);
		} else {
			pyramid.set(false);
		}
		if (budget_level == 0) {
			if (first) {
				high_fx.set(false);
			}
			high_fx.update(coverage, 0.08, 0.04, 4, 12, false);
		} else {
			high_fx.set(false);
		}
	}

	void reset_timing() {
		budget_switches += budget_level != 0;
		budget_level = hot_frames = cool_frames = 0;
		ema_frame_gpu_ms = ema_water_gpu_ms = ema_water_upper_ms = 0;
	}

	void sample(double frame_ms, double water_ms, double upper_ms = 0) {
		if (!(frame_ms > 0) || !std::isfinite(frame_ms) || !std::isfinite(water_ms)) {
			reset_timing();
			return;
		}
		const double weight = ema_frame_gpu_ms == 0 ? 1.0 : 0.125;
		ema_frame_gpu_ms += weight * (frame_ms - ema_frame_gpu_ms);
		if (water_ms > 0) {
			ema_water_gpu_ms += (ema_water_gpu_ms == 0 ? 1.0 : 0.125) * (water_ms - ema_water_gpu_ms);
			// Mixed transparency contributes its projected share to the hot
			// decision. Keep the measured full pass as the recovery bound.
			upper_ms = std::max(upper_ms, water_ms);
		}
		if (!(upper_ms > 0) || !std::isfinite(upper_ms)) {
			hot_frames = cool_frames = 0;
			return;
		}
		ema_water_upper_ms += (ema_water_upper_ms == 0 ? 1.0 : 0.125) * (upper_ms - ema_water_upper_ms);
		const bool hot = water_ms > 0 && ema_frame_gpu_ms > target_frame_ms && ema_water_gpu_ms > target_water_ms;
		const bool cool = ema_frame_gpu_ms < target_frame_ms * 0.80 && ema_water_upper_ms < target_water_ms * 0.70;
		hot_frames = hot && budget_level < 4 ? hot_frames + 1 : 0;
		cool_frames = cool && budget_level > 0 ? cool_frames + 1 : 0;
		if (hot_frames == 45 || cool_frames == 180) {
			budget_level += hot_frames == 45 ? 1 : -1;
			++budget_switches;
			hot_frames = cool_frames = 0;
		}
	}

	int ssr_steps() const {
		if (!pyramid.active || budget_level >= 2) {
			return 0;
		}
		const int steps = screen_quality >= 3 ? 32 : (screen_quality == 2 ? 24 : 16);
		return budget_level == 1 ? steps / 2 : steps;
	}
};
