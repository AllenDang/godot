// A plate uses the same rotated equirectangular coordinates and Beer optical
// depth as the visible sky. The source is a repeating, linear-filtered sRGB view.
#include "hemioct_cloud_inc.glsl"

float unified_plate_transmittance(vec3 world_pos, vec3 sun_dir, vec4 control, vec4 origin) {
	if (control.x == 0.0 || control.z <= 0.0 || sun_dir.y <= 0.02) return 1.0;
	if (control.x == 2.0) {
		vec3 w=(world_pos-vec3(origin.x,0,origin.z))*.001;
		vec2 shell=cloud_sphere(w,sun_dir,origin.w,control.y*.001);
		if(shell.y <= 0.) return 1.;
		vec3 ray=normalize(w+sun_dir*shell.y-vec3(0,origin.y*.001,0));
		vec2 edge = 0.5 / vec2(CLOUD_SIZE);
		float T = CLOUD_SAMPLE(clamp(cloud_hemi_encode(ray), edge, 1.0 - edge)).a;
		return mix(1.0,T,control.z*smoothstep(.02,.12,sun_dir.y));
	}
	vec3 relative = world_pos - origin.xyz;
	if (relative.y >= control.y) return 1.0;
	vec2 deck = relative.xz + sun_dir.xz * ((control.y - relative.y) / sun_dir.y);
	vec3 v = normalize(vec3(deck.x, control.y, deck.y));
	float lon = dot(v.xz, v.xz) > 1e-12 ? atan(v.x, -v.z) : 0.0;
	vec2 uv = vec2(fract(lon * 0.15915494309 + control.w), acos(clamp(v.y, -1.0, 1.0)) * 0.31830988618);
	vec3 rgb = CLOUD_SAMPLE(uv).rgb;
	float mask = pow(max(max(rgb.r, rgb.g), rgb.b), 1.0 / 2.2);
	float density = clamp((mask - (1.0 - origin.w)) / max(origin.w, 0.001), 0.0, 1.0);
	return 1.0 - control.z * smoothstep(0.02, 0.12, sun_dir.y) * (1.0 - exp(-3.0 * density));
}
#ifdef CLOUD_CONTROL
float sample_unified_cloud_transmittance(vec3 world_pos, vec3 sun_dir) {
	return unified_plate_transmittance(world_pos, sun_dir, CLOUD_CONTROL, CLOUD_ORIGIN);
}
#endif
