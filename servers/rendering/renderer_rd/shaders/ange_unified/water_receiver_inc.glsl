#ifndef ANGE_WATER_RECEIVER_WET_ONLY
// Fast single-gather water surface elevation for caustic receivers (channel 0 only).
float water_receiver_surface_y_above(vec3 wp) {
	vec4 bounds = ange_unified.water_height_grid_bounds;
	vec2 uv = (wp.xz - bounds.xy) * bounds.z;
	if (bounds.w > 0.5 && all(greaterThanEqual(uv, vec2(0.0))) && all(lessThan(uv, vec2(1.0)))) {
		vec4 y = textureGather(sampler2D(water_height_grid, SAMPLER_LINEAR_CLAMP), uv, 0);
		// Any convex combination of y is <= max(y), so dry/above-water receivers early-out before weighting.
		float ymax = max(max(y.x, y.y), max(y.z, y.w));
		if (ymax <= -1e4 || ymax <= wp.y + 0.08) {
			return -65504.0;
		}
		float ymin = min(min(y.x, y.y), min(y.z, y.w));
		// Flat open water surface (99% of ocean/lake/lagoon seabed): all 4 valid corners share one elevation.
		if (ymin > -1e4 && ymax - ymin <= 1e-4) {
			return y.x;
		}
		hvec2 f = hvec2(fract(uv * vec2(bounds.w, ange_unified.gi_cascade_scroll_offset[2].y) - 0.5));
		hvec4 weights = hvec4(half(1.0) - f.x, f.x, f.x, half(1.0) - f.x) * hvec4(f.y, f.y, half(1.0) - f.y, half(1.0) - f.y);
		weights *= hvec4(greaterThan(y, vec4(-1e4)));
		half total = dot(weights, hvec4(1.0));
		if (total > half(0.0)) {
			return dot(vec4(weights), y) / float(total);
		}
	} else if (ange_unified.water_extinction.w != 0.0) {
		return ange_unified.water_scatter.w;
	}
	return -65504.0;
}

float water_receiver_surface_y(vec2 xz) {
	vec4 bounds = ange_unified.water_height_grid_bounds;
	vec2 uv = (xz - bounds.xy) * bounds.z;
	if (bounds.w > 0.5 && all(greaterThanEqual(uv, vec2(0.0))) && all(lessThan(uv, vec2(1.0)))) {
		vec4 y = textureGather(sampler2D(water_height_grid, SAMPLER_LINEAR_CLAMP), uv, 0);
		float ymax = max(max(y.x, y.y), max(y.z, y.w));
		if (ymax <= -1e4) {
			return -65504.0;
		}
		float ymin = min(min(y.x, y.y), min(y.z, y.w));
		if (ymin > -1e4 && ymax - ymin <= 1e-4) {
			return y.x;
		}
		hvec2 f = hvec2(fract(uv * vec2(bounds.w, ange_unified.gi_cascade_scroll_offset[2].y) - 0.5));
		hvec4 weights = hvec4(half(1.0) - f.x, f.x, f.x, half(1.0) - f.x) * hvec4(f.y, f.y, half(1.0) - f.y, half(1.0) - f.y);
		weights *= hvec4(greaterThan(y, vec4(-1e4)));
		half total = dot(weights, hvec4(1.0));
		if (total > half(0.0)) {
			return dot(vec4(weights), y) / float(total);
		}
	} else if (ange_unified.water_extinction.w != 0.0) {
		return ange_unified.water_scatter.w;
	}
	return -65504.0;
}
#endif // !ANGE_WATER_RECEIVER_WET_ONLY

// Grid texels store surface elevation and top of wet band. Filter valid
// pairs together; the dry half-float sentinel must never enter a weighted sum.
// Early-out whenever wp.y lies strictly outside the conservative [min(y)-0.15, max(top)+0.28] wet band.
vec2 water_receiver_heights_at(vec3 wp) {
	vec4 bounds = ange_unified.water_height_grid_bounds;
	vec2 uv = (wp.xz - bounds.xy) * bounds.z;
	if (bounds.w > 0.5 && all(greaterThanEqual(uv, vec2(0.0))) && all(lessThan(uv, vec2(1.0)))) {
		vec4 y = textureGather(sampler2D(water_height_grid, SAMPLER_LINEAR_CLAMP), uv, 0);
		if (all(lessThanEqual(y, vec4(-1e4)))) {
			return vec2(-65504.0);
		}
		// Deeply submerged receiver (wp.y <= min_valid(y) - 0.15): wet band cannot trigger -> skip gather(1) & weighting.
		if (all(greaterThan(y, vec4(wp.y + 0.15)))) {
			return vec2(-65504.0);
		}
		vec4 top = textureGather(sampler2D(water_height_grid, SAMPLER_LINEAR_CLAMP), uv, 1);
		// Strictly above max(top) + 0.28 or zero wet band everywhere in 2x2 footprint -> skip weighting.
		if (all(lessThanEqual(top, vec4(wp.y - 0.28))) || all(lessThanEqual(top, y))) {
			return vec2(-65504.0);
		}
		hvec2 f = hvec2(fract(uv * vec2(bounds.w, ange_unified.gi_cascade_scroll_offset[2].y) - 0.5));
		hvec4 weights = hvec4(half(1.0) - f.x, f.x, f.x, half(1.0) - f.x) * hvec4(f.y, f.y, half(1.0) - f.y, half(1.0) - f.y);
		weights *= hvec4(greaterThan(y, vec4(-1e4)));
		half total = dot(weights, hvec4(1.0));
		if (total > half(0.0)) {
			return vec2(dot(vec4(weights), y), dot(vec4(weights), top)) / float(total);
		}
	} else if (ange_unified.water_extinction.w != 0.0) {
		return vec2(ange_unified.water_scatter.w);
	}
	return vec2(-65504.0);
}

#ifndef ANGE_WATER_RECEIVER_WET_ONLY
vec2 water_receiver_heights(vec2 xz) {
	vec4 bounds = ange_unified.water_height_grid_bounds;
	vec2 uv = (xz - bounds.xy) * bounds.z;
	if (bounds.w > 0.5 && all(greaterThanEqual(uv, vec2(0.0))) && all(lessThan(uv, vec2(1.0)))) {
		vec4 y = textureGather(sampler2D(water_height_grid, SAMPLER_LINEAR_CLAMP), uv, 0);
		if (all(lessThanEqual(y, vec4(-1e4)))) {
			return vec2(-65504.0);
		}
		vec4 top = textureGather(sampler2D(water_height_grid, SAMPLER_LINEAR_CLAMP), uv, 1);
		hvec2 f = hvec2(fract(uv * vec2(bounds.w, ange_unified.gi_cascade_scroll_offset[2].y) - 0.5));
		hvec4 weights = hvec4(half(1.0) - f.x, f.x, f.x, half(1.0) - f.x) * hvec4(f.y, f.y, half(1.0) - f.y, half(1.0) - f.y);
		weights *= hvec4(greaterThan(y, vec4(-1e4)));
		half total = dot(weights, hvec4(1.0));
		if (total > half(0.0)) {
			return vec2(dot(vec4(weights), y), dot(vec4(weights), top)) / float(total);
		}
	} else if (ange_unified.water_extinction.w != 0.0) {
		return vec2(ange_unified.water_scatter.w);
	}
	return vec2(-65504.0);
}
#endif // !ANGE_WATER_RECEIVER_WET_ONLY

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

void water_wet_material(vec3 p, float abs_world_ny, vec2 heights, inout vec3 base, inout float rough) {
	float grain = water_capillary_noise(p.xz * 6.5);
	float wall = 1.0 - smoothstep(0.15, 0.72, abs_world_ny);
	// Long, vertically correlated rivulets with centimetre-wide fingers.
	float trails = 0.0;
	if (wall > 0.0) {
		trails = wall * smoothstep(0.55, 0.86, water_capillary_noise(p.xz * 32.0 + p.y * vec2(1.1, -0.7)));
	}
	// Fade the scallop with the wet band so it cannot revive the dry
	// padding. Both sides of a bilinear footprint approach the same dry BRDF.
	float band = heights.y - heights.x;
	float coverage = smoothstep(0.0, 0.18, band);
	float swell = water_capillary_noise(p.xz * 1.4);
	float scallop = (mix(swell, grain, 0.32) - 0.5) * 0.28;
	float top = heights.y + coverage * (mix(scallop, (grain - 0.5) * 0.09, wall) + 0.13 * trails);
	float wet = coverage * smoothstep(heights.x - 0.15, heights.x - 0.06, p.y) * (1.0 - smoothstep(top - mix(0.28, 0.19, wall), top, p.y));
	float luma = dot(base, vec3(0.2126, 0.7152, 0.0722));
	vec3 saturated = max(vec3(0.0), base + (base - luma) * 0.16);
	base = mix(base, saturated * (0.64 - 0.09 * trails), wet);
	float film = smoothstep(0.24, 0.52, band);
	rough = mix(rough, mix(mix(0.14, 0.12, film), 0.06, max(grain, trails)), wet);
}

#ifndef ANGE_WATER_RECEIVER_WET_ONLY
vec3 water_receiver_sun(vec3 world, float surface, vec3 sun) {
	float depth = surface - world.y;
	if (surface <= -1e4 || depth <= 0.08 || sun.y <= 0.0) {
		return vec3(1.0);
	}
	vec4 cp = ange_unified.water_caustic_params;
	// Closed-form Snell refraction through horizontal water surface N=(0,1,0) avoids full vec3 refract() register load.
	const float eta = 1.0 / 1.333;
	float cos_t = max(sqrt(max(1.0 - eta * eta * max(0.0, 1.0 - sun.y * sun.y), 0.0625)), 0.25);
	vec2 entry = world.xz + sun.xz * (eta * depth / cos_t);
	// The solver uses toroidal world slots. Its 64 m window tracks the eye
	// up to 2 m closer than the wet grid. Fade inside their common footprint.
	if (ange_water_wave_field_enabled() && (uint(ange_unified.water_tier_flags.y) & 4u) != 0u) {
		vec2 local = abs(entry - ange_unified.water_height_grid_bounds.xy - 32.0);
		half weight = half(1.0 - smoothstep(27.0, 29.0, max(local.x, local.y)));
		if (weight > half(0.0)) {
			// Interpolate before differentiating so the wake moves continuously
			// over the receiver instead of stepping at the 25 cm solver pitch.
			vec2 q = entry / 64.0;
			const vec2 h = vec2(1.0 / 256.0, 0.0);
			hvec2 slope = hvec2(
								  textureLod(sampler2D(water_wave_field, SAMPLER_LINEAR_REPEAT), q + h, 0.0).r -
										  textureLod(sampler2D(water_wave_field, SAMPLER_LINEAR_REPEAT), q - h, 0.0).r,
								  textureLod(sampler2D(water_wave_field, SAMPLER_LINEAR_REPEAT), q + h.yx, 0.0).r -
										  textureLod(sampler2D(water_wave_field, SAMPLER_LINEAR_REPEAT), q - h.yx, 0.0).r) *
					half(2.0);
			entry += vec2(slope) * (0.25 * min(depth, 2.2) * float(weight));
		}
	}
	vec2 uv = entry * cp.x;
	half focus = half(smoothstep(0.08, 0.38, depth));
	float lod = 0.5 * (1.0 - float(focus));
	if (depth > 1.8) {
		lod += smoothstep(1.8, 2.4, depth) * clamp(log2(depth * (1.0 / 0.9)), 0.0, 3.0);
	}
	hvec3 caustic = hvec3(half(textureLod(sampler2D(water_caustics_map, SAMPLER_LINEAR_WITH_MIPMAPS_REPEAT), uv, lod).r));
	if (ange_water_caustic_chroma_enabled() && cp.y > 0.0) {
		vec2 delta = (sun.xz * inversesqrt(max(dot(sun.xz, sun.xz), 1e-4))) * (cp.y * clamp(depth, 0.15, 2.2)) / ange_unified.gi_cascade_scroll_offset[2].z;
		caustic.r = half(textureLod(sampler2D(water_caustics_map, SAMPLER_LINEAR_WITH_MIPMAPS_REPEAT), uv + delta, lod).r);
		caustic.b = half(textureLod(sampler2D(water_caustics_map, SAMPLER_LINEAR_WITH_MIPMAPS_REPEAT), uv - delta, lod).r);
	}
	half gain = min(half(cp.z * cp.w), mix(half(0.28), half(0.36), focus));
	return vec3(hvec3(1.0) + caustic * (gain * focus * half(exp2(-0.317393 * depth))));
}
#endif // !ANGE_WATER_RECEIVER_WET_ONLY
