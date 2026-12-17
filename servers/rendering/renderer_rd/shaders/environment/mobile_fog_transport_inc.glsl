#ifdef USE_RADIANCE_OCTMAP_ARRAY
#define SKY_CAPTURE_SAMPLER sampler2DArray
#else
#define SKY_CAPTURE_SAMPLER sampler2D
#endif

#define SKY_CAPTURE_CURRENT SKY_CAPTURE_SAMPLER(radiance_octmap, DEFAULT_SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP)
#define SKY_CAPTURE_NEXT SKY_CAPTURE_SAMPLER(radiance_octmap_next, DEFAULT_SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP)
#include "sky_capture_sample_inc.glsl"
#undef SKY_CAPTURE_CURRENT
#undef SKY_CAPTURE_NEXT
#undef SKY_CAPTURE_SAMPLER

vec4 sample_sky_radiance(vec3 direction, float layer, float lod) {
	return sample_capture_pair(direction, layer, lod, scene_data_block.data.radiance_border_size, scene_data_block.data.sky_capture_data,
			scene_data_block.data.sky_capture_fallback.rgb, scene_data_block.data.sky_capture_old_xform, scene_data_block.data.sky_capture_next_xform);
}

#ifdef USE_RADIANCE_OCTMAP_ARRAY
// Sample two adjacent roughness layers using a single octahedral projection & capture orientation transform.
vec3 sample_sky_radiance_pair(vec3 direction, float layer_a, float layer_b, float blend, float lod) {
	vec2 border = vec2(scene_data_block.data.radiance_border_size, 1.0 - 2.0 * scene_data_block.data.radiance_border_size);
#if defined(ANGE_TILE_LIGHTING_PASS) || defined(ANGE_FORWARD_VIEW_FEATURES)
	if (!ange_sky_capture_blend_enabled()) {
		vec2 old_uv = vec3_to_oct_with_border(direction, border);
		vec3 sa = textureLod(sampler2DArray(radiance_octmap, DEFAULT_SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP), vec3(old_uv, layer_a), lod).rgb;
		if (blend <= 0.0) {
			return sa;
		}
		vec3 sb = textureLod(sampler2DArray(radiance_octmap, DEFAULT_SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP), vec3(old_uv, layer_b), lod).rgb;
		return mix(sa, sb, blend);
	}
#endif
	uint fogged_maps = uint(scene_data_block.data.sky_capture_data.w);
	vec3 old_direction = (fogged_maps & 1u) != 0u ? scene_data_block.data.sky_capture_old_xform * direction : direction;
	vec2 old_uv = vec3_to_oct_with_border(old_direction, border);
	vec3 old_a = textureLod(sampler2DArray(radiance_octmap, DEFAULT_SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP), vec3(old_uv, layer_a), lod).rgb;
	vec3 old_s = (blend > 0.0) ? mix(old_a, textureLod(sampler2DArray(radiance_octmap, DEFAULT_SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP), vec3(old_uv, layer_b), lod).rgb, blend) : old_a;
	if (scene_data_block.data.sky_capture_data.x == 0.0) {
		return old_s;
	}
	vec3 old_rgb = scene_data_block.data.sky_capture_data.z > 0.0 ? old_s : scene_data_block.data.sky_capture_fallback.rgb;
	vec3 result = old_rgb;
	if (scene_data_block.data.sky_capture_data.y > 0.0) {
		vec3 next_direction = (fogged_maps & 2u) != 0u ? scene_data_block.data.sky_capture_next_xform * direction : direction;
		vec2 next_uv = vec3_to_oct_with_border(next_direction, border);
		vec3 next_a = textureLod(sampler2DArray(radiance_octmap_next, DEFAULT_SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP), vec3(next_uv, layer_a), lod).rgb;
		vec3 next_rgb = (blend > 0.0) ? mix(next_a, textureLod(sampler2DArray(radiance_octmap_next, DEFAULT_SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP), vec3(next_uv, layer_b), lod).rgb, blend) : next_a;
		result = mix(old_rgb, next_rgb, scene_data_block.data.sky_capture_data.y);
	}
	return result;
}
#endif

#ifndef SKY_RADIANCE_SAMPLE_ONLY
bool native_ap_enabled() {
#ifdef USE_MULTIVIEW
	return scene_data.aerial_perspective[ViewIndex] > 0.0;
#else
	return scene_data.aerial_perspective.x > 0.0;
#endif
}
AirSegment native_ap_process_ray(const vec2 uv, const float distance_m) {
	vec4 spectral = scene_data.air.ap_extinction_ratio_and_start;
	if (distance_m <= spectral.w) {
		return air_identity();
	}
	ivec3 ap_dim = textureSize(sampler3D(aerial_perspective_volume, DEFAULT_SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP), 0);
	vec3 coord = ap_sample_coord(uv, distance_m, spectral.w, ap_dim);
#ifdef USE_MULTIVIEW
	if (ViewIndex == 1) {
		return eval_chromatic_ap(textureLod(sampler3D(aerial_perspective_volume_eye1, DEFAULT_SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP), coord, 0.0), spectral.xyz);
	}
#endif
	return eval_chromatic_ap(textureLod(sampler3D(aerial_perspective_volume, DEFAULT_SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP), coord, 0.0), spectral.xyz);
}

AirSegment native_ap_process(const vec3 vertex) {
	vec3 origin_view = vec3(0.0);
#ifdef USE_MULTIVIEW
	origin_view = scene_data.eye_offset[ViewIndex].xyz;
#endif
	vec2 uv = gl_FragCoord.xy * scene_data.screen_pixel_size;
	if (scene_data.height_fog_view.x > 0.0) {
		vec2 ndc = uv * 2.0 - 1.0;
		vec4 a = inv_projection_matrix * vec4(ndc, 1.0, 1.0);
		vec4 b = inv_projection_matrix * vec4(ndc, 0.5, 1.0);
		vec3 near_p = a.xyz / a.w;
		vec3 ray = b.xyz / b.w - near_p;
		origin_view += near_p - ray * (near_p.z / ray.z);
	}
	return native_ap_process_ray(uv, length(vertex - origin_view));
}

vec4 native_height_fog_interval(const HeightFogData fog, const vec3 origin_view, const vec3 view_ray, const float distance_to_surface) {
	if (fog.control.w == 0.0 || fog.control.x == 0.0 || distance_to_surface <= fog.density.w) {
		return vec4(0.0, 0.0, 0.0, 1.0);
	}
	// Row-major 3x4 inv_view_matrix (orthonormal 3x3) -> world_dir is already unit length.
	vec3 ray = vec3(
			dot(scene_data.inv_view_matrix[0].xyz, view_ray),
			dot(scene_data.inv_view_matrix[1].xyz, view_ray),
			dot(scene_data.inv_view_matrix[2].xyz, view_ray));
	vec3 origin = vec3(
			dot(scene_data.inv_view_matrix[0], vec4(origin_view, 1.0)),
			dot(scene_data.inv_view_matrix[1], vec4(origin_view, 1.0)),
			dot(scene_data.inv_view_matrix[2], vec4(origin_view, 1.0)));
	float tau;
	float log_tau;
	bool direct_tau = height_fog_eval_tau(fog, origin, ray, distance_to_surface, false, tau, log_tau);
	float raw_transmittance = exp2(-tau * 1.44269504089);
	float transmittance = max(raw_transmittance, 1.0 - fog.control.x);
	if (raw_transmittance >= 1.0 - 1e-6) {
		return vec4(0.0, 0.0, 0.0, 1.0);
	}
	bool capture_ready = scene_data.height_fog_view.y == 0.0 && scene_data.height_fog_view.z > 0.0;
	vec3 capture_color = vec3(0.0);
	if (capture_ready && fog.source.w > 0.0 && transmittance < 1.0 - 1e-6) {
		vec3 radiance_ray = scene_data.radiance_inverse_xform * view_ray;
		float roughness_layer = height_fog_roughness(fog.options.x, fog.density.w, distance_to_surface, false) * MAX_ROUGHNESS_LOD;
#ifdef USE_RADIANCE_OCTMAP_ARRAY
		float low_layer = floor(roughness_layer);
		float frac_layer = roughness_layer - low_layer;
		capture_color = sample_sky_radiance_pair(radiance_ray, low_layer, min(low_layer + 1.0, MAX_ROUGHNESS_LOD), frac_layer, 0.0);
#else
		capture_color = sample_sky_radiance(radiance_ray, 0.0, roughness_layer).rgb;
#endif
	}
	return height_fog_integrate_from_tau(fog, ray, distance_to_surface, false, capture_color, capture_ready, tau, log_tau, direct_tau, raw_transmittance, transmittance);
}

vec4 native_height_fog_process_ray(const vec3 origin_view, const vec3 view_ray, const float distance_to_surface) {
	return native_height_fog_interval(scene_data.height_fog, origin_view, view_ray, distance_to_surface);
}
vec4 native_height_fog_process(const vec3 vertex) {
	if (scene_data.height_fog.control.w == 0.0 || scene_data.height_fog.control.x == 0.0) {
		return vec4(0.0, 0.0, 0.0, 1.0);
	}
	vec3 origin_view = vec3(0.0);
#ifdef USE_MULTIVIEW
	origin_view = scene_data.eye_offset[ViewIndex].xyz;
#endif
	if (scene_data.height_fog_view.x > 0.0) {
		vec2 ndc = gl_FragCoord.xy * scene_data.screen_pixel_size * 2.0 - 1.0;
		vec4 near_h = inv_projection_matrix * vec4(ndc, 1.0, 1.0);
		vec4 far_h = inv_projection_matrix * vec4(ndc, 0.0, 1.0);
		vec3 near_point = near_h.xyz / near_h.w;
		vec3 parallel_ray = far_h.xyz / far_h.w - near_point;
		origin_view += near_point - parallel_ray * (near_point.z / parallel_ray.z);
	}
	vec3 segment = vertex - origin_view;
	float dist2 = dot(segment, segment);
	float inv_dist = inversesqrt(max(dist2, 1e-20));
	float distance_to_surface = dist2 * inv_dist;
	if (distance_to_surface <= scene_data.height_fog.density.w) {
		return vec4(0.0, 0.0, 0.0, 1.0);
	}
	vec3 view_ray = segment * inv_dist;
	return native_height_fog_process_ray(origin_view, view_ray, distance_to_surface);
}

float native_height_fog_transmittance_ray(const vec3 origin_view, const vec3 view_ray, const float distance_to_surface) {
	if (scene_data.height_fog.control.w == 0.0 || scene_data.height_fog.control.x == 0.0 || distance_to_surface <= scene_data.height_fog.density.w) {
		return 1.0;
	}
	vec3 ray = vec3(
			dot(scene_data.inv_view_matrix[0].xyz, view_ray),
			dot(scene_data.inv_view_matrix[1].xyz, view_ray),
			dot(scene_data.inv_view_matrix[2].xyz, view_ray));
	vec3 origin = vec3(
			dot(scene_data.inv_view_matrix[0], vec4(origin_view, 1.0)),
			dot(scene_data.inv_view_matrix[1], vec4(origin_view, 1.0)),
			dot(scene_data.inv_view_matrix[2], vec4(origin_view, 1.0)));
	return height_fog_transmittance(scene_data.height_fog, origin, ray, distance_to_surface);
}

float native_height_fog_transmittance(const vec3 vertex) {
	if (scene_data.height_fog.control.w == 0.0 || scene_data.height_fog.control.x == 0.0) {
		return 1.0;
	}
	vec3 origin_view = vec3(0.0);
#ifdef USE_MULTIVIEW
	origin_view = scene_data.eye_offset[ViewIndex].xyz;
#endif
	if (scene_data.height_fog_view.x > 0.0) {
		vec2 ndc = gl_FragCoord.xy * scene_data.screen_pixel_size * 2.0 - 1.0;
		vec4 near_h = inv_projection_matrix * vec4(ndc, 1.0, 1.0);
		vec4 far_h = inv_projection_matrix * vec4(ndc, 0.0, 1.0);
		vec3 near_point = near_h.xyz / near_h.w;
		vec3 parallel_ray = far_h.xyz / far_h.w - near_point;
		origin_view += near_point - parallel_ray * (near_point.z / parallel_ray.z);
	}
	vec3 segment = vertex - origin_view;
	float dist2 = dot(segment, segment);
	float inv_dist = inversesqrt(max(dist2, 1e-20));
	float distance_to_surface = dist2 * inv_dist;
	if (distance_to_surface <= scene_data.height_fog.density.w) {
		return 1.0;
	}
	return native_height_fog_transmittance_ray(origin_view, segment * inv_dist, distance_to_surface);
}
#endif // SKY_RADIANCE_SAMPLE_ONLY
