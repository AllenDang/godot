#[compute]
#version 450
#VERSION_DEFINES
#include "near_volumetric_view_inc.glsl"
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba16f, set = 0, binding = 1) uniform writeonly image3D integrated;
layout(set = 0, binding = 2) uniform sampler3D injected;
void main() {
	ivec2 id = ivec2(gl_GlobalInvocationID.xy);
	ivec3 dim = ivec3(v.froxel_size.xy, v.volume.y);
	if (any(greaterThanEqual(id, dim.xy))) {
		return;
	}
	float vol_z = v.volume.z;
	// Injection writes zero for every slice when the height fog is disabled.
	if (v.fog.control.w <= 0.0) {
		for (int k = 0; k < dim.z; ++k) {
			imageStore(integrated, ivec3(id, k), vec4(0.0, 0.0, 0.0, vol_z));
		}
		return;
	}
	vec2 uv = froxel_uv(vec2(id) + 0.5);
	vec3 o, ray;
	view_ray(uv, o, ray);
	vec3 origin = (v.camera * vec4(o, 1)).xyz, world_ray = mat3(v.camera) * ray;
	float t = 1.0, begin = 0.0, tau_froxel = 0.0;
	vec3 radiance = vec3(0);
	float step_ratio = v.precomp.w;
	float end = 0.5;
	float fog_start = v.fog.density.w;
	float ratio_lo = 0.65 * vol_z;
	float ratio_hi = 1.35 * vol_z;

	// Hoist ray-invariant analytical height-fog constants across all 64 Z slices.
	float start_y = origin.y + world_ray.y * fog_start;
	float end_y_max = origin.y + world_ray.y * v.volume.x;
	float beta0 = v.fog.density.x;
	float fall0 = v.fog.density.y;
	float base0 = v.fog.density.z;
	float fr0 = fall0 * world_ray.y;
	bool fast0 = (beta0 > 0.0 && fall0 > 0.0 &&
			abs(-fall0 * (min(start_y, end_y_max) - base0)) <= 38.0 &&
			abs(-fall0 * (max(start_y, end_y_max) - base0)) <= 38.0);
	float e_start0 = fast0 ? (beta0 * exp2(-1.44269504089 * fall0 * (start_y - base0))) : 0.0;
	float log2_fr0 = -1.44269504089 * fr0;
	float inv_fr0 = (abs(fr0) > 1e-6) ? (1.0 / fr0) : 0.0;

	float beta1 = v.fog.secondary.x;
	float fall1 = v.fog.secondary.y;
	float base1 = v.fog.secondary.z;
	float fr1 = fall1 * world_ray.y;
	bool has_sec = (beta1 > 0.0);
	bool fast1 = (has_sec && fall1 > 0.0 &&
			abs(-fall1 * (min(start_y, end_y_max) - base1)) <= 38.0 &&
			abs(-fall1 * (max(start_y, end_y_max) - base1)) <= 38.0);
	float e_start1 = fast1 ? (beta1 * exp2(-1.44269504089 * fall1 * (start_y - base1))) : 0.0;
	float log2_fr1 = -1.44269504089 * fr1;
	float inv_fr1 = (abs(fr1) > 1e-6) ? (1.0 / fr1) : 0.0;
	bool fast_both = fast0 && (!has_sec || fast1);

	for (int k = 0; k < dim.z; ++k) {
		ivec3 at = ivec3(id, k);
		vec4 raw = texelFetch(injected, at, 0);
		end *= step_ratio;
		float step_tau = raw.a * (end - begin);
		tau_froxel += step_tau;
		float step_t = exp2(-1.44269504 * step_tau);
		radiance += t * (1.0 - step_t) * raw.rgb;
		t *= step_t;
		float tau = 0.0;
		if (end > fog_start) {
			if (fast_both) {
				float rem = end - fog_start;
				float x0 = fr0 * rem;
				tau = (abs(x0) < 0.001)
						? (e_start0 * rem * (1.0 - x0 * (0.5 - x0 * (1.0 / 6.0 - x0 * (1.0 / 24.0)))))
						: (e_start0 * (1.0 - exp2(log2_fr0 * rem)) * inv_fr0);
				if (has_sec) {
					float x1 = fr1 * rem;
					tau += (abs(x1) < 0.001)
							? (e_start1 * rem * (1.0 - x1 * (0.5 - x1 * (1.0 / 6.0 - x1 * (1.0 / 24.0)))))
							: (e_start1 * (1.0 - exp2(log2_fr1 * rem)) * inv_fr1);
				}
			} else {
				float log_tau;
				height_fog_eval_tau(v.fog, origin, world_ray, end, false, tau, log_tau);
			}
		}
		float tau_ratio = tau > 1e-6 ? clamp(tau_froxel / tau, ratio_lo, ratio_hi) : vol_z;
		imageStore(integrated, at, vec4(radiance / max(1.0 - t, 1e-5), tau_ratio));
		begin = end;
	}
}
