#[compute]
#version 450
#VERSION_DEFINES

layout(push_constant, std430) uniform Meter {
	float min_y, max_y, adjustment, multiplier;
	float low, high;
} meter;
layout(set = 0, binding = 0, std430) buffer Histogram {
	uint counts[64];
	uint offsets[64];
} bins;
layout(set = 0, binding = 1) uniform sampler2D source;

#ifndef RESOLVE_HISTOGRAM
layout(local_size_x = 16, local_size_y = 16) in;
shared uint counts[64];
shared uint offsets[64];

void main() {
	uint i = gl_LocalInvocationIndex;
	if (i < 64u) {
		counts[i] = 0u;
		offsets[i] = 0u;
	}
	barrier();
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	if (all(lessThan(p, textureSize(source, 0)))) {
		vec3 hdr = texelFetch(source, p, 0).rgb * meter.multiplier;
		float y = dot(hdr, vec3(0.2126, 0.7152, 0.0722));
		// Half-stop bins over [-20,12] EV. Store the first moment inside
		// each bin to avoid half-stop jumps in uniform skies during pans.
		float x = clamp(2.0 * log2(max(y, 1e-6)) + 40.0, 0.0, 63.999);
		uint b = uint(x);
		atomicAdd(counts[b], 1u);
		atomicAdd(offsets[b], uint(round(fract(x) * 63.0)));
	}
	barrier();
	if (i < 64u && counts[i] != 0u) {
		atomicAdd(bins.counts[i], counts[i]);
		atomicAdd(bins.offsets[i], offsets[i]);
	}
}
#else
layout(local_size_x = 1) in;
layout(set = 0, binding = 2, r32f) uniform writeonly image2D result;

void main() {
	float pixels = 0.0;
	for (int i = 0; i < 64; ++i) pixels += float(bins.counts[i]);
	vec2 limits = pixels * vec2(meter.low, meter.high);
	float cumulative = 0.0;
	float integral = 0.0;
	for (int i = 0; i < 64; ++i) {
		float count = float(bins.counts[i]);
		float retained = max(0.0, min(cumulative + count, limits.y) - max(cumulative, limits.x));
		float offset = float(bins.offsets[i]) / (63.0 * max(1.0, count));
		integral += retained * (0.5 * (float(i) + offset) - 20.0);
		cumulative += count;
	}
	float target = clamp(exp2(integral / (limits.y - limits.x)), meter.min_y, meter.max_y);
	float previous = texelFetch(source, ivec2(0), 0).r;
	float y = previous > 0.0 ? exp2(mix(log2(previous), log2(max(target, 1e-6)), meter.adjustment)) : target;
	imageStore(result, ivec2(0), vec4(y));
}
#endif
