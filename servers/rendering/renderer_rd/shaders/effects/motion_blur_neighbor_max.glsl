#[compute]
#version 450
#VERSION_DEFINES
#include "../half_inc.glsl"

layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 0) uniform sampler2D tile_max;
layout(set = 0, binding = 1, rgba16f) uniform restrict writeonly image2D dst;

void main() {
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	ivec2 size = textureSize(tile_max, 0);
	if (any(greaterThanEqual(p, size))) {
		return;
	}
	hvec4 best = hvec4(texelFetch(tile_max, p, 0));
	half min_speed = best.z;
	for (int dy = -1; dy <= 1; ++dy) {
		int ty = clamp(p.y + dy, 0, size.y - 1);
		for (int dx = -1; dx <= 1; ++dx) {
			if (dx == 0 && dy == 0) {
				continue;
			}
			hvec4 nb = hvec4(texelFetch(tile_max, ivec2(clamp(p.x + dx, 0, size.x - 1), ty), 0));
			min_speed = min(min_speed, nb.z);
			if (nb.w > best.w && (dx == 0 || dy == 0 ||
					abs(dot(normalize(nb.xy), normalize(hvec2(dx, dy)))) > half(0.35))) {
				best = nb;
			}
		}
	}
	imageStore(dst, p, vec4(vec2(best.xy), float(min_speed), length(vec2(best.xy))));
}
