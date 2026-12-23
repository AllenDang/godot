#[compute]

#version 450
#VERSION_DEFINES

#ifndef CLOUD_NO_TERRAIN
#define CLOUD_TERRAIN
#endif
#include "../half_inc.glsl"
#ifdef EXPLICIT_FP16
// This pass rounds all four orders to half before using them (including powder).
#define CLOUD_HALF_ORDERS
#endif
#include "../cloud_density_inc.glsl"
#ifdef CLOUD_HAS_STORM
#include "../cloud_weather_inc.glsl"
#endif
// Reprojection needs the selected UV in zw before writing RG32F history.
layout(rgba32f, set = 0, binding = 10) uniform writeonly image2D distances;
#ifdef CLOUD_DEFER_POST
// Preserve the pre-attenuation HDR range and the unrounded T used for
// rain ordering, the 0.01 cutoff and the optical distance denominator.
layout(rgba32f, set = 0, binding = 16) uniform writeonly image2D cloud_radiance;
#endif
#include "screen_cloud_pass_inc.glsl"
#include "screen_cloud_ray_inc.glsl"

#if defined(CLOUD_PROC_DEEP) && !defined(CLOUD_HAS_VIRGA)
layout(set = 0, binding = 14) uniform sampler2D weather_max;
// Each mip has a full one-cell halo. Reserve 0.0625 km for bilinear
// filtering and 0.1875 km for rounding at each end, then subtract shear.
const float WEATHER_COORD_LIMIT = 32768.0;
const float WEATHER_SPAN = 1.5;

// A lifted probe must resume normal sampling at exactly its original
// distance and step index. Return true only after consuming a clear run.
bool skip_empty_probes(vec2 offset, vec2 ray, float span, float end, float coarse, int budget,
		inout float start, inout int i, inout float probe) {
	float limit = min(end, start + max(coarse, span));
	// Long strides test just the original probe.
	float mid = coarse > span ? probe : 0.5 * (start + limit);
	vec2 center = (offset + ray * mid) + p.eye.xz - p.wind.xy + 0.5 * p.wind.zw;
	if (textureLod(weather_max, center / 64.0, 0.0).r != 0.0) {
		return false;
	}

	// Only try a longer run after a clear base tap. Keep the proven
	// interval on a miss. No mip state survives this probe.
	if (limit < end) {
		// At level m the allowed run grows by 2 * (2^m - 1) km.
		int lod = clamp(findMSB(int(end - start - span + 2.0)) - 1, 1, 4);
		float wide = min(end, start + (span + float((2 << lod) - 2)));
		if (wide >= (start + coarse) + coarse) {
			vec2 mid_wide = (offset + ray * (0.5 * (start + wide))) + p.eye.xz - p.wind.xy + 0.5 * p.wind.zw;
			if (textureLod(weather_max, mid_wide / 64.0, float(lod)).r == 0.0) {
				limit = wide;
			}
		}
	}

#ifdef CLOUD_TERRAIN
	bool check_ridges = !outside_relief((offset + ray * start + p.eye.xz) * 1000.0,
			(offset + ray * limit + p.eye.xz) * 1000.0);
#endif
	for (;;) {
#ifdef CLOUD_TERRAIN
		// Relief is the only remaining source of coverage. Test each
		// actual probe since a narrow ridge can lie between the endpoints.
		if (check_ridges && ridge_lift(ridge_height((offset + ray * probe + p.eye.xz) * 1000.0)) > 0.0) {
			return false;
		}
#endif
		start = min(end, start + coarse);
		float next = start + coarse;
		if (i + 1 >= budget || start >= end || next > limit) {
			break;
		}
		++i;
		probe = min(end, start + 0.5 * coarse);
	}
	return true;
}
#endif

#ifdef CLOUD_HAS_VIRGA
#include "screen_cloud_virga_inc.glsl"
#endif

void main() {
	ivec2 id = cloud_pixel(0u);
	if (any(greaterThanEqual(id, imageSize(radiance)))) {
		return;
	}
	vec2 uv, inner;
	vec3 ray, offset;
	float scene, start, stop;
#ifdef CLOUD_HAS_VIRGA
	bool has_clouds = cloud_interval(id, uv, scene, ray, offset, inner, start, stop);
	bool px_virga = scene > 200.0 && p.rain_virga_params.x > 0.0 && p.shell.z * p.shell.w > 0.0;
	if (!has_clouds && !px_virga) {
		imageStore(radiance, id, vec4(0.0, 0.0, 0.0, 1.0));
		imageStore(distances, id, vec4(scene, 0.0, uv));
		return;
	}
#else
	if (!cloud_interval(id, uv, scene, ray, offset, inner, start, stop)) {
		imageStore(radiance, id, vec4(0.0, 0.0, 0.0, 1.0));
		imageStore(distances, id, vec4(scene, 0.0, uv));
		return;
	}
#endif
	vec3 L = vec3(0);
	float T = 1.0, moment = 0.0;
#ifdef CLOUD_HAS_STORM
	Discharge bolt = cloud_discharge();
#endif
	float seed = cloud_seed(id);
#ifdef CLOUD_HAS_VIRGA
	if (has_clouds) {
#else
	{
#endif
		float solar = smoothstep(-0.065, -0.026, p.sun.y);
		float mid = p.shell.x + p.shell.y * 0.5;
		vec3 sun = incident(p.sun, mid) * solar;
		vec3 moon = lunar_incident(mid, 1.0 - solar);
		int body = dot(sun, sun) >= dot(moon, moon) ? 0 : 1;
		vec3 light = body == 0 ? p.sun.xyz : p.moon.xyz;
		vec3 ambient = cloud_ambient(ray);
		// Avoid FP16 ternary (triggers Adreno 730 QGLC slow-path miscompile on hvec4).
		vec4 ps = (dot(sun, sun) > 1e-12) ? scattering(dot(ray, p.sun.xyz)) : vec4(0.0);
		vec4 pm = (dot(moon, moon) > 1e-12) ? scattering(dot(ray, p.moon.xyz)) : vec4(0.0);
		hvec4 phase_s = hvec4(ps), phase_m = hvec4(pm);
		hvec3 h_sun = hvec3(sun), h_moon = hvec3(moon);
		vec3 bounce = p.ground.rgb * (ambient + (sun + moon) * max(0.0, light.y) / PI) * 0.48;
		bool high = view.settings.z >= 2.0;
		bool ultra = view.settings.z >= 3.0;
#if defined(CLOUD_PROC_DEEP) && !defined(CLOUD_HAS_VIRGA)
		// For 0 < h < 1, centring shear at h = 0.5 costs half its
		// extent on each axis. Shorten the interval in stronger winds.
		float span = WEATHER_SPAN - max(abs(p.wind.z), abs(p.wind.w));
		// At coverage >= 0.84 even the minimum generated cover is
		// (0.84 - 1) * 1.85 + 0.30 = 0.004, above one UNORM8 step.
		bool can_skip = p.shell.z < 0.84 && span > 0.0 && all(lessThanEqual(abs(ray.xz), vec2(1.0))) &&
				all(lessThan(max(abs(offset.xz), abs(p.eye.xz)), vec2(WEATHER_COORD_LIMIT)));
#endif
		// A grazing ray can leave the shell through its inner wall and
		// enter again. March only the occupied intervals, in front-to-back order.
		for (int segment = 0; segment < 2; ++segment) {
			float end = inner.x > start && inner.y > inner.x ? min(stop, inner.x) : stop;
			float coarse = (end - start) / (ultra ? 32.0 : (high ? 16.0 : 12.0));
			float fine = min(coarse * 0.5, ultra ? 0.016 : (high ? 0.036 : 0.050));
			float boundary = -1.0;
			int budget = ultra ? 56 : (high ? 24 : 18);
			for (int i = 0; i < budget && start < end && T >= 0.01; ++i) {
				Deck deck;
				float h;
				if (boundary < 0.0) {
					vec3 coord;
					float probe = min(end, start + 0.5 * coarse);
#if defined(CLOUD_PROC_DEEP) && !defined(CLOUD_HAS_VIRGA)
					if (can_skip && skip_empty_probes(offset.xz, ray.xz, span, end, coarse, budget, start, i, probe)) {
						continue;
					}
#endif
					if (base_shape_only(offset + ray * probe, deck, h, coord) <= 0.0) {
						start = min(end, start + coarse);
						continue;
					}
					// Back up half a coarse stride from the occupied midpoint.
					boundary = probe - 0.5 * coarse;
				}
				float interior = max(coarse, (end - start) / float(budget - i));
				float stride = mix(fine, interior, smoothstep(0.15, 0.30, start - boundary));
				float ds = min(end - start, stride);
				float t = start + ds * (0.15 + 0.7 * fract(seed + float(i) * 0.754878));
				vec3 pos = offset + ray * t;
				float rho = density_at(pos, deck, h);
				if (rho <= 0.0) {
					start += ds;
					if (start - boundary >= 0.30) {
						boundary = -1.0;
					}
					continue;
				}
				float tau = shadow_depth(pos, body, ultra || (high && start - boundary < 0.14), deck);
				hvec4 beer = hvec4(cloud_orders(tau));
				half powder = half(beer_powder_pre(rho, float(beer.x)));
				hvec3 multi = (h_sun * dot(phase_s, beer) + h_moon * dot(phase_m, beer)) * powder;
				vec3 source = cloud_diffuse(ambient, bounce, h) + vec3(multi);
				source *= 1.0 - 0.42 * deck.rain * (1.0 - h);
#ifdef CLOUD_HAS_STORM
				source = storm_scatter(source, bolt, pos, float(powder), rho, h);
#endif
				float fade = smoothstep(0.0, ds, scene * 0.001 - t);
				float w = T * (1.0 - exp2(-5.482241 * rho * ds * fade));
				L += w * source;
				moment += w * t;
				T -= w;
				start += ds;
			}
			if (end >= stop || inner.y >= stop || T < 0.01) {
				break;
			}
			start = inner.y;
		}
	}
#ifdef CLOUD_DEFER_POST
	// All weights are nonnegative at positive t. A miss needs only the
	// final neutral sample, just like a tile cleared by the classifier.
	if (moment == 0.0) {
		imageStore(radiance, id, vec4(0.0, 0.0, 0.0, 1.0));
	} else {
		imageStore(cloud_radiance, id, vec4(L, T));
	}
	imageStore(distances, id, vec4(scene, moment, uv));
#else
#ifdef CLOUD_HAS_VIRGA
	if (px_virga) {
		vec3 eye_km = offset + p.eye.xyz;
		if (eye_km.y < p.shell.x || T >= 0.01) {
#ifdef CLOUD_HAS_STORM
			virga(eye_km, ray, scene * 0.001, seed, bolt, L, T, moment);
#else
			virga(eye_km, ray, scene * 0.001, seed, L, T, moment);
#endif
		}
	}
#endif
	store_cloud_sample(id, scene, uv, L, T, moment);
#endif
}
