// A plate uses the same rotated equirectangular coordinates and Beer optical
// depth as the visible sky. The source is a repeating, linear-filtered sRGB view.
float unified_plate_transmittance(vec3 world_pos, vec3 sun_dir, vec4 control, vec4 origin) {
	if (control.x != 1.0 || control.z <= 0.0 || sun_dir.y <= 0.02) return 1.0;
	vec3 relative = world_pos - origin.xyz;
	if (relative.y >= control.y) return 1.0;
	vec2 deck = relative.xz + sun_dir.xz * ((control.y - relative.y) / sun_dir.y);
	vec3 v = normalize(vec3(deck.x, control.y, deck.y));
	float lon = dot(v.xz, v.xz) > 1e-12 ? atan(v.x, -v.z) : 0.0;
	vec2 uv = vec2(fract(lon * 0.15915494309 + control.w), acos(clamp(v.y, -1.0, 1.0)) * 0.31830988618);
	vec3 rgb = CLOUD_SAMPLE(uv);
	float mask = pow(max(max(rgb.r, rgb.g), rgb.b), 1.0 / 2.2);
	float density = clamp((mask - (1.0 - origin.w)) / max(origin.w, 0.001), 0.0, 1.0);
	return 1.0 - control.z * smoothstep(0.02, 0.12, sun_dir.y) * (1.0 - exp(-3.0 * density));
}
#ifdef CLOUD_CONTROL
float sample_unified_cloud_transmittance(vec3 world_pos, vec3 sun_dir) {
	return unified_plate_transmittance(world_pos, sun_dir, CLOUD_CONTROL, CLOUD_ORIGIN);
}
#endif
