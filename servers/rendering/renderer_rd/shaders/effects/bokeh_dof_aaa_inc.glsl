layout(push_constant, std430) uniform Params {
	float near_z, far_z, near_focus, far_focus;
	float near_transition, far_transition, legacy_radius, frame;
	uint near_enabled, far_enabled, orthogonal, physical;
	float focal_length_mm, aperture_fstop, focus_distance_m, max_coc_px;
	float blades, curvature, rotation, cats_eye;
	uint autofocus_enabled;
	float chromatic_aberration, spherical_aberration;
	uint max_rings;
	uint eff_full_packed, eff_half_packed, eff_tiles_packed, scatter_enabled;
	float sector, inv_sector, cos_half, sph_k;
} params;

ivec2 unpack_size(uint packed) {
	return ivec2(packed & 0xffffu, packed >> 16u);
}

const float TAU = 6.28318530718;

float aperture_scale(float theta) {
	float sector = TAU / max(params.blades, 3.0);
	float phi = mod(theta - params.rotation + 0.5 * sector, sector) - 0.5 * sector;
	return mix(cos(0.5 * sector) / max(cos(phi), 0.15), 1.0, params.curvature);
}

float eval_cats_eye_mask(vec2 aperture_u, vec2 ndc_aspect) {
	if (params.cats_eye <= 1e-4) {
		return 1.0;
	}
	return 1.0 - smoothstep(0.92, 1.04, length(aperture_u - ndc_aspect * params.cats_eye));
}

// Energy-conserving spherical aberration profile: integral_0^1 2*rho*(2.5*rho^3 - 1.0) drho == 0.0.
// spherical_aberration > 0: bright rim ("soap-bubble" vintage lens).
// spherical_aberration < 0: soft Gaussian-like apodization ("creamy" STF portrait lens).
float bokeh_spherical_weight(float rho, float spherical_aberration) {
	if (abs(spherical_aberration) <= 1e-4) {
		return 1.0;
	}
	float k = spherical_aberration >= 0.0 ? spherical_aberration * 0.85 : spherical_aberration * 0.55;
	return max(1.0 + k * (2.5 * rho * rho * rho - 1.0), 0.15);
}

// Energy-conserving Longitudinal Chromatic Aberration (LoCA):
// Near-field (coc_sign < 0): magenta rim (+R, -G, +B); Far-field (coc_sign > 0): green rim (-R, +G, -B).
// Zero-mean radial basis guarantees DC white balance shift < 0.5% and 0% shift on in-focus pixels.
vec3 bokeh_loca_tint(float rho, float coc_sign, float loca_strength) {
	if (loca_strength <= 1e-4) {
		return vec3(1.0);
	}
	float basis = 2.5 * rho * rho * rho - 1.0;
	vec3 shift = coc_sign > 0.0 ? vec3(-0.32, 0.42, -0.10) : vec3(0.35, -0.45, 0.30);
	return max(vec3(1.0) + loca_strength * basis * shift, vec3(0.25));
}

vec2 field_position(vec2 pixel, vec2 size) {
	return (2.0 * pixel - size) / size.y;
}

// Offset points from the receiver to the sample, as in the gather.
float footprint(vec2 offset, float radius, vec2 field) {
	float r = length(offset);
	float edge = r > 0.0 ? radius * aperture_scale(atan(offset.y, offset.x)) : radius;
	float rho = clamp(r / max(edge, 1e-4), 0.0, 1.0);
	float mask = (1.0 - smoothstep(edge - 0.75, edge + 0.75, r)) * eval_cats_eye_mask(offset / max(radius, 1e-4), field);
	return mask * bokeh_spherical_weight(rho, params.spherical_aberration);
}

float footprint_rho(vec2 offset, float radius) {
	float r = length(offset);
	float edge = r > 0.0 ? radius * aperture_scale(atan(offset.y, offset.x)) : radius;
	return clamp(r / max(edge, 1e-4), 0.0, 1.0);
}
