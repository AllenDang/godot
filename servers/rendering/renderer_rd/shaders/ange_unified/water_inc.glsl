// View-space positions and positive axial depths use the current raster camera.
vec2 water_project(vec3 position) {
	vec4 clip = projection_matrix * vec4(position, 1.0);
	return clip.xy / clip.w * 0.5 + 0.5;
}

vec4 water_opaque_hit(vec2 uv) {
#ifdef MODE_WATER_SUBPASS
	float z = subpassLoad(water_depth_in).r;
#else
	float z = texelFetch(sampler2D(water_opaque_depth, SAMPLER_NEAREST_CLAMP), ivec2(gl_FragCoord.xy), 0).r;
#endif
	if (z <= 0.0 || z > gl_FragCoord.z) return vec4(0.0);
	vec4 hit = inv_projection_matrix * vec4(uv * 2.0 - 1.0, z, 1.0);
	return vec4(hit.xyz / hit.w, 1.0);
}

vec3 water_unproject_linear(vec2 uv, float axial_depth) {
	float clip_w = projection_matrix[3][3] - axial_depth * projection_matrix[2][3];
	float clip_z = projection_matrix[3][2] - axial_depth * projection_matrix[2][2];
	return (inv_projection_matrix * vec4((uv * 2.0 - 1.0) * clip_w, clip_z, clip_w)).xyz;
}

// Validate all four taps that contribute to the filtered opaque color. A
// foreground leaf in just one tap must invalidate the reconstruction.
vec4 water_refracted(vec3 surface, vec3 geo_n, vec3 n, vec3 view, vec3 hit) {
	float distance_m = length(hit - surface);
	float blend = smoothstep(0.05, 0.35, distance_m) * (1.0 - smoothstep(mix(35.0, 18.0, step(3.0, ange_unified.water_budget.y)), mix(60.0, 32.0, step(3.0, ange_unified.water_budget.y)), length(surface)));
	if (blend == 0.0) return vec4(0.0);
	vec3 ray = refract(-view, n, 1.0 / 1.333);
	if (ray.z >= -0.001) return vec4(0.0);
	vec2 uv = water_project(surface + ray * ((hit.z - surface.z) / ray.z));
	ivec2 size = textureSize(sampler2D(water_hiz, SAMPLER_NEAREST_CLAMP), 0);
	ivec2 base = ivec2(floor(uv * vec2(size) - 0.5));
	if (any(lessThan(base, ivec2(0))) || any(greaterThanEqual(base + 1, size))) return vec4(0.0);
	float valid = 1.0;
	for (int i = 0; i < 4; ++i) {
		ivec2 tap = base + ivec2(i & 1, i >> 1);
		float depth = texelFetch(sampler2D(water_hiz, SAMPLER_NEAREST_CLAMP), tap, 0).r;
		vec3 position = water_unproject_linear((vec2(tap) + 0.5) / vec2(size), depth);
		float below = dot(surface - position, geo_n);
		valid = min(valid, smoothstep(0.005, 0.08, below) * float(depth < 1e6));
	}
	vec2 edge = min(uv, 1.0 - uv) * vec2(size);
	blend *= valid * smoothstep(1.0, 3.0, min(edge.x, edge.y));
	return vec4(textureLod(sampler2D(water_radiance, SAMPLER_LINEAR_CLAMP), uv, 0.0).rgb, blend);
}

vec4 water_lake_hit(vec2 uv, vec3 world_normal, vec3 surface) {
	vec2 offset = world_normal.xz * min(0.018, 0.16 / max(1.0, -surface.z));
	vec2 sample_uv = uv + (mat3(scene_data.view_matrix) * vec3(offset.x, 0.0, offset.y)).xy;
	vec2 edge = min(sample_uv, 1.0 - sample_uv);
	if (min(edge.x, edge.y) <= 0.0 || world_normal.y < 0.75) return vec4(0.0);
	vec4 hit = textureLod(sampler2D(lake_reflection, SAMPLER_LINEAR_CLAMP), sample_uv, 0.0);
	if (hit.a > 1e-4) hit.rgb /= hit.a;
	hit.a *= smoothstep(0.0, 0.02, min(edge.x, edge.y)) * smoothstep(0.75, 0.95, world_normal.y);
	return hit;
}

vec4 water_trace(vec3 surface, vec3 geo_n, vec3 n, vec3 view, float roughness, int steps) {
	vec3 direction = reflect(-view, n);
	float below_plane = dot(direction, geo_n);
	if (below_plane < 0.02) {
		direction = normalize(direction + geo_n * (0.02 - below_plane));
	}
	vec3 origin = surface + geo_n * max(0.03, -surface.z * 0.0008);
	ivec2 size = textureSize(sampler2D(water_hiz, SAMPLER_NEAREST_CLAMP), 0);
	int levels = textureQueryLevels(sampler2D(water_hiz, SAMPLER_NEAREST_WITH_MIPMAPS_CLAMP));
	// Project a finite ray; march in screen coordinates with perspective-correct
	// depth. Advance to a cell boundary on a miss, descend in place on overlap.
	float ray_length = direction.z > 0.0 ? min(80.0, (-origin.z - scene_data.z_near) / direction.z) : 80.0;
	if (ray_length <= 0.01) return vec4(0.0);
	vec3 end = origin + ray_length * direction;
	vec2 start_uv = water_project(origin);
	vec2 span = water_project(end) - start_uv;
	float pixels = length(span * vec2(size));
	if (pixels < 1.0) return vec4(0.0);
	vec2 safe_span = mix(span, vec2(1e-7), lessThan(abs(span), vec2(1e-7)));
	float t = 1.0 / pixels;
	int mip = 0;
	for (int i = 0; i < steps && t < 1.0; ++i) {
		vec2 uv = start_uv + span * t;
		if (any(lessThanEqual(uv, vec2(0.0))) || any(greaterThanEqual(uv, vec2(1.0)))) break;
		vec2 extent = vec2(textureSize(sampler2D(water_hiz, SAMPLER_NEAREST_WITH_MIPMAPS_CLAMP), mip));
		vec2 cell = floor(uv * extent);
		vec2 next = ((cell + step(vec2(0.0), safe_span)) / extent - uv) / safe_span;
		float exit_t = min(1.0, t + max(0.0, min(next.x, next.y)) + 0.02 / pixels);
		vec2 tt = vec2(t, exit_t);
		vec2 depth = projection_matrix[3][3] > 0.5 ? -mix(vec2(origin.z), vec2(end.z), tt)
				: -1.0 / mix(vec2(1.0 / origin.z), vec2(1.0 / end.z), tt);
		float z = texelFetch(sampler2D(water_hiz, SAMPLER_NEAREST_WITH_MIPMAPS_CLAMP), ivec2(cell), mip).r;
		if (max(depth.x, depth.y) >= z && mip > 0) {
			--mip;
			continue;
		}
		float error = max(0.0, min(depth.x, depth.y) - z);
		float thickness = clamp(z * 0.012, 0.04, 0.4);
		if (max(depth.x, depth.y) >= z && error < thickness) {
			vec2 edge = min(uv, 1.0 - uv);
			float confidence = smoothstep(0.0, 0.07, min(edge.x, edge.y)) * (1.0 - smoothstep(0.0, thickness, error));
			vec3 color = textureLod(sampler2D(water_radiance, SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP), uv, roughness * float(levels - 1)).rgb;
			return vec4(color, confidence);
		}
		t = exit_t;
		mip = min(mip + 1, levels - 1);
	}
	return vec4(0.0);
}
