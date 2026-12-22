#include "../environment/water_view_inc.glsl"

vec2 camera_water_bounds() {
	// CPU bounds for flat water, or the current GPU profile's displaced bounds.
	return ange_unified.water_profile_control.yz;
}

struct CameraWaterTransport {
	vec3 transmittance;
	vec3 inscatter;
	float coverage;
	float water_d;
};

CameraWaterTransport camera_water_transport_ray_submerged(vec3 vertex, vec3 ray_dir, float ray_len, bool receive_air_fog, bool fully_submerged) {
	vec2 uv = gl_FragCoord.xy * scene_data.screen_pixel_size;
	float time = ange_unified.water_ray_controls.y > .5 ? 0. : scene_data.time;
	float d = wave_water_distance(ange_unified.waterline, uv, time, ange_unified.water_near_profile, ange_unified.water_profile_control.x);
	// Evaluate coverage before branching so fwidth(d) stays in uniform control flow,
	// then skip transmission + duplicate height fog + shafts on completely dry pixels.
	float coverage = fully_submerged ? 1.0 : camera_water_coverage(d);
	CameraWaterTransport medium;
	medium.transmittance = vec3(1.0);
	medium.inscatter = vec3(0.0);
	medium.coverage = coverage;
	medium.water_d = d;
	if (coverage <= 0.0) {
		return medium;
	}
#ifdef ANGE_TILE_LIGHTING_PASS
	bool ortho = (tile_view_features & TILE_ORTHO_CAMERA) != 0u;
#else
	bool ortho = projection_matrix[3][3] > 0.5;
#endif
	vec3 ray = ortho ? vec3(0.0, 0.0, -1.0) : ray_dir;
	float near_distance = scene_data.z_near / max(-ray.z, 1e-5);
	float distance_m = max((ortho ? -vertex.z : ray_len) - near_distance, 0.0);
	float up = dot(scene_data.inv_view_matrix[1].xyz, ray);
#ifdef MODE_WATER_UNDERSIDE
	// This fragment is the actual displaced exit point of the camera ray.
	float wet_length = distance_m;
#else
	float wet_length = up > 0.0 ? min(distance_m, max(-d, 0.0) / up) : distance_m;
#endif
	vec3 wet_T = water_scene_transmission(ange_unified.water_extinction.rgb, wet_length);
	vec4 air = vec4(0.0, 0.0, 0.0, 1.0);
#if !defined(FOG_DISABLED) && (defined(TILE_NATIVE_FOG) || (!defined(ANGE_TILE_LIGHTING_PASS) && !defined(MODE_RENDER_DEPTH) && !defined(MODE_RSM)))
#ifdef ANGE_TILE_LIGHTING_PASS
	receive_air_fog = receive_air_fog && (tile_view_features & TILE_NATIVE_HEIGHT_FOG) != 0u;
#endif
	float air_length = distance_m - wet_length;
	if (receive_air_fog && air_length > 0.0 && scene_data.height_fog.options.z > 0.0) {
		air = native_height_fog_process_ray(vertex - ray * air_length, ray, air_length);
	}
#endif
	medium.transmittance = wet_T * air.a;
	medium.inscatter = (ange_unified.water_scatter.rgb * (1.0 - wet_T) + wet_T * air.rgb) * scene_data.emissive_exposure_normalization;
	if (d >= 0.0) {
		return medium;
	}
#ifdef ANGE_TILE_LIGHTING_PASS
	bool precomputed = (tile_view_features & TILE_WATER_SHAFTS_PRECOMPUTED) != 0u;
#elif defined(UBERSHADER)
	bool precomputed = ange_unified.water_reflection_params.z > 0.5;
#else
	bool precomputed = ange_fwd_feature(FWD_WATER_SHAFTS_PRECOMPUTED);
#endif
	if (precomputed) {
		float exit_depth = up > 0. ? min(18., -d / up) : 18.;
		ivec2 shaft_size = (ivec2(scene_data.viewport_size) + 1) / 2;
		medium.inscatter += water_path_light(water_shafts, shaft_size, uv, wet_length, exit_depth) * scene_data.emissive_exposure_normalization;
	} else if (scene_data.directional_light_count > 0u && ange_unified.water_ray_controls.x > 0.0) {
		mat4 world = transpose(mat4(scene_data.inv_view_matrix[0], scene_data.inv_view_matrix[1],
				scene_data.inv_view_matrix[2], vec4(0.0, 0.0, 0.0, 1.0)));
		vec3 start = (world * vec4(vertex - ray * distance_m, 1.0)).xyz;
		medium.inscatter += water_sun_shafts(start, mat3(world) * ray, d, wet_length,
									mat3(world) * directional_lights.data[0].direction,
									directional_lights.data[0].color * directional_lights.data[0].energy,
									ange_unified.water_extinction.rgb, scene_data.time, ange_unified.water_ray_controls.xy) *
				scene_data.emissive_exposure_normalization;
	}
	return medium;
}

CameraWaterTransport camera_water_transport_ray(vec3 vertex, vec3 ray_dir, float ray_len, bool receive_air_fog) {
	bool fully_submerged = water_view_fully_submerged_bounds(camera_water_bounds());
	return camera_water_transport_ray_submerged(vertex, ray_dir, ray_len, receive_air_fog, fully_submerged);
}

CameraWaterTransport camera_water_transport_for(vec3 vertex, bool receive_air_fog) {
	float vlen2 = dot(vertex, vertex);
	float vinv = inversesqrt(max(vlen2, 1e-20));
	return camera_water_transport_ray(vertex, vertex * vinv, vlen2 * vinv, receive_air_fog);
}
vec3 camera_water_color(vec3 lit, CameraWaterTransport medium) {
	return lit * medium.transmittance + medium.inscatter;
}

vec3 camera_water_lens_with_d_bounds(vec3 lit, float d, vec2 wl_bounds) {
	float fade = ange_unified.water_reflection_params.w;
	if (ange_unified.water_extinction.w == 0.0 && fade <= 0.0) {
		return lit;
	}
	if (!water_lens_needed_bounds(wl_bounds, fade)) {
		return max(vec3(0.0), lit);
	}
	vec2 uv = gl_FragCoord.xy * scene_data.screen_pixel_size;
	return water_lens(lit, uv, d, fade);
}

vec3 camera_water_lens_with_d(vec3 lit, float d) {
	float fade = ange_unified.water_reflection_params.w;
	if (ange_unified.water_extinction.w == 0.0 && fade <= 0.0) {
		return lit;
	}
	if (fade <= 0.0 && !water_lens_needed_bounds(camera_water_bounds(), fade)) {
		return max(vec3(0.0), lit);
	}
	vec2 uv = gl_FragCoord.xy * scene_data.screen_pixel_size;
	return water_lens(lit, uv, d, fade);
}

vec3 camera_water_lens(vec3 lit) {
	float fade = ange_unified.water_reflection_params.w;
	if (ange_unified.water_extinction.w == 0.0 && fade <= 0.0) {
		return lit;
	}
	if (fade <= 0.0 && !water_lens_needed_bounds(camera_water_bounds(), fade)) {
		return max(vec3(0.0), lit);
	}
	float time = ange_unified.water_ray_controls.y > .5 ? 0. : scene_data.time;
	vec2 uv = gl_FragCoord.xy * scene_data.screen_pixel_size;
	float d = wave_water_distance(ange_unified.waterline, uv, time, ange_unified.water_near_profile, ange_unified.water_profile_control.x);
	return water_lens(lit, uv, d, fade);
}
