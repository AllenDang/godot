/**************************************************************************/
/*  sky_artistic_grading.h                                                */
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

inline constexpr const char *SKY_ARTISTIC_GRADING_GLSL = R"GLSL(
layout(std140,set=0,binding=ART_BINDING) uniform SkyGrade { vec4 zenith; vec4 horizon; vec4 azimuth; } art;
vec3 sky_art_multiplier(vec3 v, vec3 sun) {
	float z = smoothstep(0.05, 0.65, v.y);
	float h = pow(1.0 - clamp(abs(v.y), 0.0, 1.0), art.horizon.w);
	float a = clamp(dot(v.xz, sun.xz) / max(length(v.xz) * length(sun.xz), 0.0001), 0.0, 1.0);
	return mix(vec3(1.0), art.zenith.xyz, z) * mix(vec3(1.0), art.horizon.xyz, h) *
			(vec3(1.0) + (art.azimuth.xyz - 1.0) * h * a*a*a);
}
)GLSL";
