#[compute]

#version 450
#VERSION_DEFINES

#include "../cloud_params_inc.glsl"
#include "../hemioct_cloud_inc.glsl"
#include "screen_cloud_ray_inc.glsl"
#include "screen_cloud_view_inc.glsl"

layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba16f, set = 0, binding = 0) uniform writeonly image2D radiance;
layout(rgba32f, set = 0, binding = 10) uniform writeonly image2D distances;
layout(std430, set = 0, binding = 14) buffer DispatchCommands {
	uint cloud[4];
	uint virga[4];
}
cmds;
layout(std430, set = 0, binding = 15) writeonly buffer CloudTiles {
	uint tiles[];
};
#ifdef CLOUD_HAS_VIRGA
layout(push_constant, std430) uniform TileOffset {
	uint virga_offset;
}
pc;
#endif

shared uint s_flags;

void main() {
	if (gl_LocalInvocationIndex == 0u) {
		s_flags = 0u;
	}
	barrier();

	ivec2 id = ivec2(gl_GlobalInvocationID.xy);
	bool in_bounds = all(lessThan(id, imageSize(radiance)));
	vec2 uv;
	float scene;
	if (in_bounds) {
		vec3 ray, offset;
		vec2 inner;
		float start, stop;
		uint flags = cloud_interval(id, uv, scene, ray, offset, inner, start, stop) ? 1u : 0u;
#ifdef CLOUD_HAS_VIRGA
		if (scene > 200.0 && p.rain_virga_params.x > 0.0 && p.shell.z * p.shell.w > 0.0) {
			flags |= 2u;
		}
#endif
		if (flags != 0u) {
			atomicOr(s_flags, flags);
		}
	}
	barrier();

	// March owns every pixel of a cloud tile, including misses at its edges.
	if (in_bounds && (s_flags & 1u) == 0u) {
		imageStore(radiance, id, vec4(0.0, 0.0, 0.0, 1.0));
		imageStore(distances, id, vec4(scene, 0.0, uv));
	}
	if (gl_LocalInvocationIndex != 0u || s_flags == 0u) {
		return;
	}
	uint tile = gl_WorkGroupID.x | (gl_WorkGroupID.y << 16u);
	if ((s_flags & 1u) != 0u) {
		uint index = atomicAdd(cmds.cloud[0], 1u);
		tiles[index] = tile;
	}
#ifdef CLOUD_HAS_VIRGA
	// Cloud-only tiles still need the deferred distance, air and gain.
	uint index = atomicAdd(cmds.virga[0], 1u);
	tiles[pc.virga_offset + index] = tile;
#endif
}
