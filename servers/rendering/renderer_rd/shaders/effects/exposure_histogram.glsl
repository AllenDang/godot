#[compute]
#version 450
#VERSION_DEFINES
layout(local_size_x = 16, local_size_y = 16) in;
layout(set = 0, binding = 0, std430) buffer Histogram {
	uint count[64];
	uint fraction[64];
};
layout(set = 0, binding = 1) uniform sampler2D analysis;
layout(set = 0, binding = 2) uniform sampler2D previous;
layout(rgba32f, set = 0, binding = 3) uniform writeonly image2D result;
#ifdef RESOLVE
layout(r16f, set = 0, binding = 4) uniform writeonly image2D native_exposure;
#endif
layout(push_constant, std430) uniform Settings {
	float min_ev, max_ev, speed, dt;
	float compensation;
	uint snap;
	uint metering_mode;
	float highlight_headroom_ev, deadband_ev;
	float _pad0, _pad1, _pad2;
}
meter;
shared uint mass[64];
shared uint offsets[64];
void main() {
	uint lane = gl_LocalInvocationIndex;
#ifdef RESOLVE
	if (lane != 0u) {
		return;
	}
	float N = 0.0;
	for (int i = 0; i < 64; i++) {
		N += float(count[i]);
	}
	float ev_985 = -16.0;
	float cursor = 0.0, sum = 0.0, accepted = 0.0;
	for (int i = 0; i < 64; i++) {
		float n = float(count[i]);
		float keep = max(0.0, min(cursor + n, .95 * N) - max(cursor, .50 * N));
		if (keep > 0.0) {
			sum += keep * (-16.0 + (float(i) + float(fraction[i]) / (15.0 * n)) * (40.0 / 64.0));
			accepted += keep;
		}
		if (cursor < 0.985 * N && cursor + n >= 0.985 * N) {
			float bin_frac = clamp((0.985 * N - cursor) / n, 0.0, 1.0);
			ev_985 = -16.0 + (float(i) + bin_frac) * (40.0 / 64.0);
		}
		cursor += n;
	}
	vec4 history = texelFetch(previous, ivec2(0), 0);
	// On a snap frame with zero accepted luminance samples (e.g., blank transition frame during
	// world reload), fall back to neutral EV100 (~log2(144.0) => E = 1.0 * compensation) instead
	// of min_ev (-10.0 => P = 256.0 solid whiteout blowout).
	float neutral_ev = clamp(log2(144.0), meter.min_ev, meter.max_ev);
	float target = meter.snap != 0u ? neutral_ev : history.b;
	if (accepted > 0.0) {
		float target_key = sum / accepted;
		// Larger EV100 means less exposure.
		float ev_ceil = ev_985 - meter.highlight_headroom_ev;
		target = max(target_key, ev_ceil);
	}
	target = clamp(target, meter.min_ev, meter.max_ev);
	if (meter.snap == 0u && abs(target - history.b) < meter.deadband_ev) {
		target = history.b;
	}
	float rate = meter.speed * (target > history.b ? 3.0 : 1.0);
	float ev = meter.snap != 0u ? target : mix(history.b, target, 1.0 - exp(-meter.dt * rate));
	float E = 144.0 * exp2(-ev) * meter.compensation;
	// The next frame shades with P. This frame shaded with history.r.
	// Round once so scene shading, FS history and the R16F MetalFX input agree.
	float P = unpackHalf2x16(packHalf2x16(vec2(clamp(E, 1.0 / 256.0, 256.0), 0.0))).x;
	imageStore(result, ivec2(0), vec4(P, history.r, ev, E));
	imageStore(native_exposure, ivec2(0), vec4(P));
#else
	if (lane < 64u) {
		mass[lane] = 0u;
		offsets[lane] = 0u;
	}
	barrier();
	ivec2 pixel = ivec2(gl_GlobalInvocationID.xy), size = textureSize(analysis, 0);
	if (all(lessThan(pixel, size))) {
		vec4 sample_value = texelFetch(analysis, pixel, 0);
		float L = max(max(sample_value.r, sample_value.g), sample_value.b);
		if (L > 0.0) {
			float b = clamp(((sample_value.a + log2(800.0)) + 16.0) * (64.0 / 40.0), 0.0, 64.0);
			uint i = min(uint(b), 63u);
			vec2 uv = (vec2(pixel) + 0.5) / vec2(size);
			vec2 d = uv - vec2(0.5);
			// Bound both the mass and the four-bit fractional EV accumulator.
			uint max_weight = clamp((0xffffffffu / 15u) / max(uint(size.x) * uint(size.y), 1u), 1u, 8u);
			uint w;
			if (meter.metering_mode == 1u) {
				float r = length(d * vec2(float(size.x) / max(float(size.y), 1.0), 1.0));
				float wf = 1.0 - smoothstep(0.10, 0.14, r);
				w = uint(round(float(max_weight) * wf));
			} else if (meter.metering_mode == 2u) {
				// Analysis row zero is at the top, as in blur_raster.
				float sky_atten = mix(0.35, 1.0, smoothstep(0.20, 0.30, uv.y));
				float center_bias = 0.80 + 0.20 * exp(-dot(d, d) / (2.0 * 0.45 * 0.45));
				w = max(1u, uint(round(float(max_weight) * sky_atten * center_bias)));
			} else {
				float wf = 0.2 + 0.8 * exp(-dot(d, d) / (2.0 * 0.35 * 0.35));
				w = max(1u, uint(round(float(max_weight) * wf)));
			}
			if (w != 0u) {
				atomicAdd(mass[i], w);
				atomicAdd(offsets[i], w * uint(round(15.0 * (b - float(i)))));
			}
		}
	}
	barrier();
	if (lane < 64u && mass[lane] != 0u) {
		atomicAdd(count[lane], mass[lane]);
		atomicAdd(fraction[lane], offsets[lane]);
	}
#endif
}
