#[compute]
#version 450
#VERSION_DEFINES
#include "../half_inc.glsl"
layout(push_constant, std430) uniform Settings {
	int axis;
	float alpha;
}
settings;
layout(rg16f, set = 0, binding = 1) uniform writeonly image3D dst;
#ifdef BLUR
layout(local_size_x = 4, local_size_y = 4, local_size_z = 4) in;
layout(set = 0, binding = 0) uniform sampler3D src;
#ifdef TEMPORAL
layout(set = 0, binding = 2) uniform sampler3D previous;
#endif
void main() {
	ivec3 p = ivec3(gl_GlobalInvocationID);
	ivec3 dir = ivec3(int(settings.axis == 0), int(settings.axis == 1), int(settings.axis == 2));
	hvec2 result;
	if (settings.axis == 2) {
		// Edge-preserving range kernel (~0.90 EV bin spacing over [-14, +14] EV).
		hvec2 sum = hvec2(texelFetch(src, clamp(p - dir, ivec3(0), ivec3(15, 11, 31)), 0).rg) + half(6.0) * hvec2(texelFetch(src, p, 0).rg) + hvec2(texelFetch(src, clamp(p + dir, ivec3(0), ivec3(15, 11, 31)), 0).rg);
		result = sum * half(0.125);
	} else {
		hvec2 sum = hvec2(0.0);
		for (int i = -2; i <= 2; i++) {
			half w = i == 0 ? half(6.0) : (abs(i) == 1 ? half(4.0) : half(1.0));
			sum += hvec2(texelFetch(src, clamp(p + i * dir, ivec3(0), ivec3(15, 11, 31)), 0).rg) * w;
		}
		result = sum * half(0.0625);
	}
#ifdef TEMPORAL
	// Snap without sampling uninitialized history. Filter numerator and mass together.
	if (settings.alpha < 1.0) {
		result = mix(hvec2(texelFetch(previous, p, 0).rg), result, half(settings.alpha));
	}
#endif
	imageStore(dst, p, vec4(vec2(result), 0.0, 0.0));
}
#else
layout(local_size_x = 64) in;
layout(set = 0, binding = 0) uniform sampler2D src;
// Half-precision LDS cuts shared memory from 16 KiB -> 8 KiB (2x workgroup occupancy on Adreno/Mali);
// per-lane accumulation stays well within FP16 range (<2000) and final 64-lane sum stays FP32.
shared hvec2 bins[32][64];
void main() {
	int lane = int(gl_LocalInvocationIndex);
	ivec2 tile = ivec2(gl_WorkGroupID.xy), size = textureSize(src, 0);
	ivec2 lo = tile * size / ivec2(16, 12), hi = (tile + 1) * size / ivec2(16, 12);
	int width = hi.x - lo.x;
	for (int z = 0; z < 32; ++z) {
		bins[z][lane] = hvec2(0.0);
	}
	if (width > 0) {
		int y = lo.y + lane / width;
		int x = lo.x + (lane - (y - lo.y) * width);
		int step_y = 64 / width;
		int step_x = 64 - step_y * width;
		while (y < hi.y) {
			float y_val = texelFetch(src, ivec2(x, y), 0).a;
			if (isnan(y_val) || isinf(y_val)) {
				y_val = 0.0;
			} else {
				y_val = clamp(y_val, -24.0, 24.0);
			}
			float z = clamp((y_val + 14.0) * (31.0 / 28.0), 0.0, 31.0);
			int a = int(z);
			half f = half(z - float(a));
			hvec2 vy = hvec2(half(y_val), half(1.0));
			bins[a][lane] += vy * (half(1.0) - f);
			bins[min(a + 1, 31)][lane] += vy * f;
			x += step_x;
			y += step_y;
			if (x >= hi.x) {
				x -= width;
				++y;
			}
		}
	}
	barrier();
	if (lane < 32) {
		vec2 sum = vec2(0.0);
		for (int i = 0; i < 64; ++i) {
			sum += vec2(bins[lane][i]);
		}
		// Common scale for all cells, including partial edge tiles.
		imageStore(dst, ivec3(tile, lane), vec4(sum * (192.0 / float(size.x * size.y)), 0.0, 0.0));
	}
}
#endif
