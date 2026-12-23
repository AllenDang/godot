#[compute]

#version 450
#VERSION_DEFINES

#include "../cloud_density_inc.glsl"
#ifdef CLOUD_HAS_STORM
#include "../cloud_weather_inc.glsl"
#endif
layout(rgba32f, set = 0, binding = 10) uniform restrict image2D distances;
layout(rgba32f, set = 0, binding = 16) uniform readonly image2D cloud_radiance;
#ifdef CLOUD_PROC_DEEP
layout(set = 0, binding = 14) uniform sampler2D weather_max;
#define CLOUD_WEATHER_SKIP
#endif
#ifdef CLOUD_INDIRECT
layout(push_constant, std430) uniform TileOffset {
	uint virga_offset;
}
pc;
#endif
#include "screen_cloud_pass_inc.glsl"

#include "screen_cloud_virga_inc.glsl"

void main() {
#ifdef CLOUD_INDIRECT
	ivec2 id = cloud_pixel(pc.virga_offset);
#else
	ivec2 id = cloud_pixel(0u);
#endif
	if (any(greaterThanEqual(id, imageSize(radiance)))) {
		return;
	}
	vec4 meta = imageLoad(distances, id);
	float scene = meta.x, moment = meta.y;
	vec2 uv = meta.zw;
	bool has_virga = scene > 200.0 && p.rain_virga_params.x > 0.0 && p.shell.z * p.shell.w > 0.0;
	if (!has_virga && moment == 0.0) {
		return;
	}

	// A zero moment is the identity, including rain-only tiles never visited by March.
	vec4 cloud = vec4(0.0, 0.0, 0.0, 1.0);
	if (moment != 0.0) {
		cloud = imageLoad(cloud_radiance, id);
	}
	vec3 L = cloud.rgb;
	float T = cloud.a;
	if (has_virga) {
		vec3 eye, ray;
		camera_ray(uv, eye, ray);
		if (eye.y * 0.001 < p.shell.x || T >= 0.01) {
#ifdef CLOUD_HAS_STORM
			virga(eye * 0.001, ray, scene * 0.001, cloud_seed(id), cloud_discharge(), L, T, moment);
#else
			virga(eye * 0.001, ray, scene * 0.001, cloud_seed(id), L, T, moment);
#endif
		}
	}
	// March or Classify already wrote the final neutral sample on a dry miss.
	if (moment != 0.0) {
		store_cloud_sample(id, scene, uv, L, T, moment);
	}
}
