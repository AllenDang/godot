#[compute]
#version 450
#VERSION_DEFINES
#ifdef CAUSTIC_DOWNSAMPLE
layout(local_size_x = 16, local_size_y = 16) in;
layout(set = 0, binding = 0) uniform sampler2D mip0_tex;
layout(set = 0, binding = 1, r16f) uniform writeonly image2D mip1_img;
layout(set = 0, binding = 2, r16f) uniform writeonly image2D mip2_img;
layout(set = 0, binding = 3, r16f) uniform writeonly image2D mip3_img;
shared float s_m1[16][16];
shared float s_m2[8][8];
void main() {
	ivec2 p1 = ivec2(gl_GlobalInvocationID.xy);
	ivec2 lid = ivec2(gl_LocalInvocationID.xy);
	ivec2 s1 = imageSize(mip1_img);
	// A bilinear fetch at the center of each 2x2 mip0 block is an exact 2x2 box average.
	vec2 uv = (vec2(p1) + 0.5) / vec2(s1);
	float v1 = textureLod(mip0_tex, uv, 0.0).r;
	s_m1[lid.y][lid.x] = v1;
	if (all(lessThan(p1, s1))) {
		imageStore(mip1_img, p1, vec4(v1));
	}
	barrier();
	if (lid.x < 8 && lid.y < 8) {
		int bx = lid.x * 2;
		int by = lid.y * 2;
		float v2 = 0.25 * (s_m1[by][bx] + s_m1[by][bx + 1] + s_m1[by + 1][bx] + s_m1[by + 1][bx + 1]);
		s_m2[lid.y][lid.x] = v2;
		ivec2 p2 = ivec2(gl_WorkGroupID.xy) * 8 + lid;
		if (all(lessThan(p2, imageSize(mip2_img)))) {
			imageStore(mip2_img, p2, vec4(v2));
		}
	}
	barrier();
	if (lid.x < 4 && lid.y < 4) {
		int bx = lid.x * 2;
		int by = lid.y * 2;
		float v3 = 0.25 * (s_m2[by][bx] + s_m2[by][bx + 1] + s_m2[by + 1][bx] + s_m2[by + 1][bx + 1]);
		ivec2 p3 = ivec2(gl_WorkGroupID.xy) * 4 + lid;
		if (all(lessThan(p3, imageSize(mip3_img)))) {
			imageStore(mip3_img, p3, vec4(v3));
		}
	}
}
#else
layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 1, r16f) uniform writeonly image2D water_caustics_map;
layout(set = 0, binding = 0) uniform sampler2D detail_atlas;
layout(set = 0, binding = 2) uniform sampler2DArray ocean_normals;
layout(push_constant, std430) uniform Caustics {
	vec3 sun_dir;
	float time;
	vec4 ocean; // Wind vector, speed and active ocean weight.
	vec2 sea_origin;
	vec2 center;
}
pc;

shared vec2 offsets[10][10];
// One exact wind-sea period at sea, three short wave periods inland.
#define tile (pc.ocean.w > 0.0 ? 37.0 : 15.48)

// Integer wave numbers keep both the phase and its slope periodic.
vec2 slope(vec2 uv, vec2 cycles, float strength, float phase) {
	float k = length(cycles) * (6.2831853 / tile);
	return normalize(cycles) * strength * cos(6.2831853 * dot(cycles, uv) - sqrt(9.81 * k) * pc.time * mix(1.0, clamp(pc.ocean.z / 8.0, 0.45, 1.8), pc.ocean.w) + phase);
}

vec2 ocean_slope(vec2 uv, float layer) {
	vec3 n = textureLod(ocean_normals, vec3(uv, layer), 0.0).xyz;
	return -n.xz / max(n.y, 0.25);
}

vec2 projected_offset(vec2 uv) {
	vec2 gradient;
	if (pc.ocean.w > 0.0) {
		// The 217 m swell is not commensurate with the 37 m wind sea.
		// Sample its native phase around the viewer, folding only the outer
		// border back to the same phase and derivative on opposite edges.
		vec2 q = fract(uv - pc.center / tile + 0.5) - 0.5;
		q -= sign(q) * 0.5 * smoothstep(vec2(0.33), vec2(0.5), abs(q));
		gradient = ocean_slope((pc.center - pc.sea_origin + q * tile) / 217.0, 0.0) + ocean_slope(uv - pc.sea_origin / tile, 1.0);
		vec2 band = round(pc.ocean.xy * 28.0) + vec2(1, 0);
		gradient += slope(uv, band, 0.058, 1.3) + slope(uv, vec2(-band.y, band.x) + vec2(11, 7), 0.042, 2.7);
	} else {
		gradient = slope(uv, vec2(2, -2), 0.105, 3.1) + slope(uv, vec2(9, 4), 0.075, 0.0) + slope(uv, vec2(-7, 16), 0.060, 1.7) + slope(uv, vec2(21, -11), 0.052, 4.3) + slope(uv, vec2(18, 27), 0.034, 2.25);
	}
	// The atlas alpha now varies over wind patches. Use the finer, warped
	// height detail at an integer repeat to retain short, periodic ripples.
	float ripple = textureLod(detail_atlas, uv * (pc.ocean.w > 0.0 ? vec2(4.0, 3.0) : vec2(2.0, 1.0)) + vec2(0.011, -0.015) * pc.time, 1.5).r - 0.43;
	gradient += vec2(0.045, -0.034) * ripple;
	vec3 n = normalize(vec3(-gradient.x, 1.0, -gradient.y));
	vec3 ray = refract(-pc.sun_dir, n, 1.0 / 1.333);
	return ray.xz * (4.0 / max(0.1, -ray.y));
}

void main() {
	float pitch = tile / float(imageSize(water_caustics_map).x);
	// One-texel halo. Differentiate offsets only, so no seam in the base plane.
	for (uint i = gl_LocalInvocationIndex; i < 100u; i += 64u) {
		ivec2 q = ivec2(i % 10u, i / 10u);
		vec2 p = vec2(gl_WorkGroupID.xy * 8u) + vec2(q) - 0.5;
		offsets[q.y][q.x] = projected_offset(fract(p * (pitch / tile)));
	}
	barrier();
	int x = int(gl_LocalInvocationID.x) + 1;
	int y = int(gl_LocalInvocationID.y) + 1;
	vec2 dx = vec2(1, 0) + (offsets[y][x + 1] - offsets[y][x - 1]) / (2.0 * pitch);
	vec2 dy = vec2(0, 1) + (offsets[y + 1][x] - offsets[y - 1][x]) / (2.0 * pitch);
	float det_J = dx.x * dy.y - dx.y * dy.x;
	// Resolve the zero contour across steep folds. A pixel-wide footprint
	// avoids turning a thin arc into isolated hot texels as the waves move.
	vec2 mid = offsets[y][x];
	vec2 dxx = (offsets[y][x + 1] + offsets[y][x - 1] - 2.0 * mid) / pitch;
	vec2 dyy = (offsets[y + 1][x] + offsets[y - 1][x] - 2.0 * mid) / pitch;
	vec2 dxy = (offsets[y + 1][x + 1] + offsets[y - 1][x - 1] - offsets[y - 1][x + 1] - offsets[y + 1][x - 1]) * (0.25 / pitch);
	vec2 grad = transpose(mat2(dxx, dxy)) * vec2(dy.y, -dy.x) + transpose(mat2(dxy, dyy)) * vec2(-dx.y, dx.x);
	float width2 = clamp(0.48 * dot(grad, grad), 0.024, 0.28);
	float focus = width2 / (width2 + det_J * det_J);
	float intensity = 6.2 * focus * focus + 0.52 * focus;
	imageStore(water_caustics_map, ivec2(gl_GlobalInvocationID.xy), vec4(intensity));
}
#endif
