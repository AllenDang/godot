#[compute]
#version 450
#VERSION_DEFINES

layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 0) uniform sampler2D src;
layout(set = 0, binding = 1) uniform sampler2DArray u_exposure;
layout(set = 0, binding = 2, rgba16f) uniform writeonly image2D dst;
layout(push_constant, std430) uniform Params {
	int eye;
	float scale, threshold;
} params;

void main() {
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	ivec2 size = imageSize(dst);
	if (any(greaterThanEqual(p, size))) return;
	vec2 uv = (vec2(p) + 0.5) / vec2(size);
	vec2 pixel = 1.0 / vec2(textureSize(src, 0));
	vec3 c = vec3(0.0);
	for (int y = 0; y < 4; ++y) {
		for (int x = 0; x < 4; ++x) {
			c += textureLod(src, uv + (vec2(x, y) - 1.5) * pixel, 0.0).rgb;
		}
	}
	vec2 adapt = texelFetch(u_exposure, ivec3(0, 0, params.eye), 0).ag;
	c *= params.scale * adapt.x / (16.0 * adapt.y);
	float peak = max(c.r, max(c.g, c.b));
	float knee = max(0.5 * params.threshold, 0.25);
	vec3 bright = min(c * smoothstep(params.threshold, params.threshold + knee, peak), vec3(32.0));
	vec2 edge = min(uv, 1.0 - uv);
	imageStore(dst, p, vec4(bright * smoothstep(0.0, 0.12, min(edge.x, edge.y)), 1.0));
}
