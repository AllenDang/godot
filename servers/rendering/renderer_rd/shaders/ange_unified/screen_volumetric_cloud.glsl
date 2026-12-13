#[compute]

#version 450
#VERSION_DEFINES

#include "../cloud_density_inc.glsl"
#include "../cloud_weather_inc.glsl"
#include "../environment/unified_air_transport_inc.glsl"
#include "screen_cloud_view_inc.glsl"
layout(local_size_x = 8, local_size_y = 8) in;
layout(rgba16f, set = 0, binding = 0) uniform writeonly image2D radiance;
layout(set = 0, binding = 6) uniform sampler2D depth_tex;
layout(set = 0, binding = 9) uniform sampler3D ap_volume;
layout(rgba32f, set = 0, binding = 10) uniform writeonly image2D distances;

// Integrate the rain layer separately so rays from above and below the deck
// compose in the correct order, including pixels where no cloud was hit.
void virga(vec3 eye, vec3 ray, float scene, float seed, Discharge bolt, inout vec3 L, inout float T, inout float moment) {
	float dy = abs(ray.y) < 1e-6 ? 1e-6 : ray.y;
	vec2 bounds = (vec2(0.0, p.shell.x) - eye.y) / dy;
	float start = max(0.2, min(bounds.x, bounds.y));
	float end = min(min(18.0, scene), max(bounds.x, bounds.y));
	if (end <= start) return;
	float ds = (end - start) / 16.0;
	vec3 sun = incident(p.sun, p.shell.x * 0.5) * smoothstep(-0.04, 0.02, p.sun.y);
	vec3 source = cloud_ambient(ray) * 0.55 + sun * hg(dot(ray, p.sun.xyz), 0.75) / (4.0 * PI);
	source *= mix(vec3(1), vec3(0.21, 0.29, 0.42), p.rain_virga_params.y);
	vec3 rain_L = vec3(0);
	float rain_T = 1.0, rain_moment = 0.0;
	for (int i = 0; i < 16; ++i) {
		float t = start + ds * (float(i) + fract(seed + float(i)*0.754878));
		vec3 pos = eye + ray * t;
		// Trace a falling column back to its generating cell at 12 m/s.
		vec2 coord = pos.xz - p.wind.xy - (p.wind.zw / 0.06) * ((p.shell.x - pos.y) / 12.0);
		vec4 cell = textureLod(weather_tex, coord / 64.0, 0.0);
		float mask = p.ground.w > 0.0 ? smoothstep(0.5, 0.9, cell.r) : cell.b;
		if (mask <= 0.0) continue;
		float streak = textureLod(erosion_tex, vec3(coord * 1.4, (pos.y + p.rain_virga_params.z * 0.012) * 0.45), 0.0).r;
		float falloff = smoothstep(0.2, 0.9, t) * smoothstep(0.0, 0.38, pos.y / p.shell.x);
		float sigma = p.rain_virga_params.x * mask * falloff * (0.12 + 0.9 * streak * streak);
		float w = rain_T * (1.0 - exp(-sigma * ds));
		vec3 lit = source;
		if (p.lightning_color_intensity.a > 0.0) {
			float d = distance(pos, bolt.pos_radius.xyz);
			lit += 0.20 * bolt.flash * exp(-1.6 * d) / (1.0 + d * d);
		}
		rain_L += w * lit;
		rain_moment += w * t;
		rain_T -= w;
	}
	if (eye.y < p.shell.x) {
		L = rain_L + rain_T * L;
		moment = rain_moment + rain_T * moment;
	} else {
		L += T * rain_L;
		moment += T * rain_moment;
	}
	T *= rain_T;
}

void main() {
	ivec2 id = ivec2(gl_GlobalInvocationID.xy);
	if (any(greaterThanEqual(id, imageSize(radiance)))) return;
	ivec2 size = textureSize(depth_tex, 0);
	int frame = int(view.settings.w);
	// Interleave the near and far representatives on discontinuities.
	// A flat footprint cycles all four centres over four frames.
	float nearest = -1.0, farthest = 2.0;
	ivec2 near_px, far_px;
	for (int i = 0; i < 4; ++i) {
		int j = (i + frame) & 3;
		ivec2 px = min(id * 2 + ivec2(j & 1, j >> 1), size - 1);
		float z = texelFetch(depth_tex, px, 0).r;
		if (z < farthest) { farthest = z; far_px = px; }
		if (z > nearest) { nearest = z; near_px = px; }
	}
	bool foreground = ((id.x + id.y + frame) & 1) == 0;
	vec2 uv = (vec2(foreground ? near_px : far_px) + 0.5) / vec2(size);
	vec3 eye, ray;
	camera_ray(uv, eye, ray);
	float scene = scene_distance(uv, foreground ? nearest : farthest, eye);
	vec3 offset = eye * 0.001 - p.eye.xyz;
	vec3 radial = offset + vec3(0, p.eye.y, 0);
	vec2 inner = cloud_sphere(radial, ray, p.eye.w, p.shell.x);
	vec2 outer = cloud_sphere(radial, ray, p.eye.w, p.shell.x + p.shell.y);
	vec2 ground = cloud_sphere(radial, ray, p.eye.w, 0.0);
	float stop = min(outer.y, scene * 0.001);
	if (ground.x > 0.0 && ground.y >= ground.x) stop = min(stop, ground.x);
	float start = max(0.0005, outer.x);
	if (inner.x <= start && inner.y > start) start = inner.y;
	vec3 L = vec3(0);
	float T = 1.0, moment = 0.0;
	Discharge bolt = cloud_discharge();
	float seed = fract(52.982 * fract(dot(vec2(id) + 5.588238 * view.settings.w, vec2(0.06711056,0.00583715))));
	if (stop > start && p.shell.z * p.shell.w > 0.0) {
		float solar = smoothstep(-0.065, -0.026, p.sun.y);
		float mid = p.shell.x + p.shell.y * 0.5;
		vec3 sun = incident(p.sun, mid) * solar;
		vec3 moon = lunar_incident(mid, 1.0 - solar);
		vec3 light = dot(sun,sun) >= dot(moon,moon) ? p.sun.xyz : p.moon.xyz;
		vec3 ambient = cloud_ambient(ray);
		vec3 phase_s = scattering(dot(ray,p.sun.xyz)), phase_m = scattering(dot(ray,p.moon.xyz));
		vec3 bounce = p.ground.rgb * (ambient + (sun + moon) * max(0.0, light.y) / PI) * 0.48;
		bool high = view.settings.z > 0.0;
		// A grazing ray can leave the shell through its inner wall and
		// enter again. March only the occupied intervals, in front-to-back order.
		for (int segment = 0; segment < 2; ++segment) {
			float end = inner.x > start && inner.y > inner.x ? min(stop,inner.x) : stop;
			float fine = (end-start) / (high ? 48.0 : 28.0);
			float coarse = (end-start) / (high ? 32.0 : 20.0);
			for (int i = 0; i < (high ? 48 : 28) && start < end && T > 0.008; ++i) {
				float ds = min(fine, end-start);
				float t = start + ds * (0.1 + 0.8 * fract(seed + float(i)*0.754878));
				vec3 pos = offset + ray*t;
				Deck deck;
				float h;
				float rho = density_at(pos, deck, h);
				if (rho <= 0.0) { start += coarse; continue; }
				float tau = shadow_depth(pos,light,true,deck);
				vec3 beer = cloud_orders(tau);
				float powder = 1.0 - exp(-2.0 * (tau + rho*ds*3.8));
				vec3 multi = (sun * dot(phase_s,beer) + moon * dot(phase_m,beer)) * mix(0.32,1.0,powder);
				vec3 source = cloud_diffuse(ambient, bounce, h) + multi;
				source *= 1.0 - 0.42 * deck.rain * (1.0-h);
				source = storm_scatter(source, bolt, pos, powder, rho, h);
				float fade = smoothstep(0.0,ds,scene*0.001-t);
				float w = T * (1.0 - exp(-3.8*rho*ds*fade));
				L += w * source;
				moment += w*t;
				T -= w;
				start += ds;
			}
			if (end >= stop || inner.y >= stop || T <= 0.008) break;
			start = inner.y;
		}
	}
	if (p.rain_virga_params.x > 0.0 && p.shell.z * p.shell.w > 0.0) {
		virga(eye * 0.001, ray, scene * 0.001, seed, bolt, L, T, moment);
	}
	float mean_m = 1000.0 * moment / max(1.0-T,1e-6);
	if (mean_m > view.spectral.w && view.settings.y > 0.0) {
		vec3 q = ap_sample_coord(uv,mean_m,view.spectral.w,textureSize(ap_volume,0));
		AirSegment air = eval_chromatic_ap(textureLod(ap_volume,q,0.0),view.spectral.rgb);
		L = L * air.transmittance + air.inscatter * (1.0-T);
	}
	imageStore(radiance,id,vec4(min(L * view.settings.x, vec3(64000.0)),T));
	imageStore(distances,id,vec4(scene, mean_m, uv));
}
