#include "../oct_inc.glsl"
#include "height_fog_inc.glsl"
#ifdef USE_RADIANCE_OCTMAP_ARRAY
#define SKY_CAPTURE_SAMPLER sampler2DArray
#else
#define SKY_CAPTURE_SAMPLER sampler2D
#endif

// Packed from the final camera SceneData, shared with the Flora resolve UBO.
struct FloraAirView {
	HeightFogData height_fog;
	UnifiedAirTransportGPU air;
	vec4 view; // orthographic, capture ready, near, far
	vec4 aerial_perspective;
	mat3 radiance_inverse_xform;
	vec4 sky_capture_data;
	vec4 sky_capture_fallback;
	mat3 sky_capture_old_xform;
	mat3 sky_capture_next_xform;
	vec4 depth; // curve, begin, end, density
	vec4 depth_color; // linear RGB, sky tint
	uvec4 light_grid;
	vec4 grid_depth, fog_terrain_rect, fog_terrain_heights;
	vec4 sampling; // border, max roughness LOD, camera exposure, depth fog enabled
};

layout(set = 0, binding = 27) uniform SKY_CAPTURE_SAMPLER flora_radiance;
layout(set = 0, binding = 28) uniform SKY_CAPTURE_SAMPLER flora_radiance_next;
layout(set = 0, binding = 29) uniform sampler3D flora_ap;

layout(set=0,binding=30) uniform sampler3D flora_near_volume;
layout(set=0,binding=36) uniform sampler2D flora_shafts;
#define SHAFT_SIZE textureSize(flora_shafts,0)
#define SHAFT_TEXEL(p) texelFetch(flora_shafts,p,0)
#include "near_shaft_sample_inc.glsl"
#undef SHAFT_SIZE
#undef SHAFT_TEXEL

#define SKY_CAPTURE_CURRENT flora_radiance
#define SKY_CAPTURE_NEXT flora_radiance_next
#include "sky_capture_sample_inc.glsl"
#undef SKY_CAPTURE_CURRENT
#undef SKY_CAPTURE_NEXT
#undef SKY_CAPTURE_SAMPLER

vec3 flora_capture(FloraAirView f, vec3 direction, float roughness) {
#ifdef USE_RADIANCE_OCTMAP_ARRAY
	float layer = floor(roughness);
	float lod = 0.0;
#else
	float layer = 0.0;
	float lod = roughness;
#endif
	vec3 rgb = sample_capture_pair(direction, layer, lod, f.sampling.x,
			f.sky_capture_data, f.sky_capture_fallback.rgb, f.sky_capture_old_xform, f.sky_capture_next_xform).rgb;
#ifdef USE_RADIANCE_OCTMAP_ARRAY
	if (fract(roughness) > 0.0) {
		vec3 next_rgb = sample_capture_pair(direction, min(layer + 1.0, f.sampling.y), lod,
				f.sampling.x, f.sky_capture_data, f.sky_capture_fallback.rgb, f.sky_capture_old_xform, f.sky_capture_next_xform).rgb;
		rgb = mix(rgb, next_rgb, fract(roughness));
	}
#endif
	return rgb;
}

layout(set = 0, binding = 31) uniform sampler2D flora_cloud_plate;
#define CLOUD_SAMPLE(uv) textureLod(flora_cloud_plate, uv, 0.0)
#define CLOUD_SIZE textureSize(flora_cloud_plate, 0)
#include "../directional_cloud_shadow_inc.glsl"
#undef CLOUD_SIZE
#undef CLOUD_SAMPLE

#ifdef FLORA_LOCAL_FOG
#include "../light_data_inc.glsl"
#include "local_fog_volume_inc.glsl"
layout(set=0,binding=32,std430) restrict readonly buffer FogGrid { uint data[]; } zbin_grid;
layout(set=0,binding=33,std140) uniform FogVolumes { LocalFogVolumeGPU volumes[64]; } lfv;
layout(set=0,binding=34) uniform sampler2D fog_terrain;
layout(set=0,binding=35,std430) restrict readonly buffer FogPointLights { LightData data[]; } omni_lights;
layout(set=0,binding=37,std430) restrict readonly buffer FogSpotLights { LightData data[]; } spot_lights;
layout(set=0,binding=38,std140) uniform FogDirectional { DirectionalLightData light; } fog_sun;
layout(set=0,binding=39) uniform sampler2D fog_csm;
layout(set=0,binding=40) uniform sampler3D fog_noise;
#define LFV_SUN fog_sun.light
#define LFV_NOISE(p) textureLod(fog_noise, p, 0.0).r
#define LFV_SHADOW(uv) textureLod(fog_csm, uv, 0.0).r
#define LFV_TERRAIN(uv) textureLod(fog_terrain,uv,0.0).r
#include "tile_local_fog_inc.glsl"
#undef LFV_TERRAIN
#undef LFV_NOISE
#undef LFV_SHADOW
#undef LFV_SUN
#endif

vec3 flora_air_radiance(FloraAirView f, vec3 hdr, vec3 vertex, mat4 inv_view, vec2 uv, vec2 pixel, bool additive) {
	vec3 segment = f.view.x > 0.0 ? vec3(0.0, 0.0, vertex.z) : vertex;
	float dist = length(segment);
	vec3 view_ray = segment / max(dist, 1e-10);
	vec3 ray = normalize(mat3(inv_view) * view_ray);
	vec3 origin = f.view.x > 0.0 ? (inv_view * vec4(vertex.xy, 0.0, 1.0)).xyz : inv_view[3].xyz;
	AirSegment air = air_identity();
	bool froxel=f.air.froxel_params.x==2.0;
	float near_d=min(dist,f.air.froxel_params.y);
	HeightFogData fog=f.height_fog;
	if (f.air.froxel_params.x==1.0) fog.color0.rgb*=near_shaft_visibility(uv,-vertex.z);
	if (froxel) fog.density.w=max(fog.density.w,f.air.froxel_params.y);
	if (f.height_fog.options.z > 0.0 && f.height_fog.control.w > 0.0) {
		vec3 capture = vec3(0.0);
		if (f.view.y > 0.0 && f.height_fog.source.w > 0.0 && dist > f.height_fog.density.w) {
			float mip = height_fog_roughness(f.height_fog.options.x, f.height_fog.density.w, dist, false) * f.sampling.y;
			capture = flora_capture(f, f.radiance_inverse_xform * view_ray, mip);
		}
		air = air_from_fog(height_fog_integrate(fog, origin, ray, dist, false, capture, f.view.y > 0.0));
	} else if (f.sampling.w > 0.0) {
		float opacity = clamp(pow(smoothstep(f.depth.y, f.depth.z, length(vertex)), f.depth.x) * f.depth.w, 0.0, 1.0);
		vec3 source = f.depth_color.rgb;
		if (f.depth_color.a > 0.0) {
			float mip = mix(1.0, f.sampling.y, 1.0 - (abs(vertex.z) - f.view.z) / max(f.view.w - f.view.z, 0.001));
			source = mix(source, flora_capture(f, f.radiance_inverse_xform * vertex, mip), f.depth_color.a);
		}
		air = AirSegment(source * opacity / max(f.sampling.z, 1e-8), vec3(1.0 - opacity));
	}
	if (froxel && f.height_fog.control.w > 0.0) {
		float tau=0.0,log_tau;
		height_fog_eval_tau(f.height_fog,origin,ray,near_d,false,tau,log_tau);
		vec4 integrated=textureLod(flora_near_volume,near_volume_coord(uv,near_d,f.air.froxel_params),0.0);
		air=air_compose(near_reconstruct(integrated,tau,f.height_fog.control.x),air);
	}
	if (f.aerial_perspective.x > 0.0) {
		vec4 spectral = f.air.ap_extinction_ratio_and_start;
		AirSegment ap = dist <= spectral.w ? air_identity() :
				eval_chromatic_ap(textureLod(flora_ap, ap_sample_coord(uv, dist, spectral.w, textureSize(flora_ap, 0)), 0.0), spectral.xyz);
		air = f.aerial_perspective.z > 0.0 ? ap : air_compose(air, ap);
	}
#ifdef FLORA_LOCAL_FOG
	if (f.grid_depth.w > 0.0) {
		AirSegment local_air = eval_tile_local_fog_volumes(uvec2(pixel), f.light_grid.yz, f.grid_depth,
				f.light_grid.w, f.grid_depth.z > 0.0, f.air.cloud_shadow_params, f.air.cloud_shadow_origin_and_rect,
				f.fog_terrain_rect, f.fog_terrain_heights, vertex, vertex-segment, inv_view);
		air = air_compose(local_air,air);
	}
#endif
	float debug = f.aerial_perspective.z > 0.0 ? f.aerial_perspective.z : f.height_fog.options.y;
	if (debug == 1.0) return air.transmittance;
	if (debug == 2.0) return air.inscatter;
	return hdr * air.transmittance + (additive ? vec3(0.0) : air.inscatter * f.sampling.z);
}
