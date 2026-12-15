layout(set = 0, binding = 11) uniform sampler2D weather_light;

struct Discharge {
	vec3 flash;
	vec4 pos_radius;
	vec3 knee, fork;
};

Discharge cloud_discharge() {
	if (p.lightning_color_intensity.a <= 0.0) return Discharge(vec3(0), vec4(0), vec3(0), vec3(0));
	return Discharge(texelFetch(weather_light, ivec2(0), 0).rgb, texelFetch(weather_light, ivec2(1,0), 0),
			texelFetch(weather_light, ivec2(2,0), 0).xyz, texelFetch(weather_light, ivec2(3,0), 0).xyz);
}

float capsule_squared(vec3 x, vec3 a, vec3 b) {
	vec3 ab = b - a;
	vec3 v = x - a;
	vec3 d = v - ab * clamp(dot(v, ab) / max(1e-6, dot(ab, ab)), 0.0, 1.0);
	return dot(d, d);
}

float discharge_distance(Discharge bolt, vec3 world) {
	vec3 foot = vec3(bolt.knee.x + 0.14, 0.0, bolt.knee.z - 0.08);
	return sqrt(min(capsule_squared(world, bolt.knee, bolt.pos_radius.xyz),
			min(capsule_squared(world, bolt.knee, foot), capsule_squared(world, bolt.knee, bolt.fork))));
}

// The Beer integration weight already accounts for local density and distance
// through the sample. Distances to the internal source are in world kilometres.
vec3 storm_scatter(vec3 source, Discharge bolt, vec3 pos, float powder, float density, float h) {
	float storm = p.rain_virga_params.y;
	if (storm > 0.0) {
		float belly = (1.0 - smoothstep(0.08, 0.74, h)) * smoothstep(0.0, 0.66, density);
		vec3 albedo = mix(vec3(0.25, 0.31, 0.43), vec3(0.038, 0.056, 0.105), belly);
		source *= mix(vec3(1.0), albedo, storm * (2.0 - storm));
	}
	if (p.lightning_color_intensity.a > 0.0) {
		float d = discharge_distance(bolt, pos + p.eye.xyz);
		float r = d / bolt.pos_radius.w;
		source += bolt.flash * mix(0.45, 1.0, powder) * exp2(-2.957525 * d) / (1.0 + r * r);
	}
	return source;
}
