#include "hemioct_cloud_inc.glsl"
layout(set = 0, binding = 1) uniform sampler3D base_shape_tex;
layout(set = 0, binding = 2) uniform sampler3D erosion_tex;
layout(set = 0, binding = 3) uniform sampler2D weather_tex;
layout(set = 0, binding = 4) uniform sampler2D sky_view;
layout(set = 0, binding = 5) uniform sampler2D transmittance_lut;
#include "cloud_params_inc.glsl"

const float PI = 3.14159265;
const vec3 OCTAVES = vec3(0.625, 0.25, 0.125);

#include "cloud_sky_view_inc.glsl"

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
	float bottom, inv_span, coverage, type, gain, rain;
	float smooth_lo, smooth_hi, anvil_w, cov_bias;
};

float shape(vec3 coord, float h, Deck deck) {
	float profile = smoothstep(0.0, deck.smooth_lo, h) *
			(1.0 - smoothstep(deck.smooth_hi, 1.0, h));
	float anvil = deck.anvil_w * smoothstep(0.54, 0.82, h);
	vec2 noise = textureLod(base_shape_tex, coord * (19.0 / 128.0), 0.0).rg;
	// Nubis remap from [worley_fbm - 1, 1] into [0, 1]; noise.g stores precomputed dot(worley_gba, OCTAVES).
	float pw = 1.0 - (1.0 - noise.r) / (2.0 - noise.g);
	return clamp((pw + deck.cov_bias + anvil) * 3.15, 0.0, 1.0) * profile;
}

vec3 deck_coord(vec3 pos, out float h) {
	float altitude = p.eye.y + pos.y + dot(pos.xz, pos.xz) * (0.5 / p.eye.w);
	h = (altitude - p.shell.x) * (1.0 / p.shell.y);
	pos.xz += p.eye.xz - p.wind.xy + h * p.wind.zw;
	return vec3(pos.x, altitude, pos.z);
}

#ifdef CLOUD_TERRAIN
layout(set = 0, binding = 12) uniform sampler2D terrain_max_height;
layout(set = 0, binding = 13) uniform sampler2D horizon_max_height;
layout(push_constant, std430) uniform Relief {
	vec4 rect, horizon_rect, heights;
}
relief;

// Reject only if the entire world-space segment lies beyond the same
// edge of each map. Two outside endpoints can straddle a narrow ridge.
bool outside_rect(vec2 a, vec2 b, vec4 rect) {
	vec2 u = (a - rect.xy) * rect.zw;
	vec2 v = (b - rect.xy) * rect.zw;
	return any(lessThan(max(u, v), vec2(-0.00001))) || any(greaterThan(min(u, v), vec2(1.00001)));
}

bool outside_relief(vec2 a, vec2 b) {
	return (relief.rect.z <= 0.0 || outside_rect(a, b, relief.rect)) &&
			(relief.heights.w <= 0.0 || outside_rect(a, b, relief.horizon_rect));
}

float ridge_height(vec2 world) {
	vec2 uv = (world - relief.rect.xy) * relief.rect.zw;
	if (relief.rect.z > 0.0 && all(lessThanEqual(abs(uv - 0.5), vec2(0.5)))) {
		return relief.heights.x + textureLod(terrain_max_height, uv, 2.0).r * relief.heights.y;
	}
	uv = (world - relief.horizon_rect.xy) * relief.horizon_rect.zw;
	if (relief.heights.w > 0.0 && all(lessThanEqual(abs(uv - 0.5), vec2(0.5)))) {
		return textureLod(horizon_max_height, uv, 1.0).r * relief.heights.w;
	}
	return 0.0;
}

float ridge_lift(float ridge) {
	if (ridge <= 0.0) {
		return 0.0;
	}
	return smoothstep(-550.0, 250.0, ridge - 1000.0 * p.shell.x);
}
#endif

// An upper bound before subtractive erosion. Empty steps skip all curl taps.
float base_shape_only(vec3 pos, out Deck deck, out float h, out vec3 coord) {
	float altitude = p.eye.y + pos.y + dot(pos.xz, pos.xz) * (0.5 / p.eye.w);
	h = (altitude - p.shell.x) * (1.0 / p.shell.y);
	// deck.bottom >= 0 and deck.inv_span >= 1/(1-deck.bottom), so h outside (0,1)
	// can never map into (0,1); reject before coord.xz, weather_tex & terrain fetches.
	if (p.shell.z <= 0.0 || h <= 0.0 || h >= 1.0) {
		coord = vec3(0.0);
		return 0.0;
	}
	vec2 cxz = pos.xz + p.eye.xz - p.wind.xy + h * p.wind.zw;
	coord = vec3(cxz.x, altitude, cxz.y);
	vec4 weather = textureLod(weather_tex, coord.xz / 64.0, 0.0);
#ifdef CLOUD_TERRAIN
	vec2 world = (pos.xz + p.eye.xz) * 1000.0;
#endif
	float span;
#ifndef CLOUD_PROC_DEEP
	if (p.ground.w > 0.0) {
		// Existing authored maps use the original envelope encoding.
		deck.coverage = clamp((weather.r + p.shell.z - 1.0) * 1.85 + 0.30, 0.0, 1.0);
		deck.bottom = 0.035 + 0.12 * weather.b;
		span = 0.30 + 0.57 * weather.g + 0.13 * weather.b - deck.bottom;
		deck.rain = 0.0;
		weather.g = clamp(weather.g + (p.ground.w - 1.0), 0.0, 1.0);
	} else
#endif
	{
		deck.coverage = weather.r;
		deck.bottom = 0.0;
		span = 0.44 + 0.34 * weather.g + 0.22 * weather.a;
		deck.rain = weather.b;
	}
#ifndef CLOUD_PROC_DEEP
	// Shallow decks roll with the advected field. Keep the floor inside
	// the spherical interval and vary the crest height independently.
	float sea = 1.0 - smoothstep(0.28, 0.75, p.shell.y);
	float wave = 0.0;
	if (sea > 0.0) {
		wave = textureLod(base_shape_tex, vec3(coord.xz * vec2(0.22, 0.46), 0.3), 0.0).r;
		deck.bottom += sea * (0.18 * wave);
		deck.coverage = min(1.0, deck.coverage + sea * 0.22 * wave);
	}
	// CLOUD_TERRAIN only ever increases deck.bottom, so steps already below deck.bottom
	// can skip both ridge_height texture fetches unconditionally.
	if (h <= deck.bottom) {
		return 0.0;
	}
#endif
#ifdef CLOUD_TERRAIN
	if (deck.coverage <= 0.0 && outside_relief(world, world)) {
		return 0.0;
	}
	float ridge = ridge_height(world);
	float lift = ridge_lift(ridge);
	if (lift > 0.0) {
		vec2 wind = p.wind.zw * inversesqrt(max(dot(p.wind.zw, p.wind.zw), 1e-4));
		float rise = ridge - ridge_height(world - wind * 320.0);
		deck.bottom += lift * 0.14;
		deck.coverage = min(1.0, deck.coverage + lift * (0.07 + 0.24 * smoothstep(0.0, 220.0, rise)));
	}
#endif
	// Sea and terrain can add coverage. Reject only after both contributions.
	if (deck.coverage <= 0.0) {
		return 0.0;
	}
	deck.inv_span = 1.0 / span;
#ifndef CLOUD_PROC_DEEP
	if (sea > 0.0) {
		deck.inv_span = mix(deck.inv_span, 1.0 / (0.30 + 0.52 * wave), sea);
	}
#endif
	deck.inv_span = max(deck.inv_span, 1.0 / (1.0 - deck.bottom));
	h = (h - deck.bottom) * deck.inv_span;
	if (h <= 0.0 || h >= 1.0) {
		return 0.0;
	}
	deck.type = weather.g;
	deck.gain = (1.0 + 0.65 * weather.a) * p.shell.w;
	deck.smooth_lo = mix(0.10, 0.055, deck.type);
	deck.smooth_hi = mix(0.43, 0.68, deck.type);
	deck.anvil_w = deck.type * deck.type * 0.16;
	deck.cov_bias = deck.coverage * 0.64 - 0.99;
	return shape(coord, h, deck);
}

float density_at(vec3 pos, out Deck deck, out float h) {
	vec3 coord;
	float cloud = base_shape_only(pos, deck, h, coord);
	if (cloud <= 0.0) {
		return 0.0;
	}
	// Carve the silhouette more strongly than the dense core.
	// Since wisps is strictly in [0, 1], whenever (cloud - bite * (1 - cloud)) * 1.16 >= 1.0,
	// the clamped density is guaranteed to equal deck.gain regardless of both 3D erosion fetches.
	float bite = mix(0.35, 0.79, smoothstep(0.12, 0.64, h));
	if ((cloud - bite * (1.0 - cloud)) * 1.16 >= 1.0) {
		return deck.gain;
	}
	float storm = p.rain_virga_params.y;
	vec3 q = coord * 0.5;
	q.y += 0.035 * storm * p.rain_virga_params.z;
	vec4 warp = textureLod(erosion_tex, q, 0.0);
	vec2 curl = (warp.ga * 2.0 - 1.0) * 0.55;
	coord.xz += curl * (0.11 + 0.32 * h * h) * (1.0 + 0.9 * storm);
	float fbm = dot(textureLod(erosion_tex, coord * 2.0, 0.0).rgb, OCTAVES);
	float wisps = mix(fbm, 1.0 - fbm, smoothstep(0.05, 0.55, h));
	return clamp((cloud - bite * wisps * (1.0 - cloud)) * 1.16, 0.0, 1.0) * deck.gain;
}

// Offsets are in world km. Only the base shape is fetched for cone taps.
float shadow_density_fast(vec3 pos, vec3 offset, Deck deck) {
	vec3 sp = pos + offset;
	float altitude = p.eye.y + sp.y + dot(sp.xz, sp.xz) * p.shadow_meta.x;
	float h_raw = (altitude - p.shell.x) * p.shadow_meta.y;
	float h = (h_raw - deck.bottom) * deck.inv_span;
	if (h <= 0.0 || h >= 1.0) {
		return 0.0;
	}
	vec2 cxz = sp.xz + p.shadow_meta.zw + h_raw * p.wind.zw;
	return shape(vec3(cxz.x, altitude, cxz.y), h, deck);
}

float shadow_depth(vec3 pos, int body, bool high, Deck deck) {
	float scale = p.shell.y * (high ? 0.032 : 0.12) * 3.8 * deck.gain;
	if (scale <= 0.0) {
		return 0.0;
	}
	float tau;
	if (high) {
		tau = shadow_density_fast(pos, p.shadow_taps[body].shadow_tap_hi[0].xyz, deck);
		tau += 2.0 * shadow_density_fast(pos, p.shadow_taps[body].shadow_tap_hi[1].xyz, deck);
		tau += 4.0 * shadow_density_fast(pos, p.shadow_taps[body].shadow_tap_hi[2].xyz, deck);
		tau += 8.0 * shadow_density_fast(pos, p.shadow_taps[body].shadow_tap_hi[3].xyz, deck);
#ifdef CLOUD_HALF_ORDERS
		// All taps are nonnegative. Even the slowest order is below 2^-26
		// at depth 200, safely below half the smallest binary16 subnormal.
		if (tau * scale >= 200.0) {
			return tau * scale;
		}
#endif
		tau += 16.0 * shadow_density_fast(pos, p.shadow_taps[body].shadow_tap_hi[4].xyz, deck);
#ifdef CLOUD_HALF_ORDERS
		if (tau * scale >= 200.0) {
			return tau * scale;
		}
#endif
		tau += 31.25 * shadow_density_fast(pos, p.shadow_taps[body].shadow_tap_hi[5].xyz, deck);
	} else {
		tau = shadow_density_fast(pos, p.shadow_taps[body].shadow_tap_lo[0].xyz, deck);
		tau += 2.0 * shadow_density_fast(pos, p.shadow_taps[body].shadow_tap_lo[1].xyz, deck);
		tau += 4.0 * shadow_density_fast(pos, p.shadow_taps[body].shadow_tap_lo[2].xyz, deck);
	}
	return tau * scale;
}

float hg(float mu, float g) {
	float d = 1.0 + g * g - 2.0 * g * mu;
	return (1.0 - g * g) * inversesqrt(d) / d;
}

// Higher orders redistribute some light into the optically thick interior.
vec4 cloud_orders(float tau) {
	return exp2(-tau * vec4(1.44269504, 0.64921277, 0.29214575, 0.13146559));
}

float beer_powder_pre(float rho, float beer_x) {
	// Bounded escape factor reusing beer.x = exp2(-1.44269504 * tau) from cloud_orders(tau).
	return 1.0 - 0.68 * exp2(-3.6067376 * rho) * (1.0 - beer_x);
}

float beer_powder(float rho, float tau) {
	return beer_powder_pre(rho, exp2(-1.44269504 * tau));
}

vec3 lunar_incident(float altitude, float night) {
	// Preserve lunar chromatic extinction and let the forward HG lobe form the rim.
	float visible = night * smoothstep(-0.04, 0.08, p.moon.y);
	vec3 light = incident(p.moon, altitude) * vec3(0.68, 0.81, 1.0);
	return visible * (2.4 * light + vec3(0.023, 0.031, 0.046) * smoothstep(0.0, 0.001, p.moon.w));
}

vec3 cloud_ambient(vec3 ray) {
	vec3 side = sky_radiance(normalize(vec3(ray.x, 0.48, ray.z)));
	float night = 1.0 - smoothstep(-0.15, -0.035, p.sun.y);
	vec3 indigo = vec3(0.005, 0.008, 0.017) * night;
	return max(indigo, mix(side, sky_radiance(vec3(0, 1, 0)), 0.42));
}

vec3 cloud_diffuse(vec3 ambient, vec3 bounce, float h) {
	float base = 1.0 - smoothstep(0.0, 0.85, h);
	return ambient * mix(vec3(1.14, 1.06, 0.98), vec3(0.32, 0.39, 0.61), base) + bounce * (1.0 - h);
}

vec4 scattering(float mu) {
	vec4 phase;
	float a = 1.0, c = 1.0;
	for (int i = 0; i < 4; ++i) {
		float order = a * mix(hg(mu, -0.35 * c), hg(mu, 0.82 * c), 0.79) / (4.0 * PI);
		if (i == 0) {
			phase.x = order;
		} else if (i == 1) {
			phase.y = order;
		} else if (i == 2) {
			phase.z = order;
		} else {
			phase.w = order;
		}
		a *= 0.52;
		c *= 0.55;
	}
	// Normalize the four HG weights so their angular integral stays one.
	return phase / (1.0 + 0.52 + 0.2704 + 0.140608);
}
