// Signed distances at the four physical near-plane corners, in viewport order.
float camera_water_distance(vec4 corners, vec2 uv) {
  return mix(mix(corners.x,corners.y,uv.x),mix(corners.z,corners.w,uv.x),uv.y);
}
float camera_water_coverage(float distance_m) {
  float width=max(fwidth(distance_m),.0001);
  return 1.-smoothstep(-width*.5,width*.5,distance_m);
}
vec3 camera_water_transport(vec3 color, vec3 extinction, vec3 source, float path) {
  vec3 transmission=exp(-max(extinction,vec3(0))*max(path,0.));
  return mix(source,color,transmission);
}

// Stratified volumetric sun shafts in the illuminated part of the water column.
// Follow the refracted solar ray back to its wave-modulated entry point on the surface
// with forward scattering phase and near-lens attenuation so shafts stay delicate and continuous.
vec3 water_sun_shafts(vec3 start, vec3 ray, float d, float path, vec3 sun, vec3 color,
		vec3 extinction, float time, vec2 controls) {
	if (d >= 0.0 || controls.x <= 0.0 || sun.y <= 0.0 || path <= 0.0) return vec3(0.0);
	vec3 incident = refract(-sun, vec3(0.0, 1.0, 0.0), 1.0 / 1.333);
	float phase = controls.y > 0.5 ? 0.0 : time;
	float cos_theta = clamp(dot(ray, -incident), -1.0, 1.0);
	// Soft Henyey-Greenstein forward scattering lobe toward the refracted sun direction.
	float g = 0.55;
	float hg = (1.0 - g * g) / pow(max(1.0 + g * g - 2.0 * g * cos_theta, 0.08), 1.5);
	float scatter_phase = mix(0.25, 1.0, clamp(hg * 0.35, 0.0, 1.0));
	float max_path = min(18.0, path);
	float step_length = max_path * 0.125;
	vec3 sum = vec3(0.0);
	for (int i = 0; i < 8; ++i) {
		float t = (float(i) + 0.5) * step_length;
		float near_fade = smoothstep(0.9, 3.8, t);
		float sun_path = max(0.0, -(d + t * ray.y)) / max(-incident.y, 0.15);
		vec2 entry = start.xz + ray.xz * t - incident.xz * sun_path;
		float w1 = sin(dot(entry, vec2(1.45, 0.72)) + phase * 0.45);
		float w2 = sin(dot(entry, vec2(-0.63, 1.82)) - phase * 0.33);
		float w3 = sin(dot(entry, vec2(2.75, -2.15)) + phase * 0.62) * 0.45;
		float beam = smoothstep(0.35, 2.05, w1 + w2 + w3);
		sum += (near_fade * beam) * exp(-extinction * (t + sun_path));
	}
	vec3 water_tint = vec3(0.55, 0.88, 0.96);
	return (color * water_tint) * sum * step_length * (0.011 * sun.y * scatter_phase * controls.x);
}
