#[compute]
#version 450
#VERSION_DEFINES

layout(local_size_x = 8, local_size_y = 8) in;
layout(set=0, binding=0) uniform sampler2D scene;
layout(set=0, binding=1) uniform sampler2D source;
layout(rgba16f, set=0, binding=2) uniform writeonly image2D result;
#ifdef SHAFT_COMBINE
shared vec3 halo[100];
#else
layout(set=0, binding=3) uniform sampler2D clouds;
#endif
layout(push_constant, std430) uniform Shaft {
	vec4 center; // UV, aspect, inverse HDR storage multiplier
	vec4 light; // linear colour and forward falloff
} shaft;

vec3 gather_radial(vec2 uv) {
	vec2 delta = uv - shaft.center.xy;
	vec3 sum = vec3(0);
	// Geometric spacing composes exactly. Pass two advances eight first-pass
	// intervals per tap, keeping all 64 positions on the same radial line.
	for (int i = 0; i < 8; ++i) {
		vec2 q = shaft.center.xy + delta;
		if (any(lessThan(q, vec2(0))) || any(greaterThanEqual(q, vec2(1)))) break;
#ifdef SHAFT_COMBINE
		sum += textureLod(source, q, 0.0).rgb;
		delta *= 0.893343; // 0.986^8
#else
		if (textureLod(source, q, 0.0).r <= 1e-6) {
			vec2 angle = delta * vec2(shaft.center.z, 1.0);
			float radial = exp2(-8.0 * dot(angle, angle));
			float tr = textureLod(clouds, q, 0.0).a;
			vec3 sky = min(textureLod(scene, q, 0.0).rgb, vec3(4.0 * shaft.center.w));
			sum += radial * tr * (sky + shaft.light.rgb);
		}
		delta *= 0.986;
#endif
	}
	return sum * 0.125;
}

void main() {
	ivec2 id = ivec2(gl_GlobalInvocationID.xy);
	ivec2 size = imageSize(result);
#ifdef SHAFT_COMBINE
	// Include a one-texel border so each half-resolution thread can resolve
	// four full-resolution pixels without a third pass or modifying TAA history.
	ivec2 half_size = textureSize(source, 0);
	for (int i = int(gl_LocalInvocationIndex); i < 100; i += 64) {
		ivec2 p = ivec2(gl_WorkGroupID.xy) * 8 + ivec2(i % 10, i / 10) - 1;
		vec2 uv = (vec2(clamp(p, ivec2(0), half_size - 1)) + 0.5) / vec2(half_size);
		halo[i] = gather_radial(uv);
	}
	barrier();
	int c = int(gl_LocalInvocationID.y) * 10 + int(gl_LocalInvocationID.x) + 11;
	for (int i = 0; i < 4; ++i) {
		ivec2 offset = ivec2(i & 1, i >> 1);
		ivec2 p = id * 2 + offset;
		if (any(greaterThanEqual(p, size))) continue;
		int x = offset.x * 2 - 1, y = (offset.y * 2 - 1) * 10;
		vec3 energy = (9.0 * halo[c] + 3.0 * (halo[c + x] + halo[c + y]) + halo[c + x + y]) / 16.0;
		vec4 hdr = texelFetch(scene, p, 0);
		imageStore(result, p, vec4(min(hdr.rgb + energy * shaft.light.w, vec3(65504)), hdr.a));
	}
#else
	if (any(greaterThanEqual(id, size))) return;
	imageStore(result, id, vec4(gather_radial((vec2(id) + 0.5) / vec2(size)), 1.0));
#endif
}
