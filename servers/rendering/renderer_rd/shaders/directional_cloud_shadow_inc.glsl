// A plate uses the same rotated equirectangular coordinates and Beer optical
// depth as the visible sky. The source is a repeating, linear-filtered sRGB view.
#include "hemioct_cloud_inc.glsl"

float unified_map_transmittance(vec3 world_pos, vec4 control, vec4 origin, vec2 inv_size, bool fully_below) {
	// T is horizontal. Reconstruct B from its vertical component and L.y.
	vec3 t = vec3(control.y, 0, control.w);
	vec3 b = vec3(t.z * origin.x, origin.y, -t.x * origin.x);
	vec2 uv = vec2(dot(t, world_pos), dot(b, world_pos)) * 0.0001 + origin.zw;
	if (any(greaterThan(abs(uv - 0.5), vec2(0.5)))) {
		return 1.0;
	}
	vec2 edge = 0.5 * inv_size;
	vec2 optical = CLOUD_SAMPLE(clamp(uv, edge, 1.0 - edge)).rg;
	float below = 1.0;
	if (!fully_below) {
		below = 1.0 - smoothstep(optical.y - 120.0, optical.y + 180.0, world_pos.y);
	}
	return exp2(-1.44269504 * optical.x * control.z * below);
}

#ifndef LFV_CLOUD_MODE_2
float unified_plate_transmittance(const vec3 world_pos, const vec3 sun_dir, const vec4 control, const vec4 origin) {
#ifndef LFV_CLOUD_MODE_1
	if (control.x == 0.0 || control.z <= 0.0) {
		return 1.0;
	}
	if (control.x == 2.0) {
		return unified_map_transmittance(world_pos, control, origin, 1.0 / vec2(CLOUD_SIZE), false);
	}
#endif
	if (sun_dir.y <= 0.02) {
		return 1.0;
	}
	vec3 relative = world_pos - origin.xyz;
	if (relative.y >= control.y) {
		return 1.0;
	}
	vec2 deck = relative.xz + sun_dir.xz * ((control.y - relative.y) / sun_dir.y);
	vec3 v = normalize(vec3(deck.x, control.y, deck.y));
	float lon = dot(v.xz, v.xz) > 1e-12 ? atan(v.x, -v.z) : 0.0;
	vec2 uv = vec2(fract(lon * 0.15915494309 + control.w), acos(clamp(v.y, -1.0, 1.0)) * 0.31830988618);
	vec3 rgb = CLOUD_SAMPLE(uv).rgb;
	float mask = pow(max(max(rgb.r, rgb.g), rgb.b), 1.0 / 2.2);
	float density = clamp((mask - (1.0 - origin.w)) / max(origin.w, 0.001), 0.0, 1.0);
	return 1.0 - control.z * smoothstep(0.02, 0.12, sun_dir.y) * (1.0 - exp(-3.0 * density));
}
#endif
#ifdef CLOUD_CONTROL
float sample_unified_cloud_transmittance(vec3 world_pos, vec3 sun_dir) {
	return unified_plate_transmittance(world_pos, sun_dir, CLOUD_CONTROL, CLOUD_ORIGIN);
}
#endif
