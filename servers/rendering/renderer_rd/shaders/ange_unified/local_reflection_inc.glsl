// The atlas is ordered by decreasing probe size. Apply smaller volumes first.
// RGB is premultiplied radiance, alpha is the covered fraction of the environment.
void ange_accumulate_reflection(uint index, vec3 vertex, vec3 direction, float lod, inout vec4 result) {
	vec3 extents = reflections.data[index].box_extents;
	vec3 pos = (reflections.data[index].local_matrix * vec4(vertex, 1.0)).xyz;
	vec3 clearance = extents - abs(pos);
	if (any(lessThan(clearance, vec3(0.0))) || reflections.data[index].intensity <= 0.0) {
		return;
	}

	float coverage = 1.0;
	if (reflections.data[index].blend_distance > 0.0) {
		vec3 fade = clamp(clearance / max(min(vec3(reflections.data[index].blend_distance), extents), vec3(1e-5)), 0.0, 1.0);
		coverage = fade.x * fade.y * fade.z;
		coverage *= coverage;
	}
	float weight = coverage * (1.0 - result.a);
	if (weight <= 0.0) {
		return;
	}

	vec3 ray = mat3(reflections.data[index].local_matrix) * direction;
	if (reflections.data[index].box_project) {
		vec3 distance_to_face = extents - mix(-pos, pos, greaterThanEqual(ray, vec3(0.0)));
		vec3 t = mix(vec3(1e30), distance_to_face / max(abs(ray), vec3(1e-8)), greaterThan(abs(ray), vec3(1e-8)));
		ray = pos + ray * min(t.x, min(t.y, t.z)) - reflections.data[index].box_offset;
	}
	vec2 uv = vec3_to_oct_with_border(ray, scene_data_block.data.reflection_atlas_border_size);
	vec3 radiance = textureLod(sampler2DArray(reflection_atlas, DEFAULT_SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP), vec3(uv, reflections.data[index].index), lod).rgb;
	result.rgb += radiance * (weight * reflections.data[index].intensity * reflections.data[index].exposure_normalization * float(REFLECTION_MULTIPLIER));
	result.a += weight;
}

#if !defined(MODE_VOXEL_CAPTURE) && (defined(TILE_WORLD_REFLECTIONS_ENABLED) || defined(ANGE_FORWARD_WORLD_REFLECTIONS))
// Interpolate radiosity only across the same coplanar material. Neighboring
// sheets, different emissive surfaces and hard corners keep their own values.
vec3 ange_surface_radiance(ivec3 cell, int face, uvec2 material, vec3 hit, vec3 hit_normal) {
	int axis = face / 2;
	int u = (axis + 1) % 3;
	int v = (axis + 2) % 3;
	vec2 delta = clamp(vec2(hit[u] - float(cell[u]), hit[v] - float(cell[v])) - 0.5, -0.5, 0.5);
	vec2 f = abs(delta);
	float total = (1.0 - f.x) * (1.0 - f.y);
	vec3 sum = total * decode_surface_radiance(voxels.words[VOXEL_PAYLOAD + voxel_index(cell) * 6 + face]);
	// Cold path (voxel reflection hits only): keep the 3-neighbor gather rolled to
	// avoid tripling 12+ CFG basic blocks inside ver=20's tight qglc link budget.
#ifdef GL_EXT_control_flow_attributes
	[[dont_unroll]]
#endif
	for (int i = 1; i < 4; i++) {
		ivec3 q = cell;
		q[u] += (i & 1) * int(sign(delta.x));
		q[v] += (i >> 1) * int(sign(delta.y));
		if (!inside_voxels(q)) {
			continue;
		}
		int idx = voxel_index(q);
		if ((voxel_faces(voxels.words[idx]) & (1u << face)) == 0u) {
			continue;
		}
		int slot = idx * 6 + face;
		uvec2 neighbor = voxel_surface(slot);
		if (any(notEqual(material & 0xffffffu, neighbor & 0xffffffu))) {
			continue;
		}
		float separation = abs(dot(voxel_face_center(q, face, neighbor.y) - hit, hit_normal));
		vec2 bilinear = mix(1.0 - f, f, vec2(i & 1, i >> 1));
		float w = bilinear.x * bilinear.y * (1.0 - smoothstep(0.04, 0.15, separation));
		sum += w * decode_surface_radiance(voxels.words[VOXEL_PAYLOAD + slot]);
		total += w;
	}
	return sum / total;
}

// Color and depth come from the same previous-camera footprint in the M1
// pyramid. Use only matte world hits and retain current-frame radiance.
vec3 ange_refine_surface_radiance(vec3 hit, vec3 normal, vec3 radiance) {
#ifdef ANGE_UNIFIED_FORWARD_SPEC_FLAGS
	bool prev_ortho = !sc_camera_perspective() && ange_unified.prev_camera_origin_ortho.w > 0.5;
#else
	bool prev_ortho = ange_unified.prev_camera_origin_ortho.w > 0.5;
#endif
	vec3 to_camera = prev_ortho ? -ange_unified.prev_view_depth_row.xyz : ange_unified.prev_camera_origin_ortho.xyz - hit;
	if (dot(normal, to_camera) <= 0.0) {
		return radiance;
	}
	vec4 clip = ange_unified.prev_view_proj * vec4(hit, 1.0);
	float z = prev_ortho ? dot(ange_unified.prev_view_depth_row, vec4(hit, 1.0)) : clip.w;
	if (clip.w <= 0.0 || clip.z <= 0.0 || clip.z >= clip.w || z <= 0.0) {
		return radiance;
	}
	vec2 fsize = ange_unified.gi_cascade_scroll_offset[1].xy;
	vec2 inv_fsize = vec2(ange_unified.gi_cascade_scroll_offset[1].z, ange_unified.gi_cascade_scroll_offset[2].x);
	ivec2 size = ivec2(fsize);
	vec2 uv = clip.xy / clip.w * 0.5 + 0.5;
	vec2 pixel = uv * fsize - 0.5;
	ivec2 base = ivec2(floor(pixel));
	if (any(lessThan(base, ivec2(0))) || any(greaterThanEqual(base + 1, size))) {
		return radiance;
	}
	float tolerance = clamp(z * 0.02, 0.015, 0.12);
	vec4 depths = textureGather(sampler2D(gi_screen_linear_depth, SAMPLER_NEAREST_CLAMP), (vec2(base) + 1.0) * inv_fsize, 0);
	vec4 dz_abs = abs(depths - vec4(z));
	// Fast path: when all 4 depth taps are within the flat tolerance, all depth weights equal 1.0,
	// confidence == 1.0, and a single hardware bilinear fetch equals the 4-tap manual sum bit-exactly.
	if (all(lessThanEqual(dz_abs, vec4(tolerance * 0.25)))) {
		vec3 sum = textureLod(sampler2D(gi_surface_radiance, SAMPLER_LINEAR_CLAMP), uv, 0.0).rgb;
		return radiance * 0.125 + 0.875 * sum;
	}
	vec2 f = fract(pixel);
	vec4 dw = vec4(1.0) - smoothstep(vec4(tolerance * 0.25), vec4(tolerance), dz_abs);
	vec2 w0 = 1.0 - f;
	// textureGather order: .w=(0,0), .z=(1,0), .x=(0,1), .y=(1,1).
	vec4 bw = vec4(w0.x * f.y, f.x * f.y, f.x * w0.y, w0.x * w0.y) * dw;
	float confidence = (bw.w + bw.z) + (bw.x + bw.y);
	if (confidence <= 0.0) {
		return radiance;
	}
	vec3 sum = vec3(0.0);
	if (bw.w > 0.0) {
		sum += bw.w * texelFetch(sampler2D(gi_surface_radiance, SAMPLER_NEAREST_CLAMP), base, 0).rgb;
	}
	if (bw.z > 0.0) {
		sum += bw.z * texelFetch(sampler2D(gi_surface_radiance, SAMPLER_NEAREST_CLAMP), base + ivec2(1, 0), 0).rgb;
	}
	if (bw.x > 0.0) {
		sum += bw.x * texelFetch(sampler2D(gi_surface_radiance, SAMPLER_NEAREST_CLAMP), base + ivec2(0, 1), 0).rgb;
	}
	if (bw.y > 0.0) {
		sum += bw.y * texelFetch(sampler2D(gi_surface_radiance, SAMPLER_NEAREST_CLAMP), base + ivec2(1, 1), 0).rgb;
	}
	return radiance * (1.0 - 0.875 * confidence) + 0.875 * sum;
}
#endif

#if !defined(MODE_VOXEL_CAPTURE) && defined(ANGE_FORWARD_WORLD_REFLECTIONS) && !defined(WRITE_FOG_MASK) && !defined(UBERSHADER)
float ange_reflect_world_broad(float roughness, float reflectance, float material_visibility, vec4 broad_surface, inout vec4 local) {
	if (local.a >= 1.0) {
		return 0.0;
	}
	float available = 1.0 - local.a;
#if defined(CUSTOM_RADIANCE_USED) || defined(USE_LIGHTMAP)
	float broad = smoothstep(0.18, 0.35, roughness);
#else
	float alpha = roughness * roughness;
	float a2 = alpha * alpha;
	const float cone_slope2 = 0.171572875;
	float tail = a2 * (1.0 + cone_slope2) / (a2 + cone_slope2);
	float importance = smoothstep(0.04, 0.25, reflectance);
	vec2 fade_range = mix(vec2(0.18, 0.35), vec2(0.65, 0.85), importance);
	float broad = mix(tail, 1.0, smoothstep(fade_range.x, fade_range.y, roughness));
#endif
	local += vec4(broad_surface.rgb * material_visibility, broad_surface.a) * (available * broad);
	if (broad >= 1.0 || reflectance <= 0.01) {
		return 0.0;
	}
	return (1.0 - broad) * smoothstep(0.01, 0.04, reflectance) * available;
}

bool ange_reflect_world_sharp(vec3 origin_base, vec3 dir_view, float sharp_scale, out float out_weight, out vec3 out_radiance) {
	vec3 direction = normalize(vec3(
			dot(scene_data.inv_view_matrix[0].xyz, dir_view),
			dot(scene_data.inv_view_matrix[1].xyz, dir_view),
			dot(scene_data.inv_view_matrix[2].xyz, dir_view)));
	vec3 origin = origin_base + 0.04 * direction;
	if (!inside_voxels(ivec3(floor(origin)))) {
		out_weight = 0.0;
		out_radiance = vec3(0.0);
		return false;
	}
	ivec3 cell;
	int face;
	float t;
	float hit_denom;
	uvec2 material;
	uint cell_coverage;
	if (!trace_voxels_mat(origin, direction, 32.0, cell, face, t, hit_denom, material, cell_coverage)) {
		out_weight = 0.0;
		out_radiance = vec3(0.0);
		return false;
	}
	float distance_weight = 1.0 - smoothstep(24.0, 32.0, t);
	vec3 border = min(origin, vec3(VOXEL_SIZE) - origin);
	out_weight = smoothstep(0.0, 2.0, min(border.x, min(border.y, border.z))) * distance_weight * sharp_scale;
	out_radiance = vec3(0.0);
	if (hit_denom < 0.0) {
		vec3 hit_normal = decode_normal(material.x, face);
		vec3 hit = origin + direction * t;
		out_radiance = ange_surface_radiance(cell, face, material, hit, hit_normal);
		if (ange_unified.gi_sky_ambient_ground.w > 0.5 && (cell_coverage & (1u << (24 + face))) == 0u) {
			out_radiance = ange_refine_surface_radiance(voxel_params.origin_scale.xyz + hit / voxel_params.origin_scale.w, hit_normal, out_radiance);
		}
	}
	return true;
}
#endif

// Fill the uncovered part of a glossy reflection with the first world-space
// surface it sees. The light cache contains emission, direct and bounced light.
// An escaped ray retains the normal environment lookup.
void ange_reflect_world(vec3 world_pos, vec3 normal, vec3 direction, float roughness, float reflectance, float material_visibility, vec4 broad_surface, inout vec4 local) {
#if !defined(MODE_VOXEL_CAPTURE) && (defined(TILE_WORLD_REFLECTIONS_ENABLED) || defined(ANGE_FORWARD_WORLD_REFLECTIONS))
#if defined(ANGE_FORWARD_WORLD_REFLECTIONS) && !defined(WRITE_FOG_MASK) && !defined(UBERSHADER)
	if (local.a >= 1.0) {
#else
	if (local.a >= 1.0 || ange_unified.gi_cascade_scroll_offset[0].y < 0.5) {
#endif
		return;
	}
	float available = 1.0 - local.a;
	// A broad cosine integral and a sharp first hit share the uncovered energy.
	// Coverage is premultiplied, so a missing surface leaves its share for the sky.
#if defined(CUSTOM_RADIANCE_USED) || defined(USE_LIGHTMAP)
	// These forward variants only replace their existing sharp reflection.
	float broad = smoothstep(0.18, 0.35, roughness);
#else
	float alpha = roughness * roughness;
	float a2 = alpha * alpha;
	// Normal-incidence GGX half-vector slopes. For a 45-degree reflection cone,
	// tan^2(half angle) is 3 - 2*sqrt(2). Normalize the tail to the rough endpoint.
	const float cone_slope2 = 0.171572875;
	float tail = a2 * (1.0 + cone_slope2) / (a2 + cone_slope2);
	// Low-reflectance surfaces give up the expensive sharp query earlier.
	float importance = smoothstep(0.04, 0.25, reflectance);
	vec2 fade_range = mix(vec2(0.18, 0.35), vec2(0.65, 0.85), importance);
	float broad = mix(tail, 1.0, smoothstep(fade_range.x, fade_range.y, roughness));
#endif
	local += vec4(broad_surface.rgb * material_visibility, broad_surface.a) * (available * broad);
#ifdef ANGE_FORWARD_WORLD_REFLECTIONS
	if (sc_skip_sharp_world_reflection() || broad >= 1.0 || reflectance <= 0.01) {
#else
	if (broad >= 1.0 || reflectance <= 0.01) {
#endif
		return;
	}
#ifdef ANGE_FORWARD_WORLD_REFLECTIONS
	// Forward callers pass the view-space reflection vector so matte/rough pixels skip
	// mat3(inv_view_matrix) * dir + normalize and drop inv_view_matrix's live range across GI.
	direction = normalize(vec3(
			dot(scene_data.inv_view_matrix[0].xyz, direction),
			dot(scene_data.inv_view_matrix[1].xyz, direction),
			dot(scene_data.inv_view_matrix[2].xyz, direction)));
#endif
	vec3 origin = (world_pos - voxel_params.origin_scale.xyz) * voxel_params.origin_scale.w;
	// Offset by a fraction of a cell to avoid the receiver's quantized plane.
	origin += 0.12 * normal + 0.04 * direction;
	if (!inside_voxels(ivec3(floor(origin)))) {
		return;
	}
	ivec3 cell;
	int face;
	float t;
	float hit_denom;
	uvec2 material;
	uint cell_coverage;
	if (!trace_voxels_mat(origin, direction, 32.0, cell, face, t, hit_denom, material, cell_coverage)) {
		return;
	}
	float distance_weight = 1.0 - smoothstep(24.0, 32.0, t);
	vec3 border = min(origin, vec3(VOXEL_SIZE) - origin);
	float coverage = smoothstep(0.0, 2.0, min(border.x, min(border.y, border.z))) * distance_weight;
	coverage *= (1.0 - broad) * smoothstep(0.01, 0.04, reflectance);
	float weight = coverage * available;
	vec3 radiance = vec3(0.0);
	if (hit_denom < 0.0) {
		vec3 hit_normal = decode_normal(material.x, face);
		vec3 hit = origin + direction * t;
		radiance = ange_surface_radiance(cell, face, material, hit, hit_normal);
		if (ange_unified.gi_sky_ambient_ground.w > 0.5 && (cell_coverage & (1u << (24 + face))) == 0u) {
			radiance = ange_refine_surface_radiance(voxel_params.origin_scale.xyz + hit / voxel_params.origin_scale.w, hit_normal, radiance);
		}
	}
	// A first-hit ray already resolves external occlusion in this direction.
	local += vec4(weight * material_visibility * radiance, weight);
#endif
}
