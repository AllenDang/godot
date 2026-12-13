#include "hemioct_cloud_inc.glsl"
layout(set = 0, binding = 1) uniform sampler3D base_shape_tex;
layout(set = 0, binding = 2) uniform sampler3D erosion_tex;
layout(set = 0, binding = 3) uniform sampler2D weather_tex;
layout(set = 0, binding = 4) uniform sampler2D sky_view;
layout(set = 0, binding = 5) uniform sampler2D transmittance_lut;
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
	vec4 ground; // ground albedo, authored type offset + 1 (0 = generated)
	vec4 shadow_t, shadow_b; // light plane axes and snapped centre, km
	vec4 lightning_pos_radius;
	vec4 lightning_color_intensity;
	vec4 rain_virga_params;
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
	float bottom, inv_span, coverage, type, gain, rain;
};

float shape(vec3 coord, float h, Deck deck) {
	float profile = smoothstep(0.0, mix(0.24, 0.10, deck.type), h) *
			(1.0 - smoothstep(mix(0.43, 0.68, deck.type), 1.0, h));
	float anvil = deck.type * deck.type * smoothstep(0.54, 0.82, h);
	vec4 noise = textureLod(base_shape_tex, coord * (19.0 / 128.0), 0.0);
	float worley_fbm = dot(noise.gba, OCTAVES);
	// Nubis remap from [worley_fbm - 1, 1] into [0, 1].
	float pw = 1.0 - (1.0 - noise.r) / (2.0 - worley_fbm);
	return clamp((pw + deck.coverage * 0.64 + anvil * 0.16 - 0.99) * 2.7, 0.0, 1.0) * profile;
}

vec3 deck_coord(vec3 pos, out float h) {
	float altitude = p.eye.y + pos.y + dot(pos.xz, pos.xz) / (2.0 * p.eye.w);
	h = (altitude - p.shell.x) / p.shell.y;
	pos.xz += p.eye.xz - p.wind.xy + h * p.wind.zw;
	return vec3(pos.x, altitude, pos.z);
}

// Use a single shape classification at the fine sample location. The
// advected curl displaces the erosion coordinates only at cloud edges.
float density_at(vec3 pos, out Deck deck, out float h) {
	vec3 coord = deck_coord(pos, h);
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
	h = (h - deck.bottom) * deck.inv_span;
	if (p.shell.z <= 0.0 || deck.coverage <= 0.0 || h <= 0.0 || h >= 1.0) return 0.0;
	deck.type = weather.g;
	deck.gain = (1.0 + 0.65 * weather.a) * p.shell.w;
	float cloud = shape(coord, h, deck);
	if (cloud <= 0.0) return 0.0;
	vec3 q = coord*0.5;
	vec3 dx = vec3(1.0/32.0,0,0);
	vec3 dz = dx.zyx;
	vec2 curl = vec2(textureLod(erosion_tex,q+dz,0.0).a - textureLod(erosion_tex,q-dz,0.0).a,
			textureLod(erosion_tex,q-dx,0.0).a - textureLod(erosion_tex,q+dx,0.0).a);
	coord.xz += curl * (0.16 + 0.09 * h);
	float fbm = dot(textureLod(erosion_tex, coord * 2.0, 0.0).rgb, OCTAVES);
	float wisps = mix(fbm, 1.0 - fbm, smoothstep(0.05, 0.55, h));
	// Carve the silhouette more strongly than the dense core.
	float bite = mix(0.44, 0.68, smoothstep(0.12, 0.64, h));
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
vec3 cloud_orders(float tau) {
	vec3 beer = exp(-tau * vec3(1.0, 0.5, 0.25));
	return mix(beer, vec3(1.0), vec3(0.0, 0.055, 0.16));
}

vec3 cloud_ambient(vec3 ray) {
	vec3 side = sky_radiance(normalize(vec3(ray.x, 0.48, ray.z)));
	return mix(side, sky_radiance(vec3(0, 1, 0)), 0.42);
}

vec3 cloud_diffuse(vec3 ambient, vec3 bounce, float h) {
	float base = 1.0 - smoothstep(0.0, 0.85, h);
	return ambient * mix(vec3(1.05), vec3(0.52, 0.53, 0.62), base) + bounce * (1.0 - h);
}

vec3 scattering(float mu) {
	vec3 phase;
	float a = 1.0, c = 1.0;
	for (int i = 0; i < 3; ++i) {
		phase[i] = a * mix(hg(mu, -0.30 * c), hg(mu, 0.82 * c), 0.79) / (4.0 * PI);
		a *= 0.55;
		c *= 0.70;
	}
	return phase;
}
