#[compute]
#version 450
#VERSION_DEFINES
#include "../light_data_inc.glsl"
#include "near_volumetric_view_inc.glsl"
layout(set = 0, binding = 1, std140) uniform Sun {
	DirectionalLightData light;
}
sun;
layout(set = 0, binding = 2) uniform sampler2D csm;
layout(set = 0, binding = 3) uniform sampler2D cloud_map;
layout(set = 0, binding = 14) uniform sampler2D weather_probe;
#define CLOUD_SAMPLE(uv) textureLod(cloud_map, uv, 0.0)
#define CLOUD_SIZE textureSize(cloud_map, 0)
#include "../directional_cloud_shadow_inc.glsl"
#undef CLOUD_SIZE
#undef CLOUD_SAMPLE

float sun_visibility(vec3 pos, vec3 world) {
	if (v.screen.w < 1.0) {
		return 1.0;
	}
	DirectionalLightData l = sun.light;
	float visibility = 1.0;
	float d = -pos.z;
	if (l.shadow_opacity > 0.0 && d < l.shadow_split_offsets.w) {
		mat4 matrix;
		if (d < l.shadow_split_offsets.x) {
			matrix = l.shadow_matrix1;
		} else if (d < l.shadow_split_offsets.y) {
			matrix = l.shadow_matrix2;
		} else if (d < l.shadow_split_offsets.z) {
			matrix = l.shadow_matrix3;
		} else {
			matrix = l.shadow_matrix4;
		}
		vec4 q = matrix * vec4(pos, 1);
		vec3 uvz = q.xyz / q.w;
		float angle = 6.2831853 * fract(dot(vec2(gl_GlobalInvocationID.xy), vec2(0.7548777, 0.5698403)) + v.wind_time.w * 0.618034);
		vec2 delta = 0.65 * vec2(cos(angle), sin(angle)) / vec2(textureSize(csm, 0));
		float a = step(textureLod(csm, uvz.xy - delta, 0.0).r, uvz.z + 0.0001);
		float b = step(textureLod(csm, uvz.xy + delta, 0.0).r, uvz.z + 0.0001);
		visibility = mix(1.0, 0.5 * (a + b), l.shadow_opacity);
	}
	return visibility * unified_plate_transmittance(world, mat3(v.camera) * l.direction, v.cloud, v.cloud_origin);
}
float ign(vec2 pixel) {
	return fract(52.9829189 * fract(dot(pixel, vec2(0.06711056, 0.00583715))));
}

#ifdef QUARTER_SHAFT
layout(local_size_x = 8, local_size_y = 8) in;
layout(rg16f, set = 0, binding = 4) uniform writeonly image2D shafts;
layout(set = 0, binding = 5) uniform sampler2D depth_map;
layout(set = 0, binding = 6) uniform sampler2D previous_shafts;
void main() {
	ivec2 id = ivec2(gl_GlobalInvocationID.xy), size = imageSize(shafts);
	if (any(greaterThanEqual(id, size))) {
		return;
	}
	vec2 uv = (vec2(id) + 0.5) / vec2(size);
	float z = 65000.0;
	if (v.settings.z == 1.0) {
		z = textureLod(depth_map, uv, 0.0).r;
	} else if (v.settings.z == 2.0) {
		// The tile renderer's last resolved reverse-Z buffer supplies the quarter Hi-Z if GI is off.
		ivec2 src_size = textureSize(depth_map, 0);
		float raw = 0.0;
		for (int y = 0; y < 4; ++y) {
			for (int x = 0; x < 4; ++x) {
				raw = max(raw, texelFetch(depth_map, min(id * 4 + ivec2(x, y), src_size - 1), 0).r);
			}
		}
		vec4 p = v.inv_proj * vec4(uv * 2.0 - 1.0, raw, 1);
		if (raw > 0.0) {
			z = -p.z / p.w;
		}
	}
	vec3 o, ray;
	view_ray(uv, o, ray);
	float distance_m = min(max(z, 0.0) / max(-ray.z, 1e-4), 64.0);
	float jitter = ign(vec2(id) + v.wind_time.w);
	float sum = 0.0;
	for (int i = 0; i < 8; ++i) {
		vec3 p = o + ray * (float(i) + jitter) * distance_m / 8.0;
		sum += sun_visibility(p, (v.camera * vec4(p, 1)).xyz);
	}
	float visibility = sum / 8.0;
	if (v.settings.y < 1.0) {
		vec3 pos = o + ray * min(z, 65000.0) / max(-ray.z, 1e-4);
		vec4 world = v.camera * vec4(pos, 1), clip = v.previous_vp * world;
		vec2 prev_uv = clip.xy / clip.w * 0.5 + 0.5;
		if (clip.w > 0.0 && all(greaterThanEqual(prev_uv, vec2(0))) && all(lessThanEqual(prev_uv, vec2(1)))) {
			vec2 old = textureLod(previous_shafts, prev_uv, 0).rg;
			float prev_z = -(v.previous_view * world).z;
			if (abs(prev_z - old.y) < max(0.5, 0.03 * prev_z)) {
				visibility = mix(clamp(old.x, visibility - 0.125, visibility + 0.125), visibility, v.settings.y);
			}
		}
	}
	float flash = 0.006 * texelFetch(weather_probe, ivec2(0), 0).g;
	imageStore(shafts, id, vec4(mix(1.0, visibility + flash, clamp(v.settings.x, 0.0, 1.0)), clamp(z, 0.0, 65000.0), 0, 0));
}
#else
layout(local_size_x = 8, local_size_y = 4, local_size_z = 4) in;
layout(rgba16f, set = 0, binding = 4) uniform writeonly image3D injection;
layout(set = 0, binding = 5) uniform sampler3D history_map;
layout(set = 0, binding = 6) uniform sampler3D erosion;
layout(set = 0, binding = 7) uniform sampler3D gi_l0;
layout(set = 0, binding = 8, std430) readonly buffer Grid {
	uint data[];
}
zbin_grid;
layout(set = 0, binding = 11, std430) readonly buffer Points {
	LightData data[];
}
points;
layout(set = 0, binding = 12, std430) readonly buffer Spots {
	LightData data[];
}
spots;
layout(set = 0, binding = 13) uniform sampler2DShadow local_shadows;
layout(set = 0, binding = 15) uniform sampler2D blue_noise;
shared vec4 neighborhood[128];
#define VOLUME_PCF (v.volume.y >= 64.0)
#define LFV_OMNI_LIGHTS points.data
#define LFV_SPOT_LIGHTS spots.data
#include "../environment/fog_light_shadow_inc.glsl"
vec3 local_lighting(uint tile, vec3 p, vec3 ray) {
	vec3 result = vec3(0);
	if (v.grid.w == 0u) {
		return result;
	}
	uint slice = uint(clamp(floor(log2(max(-p.z, 0.05)) * v.zbin.x + v.zbin.y), 0.0, 63.0));
	uint first = zbin_grid.data[128u + 2u * slice], last = zbin_grid.data[129u + 2u * slice];
	if (first > last) {
		return result;
	}
	vec2 inv_shadow_sz = 1.0 / vec2(textureSize(local_shadows, 0));
	for (uint word = first / 32u; word <= min(last / 32u, 3u); ++word) {
		uint bits = zbin_grid.data[256u + 4u * tile + word];
		while (bits != 0u) {
			uint slot = 32u * word + uint(findLSB(bits));
			bits &= bits - 1u;
			if (slot < first || slot > last) {
				continue;
			}
			uint id = zbin_grid.data[slot], type = id >> 30u;
			id &= 0x3fffffffu;
			if (type > 1u) {
				continue;
			}
			bool spot = type == 1u;
			float vol_e = spot ? spots.data[id].volumetric_fog_energy : points.data[id].volumetric_fog_energy;
			if (vol_e <= 0.0) {
				continue;
			}
			vec3 lpos = spot ? spots.data[id].position : points.data[id].position;
			float linv_r = spot ? spots.data[id].inv_radius : points.data[id].inv_radius;
			vec3 delta = lpos - p;
			float d2 = dot(delta, delta);
			float r2 = d2 * linv_r * linv_r;
			if (r2 >= 1.0) {
				continue;
			}
			float dist = max(sqrt(d2), 0.05);
			float fade = 1.0 - r2 * r2;
			float latt = spot ? spots.data[id].attenuation : points.data[id].attenuation;
			float attenuation = (fade * fade) * pow(dist, -latt);
			vec3 dir = delta / dist;
			if (spot) {
				float cone = dot(-dir, spots.data[id].direction);
				float ca = spots.data[id].cone_angle;
				if (cone <= ca) {
					continue;
				}
				attenuation *= 1.0 - pow(max((1.0 - cone) / max(1.0 - ca, 1e-5), 0.0001), spots.data[id].cone_attenuation);
			}
			vec3 lcol = spot ? spots.data[id].color : points.data[id].color;
			result += lcol * (attenuation * vol_e * local_shadow_at(id, spot, p, inv_shadow_sz) * fog_dual_hg(dot(ray, dir), v.volume.w));
		}
	}
	return result;
}
float halton(uint index, uint base) {
	float value = 0.0, scale = 1.0;
	while (index != 0u) {
		scale /= float(base);
		value += scale * float(index % base);
		index /= base;
	}
	return value;
}
void main() {
	ivec3 id = ivec3(gl_GlobalInvocationID);
	// Pad the last workgroup with copies of the edge so every lane
	// reaches the neighborhood barrier, including rows 90 and 91.
	ivec3 dim = imageSize(injection);
	id = min(id, dim - 1);
	uint frame = uint(v.wind_time.w) % 64u + 1u;
	vec3 jitter;
	if (VOLUME_PCF) {
		float rank = texelFetch(blue_noise, (id.xy + id.z * ivec2(7, 13)) & 31, 0).r;
		jitter = fract(vec3(rank, rank * 2.0, rank * 3.0) + vec3(0.25, 0.75, 0.25) * float(frame & 3u));
	} else {
		jitter = vec3(halton(frame, 2u), halton(frame, 3u), fract(ign(vec2(id.xy)) + halton(frame, 5u)));
	}
	vec2 uv = (vec2(id.xy) + jitter.xy) / vec2(dim.xy);
	vec3 o, ray;
	view_ray(uv, o, ray);
	float a = id.z == 0 ? 0.0 : slice_end(float(id.z)), b = slice_end(float(id.z + 1));
	float d = mix(a, b, jitter.z);
	vec3 p = o + d * ray, world = (v.camera * vec4(p, 1)).xyz;
	float density = 0.0;
	if (v.fog.control.w > 0.0 && d >= v.fog.density.w) {
		density = v.fog.density.x * exp(clamp(-v.fog.density.y * (world.y - v.fog.density.z), -60.0, 40.0));
		if (v.fog.secondary.x > 0.0) {
			density += v.fog.secondary.x * exp(clamp(-v.fog.secondary.y * (world.y - v.fog.secondary.z), -60.0, 40.0));
		}
		density *= v.volume.z;
	}
	vec3 source = density > 0.0 ? v.fog.source.rgb : vec3(0.0);
	uint tile = tile_index(uv);
	if (v.screen.w > 0.0) {
		source += sun.light.color * sun.light.energy * sun_visibility(p, world) * fog_dual_hg(dot(ray, sun.light.direction), v.volume.w);
	}
	if (v.settings.w > 0.0) {
		for (int c = 0; c < 3; ++c) {
			vec3 q = (world - v.cascade[c].xyz) * v.cascade[c].w;
			if (v.cascade[c].w > 0.0 && all(greaterThanEqual(q, vec3(0.5))) && all(lessThan(q, vec3(31.5, 15.5, 31.5)))) {
				float multiple_scatter = (1.0 + 0.35 * (1.0 - exp(-density * (b - a)))) / (4.0 * 3.14159265);
				source += multiple_scatter * v.settings.w * textureLod(gi_l0, (q + vec3(0, 0, 32 * c)) / vec3(32, 16, 96), 0.0).rgb;
				break;
			}
		}
	}
	source += local_lighting(tile, p, ray);
	float noisy_density = 0.0;
	if (density > 0.0) {
		vec3 wind = vec3(v.wind_time.x, 0, v.wind_time.y) * v.wind_time.z;
		vec3 advected = (world - wind) / 24.0;
		float noise = 0.7 * textureLod(erosion, advected, 0.0).r + 0.3 * textureLod(erosion, advected * 2.0, 0.0).r;
		noisy_density = min(density * mix(0.65, 1.35, noise), 65000.0);
	}
	source += 0.006 * texelFetch(weather_probe, ivec2(0), 0).rgb;
	vec4 sample_value = vec4(min(source * v.settings.x, vec3(65000.0)), noisy_density);
	uint lane = gl_LocalInvocationIndex;
	neighborhood[lane] = sample_value;
	barrier();
	if (any(greaterThanEqual(ivec3(gl_GlobalInvocationID), dim))) return;
	if (v.settings.y < 1.0) {
		vec4 clip = v.previous_vp * vec4(world, 1);
		vec3 previous = (v.previous_view * vec4(world, 1)).xyz;
		float depth = v.screen.z > 0.0 ? -previous.z : length(previous);
		vec3 coord = vec3(clip.xy / clip.w * 0.5 + 0.5, clamp(log2(max(depth, 0.5) / 0.5) / log2(2.0 * v.volume.x), 0.0, 1.0));
		if (clip.w > 0.0 && previous.z < 0.0 && depth <= v.volume.x && all(greaterThanEqual(coord.xy, vec2(0))) && all(lessThanEqual(coord.xy, vec2(1)))) {
			vec4 lo = sample_value, hi = sample_value;
			for (uint j = 0u; j < 3u; ++j) {
				uint bit = j == 0u ? 1u : (j == 1u ? 8u : 32u);
				lo = min(lo, neighborhood[lane ^ bit]);
				hi = max(hi, neighborhood[lane ^ bit]);
			}
			vec4 old = textureLod(history_map, coord, 0);
			sample_value = mix(clamp(old, lo, hi), sample_value, v.settings.y);
		}
	}
	imageStore(injection, id, sample_value);
}
#endif
