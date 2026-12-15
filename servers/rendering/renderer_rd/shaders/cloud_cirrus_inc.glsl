// Stretch the octaves along the flow and curl individual filaments across it.
float cirrus(vec2 world, vec4 drift) {
	float weight = drift.z * drift.w;
	if (weight <= 0.0) {
		return 0.0;
	}
	vec2 q = (world - drift.xy * 1.5) * (1.0 / 64.0);
	// A lower, slower altocumulus layer breaks up the long ice filaments.
	vec2 cells = (world - drift.xy) * (1.0 / 32.0);
	vec2 patches = textureLod(CIRRUS_MAP, cells, 0.0).ga;
	float alto = 0.0;
	// patches.y * 0.56 + tufts * 0.44 <= 0.52 whenever patches.y <= 0.142857 (since tufts <= 1.0).
	if (patches.y > 0.1428) {
		float tufts = textureLod(CIRRUS_MAP, cells * 3.0 + patches * 0.18, 0.0).a;
		alto = smoothstep(0.52, 0.79, patches.y * 0.56 + tufts * 0.44);
	}
	vec4 flow = textureLod(CIRRUS_MAP, q, 0.0);
	float ice = 0.0;
	// smoothstep(0.12, 0.65, flow.r) is identically 0.0 for flow.r <= 0.12, skipping 5 texture taps.
	if (flow.r > 0.12) {
		q += drift.xy * vec2(0.001, -0.002) * (flow.a - 0.5);
		q.y += flow.g * 0.055 + textureLod(CIRRUS_MAP, q * 3.0, 0.0).a * 0.012;
		q = vec2(q.x + q.y * 0.45, q.y * 4.0 - q.x);
		float f = textureLod(CIRRUS_MAP, q, 0.0).a * 0.50;
		f += textureLod(CIRRUS_MAP, q * 2.0, 0.0).g * 0.28;
		f += textureLod(CIRRUS_MAP, q * 4.0, 0.0).r * 0.14;
		f += textureLod(CIRRUS_MAP, q * vec2(4.0, 12.0), 0.0).g * 0.08;
		ice = smoothstep(0.38, 0.72, f) * smoothstep(0.12, 0.65, flow.r);
	}
	return (1.25 * ice + 0.52 * alto) * weight;
}
