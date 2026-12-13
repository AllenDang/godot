#define LFV_SUN directional_lights.data[0]
#define LFV_NOISE(p) textureLod(sampler3D(local_fog_noise, SAMPLER_LINEAR_REPEAT), p, 0.0).r
#define LFV_SHADOW(uv) textureLod(sampler2D(directional_shadow_atlas, SAMPLER_LINEAR_CLAMP), uv, 0.0).r
#define LFV_TERRAIN(uv) textureLod(sampler2D(local_fog_terrain, DEFAULT_SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP), uv, 0.0).r
#include "../environment/tile_local_fog_inc.glsl"
#undef LFV_TERRAIN
#undef LFV_NOISE
#undef LFV_SHADOW
#undef LFV_SUN

vec3 native_near_origin(const vec3 vertex) {
	vec3 origin = scene_data.height_fog_view.x > 0.0 ? vec3(vertex.xy, 0.0) : vec3(0);
#ifdef USE_MULTIVIEW
	origin += scene_data.eye_offset[ViewIndex].xyz;
#endif
	return origin;
}

#ifdef LFV_TRANSMITTANCE_ONLY
float native_local_fog_transmittance(const vec3 vertex) {
#else
AirSegment native_local_fog(vec3 vertex) {
#endif
	vec3 origin = native_near_origin(vertex);
	mat4 inv_view = transpose(mat4(scene_data.inv_view_matrix[0], scene_data.inv_view_matrix[1],
			scene_data.inv_view_matrix[2], vec4(0, 0, 0, 1)));
#ifdef LFV_TRANSMITTANCE_ONLY
	return eval_tile_local_fog_transmittance(uvec2(gl_FragCoord.xy), ange_unified.capsule_and_zbin_counts.yz,
			ange_unified.zbin_depth_params, ange_unified.fog_terrain_rect,
#else
	return eval_tile_local_fog_volumes(uvec2(gl_FragCoord.xy), ange_unified.capsule_and_zbin_counts.yz,
			ange_unified.zbin_depth_params, ange_unified.capsule_and_zbin_counts.w,
			scene_data.directional_light_count > 0u, scene_data.air.cloud_shadow_params,
			scene_data.air.cloud_shadow_origin_and_rect, ange_unified.fog_terrain_rect,
#endif
			ange_unified.fog_terrain_heights, vertex, origin, inv_view);
}

#define SHAFT_TEX sampler2D(near_fog_shafts, DEFAULT_SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP)
#define SHAFT_SIZE textureSize(SHAFT_TEX, 0)
#define SHAFT_TEXEL(p) texelFetch(SHAFT_TEX, p, 0)
#include "../environment/near_shaft_sample_inc.glsl"
#undef SHAFT_TEXEL
#undef SHAFT_SIZE
#undef SHAFT_TEX

AirSegment native_near_fog(const vec3 vertex) {
	vec2 uv = gl_FragCoord.xy * scene_data.screen_pixel_size;
	vec3 origin = native_near_origin(vertex);
	float distance_m = length(vertex - origin);
	vec3 ray = (vertex - origin) / max(distance_m, 1e-6);
	HeightFogData fog = scene_data.height_fog;
	if (scene_data.air.froxel_params.x == 1.0) {
		fog.color0.rgb *= near_shaft_visibility(uv, -vertex.z);
		return air_from_fog(native_height_fog_interval(fog, origin, ray, distance_m));
	}
	float d = min(distance_m, scene_data.air.froxel_params.y);
	mat4 world = transpose(mat4(scene_data.inv_view_matrix[0], scene_data.inv_view_matrix[1], scene_data.inv_view_matrix[2], vec4(0, 0, 0, 1)));
	float tau = 0.0, log_tau;
	if (fog.control.w > 0.0) {
		height_fog_eval_tau(fog, (world * vec4(origin, 1)).xyz, mat3(world) * ray, d, false, tau, log_tau);
	}
	vec4 integrated = textureLod(sampler3D(near_fog_volume, DEFAULT_SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP), near_volume_coord(uv, d, scene_data.air.froxel_params), 0.0);
	AirSegment near_air = near_reconstruct(integrated, tau, fog.control.w > 0.0 ? fog.control.x : 1.0);
	if (distance_m <= scene_data.air.froxel_params.y) {
		return near_air;
	}
	fog.density.w = max(fog.density.w, scene_data.air.froxel_params.y);
	AirSegment far_air = air_from_fog(native_height_fog_interval(fog, origin, ray, distance_m));
	return air_compose(near_air, far_air);
}
