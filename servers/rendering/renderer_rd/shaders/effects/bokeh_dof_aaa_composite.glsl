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
layout(push_constant, std430) uniform SizePush {
	ivec2 eff_half;
	ivec2 eff_tiles;
} sz;
layout(set = 0, binding = 0) uniform sampler2D background;
layout(set = 0, binding = 1) uniform sampler2D foreground;
layout(location = 0) out vec4 result;

#ifdef FLOOD_FILL
layout(location = 1) out vec4 near_result;

void main() {
	ivec2 p = ivec2(gl_FragCoord.xy);
	ivec2 last = sz.eff_half - 1;
	float center = texelFetch(background, p, 0).a;
	vec4 bg = vec4(0.0), fg = vec4(0.0);
	for (int y = -1; y <= 1; ++y) {
		for (int x = -1; x <= 1; ++x) {
			ivec2 q = clamp(p + ivec2(x, y), ivec2(0), last);
			float w = float((2 - abs(x)) * (2 - abs(y))) / 16.0;
			vec4 s = texelFetch(background, q, 0);
			float gate = 1.0 - smoothstep(0.5, 2.0, abs(center - s.a));
			if (s.a > 0.25) {
				bg += vec4(s.rgb, 1.0) * (w * gate);
			}
			fg += texelFetch(foreground, q, 0) * w;
		}
	}
	// Carry validity through upsampling. A zero-weight neighbor must never
	// contribute black across a silhouette.
	result = bg.a > 0.0 ? vec4(bg.rgb / bg.a, 1.0) : vec4(0.0);
	near_result = fg;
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
