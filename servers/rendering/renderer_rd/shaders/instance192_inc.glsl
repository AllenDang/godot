/**************************************************************************/
/*  instance192_inc.glsl                                                  */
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

// Private Instance192 raster binding. G cannot publish this set directly: K
// retains the guarded current/previous records and exact packet read lease.
#ifdef USE_DOUBLE_PRECISION
#error Instance192 raster requires a separately qualified double/origin path
#endif
#ifdef USE_INDEXED144_VERTEX_INPUT
#error Instance192 and Indexed144 are distinct raster profiles
#endif
// ShaderRD enables a group for every material version. Native trails
// materials must remain compilable in that group, although the C++ material
// gate refuses selecting this profile for them. Never #error on material flags.

layout(set = 2, binding = 1, std430) readonly buffer Instance192Previous {
	vec4 data[];
}
instance192_previous;

#if defined(CUSTOM0_USED) || defined(CUSTOM1_USED)
layout(set = 2, binding = 2, std430) restrict readonly buffer Instance192AuxParams {
	vec4 data[];
}
instance192_aux_params;

void instance192_read_aux(uint index, out vec4 r_custom0, out vec4 r_custom1) {
	uint pair_count = uint(instance192_aux_params.data.length()) >> 1u;
	if (index < pair_count) {
		r_custom0 = instance192_aux_params.data[index * 2u + 0u];
		r_custom1 = instance192_aux_params.data[index * 2u + 1u];
	} else {
		r_custom0 = vec4(0.0);
		r_custom1 = vec4(0.0);
	}
}
#endif

// Match RD PolygonCullMode (disabled=0/front=1/back=2). Pipeline hardware cull
// is disabled; this is the original material/pass cull request, never a bucket.
layout(constant_id = 4) const uint instance192_cull_mode = 0u;
// Derive from native topology, not polygon wireframe mode or producer flags.
layout(constant_id = 5) const bool instance192_triangle_topology = true;
// Compact 64-byte sprite record (4 x vec4: row-major model_3x4 + half2x16 color/custom).
layout(constant_id = 6) const bool instance64_compact = false;

struct Instance192Record {
	mat4 model;
	mat3 normal;
	mat4 inverse_model;
	vec4 color;
	vec4 custom;
	uint flags;
};

uint instance192_flags(uint index) {
	if (instance64_compact) {
		return 1u; // Compact Instance64 records always have flags == 1u (non-mirrored positive winding).
	}
	return floatBitsToUint(transforms.data[index * 12u + 11u].z);
}

bool instance192_has_history(uint flags) {
	return (flags & 2u) != 0u;
}

vec4 instance192_row(uint index, uint row, bool previous) {
	uint offset = index * 12u + row;
	if (previous) {
		return instance192_previous.data[offset];
	}
	return transforms.data[offset];
}

#if !defined(USING_MOBILE_RENDERER) || defined(NORMAL_USED) || defined(MODEL_NORMAL_MATRIX_USED) || defined(MODELVIEW_NORMAL_MATRIX_USED)
#define INSTANCE192_NEEDS_NORMAL 1
#else
#define INSTANCE192_NEEDS_NORMAL 0
#endif

#if defined(INV_MODEL_MATRIX_USED) || defined(ALPHA_HASH_USED)
#define INSTANCE192_NEEDS_INVERSE 1
#else
#define INSTANCE192_NEEDS_INVERSE 0
#endif

Instance192Record instance192_read(uint index, bool previous) {
	Instance192Record record;
	if (instance64_compact) {
		uint base = index * 4u;
		vec4 row0 = transforms.data[base + 0u];
		vec4 row1 = transforms.data[base + 1u];
		vec4 row2 = transforms.data[base + 2u];
		vec4 packed = transforms.data[base + 3u];
		record.model = transpose(mat4(row0, row1, row2, vec4(0.0, 0.0, 0.0, 1.0)));
#if INSTANCE192_NEEDS_NORMAL || INSTANCE192_NEEDS_INVERSE
		mat3 m3 = mat3(record.model);
		vec3 c0 = m3[0];
		vec3 c1 = m3[1];
		vec3 c2 = m3[2];
		float l0 = dot(c0, c0);
		float l1 = dot(c1, c1);
		float l2 = dot(c2, c2);
		float d01 = dot(c0, c1);
		float d02 = dot(c0, c2);
		float d12 = dot(c1, c2);
		// Fast path for orthogonal rotation + positive/non-zero scale (billboards/particles):
		// avoids 3x3 determinant() + inverse() when column basis is orthogonal and non-degenerate.
		if (min(l0, min(l1, l2)) > 1e-12 &&
				d01 * d01 <= 1e-8 * l0 * l1 &&
				d02 * d02 <= 1e-8 * l0 * l2 &&
				d12 * d12 <= 1e-8 * l1 * l2) {
			mat3 normal_m = mat3(c0 / l0, c1 / l1, c2 / l2);
			record.normal = normal_m;
#if INSTANCE192_NEEDS_INVERSE
			mat3 inv3 = transpose(normal_m);
			vec3 inv_t = -(inv3 * vec3(row0.w, row1.w, row2.w));
			record.inverse_model = mat4(vec4(inv3[0], 0.0), vec4(inv3[1], 0.0), vec4(inv3[2], 0.0), vec4(inv_t, 1.0));
#else
			record.inverse_model = mat4(1.0);
#endif
		} else {
			float det = determinant(m3);
			if (abs(det) > 1e-12) {
				mat3 inv3 = inverse(m3);
				record.normal = transpose(inv3);
#if INSTANCE192_NEEDS_INVERSE
				vec3 inv_t = -(inv3 * vec3(row0.w, row1.w, row2.w));
				record.inverse_model = mat4(vec4(inv3[0], 0.0), vec4(inv3[1], 0.0), vec4(inv3[2], 0.0), vec4(inv_t, 1.0));
#else
				record.inverse_model = mat4(1.0);
#endif
			} else {
				record.normal = mat3(1.0);
				record.inverse_model = mat4(1.0);
			}
		}
#else
		record.normal = mat3(1.0);
		record.inverse_model = mat4(1.0);
#endif
		record.color = vec4(unpackHalf2x16(floatBitsToUint(packed.x)), unpackHalf2x16(floatBitsToUint(packed.y)));
		record.custom = vec4(unpackHalf2x16(floatBitsToUint(packed.z)), unpackHalf2x16(floatBitsToUint(packed.w)));
		record.flags = 1u;
		return record;
	}
	// Invalid history uses current geometry and never fetches stale previous.
	if (!previous) {
		uint base = index * 12u;
		record.model = transpose(mat4(transforms.data[base + 0u], transforms.data[base + 1u], transforms.data[base + 2u], vec4(0.0, 0.0, 0.0, 1.0)));
#if INSTANCE192_NEEDS_NORMAL
		record.normal = transpose(mat3(transforms.data[base + 3u].xyz, transforms.data[base + 4u].xyz, transforms.data[base + 5u].xyz));
#else
		record.normal = mat3(1.0);
#endif
#if INSTANCE192_NEEDS_INVERSE
		record.inverse_model = transpose(mat4(transforms.data[base + 6u], transforms.data[base + 7u], transforms.data[base + 8u], vec4(0.0, 0.0, 0.0, 1.0)));
#else
		record.inverse_model = mat4(1.0);
#endif
		record.color = transforms.data[base + 9u];
		record.custom = transforms.data[base + 10u];
		record.flags = floatBitsToUint(transforms.data[base + 11u].z);
		return record;
	}
	previous = instance192_has_history(instance192_flags(index));
	record.model = transpose(mat4(instance192_row(index, 0u, previous), instance192_row(index, 1u, previous), instance192_row(index, 2u, previous), vec4(0.0, 0.0, 0.0, 1.0)));
#if INSTANCE192_NEEDS_NORMAL
	record.normal = transpose(mat3(instance192_row(index, 3u, previous).xyz, instance192_row(index, 4u, previous).xyz, instance192_row(index, 5u, previous).xyz));
#else
	record.normal = mat3(1.0);
#endif
#if INSTANCE192_NEEDS_INVERSE
	record.inverse_model = transpose(mat4(instance192_row(index, 6u, previous), instance192_row(index, 7u, previous), instance192_row(index, 8u, previous), vec4(0.0, 0.0, 0.0, 1.0)));
#else
	record.inverse_model = mat4(1.0);
#endif
	record.color = instance192_row(index, 9u, previous);
	record.custom = instance192_row(index, 10u, previous);
	record.flags = floatBitsToUint(instance192_row(index, 11u, previous).z);
	return record;
}

#undef INSTANCE192_NEEDS_NORMAL
#undef INSTANCE192_NEEDS_INVERSE

bool instance192_front_facing(bool raster_front, uint flags) {
	if (instance64_compact) {
		return raster_front; // Compact Instance64 records always have flags == 1u (never mirrored).
	}
	if (!instance192_triangle_topology) {
		return raster_front; // Ordinary point/line material semantics.
	}
	return raster_front != ((flags & 4u) != 0u);
}

bool instance192_discard_face(bool logical_front) {
#if defined(USING_MOBILE_RENDERER) && !defined(UBERSHADER)
	if (instance64_compact) {
		return false; // Non-ubershader ForwardMobile Instance64 uses hardware raster_state.cull_mode.
	}
#endif
	if (!instance192_triangle_topology) {
		return false; // Polygon culling does not discard native points/lines.
	}
#ifdef UBERSHADER
	uint material_cull = uc_cull_mode();
#else
	uint material_cull = instance192_cull_mode;
#endif
	return (material_cull == 1u && logical_front) || (material_cull == 2u && !logical_front);
}
