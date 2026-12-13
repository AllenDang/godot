#[compute]
#version 450
#VERSION_DEFINES
#include "gi_screen_common_inc.glsl"
#include "unified_params_inc.glsl"

layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 2, std140) uniform Unified {
	AngeUnifiedParams data;
} unified;
#define ange_unified unified.data
layout(set = 0, binding = 3) uniform sampler2D water_pre_depth;
layout(set = 0, binding = 5) uniform sampler2D water_pre_normal_rough;
layout(set = 0, binding = 6) uniform sampler2D water_hiz;
layout(set = 0, binding = 7) uniform sampler2D water_radiance;
layout(set = 0, binding = 8) uniform texture2D gi_screen_linear_depth;
layout(set = 0, binding = 9) uniform texture2D gi_surface_radiance;
layout(set = 0, binding = 10) uniform sampler SAMPLER_NEAREST_CLAMP;
layout(set = 0, binding = 11) uniform sampler SAMPLER_LINEAR_CLAMP;
layout(set = 0, binding = 12, rgba16f) uniform writeonly image2D water_refl_raw;
layout(set = 0, binding = 13, r16f) uniform writeonly image2D water_refl_hit_dist;

#define ANGE_WATER_TRACE
#define ANGE_SAMPLE_WORLD_REFLECTION
#include "gi_voxel_common_inc.glsl"
#include "local_reflection_inc.glsl"

vec2 water_project(vec3 position) {
	vec4 clip = params.proj * vec4(position, 1.0);
	return clip.xy / clip.w * 0.5 + 0.5;
}

vec4 water_trace(vec3 surface, vec3 bias, vec3 direction, float roughness, int steps, inout float hit_dist) {
	vec3 origin = surface + bias;
	ivec2 size = textureSize(water_hiz, 0);
	int levels = textureQueryLevels(water_hiz);
	// Project a finite ray; march in screen coordinates with perspective-correct
	// depth. Advance to a cell boundary on a miss, descend in place on overlap.
	float ray_length = direction.z > 0.0 ? min(80.0, (-origin.z - 0.01) / direction.z) : 80.0;
	if (ray_length <= 0.01) return vec4(0.0);
	vec3 end = origin + ray_length * direction;
	vec2 start_uv = water_project(origin);
	vec2 span = water_project(end) - start_uv;
	float pixels = length(span * vec2(size));
	if (pixels < 1.0) return vec4(0.0);
	vec2 safe_span = mix(span, vec2(1e-7), lessThan(abs(span), vec2(1e-7)));
	float t = 1.0 / pixels;
	int mip = min(1, levels - 1);
	for (int i = 0; i < steps && t < 1.0; ++i) {
		vec2 uv = start_uv + span * t;
		if (any(lessThanEqual(uv, vec2(0.0))) || any(greaterThanEqual(uv, vec2(1.0)))) break;
		vec2 extent = vec2(textureSize(water_hiz, mip));
		vec2 cell = floor(uv * extent);
		vec2 next = ((cell + step(vec2(0.0), safe_span)) / extent - uv) / safe_span;
		float exit_t = min(1.0, t + max(0.0, min(next.x, next.y)) + 0.02 / pixels);
		vec2 tt = vec2(t, exit_t);
		vec2 depth = params.proj[3][3] > 0.5 ? -mix(vec2(origin.z), vec2(end.z), tt)
				: -1.0 / mix(vec2(1.0 / origin.z), vec2(1.0 / end.z), tt);
		float z = texelFetch(water_hiz, ivec2(cell), mip).r;
		if (max(depth.x, depth.y) >= z && mip > 0) {
			--mip;
			continue;
		}
		float error = max(0.0, min(depth.x, depth.y) - z);
		float thickness = clamp(z * 0.065, 0.20, 2.8);
		if (max(depth.x, depth.y) >= z && error < thickness) {
			// Refine the interval in perspective-correct ray distance.
			float lo = t, hi = max(t, exit_t - 0.021 / pixels);
			for (int b = 0; b < 3; b++) {
				float mid = (lo + hi) * 0.5;
				float d = params.proj[3][3] > 0.5 ? -mix(origin.z, end.z, mid) : -1.0 / mix(1.0 / origin.z, 1.0 / end.z, mid);
				float scene_z = textureLod(water_hiz, start_uv + span * mid, 0.0).r;
				if (depth.y >= depth.x ? d >= scene_z : d <= scene_z) hi = mid;
				else lo = mid;
			}
			uv = start_uv + span * hi;
			float travel = ray_length * (params.proj[3][3] > 0.5 ? hi : hi * origin.z / mix(end.z, origin.z, hi));
			hit_dist = length(bias + direction * travel);
			vec2 edge = min(uv, 1.0 - uv);
			float confidence = smoothstep(0.0, 0.07, min(edge.x, edge.y)) * (1.0 - smoothstep(0.0, thickness, error));
			vec3 color = textureLod(water_radiance, uv, roughness * float(levels - 1)).rgb;
			return vec4(color, confidence);
		}
		t = exit_t;
		mip = min(mip + 1, levels - 1);
	}
	return vec4(0.0);
}

void main() {
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	ivec2 size = imageSize(water_refl_raw);
	if (any(greaterThanEqual(p, size))) return;
	float z = texelFetch(water_pre_depth, p, 0).r;
	if (z <= 0.0) {
		imageStore(water_refl_raw, p, vec4(0.0));
		imageStore(water_refl_hit_dist, p, vec4(0.0));
		return;
	}
	vec2 uv = (vec2(p) + 0.5) / vec2(size);
	vec4 pos = params.inv_proj * vec4(uv * 2.0 - 1.0, z, 1.0);
	vec3 surface = pos.xyz / pos.w;
	vec3 world_pos = (params.camera_to_world * vec4(surface, 1.0)).xyz;
	vec4 nr = texelFetch(water_pre_normal_rough, p, 0);
	vec3 n = normalize(nr.xyz);
	vec3 incident = mat3(params.camera_to_world) * (params.proj[3][3] > 0.5 ? vec3(0, 0, -1) : normalize(surface));
	vec3 ray = reflect(incident, n);
	if (n.y > 0.5 && incident.y < 0.0) ray = normalize(vec3(ray.x, max(ray.y, 0.035), ray.z));
	float dist = 200.0;
	vec4 hit = vec4(0.0);
	int steps = int(ange_unified.water_budget.x);
	if (steps > 0) {
		mat3 world_to_view = transpose(mat3(params.camera_to_world));
		hit = water_trace(surface, world_to_view * n * max(0.03, -surface.z * 0.0008), world_to_view * ray, nr.w, steps, dist);
		hit.rgb *= hit.a;
	}
	if (hit.a < 1.0) {
		float ssr_weight = hit.a;
		float fresnel = mix(0.02037, 1.0, pow(1.0 - clamp(dot(-incident, n), 0.0, 1.0), 5.0));
		float voxel_dist = ange_reflect_world(world_pos, n, ray, nr.w, 0.02037, fresnel, 1.0, vec4(0.0), hit);
		if (hit.a - ssr_weight > ssr_weight) dist = voxel_dist;
		if (hit.a <= 0.0) dist = 200.0;
	}
	imageStore(water_refl_raw, p, hit);
	imageStore(water_refl_hit_dist, p, vec4(dist));
}
