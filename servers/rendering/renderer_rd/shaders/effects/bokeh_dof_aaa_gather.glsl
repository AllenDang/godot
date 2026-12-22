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

layout(constant_id = 0) const bool opt_circular = false;
layout(constant_id = 1) const bool opt_cats_eye = false;
layout(constant_id = 2) const bool opt_sph = false;
layout(constant_id = 3) const bool opt_loca = false;

layout(set = 0, binding = 0) uniform sampler2D source;
layout(set = 0, binding = 1) uniform sampler2D dilated_fg;
layout(location = 0) out vec4 background;
layout(location = 1) out vec4 foreground;

float ign(vec2 p, float frame) {
	return fract(52.9829189 * fract(dot(p + 5.588238 * frame, vec2(0.06711056, 0.00583715))));
}

// Constant-width smoothsteps avoid runtime 1/(edge1 - edge0) SFU reciprocals inside 37-tap loops.
half smoothstep_w1(half x_minus_edge0) {
	half t = clamp(x_minus_edge0, half(0.0), half(1.0));
	return t * t * (half(3.0) - half(2.0) * t);
}

half smoothstep_w15(half x_minus_edge0) {
	half t = clamp(x_minus_edge0 * half(1.0 / 1.5), half(0.0), half(1.0));
	return t * t * (half(3.0) - half(2.0) * t);
}

half smoothstep_w2(half x_minus_edge0) {
	half t = clamp(x_minus_edge0 * half(0.5), half(0.0), half(1.0));
	return t * t * (half(3.0) - half(2.0) * t);
}

half smoothstep_ce(half d2) {
	half t = clamp((d2 - half(0.8464)) * half(1.0 / 0.2352), half(0.0), half(1.0));
	return half(1.0) - t * t * (half(3.0) - half(2.0) * t);
}

half eval_aperture_scale(half phi, half cos_half_h, half curvature_h) {
	half p2 = phi * phi;
	return mix(cos_half_h / max(half(1.0) + p2 * (half(-0.49983) + half(0.04114) * p2), half(0.15)), half(1.0), curvature_h);
}

// Importance weight of a source disc sampled over a larger disc. Preserve
// unit weight exactly and roll off quadratically from 2x to a 4x variance cap.
half disc_weight(half radius, half source_radius) {
	half ratio = half(1.0) + max(radius - source_radius, half(0.0)) / source_radius;
	half area = ratio * ratio;
	half excess = clamp(area - half(2.0), half(0.0), half(4.0));
	return min(area, half(2.0)) + excess * (half(1.0) - half(0.125) * excess);
}

// Foreground and reconstructed background share the same aperture profile.
// Only defocused samples use this function, so r is strictly positive.
hvec4 weight_disc(hvec3 rgb, half r, half dist, half w, hvec3 shift) {
	if (opt_sph || opt_loca) {
		half rho = clamp(dist / r, half(0.0), half(1.0));
		half basis = half(2.5) * rho * rho * rho - half(1.0);
		if (opt_sph) {
			w *= max(half(1.0) + half(params.sph_k) * basis, half(0.15));
		}
		if (opt_loca) {
			half ls = half(params.chromatic_aberration) * smoothstep_w2(r - half(0.5));
			rgb *= max(hvec3(1.0) + (ls * basis) * shift, hvec3(0.25));
		}
	}
	return hvec4(rgb, half(1.0)) * w;
}

#define DOF_PREP(m_df, m_cat, m_q, m_radius)                                   \
	{                                                                          \
		half r_t = r_base + r_span * half(j_acc);                              \
		if (opt_circular) {                                                    \
			m_df = r_t;                                                        \
		} else {                                                               \
			half phi = (half(fract(u_sec)) - half(0.5)) * sector_h;            \
			m_df = r_t * eval_aperture_scale(phi, cos_half_h, curvature_h);    \
		}                                                                      \
		hvec2 ap_h = hvec2(dir) * (m_df);                                      \
		if (opt_cats_eye) {                                                    \
			hvec2 cd = ap_h - ce_shift;                                        \
			m_cat = smoothstep_ce(dot(cd, cd));                                \
		} else {                                                               \
			m_cat = half(1.0);                                                 \
		}                                                                      \
		m_q = clamp(p + ivec2(round(vec2(ap_h) * m_radius)), ivec2(0), max_p); \
		j_acc = fract(j_acc + 0.61803399);                                     \
		u_sec += du_sec;                                                       \
		dir = vec2(dir.x * cs - dir.y * sn, dir.x * sn + dir.y * cs);          \
	}

#define DOF_FAR_ACCUM(m_s, m_df, m_cat)                                                              \
	if ((!opt_cats_eye || (m_cat) >= half(0.01)) && (m_s).a > half(-0.25)) {                         \
		half depth_ok = smoothstep_w1((m_s).a + half(0.25)) * smoothstep_w15((m_s).a - depth_edge0); \
		half dist = far_radius * (m_df);                                                             \
		half overlap = smoothstep_w15((m_s).a - dist + half(0.75));                                  \
		half w = (m_cat) * depth_ok * overlap;                                                       \
		if (w > half(0.0)) {                                                                         \
			half basis = half(0.0);                                                                  \
			if (opt_sph || opt_loca) {                                                               \
				half far_rho = clamp(dist / max((m_s).a, half(1e-4)), half(0.0), half(1.0));         \
				basis = half(2.5) * far_rho * far_rho * far_rho - half(1.0);                         \
			}                                                                                        \
			if (opt_sph) {                                                                           \
				w *= max(half(1.0) + sph_k * basis, half(0.15));                                     \
			}                                                                                        \
			hvec3 tint = hvec3(1.0);                                                                 \
			if (opt_loca) {                                                                          \
				half ls = loca_base * smoothstep_w2((m_s).a - half(0.5));                            \
				tint = max(hvec3(1.0) + (ls * basis) * hvec3(-0.32, 0.42, -0.10), hvec3(0.25));      \
			}                                                                                        \
			bg += hvec4((m_s).rgb * tint, half(1.0)) * w;                                            \
		}                                                                                            \
	}

// A merged receiver samples a larger disc, but can only reconstruct
// background within its own footprint plus the soft rim.
#define DOF_NEAR_ACCUM(m_s, m_df, m_cat)                                                        \
	if (!opt_cats_eye || (m_cat) >= half(0.01)) {                                               \
		valid += (m_cat);                                                                       \
		half dist = radius * (m_df);                                                            \
		if ((m_s).a < half(-0.25)) {                                                            \
			half r = -(m_s).a;                                                                  \
			if (r > lo && r <= hi && (m_s).r >= half(0.0)) {                                    \
				half overlap = smoothstep_w15(r - dist + half(0.75));                           \
				half cov = (m_cat) * overlap * disc_weight(radius, r);                          \
				fg += weight_disc((m_s).rgb, r, dist, cov, hvec3(0.35, -0.45, 0.30));           \
				fg_cov += cov;                                                                  \
			}                                                                                   \
		} else if (receiver && dist <= self_near + half(0.75)) {                                \
			hvec4 tap = (m_s).a > half(0.25)                                                    \
					? weight_disc((m_s).rgb, (m_s).a, dist, (m_cat), hvec3(-0.32, 0.42, -0.10)) \
					: hvec4((m_s).rgb, half(1.0)) * (m_cat);                                    \
			bg += tap;                                                                          \
			background_coc += (m_s).a * tap.a;                                                  \
		}                                                                                       \
	}

void main() {
	ivec2 p = ivec2(gl_FragCoord.xy);
	ivec2 size = unpack_size(params.eff_half_packed);
	ivec2 max_p = size - 1;
	hvec4 center_tap = hvec4(texelFetch(source, p, 0));
	half center = center_tap.a;
	bool reconstruct = center < half(-0.25);
	half far_radius = max(center, half(0.0));
	hvec3 tile_rgb = hvec3(-texelFetch(dilated_fg, p / 16, 0).rgb);
	half near_radius = tile_rgb.r;
	bool do_far = far_radius > half(0.25);
	bool do_near = near_radius > half(0.25);
	if (!reconstruct && !do_far && !do_near) {
		background = vec4(0.0);
		foreground = vec4(0.0);
		return;
	}

	float frame = max(params.frame, 0.0);
	float jitter_mix = params.frame < 0.0 ? 0.5 : 1.0;

	// CPU-precomputed push-constant diaphragm constants (zero VS varyings -> Mali zero-varying Tiler fast path).
	float inv_sector = params.inv_sector;
	half sector_h = half(params.sector);
	half cos_half_h = half(params.cos_half);
	half curvature_h = half(params.curvature);
	float rotation = params.rotation;
	hvec2 ce_shift = opt_cats_eye ? hvec2(field_position(gl_FragCoord.xy, vec2(size)) * params.cats_eye) : hvec2(0.0);
	half sph_k = half(params.sph_k);
	half loca_base = half(params.chromatic_aberration);
	half depth_edge0 = center - half(1.75);

	float base_ign = ign(gl_FragCoord.xy, frame);
	float base_ign_yx = ign(gl_FragCoord.yx, frame);
	int cap_rings = int(clamp(params.max_rings, 1u, 3u));

	// Fast path for far-only out-of-focus pixels.
	// 3-wide batched RGBA16F fetches (every ring count 6/12/18 is divisible by 3) + spec-constant DCE.
	if (do_far && !do_near) {
		hvec4 bg = hvec4(0.0);
		float far_r_f = float(far_radius);
		// Center tap (ring 0, already fetched as center_tap!).
		{
			half cat = opt_cats_eye ? smoothstep_ce(dot(ce_shift, ce_shift)) : half(1.0);
			if (!opt_cats_eye || cat >= half(0.01)) {
				half depth_ok = smoothstep_w1(center + half(0.25)) * smoothstep_w15(center - depth_edge0);
				half overlap = smoothstep_w15(center + half(0.75));
				half sph = opt_sph ? max(half(1.0) - sph_k, half(0.15)) : half(1.0);
				half w = cat * depth_ok * overlap * sph;
				hvec3 tint = hvec3(1.0);
				if (opt_loca) {
					half ls = loca_base * smoothstep_w2(center - half(0.5));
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
				rl = 0.37796447;
				rh = 1.0;
				radius = 1.0;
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
			for (int i = 0; i < count; i += 3) {
				half df0, df1, df2;
				half cat0, cat1, cat2;
				ivec2 q0, q1, q2;
				DOF_PREP(df0, cat0, q0, far_r_f)
				DOF_PREP(df1, cat1, q1, far_r_f)
				DOF_PREP(df2, cat2, q2, far_r_f)
				hvec4 s0 = (!opt_cats_eye || cat0 >= half(0.01)) ? hvec4(texelFetch(source, q0, 0)) : hvec4(0.0, 0.0, 0.0, -1.0);
				hvec4 s1 = (!opt_cats_eye || cat1 >= half(0.01)) ? hvec4(texelFetch(source, q1, 0)) : hvec4(0.0, 0.0, 0.0, -1.0);
				hvec4 s2 = (!opt_cats_eye || cat2 >= half(0.01)) ? hvec4(texelFetch(source, q2, 0)) : hvec4(0.0, 0.0, 0.0, -1.0);
				DOF_FAR_ACCUM(s0, df0, cat0)
				DOF_FAR_ACCUM(s1, df1, cat1)
				DOF_FAR_ACCUM(s2, df2, cat2)
			}
		}
		background = vec4(vec3(bg.rgb) / max(float(bg.a), 1e-5), bg.a > half(0.0) ? float(center) : 0.0);
		foreground = vec4(0.0);
		return;
	}

	// Blend only the outer two pixels of each tile. Clamp to the active
	// tile grid before normalizing by the (possibly larger) allocation.
	hvec3 radii = tile_rgb.gbr;
	if (do_near) {
		vec2 tile_pos = gl_FragCoord.xy * (1.0 / 16.0);
		vec2 tile_center = floor(tile_pos) + 0.5;
		vec2 offset = tile_pos - tile_center;
		vec2 aoff = abs(offset);
		if (max(aoff.x, aoff.y) > 0.375) {
			vec2 uv = tile_center + sign(offset) * max(aoff * 4.0 - 1.5, 0.0);
			uv = clamp(uv, vec2(0.5), vec2(unpack_size(params.eff_tiles_packed)) - 0.5);
			radii = hvec3(-textureLod(dilated_fg, uv / vec2(textureSize(dilated_fg, 0)), 0.0).gbr);
		}
	}

	// Only the pixel's CoC selects its receiver. Large receivers absorb
	// smaller bands, while small receivers keep their own sampling radius.
	half self_near = reconstruct ? -center : half(0.0);
	half over_start = self_near + half(0.25);
	int recv_band = reconstruct ? (self_near > half(5.5) ? 3 : (self_near > half(2.25) ? 2 : 0)) : (do_far ? -1 : 0);
	int last_layer = !reconstruct && !do_far ? 1 : recv_band;
	half center_cat = opt_cats_eye ? smoothstep_ce(dot(ce_shift, ce_shift)) : half(1.0);
	if (opt_cats_eye && center_cat < half(0.01)) {
		center_cat = half(0.0);
	}

	hvec4 resolved = hvec4(0.0);
	hvec4 bg = hvec4(0.0);
	half background_coc = half(0.0);
	// Ascending constant-bound loop without continue avoids Adreno 740 QGLC (V@0676)
	// descending signed-loop miscompile (GPU TDR) across divergent continue/break CFG.
	for (int step = 0; step < 5; ++step) {
		int layer = 3 - step;
		if (layer < last_layer) {
			break;
		}
		bool receiver = reconstruct && layer == recv_band;
		half radius = half(0.0);
		half lo = half(0.25);
		half hi = half(65000.0);
		bool layer_active = true;
		if (layer == 3) {
			radius = receiver ? max(radii.z, self_near) : radii.z;
			lo = receiver ? half(0.25) : max(half(5.5), over_start);
		} else if (layer == 2) {
			radius = receiver ? max(radii.y, self_near) : radii.y;
			lo = receiver ? half(0.25) : max(half(2.25), over_start);
			hi = half(5.5);
		} else if (layer == 1) {
			radius = radii.x;
			lo = max(half(0.25), over_start);
			hi = half(2.25);
		} else if (layer == 0) {
			layer_active = receiver;
			radius = self_near;
			hi = over_start;
		} else {
			radius = far_radius;
		}
		if (!layer_active || !(radius > lo)) {
			layer_active = false;
		}

		// Count the center in the aperture area of every layer, but only
		// the receiver can contribute its color. Match the ring tap density.
		if (layer_active) {
			half valid = center_cat;
			hvec4 fg = hvec4(0.0);
			half fg_cov = half(0.0);
			if (layer < 0) {
				DOF_FAR_ACCUM(center_tap, half(0.0), center_cat)
			} else if (receiver && center_tap.r >= half(0.0) && center_cat > half(0.0)) {
				half overlap = smoothstep_w15(self_near + half(0.75));
				fg_cov = center_cat * overlap * disc_weight(radius, self_near);
				fg = weight_disc(center_tap.rgb, self_near, half(0.0), fg_cov, hvec3(0.35, -0.45, 0.30));
			}

			int tier_rings = radius <= half(1.75) ? 1 : (radius <= half(4.5) ? 2 : 3);
			int num_rings = min(tier_rings, cap_rings);
			for (int ring = 1; ring <= num_rings; ++ring) {
				int count = 6 * ring;
				float dtheta = ring == 1 ? 1.04719755 : (ring == 2 ? 0.52359878 : 0.34906585);
				float cs = ring == 1 ? 0.5 : (ring == 2 ? 0.86602540 : 0.93969262);
				float sn = ring == 1 ? 0.86602540 : (ring == 2 ? 0.5 : 0.34202014);
				float rl, rh, ring_radius;
				if (num_rings == 1) {
					rl = 0.37796447;
					rh = 1.0;
					ring_radius = 1.0;
				} else if (num_rings == 2) {
					rl = ring == 1 ? 0.22941573 : 0.60697698;
					rh = ring == 1 ? 0.60697698 : 1.0;
					ring_radius = float(ring) * 0.5;
				} else {
					rl = ring == 1 ? 0.16439899 : (ring == 2 ? 0.43495884 : 0.71660166);
					rh = ring == 1 ? 0.43495884 : (ring == 2 ? 0.71660166 : 1.0);
					ring_radius = float(ring) * (1.0 / 3.0);
				}
				half r_base = half(mix(ring_radius, rh, jitter_mix));
				half r_span = half((rl - rh) * jitter_mix);
				float theta = dtheta * fract(base_ign + 0.371 * float(ring));
				vec2 dir = vec2(cos(theta), sin(theta));
				float j_acc = fract(base_ign_yx + 0.61803399 * float(ring * 19));
				float u_sec = (theta - rotation) * inv_sector + 0.5;
				float du_sec = dtheta * inv_sector;
				for (int i = 0; i < count; i += 3) {
					half df0, df1, df2;
					half cat0, cat1, cat2;
					ivec2 q0, q1, q2;
					DOF_PREP(df0, cat0, q0, float(radius))
					DOF_PREP(df1, cat1, q1, float(radius))
					DOF_PREP(df2, cat2, q2, float(radius))
					hvec4 s0 = hvec4(texelFetch(source, q0, 0));
					hvec4 s1 = hvec4(texelFetch(source, q1, 0));
					hvec4 s2 = hvec4(texelFetch(source, q2, 0));
					if (layer < 0) {
						DOF_FAR_ACCUM(s0, df0, cat0)
						DOF_FAR_ACCUM(s1, df1, cat1)
						DOF_FAR_ACCUM(s2, df2, cat2)
					} else {
						DOF_NEAR_ACCUM(s0, df0, cat0)
						DOF_NEAR_ACCUM(s1, df1, cat1)
						DOF_NEAR_ACCUM(s2, df2, cat2)
					}
				}
			}

			// Porter-Duff under. Occluded layers, including the far receiver,
			// need no further texture reads.
			if (fg_cov > half(0.0)) {
				float alpha = clamp(2.0 * float(fg_cov) / max(float(valid), 1.0), 0.0, 1.0);
				vec4 layer_fg = vec4(vec3(fg.rgb) / max(float(fg.a), 1e-5) * alpha, alpha);
				float remain = 1.0 - float(resolved.a);
				resolved = hvec4(vec4(resolved) + remain * layer_fg);
				if (resolved.a >= half(0.996)) {
					break;
				}
			}
		}
	}
#undef DOF_PREP
#undef DOF_FAR_ACCUM
#undef DOF_NEAR_ACCUM
	float bg_coc = reconstruct ? max(float(background_coc) / max(float(bg.a), 1e-5), 0.5) : float(center);
	background = vec4(vec3(bg.rgb) / max(float(bg.a), 1e-5), bg.a > half(0.0) ? bg_coc : 0.0);
	foreground = vec4(resolved);
}
