layout(set = 0, binding = 11) uniform sampler2D weather_light;

struct Discharge {
	vec3 flash;
	vec3 knee;
	vec4 ab0_inv; // xyz = pos_radius.xyz - knee, w = 1 / max(1e-6, dot(ab0, ab0))
	vec4 ab1_inv; // xyz = foot - knee, w = 1 / max(1e-6, dot(ab1, ab1))
	vec4 ab2_inv; // xyz = fork - knee, w = 1 / max(1e-6, dot(ab2, ab2))
	float inv_r2;
};

Discharge cloud_discharge() {
	if (p.lightning_color_intensity.a <= 0.0) {
		return Discharge(vec3(0), vec3(0), vec4(0), vec4(0), vec4(0), 1.0);
	}
	vec3 flash = texelFetch(weather_light, ivec2(0), 0).rgb;
	vec4 pos_radius = texelFetch(weather_light, ivec2(1, 0), 0);
	vec3 knee = texelFetch(weather_light, ivec2(2, 0), 0).xyz;
	vec3 fork = texelFetch(weather_light, ivec2(3, 0), 0).xyz;
	vec3 ab0 = pos_radius.xyz - knee;
	vec3 ab1 = vec3(0.14, -knee.y, -0.08);
	vec3 ab2 = fork - knee;
	float inv_r = 1.0 / max(pos_radius.w, 1e-6);
	return Discharge(
			flash,
			knee,
			vec4(ab0, 1.0 / max(1e-6, dot(ab0, ab0))),
			vec4(ab1, 1.0 / max(1e-6, dot(ab1, ab1))),
			vec4(ab2, 1.0 / max(1e-6, dot(ab2, ab2))),
			inv_r * inv_r);
}

float capsule_squared_pre(vec3 v, vec4 ab_inv) {
	vec3 d = v - ab_inv.xyz * clamp(dot(v, ab_inv.xyz) * ab_inv.w, 0.0, 1.0);
	return dot(d, d);
}

float discharge_distance_sq(Discharge bolt, vec3 world) {
	vec3 v = world - bolt.knee;
	return min(capsule_squared_pre(v, bolt.ab0_inv),
			min(capsule_squared_pre(v, bolt.ab1_inv), capsule_squared_pre(v, bolt.ab2_inv)));
}

float discharge_distance(Discharge bolt, vec3 world) {
	return sqrt(discharge_distance_sq(bolt, world));
}

// The Beer integration weight already accounts for local density and distance
// through the sample. Distances to the internal source are in world kilometers.
vec3 storm_scatter(vec3 source, Discharge bolt, vec3 pos, float powder, float density, float h) {
	float storm = p.rain_virga_params.y;
	if (storm > 0.0) {
		float belly = (1.0 - smoothstep(0.08, 0.74, h)) * smoothstep(0.0, 0.66, density);
		vec3 albedo = mix(vec3(0.25, 0.31, 0.43), vec3(0.038, 0.056, 0.105), belly);
		source *= mix(vec3(1.0), albedo, storm * (2.0 - storm));
	}
	if (p.lightning_color_intensity.a > 0.0) {
		float d2 = discharge_distance_sq(bolt, pos + p.eye.xyz);
		float d = sqrt(d2);
		source += bolt.flash * mix(0.45, 1.0, powder) * exp2(-2.957525 * d) / (1.0 + d2 * bolt.inv_r2);
	}
	return source;
}
