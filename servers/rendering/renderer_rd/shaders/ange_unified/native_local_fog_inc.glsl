vec3 native_near_origin(const vec3 vertex) {
	vec3 origin = scene_data.height_fog_view.x > 0.0 ? vec3(vertex.xy, 0.0) : vec3(0);
#ifdef USE_MULTIVIEW
	origin += scene_data.eye_offset[ViewIndex].xyz;
#endif
	return origin;
}

#ifdef NATIVE_NEAR_FOG_TRANSMITTANCE_ONLY
vec3 native_near_fog_transmittance(const vec3 vertex) {
	vec2 uv = gl_FragCoord.xy * scene_data.screen_pixel_size;
	vec3 origin = native_near_origin(vertex);
	float distance_m = length(vertex - origin);
	vec3 ray = (vertex - origin) / max(distance_m, 1e-6);
	HeightFogData fog = scene_data.height_fog;
	float d = min(distance_m, scene_data.air.froxel_params.y);
	mat4 world = transpose(mat4(scene_data.inv_view_matrix[0], scene_data.inv_view_matrix[1], scene_data.inv_view_matrix[2], vec4(0, 0, 0, 1)));
	vec3 world_origin = (world * vec4(origin, 1.0)).xyz;
	vec3 world_ray = mat3(world) * ray;
	float tau = 0.0, log_tau;
	if (fog.control.w > 0.0) {
		height_fog_eval_tau(fog, world_origin, world_ray, d, false, tau, log_tau);
	}
	vec4 integrated = textureLod(sampler3D(near_fog_volume, DEFAULT_SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP), near_volume_coord(uv, d, scene_data.air.froxel_params), 0.0);
	vec3 near_T = near_reconstruct(integrated, tau, fog.control.w > 0.0 ? fog.control.x : 1.0).transmittance;
	if (distance_m <= scene_data.air.froxel_params.y || fog.control.w == 0.0 || fog.control.x == 0.0) {
		return near_T;
	}
	fog.density.w = max(fog.density.w, scene_data.air.froxel_params.y);
	float far_tau = 0.0, far_log_tau;
	height_fog_eval_tau(fog, world_origin, world_ray, distance_m, false, far_tau, far_log_tau);
	float far_T = max(exp2(-far_tau * 1.44269504089), 1.0 - fog.control.x);
	return near_T * far_T;
}
#else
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
#endif
