#[compute]

#version 450
#VERSION_DEFINES

#if defined(CLOUD_NOISE) || defined(CLOUD_WEATHER)
// Periods are powers of two. Wrap lattice indices, never the interpolation.
vec3 random3(ivec3 cell, int period) {
	uvec3 p = (uvec3(cell) & uint(period - 1)) * uvec3(1597334677u, 3812015801u, 2798796415u);
	uint h = p.x ^ p.y ^ p.z;
	h ^= h >> 16u;
	h *= 2246822519u;
	h ^= h >> 13u;
	return vec3(h & 1023u, (h >> 10u) & 1023u, (h >> 20u) & 1023u) / 1023.0;
}
#ifdef CLOUD_NOISE
#ifdef CLOUD_EROSION
layout(local_size_x = 2, local_size_y = 2, local_size_z = 2) in;
#else
layout(local_size_x = 4, local_size_y = 4, local_size_z = 4) in;
#endif
layout(rgba8, set = 0, binding = 0) uniform writeonly image3D noise_out;

// Each 4^3 workgroup in the 128^3 volume fits in one cell of every
// octave (8, 16, 32). Share its corners across all 64 gradient/F1 queries.
const float JITTER = 0.31;
shared vec4 distances[24];

ivec3 corner(int i) {
	return ivec3(i & 1, (i >> 1) & 1, (i >> 2) & 1);
}

vec2 perlin_worley(vec3 uv, int period, int offset) {
	vec3 f = fract(uv * float(period));
	vec3 w = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
	vec4 q = vec4(f, 1.0);
	vec4 a = vec4(dot(q, distances[offset]), dot(q, distances[offset + 1]),
			dot(q, distances[offset + 2]), dot(q, distances[offset + 3]));
	vec4 b = vec4(dot(q, distances[offset + 4]), dot(q, distances[offset + 5]),
			dot(q, distances[offset + 6]), dot(q, distances[offset + 7]));
	vec4 near4 = min(a, b);
	vec2 near2 = min(near4.xy, near4.zw);
	float nearest = min(near2.x, near2.y);
	vec4 x = mix(vec4(a.xz, b.xz), vec4(a.yw, b.yw), w.x);
	vec2 y = mix(x.xz, x.yw, w.y);
	float d = sqrt(max(0.0, nearest + dot(f, f)));
	// With unit gradient g and point = corner + JITTER*g the same
	// squared distances also encode the Perlin gradient dot products:
	// |f-point|^2 = |f-corner|^2 + JITTER^2 - 2*JITTER*dot(f-corner,g).
	float perlin = (dot(1.0 - 2.0 * f, w) + JITTER * JITTER - mix(y.x, y.y, w.z)) / (2.0 * JITTER);
	return vec2(perlin, 1.0 - smoothstep(0.05, 1.0, d));
}

void main() {
	ivec3 id = ivec3(gl_GlobalInvocationID);
#ifdef CLOUD_EROSION
	const int f = 4;
#else
	const int f = 8;
#endif
	vec3 uv = (vec3(id) + 0.5) / vec3(imageSize(noise_out));
	for (int lane = int(gl_LocalInvocationIndex); lane < 24; lane += int(gl_WorkGroupSize.x * gl_WorkGroupSize.y * gl_WorkGroupSize.z)) {
		int period = f << (lane / 8);
		vec3 c = vec3(corner(lane));
		vec3 g = random3(ivec3(uv * float(period)) + corner(lane), period) * 2.0 - 1.0;
		vec3 point = c + normalize(g) * JITTER;
		// F1^2 = |f|^2 + min(|point|^2 - 2 dot(f,point)).
		distances[lane] = vec4(-2.0 * point, dot(point, point));
	}
	barrier();
	vec2 a = perlin_worley(uv, f, 0);
	vec2 b = perlin_worley(uv, 2 * f, 8);
	vec2 c = perlin_worley(uv, 4 * f, 16);
	vec3 cells = vec3(a.y, b.y, c.y);
#ifdef CLOUD_EROSION
	// The scalar erosion channel is also sampled by the near fog volume.
	float shape = dot(cells, vec3(0.625, 0.25, 0.125));
#else
	float fbm = dot(vec3(a.x, b.x, c.x), vec3(1.0, 0.5, 0.25));
	float shape = mix(a.y, 1.0, clamp(0.19 + fbm * 1.35, 0.0, 1.0));
#endif
	imageStore(noise_out, id, vec4(shape, cells));
}
#else
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba8, set = 0, binding = 0) uniform writeonly image2D weather_out;

vec3 field(vec2 uv, int period) {
	vec2 p = uv * float(period);
	ivec2 base = ivec2(floor(p));
	vec2 w = smoothstep(vec2(0.0), vec2(1.0), fract(p));
	vec3 a = random3(ivec3(base, 1), period);
	vec3 b = random3(ivec3(base + ivec2(1, 0), 1), period);
	vec3 c = random3(ivec3(base + ivec2(0, 1), 1), period);
	vec3 d = random3(ivec3(base + 1, 1), period);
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
	float type = smoothstep(0.22, 0.78, front.g);
	imageStore(weather_out, id, vec4(cover, type, front.b, smoothstep(0.18, 0.58, front.r * front.g)));
}
#endif
#else
#include "../hemioct_cloud_inc.glsl"
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba16f, set = 0, binding = 0) uniform writeonly image2D cache_out;
layout(set = 0, binding = 1) uniform sampler3D base_shape_tex;
layout(set = 0, binding = 2) uniform sampler3D erosion_tex;
layout(set = 0, binding = 3) uniform sampler2D weather_tex;
layout(set = 0, binding = 4) uniform sampler2D sky_view;
layout(set = 0, binding = 5) uniform sampler2D transmittance_lut;
layout(set = 0, binding = 6) uniform sampler2D octmap_prev;
layout(std140, set = 0, binding = 7) uniform Params {
	vec4 eye; // world km, planet radius
	vec4 shell; // base, depth, coverage, opacity
	vec4 wind; // advection, shear
	vec4 sun;
	vec4 moon;
	vec4 gain; // SkyView radiance scale, atmosphere height
	vec4 extinction; // RGB per km, SkyView altitude
	vec4 history; // camera + wind delta, current sample weight
	vec4 zenith;
	vec4 horizon;
	vec4 azimuth;
	ivec4 sweep;
} p;

const float PI = 3.14159265;
const vec3 OCTAVES = vec3(0.625, 0.25, 0.125);

vec3 sky_radiance(vec3 dir) {
	if (p.gain.w == 0.0) {
		return vec3(0.49, 0.64, 0.88) * clamp(p.sun.y * 3.0 + 0.18, 0.025, 1.0);
	}
	// Same two squared elevation intervals and texel centres as sky_view_uv.
	float r = p.eye.w + p.extinction.w;
	float beta = acos(sqrt(max(0.0, r * r - p.eye.w * p.eye.w)) / r);
	float horizon = PI - beta;
	float theta = acos(clamp(dir.y, -1.0, 1.0));
	float v = theta <= horizon ? 1.0 - sqrt(max(0.0, 1.0 - theta / horizon)) : 1.0 + sqrt((theta - horizon) / beta);
	float u = dot(dir.xz, dir.xz) > 0.0 ? atan(dir.z, dir.x) / (2.0 * PI) + 0.5 : 0.5;
	vec2 size = vec2(textureSize(sky_view, 0));
	vec2 uv = (vec2(fract(u), v * 0.5) * size + 0.5) / (size + 1.0);
	float z = smoothstep(0.05, 0.65, dir.y);
	float h = pow(1.0 - clamp(abs(dir.y), 0.0, 1.0), p.horizon.w);
	float a = clamp(dot(dir.xz, p.sun.xz) / max(length(dir.xz) * length(p.sun.xz), 0.0001), 0.0, 1.0);
	vec3 grade = mix(vec3(1.0), p.zenith.xyz, z) * mix(vec3(1.0), p.horizon.xyz, h) *
			(vec3(1.0) + (p.azimuth.xyz - 1.0) * h * a * a * a);
	return textureLod(sky_view, uv, 0.0).rgb * p.gain.rgb * grade;
}

vec3 incident(vec4 body, float altitude) {
	if (p.gain.w == 0.0) {
		return p.gain.rgb * body.w;
	}
	float bot = p.eye.w, top = bot + p.gain.w, r = bot + altitude;
	float rho = sqrt(max(0.0, r * r - bot * bot));
	float mu = body.y;
	if (r * mu < -rho || body.w <= 0.0) {
		return vec3(0.0);
	}
	float H = sqrt(top * top - bot * bot);
	float d = sqrt(max(0.0, r * r * (mu * mu - 1.0) + top * top)) - r * mu;
	vec2 uv = vec2((d - (top - r)) / (rho + H - (top - r)), rho / H);
	vec3 encoded = textureLod(transmittance_lut, uv, 0.0).rgb;
	return encoded * encoded * body.w * p.gain.rgb;
}

// Profile parameters are constant across each cone. The primary ray
// rejects clear weather before accessing either 3D texture.
struct Deck {
	float bottom, inv_span, coverage, type, gain;
};

float shape(vec3 coord, float h, Deck deck) {
	float profile = smoothstep(0.0, mix(0.24, 0.10, deck.type), h) *
			(1.0 - smoothstep(mix(0.43, 0.68, deck.type), 1.0, h));
	float anvil = deck.type * deck.type * smoothstep(0.54, 0.82, h);
	vec4 noise = textureLod(base_shape_tex, coord / 8.0, 0.0);
	float worley_fbm = dot(noise.gba, OCTAVES);
	// Nubis remap from [worley_fbm - 1, 1] into [0, 1].
	float pw = 1.0 - (1.0 - noise.r) / (2.0 - worley_fbm);
	return clamp((pw + deck.coverage * 0.64 + anvil * 0.16 - 0.99) * 2.7, 0.0, 1.0) * profile;
}

vec3 deck_coord(vec3 pos, out float h) {
	float altitude = p.eye.y + pos.y + dot(pos.xz, pos.xz) / (2.0 * p.eye.w);
	h = (altitude - p.shell.x) / p.shell.y;
	pos.xz += p.eye.xz + p.wind.xy + h * p.wind.zw;
	return vec3(pos.x, altitude, pos.z);
}

// Use a single shape classification at the fine sample location. The
// advected curl displaces the erosion coordinates only at cloud edges.
float density_at(vec3 pos, out Deck deck, out float h) {
	vec3 coord = deck_coord(pos, h);
	vec4 weather = textureLod(weather_tex, coord.xz / 64.0, 0.0);
	deck.coverage = clamp((weather.r + p.shell.z - 1.0) * 1.85 + 0.30, 0.0, 1.0);
	deck.bottom = 0.035 + 0.12 * weather.b;
	deck.inv_span = 1.0 / (0.30 + 0.57 * weather.g + 0.13 * weather.b - deck.bottom);
	h = (h - deck.bottom) * deck.inv_span;
	if (deck.coverage <= 0.0 || h <= 0.0 || h >= 1.0) return 0.0;
	deck.type = weather.g;
	deck.gain = (1.0 + 0.65 * weather.a) * p.shell.w;
	float cloud = shape(coord, h, deck);
	if (cloud <= 0.0) return 0.0;
	vec3 curl = textureLod(erosion_tex, coord * 0.5, 0.0).gba;
	coord += (curl.yzx - curl.zxy) * 0.15;
	float fbm = dot(textureLod(erosion_tex, coord * 2.0, 0.0).gba, OCTAVES);
	float wisps = mix(fbm, 1.0 - fbm, smoothstep(0.05, 0.55, h));
	return max(cloud - 0.37 * wisps * (1.0 - cloud), 0.0) * deck.gain;
}

// Cone distances are in shell thicknesses. Compute the sheared sample
// coordinate from the common origin and the light offset. Only the base
// shape is fetched. Spelling out the taps lets texture reads overlap.
float shadow_density(vec3 pos, vec3 offset, Deck deck) {
	float h;
	vec3 coord = deck_coord(pos + offset, h);
	h = (h - deck.bottom) * deck.inv_span;
	if (h <= 0.0 || h >= 1.0) return 0.0;
	return shape(coord, h, deck);
}

float shadow_depth(vec3 pos, vec3 light, bool high, Deck deck) {
	vec3 axis = normalize(cross(light, abs(light.y) > 0.95 ? vec3(1, 0, 0) : vec3(0, 1, 0)));
	vec3 side = cross(light, axis);
	float stride = p.shell.y * (high ? 0.032 : 0.12);
	vec3 d = light * stride;
	axis *= 0.18 * stride;
	side *= 0.18 * stride;
	// Midpoints of consecutive intervals with lengths 1, 2, 4, 8, 16.
	float tau = shadow_density(pos, d * 0.5, deck);
	tau += 2.0 * shadow_density(pos, (d - axis * 0.74 + side * 0.68) * 2.0, deck);
	tau += 4.0 * shadow_density(pos, (d + axis * 0.09 - side) * 5.0, deck);
	if (high) {
		tau += 8.0 * shadow_density(pos, (d + axis * 0.61 + side * 0.79) * 11.0, deck);
		tau += 16.0 * shadow_density(pos, (d - axis * 0.98 - side * 0.17) * 23.0, deck);
		tau += 31.25 * shadow_density(pos, light * (2.5 * p.shell.y), deck);
	}
	return tau * (stride * 3.8 * deck.gain);
}

float hg(float mu, float g) {
	float d = 1.0 + g * g - 2.0 * g * mu;
	return (1.0 - g * g) / (d * sqrt(d));
}

vec3 scattering(float mu) {
	vec3 phase;
	float a = 1.0, c = 1.0;
	for (int i = 0; i < 3; ++i) {
		phase[i] = a * mix(hg(mu, -0.30 * c), hg(mu, 0.80 * c), 0.79) / (4.0 * PI);
		a *= 0.55;
		c *= 0.70;
	}
	return phase;
}

// Stretch the octaves along the flow and curl individual filaments across it.
float cirrus(vec2 world) {
	vec2 q = (world + p.wind.xy * 1.5) / 64.0;
	vec3 flow = textureLod(weather_tex, q, 0.0).rgb;
	q.y += flow.g * 0.055 + textureLod(weather_tex, q * 3.0, 0.0).b * 0.012;
	q = vec2(q.x + q.y * 0.45, q.y * 4.0 - q.x);
	float f = textureLod(weather_tex, q, 0.0).b * 0.50;
	f += textureLod(weather_tex, q * 2.0, 0.0).g * 0.28;
	f += textureLod(weather_tex, q * 4.0, 0.0).r * 0.14;
	f += textureLod(weather_tex, q * vec2(4.0, 12.0), 0.0).g * 0.08;
	return smoothstep(0.40, 0.76, f) * smoothstep(0.14, 0.68, flow.r) * p.shell.z * p.shell.w;
}

void main() {
	ivec2 dim = imageSize(cache_out);
#ifdef CLOUD_CARRY
	ivec2 pixel = ivec2(gl_GlobalInvocationID.xy);
	if (all(equal(pixel % p.sweep.x, p.sweep.yz))) return;
#else
	ivec2 pixel = ivec2(gl_GlobalInvocationID.xy) * p.sweep.x + p.sweep.yz;
#endif
	vec2 uv = (vec2(pixel) + 0.5) / vec2(dim);
	vec3 dir = cloud_hemi_decode(uv);
	float planet = p.eye.w;
	vec3 radial = vec3(0.0, p.eye.y, 0.0);
	vec2 ground = cloud_sphere(radial, dir, planet, 0.0);
	if (p.shell.z <= 0.0 || p.shell.w <= 0.0 || (dir.y < 0.0 && ((ground.x >= 0.0 && ground.y >= ground.x) || p.eye.y <= 0.0))) {
		imageStore(cache_out, pixel, vec4(0, 0, 0, 1));
		return;
	}
	vec2 inner = cloud_sphere(radial, dir, planet, p.shell.x);
	vec2 outer = cloud_sphere(radial, dir, planet, p.shell.x + p.shell.y);
	float begin = max(0.0, outer.x), end = outer.y;
	if (p.eye.y < p.shell.x) begin = max(begin, inner.y);
	else if (inner.x > 0.0 && inner.y >= inner.x) end = min(end, inner.x);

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
	bool high = dim.x == 1024;
	float solar = smoothstep(-0.065, -0.026, p.sun.y);
	// Below the lower deck's geometric sunset only the upper shell can
	// still see the sun. Fade in lunar energy as the deck enters shadow.
	vec3 sun = incident(p.sun, p.shell.x + p.shell.y * 0.5) * solar;
	vec3 moon = incident(p.moon, p.shell.x + p.shell.y * 0.5) * (1.0 - solar) * vec3(0.62, 0.78, 1.0);
	vec3 direct = sun + moon;
	// During the brief overlap use the body with the higher incident flux.
	vec3 light = dot(sun, sun) >= dot(moon, moon) ? p.sun.xyz : p.moon.xyz;
	vec3 sky = sky_radiance(dir);
	vec3 ambient = sky_radiance(vec3(0, 1, 0)) * 0.88 + sky * 0.085;
	ambient += dot(direct, vec3(0.2126, 0.7152, 0.0722)) * vec3(0.018, 0.034, 0.064);
	vec3 sun_phase = scattering(dot(dir, p.sun.xyz));
	vec3 moon_phase = scattering(dot(dir, p.moon.xyz));
	mat3 orders = mat3(sun * sun_phase.x + moon * moon_phase.x,
			sun * sun_phase.y + moon * moon_phase.y, sun * sun_phase.z + moon * moon_phase.z);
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
			float tau = shadow_depth(pos, light, high, deck);
			float powder = 1.0 - 0.82 * exp(-2.5 * rho);
			float broad = exp(-0.25 * tau);
			vec3 beer_octaves = vec3(broad * broad * broad * broad, broad * broad, broad);
			vec3 multi = (orders * beer_octaves) * powder;
			float occlusion = mix(0.22, 1.05, smoothstep(0.0, 0.85, h));
			vec3 bounce = vec3(0.007, 0.005, 0.004) * (1.0 - h) * direct;
			vec3 source = ambient * occlusion + multi + bounce;
			float beer = exp(-ds * rho * 3.8);
			float w = T * (1.0 - beer);
			L += w * source;
			weighted_distance += w * (start + 0.5 * ds);
			T *= beer;
			if (T < 0.008) break;
			start += ds;
		}
	}
	if (T > 0.01) {
		float d = cloud_sphere(radial, dir, planet, 9.8).y;
		if (d > 0.0 && p.eye.y < 9.8) {
			float tau = cirrus(p.eye.xz + d * dir.xz) * min(2.0, d * 0.075);
			float w = T * (1.0 - exp(-tau));
			vec3 upper = incident(p.sun, 9.8) + (1.0 - solar) * incident(p.moon, 9.8);
			L += w * (ambient + upper * (0.35 + 0.8 * hg(dot(dir, p.sun.xyz), 0.58) / (4.0 * PI)));
			weighted_distance += w * d;
			T -= w;
		}
	}
	float mean_dist = weighted_distance / max(1.0 - T, 1e-5);
	vec3 air = exp(-mean_dist * p.extinction.rgb) * (1.0 - smoothstep(20.0, 100.0, mean_dist));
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
