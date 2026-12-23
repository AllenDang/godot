#[vertex]
#version 450
#VERSION_DEFINES
void main() {
	vec2 pos;
	if (gl_VertexIndex == 0) {
		pos = vec2(-1.0, -1.0);
	} else if (gl_VertexIndex == 1) {
		pos = vec2(-1.0, 3.0);
	} else {
		pos = vec2(3.0, -1.0);
	}
	gl_Position = vec4(pos, 0.0, 1.0);
}

#[fragment]
#version 450
#VERSION_DEFINES
#include "../half_inc.glsl"

#define TEMPORAL_HISTORY
#include "temporal_catmull_rom_inc.glsl"
#include "temporal_reconstruction_inc.glsl"

layout(set = 0, binding = 1) uniform sampler2D in_ycocg;
layout(set = 0, binding = 2) uniform sampler2D in_motion;
layout(location = 0) out vec4 out_history;

// Arm ASR Pass 2 (Sub-Pixel Lanczos Accumulation + Anti-Ringing Catmull-Rom History):
// AFBC/UBWC raster fragment FP16 upscaler (zero STORAGE_BIT / zero LDS/barrier overhead),
// separable exp2 weights, division-free shifted variance-guided YCoCg clipping, and 1-ULP-safe Catmull-Rom.
void main() {
	ivec2 dst = ivec2(gl_FragCoord.xy);
	ivec2 size = ivec2(params.render_size);
	ivec2 max_src = size - 1;

	highp vec2 uv = (vec2(dst) + 0.5) * params.inv_target_size;
	highp vec2 q = uv * params.render_size - params.jitter;
	ivec2 center = ivec2(floor(q));
	ivec2 base = ivec2(floor(q - 0.5));
	ivec2 c_ip = clamp(center, ivec2(0), max_src);

	// Separable exponential factors in vector registers (12 scalar exp2 instead of 18 exp).
	ivec3 cx = clamp(ivec3(center.x - 1, center.x, center.x + 1), ivec3(0), ivec3(max_src.x));
	ivec3 cy = clamp(ivec3(center.y - 1, center.y, center.y + 1), ivec3(0), ivec3(max_src.y));
	vec3 ddx = vec3(center.x - 1, center.x, center.x + 1) + 0.5 - q.x;
	vec3 ddy = vec3(center.y - 1, center.y, center.y + 1) + 0.5 - q.y;
	vec3 ddx2_f = ddx * ddx;
	vec3 ddy2_f = ddy * ddy;
	hvec3 dx2 = hvec3(ddx2_f);
	hvec3 dy2 = hvec3(ddy2_f);
	hvec3 wx_l = hvec3(exp2((-2.8 * 1.44269504089) * ddx2_f));
	hvec3 wy_l = hvec3(exp2((-2.8 * 1.44269504089) * ddy2_f));
	hvec3 wx_w = hvec3(exp2((-2.25 * 1.44269504089) * ddx2_f));
	hvec3 wy_w = hvec3(exp2((-2.25 * 1.44269504089) * ddy2_f));

	// Fetch center once (9 total in_ycocg taps, zero duplicate center fetch, zero delta at center).
	hvec3 y_center = hvec3(texelFetch(in_ycocg, c_ip, 0).rgb);
	half c_r2 = dx2.y + dy2.y;
	half c_t = clamp(half(1.0) - c_r2 * half(0.64), half(0.0), half(1.0));
	half c_karis = half(1.0) / (half(1.0) + half(1.25) * max(y_center.x, half(0.0)));
	half mass = (c_t * c_t) * (wx_l.y * wy_l.y) * c_karis;
	hvec3 sum = mass * y_center;
	hvec3 low = y_center;
	hvec3 high = y_center;
	half weight = wx_w.y * wy_w.y;
	hvec3 dy_sum = hvec3(0.0);
	hvec3 dy2_sum = hvec3(0.0);

	for (int j = 0; j < 3; ++j) {
		int ty = center.y + j - 1;
		bool central_y = (ty >= base.y) && (ty <= base.y + 1);
		half dy2_j = (j == 0) ? dy2.x : ((j == 1) ? dy2.y : dy2.z);
		half wyl_j = (j == 0) ? wy_l.x : ((j == 1) ? wy_l.y : wy_l.z);
		half wyw_j = (j == 0) ? wy_w.x : ((j == 1) ? wy_w.y : wy_w.z);
		int cy_j = (j == 0) ? cy.x : ((j == 1) ? cy.y : cy.z);
		for (int i = 0; i < 3; ++i) {
			if (i == 1 && j == 1) {
				continue;
			}
			int tx = center.x + i - 1;
			int cx_i = (i == 0) ? cx.x : ((i == 1) ? cx.y : cx.z);
			half dx2_i = (i == 0) ? dx2.x : ((i == 1) ? dx2.y : dx2.z);
			half wxl_i = (i == 0) ? wx_l.x : ((i == 1) ? wx_l.y : wx_l.z);
			half wxw_i = (i == 0) ? wx_w.x : ((i == 1) ? wx_w.y : wx_w.z);

			hvec3 y = hvec3(texelFetch(in_ycocg, ivec2(cx_i, cy_j), 0).rgb);
			half karis = half(1.0) / (half(1.0) + half(1.25) * max(y.x, half(0.0)));
			half r2 = dx2_i + dy2_j;
			half t = clamp(half(1.0) - r2 * half(0.64), half(0.0), half(1.0));
			half lanc = (t * t) * (wxl_i * wyl_j) * karis;
			sum += lanc * y;
			mass += lanc;
			if (central_y && tx >= base.x && tx <= base.x + 1) {
				low = min(low, y);
				high = max(high, y);
			}
			half w = (r2 <= half(2.25)) ? (wxw_i * wyw_j) : half(0.0);
			hvec3 delta = y - y_center;
			weight += w;
			dy_sum += w * delta;
			dy2_sum += w * (delta * delta);
		}
	}

	hvec3 current = clamp(sum / max(mass, half(1e-5)), low, high);
	half inv_w = half(1.0) / max(weight, half(1e-5));
	hvec3 d_mean = dy_sum * inv_w;
	hvec3 mu = y_center + d_mean;
	hvec3 sigma = sqrt(max(dy2_sum * inv_w - d_mean * d_mean, hvec3(0.0)));

	vec4 mv = texelFetch(in_motion, c_ip, 0);
	highp vec2 old_uv = uv + mv.xy;
	half confidence = half(clamp(mv.z, 0.0, 1.0));
	half reactive_w = half(clamp(mv.w, 0.0, 1.0));

	half speed = half(min(length(mv.xy * params.target_size), 100.0));
	half gamma = mix(half(1.30), half(0.82), smoothstep(half(0.0), half(1.5), speed)) * mix(half(1.0), half(0.72), reactive_w);
	half d_min = half(clamp(length(floor(q) + 0.5 - q), 0.0, 0.75));
	half proximity = mix(half(0.28), half(1.0), exp2(half(-3.5 * 1.44269504089) * d_min * d_min));
	half alpha_min = mix(half(0.045), half(0.14), reactive_w);

	out_history = accumulate_history_h(old_uv, current, mu, gamma * sigma, confidence, alpha_min, proximity);
}
