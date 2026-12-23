/**************************************************************************/
/*  aces2_display.cpp                                                     */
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

#include "aces2_display.h"

#include "core/typedefs.h"

// Scalar calibration routines from OpenColorIO v2.5.0. The 3-D output
// transform itself runs in combine_lut.glsl on the rendering device.
GODOT_GCC_WARNING_PUSH
GODOT_GCC_WARNING_IGNORE("-Wshadow")
GODOT_GCC_WARNING_IGNORE("-Wunused-function")
GODOT_GCC_WARNING_IGNORE("-Wunused-variable")
GODOT_GCC_WARNING_IGNORE("-Wsign-compare")
GODOT_GCC_WARNING_IGNORE("-Wduplicated-branches")
GODOT_GCC_WARNING_IGNORE("-Wduplicated-cond")
GODOT_GCC_WARNING_IGNORE("-Wlogical-op")
GODOT_MSVC_PRAGMA(warning(push, 0))
#include <thirdparty/aces2/Transform.cpp>
GODOT_MSVC_WARNING_POP
GODOT_GCC_WARNING_POP

void RendererRD::ACES2Display::configure(float p_peak_nits, LimitingPrimaries p_primaries) {
	using namespace godot_ocio::ACES2;
	constexpr Chromaticities d60(.32168, .33767), d65(.3127, .3290);
	static const JMhParams input = init_JMhParams(Primaries({ .7347, .2653 }, { 0, 1 }, { .0001, -.077 }, d60));
	static const JMhParams reach = init_JMhParams(Primaries({ .713, .293 }, { .165, .830 }, { .128, .044 }, d60));
	constexpr Primaries limiting[] = {
		{ { .64, .33 }, { .30, .60 }, { .15, .06 }, d65 },
		{ { .68, .32 }, { .265, .69 }, { .15, .06 }, d65 },
		{ { .708, .292 }, { .170, .797 }, { .131, .046 }, d65 },
	};
	const JMhParams limit = init_JMhParams(limiting[int(p_primaries)]);
	auto t = init_ToneScaleParams(p_peak_nits);
	auto s = init_SharedCompressionParams(p_peak_nits, input, reach);
	auto c = init_ChromaCompressParams(p_peak_nits, t);
	auto g = init_GamutCompressParams(p_peak_nits, input, limit, t, s, reach);
	tone[0] = t.m_2;
	tone[1] = t.s_2 * input.F_L_n;
	tone[2] = t.g;
	tone[3] = t.t_1;
	chroma[0] = c.chroma_compress_scale;
	chroma[1] = c.sat;
	chroma[2] = c.sat_thr;
	chroma[3] = c.compr;
	gamut[0] = s.limit_J_max;
	gamut[1] = g.mid_J;
	gamut[2] = s.limit_J_max * g.focus_dist;
	gamut[3] = g.lower_hull_gamma_inv;
	search[0] = g.hue_linearity_search_range[0];
	search[1] = g.hue_linearity_search_range[1];
	static_assert(sizeof(rows) / sizeof(rows[0]) == TableBase::total_size);
	for (unsigned i = 0; i < TableBase::total_size; ++i) {
		const auto &cusp = g.gamut_cusp_table[i];
		rows[i] = { s.reach_m_table[i], g.hue_table[i], cusp[0], cusp[1], cusp[2] };
	}
}
