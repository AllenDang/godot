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

layout(set = 2, binding = 1, std430) restrict readonly buffer Instance192Previous {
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
		uint base = index * 4u;
		vec4 row0 = transforms.data[base + 0u];
		vec4 row1 = transforms.data[base + 1u];
		vec4 row2 = transforms.data[base + 2u];
		float det = determinant(mat3(row0.xyz, row1.xyz, row2.xyz));
		return det < 0.0 ? 5u : 1u;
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

Instance192Record instance192_read(uint index, bool previous) {
	Instance192Record record;
	if (instance64_compact) {
		uint base = index * 4u;
		vec4 row0 = transforms.data[base + 0u];
		vec4 row1 = transforms.data[base + 1u];
		vec4 row2 = transforms.data[base + 2u];
		vec4 packed = transforms.data[base + 3u];
		record.model = transpose(mat4(row0, row1, row2, vec4(0.0, 0.0, 0.0, 1.0)));
		mat3 m3 = mat3(record.model);
		float det = determinant(m3);
		if (abs(det) > 1e-12) {
			mat3 inv3 = inverse(m3);
			record.normal = transpose(inv3);
			vec3 inv_t = -(inv3 * vec3(row0.w, row1.w, row2.w));
			record.inverse_model = mat4(vec4(inv3[0], 0.0), vec4(inv3[1], 0.0), vec4(inv3[2], 0.0), vec4(inv_t, 1.0));
		} else {
			record.normal = mat3(1.0);
			record.inverse_model = mat4(1.0);
		}
		record.color = vec4(unpackHalf2x16(floatBitsToUint(packed.x)), unpackHalf2x16(floatBitsToUint(packed.y)));
		record.custom = vec4(unpackHalf2x16(floatBitsToUint(packed.z)), unpackHalf2x16(floatBitsToUint(packed.w)));
		record.flags = det < 0.0 ? 5u : 1u;
		return record;
	}
	// Invalid history uses current geometry and never fetches stale previous.
	previous = previous && instance192_has_history(instance192_flags(index));
	record.model = transpose(mat4(instance192_row(index, 0u, previous), instance192_row(index, 1u, previous), instance192_row(index, 2u, previous), vec4(0.0, 0.0, 0.0, 1.0)));
	record.normal = transpose(mat3(instance192_row(index, 3u, previous).xyz, instance192_row(index, 4u, previous).xyz, instance192_row(index, 5u, previous).xyz));
	record.inverse_model = transpose(mat4(instance192_row(index, 6u, previous), instance192_row(index, 7u, previous), instance192_row(index, 8u, previous), vec4(0.0, 0.0, 0.0, 1.0)));
	record.color = instance192_row(index, 9u, previous);
	record.custom = instance192_row(index, 10u, previous);
	record.flags = floatBitsToUint(instance192_row(index, 11u, previous).z);
	return record;
}

bool instance192_front_facing(bool raster_front, uint flags) {
	if (!instance192_triangle_topology) {
		return raster_front; // Ordinary point/line material semantics.
	}
	return raster_front != ((flags & 4u) != 0u);
}

bool instance192_discard_face(bool logical_front) {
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
