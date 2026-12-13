#include "../environment/height_fog_inc.glsl"
layout(set = 0, binding = 0, std140) uniform View {
	mat4 inv_proj, camera, previous_vp, previous_view;
	HeightFogData fog;
	vec4 cascade[3], cloud, cloud_origin, wind_time, screen, settings, volume;
	uvec4 grid;
	vec4 zbin, terrain_rect, terrain_heights;
}
v;

float slice_end(float k) {
	return 0.5 * exp2(k * (log2(2.0 * v.volume.x) / v.volume.y));
}
void view_ray(vec2 uv, out vec3 origin, out vec3 ray) {
	vec4 p = v.inv_proj * vec4(uv * 2.0 - 1.0, 1.0, 1.0);
	p.xyz /= p.w;
	bool ortho = v.screen.z > 0.0;
	origin = ortho ? vec3(p.xy, 0.0) : vec3(0.0);
	ray = ortho ? vec3(0, 0, -1) : normalize(p.xyz);
}

#ifndef QUARTER_SHAFT
uint tile_index(vec2 uv) {
	uvec2 xy = min(uvec2(uv * v.screen.xy) / 16u, v.grid.yz - 1u);
	return xy.y * v.grid.y + xy.x;
}
#endif
