#include "../environment/height_fog_inc.glsl"
layout(set = 0, binding = 0, std140) uniform View {
	mat4 inv_proj, camera, previous_vp, previous_view;
	HeightFogData fog;
	vec4 cascade[3], cloud, cloud_origin, wind_time, screen, settings;
	uvec4 grid;
	vec4 zbin, terrain_rect, terrain_heights;
}
v;

float slice_end(float k) {
	return 0.5 * exp2(k * (7.5849625 / 24.0));
}
void view_ray(vec2 uv, out vec3 origin, out vec3 ray) {
	vec4 p = v.inv_proj * vec4(uv * 2.0 - 1.0, 1.0, 1.0);
	p.xyz /= p.w;
	bool ortho = v.screen.z > 0.0;
	origin = ortho ? vec3(p.xy, 0.0) : vec3(0.0);
	ray = ortho ? vec3(0, 0, -1) : normalize(p.xyz);
}

#ifndef QUARTER_SHAFT
#include "../environment/local_fog_volume_inc.glsl"
layout(set = 0, binding = 8, std430) readonly buffer Grid {
	uint data[];
}
zbin_grid;
layout(set = 0, binding = 9, std140) uniform Volumes {
	LocalFogVolumeGPU volumes[64];
}
lfv;
layout(set = 0, binding = 10) uniform sampler2D terrain_map;
#define LFV_TERRAIN(uv) textureLod(terrain_map, uv, 0.0).r
#include "../environment/local_fog_column_inc.glsl"
#undef LFV_TERRAIN

uint tile_index(vec2 uv) {
	uvec2 xy = min(uvec2(uv * v.screen.xy) / 16u, v.grid.yz - 1u);
	return xy.y * v.grid.y + xy.x;
}
uvec2 volume_mask(uint tile, float view_depth) {
	if (v.zbin.w == 0.0) {
		return uvec2(0);
	}
	uint offset = 256u + v.grid.y * v.grid.z * 4u;
	uint addr = offset + 64u + 2u * tile;
	uvec2 mask = uvec2(zbin_grid.data[addr], zbin_grid.data[addr + 1u]);
	uint slice = uint(clamp(floor(log2(max(0.05, view_depth)) * v.zbin.x + v.zbin.y), 0.0, 63.0));
	uint count = zbin_grid.data[offset + slice];
	if (count < 32u) {
		return mask & uvec2((1u << count) - 1u, 0u);
	}
	if (count < 64u) {
		mask.y &= (1u << (count - 32u)) - 1u;
	}
	return mask;
}
#endif
