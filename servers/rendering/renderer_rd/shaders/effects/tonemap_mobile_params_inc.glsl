layout(push_constant, std430) uniform Params {
	vec3 bcs;
	float luminance_multiplier;

	vec2 src_pixel_size;
	vec2 dest_pixel_size;

	float glow_intensity;
	float glow_map_strength;
	float exposure;
	float white;

	vec4 tonemapper_params;

	float output_max_value;
	float auto_exposure_scale;
	float pad[2];
}
params;
