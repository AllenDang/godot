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

vec3 safe_hdr(vec3 c) {
	return clamp(mix(c, vec3(0.0), isnan(c)), vec3(0.0), vec3(65000.0));
}
#endif

void main() {
	ivec2 p = ivec2(gl_FragCoord.xy);
#ifdef TEMPORAL_DOF
	ivec2 eff_half = tparams.eff_half;
#else
	ivec2 eff_half = sz.eff_half;
#endif
	ivec2 last = eff_half - 1;
	float center = texelFetch(background, p, 0).a;
	vec4 bg = vec4(0.0), fg = vec4(0.0);
#ifdef TEMPORAL_DOF
	vec3 bg_min = vec3(65000.0), bg_max = vec3(0.0);
	vec4 fg_min = vec4(65000.0), fg_max = vec4(0.0);
#endif
	for (int y = -1; y <= 1; ++y) {
		for (int x = -1; x <= 1; ++x) {
			ivec2 q = clamp(p + ivec2(x, y), ivec2(0), last);
			float w = float((2 - abs(x)) * (2 - abs(y))) / 16.0;
			vec4 s = texelFetch(background, q, 0);
			float gate = 1.0 - smoothstep(0.5, 2.0, abs(center - s.a));
			if (s.a > 0.25) {
				bg += vec4(s.rgb, 1.0) * (w * gate);
#ifdef TEMPORAL_DOF
				if (gate > 0.1) {
					vec3 sr = safe_hdr(s.rgb);
					bg_min = min(bg_min, sr);
					bg_max = max(bg_max, sr);
				}
#endif
			}
			vec4 fs = texelFetch(foreground, q, 0);
			fg += fs * w;
#ifdef TEMPORAL_DOF
			vec4 fs_safe = vec4(safe_hdr(fs.rgb), clamp(isnan(fs.a) ? 0.0 : fs.a, 0.0, 1.0));
			fg_min = min(fg_min, fs_safe);
			fg_max = max(fg_max, fs_safe);
#endif
		}
	}
	// Carry validity through upsampling. A zero-weight neighbor must never
	// contribute black across a silhouette.
	vec4 cur_bg = bg.a > 0.0 ? vec4(bg.rgb / bg.a, 1.0) : vec4(0.0);
	vec4 cur_fg = fg;
#ifdef TEMPORAL_DOF
	if ((tparams.flags & 1u) != 0u) {
		result = cur_bg;
		near_result = cur_fg;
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
		result = cur_bg;
		near_result = cur_fg;
		return;
	}
	vec2 prev_half_f = vec2(max(tparams.prev_eff_half, ivec2(1)));
	vec2 hist_uv = clamp(old_uv * prev_half_f, vec2(0.5), prev_half_f - 0.5) / vec2(textureSize(bg_history, 0));
	vec2 exp_rg = texelFetch(pre_exposure_tex, ivec2(0), 0).rg;
	float exp_ratio = clamp(exp_rg.x / max(exp_rg.y, 1e-6), 0.125, 8.0);
	float motion_px = length((old_uv - uv) * vec2(eff_half));
	float alpha = mix(0.25, 0.70, smoothstep(0.0, 2.0, motion_px));

	vec4 hbg = textureLod(bg_history, hist_uv, 0.0);
	if (cur_bg.a > 0.5 && hbg.a > 0.5) {
		vec3 cur_c = safe_hdr(cur_bg.rgb);
		vec3 lo = min(bg_min, cur_c);
		vec3 hi = max(bg_max, cur_c);
		vec3 pad_box = max((hi - lo) * 0.08, vec3(1e-4));
		vec3 hbg_c = clamp(safe_hdr(hbg.rgb) * exp_ratio, max(lo - pad_box, vec3(0.0)), hi + pad_box);
		cur_bg = vec4(mix(hbg_c, cur_c, alpha), 1.0);
	}

	vec4 hfg = textureLod(fg_history, hist_uv, 0.0);
	float hfg_a = clamp(isnan(hfg.a) ? 0.0 : hfg.a, 0.0, 1.0);
	if (max(cur_fg.a, hfg_a) > 1e-4) {
		vec4 cur_f = vec4(safe_hdr(cur_fg.rgb), clamp(cur_fg.a, 0.0, 1.0));
		vec4 lo_f = min(fg_min, cur_f);
		vec4 hi_f = max(fg_max, cur_f);
		vec4 pad_f = max((hi_f - lo_f) * 0.08, vec4(1e-4));
		vec4 hfg_c = clamp(vec4(safe_hdr(hfg.rgb) * exp_ratio, hfg_a), max(lo_f - pad_f, vec4(0.0)), hi_f + pad_f);
		cur_fg = mix(hfg_c, cur_f, alpha);
	}
#endif
	result = cur_bg;
	near_result = cur_fg;
}
#else
layout(set = 0, binding = 2) uniform sampler2D circles;

void main() {
	float coc = texelFetch(circles, ivec2(gl_FragCoord.xy), 0).r;
	vec2 half_pos = clamp(gl_FragCoord.xy * 0.5, vec2(0.5), vec2(sz.eff_half) - 0.5);
	vec2 uv = half_pos / vec2(textureSize(background, 0));
	vec4 bg = textureLod(background, uv, 0.0);
	vec4 fg = textureLod(foreground, uv, 0.0);
	float far_blend = smoothstep(0.5, 2.0, coc);
	float fg_defocus = smoothstep(0.5, 2.0, -coc);
	// A wide occluder can hide every background tap. Extend its blurred
	// color there instead of blending the sharp silhouette back into view.
	vec3 behind = bg.a >= 1e-5 ? bg.rgb / bg.a : fg.rgb / max(fg.a, 1e-5);
	float behind_w = max(far_blend * step(1e-5, bg.a), fg_defocus * step(1e-5, max(bg.a, fg.a)));
	// Fully defocused receivers output alpha one. Source-over retains sharp
	// scene color in focus and the attachment write mask preserves scene alpha.
	float fg_a = clamp(fg.a, 0.0, 1.0);
	result = vec4(fg.rgb, fg_a) + (1.0 - fg_a) * vec4(behind, 1.0) * behind_w;
}
#endif
