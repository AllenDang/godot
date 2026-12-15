#[vertex]
#version 450
#VERSION_DEFINES
void main() {
	vec2 uv = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
	gl_Position = vec4(uv * 2.0 - 1.0, 0.0, 1.0);
}

#[fragment]
#version 450
#VERSION_DEFINES
#include "../half_inc.glsl"
#include "bokeh_dof_aaa_inc.glsl"

layout(set = 0, binding = 0) uniform sampler2D source;

#ifndef PREFILTER
layout(set = 0, binding = 1) uniform sampler2D autofocus_tex;
layout(location = 0) out float full_coc;

float signed_radius(float z) {
	if (params.physical != 0u) {
		float f = params.focal_length_mm;
		float f_m = f * 0.001;
		float focus = params.autofocus_enabled != 0u ? texelFetch(autofocus_tex, ivec2(0, 0), 0).r : params.focus_distance_m;
		return 0.5 * f * f_m / (max(params.aperture_fstop, 0.5) * max(focus - f_m, 0.01)) *
				((z - focus) / max(z, 0.05)) * (float(unpack_size(params.eff_full_packed).x) / 36.0);
	}
	bool foreground = params.near_enabled != 0u && z < params.near_focus;
	float delta = foreground ? params.near_focus - z : z - params.far_focus;
	if (!foreground && (params.far_enabled == 0u || delta <= 0.0)) {
		return 0.0;
	}
	float t = foreground ? params.near_transition : params.far_transition;
	float fraction = t < 0.0 ? delta / z : smoothstep(0.0, max(t, 0.00001), delta);
	return (foreground ? -1.0 : 1.0) * params.legacy_radius * fraction;
}

void main() {
	float reversed_z = texelFetch(source, ivec2(gl_FragCoord.xy), 0).r;
	float z = params.orthogonal != 0u ? mix(params.far_z, params.near_z, reversed_z)
			: params.near_z * params.far_z / mix(params.near_z, params.far_z, reversed_z);
	full_coc = clamp(signed_radius(z), -params.max_coc_px, params.max_coc_px);
}
#else
layout(set = 0, binding = 1) uniform sampler2D circles;
layout(location = 0) out vec4 half_color_coc;
layout(location = 1) out vec4 highlights;

hvec3 finite_hdr(ivec2 q) {
	hvec3 c = hvec3(texelFetch(source, q, 0).rgb);
	return clamp(mix(c, hvec3(0.0), isnan(c)), hvec3(0.0), hvec3(65000.0));
}

half peak(hvec3 c) {
	return max(c.r, max(c.g, c.b));
}

// Constant-time polar quadrature of the diaphragm footprint (12 angles x 4 interior + 3 rim).
// Replaces O(r^2) 2D grid summation (~961 atan/cos calls at max_coc) while staying accurate across
// blades, curvature, cat's-eye vignetting, and spherical aberration.
float inverse_area(float radius, vec2 field) {
	const int NA = 12;
	const float dtheta = TAU / float(NA);
	vec2 ce_shift = field * params.cats_eye;
	bool use_ce = params.cats_eye > 1e-4;
	float inv_r = 1.0 / max(radius, 1e-4);
	float area = 0.0;
	for (int ka = 0; ka < NA; ++ka) {
		float theta = dtheta * (float(ka) + 0.5);
		vec2 dir = vec2(cos(theta), sin(theta));
		float edge = radius * aperture_scale(theta);
		float inv_edge = 1.0 / max(edge, 1e-4);
		float r_in = max(edge - 0.75, 0.0);
		float dr_in = r_in * 0.25;
		float ray = 0.0;
		for (int kr = 0; kr < 4; ++kr) {
			float r = (float(kr) + 0.5) * dr_in;
			float m = use_ce ? (1.0 - smoothstep(0.92, 1.04, length(dir * (r * inv_r) - ce_shift))) : 1.0;
			ray += r * m * bokeh_spherical_weight(r * inv_edge, params.spherical_aberration) * dr_in;
		}
		float dr_rim = (edge + 0.75 - r_in) * (1.0 / 3.0);
		for (int kr = 0; kr < 3; ++kr) {
			float r = r_in + (float(kr) + 0.5) * dr_rim;
			float m = 1.0 - smoothstep(edge - 0.75, edge + 0.75, r);
			if (use_ce) {
				m *= 1.0 - smoothstep(0.92, 1.04, length(dir * (r * inv_r) - ce_shift));
			}
			ray += r * m * bokeh_spherical_weight(min(r * inv_edge, 1.0), params.spherical_aberration) * dr_rim;
		}
		area += ray;
	}
	area *= dtheta;
	return area >= 0.01 ? 1.0 / area : 0.0;
}

void main() {
	ivec2 p = ivec2(gl_FragCoord.xy) * 2;
	ivec2 last = unpack_size(params.eff_full_packed) - 1;
	ivec2 q0 = min(p, last);
	ivec2 q1 = min(p + ivec2(1, 0), last);
	ivec2 q2 = min(p + ivec2(0, 1), last);
	ivec2 q3 = min(p + ivec2(1, 1), last);
	half r0 = half(texelFetch(circles, q0, 0).r);
	half r1 = half(texelFetch(circles, q1, 0).r);
	half r2 = half(texelFetch(circles, q2, 0).r);
	half r3 = half(texelFetch(circles, q3, 0).r);
	half nearest = min(half(0.0), min(min(r0, r1), min(r2, r3)));
	half farthest = max(half(0.0), max(max(r0, r1), max(r2, r3)));
	half layer = nearest < half(-0.5) ? nearest : farthest;
	half abs_layer = abs(layer);
	half sgn_layer = sign(layer);

	half w0 = half(1.0) - smoothstep(half(0.5), half(2.0), abs(layer - r0));
	half w1 = half(1.0) - smoothstep(half(0.5), half(2.0), abs(layer - r1));
	half w2 = half(1.0) - smoothstep(half(0.5), half(2.0), abs(layer - r2));
	half w3 = half(1.0) - smoothstep(half(0.5), half(2.0), abs(layer - r3));
	if (abs_layer > half(0.5)) {
		if (r0 * sgn_layer <= half(0.5)) w0 = half(0.0);
		if (r1 * sgn_layer <= half(0.5)) w1 = half(0.0);
		if (r2 * sgn_layer <= half(0.5)) w2 = half(0.0);
		if (r3 * sgn_layer <= half(0.5)) w3 = half(0.0);
	}
	hvec3 sum = finite_hdr(q0) * w0 + finite_hdr(q1) * w1 + finite_hdr(q2) * w2 + finite_hdr(q3) * w3;
	half weights = w0 + w1 + w2 + w3;
	hvec3 color = sum / max(weights, half(1e-4));
	float radius = float(layer) * 0.5;
	half_color_coc = vec4(vec3(color), radius);
	highlights = vec4(0.0);
	float abs_r = abs(radius);
	half c_peak = peak(color);
	if (params.scatter_enabled != 0u && abs_r >= 4.0 && c_peak > half(1.0)) {
		// Split only unresolved HDR peaks (both far and near). Pre-subtract/tag half_color_coc
		// right here so GATHER never needs to sample highlights across its 37-tap loop:
		//   - Far emitted:  half_color_coc.rgb = (0,0,0) (since gather uses s.rgb - residual == 0)
		//   - Near emitted: half_color_coc.r   = -1.0    (sentinel since finite_hdr >= 0)
		int stride = int(ceil(abs_r));
		half surround = max(
				max(peak(finite_hdr(clamp(p + ivec2(-stride, -stride), ivec2(0), last))),
						peak(finite_hdr(clamp(p + ivec2(stride, -stride), ivec2(0), last)))),
				max(peak(finite_hdr(clamp(p + ivec2(-stride, stride), ivec2(0), last))),
						peak(finite_hdr(clamp(p + ivec2(stride, stride), ivec2(0), last)))));
		if (c_peak > surround + half(1.0)) {
			vec2 field = field_position(gl_FragCoord.xy, vec2((last + 2) / 2));
			float normalization = inverse_area(abs_r, field);
			if (normalization > 0.0) {
				highlights = vec4(vec3(color), radius >= 0.0 ? normalization : -normalization);
				half_color_coc.rgb = radius >= 0.0 ? vec3(0.0) : vec3(-1.0, 0.0, 0.0);
			}
		}
	}
}
#endif
