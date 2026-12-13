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

float water_capillary_noise(vec2 p) {
	vec2 cell = floor(p);
	vec2 f = fract(p);
	f = f * f * (3.0 - 2.0 * f);
	uvec2 id = uvec2(ivec2(cell));
	uvec4 h = (id.x + uvec4(0, 1, 0, 1)) * 0x9e3779b9u + (id.y + uvec4(0, 0, 1, 1)) * 0x85ebca6bu;
	h = (h ^ (h >> 16)) * 0x7feb352du;
	vec4 v = vec4(h >> 16) * (1.0 / 65536.0);
	return mix(mix(v.x, v.y, f.x), mix(v.z, v.w, f.x), f.y);
}

void water_wet_material(vec3 p, vec3 normal, vec2 heights, inout vec3 base, inout float rough) {
	float grain = water_capillary_noise(p.xz * 6.5);
	float wall = 1.0 - smoothstep(0.15, 0.72, abs(normal.y));
	// Long, vertically correlated rivulets with centimetre-wide fingers.
	float trails = wall * smoothstep(0.55, 0.86, water_capillary_noise(p.xz * 32.0 + p.y * vec2(1.1, -0.7)));
	float top = heights.y + (grain - 0.5) * 0.09 + 0.13 * trails;
	float wet = smoothstep(heights.x - 0.15, heights.x - 0.06, p.y)
			* (1.0 - smoothstep(heights.x + 0.025, top, p.y));
	float luma = dot(base, vec3(0.2126, 0.7152, 0.0722));
	vec3 saturated = max(vec3(0.0), base + (base - luma) * 0.16);
	base = mix(base, saturated * (0.56 - 0.09 * trails), wet);
	rough = mix(rough, mix(0.14, 0.06, max(grain, trails)), wet);
}

vec3 water_receiver_sun(vec3 world, float surface, vec3 sun) {
	float depth = surface - world.y;
	if (surface <= -1e4 || depth <= 0.08 || sun.y <= 0.0) return vec3(1.0);
	vec4 cp = ange_unified.water_caustic_params;
	vec3 ray = refract(-sun, vec3(0.,1.,0.), 1.0 / 1.333);
	vec2 uv = (world.xz - ray.xz * (depth / max(-ray.y, 0.25))) * cp.x;
	vec3 caustic = vec3(textureLod(sampler2D(water_caustics_map, SAMPLER_LINEAR_REPEAT), uv, 0.0).r);
	if (cp.y > 0.0) {
		vec2 delta = sun.xz / max(length(sun.xz), 0.01) * cp.y / vec2(textureSize(sampler2D(water_caustics_map, SAMPLER_LINEAR_REPEAT), 0));
		caustic.r = textureLod(sampler2D(water_caustics_map, SAMPLER_LINEAR_REPEAT), uv + delta, 0.0).r;
		caustic.b = textureLod(sampler2D(water_caustics_map, SAMPLER_LINEAR_REPEAT), uv - delta, 0.0).r;
	}
	float focus = smoothstep(0.08, 0.38, depth);
	float gain = min(cp.z * cp.w, mix(0.28, 0.36, focus));
	return 1.0 + caustic * (gain * focus * exp(-0.16 * depth));
}
