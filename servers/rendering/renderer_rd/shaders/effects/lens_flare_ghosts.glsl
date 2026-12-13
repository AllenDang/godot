#[compute]
#version 450
#VERSION_DEFINES

layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 0) uniform sampler2D src;
layout(set = 0, binding = 1, rgba16f) uniform writeonly image2D dst;
layout(push_constant, std430) uniform Params {
	float ghost_dispersion, halo_radius, aspect_ratio, cam_yaw;
	ivec2 axis;
} params;

const float T_GHOST[8] = float[](0.38, 0.62, 0.90, 1.25, 1.65, 2.15, -0.48, -0.82);
const vec3 COATING[4] = vec3[](vec3(0.8, 1.08, 1.12), vec3(1.1, 0.82, 1.08), vec3(1.1, 1.1, 0.8), vec3(1.0));

vec3 bounded(vec2 uv) {
	if (any(greaterThan(abs(uv - 0.5), vec2(0.5)))) return vec3(0.0);
	return textureLod(src, uv, 0.0).rgb;
}

vec3 dispersed(vec2 uv, float shift) {
	vec2 delta = normalize(uv - 0.5 + vec2(1e-6)) * shift;
	return vec3(bounded(uv - delta).r, bounded(uv).g, bounded(uv + delta).b);
}

vec3 reflections(vec2 uv) {
	vec2 d = 0.5 - uv;
	float scale = mix(0.65, 1.35, clamp(params.ghost_dispersion * 0.5, 0.0, 1.0));
	vec3 ghosts = vec3(0.0);
	for (int k = 0; k < 8; ++k) {
		vec2 g_uv = 0.5 + d * (T_GHOST[k] * scale);
		if (any(greaterThan(abs(g_uv - 0.5), vec2(0.5)))) continue;
		float rw = pow(clamp(1.0 - length(g_uv - 0.5) / 0.78, 0.0, 1.0), 2.0);
		ghosts += dispersed(g_uv, 0.014 * params.ghost_dispersion) * COATING[k % 4] * (0.18 * rw);
	}
	vec2 aspect = vec2(params.aspect_ratio, 1.0);
	vec2 p = (uv - 0.5) * aspect;
	vec2 flipped = 1.0 - uv;
	vec2 h_uv = flipped + normalize(0.5 - flipped + vec2(1e-6)) / aspect * params.halo_radius;
	float dist = length((h_uv - 0.5) * aspect);
	float hw = pow(clamp(1.0 - dist / 0.78, 0.0, 1.0), 2.5);
	float r = (length(p) - params.halo_radius * 0.5) / 0.14;
	vec3 halo = dispersed(h_uv, 0.018 * max(params.ghost_dispersion, 0.25)) * hw * exp(-r * r);
	float theta = (dot(p, p) > 0.0 ? atan(p.y, p.x) : 0.0) + params.cam_yaw;
	float star = 0.60 + 0.40 * pow(0.5 + 0.5 * cos(theta * 6.0), 2.0) * (0.65 + 0.35 * cos(theta * 12.0 + 0.5));
	return ghosts * star + halo * (0.55 * star);
}

void main() {
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	ivec2 size = imageSize(dst);
	if (any(greaterThanEqual(p, size))) return;
	vec3 c = vec3(0.0);
	if (params.axis == ivec2(0)) {
		c = reflections((vec2(p) + 0.5) / vec2(size));
	} else {
		float sum = 0.0;
		for (int i = -2; i <= 2; ++i) {
			float w = exp(-0.5 * float(i * i));
			c += w * texelFetch(src, clamp(p + params.axis * i, ivec2(0), size - 1), 0).rgb;
			sum += w;
		}
		c /= sum;
	}
	imageStore(dst, p, vec4(c, 1.0));
}
