#[compute]
#version 450
#VERSION_DEFINES
#include "unified_params_inc.glsl"
#define WATER_RAY_COMPUTE
#include "../environment/water_view_inc.glsl"

// One group per immersed view. Intersect the same two triangles per 0.5 m
// clipmap cell, including horizontal FFT displacement, instead of evaluating
// height at an undisplaced point. No texture readback or frame of latency.
layout(local_size_x = 32) in;
layout(set = 0, binding = 0, std140) uniform View {
	AngeUnifiedParams water;
};
layout(set = 0, binding = 1) uniform sampler2DArray fft;
layout(set = 0, binding = 2) uniform sampler2D bed;
layout(set = 0, binding = 3) uniform sampler2D wake;
layout(set = 0, binding = 4, std430) writeonly buffer OutputProfile {
	float result[32];
	vec4 control;
};
layout(push_constant, std430) uniform Push {
	vec4 endpoints;
	vec4 domain;
	vec4 wake_params;
	vec2 eye;
	float time;
	int layers;
}
pc;

vec2 bed_uv(vec2 xz) {
	vec2 size = vec2(textureSize(bed, 0));
	return ((xz / pc.domain.zw + .5) * (size - 1.) + .5) / size;
}
float wake_height(vec2 xz) {
	vec2 d = abs(xz + pc.domain.xy - pc.wake_params.xy - 32.);
	return (1. - smoothstep(30., 32., max(d.x, d.y))) * pc.wake_params.z *
			textureLod(wake, (xz + pc.domain.xy) / 64., 0.).r;
}
vec3 gerstner(vec2 p, vec4 band, float phase) {
	float k = 6.28318530718 / (water.water_profile_control.z * band.z);
	float a = dot(p, band.xy) * k - sqrt(9.81 * k) * pc.time + phase;
	return vec3(.45 * band.x * cos(a), sin(a), .45 * band.y * cos(a)) * band.w * water.water_profile_control.y;
}
vec3 ocean_vertex(vec2 p) {
	vec2 uv = bed_uv(p);
	float depth = textureLod(bed, uv, 0.).r;
	float weight = smoothstep(0., 1.5, depth);
	vec3 delta = vec3(0.);
	if (pc.layers > 0) {
		vec2 step_uv = 1. / vec2(textureSize(bed, 0));
		vec2 grad = vec2(textureLod(bed, uv + vec2(step_uv.x, 0), 0.).r - textureLod(bed, uv - vec2(step_uv.x, 0), 0.).r,
							textureLod(bed, uv + vec2(0, step_uv.y), 0.).r - textureLod(bed, uv - vec2(0, step_uv.y), 0.).r) /
				(2. * step_uv * pc.domain.zw);
		float shoal = (1. - smoothstep(.35, 5., depth)) * smoothstep(.005, .15, length(grad));
		vec2 q = p + grad / max(length(grad), .01) * (shoal * (depth - 2.6) * .48);
		const vec3 periods = vec3(217., 37., 6.3);
		for (int i = 0; i < pc.layers; ++i) {
			float scale = weight * (i == 0 ? smoothstep(.1, 3.5, depth) : 1. + .26 * shoal);
			delta += textureLod(fft, vec3(q / periods[i], float(i)), 0.).xyz * scale * (i == 2 ? .22 : 1.);
		}
	} else {
		delta = weight * (gerstner(p, vec4(.6, -.8, .43, .15), 3.1) + gerstner(p, vec4(.8, .6, 1., 1.), 0.) + gerstner(p, vec4(-.28, .96, .67, .48), 1.7) + gerstner(p, vec4(-.96, -.28, .31, .12), 4.3));
	}
	delta.xz *= smoothstep(0., .3, textureLod(bed, bed_uv(p + delta.xz), 0.).r);
	float dst = max(0., textureLod(bed, bed_uv(p + delta.xz), 0.).r);
	float excess = max(abs(delta.y) - 1.55, 0.);
	delta.y -= sign(delta.y) * excess * excess / (.45 + excess);
	delta.y = clamp(delta.y, -.90 * dst, .72 * dst) + weight * wake_height(p + delta.xz);
	return vec3(p.x, 0., p.y) + delta;
}
shared vec3 patch_points[81];
shared float residuals[32];
float area2(vec2 a, vec2 b) {
	return a.x * b.y - a.y * b.x;
}
void main() {
	int lane = int(gl_LocalInvocationIndex);
	vec2 p = mix(pc.endpoints.xy, pc.endpoints.zw, float(lane) / 31.) - pc.domain.xy;
	float height = 0.;
	if (pc.domain.z > 0.) {
		vec2 focus = clamp(pc.eye - pc.domain.xy, -.5 * pc.domain.zw, .5 * pc.domain.zw);
		for (int j = lane; j < 81; j += 32) {
			patch_points[j] = ocean_vertex(focus + .5 * (vec2(j % 9, j / 9) - 4.));
		}
		barrier();
		float best = -1e20;
		for (int k = 0; k < 128; ++k) {
			int i = (k / 16) * 9 + ((k / 2) % 8);
			int a = (k & 1) == 0 ? i : i + 10;
			vec3 v = patch_points[a];
			vec3 b = patch_points[i + 1] - v, c = patch_points[i + 9] - v;
			float det = area2(b.xz, c.xz);
			if (abs(det) < 1e-7) {
				continue;
			}
			vec2 e = p - v.xz;
			vec2 f = vec2(area2(e, c.xz), area2(b.xz, e)) / det;
			float margin = min(min(f.x, f.y), 1. - f.x - f.y);
			if (margin > best) {
				best = margin;
				height = v.y + dot(clamp(f, 0., 1.), vec2(b.y, c.y));
				if (best >= 0.) {
					break;
				}
			}
		}
	} else {
		height = smoothstep(0., 1.5, water.water_profile_control.w) *
				(gerstner(p, vec4(.6, -.8, .43, .15), 3.1).y + wake_height(p));
	}
	float residual = water.water_near_profile[lane >> 2][lane & 3] - height;
	result[lane] = residual;
	residuals[lane] = residual;
	barrier();
	// After projection, amplitude and wavelength are dead. Publish the exact
	// displaced bounds once for the tile and forward passes, without readback.
	if (lane == 0) {
		float c_min = min(min(water.waterline.x, water.waterline.y), min(water.waterline.z, water.waterline.w));
		float c_max = max(max(water.waterline.x, water.waterline.y), max(water.waterline.z, water.waterline.w));
		float p_min = residuals[0];
		float p_max = residuals[0];
		for (int i = 1; i < 32; ++i) {
			float r = residuals[i];
			p_min = min(p_min, r);
			p_max = max(p_max, r);
		}
		vec2 bounds = vec2(c_min + p_min - 0.005, c_max + p_max + 0.005);
		control = vec4(water.water_profile_control.x, bounds, water.water_profile_control.w);
	}
}
