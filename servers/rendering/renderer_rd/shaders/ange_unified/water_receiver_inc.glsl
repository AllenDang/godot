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
	// Fade the scallop with the wet band so it cannot revive the dry
	// padding. Both sides of a bilinear footprint approach the same dry BRDF.
	float band = heights.y - heights.x;
	float coverage = smoothstep(0.0, 0.18, band);
	float swell = water_capillary_noise(p.xz * 1.4);
	float scallop = (mix(swell, grain, 0.32) - 0.5) * 0.28;
	float top = heights.y + coverage * (mix(scallop, (grain - 0.5) * 0.09, wall) + 0.13 * trails);
	float wet = coverage * smoothstep(heights.x - 0.15, heights.x - 0.06, p.y)
			* (1.0 - smoothstep(top - mix(0.28, 0.19, wall), top, p.y));
	float luma = dot(base, vec3(0.2126, 0.7152, 0.0722));
	vec3 saturated = max(vec3(0.0), base + (base - luma) * 0.16);
	base = mix(base, saturated * (0.56 - 0.09 * trails), wet);
	float film = smoothstep(0.24, 0.52, band);
	rough = mix(rough, mix(mix(0.14, 0.12, film), 0.06, max(grain, trails)), wet);
}

vec3 water_receiver_sun(vec3 world, float surface, vec3 sun) {
	float depth = surface - world.y;
	if (surface <= -1e4 || depth <= 0.08 || sun.y <= 0.0) return vec3(1.0);
	vec4 cp = ange_unified.water_caustic_params;
	vec3 ray = refract(-sun, vec3(0.,1.,0.), 1.0 / 1.333);
	vec2 entry = world.xz - ray.xz * (depth / max(-ray.y, 0.25));
	// The solver uses toroidal world slots. Its 64 m window tracks the eye
	// up to 2 m closer than the wet grid. Fade inside their common footprint.
	if ((uint(ange_unified.water_tier_flags.y) & 4u) != 0u) {
		vec2 local = abs(entry - ange_unified.water_height_grid_bounds.xy - 32.0);
		float weight = 1.0 - smoothstep(27.0, 29.0, max(local.x, local.y));
		if (weight > 0.0) {
			// Interpolate before differentiating so the wake moves continuously
			// over the receiver instead of stepping at the 25 cm solver pitch.
			vec2 q = entry / 64.0;
			const vec2 h = vec2(1.0 / 256.0, 0.0);
			vec2 slope = vec2(
					textureLod(sampler2D(water_wave_field, SAMPLER_LINEAR_REPEAT), q+h, 0.0).r -
					textureLod(sampler2D(water_wave_field, SAMPLER_LINEAR_REPEAT), q-h, 0.0).r,
					textureLod(sampler2D(water_wave_field, SAMPLER_LINEAR_REPEAT), q+h.yx, 0.0).r -
					textureLod(sampler2D(water_wave_field, SAMPLER_LINEAR_REPEAT), q-h.yx, 0.0).r) * 2.0;
			entry += slope * (0.25 * min(depth, 2.2) * weight);
		}
	}
	vec2 uv = entry * cp.x;
	float focus = smoothstep(0.08, 0.38, depth);
	float lod = 0.5 * (1.0 - focus) + smoothstep(1.8, 2.4, depth)
			* clamp(log2(max(depth, 0.5) / 0.9), 0.0, 3.0);
	vec3 caustic = vec3(textureLod(sampler2D(water_caustics_map, SAMPLER_LINEAR_WITH_MIPMAPS_REPEAT), uv, lod).r);
	if (cp.y > 0.0) {
		vec2 delta = sun.xz / max(length(sun.xz), 0.01) * (cp.y * clamp(depth, 0.15, 2.2)) / vec2(textureSize(sampler2D(water_caustics_map, SAMPLER_LINEAR_WITH_MIPMAPS_REPEAT), 0));
		caustic.r = textureLod(sampler2D(water_caustics_map, SAMPLER_LINEAR_WITH_MIPMAPS_REPEAT), uv + delta, lod).r;
		caustic.b = textureLod(sampler2D(water_caustics_map, SAMPLER_LINEAR_WITH_MIPMAPS_REPEAT), uv - delta, lod).r;
	}
	float gain = min(cp.z * cp.w, mix(0.28, 0.36, focus));
	return 1.0 + caustic * (gain * focus * exp(-0.22 * depth));
}
