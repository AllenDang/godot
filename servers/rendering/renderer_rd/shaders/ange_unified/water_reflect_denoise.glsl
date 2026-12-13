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
layout(set = 0, binding = 6) uniform sampler2D water_refl_raw;
layout(set = 0, binding = 7) uniform sampler2D water_refl_hit_dist;
layout(set = 0, binding = 8) uniform sampler2D history;
layout(set = 0, binding = 9, rgba16f) uniform writeonly image2D resolved;

float axial_depth(float z) {
	return -(params.inv_proj[2].z * z + params.inv_proj[3].z) / (params.inv_proj[2].w * z + params.inv_proj[3].w);
}

void main() {
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	ivec2 size = imageSize(resolved);
	if (any(greaterThanEqual(p, size))) return;
	float z = texelFetch(water_pre_depth, p, 0).r;
	if (z <= 0.0) {
		imageStore(resolved, p, vec4(0.0));
		return;
	}
	vec4 nr = texelFetch(water_pre_normal_rough, p, 0);
	float surface_depth = axial_depth(z);
	vec4 sum = vec4(0.0), moment = vec4(0.0);
	float total = 0.0;
	vec4 center = texelFetch(water_refl_raw, p, 0);
	for (int y = -1; y <= 1; ++y) {
		for (int x = -1; x <= 1; ++x) {
			ivec2 q = clamp(p + ivec2(x, y), ivec2(0), size - 1);
			float d = texelFetch(water_pre_depth, q, 0).r;
			if (d <= 0.0) continue;
			float match_n = dot(nr.xyz, texelFetch(water_pre_normal_rough, q, 0).xyz);
			float w = smoothstep(0.88, 0.998, match_n) * (1.0 - smoothstep(0.01, 0.065, abs(axial_depth(d) - surface_depth) / max(surface_depth, 0.01)));
			w /= 1.0 + float(x*x + y*y);
			vec4 c = texelFetch(water_refl_raw, q, 0);
			sum += w * c;
			moment += w * c * c;
			total += w;
		}
	}
	vec4 mean = sum / max(total, 1e-6);
	vec4 current = mix(center, mean, mix(0.08, 0.85, smoothstep(0.025, 0.35, nr.w)));
	if (ange_unified.water_reflection_params.y > 0.5 && current.a > 0.0) {
		vec2 uv = (vec2(p) + 0.5) / vec2(size);
		vec4 pos = params.inv_proj * vec4(uv * 2.0 - 1.0, z, 1.0);
		vec3 world = (params.camera_to_world * vec4(pos.xyz / pos.w, 1.0)).xyz;
		vec3 view_dir = params.proj[3][3] > 0.5 ? -params.camera_to_world[2].xyz : normalize(world - params.camera_to_world[3].xyz);
		vec3 virtual_hit = world + view_dir * texelFetch(water_refl_hit_dist, p, 0).r;
		vec4 clip = ange_unified.prev_view_proj * vec4(virtual_hit, 1.0);
		vec2 prev = 0.5 + 0.5 * clip.xy / max(clip.w, 1e-6);
		if (clip.w > 0.0 && clip.z > 0.0 && clip.z < clip.w && all(greaterThan(prev, vec2(0.0))) && all(lessThan(prev, vec2(1.0)))) {
			vec4 old = textureLod(history, prev, 0.0);
			vec4 sigma = sqrt(max(moment / max(total, 1e-6) - mean * mean, vec4(0.0)));
			vec4 diff = abs(current - old);
			float mismatch = max(abs(old.a - current.a) * 2.5, length(diff.rgb) / (0.05 + length(current.rgb)));
			float alpha = mix(0.14 + 0.2 * smoothstep(0.06, 0.5, nr.w), 1.0, smoothstep(0.12, 0.85, mismatch));
			if (old.a > 0.0) current = mix(clamp(old, mean - 1.5 * sigma, mean + 1.5 * sigma), current, alpha);
		}
	}
	imageStore(resolved, p, current);
}
