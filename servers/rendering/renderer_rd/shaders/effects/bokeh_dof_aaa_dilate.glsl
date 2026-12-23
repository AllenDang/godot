#[compute]
#version 450
#VERSION_DEFINES

layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

layout(push_constant, std430) uniform SizePush {
	ivec2 eff_half;
	ivec2 eff_tiles;
}
sz;

layout(set = 0, binding = 0) uniform sampler2D src_tile;
layout(set = 0, binding = 1, rgba16f) uniform restrict writeonly image2D dst_tile;

void main() {
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	if (p.x >= sz.eff_tiles.x || p.y >= sz.eff_tiles.y) {
		return;
	}
	ivec2 last = sz.eff_tiles - 1;
#ifdef DILATE_WIDE
	// Only discs wider than the first dilation's safe radius reach a second tile.
	vec3 foreground = texelFetch(src_tile, p, 0).rgb;
#else
	vec3 foreground = vec3(0.0);
#endif
	for (int y = -1; y <= 1; ++y) {
		for (int x = -1; x <= 1; ++x) {
			ivec2 q = clamp(p + ivec2(x, y), ivec2(0), last);
#ifdef DILATE_WIDE
			float coc = texelFetch(src_tile, q, 0).r;
			foreground.r = min(foreground.r, coc < -13.0 ? coc : 0.0);
#else
			foreground = min(foreground, texelFetch(src_tile, q, 0).rgb);
#endif
		}
	}
	imageStore(dst_tile, p, vec4(foreground, 0.0));
}
