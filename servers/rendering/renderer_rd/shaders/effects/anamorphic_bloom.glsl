#[compute]
#version 450
#VERSION_DEFINES
#include "../half_inc.glsl"

layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 0) uniform sampler2D src0;
layout(set = 0, binding = 1) uniform sampler2D src1;
layout(set = 0, binding = 2) uniform sampler2D src2;
layout(set = 0, binding = 3) uniform sampler2D src3;
layout(set = 0, binding = 4, DST_FORMAT) uniform writeonly image2D dst;
layout(set = 0, binding = 5) uniform sampler2D halation_src;
layout(set = 0, binding = 6) uniform sampler2DArray u_exposure;
layout(push_constant, std430) uniform Params {
	int mode; // 0 = STREAK, 1 = COMBINE
	float tail_weight;
	int eye;
	uint flags; // bit0: premultiply_ana
	float ana_scale_r, ana_scale_g, ana_scale_b;
	float halation_scale;
}
params;

hvec3 horizontal_streak_9(sampler2D tex, vec2 uv, float dx) {
	// 9 hardware bilinear taps covering [-15..+15] texels horizontally (sigma ~ 5.5).
	hvec3 sum = hvec3(textureLod(tex, uv, 0.0).rgb) * half(0.148);
	sum += (hvec3(textureLod(tex, uv + vec2(1.48 * dx, 0.0), 0.0).rgb) +
				   hvec3(textureLod(tex, uv - vec2(1.48 * dx, 0.0), 0.0).rgb)) *
			half(0.172);
	sum += (hvec3(textureLod(tex, uv + vec2(3.46 * dx, 0.0), 0.0).rgb) +
				   hvec3(textureLod(tex, uv - vec2(3.46 * dx, 0.0), 0.0).rgb)) *
			half(0.128);
	sum += (hvec3(textureLod(tex, uv + vec2(5.44 * dx, 0.0), 0.0).rgb) +
				   hvec3(textureLod(tex, uv - vec2(5.44 * dx, 0.0), 0.0).rgb)) *
			half(0.080);
	sum += (hvec3(textureLod(tex, uv + vec2(7.42 * dx, 0.0), 0.0).rgb) +
				   hvec3(textureLod(tex, uv - vec2(7.42 * dx, 0.0), 0.0).rgb)) *
			half(0.046);
	return sum;
}

void main() {
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	ivec2 size = imageSize(dst);
	if (any(greaterThanEqual(p, size))) {
		return;
	}
	vec2 uv = (vec2(p) + 0.5) / vec2(size);
	hvec3 c;
	if (params.mode == 0) {
		float dx0 = 1.0 / max(float(size.x), 1.0);
		c = horizontal_streak_9(src0, uv, dx0);
		if (params.tail_weight > 0.0) {
			float dx1 = 1.0 / max(float(textureSize(src1, 0).x), 1.0);
			hvec3 tail = horizontal_streak_9(src1, uv, dx1);
			c = mix(c, tail, half(params.tail_weight));
		}
	} else {
		// Combine local mip0 horizontal streak + coarse streaks (normalized weights sum to 1.0).
		float dx = 1.0 / max(float(size.x), 1.0);
		hvec3 s0 = hvec3(textureLod(src0, uv, 0.0).rgb) * half(0.24);
		s0 += (hvec3(textureLod(src0, uv + vec2(1.45 * dx, 0.0), 0.0).rgb) +
					  hvec3(textureLod(src0, uv - vec2(1.45 * dx, 0.0), 0.0).rgb)) *
				half(0.23);
		s0 += (hvec3(textureLod(src0, uv + vec2(3.40 * dx, 0.0), 0.0).rgb) +
					  hvec3(textureLod(src0, uv - vec2(3.40 * dx, 0.0), 0.0).rgb)) *
				half(0.15);
		hvec3 s1 = hvec3(textureLod(src1, uv, 0.0).rgb);
		hvec3 s2 = hvec3(textureLod(src2, uv, 0.0).rgb);
		hvec3 s3 = hvec3(textureLod(src3, uv, 0.0).rgb);
		c = s0 * half(0.20) + s1 * half(0.20) + s2 * half(0.25) + s3 * half(0.35);
		if ((params.flags & 1u) != 0u) {
			// Fold exposure/tint/ratio and optional halation at quarter resolution (eliminates 6M full-res halation fetches).
			vec2 adapt = texelFetch(u_exposure, ivec3(0, 0, params.eye), 0).ag;
			hvec3 ana_scale = hvec3(vec3(params.ana_scale_r, params.ana_scale_g, params.ana_scale_b) * (adapt.x / adapt.y));
			c *= ana_scale;
			if (params.halation_scale > 0.0) {
				c += hvec3(texelFetch(halation_src, p, 0).rgb) * half(params.halation_scale);
			}
		}
	}
	imageStore(dst, p, vec4(clamp(vec3(c), vec3(0.0), vec3(65024.0)), 1.0));
}
