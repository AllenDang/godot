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
layout(set = 0, binding = 1) uniform sampler2D dilated_fg;
layout(location = 0) out vec4 background;
layout(location = 1) out vec4 foreground;

float ign(vec2 p, float frame) {
	return fract(52.9829189 * fract(dot(p + 5.588238 * frame, vec2(0.06711056, 0.00583715))));
}

// Constant-width (1.5 px) smoothstep avoids runtime 1/(edge1 - edge0) SFU reciprocal inside 37-tap loops.
half smoothstep_w15(half x_minus_edge0) {
	half t = clamp(x_minus_edge0 * half(1.0 / 1.5), half(0.0), half(1.0));
	return t * t * (half(3.0) - half(2.0) * t);
}

void main() {
	ivec2 p = ivec2(gl_FragCoord.xy);
	ivec2 size = unpack_size(params.eff_half_packed);
	ivec2 max_p = size - 1;
	hvec4 center_tap = hvec4(texelFetch(source, p, 0));
	half center = center_tap.a;
	bool reconstruct = center < half(-0.25);
	half far_radius = max(center, half(0.0));
	half near_radius = half(-texelFetch(dilated_fg, p / 16, 0).r);
	bool do_far = far_radius > half(0.25);
	bool do_near = near_radius > half(0.25);
	if (!reconstruct && !do_far && !do_near) {
		background = vec4(0.0);
		foreground = vec4(0.0);
		return;
	}

	float frame = max(params.frame, 0.0);
	float jitter_mix = params.frame < 0.0 ? 0.5 : 1.0;

	// Hoist polygon diaphragm, cat's-eye, spherical aberration, and LoCA constants out of the 37-tap loop.
	float sector = TAU / max(params.blades, 3.0);
	float inv_sector = 1.0 / sector;
	half sector_h = half(sector);
	half cos_half_h = half(cos(0.5 * sector));
	half curvature_h = half(params.curvature);
	float rotation = params.rotation;
	hvec2 ce_shift = hvec2(field_position(gl_FragCoord.xy, vec2(size)) * params.cats_eye);
	bool use_ce = params.cats_eye > 1e-4;
	half sph_k = abs(params.spherical_aberration) > 1e-4
			? half(params.spherical_aberration >= 0.0 ? params.spherical_aberration * 0.85 : params.spherical_aberration * 0.55)
			: half(0.0);
	bool use_sph = abs(params.spherical_aberration) > 1e-4;
	half loca_base = half(params.chromatic_aberration);
	bool use_loca = params.chromatic_aberration > 1e-4;
	half depth_edge0 = center - half(1.75);

	float base_ign = ign(gl_FragCoord.xy, frame);
	float base_ign_yx = ign(gl_FragCoord.yx, frame);
	int cap_rings = int(clamp(params.max_rings, 1u, 3u));

	// Fast path for far-only out-of-focus pixels (~85-95% of blurred area):
	// eliminates fg/reconstruct live VGPRs, branch checks inside the 37-tap loop, and foreground write math.
	if (do_far && !do_near) {
		hvec4 bg = hvec4(0.0);
		float far_r_f = float(far_radius);
		// Center tap (ring 0, already fetched as center_tap!).
		{
			half cat = use_ce ? (half(1.0) - smoothstep(half(0.8464), half(1.0816), dot(ce_shift, ce_shift))) : half(1.0);
			if (cat >= half(0.01)) {
				half depth_ok = smoothstep(half(-0.25), half(0.75), center) * smoothstep_w15(center - depth_edge0);
				half overlap = smoothstep_w15(center + half(0.75));
				half sph = use_sph ? max(half(1.0) - sph_k, half(0.15)) : half(1.0);
				half w = cat * depth_ok * overlap * sph;
				hvec3 tint = hvec3(1.0);
				if (use_loca) {
					half ls = loca_base * smoothstep(half(0.5), half(2.5), center);
					tint = max(hvec3(1.0) - ls * hvec3(-0.32, 0.42, -0.10), hvec3(0.25));
				}
				bg += hvec4(center_tap.rgb * tint, half(1.0)) * w;
			}
		}

		int tier_rings = far_r_f <= 1.75 ? 1 : (far_r_f <= 4.5 ? 2 : 3);
		int num_rings = min(tier_rings, cap_rings);
		for (int ring = 1; ring <= num_rings; ++ring) {
			int count = 6 * ring;
			float dtheta = ring == 1 ? 1.04719755 : (ring == 2 ? 0.52359878 : 0.34906585);
			float cs = ring == 1 ? 0.5 : (ring == 2 ? 0.86602540 : 0.93969262);
			float sn = ring == 1 ? 0.86602540 : (ring == 2 ? 0.5 : 0.34202014);
			float rl, rh, radius;
			if (num_rings == 1) {
				rl = 0.37796447; rh = 1.0; radius = 1.0;
			} else if (num_rings == 2) {
				rl = ring == 1 ? 0.22941573 : 0.60697698;
				rh = ring == 1 ? 0.60697698 : 1.0;
				radius = float(ring) * 0.5;
			} else {
				rl = ring == 1 ? 0.16439899 : (ring == 2 ? 0.43495884 : 0.71660166);
				rh = ring == 1 ? 0.43495884 : (ring == 2 ? 0.71660166 : 1.0);
				radius = float(ring) * (1.0 / 3.0);
			}
			half r_base = half(mix(radius, rh, jitter_mix));
			half r_span = half((rl - rh) * jitter_mix);
			float theta = dtheta * fract(base_ign + 0.371 * float(ring));
			vec2 dir = vec2(cos(theta), sin(theta));
			float j_acc = fract(base_ign_yx + 0.61803399 * float(ring * 19));
			float u_sec = (theta - rotation) * inv_sector + 0.5;
			float du_sec = dtheta * inv_sector;
			for (int i = 0; i < count; ++i) {
				half r = r_base + r_span * half(j_acc);
				half phi = (half(fract(u_sec)) - half(0.5)) * sector_h;
				half p2 = phi * phi;
				half sc = mix(cos_half_h / max(half(1.0) + p2 * (half(-0.49983) + half(0.04114) * p2), half(0.15)), half(1.0), curvature_h);
				half distance_fraction = r * sc;
				hvec2 aperture_h = hvec2(dir) * distance_fraction;
				hvec2 cd = aperture_h - ce_shift;
				half cat = use_ce ? (half(1.0) - smoothstep(half(0.8464), half(1.0816), dot(cd, cd))) : half(1.0);
				if (cat >= half(0.01)) {
					ivec2 q = clamp(p + ivec2(round(vec2(aperture_h) * far_r_f)), ivec2(0), max_p);
					hvec4 s = hvec4(texelFetch(source, q, 0));
					if (s.a > half(-0.25)) {
						half depth_ok = smoothstep(half(-0.25), half(0.75), s.a) * smoothstep_w15(s.a - depth_edge0);
						half dist = far_radius * distance_fraction;
						half overlap = smoothstep_w15(s.a - dist + half(0.75));
						half w = cat * depth_ok * overlap;
						if (w > half(0.0)) {
							// Shared cubic radial basis for both spherical aberration and LoCA.
							half far_rho = clamp(dist / max(s.a, half(1e-4)), half(0.0), half(1.0));
							half basis = (use_sph || use_loca) ? (half(2.5) * far_rho * far_rho * far_rho - half(1.0)) : half(0.0);
							if (use_sph) {
								w *= max(half(1.0) + sph_k * basis, half(0.15));
							}
							hvec3 tint = hvec3(1.0);
							if (use_loca) {
								half ls = loca_base * smoothstep(half(0.5), half(2.5), s.a);
								tint = max(hvec3(1.0) + (ls * basis) * hvec3(-0.32, 0.42, -0.10), hvec3(0.25));
							}
							// Emitted far highlights are already pre-zeroed in PREFILTER (zero highlights fetches!).
							bg += hvec4(s.rgb * tint, half(1.0)) * w;
						}
					}
				}
				j_acc = fract(j_acc + 0.61803399);
				u_sec += du_sec;
				dir = vec2(dir.x * cs - dir.y * sn, dir.x * sn + dir.y * cs);
			}
		}
		background = vec4(vec3(bg.rgb) / max(float(bg.a), 1e-5), bg.a > half(0.0) ? float(center) : 0.0);
		foreground = vec4(0.0);
		return;
	}

	// Near-field or mixed silhouette path.
	hvec4 bg = hvec4(0.0), fg = hvec4(0.0);
	half background_coc = half(0.0);
	half valid = half(0.0);
	half fg_cov = half(0.0);
	float far_r_f = float(far_radius);
	float near_r_f = float(near_radius);

	// Center tap (ring 0, reusing center_tap).
	{
		half cat = use_ce ? (half(1.0) - smoothstep(half(0.8464), half(1.0816), dot(ce_shift, ce_shift))) : half(1.0);
		if (cat >= half(0.01)) {
			valid += cat;
			hvec4 s = center_tap;
			half sph0 = use_sph ? max(half(1.0) - sph_k, half(0.15)) : half(1.0);
			if (do_far) {
				half depth_ok = smoothstep(half(-0.25), half(0.75), s.a) * smoothstep_w15(s.a - depth_edge0);
				half overlap = smoothstep_w15(s.a + half(0.75));
				half w = cat * depth_ok * overlap * sph0;
				hvec3 tint = hvec3(1.0);
				if (use_loca) {
					half ls = loca_base * smoothstep(half(0.5), half(2.5), s.a);
					tint = max(hvec3(1.0) - ls * hvec3(-0.32, 0.42, -0.10), hvec3(0.25));
				}
				bg += hvec4(s.rgb * tint, half(1.0)) * w;
			}
			if (do_near) {
				if (s.a < half(-0.25)) {
					if (s.r >= half(0.0)) {
						half overlap = smoothstep_w15(-s.a + half(0.75));
						half w = cat * overlap * sph0;
						hvec3 tint = hvec3(1.0);
						if (use_loca) {
							half ls = loca_base * smoothstep(half(0.5), half(2.5), -s.a);
							tint = max(hvec3(1.0) - ls * hvec3(0.35, -0.45, 0.30), hvec3(0.25));
						}
						fg += hvec4(s.rgb * tint, half(1.0)) * w;
						fg_cov += cat * overlap;
					}
				} else if (reconstruct) {
					bool defocused = s.a > half(0.25);
					half w = cat * (defocused ? sph0 : half(1.0));
					hvec3 tint = hvec3(1.0);
					if (defocused && use_loca) {
						half ls = loca_base * smoothstep(half(0.5), half(2.5), s.a);
						tint = max(hvec3(1.0) - ls * hvec3(-0.32, 0.42, -0.10), hvec3(0.25));
					}
					bg += hvec4(s.rgb * tint, half(1.0)) * w;
					background_coc += s.a * w;
				}
			}
		}
	}

	float max_r = max(far_r_f, near_r_f);
	int tier_rings = max_r <= 1.75 ? 1 : (max_r <= 4.5 ? 2 : 3);
	int num_rings = min(tier_rings, cap_rings);

	for (int ring = 1; ring <= num_rings; ++ring) {
		int count = 6 * ring;
		float dtheta = ring == 1 ? 1.04719755 : (ring == 2 ? 0.52359878 : 0.34906585);
		float cs = ring == 1 ? 0.5 : (ring == 2 ? 0.86602540 : 0.93969262);
		float sn = ring == 1 ? 0.86602540 : (ring == 2 ? 0.5 : 0.34202014);
		float rl, rh, radius;
		if (num_rings == 1) {
			rl = 0.37796447; rh = 1.0; radius = 1.0;
		} else if (num_rings == 2) {
			rl = ring == 1 ? 0.22941573 : 0.60697698;
			rh = ring == 1 ? 0.60697698 : 1.0;
			radius = float(ring) * 0.5;
		} else {
			rl = ring == 1 ? 0.16439899 : (ring == 2 ? 0.43495884 : 0.71660166);
			rh = ring == 1 ? 0.43495884 : (ring == 2 ? 0.71660166 : 1.0);
			radius = float(ring) * (1.0 / 3.0);
		}
		half r_base = half(mix(radius, rh, jitter_mix));
		half r_span = half((rl - rh) * jitter_mix);
		float theta = dtheta * fract(base_ign + 0.371 * float(ring));
		vec2 dir = vec2(cos(theta), sin(theta));
		float j_acc = fract(base_ign_yx + 0.61803399 * float(ring * 19));
		float u_sec = (theta - rotation) * inv_sector + 0.5;
		float du_sec = dtheta * inv_sector;
		for (int i = 0; i < count; ++i) {
			half r = r_base + r_span * half(j_acc);
			half phi = (half(fract(u_sec)) - half(0.5)) * sector_h;
			half p2 = phi * phi;
			half sc = mix(cos_half_h / max(half(1.0) + p2 * (half(-0.49983) + half(0.04114) * p2), half(0.15)), half(1.0), curvature_h);
			half distance_fraction = r * sc;
			hvec2 aperture_h = hvec2(dir) * distance_fraction;
			hvec2 cd = aperture_h - ce_shift;
			half cat = use_ce ? (half(1.0) - smoothstep(half(0.8464), half(1.0816), dot(cd, cd))) : half(1.0);
			if (cat >= half(0.01)) {
				valid += cat;
				if (do_far) {
					ivec2 q = clamp(p + ivec2(round(vec2(aperture_h) * far_r_f)), ivec2(0), max_p);
					hvec4 s = hvec4(texelFetch(source, q, 0));
					if (s.a > half(-0.25)) {
						half depth_ok = smoothstep(half(-0.25), half(0.75), s.a) * smoothstep_w15(s.a - depth_edge0);
						half dist = far_radius * distance_fraction;
						half overlap = smoothstep_w15(s.a - dist + half(0.75));
						half w = cat * depth_ok * overlap;
						if (w > half(0.0)) {
							half far_rho = clamp(dist / max(s.a, half(1e-4)), half(0.0), half(1.0));
							half basis = (use_sph || use_loca) ? (half(2.5) * far_rho * far_rho * far_rho - half(1.0)) : half(0.0);
							if (use_sph) {
								w *= max(half(1.0) + sph_k * basis, half(0.15));
							}
							hvec3 tint = hvec3(1.0);
							if (use_loca) {
								half ls = loca_base * smoothstep(half(0.5), half(2.5), s.a);
								tint = max(hvec3(1.0) + (ls * basis) * hvec3(-0.32, 0.42, -0.10), hvec3(0.25));
							}
							bg += hvec4(s.rgb * tint, half(1.0)) * w;
						}
					}
				}
				if (do_near) {
					ivec2 q = clamp(p + ivec2(round(vec2(aperture_h) * near_r_f)), ivec2(0), max_p);
					hvec4 s = hvec4(texelFetch(source, q, 0));
					if (s.a < half(-0.25)) {
						if (s.r >= half(0.0)) {
							half dist = near_radius * distance_fraction;
							half overlap = smoothstep_w15(-s.a - dist + half(0.75));
							half near_rho = clamp(dist / max(-s.a, half(1e-4)), half(0.0), half(1.0));
							half basis = (use_sph || use_loca) ? (half(2.5) * near_rho * near_rho * near_rho - half(1.0)) : half(0.0);
							half w = cat * overlap * (use_sph ? max(half(1.0) + sph_k * basis, half(0.15)) : half(1.0));
							hvec3 tint = hvec3(1.0);
							if (use_loca) {
								half ls = loca_base * smoothstep(half(0.5), half(2.5), -s.a);
								tint = max(hvec3(1.0) + (ls * basis) * hvec3(0.35, -0.45, 0.30), hvec3(0.25));
							}
							fg += hvec4(s.rgb * tint, half(1.0)) * w;
							fg_cov += cat * overlap;
						}
					} else if (reconstruct) {
						half dist = near_radius * distance_fraction;
						bool defocused = s.a > half(0.25);
						half far_rho = defocused ? clamp(dist / max(s.a, half(1e-4)), half(0.0), half(1.0)) : half(0.0);
						half basis = (defocused && (use_sph || use_loca)) ? (half(2.5) * far_rho * far_rho * far_rho - half(1.0)) : half(0.0);
						half w = cat * ((defocused && use_sph) ? max(half(1.0) + sph_k * basis, half(0.15)) : half(1.0));
						hvec3 tint = hvec3(1.0);
						if (defocused && use_loca) {
							half ls = loca_base * smoothstep(half(0.5), half(2.5), s.a);
							tint = max(hvec3(1.0) + (ls * basis) * hvec3(-0.32, 0.42, -0.10), hvec3(0.25));
						}
						bg += hvec4(s.rgb * tint, half(1.0)) * w;
						background_coc += s.a * w;
					}
				}
			}
			j_acc = fract(j_acc + 0.61803399);
			u_sec += du_sec;
			dir = vec2(dir.x * cs - dir.y * sn, dir.x * sn + dir.y * cs);
		}
	}
	float bg_coc = reconstruct ? max(float(background_coc) / max(float(bg.a), 1e-5), 0.5) : float(center);
	background = vec4(vec3(bg.rgb) / max(float(bg.a), 1e-5), bg.a > half(0.0) ? bg_coc : 0.0);
	float alpha = clamp(2.0 * float(fg_cov) / max(float(valid), 1.0), 0.0, 1.0);
	foreground = vec4(vec3(fg.rgb) / max(float(fg.a), 1e-5) * alpha, alpha);
}
