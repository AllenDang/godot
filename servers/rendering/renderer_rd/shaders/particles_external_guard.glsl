/**************************************************************************/
/*  particles_external_guard.glsl                                         */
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

#[compute]

#version 450

#VERSION_DEFINES

#ifdef MODE_INIT_FINALIZE
#define MODE_INIT
#define MODE_FINALIZE
#endif

#ifndef EXTERNAL_MAX_SURFACES
#error The original owner must supply the bounded flattened native surface limit.
#endif

#if defined(MODE_EMPTY) && defined(MODE_VALIDATE)
#error Empty packets have no record validation dispatch.
#endif
#if defined(MODE_INIT_FINALIZE) && defined(MODE_VALIDATE)
#error Fused INIT+FINALIZE cannot combine with record validation dispatch.
#endif
#if defined(INSTANCE64_COMPACT) && !defined(MOTION_DISABLED)
#error Instance64 compact records do not support motion history.
#endif

// Mode flags packed into push constant mode_flags (keeps PushConstant at 32 bytes).
// Used by MODE_INIT / MODE_FINALIZE / MODE_INIT_FINALIZE so all 8 INIT, 5 FINALIZE,
// and 8 INIT_FINALIZE permutations collapse into 1 shader variant each.
const uint MODE_FLAG_EMPTY = 1u << 0;
const uint MODE_FLAG_NO_MOTION = 1u << 1;
const uint MODE_FLAG_AUX_PARAMS = 1u << 2;
const uint MODE_FLAG_INSTANCE64 = 1u << 3;
const uint MODE_FLAGS_MASK = 0x0fu;

// Instance192 only. All bindings and proof data are retained by the K owner.
// Binding 3 is the original selected Count; 8..11 are its four original gates.
// Each is resolved independently by the original owner. Readonly source blocks
// may share proven backing; these scalar offsets do not confer source authority.
#ifdef MODE_INIT_FINALIZE
layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;
#else
layout(local_size_x = 64, local_size_y = 1, local_size_z = 1) in;
#endif

#ifdef MODE_VALIDATE
layout(set = 0, binding = 0, std430) restrict buffer CurrentRecords {
	uint words[];
}
current_records;
#ifndef MOTION_DISABLED
layout(set = 0, binding = 1, std430) restrict readonly buffer PreviousRecords {
	uint words[];
}
previous_records;
#endif
#ifdef AUX_PARAMS_ENABLED
layout(set = 0, binding = 12, std430) restrict readonly buffer InstanceAuxParams {
	uint words[];
}
instance_aux_params;
#endif
#endif
#ifdef MODE_INIT
layout(set = 0, binding = 2, std430) restrict readonly buffer OutputMetadata {
	uint words[];
}
output_meta;
layout(set = 0, binding = 3, std430) readonly buffer SourceCount {
	uint words[];
}
source_count;
layout(set = 0, binding = 8, std430) readonly buffer SourceCountValidity {
	uint words[];
}
source_count_validity;
layout(set = 0, binding = 9, std430) readonly buffer SourceAttributesValidity {
	uint words[];
}
source_attributes_validity;
layout(set = 0, binding = 10, std430) readonly buffer SourceDenseIdsValidity {
	uint words[];
}
source_dense_ids_validity;
layout(set = 0, binding = 11, std430) readonly buffer SourceInstanceGate {
	uint words[];
}
source_instance_gate;
#endif
layout(set = 0, binding = 4, std430) restrict buffer GuardScratch {
	uint words[];
}
scratch;
#ifdef MODE_FINALIZE
layout(set = 0, binding = 5, std430) restrict buffer GuardStatus {
	uint words[];
}
status;
layout(set = 0, binding = 6, std430) restrict buffer ProtectedCommands {
	uint words[];
}
commands;
#endif

struct SurfaceProof {
	vec4 current_mesh_min;
	vec4 current_mesh_max;
	vec4 current_displacement_min;
	vec4 current_displacement_max;
	vec4 previous_mesh_min;
	vec4 previous_mesh_max;
	vec4 previous_displacement_min;
	vec4 previous_displacement_max;
	uvec4 command; // indexed (0/1), pinned native element count, owner mesh index (0..7), reserved
};

layout(set = 0, binding = 7, std430) restrict readonly buffer GeometryProof {
	vec4 current_decl_min;
	vec4 current_decl_max;
	vec4 previous_decl_min;
	vec4 previous_decl_max;
	vec4 cull_min;
	vec4 cull_max;
	vec4 current_host_inverse_rows[3];
	vec4 previous_host_inverse_rows[3];
	// count word, reserved zero, reserved zero, space
	uvec4 source_accessor;
	// CountValidity, AttributesValidity, DenseIdsValidity, InstanceGate; fault==0
	uvec4 source_gate_words;
	uvec4 options; // history permitted (0/1), aux params enabled (0/1), multi-mesh count (0=legacy, 2..8=partitioned), reserved zero
	SurfaceProof surfaces[];
}
proof;

layout(push_constant, std430) uniform Params {
	uint capacity;
	uint sequence_low;
	uint sequence_high;
	uint surface_count;
	uint record_base;
	uint record_count;
	uint mode_flags;
	uint reserved1;
}
params;

const uint SOURCE_FAULT = 1u;
const uint COUNT_FAULT = 2u;
const uint META_FAULT = 4u;
const uint NUMERIC_FAULT = 16u;
const uint HISTORY_FAULT = 32u;
const uint BOUNDS_FAULT = 64u;
#ifdef INSTANCE64_COMPACT
const uint RECORD_WORDS = 16u;
const uint EXPECTED_PROFILE = 6u;
#else
const uint RECORD_WORDS = 48u;
const uint EXPECTED_PROFILE = 1u;
#endif
const uint MAX_MESH_VARIANTS = 8u;
const uint MESH_FIRST_OFFSET = 16u;
const uint MESH_COUNT_OFFSET = 24u;
const uint BASE_FLAGS_MASK = 31u;
const uint MULTI_MESH_FLAGS_MASK = 255u;
const uint MESH_INDEX_SHIFT = 5u;
const uint MESH_INDEX_MASK = 7u;
const float ROUNDING_FLOOR = 0.00000095367431640625; // 2^-20

#ifdef MODE_VALIDATE
shared uint s_soft_reject;
shared uint s_mesh_first[MAX_MESH_VARIANTS];
shared uint s_mesh_count[MAX_MESH_VARIANTS];
#endif

void fault(uint bits, uint ordinal) {
	atomicOr(scratch.words[8], bits);
	atomicMin(scratch.words[9], ordinal);
}

bool finite_normal_or_zero(float value) {
	uint magnitude = floatBitsToUint(value) & 0x7fffffffu;
	return magnitude < 0x7f800000u && (magnitude == 0u || magnitude >= 0x00800000u);
}

bool finite_vec(vec3 value) {
	return finite_normal_or_zero(value.x) && finite_normal_or_zero(value.y) && finite_normal_or_zero(value.z);
}

float next_up(float value) {
	uint bits = floatBitsToUint(value);
	if ((bits & 0x7fffffffu) == 0u) {
		return uintBitsToFloat(1u);
	}
	return uintBitsToFloat(value > 0.0 ? bits + 1u : bits - 1u);
}

float next_down(float value) {
	return -next_up(-value);
}

// Contraction is prohibited by precise intermediates. Widen *each* rounded
// endpoint and outward-round the widening, including every affine dot step.
vec2 rounded_interval(float value, inout bool numeric_valid) {
	if (isnan(value) || isinf(value)) {
		numeric_valid = false;
		return vec2(0.0);
	}
	uint exponent = (floatBitsToUint(value) >> 23u) & 255u;
	uint spacing_bits = exponent > 23u ? (exponent - 23u) << 23u : (exponent == 0u ? 1u : 1u << (exponent - 1u));
	precise float width = uintBitsToFloat(max(spacing_bits, floatBitsToUint(ROUNDING_FLOOR)));
	precise float low = value - width;
	precise float high = value + width;
	if (isnan(low) || isinf(low) || isnan(high) || isinf(high)) {
		numeric_valid = false;
		return vec2(0.0);
	}
	vec2 result = vec2(next_down(low), next_up(high));
	if (any(isnan(result)) || any(isinf(result))) {
		numeric_valid = false;
	}
	return result;
}

vec2 add_interval(vec2 left, vec2 right, inout bool numeric_valid) {
	precise float low = left.x + right.x;
	precise float high = left.y + right.y;
	return vec2(rounded_interval(low, numeric_valid).x, rounded_interval(high, numeric_valid).y);
}

vec2 multiply_interval(vec2 left, vec2 right, inout bool numeric_valid) {
	precise float p0 = left.x * right.x;
	precise float p1 = left.x * right.y;
	precise float p2 = left.y * right.x;
	precise float p3 = left.y * right.y;
	vec2 a = rounded_interval(p0, numeric_valid);
	vec2 b = rounded_interval(p1, numeric_valid);
	vec2 c = rounded_interval(p2, numeric_valid);
	vec2 d = rounded_interval(p3, numeric_valid);
	return vec2(min(min(a.x, b.x), min(c.x, d.x)), max(max(a.y, b.y), max(c.y, d.y)));
}

vec2 affine_interval(vec4 row, vec2 x, vec2 y, vec2 z, inout bool numeric_valid) {
	if (any(isnan(x)) || any(isinf(x)) || any(isnan(y)) || any(isinf(y)) ||
			any(isnan(z)) || any(isinf(z)) || isnan(row.w) || isinf(row.w)) {
		numeric_valid = false;
		return vec2(0.0);
	}
	bool zero_basis = (floatBitsToUint(row.x) & 0x7fffffffu) == 0u &&
			(floatBitsToUint(row.y) & 0x7fffffffu) == 0u &&
			(floatBitsToUint(row.z) & 0x7fffffffu) == 0u;
	if (zero_basis) {
		return vec2(row.w, row.w);
	}
	vec2 result = multiply_interval(vec2(row.x), x, numeric_valid);
	result = add_interval(result, multiply_interval(vec2(row.y), y, numeric_valid), numeric_valid);
	result = add_interval(result, multiply_interval(vec2(row.z), z, numeric_valid), numeric_valid);
	return add_interval(result, vec2(row.w), numeric_valid);
}

bool bounds_shape(vec4 lower, vec4 upper, bool strict) {
	return finite_vec(lower.xyz) && finite_vec(upper.xyz) &&
			floatBitsToUint(lower.w) == 0u && floatBitsToUint(upper.w) == 0u &&
			(strict ? all(lessThan(lower.xyz, upper.xyz)) : all(lessThanEqual(lower.xyz, upper.xyz)));
}

bool contained(vec2 x, vec2 y, vec2 z, vec3 lower, vec3 upper) {
	return x.x >= lower.x && y.x >= lower.y && z.x >= lower.z &&
			x.y <= upper.x && y.y <= upper.y && z.y <= upper.z;
}

// Preserve the existing <=8-surface diagnostic layout, while reserving a
// disjoint current/previous span for every surface of larger native tables.
uint failure_ordinal(uint ordinal, bool previous) {
	uint stride = max(8u, params.surface_count);
	return ordinal * (2u * stride) + (previous ? stride : 0u);
}

#ifdef MODE_VALIDATE
uint read_record(uint base, uint index, bool previous) {
#ifdef MOTION_DISABLED
	return current_records.words[base + index];
#else
	return previous ? previous_records.words[base + index] : current_records.words[base + index];
#endif
}

vec4 read_row(uint base, uint offset, bool previous) {
	return uintBitsToFloat(uvec4(read_record(base, offset, previous), read_record(base, offset + 1u, previous),
			read_record(base, offset + 2u, previous), read_record(base, offset + 3u, previous)));
}

uint validate_record(uint ordinal, bool previous, out uint first_failure) {
	first_failure = 0xffffffffu;
	uint failure_base = failure_ordinal(ordinal, previous);
	uint base = ordinal * RECORD_WORDS;
	uint record_fault = 0u;
#ifdef INSTANCE64_COMPACT
	for (uint i = 0u; i < 12u; i++) {
		if (!finite_normal_or_zero(uintBitsToFloat(read_record(base, i, false)))) {
			record_fault |= NUMERIC_FAULT;
		}
	}
	for (uint i = 12u; i < 16u; i++) {
		vec2 unpacked = unpackHalf2x16(read_record(base, i, false));
		if (!finite_normal_or_zero(unpacked.x) || !finite_normal_or_zero(unpacked.y)) {
			record_fault |= NUMERIC_FAULT;
		}
	}
	bool multi_mesh = false;
	uint bound_mesh = 0u;
#else
	for (uint i = 0u; i < 44u; i++) {
		if (!finite_normal_or_zero(uintBitsToFloat(read_record(base, i, previous)))) {
			record_fault |= NUMERIC_FAULT;
		}
	}
	bool multi_mesh = proof.options.z != 0u;
	uint allowed_flags = multi_mesh ? MULTI_MESH_FLAGS_MASK : BASE_FLAGS_MASK;
	uint flags = read_record(base, 46u, previous);
	uint mesh_index = (flags >> MESH_INDEX_SHIFT) & MESH_INDEX_MASK;
	if ((flags & ~allowed_flags) != 0u || (flags & 1u) == 0u ||
			(multi_mesh && mesh_index >= proof.options.z) ||
			read_record(base, 47u, previous) != 0u ||
			read_record(base, 15u, previous) != 0u || read_record(base, 19u, previous) != 0u || read_record(base, 23u, previous) != 0u) {
		record_fault |= NUMERIC_FAULT;
	}
	if (multi_mesh && !previous && ordinal > 0u) {
		uint prev_word46 = ((proof.options.w & 1u) != 0u)
				? atomicOr(current_records.words[(ordinal - 1u) * RECORD_WORDS + 46u], 0u)
				: current_records.words[(ordinal - 1u) * RECORD_WORDS + 46u];
		uint prev_ordinal_mesh = (prev_word46 >> MESH_INDEX_SHIFT) & MESH_INDEX_MASK;
		if (prev_ordinal_mesh > mesh_index) {
			record_fault |= META_FAULT;
		}
	}
	if (previous && (read_record(base, 44u, true) != read_record(base, 44u, false) || read_record(base, 45u, true) != read_record(base, 45u, false))) {
		record_fault |= HISTORY_FAULT;
	}
	uint bound_mesh = previous ? ((current_records.words[base + 46u] >> MESH_INDEX_SHIFT) & MESH_INDEX_MASK) : mesh_index;
	if (multi_mesh && bound_mesh >= proof.options.z) {
		record_fault |= NUMERIC_FAULT;
	}
#endif
	if (record_fault != 0u) {
		first_failure = failure_base;
		return record_fault;
	}
	vec4 row0 = read_row(base, 0u, previous);
	vec4 row1 = read_row(base, 4u, previous);
	vec4 row2 = read_row(base, 8u, previous);
	vec3 declaration_min = previous ? proof.previous_decl_min.xyz : proof.current_decl_min.xyz;
	vec3 declaration_max = previous ? proof.previous_decl_max.xyz : proof.current_decl_max.xyz;
	for (uint surface = 0u; surface < params.surface_count; surface++) {
		SurfaceProof bound = proof.surfaces[surface];
		if (multi_mesh && bound.command.z != bound_mesh) {
			continue;
		}
		vec3 mesh_min = previous ? bound.previous_mesh_min.xyz : bound.current_mesh_min.xyz;
		vec3 mesh_max = previous ? bound.previous_mesh_max.xyz : bound.current_mesh_max.xyz;
		vec3 displacement_min = previous ? bound.previous_displacement_min.xyz : bound.current_displacement_min.xyz;
		vec3 displacement_max = previous ? bound.previous_displacement_max.xyz : bound.current_displacement_max.xyz;
		for (uint corner = 0u; corner < 8u; corner++) {
			vec3 point = vec3((corner & 1u) == 0u ? mesh_min.x : mesh_max.x,
					(corner & 2u) == 0u ? mesh_min.y : mesh_max.y,
					(corner & 4u) == 0u ? mesh_min.z : mesh_max.z);
			bool numeric_valid = true;
			vec2 x = add_interval(vec2(point.x), vec2(displacement_min.x, displacement_max.x), numeric_valid);
			vec2 y = add_interval(vec2(point.y), vec2(displacement_min.y, displacement_max.y), numeric_valid);
			vec2 z = add_interval(vec2(point.z), vec2(displacement_min.z, displacement_max.z), numeric_valid);
			vec2 world_x = affine_interval(row0, x, y, z, numeric_valid);
			vec2 world_y = affine_interval(row1, x, y, z, numeric_valid);
			vec2 world_z = affine_interval(row2, x, y, z, numeric_valid);
			// Frame N-1 motion-history records live in Frame N-1's world volume (validated
			// against previous_decl_min..previous_decl_max), not Frame N's recentered cull box.
			bool inside_cull = previous || contained(world_x, world_y, world_z, proof.cull_min.xyz, proof.cull_max.xyz);
			// Inverse each corner interval separately. Never inverse a collapsed world AABB.
			if (proof.source_accessor.w == 2u) {
				vec4 inverse0 = previous ? proof.previous_host_inverse_rows[0] : proof.current_host_inverse_rows[0];
				vec4 inverse1 = previous ? proof.previous_host_inverse_rows[1] : proof.current_host_inverse_rows[1];
				vec4 inverse2 = previous ? proof.previous_host_inverse_rows[2] : proof.current_host_inverse_rows[2];
				x = affine_interval(inverse0, world_x, world_y, world_z, numeric_valid);
				y = affine_interval(inverse1, world_x, world_y, world_z, numeric_valid);
				z = affine_interval(inverse2, world_x, world_y, world_z, numeric_valid);
			} else {
				x = world_x;
				y = world_y;
				z = world_z;
			}
			if (!numeric_valid) {
				record_fault |= NUMERIC_FAULT;
				first_failure = min(first_failure, failure_base + surface);
			} else if (!inside_cull || !contained(x, y, z, declaration_min, declaration_max)) {
				record_fault |= BOUNDS_FAULT;
				first_failure = min(first_failure, failure_base + surface);
			}
		}
	}
	return record_fault;
}

#endif

bool valid_surface_span() {
	// Divide the actual runtime command extent before comparing; never multiply
	// an untrusted count. The same Core owner supplies EXTERNAL_MAX_SURFACES.
	return params.surface_count > 0u && params.surface_count <= EXTERNAL_MAX_SURFACES &&
#ifdef MODE_FINALIZE
			params.surface_count <= uint(commands.words.length()) / 5u &&
#endif
			params.surface_count <= uint(proof.surfaces.length());
}

#ifdef MODE_INIT
void initialize_guard() {
	for (uint i = 0u; i < 16u; i++) {
		scratch.words[i] = 0u;
	}
	scratch.words[9] = 0xffffffffu;
	scratch.words[11] = params.surface_count; // Immutable physical table shape for later modes.
	uint mesh_variant_count = proof.options.z;
	scratch.words[12] = mesh_variant_count; // Immutable multi-mesh mode for later modes.
	if (uint(scratch.words.length()) >= 32u) {
		for (uint m = 0u; m < MAX_MESH_VARIANTS; m++) {
			scratch.words[MESH_FIRST_OFFSET + m] = 0xffffffffu;
			scratch.words[MESH_COUNT_OFFSET + m] = 0u;
		}
	}
	uint initial_fault = 0u;
	bool flag_empty = (params.mode_flags & MODE_FLAG_EMPTY) != 0u;
	bool flag_no_motion = (params.mode_flags & MODE_FLAG_NO_MOTION) != 0u;
	bool flag_aux_params = (params.mode_flags & MODE_FLAG_AUX_PARAMS) != 0u;
	bool flag_instance64 = (params.mode_flags & MODE_FLAG_INSTANCE64) != 0u;
	uint expected_profile = flag_instance64 ? 6u : 1u;
#ifdef MODE_EMPTY
	flag_empty = true;
#endif
#ifdef MOTION_DISABLED
	flag_no_motion = true;
#endif
#ifdef AUX_PARAMS_ENABLED
	flag_aux_params = true;
#endif
#ifdef INSTANCE64_COMPACT
	flag_instance64 = true;
	expected_profile = 6u;
#endif
	if (flag_empty && params.capacity != 0u) {
		initial_fault |= COUNT_FAULT;
	}
	if (!valid_surface_span() || params.capacity > (1u << 20u) ||
			(params.mode_flags & ~MODE_FLAGS_MASK) != 0u ||
			(flag_instance64 && !flag_no_motion) ||
			params.reserved1 != 0u) {
		initial_fault |= META_FAULT;
	}
	if (uint(output_meta.words.length()) < 8u) {
		initial_fault |= META_FAULT;
	} else {
		for (uint i = 0u; i < 8u; i++) {
			scratch.words[i] = output_meta.words[i];
		}
		if (scratch.words[3] != 0u) {
			initial_fault |= SOURCE_FAULT;
		}
		if (scratch.words[0] > params.capacity || scratch.words[4] != params.capacity) {
			initial_fault |= COUNT_FAULT;
		}
		if (scratch.words[1] != 0u || scratch.words[2] != 0u || scratch.words[5] != expected_profile ||
				scratch.words[6] != params.sequence_low || scratch.words[7] != params.sequence_high) {
			initial_fault |= META_FAULT;
		}
	}
	if (proof.source_accessor.x >= uint(source_count.words.length())) {
		initial_fault |= SOURCE_FAULT;
	} else if (source_count.words[proof.source_accessor.x] != scratch.words[0]) {
		initial_fault |= COUNT_FAULT;
	}
	// Bounds are checked per descriptor before every load, including empty
	// packets. Count and gate faults accumulate independently. No rule/mask
	// can omit a selected gate or reinterpret Count16's trailing words.
	if (proof.source_gate_words.x >= uint(source_count_validity.words.length())) {
		initial_fault |= SOURCE_FAULT;
	} else if (source_count_validity.words[proof.source_gate_words.x] != 0u) {
		initial_fault |= SOURCE_FAULT;
	}
	if (proof.source_gate_words.y >= uint(source_attributes_validity.words.length())) {
		initial_fault |= SOURCE_FAULT;
	} else if (source_attributes_validity.words[proof.source_gate_words.y] != 0u) {
		initial_fault |= SOURCE_FAULT;
	}
	if (proof.source_gate_words.z >= uint(source_dense_ids_validity.words.length())) {
		initial_fault |= SOURCE_FAULT;
	} else if (source_dense_ids_validity.words[proof.source_gate_words.z] != 0u) {
		initial_fault |= SOURCE_FAULT;
	}
	if (proof.source_gate_words.w >= uint(source_instance_gate.words.length())) {
		initial_fault |= SOURCE_FAULT;
	} else if (source_instance_gate.words[proof.source_gate_words.w] != 0u) {
		initial_fault |= SOURCE_FAULT;
	}
	if (flag_no_motion && proof.options.x != 0u) {
		initial_fault |= META_FAULT;
	}
	if (flag_aux_params) {
		if (proof.options.y != 1u) {
			initial_fault |= META_FAULT;
		}
	} else {
		if (proof.options.y != 0u) {
			initial_fault |= META_FAULT;
		}
	}
	if (flag_instance64 && mesh_variant_count != 0u) {
		initial_fault |= META_FAULT;
	}
	const uint SOFT_BOUNDS_CULL_FLAG = 1u;
	bool multi_mesh_invalid = mesh_variant_count != 0u &&
			(mesh_variant_count < 2u || mesh_variant_count > MAX_MESH_VARIANTS ||
					params.surface_count < mesh_variant_count || uint(scratch.words.length()) < 32u);
	if (proof.source_accessor.y != 0u || proof.source_accessor.z != 0u || proof.source_accessor.w < 1u || proof.source_accessor.w > 2u ||
			proof.options.x > 1u || proof.options.y > 1u || multi_mesh_invalid || (proof.options.w & ~SOFT_BOUNDS_CULL_FLAG) != 0u ||
			!bounds_shape(proof.current_decl_min, proof.current_decl_max, true) ||
			(proof.options.x != 0u && !bounds_shape(proof.previous_decl_min, proof.previous_decl_max, true)) || !bounds_shape(proof.cull_min, proof.cull_max, true)) {
		initial_fault |= META_FAULT;
	}
	for (uint row = 0u; row < 3u; row++) {
		vec4 current_row = proof.current_host_inverse_rows[row];
		vec4 previous_row = proof.previous_host_inverse_rows[row];
		if (!finite_vec(current_row.xyz) || !finite_normal_or_zero(current_row.w) ||
				(proof.options.x != 0u && (!finite_vec(previous_row.xyz) || !finite_normal_or_zero(previous_row.w)))) {
			initial_fault |= NUMERIC_FAULT;
		}
	}
	uint surface_mesh_mask = 0u;
	for (uint i = 0u; i < min(min(params.surface_count, EXTERNAL_MAX_SURFACES), uint(proof.surfaces.length())); i++) {
		SurfaceProof bound = proof.surfaces[i];
		bool invalid_mesh_index = mesh_variant_count != 0u ? (bound.command.z >= mesh_variant_count) : (bound.command.z != 0u);
		if (!bounds_shape(bound.current_mesh_min, bound.current_mesh_max, false) ||
				(proof.options.x != 0u && !bounds_shape(bound.previous_mesh_min, bound.previous_mesh_max, false)) ||
				!bounds_shape(bound.current_displacement_min, bound.current_displacement_max, false) ||
				(proof.options.x != 0u && !bounds_shape(bound.previous_displacement_min, bound.previous_displacement_max, false)) ||
				bound.command.x > 1u || bound.command.y == 0u || invalid_mesh_index || bound.command.w != 0u) {
			initial_fault |= META_FAULT;
		} else if (mesh_variant_count != 0u && mesh_variant_count <= MAX_MESH_VARIANTS) {
			surface_mesh_mask |= (1u << bound.command.z);
		}
	}
	if (mesh_variant_count >= 2u && mesh_variant_count <= MAX_MESH_VARIANTS && surface_mesh_mask != ((1u << mesh_variant_count) - 1u)) {
		initial_fault |= META_FAULT;
	}
	// Immutable across all validation lanes: a record failure must not cause
	// other lanes to skip validation or race on the aggregate atomic fault.
	scratch.words[10] = initial_fault;
	if (initial_fault != 0u) {
		fault(initial_fault, 0u);
	}
}
#endif

void main() {
	// K-owned scratch/status buffers have fixed minimum sizes. Refuse without
	// any store if malformed descriptors reach the shader; owner preflight reports it.
	if (uint(scratch.words.length()) < 16u) {
		return;
	}
#ifdef MODE_FINALIZE
	if (uint(status.words.length()) < 8u) {
		return;
	}
#endif
#ifdef MODE_INIT
	if (gl_GlobalInvocationID.x == 0u) {
		initialize_guard();
	}
#endif
#ifdef MODE_VALIDATE
	// A later mode cannot rely on metadata from a differently shaped INIT.
	if (!valid_surface_span() || params.surface_count != scratch.words[11] || proof.options.z != scratch.words[12] ||
			(proof.options.z != 0u && uint(scratch.words.length()) < 32u)) {
		if (gl_GlobalInvocationID.x == 0u) {
			fault(META_FAULT, 0u);
		}
		return;
	}
#endif
#ifdef MODE_VALIDATE
	uint lane = gl_GlobalInvocationID.x;
	if (params.record_base > params.capacity || params.record_count > params.capacity - params.record_base) {
		if (lane == 0u) {
			fault(COUNT_FAULT, 0u);
		}
		return;
	}
	// Workgroup-uniform early exit for dead-tail workgroups before touching shared
	// memory or executing workgroup barriers (scratch.words[0] and scratch.words[10]
	// are immutable across MODE_VALIDATE).
	uint wg_first_lane = lane & ~63u;
	if (wg_first_lane >= params.record_count ||
			params.record_base + wg_first_lane >= scratch.words[0] ||
			scratch.words[10] != 0u) {
		return;
	}
	uint lid = gl_LocalInvocationID.x;
	// Uniformly initialize workgroup-local atomic accumulators so 64 threads
	// coalesce into at most 1 global atomic per mesh variant (64x less mobile
	// L2 atomic contention on Adreno/Mali/Apple).
	if (lid == 0u) {
		s_soft_reject = 0u;
	}
	if (lid < MAX_MESH_VARIANTS) {
		s_mesh_first[lid] = 0xffffffffu;
		s_mesh_count[lid] = 0u;
	}
	barrier();

	uint ordinal = params.record_base + lane;
	// Never fetch uninitialized tails, or a source/meta/header-faulted packet.
	bool active_lane = lane < params.record_count && ordinal < scratch.words[0];
	if (active_lane) {
		uint current_capacity = uint(current_records.words.length()) / RECORD_WORDS;
		if (ordinal >= current_capacity) {
			fault(COUNT_FAULT, failure_ordinal(ordinal, false));
			active_lane = false;
		}
	}
	if (active_lane) {
		uint first_failure;
		uint bits = validate_record(ordinal, false, first_failure);
#ifdef AUX_PARAMS_ENABLED
		if (ordinal >= uint(instance_aux_params.words.length()) / 8u) {
			bits |= COUNT_FAULT;
			first_failure = min(first_failure, failure_ordinal(ordinal, false));
		} else {
			uint aux_base = ordinal * 8u;
			for (uint k = 0u; k < 8u; k++) {
				if (!finite_normal_or_zero(uintBitsToFloat(instance_aux_params.words[aux_base + k]))) {
					bits |= NUMERIC_FAULT;
					first_failure = min(first_failure, failure_ordinal(ordinal, false));
				}
			}
		}
#endif
#ifdef INSTANCE64_COMPACT
		uint flags = 1u;
#else
		uint flags = current_records.words[ordinal * RECORD_WORDS + 46u];
#endif
		if ((flags & 2u) != 0u) {
#ifdef MOTION_DISABLED
			bits |= HISTORY_FAULT;
			first_failure = min(first_failure, failure_ordinal(ordinal, true));
#else
			if (proof.options.x == 0u || ordinal >= uint(previous_records.words.length()) / RECORD_WORDS) {
				bits |= HISTORY_FAULT;
				first_failure = min(first_failure, failure_ordinal(ordinal, true));
			} else {
				uint previous_failure;
				bits |= validate_record(ordinal, true, previous_failure);
				first_failure = min(first_failure, previous_failure);
			}
#endif
		}
		const uint SOFT_BOUNDS_CULL_FLAG = 1u;
		if ((proof.options.w & SOFT_BOUNDS_CULL_FLAG) != 0u && bits == BOUNDS_FAULT) {
			// S-01/S-02: Soft-cull ONLY this outlier particle in-place (zero 3x3 basis + safe cull
			// center origin + clear motion history flag) instead of zeroing the entire emitter.
			// Record soft-rejected count in scratch.words[13] for diagnostics.
			uint base = ordinal * RECORD_WORDS;
			float safe_x = 0.5 * (proof.cull_min.x + proof.cull_max.x);
			float safe_y = 0.5 * (proof.cull_min.y + proof.cull_max.y);
			float safe_z = 0.5 * (proof.cull_min.z + proof.cull_max.z);
			current_records.words[base + 0u] = 0u;
			current_records.words[base + 1u] = 0u;
			current_records.words[base + 2u] = 0u;
			current_records.words[base + 3u] = floatBitsToUint(safe_x);
			current_records.words[base + 4u] = 0u;
			current_records.words[base + 5u] = 0u;
			current_records.words[base + 6u] = 0u;
			current_records.words[base + 7u] = floatBitsToUint(safe_y);
			current_records.words[base + 8u] = 0u;
			current_records.words[base + 9u] = 0u;
			current_records.words[base + 10u] = 0u;
			current_records.words[base + 11u] = floatBitsToUint(safe_z);
#ifndef INSTANCE64_COMPACT
			if ((flags & 2u) != 0u) {
				atomicAnd(current_records.words[base + 46u], ~2u);
			}
#endif
			atomicAdd(s_soft_reject, 1u);
			bits = 0u;
		}
		if (bits != 0u) {
			fault(bits, first_failure);
		} else if (proof.options.z != 0u) {
			uint mesh_index = (flags >> MESH_INDEX_SHIFT) & MESH_INDEX_MASK;
			atomicMin(s_mesh_first[mesh_index], ordinal);
			atomicAdd(s_mesh_count[mesh_index], 1u);
		}
	}
	barrier();
	if (lid == 0u && s_soft_reject != 0u) {
		atomicAdd(scratch.words[13], s_soft_reject);
	}
	if (lid < MAX_MESH_VARIANTS && s_mesh_count[lid] != 0u) {
		atomicMin(scratch.words[MESH_FIRST_OFFSET + lid], s_mesh_first[lid]);
		atomicAdd(scratch.words[MESH_COUNT_OFFSET + lid], s_mesh_count[lid]);
	}
#endif
#ifdef MODE_FINALIZE
	if (gl_GlobalInvocationID.x != 0u) {
		return;
	}
	if (!valid_surface_span() || params.surface_count != scratch.words[11] || proof.options.z != scratch.words[12] ||
			(proof.options.z != 0u && uint(scratch.words.length()) < 32u)) {
		fault(META_FAULT, 0u);
	}
	if (scratch.words[8] == 0u && proof.options.z != 0u && scratch.words[0] != 0u) {
		uint total_mesh_count = 0u;
		uint expected_next = 0u;
		for (uint m = 0u; m < proof.options.z; m++) {
			uint m_cnt = scratch.words[MESH_COUNT_OFFSET + m];
			uint m_first = scratch.words[MESH_FIRST_OFFSET + m];
			if (m_cnt > 0u) {
				if (m_first != expected_next || m_cnt > scratch.words[0] - expected_next) {
					fault(META_FAULT, 0u);
					break;
				}
				expected_next += m_cnt;
			}
			total_mesh_count += m_cnt;
		}
		if (total_mesh_count != scratch.words[0]) {
			fault(META_FAULT, 0u);
		}
	}
	uint bits = scratch.words[8];
	status.words[0] = bits;
	status.words[1] = bits == 0u ? scratch.words[0] : 0u;
	status.words[2] = 0u;
	status.words[3] = 0u;
	status.words[4] = params.sequence_low;
	status.words[5] = params.sequence_high;
	status.words[6] = 1u;
	status.words[7] = 0u;
	// Extents are also preflighted by the owner; range guards prevent OOB if a
	// malformed component caller violates that precondition. Clear the entire
	// bounded physical command table even when count/proof metadata is corrupt.
	for (uint i = 0u; i < min(EXTERNAL_MAX_SURFACES * 5u, uint(commands.words.length())); i++) {
		commands.words[i] = 0u;
	}
	// Only a fault-free nonempty packet populates command slots.
	if (bits == 0u && scratch.words[0] != 0u) {
		for (uint i = 0u; i < params.surface_count; i++) {
			uint m = proof.surfaces[i].command.z;
			uint cnt = (proof.options.z != 0u) ? scratch.words[MESH_COUNT_OFFSET + m] : scratch.words[0];
			uint first = (proof.options.z != 0u) ? scratch.words[MESH_FIRST_OFFSET + m] : 0u;
			if (cnt > 0u) {
				commands.words[i * 5u] = proof.surfaces[i].command.y;
				commands.words[i * 5u + 1u] = cnt;
				if (proof.surfaces[i].command.x != 0u) {
					commands.words[i * 5u + 4u] = first;
				} else {
					commands.words[i * 5u + 3u] = first;
				}
			}
		}
	}
#endif
}
