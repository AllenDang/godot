#[compute]
#version 450
#VERSION_DEFINES
#include "gi_screen_common_inc.glsl"
#include "unified_params_inc.glsl"

layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 2, std140) uniform Unified {
	AngeUnifiedParams data;
}
unified;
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
	if (any(greaterThanEqual(p, size))) {
		return;
	}
	float raw_z = texelFetch(water_pre_depth, p, 0).r;
	if (raw_z == 0.0) {
		return; // Destination is cleared even on zero-coverage frames.
	}
	float raw_dist = texelFetch(water_refl_hit_dist, p, 0).r;
	if (raw_dist < 0.0) {
		imageStore(resolved, p, texelFetch(water_refl_raw, p, 0));
		return;
	}
	float z = abs(raw_z);
	vec4 nr = texelFetch(water_pre_normal_rough, p, 0);
	float surface_depth = axial_depth(z);
	vec2 uv = (vec2(p) + 0.5) / vec2(size);
	vec4 pos = params.inv_proj * vec4(uv * 2.0 - 1.0, z, 1.0);
	vec3 world = (params.camera_to_world * vec4(pos.xyz / pos.w, 1.0)).xyz;
	vec3 view_dir = params.proj[3][3] > 0.5 ? -params.camera_to_world[2].xyz : normalize(world - params.camera_to_world[3].xyz);
	// Scale depth rejection by |V.N| (tangent-plane distance) so grazing water planes
	// keep full 2D vertical+horizontal filtering while preserving foreground silhouettes.
	bool ortho = params.proj[3][3] > 0.5;
	float ndv = max(abs(dot(view_dir, nr.xyz)), 0.04);
	float px_angle = ortho ? 0.0 : (2.0 / (abs(params.proj[1][1]) * float(size.y)));
	float footprint_m = (surface_depth * px_angle) / ndv;
	float grazing_filter = smoothstep(0.6, 3.0, footprint_m);
	float n_lo = mix(0.84, 0.45, max(smoothstep(0.03, 0.22, nr.w), grazing_filter * 0.85));
	vec4 sum = vec4(0.0), moment = vec4(0.0);
	float total = 0.0;
	float n_var_sum = 0.0;
	float depth_w_sum = 0.0;
	vec4 center = texelFetch(water_refl_raw, p, 0);
	for (int y = -1; y <= 1; ++y) {
		for (int x = -1; x <= 1; ++x) {
			ivec2 q = clamp(p + ivec2(x, y), ivec2(0), size - 1);
			float d = abs(texelFetch(water_pre_depth, q, 0).r);
			if (d <= 0.0) {
				continue;
			}
			float rel_dz = abs(axial_depth(d) - surface_depth) * ndv / max(surface_depth, 0.01);
			float depth_w = 1.0 - smoothstep(0.015, 0.075, rel_dz);
			float match_n = dot(nr.xyz, texelFetch(water_pre_normal_rough, q, 0).xyz);
			n_var_sum += depth_w * max(0.0, 1.0 - match_n);
			depth_w_sum += depth_w;
			float w = smoothstep(n_lo, 0.97, match_n) * depth_w;
			w /= 1.0 + 0.5 * float(x * x + y * y);
			vec4 c = texelFetch(water_refl_raw, q, 0);
			sum += w * c;
			moment += w * c * c;
			total += w;
		}
	}
	vec4 mean = sum / max(total, 1e-6);
	float local_n_var = n_var_sum / max(depth_w_sum, 1e-5);
	float effective_rough = max(nr.w, max(sqrt(clamp(local_n_var * 3.5, 0.0, 0.32)), grazing_filter * 0.20 * smoothstep(0.0005, 0.004, local_n_var)));
	vec4 current = mix(center, mean, mix(0.08, 0.96, smoothstep(0.025, 0.20, effective_rough)));
	if (ange_unified.water_reflection_params.y > 0.5 && current.a > 0.0) {
		vec3 virtual_hit = world + view_dir * raw_dist;
		vec4 clip = ange_unified.prev_view_proj * vec4(virtual_hit, 1.0);
		vec2 prev = 0.5 + 0.5 * clip.xy / max(clip.w, 1e-6);
		if (clip.w > 0.0 && clip.z > 0.0 && clip.z < clip.w && all(greaterThan(prev, vec2(0.0))) && all(lessThan(prev, vec2(1.0)))) {
			vec4 old = textureLod(history, prev, 0.0);
			vec4 sigma = sqrt(max(moment / max(total, 1e-6) - mean * mean, vec4(0.0)));
			vec4 diff = abs(current - old);
			float mismatch = max(abs(old.a - current.a) * 2.5, length(diff.rgb) / (0.05 + length(current.rgb)));
			float alpha = mix(0.14 + 0.2 * smoothstep(0.06, 0.5, nr.w), 1.0, smoothstep(0.12, 0.85, mismatch));
			if (old.a > 0.0) {
				current = mix(clamp(old, mean - 1.5 * sigma, mean + 1.5 * sigma), current, alpha);
			}
		}
	}
	imageStore(resolved, p, current);
}
