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
	vec3 wind = vec3(0.83, 0.055, 0.43) * (time_s * controls.z);
	if (drift.w > 0.0) wind.xz = drift.xy;
	vec3 uvw = (world - wind) * (controls.y / 24.0);
	if (controls.x <= 0.0) return 1.0;
	vec3 dx = vec3(1.0 / 32.0, 0, 0);
	vec3 dz = dx.zyx;
	// Rotate the stream-function gradient into a divergence-free XZ flow.
	vec2 curl = vec2(LFV_NOISE(uvw + dz).a - LFV_NOISE(uvw - dz).a,
			LFV_NOISE(uvw - dx).a - LFV_NOISE(uvw + dx).a);
	uvw.xz += 0.12 * curl;
	float noise = 0.7 * LFV_NOISE(uvw).r + 0.3 * LFV_NOISE(uvw.zxy * 2.07 + wind * 0.012).g;
	return mix(1.0, 2.0 * smoothstep(0.28, 0.74, noise), controls.x);
}
