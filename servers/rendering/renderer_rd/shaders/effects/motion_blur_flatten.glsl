#[compute]
#version 450
#VERSION_DEFINES

layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 0, std140) uniform Flatten {
	mat4 reprojection, inverse_projection;
	vec2 target_size, internal_size, flat_size, jitter_px;
	float shutter_scale, max_radius_px;
	float near_z, far_z;
	uint orthogonal, multiview, static_motion, pad;
} params;
#ifdef MSAA_INPUT
layout(set = 0, binding = 1) uniform sampler2DMS velocity;
layout(set = 0, binding = 2) uniform sampler2DMS depth;
#else
layout(set = 0, binding = 1) uniform sampler2D velocity;
layout(set = 0, binding = 2) uniform sampler2D depth;
#endif
layout(set = 0, binding = 3, rgba16f) uniform writeonly image2D dst;

void main() {
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	if (any(greaterThanEqual(p, ivec2(params.flat_size)))) {
		return;
	}

	// Undo the reconstruction sampling offset, then dilate the nearest reversed-Z surface.
	vec2 q = (vec2(p) + 0.5) * params.internal_size / params.flat_size - params.jitter_px;
	ivec2 last = ivec2(params.internal_size) - 1;
	ivec2 center = clamp(ivec2(floor(q)), ivec2(0), last);
	ivec2 closest = center;
	int closest_sample = 0;
#ifdef MSAA_INPUT
	int samples = textureSamples(depth);
#else
	const int samples = 1;
#endif
	float z = texelFetch(depth, center, 0).r;
	for (int i = 0; i < 9; ++i) {
		ivec2 tap = clamp(center + ivec2(i % 3 - 1, i / 3 - 1), ivec2(0), last);
		for (int s = 0; s < samples; ++s) {
			float d = texelFetch(depth, tap, s).r;
			if (d > z) {
				z = d;
				closest = tap;
				closest_sample = s;
			}
		}
	}
	vec2 uv = (vec2(closest) + 0.5 + params.jitter_px) / params.internal_size;
	vec4 clip = vec4(uv * 2.0 - 1.0, z, 1.0);
	vec4 view = params.inverse_projection * clip;
	float linear_z = params.orthogonal != 0u ? mix(params.far_z, params.near_z, z) : -view.z / max(view.w, 1e-8);

	vec2 v = texelFetch(velocity, closest, closest_sample).rg;
	if (params.static_motion != 0u || all(equal(v, vec2(-1))) || any(isnan(v)) || any(isinf(v))) {
		vec4 prev = params.reprojection * clip;
		v = prev.xy / max(prev.w, 1e-8) * 0.5 + 0.5 - uv;
	} else if (params.multiview != 0u) {
		v *= vec2(-0.5, 0.5);
	}
	vec2 v_px = params.shutter_scale == 0.0 ? vec2(0.0) : v * params.target_size * params.shutter_scale;
	float speed = length(v_px);
	if (speed > params.max_radius_px) {
		v_px *= params.max_radius_px / speed;
		speed = params.max_radius_px;
	}
	imageStore(dst, p, vec4(v_px, clamp(linear_z, 0.0, 65504.0), speed));
}
