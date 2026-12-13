// SHAFT_SIZE and SHAFT_TEXEL select the native texture binding for this receiver.
float near_shaft_visibility(const vec2 uv, const float linear_depth) {
	ivec2 size = SHAFT_SIZE;
	vec2 coord = uv * vec2(size) - 0.5;
	ivec2 base = ivec2(floor(coord));
	vec2 frac = fract(coord);
	float value = 0.0, weights = 0.0;
	for (int y = 0; y < 2; ++y) {
		for (int x = 0; x < 2; ++x) {
			vec2 sample_value = SHAFT_TEXEL(clamp(base + ivec2(x, y), ivec2(0), size - 1)).rg;
			float bilinear = (x == 0 ? 1.0 - frac.x : frac.x) * (y == 0 ? 1.0 - frac.y : frac.y);
			float dz = abs(sample_value.y - linear_depth) / max(0.5, 0.02 * linear_depth);
			float weight = bilinear / (1.0 + dz * dz);
			value += weight * sample_value.x;
			weights += weight;
		}
	}
	return value / max(weights, 1e-20);
}
