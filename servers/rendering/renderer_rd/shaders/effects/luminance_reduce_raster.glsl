/* clang-format off */
#[vertex]

#version 450

#VERSION_DEFINES

#include "luminance_reduce_raster_inc.glsl"

layout(location = 0) out vec2 uv_interp;
/* clang-format on */

void main() {
	vec2 base_arr[3] = vec2[](vec2(-1.0, -1.0), vec2(-1.0, 3.0), vec2(3.0, -1.0));
	gl_Position = vec4(base_arr[gl_VertexIndex], 0.0, 1.0);
	uv_interp = clamp(gl_Position.xy, vec2(0.0, 0.0), vec2(1.0, 1.0)) * 2.0; // saturate(x) * 2.0
}

/* clang-format off */
#[fragment]

#version 450

#VERSION_DEFINES

#include "luminance_reduce_raster_inc.glsl"

layout(location = 0) in vec2 uv_interp;
/* clang-format on */

layout(set = 0, binding = 0) uniform sampler2D source_exposure;

#ifdef FINAL_PASS
layout(set = 1, binding = 0) uniform sampler2D prev_luminance;
#endif

#ifdef FINAL_PASS
layout(location = 0) out highp float luminance;
#else
layout(location = 0) out highp vec2 moments;
#endif

void main() {
	// Disjoint integer footprints retain every row and column for odd resolutions.
	ivec2 dst = ivec2(gl_FragCoord.xy);
	ivec2 lo = dst * settings.source_size / settings.dest_size;
	ivec2 hi = (dst + 1) * settings.source_size / settings.dest_size;
	vec2 total = vec2(0);
	for (int y = lo.y; y < hi.y; ++y) {
		for (int x = lo.x; x < hi.x; ++x) {
			ivec2 pixel = ivec2(x, y);
#ifdef FIRST_PASS
			vec3 rgb = texelFetch(source_exposure, pixel, 0).rgb * settings.luminance_multiplier;
			float Y = dot(rgb, vec3(0.2126, 0.7152, 0.0722));
			vec2 d = (vec2(pixel) + 0.5) / vec2(settings.source_size) - 0.5;
			float weight = 0.35 + 0.65 * exp(-2.8 * dot(d, d));
			// Bound isolated solar highlights without clipping the HDR scene.
			total += vec2(log2(clamp(Y, 1e-6, 4096.0)), 1.0) * weight;
#else
			total += texelFetch(source_exposure, pixel, 0).rg;
#endif
		}
	}
#ifdef FINAL_PASS
	float target = clamp(exp2(total.x / total.y), settings.min_luminance, settings.max_luminance);
	float previous = texelFetch(prev_luminance, ivec2(0), 0).r;
	luminance = previous > 0.0 ? exp2(mix(log2(previous), log2(max(target, 1e-6)), settings.exposure_adjust)) : target;
#else
	moments = total;
#endif
}
