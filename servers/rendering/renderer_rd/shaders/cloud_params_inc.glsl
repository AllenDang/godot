struct ShadowTaps {
	vec4 shadow_tap_hi[6];
	vec4 shadow_tap_lo[3];
};

layout(std140, set = 0, binding = 7) uniform Params {
	vec4 eye; // world km, planet radius
	vec4 shell; // base, depth, coverage, opacity
	vec4 wind; // advection, shear
	vec4 sun;
	vec4 moon;
	vec4 gain; // SkyView radiance scale, atmosphere height
	vec4 extinction; // RGB per km, SkyView altitude
	vec4 history; // camera + wind delta, current sample weight
	vec4 zenith;
	vec4 horizon;
	vec4 azimuth;
	ivec4 sweep;
	vec4 ground; // ground albedo, authored type offset + 1 (0 = generated)
	vec4 shadow_t, shadow_b; // light plane axes and snapped center, km
	vec4 lightning_pos_radius;
	vec4 lightning_color_intensity;
	vec4 rain_virga_params; // precipitation, storm, seconds, rainbow moisture times intensity
	ShadowTaps shadow_taps[2]; // sun and moon, selected by incident flux
	vec4 shadow_meta; // half inverse radius, inverse depth, eye.xz - wind.xy
}
p;
