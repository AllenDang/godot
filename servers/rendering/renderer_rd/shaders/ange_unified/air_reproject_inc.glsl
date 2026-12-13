#include "screen_cloud_view_inc.glsl"
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba16f, set = 0, binding = 0) uniform writeonly image2D filtered;
layout(set = 0, binding = 1) uniform sampler2D current;
layout(set = 0, binding = 2) uniform sampler2D distances;
layout(set = 0, binding = 3) uniform sampler2D history;
layout(set = 0, binding = 4) uniform sampler2D old_distances;

vec4 ycocg(vec4 c) {
	return vec4(dot(c.rgb,vec3(0.25,0.5,0.25)),(c.r-c.b)*0.5,(-c.r+2.0*c.g-c.b)*0.25,c.a);
}
vec4 rgb(vec4 c) {
	return vec4(c.x+c.y-c.z,c.x+c.z,c.x-c.y-c.z,c.w);
}
void main() {
	ivec2 id = ivec2(gl_GlobalInvocationID.xy), size = imageSize(filtered);
	if (any(greaterThanEqual(id,size))) return;
	vec4 sample_now = texelFetch(current,id,0);
	vec4 meta = texelFetch(distances,id,0);
	if (view.drift.w > 0.0 && meta.y > 0.0) {
		vec3 eye, ray;
		camera_ray(meta.zw,eye,ray);
		vec3 world = eye + ray*meta.y - view.drift.xyz;
		vec4 clip = view.prev_view_proj * vec4(world,1.0);
#ifdef LOCAL_FOG_SURFACE
		// Sky has no finite depth. Reproject direction without camera translation.
		if (meta.x >= 80000.0) clip = view.prev_view_proj * vec4(view.previous_eye.xyz + ray * meta.x, 1.0);
#endif
		vec2 uv = clip.xy / max(clip.w,1e-6) * 0.5 + 0.5;
		if (clip.w > 0.0 && all(lessThan(abs(uv-0.5),vec2(0.5)))) {
			float expected = distance(world,view.previous_eye.xyz);
			float surface = meta.x >= 80000.0 ? 80000.0 : distance(eye + ray*meta.x,view.previous_eye.xyz);
			// Reject disoccluded taps before bilinear reconstruction. A single
			// nearest-depth test lets background history leak over silhouettes.
#ifdef LOCAL_FOG_SURFACE
			// The representative can sit at any of four full-resolution pixels.
			// Preserve its subpixel offset so stationary samples land on themselves.
			vec2 pos = vec2(id) + (uv - meta.zw) * vec2(size);
#else
			vec2 pos = uv * vec2(size) - 0.5;
#endif
			vec4 previous = vec4(0);
			float weight = 0.0;
			for (int i = 0; i < 4; ++i) {
				ivec2 tap = ivec2(floor(pos)) + ivec2(i & 1, i >> 1);
				if (any(lessThan(tap, ivec2(0))) || any(greaterThanEqual(tap, size))) continue;
				vec2 old = texelFetch(old_distances, tap, 0).xy;
				if (old.y <= 0.0 || abs(old.x - surface) > 0.03 * surface ||
						abs(old.y - expected) > max(20.0, 0.20 * expected)) continue;
				vec2 w = 1.0 - abs(vec2(tap) - pos);
				previous += texelFetch(history, tap, 0) * (w.x * w.y);
				weight += w.x * w.y;
			}
			if (weight > 0.0) {
				vec4 mean = vec4(0), square = vec4(0);
				float count = 0.0;
				for (int y = -1; y <= 1; ++y) for (int x = -1; x <= 1; ++x) {
					ivec2 tap = clamp(id + ivec2(x, y), ivec2(0), size - 1);
					if (abs(texelFetch(distances, tap, 0).x - meta.x) > 0.03 * meta.x) continue;
					vec4 v = ycocg(texelFetch(current, tap, 0));
					mean += v;
					square += v * v;
					count += 1.0;
				}
				mean /= count;
				vec4 sigma = sqrt(max(square / count - mean * mean, vec4(0))) * 1.25;
				vec4 clipped = clamp(ycocg(previous / weight), mean - sigma, mean + sigma);
#ifdef LOCAL_FOG_SURFACE
				// Reuse only depth-compatible neighbours from the variance pass.
				sample_now = mix(sample_now, rgb(mean), 0.22);
#endif
				sample_now = mix(sample_now, rgb(clipped), 0.90 * weight);
			}
		}
	}
	imageStore(filtered,id,clamp(sample_now,vec4(0),vec4(64000,64000,64000,1)));
}
