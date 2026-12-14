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
	ivec2 size = unpack_size(params.eff_half_packed);
	vec2 field = field_position(gl_FragCoord.xy, vec2(size));
	float center = texelFetch(source, p, 0).a;
	bool reconstruct = center < -0.25;
	float far_radius = max(center, 0.0);
	float near_radius = -texelFetch(dilated_fg, p / 16, 0).r;
	if (!reconstruct && far_radius <= 0.25 && near_radius <= 0.25) {
		background = vec4(0.0);
		foreground = vec4(0.0);
		return;
	}
	vec4 bg = vec4(0.0), fg = vec4(0.0);
	float background_coc = 0.0;
	float valid = 0.0;
	float fg_cov = 0.0;
	float frame = max(params.frame, 0.0);
	float jitter_mix = params.frame < 0.0 ? 0.5 : 1.0;
	bool do_far = far_radius > 0.25;
	bool do_near = near_radius > 0.25;

	// Hoist polygon diaphragm and cat's-eye constants out of the 37-tap loop.
	float sector = TAU / max(params.blades, 3.0);
	float inv_sector = 1.0 / sector;
	float cos_half = cos(0.5 * sector);
	vec2 ce_shift = field * params.cats_eye;
	bool use_ce = params.cats_eye > 1e-4;

	// Center tap (ring 0).
	{
		float cat = use_ce ? (1.0 - smoothstep(0.8464, 1.0816, dot(ce_shift, ce_shift))) : 1.0;
		if (cat >= 0.01) {
			valid += cat;
			vec4 s = texelFetch(source, p, 0);
			if (do_far) {
				float depth_ok = smoothstep(-0.25, 0.75, s.a) * smoothstep(center - 1.0, center + 0.5, s.a + 0.75);
				float overlap = smoothstep(-0.75, 0.75, s.a);
				vec3 residual = vec3(0.0);
				if (s.a >= 4.0 && max(s.r, max(s.g, s.b)) > 1.0) {
					vec4 h = texelFetch(highlights, p, 0);
					residual = h.a > 0.0 ? h.rgb : vec3(0.0);
				}
				float w = cat * depth_ok * overlap * bokeh_spherical_weight(0.0, params.spherical_aberration);
				vec3 tint = bokeh_loca_tint(0.0, 1.0, params.chromatic_aberration * smoothstep(0.5, 2.5, s.a));
				bg += vec4((s.rgb - residual) * tint, 1.0) * w;
			}
			if (do_near) {
				if (s.a < -0.25) {
					float overlap = smoothstep(-0.75, 0.75, -s.a);
					bool near_emitted = false;
					if (s.a <= -4.0 && max(s.r, max(s.g, s.b)) > 1.0) {
						near_emitted = texelFetch(highlights, p, 0).a < 0.0;
					}
					if (!near_emitted) {
						float w = cat * overlap * bokeh_spherical_weight(0.0, params.spherical_aberration);
						vec3 tint = bokeh_loca_tint(0.0, -1.0, params.chromatic_aberration * smoothstep(0.5, 2.5, -s.a));
						fg += vec4(s.rgb * tint, 1.0) * w;
						fg_cov += cat * overlap;
					}
				} else if (reconstruct) {
					vec3 residual = vec3(0.0);
					if (s.a >= 4.0 && max(s.r, max(s.g, s.b)) > 1.0) {
						vec4 h = texelFetch(highlights, p, 0);
						residual = h.a > 0.0 ? h.rgb : vec3(0.0);
					}
					float w = cat * (s.a > 0.25 ? bokeh_spherical_weight(0.0, params.spherical_aberration) : 1.0);
					vec3 tint = s.a > 0.25 ? bokeh_loca_tint(0.0, 1.0, params.chromatic_aberration * smoothstep(0.5, 2.5, s.a)) : vec3(1.0);
					bg += vec4((s.rgb - residual) * tint, 1.0) * w;
					background_coc += s.a * w;
				}
			}
		}
	}

	// CoC-adaptive stratified rings (7 / 19 / 37 taps) clamped by tier max_rings.
	// Each ring count uses exact area-conserving annuli spanning [0, 1] with outer
	// nominal radius = ring / num_rings so rim sampling and LoCA/SA radial profiles stay exact.
	float max_r = max(far_radius, near_radius);
	int tier_rings = max_r <= 1.75 ? 1 : (max_r <= 4.5 ? 2 : 3);
	int cap_rings = int(clamp(params.max_rings, 1u, 3u));
	int num_rings = min(tier_rings, cap_rings);

	float base_ign = ign(gl_FragCoord.xy, frame);
	float base_ign_yx = ign(gl_FragCoord.yx, frame);
	for (int ring = 1; ring <= num_rings; ++ring) {
		int count = 6 * ring;
		float dtheta = ring == 1 ? 1.04719755 : (ring == 2 ? 0.52359878 : 0.34906585);
		float cs = ring == 1 ? 0.5 : (ring == 2 ? 0.86602540 : 0.93969262);
		float sn = ring == 1 ? 0.86602540 : (ring == 2 ? 0.5 : 0.34202014);
		float rl, rh, radius;
		if (num_rings == 1) {
			rl = 0.37796447;
			rh = 1.00000000;
			radius = 1.00000000;
		} else if (num_rings == 2) {
			rl = ring == 1 ? 0.22941573 : 0.60697698;
			rh = ring == 1 ? 0.60697698 : 1.00000000;
			radius = float(ring) * 0.5;
		} else {
			rl = ring == 1 ? 0.16439899 : (ring == 2 ? 0.43495884 : 0.71660166);
			rh = ring == 1 ? 0.43495884 : (ring == 2 ? 0.71660166 : 1.00000000);
			radius = float(ring) * (1.0 / 3.0);
		}
		float theta = dtheta * fract(base_ign + 0.371 * float(ring));
		vec2 dir = vec2(cos(theta), sin(theta));
		for (int i = 0; i < count; ++i) {
			float j = fract(base_ign_yx + 0.61803399 * float(i + ring * 19));
			float r = mix(radius, mix(rh, rl, j), jitter_mix);
			float phi = (fract((theta - params.rotation) * inv_sector + 0.5) - 0.5) * sector;
			float p2 = phi * phi;
			float sc = mix(cos_half / max(1.0 + p2 * (-0.49983 + 0.04114 * p2), 0.15), 1.0, params.curvature);
			float distance_fraction = r * sc;
			vec2 aperture = dir * distance_fraction;
			vec2 cd = aperture - ce_shift;
			float cat = use_ce ? (1.0 - smoothstep(0.8464, 1.0816, dot(cd, cd))) : 1.0;
			if (cat >= 0.01) {
				valid += cat;
				if (do_far) {
					ivec2 q = clamp(p + ivec2(round(aperture * far_radius)), ivec2(0), size - 1);
					vec4 s = texelFetch(source, q, 0);
					float depth_ok = smoothstep(-0.25, 0.75, s.a) * smoothstep(center - 1.0, center + 0.5, s.a + 0.75);
					float dist = far_radius * distance_fraction;
					float overlap = smoothstep(dist - 0.75, dist + 0.75, s.a);
					vec3 residual = vec3(0.0);
					if (s.a >= 4.0 && max(s.r, max(s.g, s.b)) > 1.0) {
						vec4 h = texelFetch(highlights, q, 0);
						residual = h.a > 0.0 ? h.rgb : vec3(0.0);
					}
					float far_rho = clamp(dist / max(s.a, 1e-4), 0.0, 1.0);
					float far_sph = bokeh_spherical_weight(far_rho, params.spherical_aberration);
					float w = cat * depth_ok * overlap * far_sph;
					vec3 tint = bokeh_loca_tint(far_rho, 1.0, params.chromatic_aberration * smoothstep(0.5, 2.5, s.a));
					bg += vec4((s.rgb - residual) * tint, 1.0) * w;
				}
				if (do_near) {
					ivec2 q = clamp(p + ivec2(round(aperture * near_radius)), ivec2(0), size - 1);
					vec4 s = texelFetch(source, q, 0);
					if (s.a < -0.25) {
						float dist = near_radius * distance_fraction;
						float overlap = smoothstep(dist - 0.75, dist + 0.75, -s.a);
						bool near_emitted = false;
						if (s.a <= -4.0 && max(s.r, max(s.g, s.b)) > 1.0) {
							near_emitted = texelFetch(highlights, q, 0).a < 0.0;
						}
						if (!near_emitted) {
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
						vec3 residual = vec3(0.0);
						if (s.a >= 4.0 && max(s.r, max(s.g, s.b)) > 1.0) {
							vec4 h = texelFetch(highlights, q, 0);
							residual = h.a > 0.0 ? h.rgb : vec3(0.0);
						}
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
			theta += dtheta;
			dir = vec2(dir.x * cs - dir.y * sn, dir.x * sn + dir.y * cs);
		}
	}
	// The tent recognizes CoC > 0.25 as valid, even for a reconstructed focal plane.
	float bg_coc = reconstruct ? max(background_coc / max(bg.a, 1e-5), 0.5) : center;
	background = vec4(bg.rgb / max(bg.a, 1e-5), bg.a > 0.0 ? bg_coc : 0.0);
	float alpha = clamp(2.0 * fg_cov / max(valid, 1.0), 0.0, 1.0);
	// Premultiply before the tent and bilinear reads to avoid dark fringes.
	foreground = vec4(fg.rgb / max(fg.a, 1e-5) * alpha, alpha);
}
