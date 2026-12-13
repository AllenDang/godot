#[compute]
#version 450
#VERSION_DEFINES

layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;
layout(set = 0, binding = 0) uniform sampler2DArray integrals;
layout(set = 0, binding = 1, rgba16f) uniform writeonly image2DArray filtered;
layout(push_constant, std430) uniform Filter {
	ivec2 axis;
} pc;

void main() {
	ivec3 p = ivec3(gl_GlobalInvocationID);
	ivec3 size = imageSize(filtered);
	if (any(greaterThanEqual(p, size))) return;

	vec4 center = texelFetch(integrals, p, 0);
	if (center.a <= 0.0) {
		imageStore(filtered, p, vec4(0.0));
		return;
	}

	// All four cumulative layers use the same guide and weights. Keep the
	// original exit distance for truncation against the full-resolution receiver.
	const float kernel[4] = float[](8.0, 7.0, 4.0, 1.0);
	vec3 sum = center.rgb * kernel[0];
	float total = kernel[0];
	float inv_range = 1.0 / (0.12 + 0.10 * center.a);
	for (int i = -3; i <= 3; ++i) {
		if (i == 0) continue;
		ivec2 q = clamp(p.xy + pc.axis * i, ivec2(0), size.xy - 1);
		vec4 tap = texelFetch(integrals, ivec3(q, p.z), 0);
		if (tap.a <= 0.0) continue;
		float delta = abs(tap.a - center.a) * inv_range;
		float range_weight = max(0.0, 1.0 - delta * delta);
		float weight = kernel[abs(i)] * range_weight * range_weight;
		sum += tap.rgb * weight;
		total += weight;
	}
	imageStore(filtered, p, vec4(sum / total, center.a));
}
