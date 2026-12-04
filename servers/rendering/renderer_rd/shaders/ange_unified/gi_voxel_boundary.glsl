#[compute]

#version 450

#VERSION_DEFINES

#define MAX_VIEWS 2
#include "../scene_data_inc.glsl"
#include "../oct_inc.glsl"
#include "gi_voxel_directions_inc.glsl"

layout(local_size_x = ANGE_WORLD_PROBE_RAYS) in;
layout(set = 0, binding = 0, std140) uniform CameraData { SceneData data; } scene_data_block;
#ifdef USE_RADIANCE_OCTMAP_ARRAY
layout(set = 0, binding = 1) uniform texture2DArray radiance_octmap;
layout(set = 0, binding = 2) uniform texture2DArray radiance_octmap_next;
#else
layout(set = 0, binding = 1) uniform texture2D radiance_octmap;
layout(set = 0, binding = 2) uniform texture2D radiance_octmap_next;
#endif
layout(set = 0, binding = 3) uniform sampler sky_sampler;
#define DEFAULT_SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP sky_sampler
layout(set = 0, binding = 4, std430) restrict writeonly buffer Boundary { SkyRay rays[]; } boundary;

#define SKY_RADIANCE_SAMPLE_ONLY
#include "../environment/mobile_fog_transport_inc.glsl"

void main() {
	int i = int(gl_LocalInvocationIndex);
	int pattern = int(gl_WorkGroupID.x);
	vec3 dir = voxel_direction(i / 2, pattern) * ((i & 1) == 0 ? 1.0 : -1.0);
	vec3 color = vec3(0);
	if ((scene_data_block.data.flags & SCENE_DATA_FLAGS_USE_AMBIENT_LIGHT) != 0u) {
		color = scene_data_block.data.ambient_light_color_energy.rgb;
		if ((scene_data_block.data.flags & SCENE_DATA_FLAGS_USE_AMBIENT_CUBEMAP) != 0u) {
			vec3 v = mat3(transpose(scene_data_block.data.view_matrix)) * dir;
			vec3 ambient_dir = scene_data_block.data.radiance_inverse_xform * v;
			vec3 sky = sample_sky_radiance(ambient_dir, 0.0, 2.0).rgb;
			color = mix(color, sky * scene_data_block.data.ambient_light_color_energy.a *
					scene_data_block.data.IBL_exposure_normalization, scene_data_block.data.ambient_color_sky_mix);
		}
	}
	boundary.rays[pattern * ANGE_WORLD_PROBE_RAYS + i].direction = vec4(dir, 0);
	boundary.rays[pattern * ANGE_WORLD_PROBE_RAYS + i].radiance = vec4(max(color, vec3(0)), 0);
}
