#[vertex]
#version 450
#VERSION_DEFINES
void main() {
	vec2 pos = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
	gl_Position = vec4(pos * 2.0 - 1.0, 0, 1);
}

#[fragment]
#version 450
#VERSION_DEFINES
#include "screen_cloud_view_inc.glsl"
layout(set = 0, binding = 0) uniform sampler2D filtered;
#ifndef NATIVE_CLOUD
layout(set = 0, binding = 1) uniform sampler2D distances;
#endif
layout(set = 0, binding = 2) uniform sampler2D depth_tex;
#ifdef NATIVE_CLOUD
#include "../cloud_params_inc.glsl"
layout(set = 0, binding = 4) uniform sampler2D rainbow_lut;
layout(set = 0, binding = 5) uniform sampler2D moisture_field;
layout(set = 0, binding = 6) uniform sampler2D cloud_shadow_map;
#define BOW_SPECTRUM rainbow_lut
#include "../weather_light_inc.glsl"
layout(set = 0, binding = 3) uniform sampler2D weather_probe;
#endif
layout(location = 0) out vec4 cloud;

void main() {
	ivec2 pixel = ivec2(gl_FragCoord.xy);
#ifdef NATIVE_CLOUD
	cloud = texelFetch(filtered, pixel, 0);
	if (p.rain_virga_params.w <= 0.0 && p.lightning_color_intensity.w <= 0.0) {
		return;
	}
#endif
	vec2 size = vec2(textureSize(depth_tex, 0));
	vec2 uv = gl_FragCoord.xy / size;
#ifdef NATIVE_CLOUD
	vec3 eye, ray;
	camera_ray(uv, eye, ray);
#else
	vec3 eye = view.camera[3].xyz;
	if (view.drift.y > 0.5) {
		vec4 a = view.inv_projection * vec4(uv * 2.0 - 1.0, 1.0, 1.0);
		eye += mat3(view.camera) * vec3(a.xy / a.w, 0.0);
	}
#endif
	float z = texelFetch(depth_tex, pixel, 0).r;
	float scene = scene_distance(uv, z, eye);
#ifndef NATIVE_CLOUD
#ifdef WORLD_SHAFTS
	ivec2 first = ivec2(floor(gl_FragCoord.xy / 4.0 - 0.5));
	const int taps = 2;
#else
	ivec2 first = pixel / 2 - 1;
	const int taps = 3;
#endif
	ivec2 extent = textureSize(filtered, 0);
	float inv_tol = 1.0 / max(0.25, 0.025 * scene);
#ifdef WORLD_SHAFTS
	inv_tol *= mix(1.0, 0.32, smoothstep(60.0, 240.0, scene));
#endif
	vec4 sum = vec4(0);
	float weights = 0.0;
	for (int y = 0; y < taps; ++y) {
		for (int x = 0; x < taps; ++x) {
			ivec2 id = first + ivec2(x, y);
			if (any(lessThan(id, ivec2(0))) || any(greaterThanEqual(id, extent))) {
				continue;
			}
			vec4 meta = texelFetch(distances, id, 0);
			float delta = (meta.x - scene) * inv_tol;
#ifdef WORLD_SHAFTS
			// A continuous depth kernel keeps the sparse samples on steep
			// slopes from dropping to black as the four weights underflow.
			vec2 wxy = 1.0 - abs(gl_FragCoord.xy * 0.25 - 0.5 - vec2(id));
			float w = wxy.x * wxy.y / (1.0 + delta * delta);
#else
			vec2 d = (fog_sample_uv(id, size, meta.xy) - uv) * size;
			float w = exp2(-0.45 * dot(d, d) - delta * delta);
#endif
			sum += w * texelFetch(filtered, id, 0);
			weights += w;
		}
	}
// Blend ONE, SRC_ALPHA keeps the resolved scene in the attachment.
#ifdef WORLD_SHAFTS
	cloud = vec4(sum.rgb / max(weights, 0.0001), 1.0);
#else
	cloud = weights > 1e-5 ? sum / weights : vec4(0, 0, 0, 1);
#endif
#else
	vec4 weather = texelFetch(weather_probe, ivec2(0), 0);
	if (p.lightning_color_intensity.w > 0.0) {
		vec3 surface = eye + scene * ray;
		vec3 delta = texelFetch(weather_probe, ivec2(1, 0), 0).xyz - surface * 0.001;
		vec3 area = cross(dFdx(surface), dFdy(surface));
		vec3 normal = faceforward(area / max(length(area), 1e-8), ray, area);
		float irradiance = 0.003 + 0.022 * max(dot(normal, delta), 0.0) / (1.0 + dot(delta, delta));
		if (z > 0.0) {
			cloud.rgb += cloud.a * weather.rgb * (irradiance * view.settings.x);
		}
	}
	float mu = -dot(ray, p.sun.xyz);
	if (p.rain_virga_params.w > 0.0 && scene > 400.0 && mu > 0.55919 && mu < 0.78801) {
		// Sample the falling column in front of the surface, with the
		// same wind offset and light-plane projection as the cloud pass.
		float t = min(0.8 * scene, min(3500.0, max(500.0, (p.shell.x * 900.0 - eye.y) / max(ray.y, 0.01))));
		vec3 drop = (eye + ray * t) * 0.001;
		vec2 coord = drop.xz - p.wind.xy - p.wind.zw * (max(0.0, p.shell.x - drop.y) / 0.72);
		vec4 cell = textureLod(moisture_field, coord / 64.0, 0.0);
		// Residual moisture follows broken fronts even after rainfall stops.
		float mask = p.rain_virga_params.x > 0.0 ? cell.b : max(cell.b, cell.r * cell.g);
		float rain = smoothstep(0.035, 0.58, p.ground.w > 0.0 ? cell.r : mask);
		// Suspended drops persist in the gaps between shower curtains.
		float curtain = mix(0.65, 1.0, rain);
		float sunlight = weather.a;
		if (dot(p.shadow_t.xyz, p.shadow_t.xyz) > 0.0) {
			vec2 q = vec2(dot(drop, p.shadow_t.xyz) - p.shadow_t.w, dot(drop, p.shadow_b.xyz) - p.shadow_b.w) * 0.1 + 0.5;
			if (all(lessThanEqual(abs(q - 0.5), vec2(0.5)))) {
				vec2 shadow = textureLod(cloud_shadow_map, q, 0.0).rg;
				// Shadow the drops, not the camera. A shaded observer can
				// still see a bright arc across a sunlit rain curtain.
				sunlight = texelFetch(weather_probe, ivec2(3, 0), 0).w * exp(-0.55 * shadow.x * (1.0 - smoothstep(shadow.y - 120.0, shadow.y + 180.0, drop.y * 1000.0)));
			}
		}
		float moisture = p.rain_virga_params.w * sunlight * curtain * smoothstep(400.0, 1900.0, scene);
		vec4 bow = solar_bows(ray, p.sun.xyz, moisture);
		float sun_scale = clamp(p.sun.w * dot(p.gain.rgb, vec3(0.2126, 0.7152, 0.0722)), 0.7, 3.6);
		vec3 bow_rad = bow.rgb * (sun_scale * view.settings.x);
		// Match virga's depth order. Below the deck the band attenuates
		// both the cloud radiance and the scene behind the drops.
		if (eye.y < p.shell.x * 1000.0) {
			cloud.rgb = cloud.rgb * bow.a + bow_rad;
		} else {
			cloud.rgb += cloud.a * bow_rad;
		}
		cloud.a *= bow.a;
	}
#endif
}
