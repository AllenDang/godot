#include "hemioct_cloud_inc.glsl"
layout(set = 0, binding = 1) uniform sampler3D base_shape_tex;
layout(set = 0, binding = 2) uniform sampler3D erosion_tex;
layout(set = 0, binding = 3) uniform sampler2D weather_tex;
layout(set = 0, binding = 4) uniform sampler2D sky_view;
layout(set = 0, binding = 5) uniform sampler2D transmittance_lut;
#include "cloud_params_inc.glsl"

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
	float bottom, inv_span, coverage, type, gain, rain;
};

float shape(vec3 coord, float h, Deck deck) {
	float profile = smoothstep(0.0, mix(0.10, 0.055, deck.type), h) *
			(1.0 - smoothstep(mix(0.43, 0.68, deck.type), 1.0, h));
	float anvil = deck.type * deck.type * smoothstep(0.54, 0.82, h);
	vec4 noise = textureLod(base_shape_tex, coord * (19.0 / 128.0), 0.0);
	float worley_fbm = dot(noise.gba, OCTAVES);
	// Nubis remap from [worley_fbm - 1, 1] into [0, 1].
	float pw = 1.0 - (1.0 - noise.r) / (2.0 - worley_fbm);
	return clamp((pw + deck.coverage * 0.64 + anvil * 0.16 - 0.99) * 3.15, 0.0, 1.0) * profile;
}

vec3 deck_coord(vec3 pos, out float h) {
	float altitude = p.eye.y + pos.y + dot(pos.xz, pos.xz) / (2.0 * p.eye.w);
	h = (altitude - p.shell.x) / p.shell.y;
	pos.xz += p.eye.xz - p.wind.xy + h * p.wind.zw;
	return vec3(pos.x, altitude, pos.z);
}

#ifdef CLOUD_TERRAIN
layout(set = 0, binding = 12) uniform sampler2D terrain_max_height;
layout(set = 0, binding = 13) uniform sampler2D horizon_max_height;
layout(push_constant, std430) uniform Relief {
	vec4 rect, horizon_rect, heights;
} relief;

float ridge_height(vec2 world) {
	vec2 uv = (world - relief.rect.xy) * relief.rect.zw;
	if (relief.rect.z > 0.0 && all(lessThanEqual(abs(uv - 0.5), vec2(0.5))))
		return relief.heights.x + textureLod(terrain_max_height, uv, 2.0).r * relief.heights.y;
	uv = (world - relief.horizon_rect.xy) * relief.horizon_rect.zw;
	if (relief.heights.w > 0.0 && all(lessThanEqual(abs(uv - 0.5), vec2(0.5))))
		return textureLod(horizon_max_height, uv, 1.0).r * relief.heights.w;
	return 0.0;
}
#endif

// An upper bound before subtractive erosion. Empty steps skip all curl taps.
float base_shape_only(vec3 pos, out Deck deck, out float h, out vec3 coord) {
	coord = deck_coord(pos, h);
	vec4 weather = textureLod(weather_tex, coord.xz / 64.0, 0.0);
	if (p.ground.w > 0.0) {
		// Existing authored maps use the original envelope encoding.
		deck.coverage = clamp((weather.r + p.shell.z - 1.0)*1.85 + 0.30, 0.0, 1.0);
		deck.bottom = 0.035 + 0.12 * weather.b;
		deck.inv_span = 1.0 / (0.30 + 0.57 * weather.g + 0.13 * weather.b - deck.bottom);
		deck.rain = 0.0;
		weather.g = clamp(weather.g + (p.ground.w - 1.0), 0.0, 1.0);
	} else {
		deck.coverage = weather.r;
		deck.bottom = 0.0;
		deck.inv_span = 1.0 / (0.44 + 0.34*weather.g + 0.22*weather.a);
		deck.rain = weather.b;
	}
	// Shallow decks roll with the advected field. Keep the floor inside
	// the spherical interval and vary the crest height independently.
	float sea = 1.0 - smoothstep(0.28, 0.75, p.shell.y);
	if (sea > 0.0) {
		float wave = textureLod(base_shape_tex, vec3(coord.xz * vec2(0.22, 0.46), 0.3), 0.0).r;
		deck.bottom += sea * (0.18 * wave);
		deck.inv_span = mix(deck.inv_span, 1.0 / (0.30 + 0.52 * wave), sea);
		deck.coverage = min(1.0, deck.coverage + sea * 0.22 * wave);
	}
#ifdef CLOUD_TERRAIN
	vec2 world = (pos.xz + p.eye.xz) * 1000.0;
	float ridge = ridge_height(world);
	if (ridge > 0.0) {
		vec2 wind = p.wind.zw / max(length(p.wind.zw), 0.01);
		float rise = ridge - ridge_height(world - wind * 320.0);
		float lift = smoothstep(-550.0, 250.0, ridge - 1000.0 * p.shell.x);
		deck.bottom += lift * 0.14;
		deck.coverage = min(1.0, deck.coverage + lift * (0.07 + 0.24 * smoothstep(0.0, 220.0, rise)));
	}
#endif
	deck.inv_span = max(deck.inv_span, 1.0 / (1.0 - deck.bottom));
	h = (h - deck.bottom) * deck.inv_span;
	if (p.shell.z <= 0.0 || deck.coverage <= 0.0 || h <= 0.0 || h >= 1.0) return 0.0;
	deck.type = weather.g;
	deck.gain = (1.0 + 0.65 * weather.a) * p.shell.w;
	return shape(coord, h, deck);
}

float density_at(vec3 pos, out Deck deck, out float h) {
	vec3 coord;
	float cloud = base_shape_only(pos, deck, h, coord);
	if (cloud <= 0.0) return 0.0;
	float storm = p.rain_virga_params.y;
	vec3 q = coord*0.5;
	q.y += 0.035 * storm * p.rain_virga_params.z;
	vec3 dx = vec3(1.0/32.0,0,0);
	vec3 dz = dx.zyx;
	vec2 curl = vec2(textureLod(erosion_tex,q+dz,0.0).a - textureLod(erosion_tex,q-dz,0.0).a,
			textureLod(erosion_tex,q-dx,0.0).a - textureLod(erosion_tex,q+dx,0.0).a);
	coord.xz += curl * (0.11 + 0.32 * h * h) * (1.0 + 0.9 * storm);
	float fbm = dot(textureLod(erosion_tex, coord * 2.0, 0.0).rgb, OCTAVES);
	float wisps = mix(fbm, 1.0 - fbm, smoothstep(0.05, 0.55, h));
	// Carve the silhouette more strongly than the dense core.
	float bite = mix(0.35, 0.79, smoothstep(0.12, 0.64, h));
	return clamp((cloud - bite * wisps * (1.0 - cloud)) * 1.16, 0.0, 1.0) * deck.gain;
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

// Higher orders redistribute some light into the optically thick interior.
vec4 cloud_orders(float tau) {
	return exp(-tau * vec4(1.0, 0.45, 0.2025, 0.091125));
}

float beer_powder(float rho, float tau) {
	// Bounded escape factor: preserve exposed rims, deepen recessed edges.
	return 1.0 - 0.68 * exp(-2.5 * rho) * (1.0 - exp(-tau));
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
		phase[i] = a * mix(hg(mu, -0.35 * c), hg(mu, 0.82 * c), 0.79) / (4.0 * PI);
		a *= 0.52;
		c *= 0.55;
	}
	// Normalize the four HG weights so their angular integral stays one.
	return phase / (1.0 + 0.52 + 0.2704 + 0.140608);
}
