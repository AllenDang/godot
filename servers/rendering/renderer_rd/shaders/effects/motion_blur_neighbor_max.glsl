#[compute]
#version 450
#VERSION_DEFINES

layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 0) uniform sampler2D tile_max;
layout(set = 0, binding = 1, rgba16f) uniform writeonly image2D dst;

void main() {
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	ivec2 size = textureSize(tile_max, 0);
	if (any(greaterThanEqual(p, size))) {
		return;
	}
	vec4 best = texelFetch(tile_max, p, 0);
	float min_speed = best.z;
	for (int i = 0; i < 9; ++i) {
		ivec2 delta = ivec2(i % 3 - 1, i / 3 - 1);
		vec4 nb = texelFetch(tile_max, clamp(p + delta, ivec2(0), size - 1), 0);
		min_speed = min(min_speed, nb.z);
		if (nb.w > best.w && (delta.x == 0 || delta.y == 0 ||
				abs(dot(normalize(nb.xy), normalize(vec2(delta)))) > 0.35)) {
			best = nb;
		}
	}
	imageStore(dst, p, vec4(best.xy, min_speed, length(best.xy)));
}
