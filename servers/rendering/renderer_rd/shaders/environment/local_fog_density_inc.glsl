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

float lfv_turbulence(vec3 world, vec3 controls, float time_s, vec4 drift) {
	if (controls.x <= 0.0) return 1.0;
	vec3 wind = vec3(0.83, 0.055, 0.43) * (time_s * controls.z);
	if (drift.w > 0.0) wind.xz = drift.xy * controls.z * 0.22;
	vec3 uvw = (world - wind) * (controls.y / 24.0);
#ifdef LFV_CURL
	// Precomputed static 32^3 finite-difference curl + base channel a.r in one 3D fetch.
	vec4 ca = LFV_CURL(uvw);
	uvw += 0.19 * ca.xyz;
	float noise = 0.20 * ca.w + 0.54 * LFV_NOISE(uvw).r + 0.26 * LFV_NOISE(uvw.zxy * 2.07 + wind * 0.012).g;
#else
	// Curl of a periodic three-component vector potential. Reuse the
	// centre sample for all three forward differences and the broad lobe.
	vec3 step_x = vec3(1.0 / 32.0, 0, 0);
	vec3 a = LFV_NOISE(uvw).rgb;
	vec3 dx = LFV_NOISE(uvw + step_x).rgb - a;
	vec3 dy = LFV_NOISE(uvw + step_x.yxz).rgb - a;
	vec3 dz = LFV_NOISE(uvw + step_x.zyx).rgb - a;
	vec3 curl = vec3(dy.z - dz.y, dz.x - dx.z, dx.y - dy.x);
	uvw += 0.19 * curl;
	float noise = 0.20 * a.r + 0.54 * LFV_NOISE(uvw).r + 0.26 * LFV_NOISE(uvw.zxy * 2.07 + wind * 0.012).g;
#endif
	return mix(1.0, 2.15 * smoothstep(0.33, 0.69, noise), controls.x);
}
