#[compute]

#version 450
#VERSION_DEFINES
#include "../cloud_density_inc.glsl"

layout(local_size_x = 8, local_size_y = 8) in;
layout(rg16f, set = 0, binding = 0) uniform writeonly image2D optical_map;

void main() {
	ivec2 pixel = ivec2(gl_GlobalInvocationID.xy);
	vec2 uv = (vec2(pixel) + 0.5) / vec2(imageSize(optical_map));
	vec2 plane = (uv - 0.5) * 10.0 + vec2(p.shadow_t.w, p.shadow_b.w);
	vec3 origin = plane.x * p.shadow_t.xyz + plane.y * p.shadow_b.xyz;
	vec3 light = cross(p.shadow_t.xyz, p.shadow_b.xyz);
	float ds = p.shell.y / (12.0 * light.y);
	vec3 pos = origin + light * ((p.shell.x - origin.y) / light.y + 0.5 * ds);
	float weight = 0.0, moment = 0.0;
	for (int i = 0; i < 12; ++i, pos += light * ds) {
		Deck deck;
		float h;
		float rho = density_at(pos - p.eye.xyz, deck, h);
		weight += rho;
		moment += rho * pos.y;
	}
	float mean_height = weight > 0.0 ? moment / weight : p.shell.x + 0.5 * p.shell.y;
	imageStore(optical_map, pixel, vec4(weight * ds * 3.8, mean_height * 1000.0, 0, 0));
}
