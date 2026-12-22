#include "screen_cloud_view_inc.glsl"
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba16f, set = 0, binding = 0) uniform writeonly image2D radiance;
#ifdef CLOUD_INDIRECT
layout(std430, set = 0, binding = 15) readonly buffer CloudTiles {
	uint tiles[];
};
#endif

ivec2 cloud_pixel(uint tile_offset) {
#ifdef CLOUD_INDIRECT
	uint tile = tiles[tile_offset + gl_WorkGroupID.x];
	return ivec2(tile & 65535u, tile >> 16u) * 8 + ivec2(gl_LocalInvocationID.xy);
#else
	return ivec2(gl_GlobalInvocationID.xy);
#endif
}

float cloud_seed(ivec2 id) {
	return fract(52.982 * fract(dot(vec2(id) + 5.588238 * view.settings.w, vec2(0.06711056, 0.00583715))));
}

#ifndef CLOUD_DEFER_POST
#include "../environment/unified_air_transport_inc.glsl"
layout(set = 0, binding = 9) uniform sampler3D ap_volume;

void store_cloud_sample(ivec2 id, float scene, vec2 uv, vec3 L, float T, float moment) {
	float mean_m = 1000.0 * moment / max(1.0 - T, 1e-6);
	if (mean_m > view.spectral.w && view.settings.y > 0.0) {
		vec3 q = ap_sample_coord(uv, mean_m, view.spectral.w, textureSize(ap_volume, 0));
		AirSegment air = eval_chromatic_ap(textureLod(ap_volume, q, 0.0), view.spectral.rgb);
		L = L * air.transmittance + air.inscatter * (1.0 - T);
	}
	imageStore(radiance, id, vec4(min(L * view.settings.x, vec3(64000.0)), T));
	imageStore(distances, id, vec4(scene, mean_m, uv));
}
#endif
