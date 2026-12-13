// Grid texels store surface elevation and top of wet band. Filter valid
// pairs together; the dry half-float sentinel must never enter a weighted sum.
vec2 water_receiver_heights(vec2 xz) {
	vec4 bounds = ange_unified.water_height_grid_bounds;
	vec2 uv = (xz - bounds.xy) * bounds.z;
	if (bounds.w > 0.5 && all(greaterThanEqual(uv, vec2(0.0))) && all(lessThan(uv, vec2(1.0)))) {
		vec2 f = fract(uv * vec2(textureSize(sampler2D(water_height_grid, SAMPLER_LINEAR_CLAMP), 0)) - 0.5);
		vec4 y = textureGather(sampler2D(water_height_grid, SAMPLER_LINEAR_CLAMP), uv, 0);
		vec4 top = textureGather(sampler2D(water_height_grid, SAMPLER_LINEAR_CLAMP), uv, 1);
		vec4 weights = vec4(1.0 - f.x, f.x, f.x, 1.0 - f.x) * vec4(f.y, f.y, 1.0 - f.y, 1.0 - f.y);
		weights *= vec4(greaterThan(y, vec4(-1e4)));
		float total = dot(weights, vec4(1.0));
		if (total > 0.0) return vec2(dot(weights, y), dot(weights, top)) / total;
	} else if (ange_unified.water_extinction.w != 0.0) {
		return vec2(ange_unified.water_scatter.w);
	}
	return vec2(-65504.0);
}

vec3 water_receiver_sun(vec3 world, float surface, vec3 sun) {
	float depth = surface - world.y;
	if (surface <= -1e4 || depth <= 0.0 || sun.y <= 0.0) return vec3(1.0);
	vec4 cp = ange_unified.water_caustic_params;
	vec3 ray = refract(-sun, vec3(0.,1.,0.), 1.0 / 1.333);
	vec2 uv = (world.xz - ray.xz * (depth / max(-ray.y, 0.25))) * cp.x;
	vec3 caustic = vec3(textureLod(sampler2D(water_caustics_map, SAMPLER_LINEAR_REPEAT), uv, 0.0).r);
	if (cp.y > 0.0) {
		vec2 delta = sun.xz / max(length(sun.xz), 0.01) * cp.y / vec2(textureSize(sampler2D(water_caustics_map, SAMPLER_LINEAR_REPEAT), 0));
		caustic.r = textureLod(sampler2D(water_caustics_map, SAMPLER_LINEAR_REPEAT), uv + delta, 0.0).r;
		caustic.b = textureLod(sampler2D(water_caustics_map, SAMPLER_LINEAR_REPEAT), uv - delta, 0.0).r;
	}
	return 1.0 + caustic * (cp.z * cp.w * smoothstep(0.0, 0.12, depth) * exp(-0.16 * depth));
}
