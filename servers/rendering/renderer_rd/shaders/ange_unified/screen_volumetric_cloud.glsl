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
#include "../environment/unified_air_transport_inc.glsl"
#include "screen_cloud_view_inc.glsl"
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba16f, set = 0, binding = 0) uniform writeonly image2D radiance;
layout(set = 0, binding = 6) uniform sampler2D depth_tex;
layout(set = 0, binding = 9) uniform sampler3D ap_volume;
// Half-resolution samples. Reprojection needs the selected UV in zw before writing RG32F history.
layout(rgba32f, set = 0, binding = 10) uniform writeonly image2D distances;
#if defined(CLOUD_PROC_DEEP) && !defined(CLOUD_HAS_VIRGA)
layout(set = 0, binding = 14) uniform sampler2D weather_max;
// Nearest cell k covers weather texels 8k-8 through 8k+15 (repeat).
// Bilinear filtering costs half a texel, leaving 0.9375 km from either
// cell edge. Budget 0.75 km per axis plus 0.1875 km for rounding.
const float WEATHER_COORD_LIMIT = 32768.0;
const float WEATHER_SPAN = 1.5;

// A lifted probe must resume normal sampling at exactly its original
// distance and step index. Return true only after consuming a clear run.
bool skip_empty_probes(vec2 offset, vec2 ray, float span, float end, float coarse, int budget,
		inout float start, inout int i, inout float probe) {
	float limit = min(end, start + max(coarse, span));
	// Long strides test just the original probe.
	float mid = coarse > span ? probe : 0.5 * (start + limit);
	vec2 centre = (offset + ray * mid) + p.eye.xz - p.wind.xy + 0.5 * p.wind.zw;
	if (textureLod(weather_max, centre / 64.0, 0.0).r != 0.0) return false;

#ifdef CLOUD_TERRAIN
	bool check_ridges = !outside_relief((offset + ray * start + p.eye.xz) * 1000.0,
			(offset + ray * limit + p.eye.xz) * 1000.0);
#endif
	for (;;) {
#ifdef CLOUD_TERRAIN
		// Relief is the only remaining source of coverage. Test each
		// actual probe since a narrow ridge can lie between the endpoints.
		if (check_ridges && ridge_lift(ridge_height((offset + ray * probe + p.eye.xz) * 1000.0)) > 0.0) return false;
#endif
		start = min(end, start + coarse);
		float next = start + coarse;
		if (i + 1 >= budget || start >= end || next > limit) break;
		++i;
		probe = min(end, start + 0.5 * coarse);
	}
	return true;
}
#endif

#ifdef CLOUD_HAS_VIRGA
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
	float ds = (end - start) * (1.0 / 16.0);
	float mu_sun = dot(ray, p.sun.xyz);
	vec3 sun = incident(p.sun, p.shell.x * 0.5) * smoothstep(-0.04, 0.02, p.sun.y);
	vec3 source = cloud_ambient(ray) * 0.55 + sun * (hg(mu_sun, 0.75) * (1.0 / (4.0 * PI)));
#ifdef CLOUD_HAS_STORM
	source *= mix(vec3(1), vec3(0.21, 0.29, 0.42), p.rain_virga_params.y);
#endif
	vec3 sun_streak = sun * (0.018 * hg(mu_sun, 0.85));
	vec2 wind_fall = p.wind.zw * (1.0 / 0.72);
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
#endif

// (0,0), (1,1), (1,0), (0,1), without a dynamically indexed local array.
ivec2 bayer_offset(int phase) {
	return ivec2((phase ^ (phase >> 1)) & 1, phase & 1);
}

void main() {
	ivec2 id = ivec2(gl_GlobalInvocationID.xy);
	if (any(greaterThanEqual(id, imageSize(radiance)))) return;
	ivec2 size = textureSize(depth_tex, 0);
	int frame = int(view.settings.w);
	// Clamp-to-edge repeats the last row/column for odd extents. Rotate
	// row-major depths into frame, frame+1, frame+2, frame+3 Bayer order.
	vec4 row = textureGather(depth_tex, vec2(id * 2 + 1) / vec2(size)).wzxy;
	vec4 depths = row.xwyz;
	if ((frame & 2) != 0) depths = depths.zwxy;
	if ((frame & 1) != 0) depths = depths.yzwx;
	float nearest = max(max(depths.x, depths.y), max(depths.z, depths.w));
	float farthest = min(min(depths.x, depths.y), min(depths.z, depths.w));
	float z = depths.x;
	int phase = frame;
	if (nearest - farthest > 0.03 * nearest) {
		// Always cover an isolated sky opening. Nearer surfaces can
		// reject a layer behind them, but cannot reconstruct a missing sky.
		bool foreground = farthest > 0.0 && ((id.x + id.y + frame) & 1) == 0;
		z = foreground ? nearest : farthest;
		// A tie belongs to the first matching Bayer phase.
		phase += z == depths.x ? 0 : (z == depths.y ? 1 : (z == depths.z ? 2 : 3));
	}
	ivec2 full_px = min(id * 2 + bayer_offset(phase), size - 1);
	vec2 uv = (vec2(full_px) + 0.5) / vec2(size);
	vec3 eye, ray;
	camera_ray(uv, eye, ray);
	float scene = scene_distance(uv, z, eye);
	vec3 offset = eye * 0.001 - p.eye.xyz;
	vec3 radial = offset + vec3(0, p.eye.y, 0);
	vec2 inner = cloud_sphere(radial, ray, p.eye.w, p.shell.x);
	vec2 outer = cloud_sphere(radial, ray, p.eye.w, p.shell.x + p.shell.y);
	vec2 ground = cloud_sphere(radial, ray, p.eye.w, 0.0);
	float stop = min(outer.y, scene * 0.001);
	if (ground.x > 0.0 && ground.y >= ground.x) stop = min(stop, ground.x);
	float start = max(0.0005, outer.x);
	if (inner.x <= start && inner.y > start) start = inner.y;
	bool has_clouds = (stop > start && p.shell.z * p.shell.w > 0.0);
#ifdef CLOUD_HAS_VIRGA
	bool has_virga = (scene > 200.0 && p.rain_virga_params.x > 0.0 && p.shell.z * p.shell.w > 0.0);
#else
	const bool has_virga = false;
#endif
	if (!has_clouds && !has_virga) {
		imageStore(radiance, id, vec4(0.0, 0.0, 0.0, 1.0));
		imageStore(distances, id, vec4(scene, 0.0, uv));
		return;
	}
	vec3 L = vec3(0);
	float T = 1.0, moment = 0.0;
#ifdef CLOUD_HAS_STORM
	Discharge bolt = cloud_discharge();
#endif
	float seed = fract(52.982 * fract(dot(vec2(id) + 5.588238 * view.settings.w, vec2(0.06711056,0.00583715))));
	if (has_clouds) {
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
			float end = inner.x > start && inner.y > inner.x ? min(stop,inner.x) : stop;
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
					if (can_skip && skip_empty_probes(offset.xz, ray.xz, span, end, coarse, budget, start, i, probe)) continue;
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
					if (start - boundary >= 0.30) boundary = -1.0;
					continue;
				}
				float tau = shadow_depth(pos, body, ultra || (high && start - boundary < 0.14), deck);
				hvec4 beer = hvec4(cloud_orders(tau));
				half powder = half(beer_powder_pre(rho, float(beer.x)));
				hvec3 multi = (h_sun * dot(phase_s, beer) + h_moon * dot(phase_m, beer)) * powder;
				vec3 source = cloud_diffuse(ambient, bounce, h) + vec3(multi);
				source *= 1.0 - 0.42 * deck.rain * (1.0-h);
#ifdef CLOUD_HAS_STORM
				source = storm_scatter(source, bolt, pos, float(powder), rho, h);
#endif
				float fade = smoothstep(0.0,ds,scene*0.001-t);
				float w = T * (1.0 - exp2(-5.482241 * rho * ds * fade));
				L += w * source;
				moment += w*t;
				T -= w;
				start += ds;
			}
			if (end >= stop || inner.y >= stop || T < 0.01) break;
			start = inner.y;
		}
	}
#ifdef CLOUD_HAS_VIRGA
	if (has_virga && scene > 200.0 && (eye.y * 0.001 < p.shell.x || T >= 0.01)) {
#ifdef CLOUD_HAS_STORM
		virga(eye * 0.001, ray, scene * 0.001, seed, bolt, L, T, moment);
#else
		virga(eye * 0.001, ray, scene * 0.001, seed, L, T, moment);
#endif
	}
#endif
	float mean_m = 1000.0 * moment / max(1.0-T,1e-6);
	if (mean_m > view.spectral.w && view.settings.y > 0.0) {
		vec3 q = ap_sample_coord(uv,mean_m,view.spectral.w,textureSize(ap_volume,0));
		AirSegment air = eval_chromatic_ap(textureLod(ap_volume,q,0.0),view.spectral.rgb);
		L = L * air.transmittance + air.inscatter * (1.0-T);
	}
	imageStore(radiance,id,vec4(min(L * view.settings.x, vec3(64000.0)),T));
	imageStore(distances,id,vec4(scene, mean_m, uv));
}
