#include "../environment/height_fog_inc.glsl"
layout(set = 0, binding = 0, std140) uniform View {
	mat4 inv_proj, camera, previous_vp, previous_view;
	HeightFogData fog;
	vec4 cascade[3], cloud, cloud_origin;
	vec4 frame_params; // inverse projection diagonal, sparse perspective flag, frame
	vec4 screen, settings, volume;
	uvec4 grid;
	vec4 zbin, terrain_rect, terrain_heights;
	uvec4 light_mask;
	vec4 precomp; // log2(2 * far), reciprocal, log slice step, slice ratio
	vec4 sun_wind; // wind displacement, inverse cloud map size
	vec4 froxel_size; // width, height, reciprocal width and height
}
v;

void view_ray(vec2 uv, out vec3 origin, out vec3 ray) {
	vec2 ndc = uv * 2.0 - 1.0;
	if (v.frame_params.z > 0.0) {
		vec2 xy = ndc * v.frame_params.xy + v.inv_proj[2].xy + v.inv_proj[3].xy;
		vec2 zw = v.inv_proj[2].zw + v.inv_proj[3].zw;
		origin = vec3(0.0);
		ray = normalize(vec3(xy, zw.x) / zw.y);
		return;
	}
	vec4 p = v.inv_proj * vec4(ndc, 1.0, 1.0);
	p.xyz /= p.w;
	bool ortho = v.screen.z > 0.0;
	origin = ortho ? vec3(p.xy, 0.0) : vec3(0.0);
	ray = ortho ? vec3(0, 0, -1) : normalize(p.xyz);
}

#ifndef QUARTER_SHAFT
vec2 froxel_uv(vec2 pixel) {
	// Multiplying by a rounded reciprocal alone can move a sample across
	// a Z-bin tile boundary. Recover the division residual before rounding.
	vec2 uv = pixel * v.froxel_size.zw;
	precise vec2 residual = fma(-uv, v.froxel_size.xy, pixel);
	return fma(residual, v.froxel_size.zw, uv);
}

uint tile_index(vec2 uv) {
	uvec2 xy = min(uvec2(uv * v.screen.xy) / 16u, v.grid.yz - 1u);
	return xy.y * v.grid.y + xy.x;
}
#endif
