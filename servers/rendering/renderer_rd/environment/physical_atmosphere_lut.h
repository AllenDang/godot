/**************************************************************************/
/*  physical_atmosphere_lut.h                                             */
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

#include "core/math/vector3.h"
#include "core/object/ref_counted.h"

// One immutable medium generation. SkyView, AP and reflection captures hold
// a reference for as long as they sample its two RD textures.
class PhysicalAtmosphereLut : public RefCounted {
	GDCLASS(PhysicalAtmosphereLut, RefCounted);

	RID transmittance, multiscatter, distant_texture, distant_buffer;
	RID params_buffer, grading_buffer;
	uint64_t grading_revision = 0;
	float grade[12] = { 1, 1, 1, 0, 1, 1, 1, 2, 1, 1, 1, 0 };
	static void _bind_methods();

public:
	bool bake_medium(const PackedFloat32Array &p_medium, const Vector3 &p_albedo);
	bool reduce_distant(const PackedFloat32Array &p_medium, const Vector3 &p_gain, RID p_env = RID());
	RID get_grading_buffer() const { return grading_buffer; }
	uint64_t get_grading_revision() const { return grading_revision; }
	RID get_transmittance() const { return transmittance; }
	RID get_multiscatter() const { return multiscatter; }
	RID get_distant_texture() const { return distant_texture; }
	RID get_distant_buffer() const { return distant_buffer; }
	static void free_programs();
	~PhysicalAtmosphereLut();
};
