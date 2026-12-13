#[compute]
#version 450
#VERSION_DEFINES

layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 0) uniform sampler2D src;
layout(set = 0, binding = 1) uniform sampler2D tail;
layout(set = 0, binding = 2, rgba16f) uniform writeonly image2D dst;
layout(push_constant, std430) uniform Params {
	int stride_px;
	float weight;
} params;

void main() {
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	ivec2 size = imageSize(dst);
	if (any(greaterThanEqual(p, size))) return;
	vec2 uv = (vec2(p) + 0.5) / vec2(size);
	vec3 c = vec3(0.0);
	if (params.stride_px == 0) {
		// The tail is already the mean of all coarser levels.
		c = mix(textureLod(tail, uv, 0.0).rgb, texelFetch(src, p, 0).rgb, params.weight);
	} else {
		// The first convolution samples centered 2x2 footprints of the previous level.
		float sum = 0.0;
		for (int i = -4; i <= 4; ++i) {
			float t = float(i) / 2.2;
			float w = exp(-0.5 * t * t);
			vec2 offset = vec2(i * params.stride_px, 0) / vec2(size);
			c += w * textureLod(src, uv + offset, 0.0).rgb;
			sum += w;
		}
		c /= sum;
	}
	imageStore(dst, p, vec4(c, 1.0));
}
