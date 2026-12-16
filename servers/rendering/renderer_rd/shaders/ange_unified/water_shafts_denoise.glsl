#[compute]
#version 450
#VERSION_DEFINES

layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;
layout(set = 0, binding = 0) uniform sampler2DArray integrals;
layout(set = 0, binding = 1, rgba16f) uniform writeonly image2DArray filtered;
layout(push_constant, std430) uniform Filter {
	ivec2 axis;
	ivec2 size;
} pc;

void main() {
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	ivec2 size = pc.size;
	if (any(greaterThanEqual(p, size))) return;

	// Trace writes the same exit distance to all four layers. Both filter
	// passes preserve it for truncation against the full-resolution receiver.
	vec4 center = texelFetch(integrals, ivec3(p, 0), 0);
	if (center.a <= 0.0) {
		for (int layer = 0; layer < 4; ++layer) {
			imageStore(filtered, ivec3(p, layer), vec4(0.0));
		}
		return;
	}

	const float kernel[4] = float[](8.0, 7.0, 4.0, 1.0);
	vec3 sum0 = center.rgb * kernel[0];
	vec3 sum1 = texelFetch(integrals, ivec3(p, 1), 0).rgb * kernel[0];
	vec3 sum2 = texelFetch(integrals, ivec3(p, 2), 0).rgb * kernel[0];
	vec3 sum3 = texelFetch(integrals, ivec3(p, 3), 0).rgb * kernel[0];
	float total = kernel[0];
	float inv_range = 1.0 / (0.12 + 0.10 * center.a);
	for (int i = -3; i <= 3; ++i) {
		if (i == 0) continue;
		ivec2 q = clamp(p + pc.axis * i, ivec2(0), size - 1);
		vec4 tap = texelFetch(integrals, ivec3(q, 0), 0);
		if (tap.a <= 0.0) continue;
		float delta = abs(tap.a - center.a) * inv_range;
		float range_weight = max(0.0, 1.0 - delta * delta);
		if (range_weight == 0.0) continue;
		float weight = kernel[abs(i)] * range_weight * range_weight;
		sum0 += tap.rgb * weight;
		sum1 += texelFetch(integrals, ivec3(q, 1), 0).rgb * weight;
		sum2 += texelFetch(integrals, ivec3(q, 2), 0).rgb * weight;
		sum3 += texelFetch(integrals, ivec3(q, 3), 0).rgb * weight;
		total += weight;
	}
	imageStore(filtered, ivec3(p, 0), vec4(sum0 / total, center.a));
	imageStore(filtered, ivec3(p, 1), vec4(sum1 / total, center.a));
	imageStore(filtered, ivec3(p, 2), vec4(sum2 / total, center.a));
	imageStore(filtered, ivec3(p, 3), vec4(sum3 / total, center.a));
}
