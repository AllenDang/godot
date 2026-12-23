#[compute]
#version 450
#VERSION_DEFINES
#include "gi_screen_common_inc.glsl"

layout(local_size_x = 8, local_size_y = 8) in;
#ifdef RESOLVE
layout(set = 0, binding = 0, r32i) uniform readonly iimage2D winners;
#else
layout(set = 0, binding = 0, r32i) uniform coherent iimage2D winners;
#endif
layout(set = 0, binding = 1) uniform sampler2D depths;
#ifdef RESOLVE
layout(set = 0, binding = 2) uniform sampler2D radiance;
layout(set = 0, binding = 3, rgba16f) uniform writeonly image2D reflection;
#endif
// Signed world height of a view-space point relative to the selected plane.
layout(push_constant, std430) uniform Plane {
	vec4 equation;
	uint bound_count;
}
lake;
#ifdef LIMIT_LAYERS
layout(set = 0, binding = 5, std430) readonly buffer LayerBounds {
	vec4 boxes[];
}
layers;
layout(set = 0, binding = 6) uniform sampler2D opaque_depth;
layout(set = 0, binding = 7) uniform sampler2D scene_exposure;
bool layer_selected(vec2 uv, float expected_z) {
	ivec2 size = textureSize(opaque_depth, 0);
	ivec2 texel = ivec2(uv * vec2(size));
	float depth = texelFetch(opaque_depth, texel, 0).r;
	vec4 h = params.inv_proj * vec4((vec2(texel) + 0.5) / vec2(size) * 2.0 - 1.0, depth, 1.0);
	vec3 view = h.xyz / h.w;
	if (depth <= 0.0 || abs(view.z - expected_z) > max(0.16, -expected_z * 0.035)) {
		return false;
	}
	vec3 world = (params.camera_to_world * vec4(view, 1.0)).xyz;
	bool selected = false;
	for (uint i = 0u; i < lake.bound_count; ++i) {
		vec4 lo = layers.boxes[2u * i], hi = layers.boxes[2u * i + 1u];
		if (all(greaterThanEqual(world, lo.xyz - 0.005)) && all(lessThanEqual(world, hi.xyz + 0.005))) {
			if (lo.w == 0.0) {
				return false;
			}
			selected = true;
		}
	}
	return selected;
}
#endif

vec3 mirror_point(vec3 point) {
	return point - 2.0 * dot(lake.equation, vec4(point, 1.0)) * lake.equation.xyz;
}

vec2 projected(vec3 point) {
	vec4 clip = params.proj * vec4(point, 1.0);
	return clip.xy / clip.w * 0.5 + 0.5;
}

bool inside(vec2 uv) {
	return all(greaterThanEqual(uv, vec2(0.0))) && all(lessThan(uv, vec2(1.0)));
}

void main() {
	ivec2 pixel = ivec2(gl_GlobalInvocationID.xy);
	ivec2 extent = imageSize(winners);
	if (any(greaterThanEqual(pixel, extent))) {
		return;
	}
#ifndef RESOLVE
	float z = texelFetch(depths, pixel, 0).r;
	if (z >= 240.0 || z <= 0.0) {
		return;
	}
	vec3 point = view_position((vec2(pixel) + 0.5) / vec2(extent), z);
	if (dot(lake.equation, vec4(point, 1.0)) <= 0.01) {
		return;
	}
	vec3 reflected = mirror_point(point);
	if (reflected.z >= -0.01) {
		return;
	}
	vec2 uv = projected(reflected);
	// Positive depth bits preserve ordering. Bias into negative keys so a
	// native integer clear to zero represents an empty pixel on every backend.
	if (inside(uv)) {
		imageAtomicMin(winners, ivec2(uv * vec2(extent)), floatBitsToInt(-reflected.z) - 2147483647);
	}
#else
	ivec2 source = pixel;
	int key = imageLoad(winners, source).r;
	float confidence = 1.0;
	if (key == 0) {
		// Nearest reflected depth within each priority group. Empty keys are zero.
		const ivec2 offsets[8] = ivec2[8](ivec2(0, -1), ivec2(0, 1), ivec2(-1, 0), ivec2(1, 0),
				ivec2(-1, -1), ivec2(1, -1), ivec2(-1, 1), ivec2(1, 1));
		for (int i = 0; i < 8; ++i) {
			if ((i == 2 || i == 4) && key != 0) {
				break;
			}
			ivec2 candidate = pixel + offsets[i];
			if (any(lessThan(candidate, ivec2(0))) || any(greaterThanEqual(candidate, extent))) {
				continue;
			}
			int depth_key = imageLoad(winners, candidate).r;
			if (depth_key < key) {
				source = candidate;
				key = depth_key;
				confidence = i < 4 ? 0.85 : 0.68;
			}
		}
		// Bridge 2-pixel vertical scatter gaps strictly inside a grazing reflected slope
		// (only when BOTH above and below have valid hits, never expanding silhouettes into sky).
		if (key == 0 && pixel.y >= 2 && pixel.y + 2 < extent.y) {
			int k_up = imageLoad(winners, pixel + ivec2(0, -2)).r;
			int k_dn = imageLoad(winners, pixel + ivec2(0, 2)).r;
			if (k_up != 0 && k_dn != 0) {
				source = k_up < k_dn ? (pixel + ivec2(0, -2)) : (pixel + ivec2(0, 2));
				key = min(k_up, k_dn);
				confidence = 0.65;
			}
		}
	}
	vec4 result = vec4(0);
	if (key != 0) {
		vec3 point = mirror_point(view_position((vec2(source) + 0.5) / vec2(extent), intBitsToFloat(key + 2147483647)));
		vec2 uv = projected(point);
		if (inside(uv) && abs(textureLod(depths, uv, 0).r + point.z) < max(0.16, -point.z * 0.035)) {
#ifdef LIMIT_LAYERS
			if (layer_selected(uv, point.z)) {
				vec3 linear_color = textureLod(radiance, uv, 0).rgb * (params.luminance_multiplier / max(texelFetch(scene_exposure, ivec2(0), 0).r, 1e-6));
				result = vec4(linear_color * confidence, confidence);
			}
#else
			result = vec4(textureLod(radiance, uv, 0).rgb * confidence, confidence);
#endif
		}
	}
	imageStore(reflection, pixel, result);
#endif
}
