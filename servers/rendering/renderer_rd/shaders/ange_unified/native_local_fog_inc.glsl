vec3 native_near_origin(const vec3 vertex) {
	vec3 origin = scene_data.height_fog_view.x > 0.0 ? vec3(vertex.xy, 0.0) : vec3(0);
#ifdef USE_MULTIVIEW
	origin += scene_data.eye_offset[ViewIndex].xyz;
#endif
	return origin;
}

vec3 native_near_fog_transmittance_ray(const vec2 uv, const vec3 origin, const vec3 ray, const float distance_m) {
	HeightFogData fog = scene_data.height_fog;
	if (scene_data.air.froxel_params.x == 1.0) {
		return vec3(native_height_fog_transmittance_ray(origin, ray, distance_m));
	}
	float d = min(distance_m, scene_data.air.froxel_params.y);
	vec3 world_origin = vec3(
			dot(scene_data.inv_view_matrix[0].xyz, origin) + scene_data.inv_view_matrix[0].w,
			dot(scene_data.inv_view_matrix[1].xyz, origin) + scene_data.inv_view_matrix[1].w,
			dot(scene_data.inv_view_matrix[2].xyz, origin) + scene_data.inv_view_matrix[2].w);
	vec3 world_ray = vec3(
			dot(scene_data.inv_view_matrix[0].xyz, ray),
			dot(scene_data.inv_view_matrix[1].xyz, ray),
			dot(scene_data.inv_view_matrix[2].xyz, ray));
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

vec3 native_near_fog_transmittance(const vec3 vertex) {
	vec2 uv = gl_FragCoord.xy * scene_data.screen_pixel_size;
	vec3 origin = native_near_origin(vertex);
	vec3 seg = vertex - origin;
	float dist2 = dot(seg, seg);
	float inv_d = inversesqrt(max(dist2, 1e-12));
	float distance_m = dist2 * inv_d;
	return native_near_fog_transmittance_ray(uv, origin, seg * inv_d, distance_m);
}

#ifndef NATIVE_NEAR_FOG_TRANSMITTANCE_ONLY
#define SHAFT_TEX sampler2D(near_fog_shafts, DEFAULT_SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP)
#define SHAFT_SIZE textureSize(SHAFT_TEX, 0)
#define SHAFT_TEXEL(p) texelFetch(SHAFT_TEX, p, 0)
#include "../environment/near_shaft_sample_inc.glsl"
#undef SHAFT_TEXEL
#undef SHAFT_SIZE
#undef SHAFT_TEX

AirSegment native_near_fog_ray(const vec2 uv, const vec3 origin, const vec3 ray, const float distance_m, const float neg_vertex_z) {
	HeightFogData fog = scene_data.height_fog;
	if (scene_data.air.froxel_params.x == 1.0) {
		fog.color0.rgb *= near_shaft_visibility(uv, neg_vertex_z);
		return air_from_fog(native_height_fog_interval(fog, origin, ray, distance_m));
	}
	float d = min(distance_m, scene_data.air.froxel_params.y);
	float tau = 0.0, log_tau;
	if (fog.control.w > 0.0) {
		vec3 world_origin = vec3(
				dot(scene_data.inv_view_matrix[0].xyz, origin) + scene_data.inv_view_matrix[0].w,
				dot(scene_data.inv_view_matrix[1].xyz, origin) + scene_data.inv_view_matrix[1].w,
				dot(scene_data.inv_view_matrix[2].xyz, origin) + scene_data.inv_view_matrix[2].w);
		vec3 world_ray = vec3(
				dot(scene_data.inv_view_matrix[0].xyz, ray),
				dot(scene_data.inv_view_matrix[1].xyz, ray),
				dot(scene_data.inv_view_matrix[2].xyz, ray));
		height_fog_eval_tau(fog, world_origin, world_ray, d, false, tau, log_tau);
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

AirSegment native_near_fog(const vec3 vertex) {
	vec2 uv = gl_FragCoord.xy * scene_data.screen_pixel_size;
	vec3 origin = native_near_origin(vertex);
	vec3 seg = vertex - origin;
	float dist2 = dot(seg, seg);
	float inv_d = inversesqrt(max(dist2, 1e-12));
	float distance_m = dist2 * inv_d;
	return native_near_fog_ray(uv, origin, seg * inv_d, distance_m, -vertex.z);
}
#endif
