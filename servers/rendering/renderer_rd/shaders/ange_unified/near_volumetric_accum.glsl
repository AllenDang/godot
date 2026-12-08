#[compute]
#version 450
#VERSION_DEFINES
#include "near_volumetric_view_inc.glsl"
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba16f, set = 0, binding = 1) uniform image3D integrated;
layout(rgba16f, set = 0, binding = 2) uniform writeonly image3D history;
void main() {
	ivec2 id = ivec2(gl_GlobalInvocationID.xy);
	if (id.y >= 36) {
		return;
	}
	vec2 uv = (vec2(id) + 0.5) / vec2(64, 36);
	vec3 o, ray;
	view_ray(uv, o, ray);
	vec3 origin = (v.camera * vec4(o, 1)).xyz, world_ray = mat3(v.camera) * ray;
	float t = 1.0, begin = 0.0;
	vec3 radiance = vec3(0);
	for (int k = 0; k < 24; ++k) {
		ivec3 at = ivec3(id, k);
		vec4 raw = imageLoad(integrated, at);
		imageStore(history, at, raw);
		float end = slice_end(float(k + 1));
		float step_t = exp(-raw.a * (end - begin));
		radiance += t * (1.0 - step_t) * raw.rgb;
		t *= step_t;
		float tau = 0.0, log_tau;
		if (v.fog.control.w > 0.0) {
			height_fog_eval_tau(v.fog, origin, world_ray, end, false, tau, log_tau);
		}
		uvec2 mask = volume_mask(tile_index(uv), -(o.z + ray.z * end));
		for (uint w = 0u; w < 2u; ++w) {
			while (mask[w] != 0u) {
				uint i = w * 32u + uint(findLSB(mask[w]));
				mask[w] &= mask[w] - 1u;
				LocalFogVolumeGPU f = lfv.volumes[i];
				tau += volume_column_tau(f, origin, world_ray, end, v.terrain_rect, v.terrain_heights.xy);
			}
		}
		float ratio = t / max(exp(-tau), 1e-4);
		imageStore(integrated, at, vec4(radiance / max(1.0 - t, 1e-5), ratio));
		begin = end;
	}
}
