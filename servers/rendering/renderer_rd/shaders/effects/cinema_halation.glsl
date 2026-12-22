#[compute]
#version 450
#VERSION_DEFINES
#include "../half_inc.glsl"

layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 0) uniform sampler2D src;
layout(set = 0, binding = 1) uniform sampler2D scatter;
layout(set = 0, binding = 2) uniform sampler2DArray u_exposure;
layout(set = 0, binding = 3, DST_FORMAT) uniform writeonly image2D dst;
layout(push_constant, std430) uniform Params {
	int mode, eye;
	float scale, threshold;
	uint flags; // bit0: working_acescg, bit1: use_analysis
	uint pad0, pad1, pad2;
}
params;

const int EXTRACT = 0, WIDE_H = 1, COMBINE = 2, SCALE = 3;

void main() {
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	ivec2 size = imageSize(dst);
	if (any(greaterThanEqual(p, size))) {
		return;
	}
	vec2 uv = (vec2(p) + 0.5) / vec2(size);
	hvec3 c = hvec3(0.0);
	if (params.mode == EXTRACT) {
		vec3 raw;
		vec2 adapt = texelFetch(u_exposure, ivec3(0, 0, params.eye), 0).ag;
		if ((params.flags & 2u) != 0u) {
			// Reuse quarter-res un-thresholded analysis buffer (luminance_multiplier / P already applied).
			raw = textureLod(src, uv, 0.0).rgb * (params.scale * adapt.x);
		} else {
			// 4 hardware bilinear taps cover the full 4x4 source footprint.
			vec2 step_uv = 1.0 / vec2(textureSize(src, 0));
			raw = (textureLod(src, uv + vec2(-step_uv.x, -step_uv.y), 0.0).rgb +
						  textureLod(src, uv + vec2(step_uv.x, -step_uv.y), 0.0).rgb +
						  textureLod(src, uv + vec2(-step_uv.x, step_uv.y), 0.0).rgb +
						  textureLod(src, uv + vec2(step_uv.x, step_uv.y), 0.0).rgb) *
					(0.25 * params.scale * adapt.x / adapt.y);
		}
		const vec3 luma = (params.flags & 1u) != 0u ? vec3(0.2722287, 0.6740818, 0.0536895) : vec3(0.2126, 0.7152, 0.0722);
		float Y = dot(raw, luma);
		vec3 extracted = max(raw - params.threshold, vec3(0.0)) * smoothstep(0.2, 2.0, Y);
		// Apply linear film-base crimson scatter tint once during extract.
		c = hvec3(min(extracted * vec3(1.0, 0.21, 0.025), vec3(65024.0)));
	} else if (params.mode == SCALE) {
		c = hvec3(texelFetch(src, p, 0).rgb) * half(params.scale);
	} else if (params.mode == WIDE_H) {
		// 5 hardware bilinear taps = exact 9-tap sigma=2.25 horizontal Gaussian at eighth resolution.
		float dx = 1.0 / float(size.x);
		c = hvec3(textureLod(src, uv, 0.0).rgb) * half(0.18542);
		c += (hvec3(textureLod(src, uv + vec2(1.42646 * dx, 0.0), 0.0).rgb) +
					 hvec3(textureLod(src, uv - vec2(1.42646 * dx, 0.0), 0.0).rgb)) *
				half(0.29288);
		c += (hvec3(textureLod(src, uv + vec2(3.33374 * dx, 0.0), 0.0).rgb) +
					 hvec3(textureLod(src, uv - vec2(3.33374 * dx, 0.0), 0.0).rgb)) *
				half(0.11441);
	} else if (params.mode == COMBINE) {
		// Isotropic 5x5 sigma=1.0 core at quarter resolution (= sigma=2.0 at half resolution) via 9 bilinear taps.
		vec2 qd = vec2(1.18243) / vec2(size);
		hvec3 core = hvec3(textureLod(src, uv, 0.0).rgb) * half(0.16210);
		core += (hvec3(textureLod(src, uv + vec2(qd.x, 0.0), 0.0).rgb) +
						hvec3(textureLod(src, uv - vec2(qd.x, 0.0), 0.0).rgb) +
						hvec3(textureLod(src, uv + vec2(0.0, qd.y), 0.0).rgb) +
						hvec3(textureLod(src, uv - vec2(0.0, qd.y), 0.0).rgb)) *
				half(0.12026);
		core += (hvec3(textureLod(src, uv + vec2(qd.x, qd.y), 0.0).rgb) +
						hvec3(textureLod(src, uv + vec2(-qd.x, qd.y), 0.0).rgb) +
						hvec3(textureLod(src, uv + vec2(qd.x, -qd.y), 0.0).rgb) +
						hvec3(textureLod(src, uv + vec2(-qd.x, -qd.y), 0.0).rgb)) *
				half(0.08922);

		// Vertical 5 bilinear taps on eighth-res horizontal scatter = exact 9-tap sigma=2.25 vertical Gaussian.
		float dy = 1.0 / max(float(textureSize(scatter, 0).y), 1.0);
		hvec3 wide = hvec3(textureLod(scatter, uv, 0.0).rgb) * half(0.18542);
		wide += (hvec3(textureLod(scatter, uv + vec2(0.0, 1.42646 * dy), 0.0).rgb) +
						hvec3(textureLod(scatter, uv - vec2(0.0, 1.42646 * dy), 0.0).rgb)) *
				half(0.29288);
		wide += (hvec3(textureLod(scatter, uv + vec2(0.0, 3.33374 * dy), 0.0).rgb) +
						hvec3(textureLod(scatter, uv - vec2(0.0, 3.33374 * dy), 0.0).rgb)) *
				half(0.11441);

		c = core * half(0.65) + wide * half(0.35);
	}
	imageStore(dst, p, vec4(clamp(vec3(c), vec3(0.0), vec3(65024.0)), 1.0));
}
