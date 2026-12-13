layout(push_constant, std430) uniform Params {
	float near_z, far_z, near_focus, far_focus;
	float near_transition, far_transition, legacy_radius, frame;
	uint near_enabled, far_enabled, orthogonal, physical;
	float focal_length_mm, aperture_fstop, focus_distance_m, max_coc_px;
	float blades, curvature, rotation, cats_eye;
} params;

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

vec2 field_position(vec2 pixel, vec2 size) {
	return (2.0 * pixel - size) / size.y;
}

// Offset points from the receiver to the sample, as in the gather.
float footprint(vec2 offset, float radius, vec2 field) {
	float r = length(offset);
	float edge = r > 0.0 ? radius * aperture_scale(atan(offset.y, offset.x)) : radius;
	return (1.0 - smoothstep(edge - 0.75, edge + 0.75, r)) * eval_cats_eye_mask(offset / radius, field);
}
