#[compute]
#version 450
#VERSION_DEFINES

layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 0) uniform sampler2D src;
layout(set = 0, binding = 1) uniform sampler2D scatter;
layout(set = 0, binding = 2) uniform sampler2DArray u_exposure;
layout(set = 0, binding = 3, rgba16f) uniform writeonly image2D dst;
layout(push_constant, std430) uniform Params {
	int mode, eye;
	float scale, threshold;
	ivec2 axis;
	float sigma;
	int working_acescg;
} params;

const int EXTRACT = 0, BLUR = 1, DOWNSAMPLE = 2, COMBINE = 3;

void main() {
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	ivec2 size = imageSize(dst);
	if (any(greaterThanEqual(p, size))) return;
	vec2 uv = (vec2(p) + 0.5) / vec2(size);
	vec3 c = vec3(0.0);
	if (params.mode == EXTRACT) {
		vec2 step_uv = 0.5 / vec2(textureSize(src, 0));
		for (int y = -1; y <= 1; y += 2) {
			for (int x = -1; x <= 1; x += 2) {
				c += textureLod(src, uv + vec2(x, y) * step_uv, 0.0).rgb;
			}
		}
		vec2 adapt = texelFetch(u_exposure, ivec3(0, 0, params.eye), 0).ag;
		c *= 0.25 * params.scale * adapt.x / adapt.y;
		const vec3 luma = params.working_acescg != 0 ? vec3(0.2722287, 0.6740818, 0.0536895) : vec3(0.2126, 0.7152, 0.0722);
		float Y = dot(c, luma);
		c = max(c - params.threshold, vec3(0.0)) * smoothstep(0.2, 2.0, Y);
	} else if (params.mode == BLUR) {
		float sum = 0.0;
		for (int i = -4; i <= 4; ++i) {
			float t = float(i) / params.sigma;
			float w = exp(-0.5 * t * t);
			c += w * texelFetch(src, clamp(p + params.axis * i, ivec2(0), size - 1), 0).rgb;
			sum += w;
		}
		c /= sum;
	} else if (params.mode == DOWNSAMPLE) {
		c = textureLod(src, uv, 0.0).rgb;
	} else if (params.mode == COMBINE) {
		c = 0.65 * texelFetch(src, p, 0).rgb + 0.35 * textureLod(scatter, uv, 0.0).rgb;
		c *= vec3(1.0, 0.21, 0.025);
	}
	imageStore(dst, p, vec4(min(c, vec3(65504.0)), 1.0));
}
