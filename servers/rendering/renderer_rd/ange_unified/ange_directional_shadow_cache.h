/**************************************************************************/
/*  ange_directional_shadow_cache.h                                       */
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

#include "core/math/math_funcs.h"
#include "core/math/projection.h"
#include "core/math/rect2i.h"
#include "core/math/transform_3d.h"

#include <cstring>

namespace RendererSceneRenderImplementation {

// Texel-snapped scrolling static directional shadow cache planner.
// When the camera translates while the sun orientation, ortho extents, and
// quantized Z range remain invariant, ~85-96% of static shadow depth in a cascade
// is preserved via a single hardware texture_copy sub-rect shift and only the
// newly exposed 1-2 L-shaped border strips are rasterized with a hardware scissor.
struct AngeDirectionalShadowScroll {
	bool can_scroll = false;
	int shift_x = 0;
	int shift_y = 0;
	Rect2i src_copy;
	Rect2i dst_copy;
	Rect2i strips[2];
	uint32_t strip_count = 0;

	static AngeDirectionalShadowScroll plan(const Rect2i &p_rect,
			const Projection &p_prev_proj, const Transform3D &p_prev_xform,
			const Projection &p_cur_proj, const Transform3D &p_cur_xform) {
		AngeDirectionalShadowScroll out;
		if (!p_rect.has_area() || p_rect.size.x < 16 || p_rect.size.y < 16) {
			return out;
		}
		if (memcmp(p_prev_proj.columns, p_cur_proj.columns, sizeof(p_cur_proj.columns)) != 0 ||
				memcmp(&p_prev_xform.basis, &p_cur_xform.basis, sizeof(p_cur_xform.basis)) != 0) {
			return out;
		}
		const Vector3 delta_world = p_cur_xform.origin - p_prev_xform.origin;
		const Vector3 delta_light = p_prev_xform.basis.xform_inv(delta_world);
		// Depth values in the ortho shadow map are invariant iff light-space Z did not shift.
		// Real z_quantum steps are >= 4.0m; allow 1mm tolerance for 32-bit float dot-product rounding at large world coords.
		if (Math::abs(delta_light.z) > 1e-3f) {
			return out;
		}
		// Directional shadow passes rasterize with scene_data.flip_y = false (matching shadow_mtx),
		// so both X and Y texel coordinates shift negatively with light-space origin translation.
		const float f_shift_x = -delta_light.x * (0.5f * float(p_cur_proj.columns[0][0]) * float(p_rect.size.x));
		const float f_shift_y = -delta_light.y * (0.5f * float(p_cur_proj.columns[1][1]) * float(p_rect.size.y));
		const float rx = Math::round(f_shift_x);
		const float ry = Math::round(f_shift_y);
		if (Math::abs(f_shift_x - rx) > 0.02f || Math::abs(f_shift_y - ry) > 0.02f) {
			return out;
		}
		const int sx = int(rx);
		const int sy = int(ry);
		if (sx == 0 && sy == 0) {
			return out;
		}
		const int abs_x = Math::abs(sx);
		const int abs_y = Math::abs(sy);
		// Fall back to full rebuild when more than ~55% of the cascade area would need redrawing.
		if (abs_x > p_rect.size.x / 3 || abs_y > p_rect.size.y / 3) {
			return out;
		}

		const int copy_w = p_rect.size.x - abs_x;
		const int copy_h = p_rect.size.y - abs_y;
		if (copy_w <= 0 || copy_h <= 0) {
			return out;
		}

		out.can_scroll = true;
		out.shift_x = sx;
		out.shift_y = sy;
		out.src_copy = Rect2i(
				p_rect.position.x + (sx < 0 ? abs_x : 0),
				p_rect.position.y + (sy < 0 ? abs_y : 0),
				copy_w, copy_h);
		out.dst_copy = Rect2i(
				p_rect.position.x + (sx > 0 ? abs_x : 0),
				p_rect.position.y + (sy > 0 ? abs_y : 0),
				copy_w, copy_h);

		if (sx != 0) {
			const int strip_x = sx > 0 ? p_rect.position.x : (p_rect.position.x + p_rect.size.x - abs_x);
			out.strips[out.strip_count++] = Rect2i(strip_x, p_rect.position.y, abs_x, p_rect.size.y);
		}
		if (sy != 0) {
			// Exclude the X strip column so the corner is never rasterized twice.
			const int strip_y_x = p_rect.position.x + (sx > 0 ? abs_x : 0);
			const int strip_y = sy > 0 ? p_rect.position.y : (p_rect.position.y + p_rect.size.y - abs_y);
			out.strips[out.strip_count++] = Rect2i(strip_y_x, strip_y, copy_w, abs_y);
		}
		return out;
	}
};

} // namespace RendererSceneRenderImplementation
