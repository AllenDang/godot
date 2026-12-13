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

#ifndef MODE_WATER_SUBPASS
// All channels share one validated full-resolution bilinear footprint. On
// disocclusion retain the unshifted radiance, never a scalar transmission.
vec3 water_scene_rgb(vec2 uv) {
	return textureLod(sampler2D(water_scene_color_full, SAMPLER_LINEAR_CLAMP), uv, 0.0).rgb;
}

vec3 water_refracted(vec2 screen_uv, vec3 surface, vec3 geo_n, vec3 n, vec3 view, vec4 hit) {
	if (hit.w == 0.0) return water_scene_rgb(screen_uv);
	float distance_m = length(hit.xyz - surface);
	float blend = smoothstep(0.015, 0.18, distance_m);
	if (ange_unified.water_budget.y >= 3.0) blend *= 1.0 - smoothstep(18.0, 32.0, length(surface));
	if (blend <= 0.0) return water_scene_rgb(screen_uv);

	// Anchor the bend at the opaque hit. Only the wave perturbation gets
	// the longer lever arm, even when a refracted ray is parallel to the screen.
	vec3 base_ray = refract(-view, geo_n, 1.0 / 1.333);
	vec3 wave_ray = refract(-view, n, 1.0 / 1.333);
	if (dot(base_ray, base_ray) < 0.5 || dot(wave_ray, wave_ray) < 0.5) return water_scene_rgb(screen_uv);
	vec3 disp = (base_ray + view) * min(distance_m, 0.24)
			+ (wave_ray - base_ray) * min(distance_m, 1.35);
	if (hit.z + disp.z >= -1e-4) return water_scene_rgb(screen_uv);
	vec2 raw_uv = water_project(hit.xyz + disp);
	vec2 delta = raw_uv - screen_uv;
	delta /= 1.0 + length(delta) / 0.045;
	vec2 uv = screen_uv + delta;
	ivec2 size = textureSize(sampler2D(water_scene_color_full, SAMPLER_LINEAR_CLAMP), 0);
	ivec2 base = ivec2(floor(uv * vec2(size) - 0.5));
	if (any(lessThan(base, ivec2(0))) || any(greaterThanEqual(base + 1, size))) return water_scene_rgb(screen_uv);
	vec2 pixel = 1.0 / vec2(size);
	// Gather order is (01,11,10,00). Project the plane once into clip
	// space and evaluate its signed distance for all four opaque taps.
	vec4 z = textureGather(sampler2D(water_opaque_depth, SAMPLER_NEAREST_CLAMP), uv, 0);
	if (any(lessThanEqual(z, vec4(0.0)))) return water_scene_rgb(screen_uv);
	vec4 plane = transpose(inv_projection_matrix) * vec4(-geo_n, dot(surface, geo_n));
	vec2 corner = (vec2(base) + 0.5) * pixel * 2.0 - 1.0;
	vec2 plane_step = 2.0 * pixel * plane.xy;
	vec4 heights = dot(corner, plane.xy) + plane.w + plane.z * z + vec4(plane_step.y, plane_step.x + plane_step.y, plane_step.x, 0.0);
	heights /= z * inv_projection_matrix[2].w + inv_projection_matrix[3].w;
	float below = min(min(heights.x, heights.y), min(heights.z, heights.w));
	blend *= smoothstep(0.002, 0.045, below);
	// A submerged hull can pass the plane test. Require both a large
	// absolute jump and a shallow relative depth to reject its footprint.
	float hit_depth = dot(surface - hit.xyz, geo_n);
	float jump = hit_depth - below;
	float shallow = 1.0 - smoothstep(0.30, 0.55, below / max(hit_depth, 0.05));
	blend *= 1.0 - smoothstep(0.28, 0.70, jump) * shallow;
	vec2 edge = min(uv, 1.0 - uv) * vec2(size);
	blend *= smoothstep(1.0, 3.0, min(edge.x, edge.y));
	if (blend <= 0.0) return water_scene_rgb(screen_uv);
	vec2 lo = (vec2(base) + 0.5) * pixel;
	vec2 hi = lo + pixel;
	// Broaden the bilinear kernel slightly with optical path length.
	uv = mix(uv, (lo + hi) * 0.5, 0.24 * smoothstep(0.6, 6.0, distance_m));
	vec3 color = water_scene_rgb(uv);
	if ((uint(ange_unified.water_tier_flags.y) & 1u) != 0u) {
		vec2 offset = uv - screen_uv;
		vec2 prism = offset / max(length(offset), 0.0022) * (0.0022 * clamp(distance_m * 0.45, 0.0, 1.0));
		color.r = textureLod(sampler2D(water_scene_color_full, SAMPLER_LINEAR_CLAMP), clamp(uv + prism, lo, hi), 0.0).r;
		color.b = textureLod(sampler2D(water_scene_color_full, SAMPLER_LINEAR_CLAMP), clamp(uv - prism, lo, hi), 0.0).b;
	}
	if (blend < 1.0) color = mix(water_scene_rgb(screen_uv), color, blend);
	return color;
}
#endif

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

vec3 water_escape(vec3 ray, mat3 to_world, vec3 world_n) {
	vec3 direction = to_world * ray;
	if (world_n.y > 0.5 && direction.y < 0.035) {
		direction.y = 0.035;
		return transpose(to_world) * normalize(direction);
	}
	return ray;
}
