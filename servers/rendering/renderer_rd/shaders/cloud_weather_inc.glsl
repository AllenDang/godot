layout(set = 0, binding = 11) uniform sampler2D weather_light;

struct Discharge {
	vec3 flash;
	vec4 pos_radius;
};

Discharge cloud_discharge() {
	if (p.lightning_color_intensity.a <= 0.0) return Discharge(vec3(0), vec4(0));
	return Discharge(texelFetch(weather_light, ivec2(0), 0).rgb, texelFetch(weather_light, ivec2(1,0), 0));
}

// The Beer integration weight already accounts for local density and distance
// through the sample. Distances to the internal source are in world kilometres.
vec3 storm_scatter(vec3 source, Discharge bolt, vec3 pos, float powder) {
	source *= 1.0 - 0.36 * p.rain_virga_params.y;
	if (p.lightning_color_intensity.a > 0.0) {
		float d = distance(pos + p.eye.xyz, bolt.pos_radius.xyz);
		float r = d / bolt.pos_radius.w;
		source += bolt.flash * mix(0.38, 1.0, powder) * exp(-0.82 * d) / (1.0 + r * r);
	}
	return source;
}
