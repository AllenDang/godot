#[vertex]
#version 450
#VERSION_DEFINES
void main() {
	vec2 pos = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
	gl_Position = vec4(pos*2.0-1.0,0,1);
}

#[fragment]
#version 450
#VERSION_DEFINES
#include "screen_cloud_view_inc.glsl"
layout(set = 0, binding = 0) uniform sampler2D filtered;
#ifndef NATIVE_CLOUD
layout(set = 0, binding = 1) uniform sampler2D distances;
#endif
layout(set = 0, binding = 2) uniform sampler2D depth_tex;
#ifdef NATIVE_CLOUD
#include "../cloud_params_inc.glsl"
#include "../weather_light_inc.glsl"
layout(set = 0, binding = 3) uniform sampler2D weather_probe;
#endif
layout(location = 0) out vec4 cloud;

void main() {
	ivec2 pixel = ivec2(gl_FragCoord.xy);
#ifdef NATIVE_CLOUD
	cloud = texelFetch(filtered, pixel, 0);
	if (p.rain_virga_params.w <= 0.0) return;
#endif
	vec2 size = vec2(textureSize(depth_tex,0));
	vec2 uv = gl_FragCoord.xy / size;
	vec3 eye, ray;
	camera_ray(uv,eye,ray);
	float z = texelFetch(depth_tex,pixel,0).r;
	float scene = scene_distance(uv,z,eye);
#ifndef NATIVE_CLOUD
	// Only local fog still needs a depth-aware spatial expansion.
	vec4 sum = vec4(0);
	float weights = 0.0;
	for (int y=-1; y<=1; ++y) for (int x=-1; x<=1; ++x) {
		ivec2 id = pixel/2+ivec2(x,y);
		if (any(lessThan(id,ivec2(0))) || any(greaterThanEqual(id,textureSize(filtered,0)))) continue;
		vec4 meta = texelFetch(distances,id,0);
		float delta = (meta.x-scene)/max(0.25,0.025*scene);
		vec2 d = (meta.zw-uv)*size;
		float w = exp2(-0.45*dot(d,d)-delta*delta);
		sum += w * texelFetch(filtered,id,0);
		weights += w;
	}
	// Blend ONE, SRC_ALPHA keeps the resolved scene in the attachment.
	cloud = weights > 1e-5 ? sum/weights : vec4(0,0,0,1);
#else
	// Sky pixels already carry the bow. Keep foreground geometry and cloud
	// radiance in front of both the spectral scatter and the dark band.
	if (z > 0.0 && scene > 600.0) {
		float moisture = p.rain_virga_params.w * texelFetch(weather_probe, ivec2(0), 0).a;
		vec4 bow = solar_bows(ray, p.sun.xyz, moisture * smoothstep(600.0, 3200.0, scene));
		cloud.rgb += cloud.a * bow.rgb * view.settings.x;
		cloud.a *= bow.a;
	}
#endif
}
