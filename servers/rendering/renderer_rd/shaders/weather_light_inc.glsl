// Inputs are linear radiance. The angular intervals use degrees around the antisolar point.
vec3 bow_spectrum(float x) {
	const vec3 stops[7] = vec3[7](vec3(0.48,0.08,0.95), vec3(0.10,0.24,1.0),
			vec3(0.04,0.86,1.0), vec3(0.12,1.0,0.16), vec3(1.0,0.91,0.06),
			vec3(1.0,0.36,0.04), vec3(1.0,0.06,0.025));
	float t = clamp(x, 0.0, 1.0) * 6.0;
	int i = min(int(t), 5);
	return mix(stops[i], stops[i + 1], smoothstep(0.0, 1.0, t - float(i))) *
			smoothstep(0.0, 0.12, min(x, 1.0 - x));
}

// Premultiplied spectral scatter plus transmission through Alexander's band.
vec4 solar_bows(vec3 ray, vec3 sun, float moisture) {
	float strength = moisture * smoothstep(0.02, 0.18, sun.y);
	float mu = clamp(-dot(ray, sun), -1.0, 1.0);
	if (strength <= 0.0 || mu < 0.598 || mu > 0.761) return vec4(0,0,0,1);
	float theta = degrees(acos(mu));
	float band = smoothstep(42.5,43.0,theta) * (1.0 - smoothstep(49.5,50.0,theta));
	vec3 spectrum = bow_spectrum((theta - 40.6) / 1.9) + 0.32 * bow_spectrum((53.2 - theta) / 3.2);
	return vec4(0.48 * strength * spectrum, 1.0 - 0.12 * band * strength);
}
