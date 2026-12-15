#[compute]
#version 450
#VERSION_DEFINES
#include "near_volumetric_view_inc.glsl"
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba16f, set = 0, binding = 1) uniform writeonly image3D integrated;
layout(rgba16f, set = 0, binding = 2) uniform readonly image3D injected;
void main() {
	ivec2 id = ivec2(gl_GlobalInvocationID.xy);
	ivec3 dim = imageSize(integrated);
	if (any(greaterThanEqual(id, dim.xy))) {
		return;
	}
	vec2 uv = (vec2(id) + 0.5) / vec2(dim.xy);
	vec3 o, ray;
	view_ray(uv, o, ray);
	vec3 origin = (v.camera * vec4(o, 1)).xyz, world_ray = mat3(v.camera) * ray;
	float t = 1.0, begin = 0.0, tau_froxel = 0.0;
	vec3 radiance = vec3(0);
	for (int k = 0; k < dim.z; ++k) {
		ivec3 at = ivec3(id, k);
		vec4 raw = imageLoad(injected, at);
		float end = slice_end(float(k + 1));
		float step_tau = raw.a * (end - begin);
		tau_froxel += step_tau;
		float step_t = exp2(-1.44269504 * step_tau);
		radiance += t * (1.0 - step_t) * raw.rgb;
		t *= step_t;
		float tau = 0.0, log_tau;
		if (v.fog.control.w > 0.0 && end > v.fog.density.w) {
			height_fog_eval_tau(v.fog, origin, world_ray, end, false, tau, log_tau);
		}
		float tau_ratio = tau > 1e-6 ? clamp(tau_froxel / tau, 0.65 * v.volume.z, 1.35 * v.volume.z) : v.volume.z;
		imageStore(integrated, at, vec4(radiance / max(1.0 - t, 1e-5), tau_ratio));
		begin = end;
	}
}
