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
#include "bokeh_dof_aaa_inc.glsl"

layout(set = 0, binding = 0) uniform sampler2D source;
layout(set = 0, binding = 1) uniform sampler2D dilated_fg;
layout(set = 0, binding = 2) uniform sampler2D highlights;
layout(location = 0) out vec4 background;
layout(location = 1) out vec4 foreground;

float ign(vec2 p, float frame) {
	return fract(52.9829189 * fract(dot(p + 5.588238 * frame, vec2(0.06711056, 0.00583715))));
}

void main() {
	ivec2 p = ivec2(gl_FragCoord.xy);
	ivec2 size = textureSize(source, 0);
	vec2 field = field_position(gl_FragCoord.xy, vec2(size));
	float center = texelFetch(source, p, 0).a;
	bool reconstruct = center < -0.25;
	float far_radius = max(center, 0.0);
	float background_coc = 0.0;
	float near_radius = -texelFetch(dilated_fg, p / 16, 0).r;
	vec4 bg = vec4(0.0), fg = vec4(0.0);
	float valid = 0.0;
	float fg_cov = 0.0;
	float frame = max(params.frame, 0.0);
	// Equal area per tap. Stratify radial jitter in squared radius so the
	// outer ring stays inside the pupil without bunching at its rim.
	for (int ring = 0; ring <= 3; ++ring) {
		int count = max(1, 6 * ring);
		float phase = ign(gl_FragCoord.xy + vec2(13 * ring, 7 * ring), frame);
		float radius = float(ring) / 3.0;
		for (int i = 0; i < count; ++i) {
			float theta = TAU * (float(i) + phase) / float(count);
			float r = radius;
			if (ring > 0) {
				float jitter = ign(gl_FragCoord.yx + vec2(i * 23, ring * 31), frame);
				float cell_end = float(1 + 3 * ring * (ring + 1));
				float stratified = sqrt((cell_end - float(count) * jitter) / 37.0);
				r = mix(radius, stratified, params.frame < 0.0 ? 0.5 : 1.0);
			}
			vec2 aperture = vec2(cos(theta), sin(theta)) * (r * aperture_scale(theta));
			float cat = eval_cats_eye_mask(aperture, field);
			if (cat < 0.01) {
				continue;
			}
			valid += cat;
			float distance_fraction = length(aperture);
			if (far_radius > 0.25) {
				ivec2 q = clamp(p + ivec2(round(aperture * far_radius)), ivec2(0), size - 1);
				vec4 s = texelFetch(source, q, 0);
				float depth_ok = smoothstep(-0.25, 0.75, s.a) * smoothstep(center - 1.0, center + 0.5, s.a + 0.75);
				float dist = far_radius * distance_fraction;
				float overlap = smoothstep(dist - 0.75, dist + 0.75, s.a);
				vec4 h = texelFetch(highlights, q, 0);
				vec3 residual = h.a > 0.0 ? h.rgb : vec3(0.0);
				float far_rho = clamp(dist / max(s.a, 1e-4), 0.0, 1.0);
				float far_sph = bokeh_spherical_weight(far_rho, params.spherical_aberration);
				float w = cat * depth_ok * overlap * far_sph;
				vec3 tint = bokeh_loca_tint(far_rho, 1.0, params.chromatic_aberration * smoothstep(0.5, 2.5, s.a));
				bg += vec4((s.rgb - residual) * tint, 1.0) * w;
			}
			if (near_radius > 0.25) {
				ivec2 q = clamp(p + ivec2(round(aperture * near_radius)), ivec2(0), size - 1);
				vec4 s = texelFetch(source, q, 0);
				if (s.a < -0.25) {
					float dist = near_radius * distance_fraction;
					float overlap = smoothstep(dist - 0.75, dist + 0.75, -s.a);
					vec4 h = texelFetch(highlights, q, 0);
					if (h.a >= 0.0) {
						// Evaluate radial optical weights in the sample's own bokeh disk radius (-s.a),
						// not the dilated 16x16 tile max, so flat foreground surfaces stay neutral and tile-seam-free.
						float near_rho = clamp(dist / max(-s.a, 1e-4), 0.0, 1.0);
						float near_sph = bokeh_spherical_weight(near_rho, params.spherical_aberration);
						float w = cat * overlap * near_sph;
						vec3 tint = bokeh_loca_tint(near_rho, -1.0, params.chromatic_aberration * smoothstep(0.5, 2.5, -s.a));
						fg += vec4(s.rgb * tint, 1.0) * w;
						fg_cov += cat * overlap;
					}
				} else if (reconstruct) {
					// Reuse the near aperture tap to see around the occluder.
					// Include focused surfaces and leave HDR peaks to the sprite pass.
					vec4 h = texelFetch(highlights, q, 0);
					vec3 residual = h.a > 0.0 ? h.rgb : vec3(0.0);
					float dist = near_radius * distance_fraction;
					float far_rho = s.a > 0.25 ? clamp(dist / max(s.a, 1e-4), 0.0, 1.0) : 0.0;
					float far_sph = s.a > 0.25 ? bokeh_spherical_weight(far_rho, params.spherical_aberration) : 1.0;
					float w = cat * far_sph;
					vec3 tint = s.a > 0.25 ? bokeh_loca_tint(far_rho, 1.0, params.chromatic_aberration * smoothstep(0.5, 2.5, s.a)) : vec3(1.0);
					bg += vec4((s.rgb - residual) * tint, 1.0) * w;
					background_coc += s.a * w;
				}
			}
		}
	}
	// The tent recognizes CoC > 0.25 as valid, even for a reconstructed focal plane.
	float bg_coc = reconstruct ? max(background_coc / max(bg.a, 1e-5), 0.5) : center;
	background = vec4(bg.rgb / max(bg.a, 1e-5), bg.a > 0.0 ? bg_coc : 0.0);
	float alpha = clamp(2.0 * fg_cov / max(valid, 1.0), 0.0, 1.0);
	// Premultiply before the tent and bilinear reads to avoid dark fringes.
	foreground = vec4(fg.rgb / max(fg.a, 1e-5) * alpha, alpha);
}
