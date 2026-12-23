// RGB is integrated droplet scatter, alpha is the deficit in Alexander's band.
vec4 solar_bows(vec3 ray, vec3 sun, float moisture) {
	float strength = moisture * smoothstep(0.02, 0.18, sun.y);
	float mu = -dot(ray, sun);
	if (strength <= 0.0 || mu <= 0.55919 || mu >= 0.78801) {
		return vec4(0, 0, 0, 1);
	}
	float theta = degrees(acos(mu));
	float u = (0.5 + (theta - 38.0) * (255.0 / 18.0)) / 256.0;
	vec4 bow = textureLod(BOW_SPECTRUM, vec2(u, 0.5), 0.0);
	strength *= smoothstep(0.0, 0.85, min(theta - 38.0, 56.0 - theta));
	return vec4(strength * bow.rgb, 1.0 - strength * bow.a);
}
