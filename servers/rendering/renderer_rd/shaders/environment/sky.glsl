#[vertex]

#version 450

#VERSION_DEFINES

layout(location = 0) out vec2 uv_interp;

layout(push_constant, std430) uniform Params {
	mat3 orientation;
	vec4 projection; // only applicable if not multiview
	vec3 position;
	float time;
	vec2 pad;
	float luminance_multiplier;
	float brightness_multiplier;
	vec4 flat_background;
}
params;

void main() {
	vec2 base_arr[3] = vec2[](vec2(-1.0, -3.0), vec2(-1.0, 1.0), vec2(3.0, 1.0));
	uv_interp = base_arr[gl_VertexIndex];
	gl_Position = vec4(uv_interp, 0.0, 1.0);
}

#[fragment]

#version 450

#VERSION_DEFINES

#include "../oct_inc.glsl"
#include "height_fog_inc.glsl"

#ifdef USE_MULTIVIEW
#extension GL_EXT_multiview : enable
#define ViewIndex gl_ViewIndex
#endif

#ifndef SKY_ALLOW_WATER_DISCARD
layout(early_fragment_tests) in;
#endif

#define M_PI 3.14159265359

#if !defined(USE_CUBEMAP_PASS) && !defined(USE_HALF_RES_PASS) && !defined(USE_QUARTER_RES_PASS)
layout(early_fragment_tests) in;
#endif

layout(location = 0) in vec2 uv_interp;

layout(push_constant, std430) uniform Params {
	mat3 orientation;
	vec4 projection; // only applicable if not multiview
	vec3 position;
	float time;
	vec2 border_size;
	float luminance_multiplier;
	float brightness_multiplier;
	vec4 flat_background;
}
params;

#include "../samplers_inc.glsl"

layout(set = 0, binding = 1, std430) restrict readonly buffer GlobalShaderUniformData {
	vec4 data[];
}
global_shader_uniforms;

layout(set = 0, binding = 2, std140) uniform SkySceneData {
	mat4 combined_reprojection[2];
	mat4 view_inv_projections[2];
	vec4 view_eye_offsets[2];

	bool volumetric_fog_enabled; // 4 - 4
	float volumetric_fog_inv_length; // 4 - 8
	float volumetric_fog_detail_spread; // 4 - 12
	float volumetric_fog_sky_affect; // 4 - 16

	bool fog_enabled; // 4 - 20
	float fog_sky_affect; // 4 - 24
	float fog_density; // 4 - 28
	float fog_sun_scatter; // 4 - 32

	vec3 fog_light_color; // 12 - 44
	float fog_aerial_perspective; // 4 - 48

	float z_far; // 4 - 52
	uint directional_light_count; // 4 - 56
	bool fog_use_legacy_blending; // 4 - 60
	uint sky_flags; // 4 - 64 (bit 0 = ACEScg AP1 working space)
	HeightFogData height_fog;
	mat4 height_fog_world_from_view;
	mat4 height_fog_sky_orientation;
	mat3 height_fog_capture_old_xform;
	mat3 height_fog_capture_next_xform;
	mat4 height_fog_inv_projection;
	vec4 height_fog_view;
	vec4 waterline;
	vec4 water_extinction;
	vec4 water_scatter;
	vec4 water_ray_controls;
	vec4 water_near_profile[8];
	vec4 water_profile_control;
	vec4 height_fog_capture;
	vec4 height_fog_fallback;
	vec4 height_fog_radiance;
	vec4 cirrus_drift;
	vec4 physical_sky_view;
	vec4 solar_direction;
	vec4 solar_corona;
	float aurora_strength;
	float rainbow_sun_scale;
	float cloud_base_m;
	uint dynamic_clouds;
}
sky_scene_data;

struct SkyDirectionalLightData {
	vec4 direction_energy;
	vec4 color_size;
	bool enabled;
};

layout(set = 0, binding = 3, std140) uniform DirectionalLights {
	SkyDirectionalLightData data[MAX_DIRECTIONAL_LIGHT_DATA_STRUCTS];
}
directional_lights;

#ifdef MATERIAL_UNIFORMS_USED
/* clang-format off */
layout(set = 1, binding = 0, std140) uniform MaterialUniforms {
#MATERIAL_UNIFORMS
} material;
/* clang-format on */
#endif

layout(set = 2, binding = 0) uniform texture2D radiance;
layout(set = 2, binding = 17) uniform texture2D cloud_cache_octmap;
layout(set = 2, binding = 18) uniform texture2D cirrus_weather;
#define CIRRUS_MAP sampler2D(cirrus_weather, SAMPLER_LINEAR_REPEAT)
#include "../cloud_cirrus_inc.glsl"
#include "../hemioct_cloud_inc.glsl"
layout(set = 2, binding = 10) uniform texture3D sky_near_volume;
layout(set = 2, binding = 11) uniform texture2D sky_shafts;
layout(set = 2, binding = 19) uniform texture2D rainbow_lut;
#define BOW_SPECTRUM sampler2D(rainbow_lut, SAMPLER_LINEAR_CLAMP)
#include "../weather_light_inc.glsl"
layout(set = 2, binding = 9) uniform texture2D weather_probe;
layout(set = 2, binding = 5) uniform texture2D physical_sky_view_lut;
layout(set = 2, binding = 6) uniform texture2DArray shaft_integrals;
layout(set = 2, binding = 7) uniform texture2D underwater_caustics;
#ifdef USE_CUBEMAP_PASS
layout(set = 2, binding = 1) uniform texture2D half_res;
layout(set = 2, binding = 2) uniform texture2D quarter_res;
#elif defined(USE_MULTIVIEW)
layout(set = 2, binding = 1) uniform texture2DArray half_res;
layout(set = 2, binding = 2) uniform texture2DArray quarter_res;
#else
layout(set = 2, binding = 1) uniform texture2D half_res;
layout(set = 2, binding = 2) uniform texture2D quarter_res;
#endif

#ifdef HEIGHT_FOG_RADIANCE_ARRAY
layout(set = 2, binding = 3) uniform texture2DArray height_fog_radiance;
layout(set = 2, binding = 4) uniform texture2DArray height_fog_radiance_next;
#else
layout(set = 2, binding = 3) uniform texture2D height_fog_radiance;
layout(set = 2, binding = 4) uniform texture2D height_fog_radiance_next;
#endif

layout(set = 3, binding = 0) uniform texture3D volumetric_fog_texture;

#ifdef USE_CUBEMAP_PASS
#define AT_CUBEMAP_PASS true
#else
#define AT_CUBEMAP_PASS false
#endif

#ifdef USE_HALF_RES_PASS
#define AT_HALF_RES_PASS true
#else
#define AT_HALF_RES_PASS false
#endif

#ifdef USE_QUARTER_RES_PASS
#define AT_QUARTER_RES_PASS true
#else
#define AT_QUARTER_RES_PASS false
#endif

#GLOBALS

layout(location = 0) out vec4 frag_color;

#ifdef USE_DEBANDING
// https://www.iryoku.com/next-generation-post-processing-in-call-of-duty-advanced-warfare
vec3 interleaved_gradient_noise(vec2 pos) {
	const vec3 magic = vec3(0.06711056f, 0.00583715f, 52.9829189f);
	float res = fract(magic.z * fract(dot(pos, magic.xy))) * 2.0 - 1.0;
	return vec3(res, -res, res) / 255.0;
}
#endif

vec4 volumetric_fog_process(vec2 screen_uv) {
#ifdef USE_MULTIVIEW
	vec4 reprojected = sky_scene_data.combined_reprojection[ViewIndex] * vec4(screen_uv * 2.0 - 1.0, 0.0, 1.0); // Unproject at the far plane
	vec3 fog_pos = vec3(reprojected.xy / reprojected.w, 1.0) * 0.5 + 0.5;
#else
	vec3 fog_pos = vec3(screen_uv, 1.0);
#endif

	return texture(sampler3D(volumetric_fog_texture, SAMPLER_LINEAR_CLAMP), fog_pos);
}

vec3 height_fog_capture_sample(vec3 lookup_ray) {
	float border = sky_scene_data.height_fog_radiance.x;
	vec2 oct_uv = vec3_to_oct_with_border(sky_scene_data.height_fog_capture_old_xform * lookup_ray, vec2(border, 1.0 - 2.0 * border));
	float layer = height_fog_roughness(sky_scene_data.height_fog.options.x, sky_scene_data.height_fog.density.w, 0.0, true) * sky_scene_data.height_fog_capture.w;
	float blend = sky_scene_data.height_fog_capture.y;
#ifdef HEIGHT_FOG_RADIANCE_ARRAY
	float low = floor(layer);
	float high = min(low + 1.0, sky_scene_data.height_fog_capture.w);
	float frac_layer = layer - low;
	vec3 old_color = textureLod(sampler2DArray(height_fog_radiance, SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP), vec3(oct_uv, low), 0.0).rgb;
	if (frac_layer > 0.0001) {
		old_color = mix(old_color, textureLod(sampler2DArray(height_fog_radiance, SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP), vec3(oct_uv, high), 0.0).rgb, frac_layer);
	}
	if (blend <= 0.0001) {
		return old_color;
	}
	vec2 next_oct_uv = vec3_to_oct_with_border(sky_scene_data.height_fog_capture_next_xform * lookup_ray, vec2(border, 1.0 - 2.0 * border));
	vec3 next_color = textureLod(sampler2DArray(height_fog_radiance_next, SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP), vec3(next_oct_uv, low), 0.0).rgb;
	if (frac_layer > 0.0001) {
		next_color = mix(next_color, textureLod(sampler2DArray(height_fog_radiance_next, SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP), vec3(next_oct_uv, high), 0.0).rgb, frac_layer);
	}
#else
	vec3 old_color = textureLod(sampler2D(height_fog_radiance, SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP), oct_uv, layer).rgb;
	if (blend <= 0.0001) {
		return old_color;
	}
	vec2 next_oct_uv = vec3_to_oct_with_border(sky_scene_data.height_fog_capture_next_xform * lookup_ray, vec2(border, 1.0 - 2.0 * border));
	vec3 next_color = textureLod(sampler2D(height_fog_radiance_next, SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP), next_oct_uv, layer).rgb;
#endif
	return mix(old_color, next_color, blend);
}

vec4 fog_process(vec3 view, vec3 sky_color) {
	vec3 fog_color = mix(sky_scene_data.fog_light_color, sky_color, sky_scene_data.fog_aerial_perspective);

	if (sky_scene_data.fog_sun_scatter > 0.001) {
		vec4 sun_scatter = vec4(0.0);
		float sun_total = 0.0;
		for (uint i = 0; i < sky_scene_data.directional_light_count; i++) {
			vec3 light_color = directional_lights.data[i].color_size.xyz * directional_lights.data[i].direction_energy.w;
			float sd = max(dot(view, directional_lights.data[i].direction_energy.xyz), 0.0);
			float sd2 = sd * sd;
			float sd4 = sd2 * sd2;
			float light_amount = (sd4 * sd4) * M_PI;
			fog_color += light_color * light_amount * sky_scene_data.fog_sun_scatter;
		}
	}

	return vec4(fog_color, 1.0);
}

// Eberly approximation from https://seblagarde.wordpress.com/2014/12/01/inverse-trigonometric-functions-gpu-optimization-for-amd-gcn-architecture/.
// input [-1, 1] and output [0, PI]
float acos_approx(float p_x) {
	float x = abs(p_x);
	float res = -0.156583f * x + (M_PI / 2.0);
	res *= sqrt(1.0f - x);
	return (p_x >= 0.0) ? res : M_PI - res;
}

// Based on https://math.stackexchange.com/questions/1098487/atan2-faster-approximation
// but using the Eberly coefficients from https://seblagarde.wordpress.com/2014/12/01/inverse-trigonometric-functions-gpu-optimization-for-amd-gcn-architecture/.
float atan2_approx(float y, float x) {
	float a = min(abs(x), abs(y)) / max(abs(x), abs(y));
	float s = a * a;
	float poly = 0.0872929f;
	poly = -0.301895f + poly * s;
	poly = 1.0f + poly * s;
	poly = poly * a;

	float r = abs(y) > abs(x) ? (M_PI / 2.0) - poly : poly;
	r = x < 0.0 ? M_PI - r : r;
	r = y < 0.0 ? -r : r;

	return r;
}

layout(set = 2, binding = 8) uniform texture2DArray sky_pre_exposure;
#include "water_view_inc.glsl"

layout(constant_id = 0) const bool SKY_CAMERA_WATER = false;
layout(constant_id = 1) const bool SKY_WATER_SHAFTS_PRECOMPUTED = false;
layout(constant_id = 2) const bool SKY_WATER_LENS_FADE = false;

#ifndef USE_CUBEMAP_PASS
// Integrate thin luminous sheets at increasing distances along the ray.
// Use the screen pass clock so aurora motion never dirties the IBL cache.
vec3 polar_curtain(vec3 ray, float time) {
	vec3 emission = vec3(0.0);
	float az = atan(ray.x, -ray.z);
	float slope = ray.y * inversesqrt(max(0.001, dot(ray.xz, ray.xz)));
	for (int i = 0; i < 4; ++i) {
		float layer = float(i);
		float u = az + 0.04 * layer + 0.017 * time;
		float fold = sin(6.0 * u + 1.8 * sin(2.0 * u - 0.13 * time));
		float range_km = 289.0 + 56.0 * layer + 42.0 * fold + 15.0 * sin(u * 17.0 + fold);
		float h = (range_km * slope - 95.0) / 122.0;
		float arc = smoothstep(0.0, 0.07, h) * exp2(-4.3 * max(h, 0.0));
		float rays = 0.55 + 0.30 * sin(97.0 * u + fold * 6.0) + 0.15 * sin(213.0 * u + 3.0 * fold);
		vec3 tint = mix(vec3(0.014, 0.119, 0.068), vec3(0.094, 0.021, 0.151), smoothstep(0.12, 0.6, h));
		emission += tint * (1.85 * arc) * rays * (0.6 + 0.4 * cos(4.0 * u + 1.3 * layer));
	}
	return emission;
}
#endif

void main() {
	vec2 uv = uv_interp * 0.5 + 0.5;
	vec3 cube_normal;
	vec3 water_shafts = vec3(0.0);
	vec3 tir_tint = vec3(1.);
	float wave_time = sky_scene_data.water_ray_controls.y > .5 ? 0. : params.time;
	float water_coverage = 0., water_path = 0., window = 1., water_d = 1.;
	vec3 height_fog_world_ray = vec3(0.0, 1.0, 0.0);
	vec3 height_fog_origin = params.position;
#ifdef USE_CUBEMAP_PASS
	cube_normal = oct_to_vec3_with_border(uv, params.border_size.y);
	// Keep EYEDIR/artwork canonical. The consumer rotates its lookup by O^-1;
	// physical height/directional fog must therefore be integrated along O*q.
	height_fog_world_ray = normalize(mat3(sky_scene_data.height_fog_sky_orientation) * cube_normal);
#else
#ifdef USE_MULTIVIEW
	// In multiview our projection matrices will contain positional and rotational offsets that we need to properly unproject.
	vec4 unproject = vec4(uv_interp.x, uv_interp.y, 0.0, 1.0); // unproject at the far plane
	vec4 unprojected = sky_scene_data.view_inv_projections[ViewIndex] * unproject;
	cube_normal = unprojected.xyz / unprojected.w;

	// Unproject will give us the position between the eyes, need to re-offset
	cube_normal += sky_scene_data.view_eye_offsets[ViewIndex].xyz;
#else
	cube_normal.z = -1.0;
	cube_normal.x = fma(uv_interp.x, params.projection.y, params.projection.x);
	cube_normal.y = fma(uv_interp.y, params.projection.w, params.projection.z);
#endif
	// Physical fog follows the camera projection, independently of the artwork's
	// custom sky FOV above. Two finite depths also support infinite far planes.
	if (SKY_CAMERA_WATER || sky_scene_data.dynamic_clouds != 0u || sky_scene_data.height_fog.options.z > 0.0 || sky_scene_data.height_fog_radiance.y == 2.0) {
#ifdef USE_MULTIVIEW
		mat4 fog_inverse_projection = sky_scene_data.view_inv_projections[ViewIndex];
		vec4 fog_near_h = fog_inverse_projection * vec4(uv_interp, 1.0, 1.0);
		vec4 fog_middle_h = fog_inverse_projection * vec4(uv_interp, 0.5, 1.0);
		vec3 fog_near_point = fog_near_h.xyz / fog_near_h.w;
		vec3 fog_ray = fog_middle_h.xyz / fog_middle_h.w - fog_near_point;
		vec3 height_fog_origin_view = sky_scene_data.view_eye_offsets[ViewIndex].xyz;
		if (sky_scene_data.height_fog_view.x > 0.0) {
			height_fog_origin_view += fog_near_point - fog_ray * fog_near_point.z / fog_ray.z;
		}
		height_fog_origin += mat3(sky_scene_data.height_fog_world_from_view) * height_fog_origin_view;
#else
		mat4 fog_inverse_projection = sky_scene_data.height_fog_inv_projection;
		vec4 fog_middle_h = fog_inverse_projection * vec4(uv_interp, 0.5, 1.0);
		vec3 fog_ray = fog_middle_h.xyz / fog_middle_h.w;
		if (sky_scene_data.height_fog_view.x > 0.0) {
			vec4 fog_near_h = fog_inverse_projection * vec4(uv_interp, 1.0, 1.0);
			vec3 fog_near_point = fog_near_h.xyz / fog_near_h.w;
			fog_ray -= fog_near_point;
			vec3 height_fog_origin_view = fog_near_point - fog_ray * fog_near_point.z / fog_ray.z;
			height_fog_origin += mat3(sky_scene_data.height_fog_world_from_view) * height_fog_origin_view;
		}
#endif
		height_fog_world_ray = normalize(mat3(sky_scene_data.height_fog_world_from_view) * fog_ray);
	}
	cube_normal = mat3(params.orientation) * cube_normal;
	cube_normal = normalize(cube_normal);
	if (SKY_CAMERA_WATER) {
		water_d = WAVE_WATER_DISTANCE(sky_scene_data.waterline, uv, wave_time, sky_scene_data.water_near_profile, sky_scene_data.water_profile_control.x);
		water_coverage = water_view_fully_submerged_bounds(sky_scene_data.water_profile_control.yz)
				? 1.0
				: camera_water_coverage(water_d);
#ifdef SKY_ALLOW_WATER_DISCARD
		if (sky_scene_data.water_scatter.w > 0.0 && water_coverage == 0.0) {
			discard;
		}
#endif
		if (water_coverage > 0.0 || water_d < 0.0) {
			vec3 ray = height_fog_world_ray;
			const float eta = 1.333;
			window = 0.0;
			water_path = ray.y > 0.0 ? max(-water_d, 0.0) / max(ray.y, 0.0001) : sky_scene_data.z_far;
			vec2 entry = height_fog_origin.xz + ray.xz * min(water_path, 50.);
			vec2 slope = vec2(.052, .019) * cos(dot(entry, vec2(1.42, .52)) - 3.9 * wave_time) + vec2(-.012, .036) * cos(dot(entry, vec2(-.91, 2.73)) - 5.31 * wave_time) + vec2(.018, -.014) * sin(dot(entry, vec2(4.23, -3.29)) - 7.24 * wave_time);
			vec3 N_wave = normalize(vec3(-slope.x * .36, 1., -slope.y * .36));
			float mu = clamp(dot(ray, N_wave), 0., 1.);
			float sin2_t = eta * eta * (1. - mu * mu);
			vec3 bounced = reflect(ray, N_wave);
			float shimmer = textureLod(sampler2D(underwater_caustics, SAMPLER_LINEAR_REPEAT), (entry + 3. * bounced.xz) / 15.48, 0.).r;
			tir_tint = vec3(.58, 1.14, 1.25) * (.79 - .41 * bounced.y + .085 * shimmer);
			if (SKY_WATER_SHAFTS_PRECOMPUTED && water_d < 0.) {
				ivec2 shaft_size = textureSize(sampler2DArray(shaft_integrals, SAMPLER_LINEAR_CLAMP), 0).xy;
				water_shafts = water_path_light(shaft_integrals, shaft_size, uv, water_path, min(18., water_path)) * sky_scene_data.height_fog_view.w;
			} else if (water_d < 0.0 && sky_scene_data.directional_light_count > 0u) {
				water_shafts = water_sun_shafts(height_fog_origin, ray, water_d, water_path,
						directional_lights.data[0].direction_energy.xyz,
						directional_lights.data[0].color_size.xyz * directional_lights.data[0].direction_energy.w,
						sky_scene_data.water_extinction.rgb, params.time, sky_scene_data.water_ray_controls.xy);
			}
			if (ray.y > 0.0 && sin2_t < 1.0) {
				float cos_t = sqrt(1.0 - sin2_t);
				float rs = (eta * mu - cos_t) / (eta * mu + cos_t);
				float rp = (mu - eta * cos_t) / (mu + eta * cos_t);
				window = 1.0 - 0.5 * (rs * rs + rp * rp);
				vec3 through = refract(ray, -N_wave, eta);
				vec3 artwork = mat3(params.orientation) * transpose(mat3(sky_scene_data.height_fog_world_from_view)) * through;
				cube_normal = normalize(mix(cube_normal, artwork, water_coverage));
				height_fog_origin += ray * water_path * water_coverage;
				height_fog_world_ray = normalize(mix(ray, through, water_coverage));
			}
		}
	}

#endif

#if !defined(USE_CUBEMAP_PASS) && !defined(USE_HALF_RES_PASS) && !defined(USE_QUARTER_RES_PASS)
	// Under total internal reflection with full underwater coverage, both clear_sky
	// (weighted by window == 0) and dry frag_color (weighted by 1 - water_coverage == 0)
	// are completely discarded; skip sky/cloud evaluation and air fog bit-exactly.
	bool skip_sky_tir = (water_coverage >= 1.0 && window <= 0.0);
#else
	const bool skip_sky_tir = false;
#endif

	frag_color = vec4(0.0, 0.0, 0.0, 1.0);
	vec3 clear_sky = vec3(0.0);

	if (!skip_sky_tir) {
#ifdef SKY_COORDS_USED
		vec2 panorama_coords = vec2(atan2_approx(cube_normal.x, -cube_normal.z), acos_approx(cube_normal.y));

		if (panorama_coords.x < 0.0) {
			panorama_coords.x += M_PI * 2.0;
		}

		panorama_coords /= vec2(M_PI * 2.0, M_PI);
#endif

		vec3 color = vec3(0.0, 0.0, 0.0);
		float alpha = 1.0; // Only available to subpasses
		vec4 half_res_color = vec4(1.0);
		vec4 quarter_res_color = vec4(1.0);
		vec4 custom_fog = vec4(0.0);

#ifdef USE_CUBEMAP_PASS

#ifdef USES_HALF_RES_COLOR
		half_res_color = texture(sampler2D(half_res, SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP), vec3_to_oct_with_border(cube_normal, params.border_size)) / params.luminance_multiplier;
#endif
#ifdef USES_QUARTER_RES_COLOR
		quarter_res_color = texture(sampler2D(quarter_res, SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP), vec3_to_oct_with_border(cube_normal, params.border_size)) / params.luminance_multiplier;
#endif

#else

#ifdef USES_HALF_RES_COLOR
#ifdef USE_MULTIVIEW
		half_res_color = textureLod(sampler2DArray(half_res, SAMPLER_LINEAR_CLAMP), vec3(uv, ViewIndex), 0.0) / params.luminance_multiplier;
#else
		half_res_color = textureLod(sampler2D(half_res, SAMPLER_LINEAR_CLAMP), uv, 0.0) / params.luminance_multiplier;
#endif // USE_MULTIVIEW
#endif // USES_HALF_RES_COLOR

#ifdef USES_QUARTER_RES_COLOR
#ifdef USE_MULTIVIEW
		quarter_res_color = textureLod(sampler2DArray(quarter_res, SAMPLER_LINEAR_CLAMP), vec3(uv, ViewIndex), 0.0) / params.luminance_multiplier;
#else
		quarter_res_color = textureLod(sampler2D(quarter_res, SAMPLER_LINEAR_CLAMP), uv, 0.0) / params.luminance_multiplier;
#endif // USE_MULTIVIEW
#endif // USES_QUARTER_RES_COLOR

#endif //USE_CUBEMAP_PASS

		{
#CODE : SKY
		}

		vec4 weather_light = vec4(0);
		if (sky_scene_data.dynamic_clouds != 0u) {
			weather_light = texelFetch(sampler2D(weather_probe, SAMPLER_LINEAR_CLAMP), ivec2(0), 0);
			float storm = sky_scene_data.physical_sky_view.w;
			color *= mix(vec3(1), vec3(0.10, 0.14, 0.23), storm);
			if (weather_light.b > 0.0) {
				vec3 core = texelFetch(sampler2D(weather_probe, SAMPLER_LINEAR_CLAMP), ivec2(1, 0), 0).xyz;
				vec3 delta = core - height_fog_origin * 0.001;
				float lobe = max(0.0, dot(height_fog_world_ray, delta) / max(0.001, length(delta)));
				color += (0.001 + 0.035 * pow(lobe, 84.0)) * weather_light.rgb;
			}
		}

#ifndef USE_CUBEMAP_PASS
		if (sky_scene_data.physical_sky_view.x > 0.0 && sky_scene_data.aurora_strength > 0.0 &&
				sky_scene_data.solar_direction.y < -0.12 && cube_normal.y > 0.12 && cube_normal.y < 0.94) {
			float polar_night = smoothstep(0.12, 0.24, -sky_scene_data.solar_direction.y);
			color += polar_curtain(cube_normal, params.time) * (polar_night * sky_scene_data.aurora_strength);
		}
		// Evaluate before both cloud paths so the disk and corona receive the
		// same transmittance, exactly once, including the camera's foreground deck.
		if (sky_scene_data.solar_direction.w > 0.0) {
			const float g = 0.98;
			float mu = min(dot(cube_normal, sky_scene_data.solar_direction.xyz), 1.0);
			float d = (1.0 - g) * (1.0 - g) + 2.0 * g * (1.0 - mu);
			color += sky_scene_data.solar_corona.rgb * ((1.0 - g * g) * 0.07957747 / (d * sqrt(d)));
		}
		if (sky_scene_data.dynamic_clouds == 2u) {
			// The foreground deck is drawn against hardware depth after opaque rendering.
			float altitude = height_fog_origin.y * 0.001;
			float d = cloud_sphere(vec3(0, altitude, 0), height_fog_world_ray, 6360.0, 9.8).y;
			if (d > 0.0 && altitude < 9.8 && height_fog_world_ray.y > 0.0) {
				vec2 world = height_fog_origin.xz * 0.001 + d * height_fog_world_ray.xz;
				float tau = cirrus(world, sky_scene_data.cirrus_drift) * min(2.0, d * 0.075);
				if (tau > 1e-5) {
					vec3 upper = color * 0.88;
					if (sky_scene_data.directional_light_count > 0u) {
						vec3 sun = sky_scene_data.solar_direction.xyz;
						float mu = clamp(dot(height_fog_world_ray, sun), -1.0, 1.0);
						float phase_base = 1.49 - 1.4 * mu;
						float phase = 0.04 / (phase_base * sqrt(phase_base));
						float dusk = 1.0 - smoothstep(0.02, 0.28, sun.y);
						vec3 tint = mix(vec3(1.0), vec3(1.26, 0.65, 0.41), dusk);
						vec3 light = directional_lights.data[0].color_size.rgb * directional_lights.data[0].direction_energy.w;
						upper += light * tint * (0.32 + phase) * smoothstep(-0.065, 0.0, sun.y);
					}
					color = mix(upper, color, exp2(-tau * 1.44269504089));
				}
			}
		} else
#endif
		{
			bool has_deck = sky_scene_data.dynamic_clouds != 0u && height_fog_world_ray.y > -.087155743;
			vec4 cloud;
			if (has_deck) {
				cloud = textureLod(sampler2D(cloud_cache_octmap, SAMPLER_LINEAR_CLAMP), cloud_hemi_encode(height_fog_world_ray), 0.0);
				cloud.a = clamp(cloud.a, 0.0, 1.0);
			}
#ifndef USE_CUBEMAP_PASS
			// Screen clouds handle sky and surface rays together in the depth composite.
			if (sky_scene_data.solar_corona.w > 0.0 && sky_scene_data.solar_direction.w > 0.0) {
				vec3 sun = sky_scene_data.solar_direction.xyz;
				bool cached = sky_scene_data.dynamic_clouds != 0u;
				float visibility = cached ? weather_light.a : exp(-0.12 / max(0.01, sun.y));
				vec4 bow = solar_bows(cached ? height_fog_world_ray : cube_normal, sun, sky_scene_data.solar_corona.w * visibility);
				vec3 bow_rad = bow.rgb * sky_scene_data.rainbow_sun_scale;
				if (has_deck && height_fog_origin.y < sky_scene_data.cloud_base_m) {
					cloud.rgb = cloud.rgb * bow.a + bow_rad;
					cloud.a *= bow.a;
				} else {
					color = color * bow.a + bow_rad;
				}
			}
#endif
			if (has_deck) {
				color = color * cloud.a + cloud.rgb;
			}
		}
		frag_color.rgb = params.flat_background.w != 0.0 ? params.flat_background.rgb : color;
		frag_color.a = alpha;

		// Apply environment 'brightness' setting separately before fog to ensure consistent luminance.
		frag_color.rgb = frag_color.rgb * params.brightness_multiplier;

		clear_sky = frag_color.rgb;

#if !defined(DISABLE_FOG) && !defined(USE_CUBEMAP_PASS)

		// Draw "fixed" fog before volumetric fog to ensure volumetric fog can appear in front of the sky.
		if (sky_scene_data.height_fog.options.z == 0.0 && sky_scene_data.fog_enabled && sky_scene_data.fog_sky_affect > 1e-4) {
			vec4 fog = fog_process(cube_normal, frag_color.rgb);
			if (abs(sky_scene_data.fog_sky_affect - 1.0) < 1e-4) {
				frag_color.rgb = fog.rgb;
			} else {
				frag_color.rgb = mix(frag_color.rgb, fog.rgb, fog.a * sky_scene_data.fog_sky_affect);
			}
		}
		if (sky_scene_data.height_fog.options.z > 0.0) {
#if !defined(USE_HALF_RES_PASS) && !defined(USE_QUARTER_RES_PASS)
			bool capture_ready = sky_scene_data.height_fog_view.y == 0.0 && sky_scene_data.height_fog_view.z > 0.0;
#ifdef USE_CUBEMAP_PASS
			capture_ready = false;
#endif
			vec3 capture_color = capture_ready && sky_scene_data.height_fog.source.w > 0.0 ? height_fog_capture_sample(cube_normal) : vec3(0.0);
			HeightFogData fog = sky_scene_data.height_fog;
			vec4 info = sky_scene_data.height_fog_radiance;
			vec4 froxel = vec4(info.yz, 1.0 / log2(2.0 * info.z), info.w);
			float near_mode = froxel.x;
			if (near_mode == 1.0) {
				fog.color0.rgb *= textureLod(sampler2D(sky_shafts, SAMPLER_LINEAR_CLAMP), uv, 0.0).r;
			}
			if (near_mode == 2.0 && fog.control.w > 0.0) {
				fog.density.w = max(fog.density.w, froxel.y);
			}
			AirSegment air = fog.options.z > 0.0
					? air_from_fog(height_fog_integrate(fog, height_fog_origin, height_fog_world_ray, 0.0, true, capture_color, capture_ready))
					: air_identity();
			if (near_mode == 2.0 && fog.control.w > 0.0) {
				float near_tau = 0.0, log_tau;
				height_fog_eval_tau(sky_scene_data.height_fog, height_fog_origin, height_fog_world_ray, froxel.y, false, near_tau, log_tau);
				vec4 sample_value = textureLod(sampler3D(sky_near_volume, SAMPLER_LINEAR_CLAMP), near_volume_coord(uv, froxel.y, froxel), 0.0);
				air = air_compose(near_reconstruct(sample_value, near_tau, fog.control.x), air);
			}
			vec4 native_fog = vec4(air.inscatter, air.transmittance.r);
			frag_color.rgb = frag_color.rgb * native_fog.a + native_fog.rgb * sky_scene_data.height_fog_view.w;
			if (sky_scene_data.height_fog.options.y == 1.0) {
				frag_color.rgb = vec3(native_fog.a);
			} else if (sky_scene_data.height_fog.options.y == 2.0) {
				frag_color.rgb = native_fog.rgb;
			}
#endif
		}

		if (sky_scene_data.volumetric_fog_enabled) {
			vec4 fog = volumetric_fog_process(uv);
			if (sky_scene_data.fog_use_legacy_blending) {
				frag_color.rgb = mix(frag_color.rgb, fog.rgb, (1.0 - fog.a) * sky_scene_data.volumetric_fog_sky_affect);
			} else {
				fog.rgb = frag_color.rgb * fog.a + fog.rgb;
				frag_color.rgb = mix(frag_color.rgb, fog.rgb, sky_scene_data.volumetric_fog_sky_affect);
			}
		}

		if (custom_fog.a > 0.0) {
			frag_color.rgb = mix(frag_color.rgb, custom_fog.rgb, custom_fog.a);
		}

#endif // DISABLE_FOG
	}

	if (water_coverage > 0.0) {
		vec3 source = sky_scene_data.water_scatter.rgb * sky_scene_data.height_fog_view.w;
		vec3 interface_color = (window > 0.0) ? mix(source * tir_tint, clear_sky, window) : (source * tir_tint);
		vec3 wet_col = camera_water_transport(interface_color, sky_scene_data.water_extinction.rgb, source, water_path) + water_shafts;
		frag_color.rgb = (water_coverage >= 1.0) ? wet_col : mix(frag_color.rgb, wet_col, water_coverage);
	}

#ifndef USE_CUBEMAP_PASS
	float lens_fade = SKY_WATER_LENS_FADE ? sky_scene_data.water_scatter.w : 0.;
	if (SKY_WATER_LENS_FADE || SKY_CAMERA_WATER) {
		if (water_lens_needed_bounds(sky_scene_data.water_profile_control.yz, lens_fade)) {
			float ld = SKY_CAMERA_WATER ? water_d
										: WAVE_WATER_DISTANCE(sky_scene_data.waterline, uv, wave_time, sky_scene_data.water_near_profile, sky_scene_data.water_profile_control.x);
			frag_color.rgb = water_lens(frag_color.rgb, uv, ld, lens_fade);
		} else {
			frag_color.rgb = max(vec3(0.0), frag_color.rgb);
		}
	}
#endif
	// For mobile renderer we're multiplying by 0.5 as we're using a UNORM buffer.
	// For both mobile and clustered, we also bake in the exposure value for the environment and camera.
	if (params.flat_background.w < 0.0) {
		frag_color.rgb = params.flat_background.rgb * params.brightness_multiplier;
	}
	frag_color.rgb *= params.luminance_multiplier;

	// Blending is disabled for Sky, so alpha doesn't blend.
	// Alpha is used for subsurface scattering so make sure it doesn't get applied to Sky.
	if (!AT_CUBEMAP_PASS && !AT_HALF_RES_PASS && !AT_QUARTER_RES_PASS) {
		if ((sky_scene_data.sky_flags & 1u) != 0u) {
			const mat3 sky_rec709_to_ap1 = mat3(
					0.613097, 0.070194, 0.020616,
					0.339523, 0.916354, 0.109570,
					0.047379, 0.013452, 0.869815);
			frag_color.rgb = max(sky_rec709_to_ap1 * frag_color.rgb, vec3(0.0));
		}
		frag_color.a = 0.0;
#ifdef USE_MULTIVIEW
		int eye = int(ViewIndex);
#else
		int eye = 0;
#endif
		float P = texelFetch(sampler2DArray(sky_pre_exposure, SAMPLER_LINEAR_CLAMP), ivec3(0, 0, eye), 0).r;
		frag_color.rgb = clamp(frag_color.rgb * P, vec3(0.0), vec3(65000.0));
	}

#ifdef USE_DEBANDING
	frag_color.rgb += interleaved_gradient_noise(gl_FragCoord.xy) * params.luminance_multiplier;
#endif
}
