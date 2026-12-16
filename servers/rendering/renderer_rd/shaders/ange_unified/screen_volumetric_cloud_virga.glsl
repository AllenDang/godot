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
#endif
#ifdef CLOUD_INDIRECT
layout(push_constant, std430) uniform TileOffset { uint virga_offset; } pc;
#endif
#include "screen_cloud_pass_inc.glsl"

// Integrate the rain layer separately so rays from above and below the deck
// compose in the correct order, including pixels where no cloud was hit.
#ifdef CLOUD_HAS_STORM
void virga(vec3 eye, vec3 ray, float scene, float seed, Discharge bolt, inout vec3 L, inout float T, inout float moment) {
#else
void virga(vec3 eye, vec3 ray, float scene, float seed, inout vec3 L, inout float T, inout float moment) {
#endif
	float dy = abs(ray.y) < 1e-6 ? 1e-6 : ray.y;
	vec2 bounds = (vec2(0.0, p.shell.x) - eye.y) / dy;
	float start = max(0.2, min(bounds.x, bounds.y));
	float end = min(min(18.0, scene), max(bounds.x, bounds.y));
	if (end <= start) return;
	vec2 wind_fall = p.wind.zw * (1.0 / 0.72);
#ifdef CLOUD_PROC_DEEP
	// The back-traced column is affine in t. A cell of width D covers a
	// centred span of 2D - 0.5 km, including filtering and rounding margins.
	// Fall back to integration for large inputs where cancellation can eat that margin.
	vec2 extent = abs(ray.xz + wind_fall * ray.y) * (end - start);
	float span = max(extent.x, extent.y);
	if (span <= 31.5 && all(lessThan(abs(eye.xz), vec2(32768.0))) &&
			max(abs(eye.y), abs(p.shell.x)) < 1024.0 && all(lessThanEqual(abs(wind_fall), vec2(32.0))) &&
			all(lessThanEqual(abs(ray), vec3(2.0)))) {
		float lod = span <= 3.5 ? (span <= 1.5 ? 0.0 : 1.0) : (span <= 7.5 ? 2.0 : (span <= 15.5 ? 3.0 : 4.0));
		vec3 mid = eye + ray * (0.5 * (start + end));
		vec2 centre = mid.xz - p.wind.xy - wind_fall * (p.shell.x - mid.y);
		if (textureLod(weather_max, centre / 64.0, lod).g == 0.0) return;
	}
#endif
	float ds = (end - start) * (1.0 / 16.0);
	float mu_sun = dot(ray, p.sun.xyz);
	vec3 sun = incident(p.sun, p.shell.x * 0.5) * smoothstep(-0.04, 0.02, p.sun.y);
	vec3 source = cloud_ambient(ray) * 0.55 + sun * (hg(mu_sun, 0.75) * (1.0 / (4.0 * PI)));
#ifdef CLOUD_HAS_STORM
	source *= mix(vec3(1), vec3(0.21, 0.29, 0.42), p.rain_virga_params.y);
#endif
	vec3 sun_streak = sun * (0.018 * hg(mu_sun, 0.85));
	float inv_shell_x = 1.0 / max(p.shell.x, 1e-4);
	float fall_bias = p.rain_virga_params.z * 0.012;
	float neg_ds_log2 = -1.44269504 * ds;
#ifdef CLOUD_HAS_STORM
	bool has_bolt = p.lightning_color_intensity.a > 0.0;
#endif
	vec3 rain_L = vec3(0);
	float rain_T = 1.0, rain_moment = 0.0;
	for (int i = 0; i < 16 && rain_T >= 0.01; ++i) {
		float jitter = fract(seed + float(i) * 0.754878);
		float t = start + ds * (float(i) + jitter);
		vec3 pos = eye + ray * t;
		// Trace a falling column back to its generating cell at 12 m/s.
		vec2 coord = pos.xz - p.wind.xy - wind_fall * (p.shell.x - pos.y);
#ifdef CLOUD_PROC_DEEP
		float mask = textureLod(weather_tex, coord * (1.0 / 64.0), 0.0).b;
#else
		vec4 cell = textureLod(weather_tex, coord * (1.0 / 64.0), 0.0);
		float mask = p.ground.w > 0.0 ? smoothstep(0.5, 0.9, cell.r) : cell.b;
#endif
		if (mask <= 0.0) continue;
		float falloff = smoothstep(0.2, 0.9, t) * smoothstep(0.0, 0.38, pos.y * inv_shell_x);
		// A falling drop trails the moving cell. Two transverse scales
		// separate broad shafts from the narrow, fast-falling streaks.
		float fall = pos.y + fall_bias;
		float curtain = textureLod(erosion_tex, vec3(coord * 1.4, fall * 0.45), 0.0).r;
		float streak = textureLod(erosion_tex, vec3(coord * 6.0, fall * 1.8), 0.0).g;
		float sigma = p.rain_virga_params.x * mask * falloff * (0.10 + curtain * (0.34 + 1.2 * smoothstep(0.36, 0.72, streak)));
		float w = rain_T * (1.0 - exp2(sigma * neg_ds_log2));
		vec3 lit = source + sun_streak * streak;
#ifdef CLOUD_HAS_STORM
		if (has_bolt) {
			float d2 = discharge_distance_sq(bolt, pos);
			lit += 0.20 * bolt.flash * exp2(-2.308312 * sqrt(d2)) / (1.0 + d2);
		}
#endif
		rain_L += w * lit;
		rain_moment += w * t;
		rain_T -= w;
	}
	if (eye.y < p.shell.x) {
		L = rain_L + rain_T * L;
		moment = rain_moment + rain_T * moment;
	} else {
		L += T * rain_L;
		moment += T * rain_moment;
	}
	T *= rain_T;
}

void main() {
#ifdef CLOUD_INDIRECT
	ivec2 id = cloud_pixel(pc.virga_offset);
#else
	ivec2 id = cloud_pixel(0u);
#endif
	if (any(greaterThanEqual(id, imageSize(radiance)))) return;
	vec4 meta = imageLoad(distances, id);
	float scene = meta.x, moment = meta.y;
	vec2 uv = meta.zw;
	bool has_virga = scene > 200.0 && p.rain_virga_params.x > 0.0 && p.shell.z * p.shell.w > 0.0;
	if (!has_virga && moment == 0.0) return;

	// A zero moment is the identity, including rain-only tiles never visited by March.
	vec4 cloud = vec4(0.0, 0.0, 0.0, 1.0);
	if (moment != 0.0) cloud = imageLoad(cloud_radiance, id);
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
	if (moment != 0.0) store_cloud_sample(id, scene, uv, L, T, moment);
}
