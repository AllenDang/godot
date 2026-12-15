#[compute]
#version 450
#VERSION_DEFINES
#include "../half_inc.glsl"

layout(local_size_x = 16, local_size_y = 16) in;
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
layout(set = 0, binding = 3, rgba16f) uniform restrict writeonly image2D dst;
layout(set = 0, binding = 4, rgba16f) uniform restrict writeonly image2D dst_tile;

shared hvec4 tile_red[256];

void main() {
	ivec2 flat_sz = ivec2(params.flat_size);
	ivec2 raw_p = ivec2(gl_GlobalInvocationID.xy);
	// Duplicating the edge leaves both extrema unchanged for partial tiles (matches TILE_MAX).
	ivec2 p = min(raw_p, flat_sz - 1);

	// Undo the reconstruction sampling offset, then dilate the nearest reversed-Z surface (9 taps total).
	vec2 q = (vec2(p) + 0.5) * params.internal_size / params.flat_size - params.jitter_px;
	ivec2 last = ivec2(params.internal_size) - 1;
	ivec2 center = clamp(ivec2(floor(q)), ivec2(0), last);
	ivec2 closest = center;
	int closest_sample = 0;
#ifdef MSAA_INPUT
	int samples = textureSamples(depth);
	float z = texelFetch(depth, center, 0).r;
	for (int s = 1; s < samples; ++s) {
		float d = texelFetch(depth, center, s).r;
		if (d > z) {
			z = d;
			closest_sample = s;
		}
	}
#else
	float z = texelFetch(depth, center, 0).r;
#endif
	for (int dy = -1; dy <= 1; ++dy) {
		int ty = clamp(center.y + dy, 0, last.y);
		for (int dx = -1; dx <= 1; ++dx) {
			if (dx == 0 && dy == 0) {
				continue;
			}
			ivec2 tap = ivec2(clamp(center.x + dx, 0, last.x), ty);
#ifdef MSAA_INPUT
			for (int s = 0; s < samples; ++s) {
				float d = texelFetch(depth, tap, s).r;
				if (d > z) {
					z = d;
					closest = tap;
					closest_sample = s;
				}
			}
#else
			float d = texelFetch(depth, tap, 0).r;
			if (d > z) {
				z = d;
				closest = tap;
			}
#endif
		}
	}
	vec2 uv = (vec2(closest) + 0.5 + params.jitter_px) / params.internal_size;
	vec4 clip = vec4(uv * 2.0 - 1.0, z, 1.0);
	float linear_z;
	if (params.orthogonal != 0u) {
		linear_z = mix(params.far_z, params.near_z, z);
	} else {
		float vz = dot(vec4(params.inverse_projection[0].z, params.inverse_projection[1].z, params.inverse_projection[2].z, params.inverse_projection[3].z), clip);
		float vw = dot(vec4(params.inverse_projection[0].w, params.inverse_projection[1].w, params.inverse_projection[2].w, params.inverse_projection[3].w), clip);
		linear_z = -vz / max(vw, 1e-8);
	}

	vec2 v_px = vec2(0.0);
	float speed = 0.0;
	if (params.shutter_scale != 0.0) {
		vec2 v = texelFetch(velocity, closest, closest_sample).rg;
		if (params.static_motion != 0u || all(equal(v, vec2(-1.0))) || any(isnan(v)) || any(isinf(v))) {
			vec4 prev = params.reprojection * clip;
			v = prev.xy / max(prev.w, 1e-8) * 0.5 + 0.5 - uv;
		} else if (params.multiview != 0u) {
			v *= vec2(-0.5, 0.5);
		}
		v_px = v * (params.target_size * params.shutter_scale);
		speed = length(v_px);
		if (speed > params.max_radius_px) {
			v_px *= params.max_radius_px / speed;
			speed = params.max_radius_px;
		}
	}
	if (all(lessThan(raw_p, flat_sz))) {
		imageStore(dst, raw_p, vec4(v_px, clamp(linear_z, 0.0, 65504.0), speed));
	}

	// Fused 16x16 TILE_MAX reduction directly in-workgroup (eliminates second full-res dispatch & readback).
	uint lid = gl_LocalInvocationIndex;
	half hs = half(speed);
	tile_red[lid] = hvec4(hvec2(v_px), hs, hs);
	barrier();
	for (uint stride = 128u; stride > 0u; stride >>= 1u) {
		if (lid < stride) {
			hvec4 a = tile_red[lid], b = tile_red[lid + stride];
			tile_red[lid] = hvec4(a.w >= b.w ? a.xy : b.xy, min(a.z, b.z), max(a.w, b.w));
		}
		barrier();
	}
	if (lid == 0u) {
		hvec4 best = tile_red[0];
		imageStore(dst_tile, ivec2(gl_WorkGroupID.xy), vec4(vec3(best.xyz), length(vec2(best.xy))));
	}
}
