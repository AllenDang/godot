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
#ifdef TEMPORAL_DOF
layout(push_constant, std430) uniform TemporalDofPush {
	mat4 reprojection;
	ivec2 eff_half;
	ivec2 prev_eff_half;
	ivec2 eff_full;
	uint flags; // bit 0: reset, bit 1: has_velocity, bit 2: multiview
	uint pad;
} tparams;
#else
layout(push_constant, std430) uniform SizePush {
	ivec2 eff_half;
	ivec2 eff_tiles;
} sz;
#endif
layout(set = 0, binding = 0) uniform sampler2D background;
layout(set = 0, binding = 1) uniform sampler2D foreground;
layout(location = 0) out vec4 result;

#ifdef FLOOD_FILL
layout(location = 1) out vec4 near_result;
#ifdef TEMPORAL_DOF
layout(set = 0, binding = 2) uniform sampler2D bg_history;
layout(set = 0, binding = 3) uniform sampler2D fg_history;
layout(set = 0, binding = 4) uniform sampler2D depth_tex;
layout(set = 0, binding = 5) uniform sampler2D velocity_tex;
layout(set = 0, binding = 6) uniform sampler2D pre_exposure_tex;
layout(set = 0, binding = 7) uniform sampler2D dilated_fg;

hvec3 safe_hdr(hvec3 c) {
	return clamp(mix(c, hvec3(0.0), isnan(c)), hvec3(0.0), hvec3(65000.0));
}
#else
layout(set = 0, binding = 2) uniform sampler2D dilated_fg;
#endif

void main() {
	ivec2 p = ivec2(gl_FragCoord.xy);
#ifdef TEMPORAL_DOF
	ivec2 eff_half = tparams.eff_half;
	ivec2 eff_tiles = (eff_half + 15) / 16;
#else
	ivec2 eff_half = sz.eff_half;
	ivec2 eff_tiles = sz.eff_tiles;
#endif
	ivec2 last = eff_half - 1;
	// Conservative 1-tap linear tile gate: dilated_fg <= 0 everywhere, so linear >= -1e-5 proves
	// all 9 neighbors in [p-1, p+1] have foreground == 0 (skips 9 RGBA16F fetches on ~85% of pixels!).
	vec2 tile_pos = clamp((vec2(p) + 0.5) * (1.0 / 16.0), vec2(0.5), vec2(max(eff_tiles, ivec2(1))) - 0.5);
	bool has_fg_tile = textureLod(dilated_fg, tile_pos / vec2(textureSize(dilated_fg, 0)), 0.0).r < -1e-5;

	half center = half(texelFetch(background, p, 0).a);
	hvec4 bg = hvec4(0.0), fg = hvec4(0.0);
#ifdef TEMPORAL_DOF
	hvec3 bg_min = hvec3(65000.0), bg_max = hvec3(0.0);
	hvec4 fg_min = hvec4(65000.0), fg_max = hvec4(0.0);
#endif
	if (has_fg_tile) {
		for (int y = -1; y <= 1; ++y) {
			int qy = clamp(p.y + y, 0, last.y);
			half wy = y == 0 ? half(2.0 / 16.0) : half(1.0 / 16.0);
			for (int x = -1; x <= 1; ++x) {
				ivec2 q = ivec2(clamp(p.x + x, 0, last.x), qy);
				half w = x == 0 ? (wy * half(2.0)) : wy;
				hvec4 s = hvec4(texelFetch(background, q, 0));
				if (s.a > half(0.25)) {
					half gate = half(1.0) - smoothstep(half(0.5), half(2.0), abs(center - s.a));
					bg += hvec4(s.rgb, half(1.0)) * (w * gate);
#ifdef TEMPORAL_DOF
					if (gate > half(0.1)) {
						hvec3 sr = safe_hdr(s.rgb);
						bg_min = min(bg_min, sr);
						bg_max = max(bg_max, sr);
					}
#endif
				}
				hvec4 fs = hvec4(texelFetch(foreground, q, 0));
				fg += fs * w;
#ifdef TEMPORAL_DOF
				hvec4 fs_safe = hvec4(safe_hdr(fs.rgb), clamp(isnan(fs.a) ? half(0.0) : fs.a, half(0.0), half(1.0)));
				fg_min = min(fg_min, fs_safe);
				fg_max = max(fg_max, fs_safe);
#endif
			}
		}
	} else {
		for (int y = -1; y <= 1; ++y) {
			int qy = clamp(p.y + y, 0, last.y);
			half wy = y == 0 ? half(2.0 / 16.0) : half(1.0 / 16.0);
			for (int x = -1; x <= 1; ++x) {
				ivec2 q = ivec2(clamp(p.x + x, 0, last.x), qy);
				half w = x == 0 ? (wy * half(2.0)) : wy;
				hvec4 s = hvec4(texelFetch(background, q, 0));
				if (s.a > half(0.25)) {
					half gate = half(1.0) - smoothstep(half(0.5), half(2.0), abs(center - s.a));
					bg += hvec4(s.rgb, half(1.0)) * (w * gate);
#ifdef TEMPORAL_DOF
					if (gate > half(0.1)) {
						hvec3 sr = safe_hdr(s.rgb);
						bg_min = min(bg_min, sr);
						bg_max = max(bg_max, sr);
					}
#endif
				}
			}
		}
#ifdef TEMPORAL_DOF
		fg_min = hvec4(0.0);
		fg_max = hvec4(0.0);
#endif
	}
	// Carry validity through upsampling. A zero-weight neighbor must never
	// contribute black across a silhouette.
	hvec4 cur_bg = bg.a > half(0.0) ? hvec4(bg.rgb / bg.a, half(1.0)) : hvec4(0.0);
	hvec4 cur_fg = fg;
#ifdef TEMPORAL_DOF
	if ((tparams.flags & 1u) != 0u) {
		result = vec4(cur_bg);
		near_result = vec4(cur_fg);
		return;
	}
	vec2 uv = (vec2(p) + 0.5) / vec2(max(eff_half, ivec2(1)));
	ivec2 full_p = clamp(p * 2, ivec2(0), max(tparams.eff_full - 1, ivec2(0)));
	vec2 motion = vec2(0.0);
	bool valid_motion = false;
	if ((tparams.flags & 2u) != 0u) {
		vec2 v = texelFetch(velocity_tex, full_p, 0).rg;
		if (!all(equal(v, vec2(-1.0))) && !any(isnan(v)) && !any(isinf(v))) {
			if ((tparams.flags & 4u) != 0u) {
				v *= vec2(-0.5, 0.5);
			}
			motion = clamp(v, vec2(-2.0), vec2(2.0));
			valid_motion = true;
		}
	}
	vec2 old_uv;
	bool prev_valid = true;
	if (valid_motion) {
		old_uv = uv + motion;
	} else {
		float z = texelFetch(depth_tex, full_p, 0).r;
		vec4 prev_clip = tparams.reprojection * vec4(2.0 * uv - 1.0, z, 1.0);
		prev_valid = prev_clip.w > 1e-6;
		old_uv = prev_valid ? (prev_clip.xy / max(prev_clip.w, 1e-6) * 0.5 + 0.5) : vec2(-1.0);
	}
	if (!prev_valid || any(lessThan(old_uv, vec2(0.0))) || any(greaterThan(old_uv, vec2(1.0)))) {
		result = vec4(cur_bg);
		near_result = vec4(cur_fg);
		return;
	}
	vec2 prev_half_f = vec2(max(tparams.prev_eff_half, ivec2(1)));
	vec2 hist_uv = clamp(old_uv * prev_half_f, vec2(0.5), prev_half_f - 0.5) / vec2(textureSize(bg_history, 0));
	vec2 exp_rg = texelFetch(pre_exposure_tex, ivec2(0), 0).rg;
	half exp_ratio = half(clamp(exp_rg.x / max(exp_rg.y, 1e-6), 0.125, 8.0));
	half motion_px = half(min(length((old_uv - uv) * vec2(eff_half)), 100.0));
	half alpha = mix(half(0.25), half(0.70), smoothstep(half(0.0), half(2.0), motion_px));

	if (cur_bg.a > half(0.5)) {
		hvec4 hbg = hvec4(textureLod(bg_history, hist_uv, 0.0));
		if (hbg.a > half(0.5)) {
			hvec3 cur_c = safe_hdr(cur_bg.rgb);
			hvec3 lo = min(bg_min, cur_c);
			hvec3 hi = max(bg_max, cur_c);
			hvec3 pad_box = max((hi - lo) * half(0.08), hvec3(1e-4));
			hvec3 hbg_c = clamp(safe_hdr(hbg.rgb) * exp_ratio, max(lo - pad_box, hvec3(0.0)), hi + pad_box);
			cur_bg = hvec4(mix(hbg_c, cur_c, alpha), half(1.0));
		}
	}

	hvec4 hfg = hvec4(textureLod(fg_history, hist_uv, 0.0));
	half hfg_a = clamp(isnan(hfg.a) ? half(0.0) : hfg.a, half(0.0), half(1.0));
	if (max(cur_fg.a, hfg_a) > half(1e-4)) {
		hvec4 cur_f = hvec4(safe_hdr(cur_fg.rgb), clamp(cur_fg.a, half(0.0), half(1.0)));
		hvec4 lo_f = min(fg_min, cur_f);
		hvec4 hi_f = max(fg_max, cur_f);
		hvec4 pad_f = max((hi_f - lo_f) * half(0.08), hvec4(1e-4));
		hvec4 hfg_c = clamp(hvec4(safe_hdr(hfg.rgb) * exp_ratio, hfg_a), max(lo_f - pad_f, hvec4(0.0)), hi_f + pad_f);
		cur_fg = mix(hfg_c, cur_f, alpha);
	}
#endif
	result = vec4(cur_bg);
	near_result = vec4(cur_fg);
}
#else
layout(set = 0, binding = 2) uniform sampler2D circles;

void main() {
	half coc = half(texelFetch(circles, ivec2(gl_FragCoord.xy), 0).r);
	vec2 half_pos = clamp(gl_FragCoord.xy * 0.5, vec2(0.5), vec2(sz.eff_half) - 0.5);
	vec2 uv = half_pos / vec2(textureSize(background, 0));
	hvec4 fg = hvec4(textureLod(foreground, uv, 0.0));
	half fg_a = clamp(fg.a, half(0.0), half(1.0));
	// When |coc| <= 0.5, both far_blend and fg_defocus are identically 0.0 -> skip background fetch (bit-exact!).
	if (abs(coc) <= half(0.5)) {
		if (fg_a <= half(1e-4)) {
			discard;
		}
		result = vec4(vec3(fg.rgb), float(fg_a));
		return;
	}
	hvec4 bg = hvec4(textureLod(background, uv, 0.0));
	half far_blend = smoothstep(half(0.5), half(2.0), coc);
	half fg_defocus = smoothstep(half(0.5), half(2.0), -coc);
	// A wide occluder can hide every background tap. Extend its blurred
	// color there instead of blending the sharp silhouette back into view.
	hvec3 behind = bg.a >= half(1e-4) ? bg.rgb / bg.a : fg.rgb / max(fg.a, half(1e-4));
	half behind_w = max(far_blend * step(half(1e-4), bg.a), fg_defocus * step(half(1e-4), max(bg.a, fg.a)));
	// Fully defocused receivers output alpha one. Source-over retains sharp
	// scene color in focus and the attachment write mask preserves scene alpha.
	result = vec4(vec3(fg.rgb) + float(half(1.0) - fg_a) * vec3(behind) * float(behind_w), float(fg_a + (half(1.0) - fg_a) * behind_w));
}
#endif
