// LFV_TERRAIN samples the same height field as the atmospheric AP compute.
float lfv_density(vec3 local, vec3 world, bool box, bool terrain, vec2 medium,
		float softness, float base, vec4 rect, vec2 heights) {
	float edge = box ? 1.0-max(max(abs(local.x),abs(local.y)),abs(local.z)) : 1.0-dot(local,local);
	float profile = smoothstep(0.0,softness,edge);
	if (!box) profile *= edge*edge;
	vec2 uv = (world.xz-rect.xy)*rect.zw;
	if (terrain && rect.z > 0.0 && all(greaterThanEqual(uv,vec2(0))) && all(lessThanEqual(uv,vec2(1)))) {
		base = heights.x + LFV_TERRAIN(uv)*heights.y;
	}
	return medium.x * profile * exp(-medium.y*max(0.0,world.y-base));
}

#ifndef LFV_TRANSMITTANCE_ONLY
float lfv_turbulence(vec3 world, vec3 controls, float time_s) {
	vec3 wind = vec3(0.83, 0.055, 0.43) * (time_s * controls.z);
	vec3 uvw = (world - wind) * (controls.y / 24.0);
	float noise = 0.7 * LFV_NOISE(uvw) + 0.3 * LFV_NOISE(uvw.zxy * 2.07 + wind * 0.012);
	return mix(1.0, 2.0 * smoothstep(0.28, 0.74, noise), controls.x);
}
#endif
