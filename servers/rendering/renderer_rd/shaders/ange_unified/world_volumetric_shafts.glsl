#[compute]
#version 450
#VERSION_DEFINES
#include "../environment/unified_air_transport_inc.glsl"
#include "../light_data_inc.glsl"
#include "screen_cloud_view_inc.glsl"

layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba16f, set = 0, binding = 0) uniform writeonly image2D radiance;
layout(set = 0, binding = 1, std140) uniform Sun {
	DirectionalLightData light;
}
sun_data;
layout(set = 0, binding = 2) uniform sampler2D csm;
#ifndef LFV_NO_CLOUD
layout(set = 0, binding = 3) uniform sampler2D cloud_map;
#endif
layout(set = 0, binding = 4) uniform sampler2D terrain_max_height;
layout(set = 0, binding = 5) uniform sampler2D horizon_max_height;
layout(set = 0, binding = 6) uniform sampler2D depth_tex;
layout(set = 0, binding = 7) uniform sampler2D blue_noise;
layout(rgba32f, set = 0, binding = 10) uniform writeonly image2D distances;
layout(push_constant, std430) uniform Shafts {
	vec4 rect, horizon_rect, heights, cloud, origin, medium; // intensity, extinction, inverse cloud map size
}
shaft;

#define LFV_SUN sun_data.light
#define LFV_SHADOW(uv) textureLod(csm, uv, 0.0).r
#include "volume_sun_inc.glsl"
#ifndef LFV_NO_CLOUD
#define CLOUD_SAMPLE(uv) textureLod(cloud_map, uv, 0.0)
#include "../directional_cloud_shadow_inc.glsl"
#endif

// Logarithmic probes along the light ray. Stagger them between integration
// samples, sharing the max-height pyramid already built for aerial perspective.
float mountain_light(vec3 world, vec3 sun, float jitter, float max_h) {
	float visibility = 1.0;
	float distance_m = 65.0 * exp2(1.5 * jitter);
	for (int j = 0; j < 3; ++j) {
		vec3 q = world + sun * distance_m;
		if (q.y > max_h) {
			break;
		}
		vec2 uv = (q.xz - shaft.rect.xy) * shaft.rect.zw;
		float height = -10000.0;
		if (shaft.rect.z > 0.0 && all(lessThanEqual(abs(uv - 0.5), vec2(0.5)))) {
			height = shaft.heights.x + shaft.heights.y * textureLod(terrain_max_height, uv, float(j)).r;
		} else {
			uv = (q.xz - shaft.horizon_rect.xy) * shaft.horizon_rect.zw;
			if (shaft.heights.w > 0.0 && all(lessThanEqual(abs(uv - 0.5), vec2(0.5)))) {
				height = shaft.heights.w * textureLod(horizon_max_height, uv, float(j)).r;
			}
		}
		visibility = min(visibility, smoothstep(-0.035, 0.035, (q.y - height) / distance_m));
		if (visibility == 0.0) {
			break;
		}
		distance_m *= 4.6;
	}
	return visibility;
}

void main() {
	ivec2 id = ivec2(gl_GlobalInvocationID.xy);
	if (any(greaterThanEqual(id, imageSize(radiance)))) {
		return;
	}
	vec3 sun = mat3(view.camera) * LFV_SUN.direction;
	if (LFV_SUN.energy <= 0.001 || shaft.medium.x <= 0.001 || sun.y <= -0.04) {
		imageStore(radiance, id, vec4(0.0, 0.0, 0.0, 1.0));
		imageStore(distances, id, vec4(0.0));
		return;
	}
	ivec2 size = textureSize(depth_tex, 0);
	ivec2 px = min(4 * id + 1, size - 1);
	float depth = texelFetch(depth_tex, px, 0).r;
	// Both sides of thin geometry need representatives for bilateral expansion.
	bool near_side = ((id.x + id.y) & 1) == 0;
	for (int i = 1; i < 4; ++i) {
		ivec2 tap = min(4 * id + ivec2(i & 1, i >> 1) * 2 + 1, size - 1);
		float z = texelFetch(depth_tex, tap, 0).r;
		if (near_side ? z > depth : z < depth) {
			depth = z;
			px = tap;
		}
	}
	vec2 uv = (vec2(px) + 0.5) / vec2(size);
	vec3 eye, ray, o, d;
	if (view.drift.y > 0.5) {
		camera_ray(uv, eye, ray);
		mat3 to_view = transpose(mat3(view.camera));
		o = to_view * (eye - view.camera[3].xyz);
		d = to_view * ray;
	} else {
		vec4 a = view.inv_projection * vec4(uv * 2.0 - 1.0, 1.0, 1.0);
		o = vec3(0.0);
		d = normalize(a.xyz / a.w);
		eye = view.camera[3].xyz;
		ray = mat3(view.camera) * d;
	}
	float scene = scene_distance(uv, depth, eye);
	float mu = dot(ray, sun);
	float phase = 0.7 * fog_dual_hg(mu, 0.81) + 0.3 * fog_dual_hg(mu, -0.48);
	// Keep the forward lobe finite at the sun disk. The sky and AP
	// already carry the low-frequency atmospheric light.
	vec3 flux = LFV_SUN.color * LFV_SUN.energy * shaft.medium.x * (phase / (1.0 + 2.5 * phase));
	float seed = fract(texelFetch(blue_noise, id & 31, 0).r + 0.61803399 * view.settings.w);
	int count = view.settings.z >= 3.0 ? 20 : (view.settings.z >= 2.0 ? 12 : 10);
	float span = min(scene, 7200.0);
	float ratio = exp2(log2(1.0 + span / 9.0) / float(count));
	float start = 0.0, T = 1.0, lit = 0.0, moment = 0.0;
	float extinction = min(3.0, shaft.medium.y);
	float max_h = max(shaft.heights.x + shaft.heights.y, shaft.heights.w);
	if (shaft.rect.z <= 0.0 && shaft.heights.w <= 0.0) {
		// Without maps the old taps still test a -10000 m sentinel. Above
		// this bound even the longest third tap has saturated to one.
		max_h = min(max_h, -10000.0 + 0.035 * (65.0 * 3.0 * 4.6 * 4.6));
	}
	bool sun_above = sun.y > 0.0;
	// The first tap is at least 65 m away. Round the bound down to a
	// power of two so the product is exact even if the tap uses an FMA.
	float min_rise = sun.y * 64.0;
	for (int i = 0; i < count && T > 0.015; ++i) {
		float end = (start + 9.0) * ratio - 9.0;
		float t = mix(start, end, fract(seed + float(i) * 0.75487767));
		vec3 world = eye + ray * t;
		float density = 0.000095 * exp(-max(0.0, world.y) / 900.0) + 0.0022 * exp(-t / 70.0);
		// AP already supplies the broad far-field radiance. Partition its
		// directional source without changing the extinction integral.
		float gain = mix(1.0, 0.24, smoothstep(36.0, 120.0, t));
		float scatter = T * (1.0 - exp(-density * extinction * (end - start)));
		float visibility = lfv_sun_visibility(o + d * t);
#ifndef LFV_NO_CLOUD
		if (visibility != 0.0) {
#ifdef LFV_CLOUD_MODE_2
			visibility *= unified_map_transmittance(world, shaft.cloud, shaft.origin, shaft.medium.zw, false);
#else
			visibility *= unified_plate_transmittance(world, sun, shaft.cloud, shaft.origin);
#endif
		}
#endif
		if (visibility > 0.001 && sun_above && world.y + min_rise <= max_h) {
			visibility *= mountain_light(world, sun, fract(seed + float(i) * 0.381966), max_h);
		}
		float source = scatter * visibility * gain;
		lit += source;
		moment += source * t;
		T -= scatter;
		start = end;
	}
	// Existing atmospheric transport owns extinction. Add only the
	// shadowed direct component and reproject at the optical centroid.
	imageStore(radiance, id, vec4(min(flux * lit * view.settings.x, vec3(64000)), 1));
	imageStore(distances, id, vec4(scene, moment / max(lit, 1e-6), uv));
}
