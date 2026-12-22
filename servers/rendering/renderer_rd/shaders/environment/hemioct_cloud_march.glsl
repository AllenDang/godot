#[compute]

#version 450
#VERSION_DEFINES

#if defined(WEATHER_MAX) || defined(WEATHER_MAX_MIP)
layout(local_size_x = 8, local_size_y = 8) in;
layout(rg8, set = 0, binding = 0) uniform writeonly image2D weather_max_out;
layout(set = 0, binding = 1) uniform sampler2D weather_src;
#ifdef WEATHER_MAX_MIP
void main() {
	ivec2 id = ivec2(gl_GlobalInvocationID.xy);
	if (any(greaterThanEqual(id, imageSize(weather_max_out)))) {
		return;
	}
	// Each child already includes a one-cell halo. Centers 2k-1 and
	// 2k+2 cover [2k-2, 2k] and [2k+1, 2k+3] exactly on each axis.
	ivec2 mask = textureSize(weather_src, 0) - 1;
	ivec2 lo = (2 * id - 1) & mask;
	ivec2 hi = (2 * id + 2) & mask;
	vec2 peak = max(texelFetch(weather_src, lo, 0).rg, texelFetch(weather_src, hi, 0).rg);
	peak = max(peak, texelFetch(weather_src, ivec2(lo.x, hi.y), 0).rg);
	peak = max(peak, texelFetch(weather_src, ivec2(hi.x, lo.y), 0).rg);
	imageStore(weather_max_out, id, vec4(peak, 0, 0));
}
#else
shared vec2 blocks[100];

void main() {
	// Reduce each 8x8 block once per group, including the one-block halo.
	// The final 3x3 reduction covers 24x24 original UNORM texels.
	for (int i = int(gl_LocalInvocationIndex); i < 100; i += 64) {
		ivec2 block = ivec2(gl_WorkGroupID.xy) * 8 + ivec2(i % 10, i / 10) - 1;
		ivec2 origin = (block & ivec2(63)) * 8;
		vec2 peak = vec2(0.0);
		for (int y = 0; y < 8; ++y) {
			for (int x = 0; x < 8; ++x) {
				peak = max(peak, texelFetch(weather_src, origin + ivec2(x, y), 0).rb);
			}
		}
		blocks[i] = peak;
	}
	barrier();
	int first = int(gl_LocalInvocationID.y) * 10 + int(gl_LocalInvocationID.x);
	vec2 peak = vec2(0.0);
	for (int y = 0; y < 3; ++y) {
		for (int x = 0; x < 3; ++x) {
			peak = max(peak, blocks[first + y * 10 + x]);
		}
	}
	imageStore(weather_max_out, ivec2(gl_GlobalInvocationID.xy), vec4(peak, 0, 0));
}
#endif
#elif defined(CLOUD_EROSION_CURL)
layout(local_size_x = 4, local_size_y = 4, local_size_z = 4) in;
layout(rgba8, set = 0, binding = 0) uniform writeonly image3D curl_out;
layout(set = 0, binding = 1) uniform sampler3D erosion_src;
layout(rg8, set = 0, binding = 2) uniform writeonly image3D fog_noise_out;
void main() {
	ivec3 id = ivec3(gl_GlobalInvocationID);
	ivec3 sz = imageSize(curl_out);
	if (any(greaterThanEqual(id, sz))) {
		return;
	}
	ivec3 mask = sz - ivec3(1);
	vec3 a = texelFetch(erosion_src, id, 0).rgb;
	vec3 dx = texelFetch(erosion_src, (id + ivec3(1, 0, 0)) & mask, 0).rgb - a;
	vec3 dy = texelFetch(erosion_src, (id + ivec3(0, 1, 0)) & mask, 0).rgb - a;
	vec3 dz = texelFetch(erosion_src, (id + ivec3(0, 0, 1)) & mask, 0).rgb - a;
	// Finite-difference curl of [0,1] channels lies strictly in [-2, 2]; encode into [0, 1] RGBA8.
	vec3 curl = vec3(dy.z - dz.y, dz.x - dx.z, dx.y - dy.x);
	imageStore(fog_noise_out, id, vec4(a.rg, 0.0, 0.0));
	imageStore(curl_out, id, vec4(curl * 0.25 + 0.5, a.r));
}
#elif defined(CLOUD_NOISE) || defined(CLOUD_WEATHER)
// Periods are powers of two. Wrap lattice indices, never the interpolation.
vec3 random3(uvec3 wrapped_cell) {
	uvec3 p = wrapped_cell * uvec3(1597334677u, 3812015801u, 2798796415u);
	uint h = p.x ^ p.y ^ p.z;
	h ^= h >> 16u;
	h *= 2246822519u;
	h ^= h >> 13u;
	return vec3(h & 1023u, (h >> 10u) & 1023u, (h >> 20u) & 1023u) / 1023.0;
}
#ifdef CLOUD_NOISE
#ifdef CLOUD_EROSION
layout(local_size_x = 2, local_size_y = 2, local_size_z = 2) in;
layout(rgba8, set = 0, binding = 0) uniform writeonly image3D noise_out;
#else
layout(local_size_x = 4, local_size_y = 4, local_size_z = 4) in;
layout(rg8, set = 0, binding = 0) uniform writeonly image3D noise_out;
#endif

// A group lies inside a single cell even at the finest octave. Hash
// wrapped indices cooperatively, but measure distance to unwrapped sites.
#ifdef CLOUD_EROSION
const int LEVELS = 3;
#else
const int LEVELS = 4;
#endif
shared vec3 sites[27 * LEVELS];

float worley(vec3 uv, int level) {
	vec3 f = fract(uv * float(4 << level));
	float d2 = 3.0;
	for (int i = 0; i < 27; ++i) {
		vec3 delta = sites[27 * level + i] - f;
		d2 = min(d2, dot(delta, delta));
	}
	return max(0.0, 1.0 - sqrt(d2));
}

float perlin(vec3 uv, int level) {
	vec3 f = fract(uv * float(4 << level));
	vec3 w = f * f * f * (f * (6.0 * f - 15.0) + 10.0);
	float result = 0.0;
	for (int i = 0; i < 8; ++i) {
		ivec3 c = ivec3(i & 1, (i >> 1) & 1, i >> 2);
		vec3 g = sites[27 * level + 13 + c.x + 3 * c.y + 9 * c.z] - vec3(c) - 0.5;
		vec3 weight = mix(1.0 - w, w, vec3(c));
		result += dot(normalize(g), f - vec3(c)) * weight.x * weight.y * weight.z;
	}
	return result;
}

void main() {
	ivec3 id = ivec3(gl_GlobalInvocationID);
	vec3 uv = (vec3(id) + 0.5) / vec3(imageSize(noise_out));
	for (int i = int(gl_LocalInvocationIndex); i < LEVELS * 27; i += int(gl_WorkGroupSize.x * gl_WorkGroupSize.y * gl_WorkGroupSize.z)) {
		int period = 4 << (i / 27);
		ivec3 c = ivec3(i % 3, i / 3 % 3, i / 9 % 3) - 1;
		uvec3 cell = uvec3(ivec3(uv * float(period)) + c);
		sites[i] = vec3(c) + random3(cell & uint(period - 1));
	}
	barrier();
	float a = worley(uv, 0), b = worley(uv, 1), c = worley(uv, 2);
#ifdef CLOUD_EROSION
	// A stores the stream function. Its rotated gradient in XZ gives
	// a solenoidal velocity even across the repeating texture seam.
	imageStore(noise_out, id, vec4(a, b, c, 0.5 + perlin(uv, 0) + 0.5 * perlin(uv, 1)));
#else
	float fbm = perlin(uv, 0) + 0.5 * perlin(uv, 1) + 0.25 * perlin(uv, 2);
	float pw = mix(a, 1.0, clamp(0.28 + fbm * 1.35, 0.0, 1.0));
	// Precompute linear Worley FBM dot(vec3(b, c, d), vec3(0.625, 0.25, 0.125)) into RG8.g:
	// commutes identically with hardware trilinear filtering at 50% 3D texture memory/bandwidth (4 MB vs 8 MB).
	float worley_fbm = b * 0.625 + c * 0.25 + worley(uv, 3) * 0.125;
	imageStore(noise_out, id, vec4(pw, worley_fbm, 0.0, 0.0));
#endif
}
#else
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba8, set = 0, binding = 0) uniform writeonly image2D weather_out;

layout(push_constant, std430) uniform Weather {
	vec4 controls;
}
weather;

vec3 field(vec2 uv, int period) {
	vec2 p = uv * float(period);
	uvec2 base = uvec2(ivec2(floor(p)));
	vec2 w = smoothstep(vec2(0.0), vec2(1.0), fract(p));
	// Z = 1 is in range for every weather period. Mask only XY to avoid
	// a driver miscompile of the constant lane in a vector AND.
	uint mask = uint(period - 1);
	uvec2 lo = base & mask;
	uvec2 hi = (base + 1u) & mask;
	vec3 a = random3(uvec3(lo, 1u));
	vec3 b = random3(uvec3(hi.x, lo.y, 1u));
	vec3 c = random3(uvec3(lo.x, hi.y, 1u));
	vec3 d = random3(uvec3(hi, 1u));
	vec3 v = mix(mix(a, b, w.x), mix(c, d, w.x), w.y);
	return v;
}

void main() {
	ivec2 id = ivec2(gl_GlobalInvocationID);
	vec2 uv = (vec2(id) + 0.5) / vec2(imageSize(weather_out));
	vec2 warp = field(uv, 4).gb * 0.14 + field(uv, 16).rg * 0.026;
	vec2 q = uv + warp;
	vec3 front = field(q, 4) * 0.46 + field(q, 8) * 0.29 + field(q, 16) * 0.16 + field(q, 32) * 0.09;
	float streets = field(q * vec2(1.0, 4.0), 16).b;
	float cover = smoothstep(0.19, 0.81, front.r * 0.83 + streets * 0.17);
	cover = clamp((cover + weather.controls.x - 1.0) * 1.85 + 0.30, 0.0, 1.0);
	float type = clamp(weather.controls.y + (front.g - 0.5) * 0.6, 0.0, 1.0);
	type = mix(type, 1.0, weather.controls.z * smoothstep(0.28, 0.8, cover));
	float rain = smoothstep(0.38, 0.80, cover * mix(type, 1.0, weather.controls.w)) * smoothstep(0.24, 0.64, front.b);
	// A clearing shower can survive below a broken low-coverage front
	// long after convective cores disappear. Keep dry gaps between streets.
	float shower = smoothstep(0.12, 0.37, front.b) * smoothstep(0.12, 0.55, cover);
	rain = max(rain, shower * smoothstep(0.0, 0.16, weather.controls.w) * (0.48 + 0.52 * streets));
	float top = smoothstep(0.18, 0.68, front.b * 0.55 + type * cover * 0.45);
	imageStore(weather_out, id, vec4(cover, type, rain, top));
}
#endif
#else
#include "../cloud_density_inc.glsl"
#include "../cloud_weather_inc.glsl"
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba16f, set = 0, binding = 0) uniform writeonly image2D cache_out;
layout(set = 0, binding = 6) uniform sampler2D octmap_prev;

#define CIRRUS_MAP weather_tex
#include "../cloud_cirrus_inc.glsl"

void main() {
	ivec2 dim = imageSize(cache_out);
#ifdef CLOUD_CARRY
	ivec2 pixel = ivec2(gl_GlobalInvocationID.xy);
	if (all(equal(pixel & (p.sweep.x - 1), p.sweep.yz))) {
		return;
	}
#else
	ivec2 pixel = ivec2(gl_GlobalInvocationID.xy) * p.sweep.x + p.sweep.yz;
#endif
	vec2 uv = (vec2(pixel) + 0.5) / vec2(dim);
	vec3 dir = cloud_hemi_decode(uv);
	float planet = p.eye.w;
	vec3 radial = vec3(0.0, p.eye.y, 0.0);
	bool occluded = false;
	if (dir.y < 0.0) {
		vec2 ground = cloud_sphere(radial, dir, planet, 0.0);
		occluded = (ground.x >= 0.0 && ground.y >= ground.x) || p.eye.y <= 0.0;
	}
	if (p.shell.z <= 0.0 || p.shell.w <= 0.0 || occluded) {
		imageStore(cache_out, pixel, vec4(0, 0, 0, 1));
		return;
	}
#ifdef CLOUD_CARRY
	if (p.history.xyz == vec3(0.0)) {
		imageStore(cache_out, pixel, texelFetch(octmap_prev, pixel, 0));
		return;
	}
#endif
	vec2 inner = cloud_sphere(radial, dir, planet, p.shell.x);
	vec2 outer = cloud_sphere(radial, dir, planet, p.shell.x + p.shell.y);
	float begin = max(0.0, outer.x), end = outer.y;
	if (p.eye.y < p.shell.x) {
		begin = max(begin, inner.y);
	} else if (inner.x > 0.0 && inner.y >= inner.x) {
		end = min(end, inner.x);
	}

	vec4 prev = vec4(0.0);
	if (p.sweep.x > 1) {
		// World directions are independent of camera rotation. Reproject
		// translation and wind at the representative height of the deck.
		float d = max(mix(begin, end, 0.35), 0.1);
		vec3 old_ray = dir * d + p.history.xyz;
		vec2 old_uv = dot(old_ray, old_ray) > 1e-8 ? cloud_hemi_encode(normalize(old_ray)) : uv;
		prev = textureLod(octmap_prev, old_uv, 0.0);
	}
#ifdef CLOUD_CARRY
	imageStore(cache_out, pixel, prev);
#else
	const bool high = false;
	float solar = smoothstep(-0.065, -0.026, p.sun.y);
	// Below the lower deck's geometric sunset only the upper shell can
	// still see the sun. Fade in lunar energy as the deck enters shadow.
	vec3 sun = incident(p.sun, p.shell.x + p.shell.y * 0.5) * solar;
	vec3 moon = lunar_incident(p.shell.x + p.shell.y * 0.5, 1.0 - solar);
	vec3 direct = sun + moon;
	// During the brief overlap use the body with the higher incident flux.
	int body = dot(sun, sun) >= dot(moon, moon) ? 0 : 1;
	vec3 light = body == 0 ? p.sun.xyz : p.moon.xyz;
	vec3 sky = sky_radiance(dir);
	Discharge bolt = cloud_discharge();
	vec3 ambient = cloud_ambient(dir);
	ambient += dot(direct, vec3(0.2126, 0.7152, 0.0722)) * vec3(0.018, 0.034, 0.064);
	vec3 bounce = p.ground.rgb * (ambient + direct * max(0.0, light.y) / PI) * 0.48;
	vec4 sun_phase = scattering(dot(dir, p.sun.xyz));
	vec4 moon_phase = scattering(dot(dir, p.moon.xyz));
	mat4x3 orders = mat4x3(sun * sun_phase.x + moon * moon_phase.x,
			sun * sun_phase.y + moon * moon_phase.y, sun * sun_phase.z + moon * moon_phase.z,
			sun * sun_phase.w + moon * moon_phase.w);
	float T = 1.0, weighted_distance = 0.0;
	vec3 L = vec3(0.0);
	if (end > begin) {
		// Scramble the IGN lattice per sweep so its diagonal frequencies
		// cannot lock to the same Bayer phase in the reprojected history.
		vec2 sample_id = vec2(pixel) + vec2(5.588238 * float(p.sweep.w));
		float ign = fract(52.982 * fract(dot(sample_id, vec2(0.06711056, 0.00583715))));
		float seed = fract(ign + float(p.sweep.w) * 0.618034);
		float coarse = (end - begin) / (high ? 28.0 : 16.0);
		float fine = (end - begin) / (high ? 40.0 : 24.0);
		float jitter_width = mix(0.12, 0.48, smoothstep(0.0, 0.08, dir.y));
		float start = begin;
		for (int i = 0; i < (high ? 40 : 24) && start < end; ++i) {
			float h;
			float jitter = mix(0.5, fract(seed + float(i) * 0.754878), jitter_width);
			float ds = min(fine, end - start);
			vec3 pos = dir * (start + ds * jitter);
			Deck deck;
			float rho = density_at(pos, deck, h);
			if (rho <= 0.0) {
				start += coarse;
				continue;
			}
			float tau = shadow_depth(pos, body, high, deck);
			vec4 beer_octaves = cloud_orders(tau);
			float powder = beer_powder_pre(rho, beer_octaves.x);
			vec3 multi = (orders * beer_octaves) * powder;
			vec3 source = (cloud_diffuse(ambient, bounce, h) + multi) * (1.0 - 0.42 * deck.rain * (1.0 - h));
			source = storm_scatter(source, bolt, pos, powder, rho, h);
			float beer = exp2(-5.482241 * ds * rho);
			float w = T * (1.0 - beer);
			L += w * source;
			weighted_distance += w * (start + 0.5 * ds);
			T *= beer;
			if (T < 0.008) {
				break;
			}
			start += ds;
		}
	}
	if (T > 0.01) {
		float d = cloud_sphere(radial, dir, planet, 9.8).y;
		if (d > 0.0 && p.eye.y < 9.8) {
			float tau = cirrus(p.eye.xz + d * dir.xz, vec4(p.wind.xy, p.shell.zw)) * min(2.0, d * 0.075);
			float w = T * (1.0 - exp2(-1.44269504 * tau));
			vec3 upper = incident(p.sun, 9.8) + (1.0 - solar) * incident(p.moon, 9.8);
			L += w * (ambient + upper * (0.35 + 0.8 * hg(dot(dir, p.sun.xyz), 0.58) / (4.0 * PI)));
			weighted_distance += w * d;
			T -= w;
		}
	}
	float mean_dist = weighted_distance / max(1.0 - T, 1e-5);
	vec3 air = exp2((-1.44269504 * mean_dist) * p.extinction.rgb) * (1.0 - smoothstep(20.0, 100.0, mean_dist));
	L = mix(sky * (1.0 - T), L, air);
	vec4 current = vec4(min(L, vec3(64000.0)), T);
	if (p.sweep.x > 1) {
		float weight = min(p.history.w, mix(0.22, 0.48, smoothstep(0.0, 0.25, dir.y)));
		current = mix(prev, current, weight);
	}
	imageStore(cache_out, pixel, current);
#endif
}
#endif
