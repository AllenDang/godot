#[compute]

#version 450

#VERSION_DEFINES

layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

layout(set = 0, binding = 0) uniform sampler2D prev_depth_tex;

layout(set = 0, binding = 1, std430) buffer PageVisibilityBuffer {
	uint page_bits[8]; // 4 rings * 64 pages = 256 bits -> 8 uint32 words
}
page_vis;

layout(set = 0, binding = 2, std140) uniform MarkParams {
	mat4 prev_inv_view_proj;
	mat4 ring_matrices[4];
	ivec4 depth_size_and_rings; // xy = depth_tex_size, z = active_rings, w = stride_shift
}
params;

void main() {
	ivec2 gid = ivec2(gl_GlobalInvocationID.xy) << params.depth_size_and_rings.w;
	if (gid.x >= params.depth_size_and_rings.x || gid.y >= params.depth_size_and_rings.y) {
		return;
	}

	float raw_d = texelFetch(prev_depth_tex, gid, 0).r;
	// Reversed-Z: 0.0 is far plane / sky.
	if (raw_d <= 1e-6) {
		return;
	}

	vec2 uv = (vec2(gid) + vec2(0.5)) / vec2(params.depth_size_and_rings.xy);
	vec4 ndc = vec4(uv * 2.0 - 1.0, raw_d, 1.0);
	vec4 world_h = params.prev_inv_view_proj * ndc;
	vec3 world_pos = world_h.xyz / max(world_h.w, 1e-6);

	int ring_count = clamp(params.depth_size_and_rings.z, 0, 4);
	for (int r = 0; r < ring_count; r++) {
		vec4 shadow_clip = params.ring_matrices[r] * vec4(world_pos, 1.0);
		vec3 suv = shadow_clip.xyz / max(shadow_clip.w, 1e-6);
		if (all(greaterThanEqual(suv.xy, vec2(0.02))) && all(lessThanEqual(suv.xy, vec2(0.98))) && suv.z > 0.0 && suv.z < 1.0) {
			ivec2 page_xy = clamp(ivec2(suv.xy * 8.0), ivec2(0), ivec2(7));
			uint bit_idx = uint(r * 64 + page_xy.y * 8 + page_xy.x);
			atomicOr(page_vis.page_bits[bit_idx >> 5u], 1u << (bit_idx & 31u));
			// Also mark next coarser ring in transition band [0.38..0.50] from center
			vec2 dist_c = abs(suv.xy - vec2(0.5));
			if (max(dist_c.x, dist_c.y) < 0.38) {
				break;
			}
		}
	}
}
