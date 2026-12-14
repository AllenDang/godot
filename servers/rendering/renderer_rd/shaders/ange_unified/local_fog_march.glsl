#[compute]
#version 450
#VERSION_DEFINES
#include "screen_cloud_view_inc.glsl"
#include "../light_data_inc.glsl"
#include "../environment/unified_air_transport_inc.glsl"
#include "../environment/local_fog_volume_inc.glsl"

layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba16f, set=0, binding=0) uniform writeonly image2D radiance;
layout(set=0, binding=1, std140) uniform Sun { DirectionalLightData light; } sun_data;
layout(set=0, binding=2) uniform sampler2D csm;
layout(set=0, binding=3) uniform sampler2D cloud_map;
layout(set=0, binding=4) uniform sampler2D terrain_map;
layout(set=0, binding=5) uniform sampler3D noise_tex;
layout(set=0, binding=6) uniform sampler2D depth_tex;
layout(set=0, binding=7, std430) readonly buffer Grid { uint data[]; } zbin_grid;
layout(set=0, binding=9, std430) readonly buffer Volumes { LocalFogVolumeGPU volumes[]; } lfv;
layout(rgba32f, set=0, binding=10) uniform writeonly image2D distances;
layout(set=0, binding=11, std430) readonly buffer Omni { LightData data[]; } omni_lights;
layout(set=0, binding=12, std430) readonly buffer Spot { LightData data[]; } spot_lights;
layout(set=0, binding=13) uniform sampler2D local_shadows;
layout(set=0, binding=14) uniform sampler2D weather_probe;
layout(push_constant, std430) uniform Fog {
	uvec4 grid;
	vec4 depth, rect, heights, cloud, cloud_origin, wind;
} fog;

#define CLOUD_SAMPLE(uv) textureLod(cloud_map, uv, 0.0)
#define CLOUD_SIZE textureSize(cloud_map, 0)
#include "../directional_cloud_shadow_inc.glsl"
#define LFV_SUN sun_data.light
#define LFV_NOISE(p) textureLod(noise_tex, p, 0.0)
#define LFV_SHADOW(uv) textureLod(csm, uv, 0.0).r
#define LFV_TERRAIN(uv) textureLod(terrain_map, uv, 0.0).r
#define VOLUME_PCF (view.settings.z >= 3.0)
#include "../environment/fog_light_shadow_inc.glsl"
#include "../environment/local_fog_density_inc.glsl"
#include "volume_sun_inc.glsl"
#include "../environment/local_fog_column_inc.glsl"

AirSegment integrate_volumes(uvec2 pixel, uvec2 grid, vec4 depth_params, uint light_count,
		bool has_sun, vec4 cloud, vec4 cloud_origin, vec4 rect, vec4 heights,
		vec3 vertex, vec3 origin_view, mat4 inv_view) {
	uvec2 xy = min(pixel/16u,grid-1u);
	uint tile = xy.y*grid.x+xy.x;
	uint prefix_offset = 256u + grid.x*grid.y*4u;
	uint address = prefix_offset+64u+2u*tile;
	uvec2 mask = uvec2(zbin_grid.data[address],zbin_grid.data[address+1u]);
	if ((mask.x | mask.y) == 0u) {
		return air_identity();
	}
	uint slice = uint(clamp(floor(log2(max(0.05,-vertex.z))*depth_params.x+depth_params.y),0.0,63.0));
	uint prefix = zbin_grid.data[prefix_offset+slice];
	if (prefix < 32u) mask &= uvec2((1u<<prefix)-1u,0u);
	else if (prefix < 64u) mask.y &= (1u<<(prefix-32u))-1u;

	float dist = length(vertex-origin_view);
	vec3 view_ray = (vertex-origin_view)/max(dist,1e-10);
	vec3 ray = mat3(inv_view)*view_ray;
	vec4 origin = inv_view*vec4(origin_view,1.0);
	int steps = int(heights.z);
	float jitter = fract(52.9829189 * fract(dot(vec2(pixel) + 5.588238 * view.settings.w, vec2(0.06711056, 0.00583715))));
	vec3 radiance = vec3(0.0);
	float tr = 1.0;
	vec3 sun_dir = has_sun ? mat3(inv_view) * LFV_SUN.direction : vec3(0.0);
	for (uint w = 0u; w < 2u; ++w) {
		uint bits = mask[w];
		while (bits != 0u && tr > 0.002) {
			uint index = w*32u + uint(findLSB(bits));
			bits &= bits-1u;
			LocalFogVolumeGPU v = lfv.volumes[index];
			vec3 o = vec3(dot(v.row0,origin),dot(v.row1,origin),dot(v.row2,origin));
			vec3 d = vec3(dot(v.row0.xyz,ray),dot(v.row1.xyz,ray),dot(v.row2.xyz,ray));
			bool box = (v.packed.y & (1u<<24)) != 0u;
			vec2 hit = lfv_interval(o,d,dist,box);
			if (hit.y <= hit.x) continue;
			float span = hit.y-hit.x;
			vec2 medium = unpackHalf2x16(v.packed.x);
			float softness = float((v.packed.y>>16u)&255u)/255.0;
			float base = unpackHalf2x16(v.packed.y).x;
			bool terrain = (v.packed.y & (1u<<25)) != 0u;
			vec3 ambient = 0.24 * lfv_unpack_rgb(v.packed.z) + 0.006 * texelFetch(weather_probe, ivec2(0), 0).rgb;
			vec3 albedo = lfv_unpack_rgb(v.packed.w);
			float g = v.noise_phase.w;
			// The second scattering order broadens the lobe in optically
			// thick media. Both orders receive the same CSM and cloud visibility.
			float mu = dot(ray, sun_dir);
			float scatter = fog_dual_hg(mu, g);
			scatter += 0.34 * (1.0 - exp(-0.5 * span * medium.x)) * fog_dual_hg(mu, g*g);
			vec3 sun = has_sun ? LFV_SUN.color * (LFV_SUN.energy * scatter) : vec3(0.0);
			float ds = span / float(steps);
			for (int i = 0; i < steps && tr > 0.002; ++i) {
				float phase = fract(jitter + float(i) * 0.618034);
				float t = hit.x + (float(i) + phase) * ds;
				vec3 world = origin.xyz + ray * t;
				vec3 pos = origin_view + view_ray * t;
				float sigma = lfv_density(o+d*t,world,box,terrain,medium,softness,base,rect,heights.xy);
				sigma *= lfv_turbulence(world, v.noise_phase.xyz, heights.w, fog.wind);
				if (sigma <= 0.0) continue;
				float step_tr = exp(-sigma * ds);
				vec3 direct = vec3(0.0);
				if (has_sun) {
					float visibility = lfv_sun_visibility(pos);
					visibility *= unified_plate_transmittance(world, sun_dir, cloud, cloud_origin);
					direct = sun * vec3(1.16, 1.02, 0.84) * visibility;
				}
				if (light_count > 0u) direct += lfv_point_source(tile, depth_params.xy, pos, view_ray, g);
				radiance += tr * (1.0 - step_tr) * (ambient + albedo * direct);
				tr *= step_tr;
			}
		}
	}
	return AirSegment(radiance, vec3(tr));
}

void main() {
	ivec2 id = ivec2(gl_GlobalInvocationID.xy);
	if (any(greaterThanEqual(id, imageSize(radiance)))) return;
	ivec2 size = textureSize(depth_tex, 0);
	// Interleave near/far representatives to cover both sides of thin geometry.
	float z = 0.0, lo = 1.0, hi = 0.0, sum_z = 0.0;
	ivec2 px = id * 2;
	bool nearest = ((id.x + id.y) & 1) == 0;
	for (int i = 0; i < 4; ++i) {
		ivec2 q = min(id * 2 + ivec2(i & 1, i >> 1), size - 1);
		float d = texelFetch(depth_tex, q, 0).r;
		lo = min(lo, d);
		hi = max(hi, d);
		sum_z += d;
		if (i == 0 || (nearest ? d > z : d < z)) {
			z = d;
			px = q;
		}
	}
	vec2 uv = (vec2(px) + 0.5) / vec2(size);
	// Sample continuous floor planes at the footprint centre. Keep a real
	// near/far sample when the footprint crosses a pillar silhouette.
	if (hi - lo <= 0.025 * hi) {
		uv = min(vec2(id * 2 + 1), vec2(size) - 0.5) / vec2(size);
		z = sum_z * 0.25;
	}
	vec3 eye, ray;
	camera_ray(uv, eye, ray);
	float scene = scene_distance(uv, z, eye);
	mat3 to_view = transpose(mat3(view.camera));
	vec3 origin = to_view * (eye - view.camera[3].xyz);
	AirSegment air = integrate_volumes(uvec2(px), fog.grid.yz, fog.depth, fog.grid.w,
			fog.grid.x != 0u, fog.cloud, fog.cloud_origin, fog.rect, fog.heights,
			origin + to_view * ray * scene, origin, view.camera);
	imageStore(radiance, id, vec4(min(air.inscatter * view.settings.x, vec3(64000)), air.transmittance.x));
	imageStore(distances, id, vec4(scene, scene, uv));
}
