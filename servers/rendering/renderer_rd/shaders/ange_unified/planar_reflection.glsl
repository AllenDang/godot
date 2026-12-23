#[compute]
#version 450
#VERSION_DEFINES

#include "../cloud_params_inc.glsl"
#include "../hemioct_cloud_inc.glsl"
layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 0, rgba16f) uniform writeonly image2D reflection;
layout(set = 0, binding = 1) uniform sampler2D terrain;
layout(set = 0, binding = 2) uniform sampler2D horizon_map;
layout(set = 0, binding = 3) uniform sampler2D clouds;
layout(set = 0, binding = 4) uniform sampler2D sky_view;
layout(push_constant, std430) uniform Mirror {
	vec4 rect, horizon_rect, heights;
	vec4 eye_level, origin, du, dv;
	ivec4 dispatch_rect;
}
camera;
const float PI = 3.14159265;
#include "../cloud_sky_view_inc.glsl"

// The two scene relief maps exclude foliage, props and shadow casters.
// Trace only the reflected half-space, independent of main-view visibility.
float elevation(vec2 xz) {
	vec2 uv = (xz - camera.rect.xy) * camera.rect.zw;
	if (camera.rect.z > 0.0 && all(lessThanEqual(abs(uv - 0.5), vec2(0.5)))) {
		return camera.heights.x + camera.heights.y * textureLod(terrain, uv, 0.0).r;
	}
	uv = (xz - camera.horizon_rect.xy) * camera.horizon_rect.zw;
	if (camera.heights.w > 0.0 && all(lessThanEqual(abs(uv - 0.5), vec2(0.5)))) {
		return camera.heights.w * textureLod(horizon_map, uv, 0.0).r;
	}
	return -1e5;
}

shared vec3 s_zenith_sky;
shared vec3 s_sun_col;
shared float s_stop_h;
shared vec2 s_inv_size;

void main() {
	if (gl_LocalInvocationIndex == 0u) {
		s_zenith_sky = 0.55 * sky_radiance(vec3(0.0, 1.0, 0.0));
		s_sun_col = max(p.sun.w, 0.0) * smoothstep(-0.04, 0.04, p.sun.y) * mix(vec3(1.0, 0.48, 0.22), vec3(1.0), smoothstep(0.0, 0.38, p.sun.y)) / PI;
		s_stop_h = max(camera.heights.x + camera.heights.y, camera.heights.w);
		s_inv_size = 1.0 / vec2(imageSize(reflection));
	}
	barrier();

	ivec2 id = ivec2(gl_GlobalInvocationID.xy) + camera.dispatch_rect.xy;
	if (any(greaterThanEqual(id, camera.dispatch_rect.xy + camera.dispatch_rect.zw))) {
		return;
	}
	vec2 uv = (vec2(id) + 0.5) * s_inv_size;
	vec3 ray = normalize(camera.origin.xyz + uv.x * camera.du.xyz + uv.y * camera.dv.xyz);
	if (ray.y <= 0.0001) {
		imageStore(reflection, id, vec4(0));
		return;
	}
	vec3 eye = camera.eye_level.xyz;
	// Oblique near clip in ray space, exactly at the lake plane.
	float start = (camera.eye_level.w - eye.y) / ray.y;
	float stop = min(24000.0, (s_stop_h - eye.y) / ray.y);
	float last = start;
	float t = start + 0.5;
	bool hit = false;
	for (int i = 0; i < 52 && t < stop; ++i) {
		vec3 q = eye + ray * t;
		float gap = q.y - elevation(q.xz);
		if (gap <= 0.0) {
			for (int j = 0; j < 5; ++j) {
				float mid = 0.5 * (last + t);
				q = eye + ray * mid;
				if (q.y > elevation(q.xz)) {
					last = mid;
				} else {
					t = mid;
				}
			}
			hit = true;
			break;
		}
		last = t;
		t += max(3.0 + (t - start) * 0.14, min(210.0, gap * 0.48));
	}
	vec3 sky = sky_radiance(ray);
	vec3 color;
	if (hit) {
		vec3 q = eye + ray * t;
		float dx = max(2.0, t * 0.003);
		vec2 d = vec2(dx, 0);
		vec3 n = normalize(vec3(elevation(q.xz - d) - elevation(q.xz + d), 2.0 * dx,
				elevation(q.xz - d.yx) - elevation(q.xz + d.yx)));
		float snow = smoothstep(510.0, 910.0, q.y) * smoothstep(0.42, 0.78, n.y);
		vec3 albedo = mix(mix(vec3(0.12, 0.105, 0.09), vec3(0.09, 0.135, 0.069), n.y), vec3(0.84, 0.88, 0.95), snow);
		vec3 surface = albedo * (s_zenith_sky + s_sun_col * max(dot(n, p.sun.xyz), 0.0));
		color = mix(surface, sky, 1.0 - exp2((-0.00012 * 1.44269504089) * t));
	} else {
		vec4 cloud = textureLod(clouds, cloud_hemi_encode(ray), 0.0);
		color = sky * clamp(cloud.a, 0.0, 1.0) + cloud.rgb;
	}
	imageStore(reflection, id, vec4(min(color, vec3(64000.0)), 1.0));
}
