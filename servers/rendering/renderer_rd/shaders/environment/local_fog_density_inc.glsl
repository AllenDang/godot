// LFV_TERRAIN samples the same height field as the atmospheric AP compute.
float lfv_density(vec3 local, vec3 world, bool box, bool terrain, vec2 medium,
		float softness, float base, vec4 rect, vec2 heights) {
#ifdef LFV_BOX_ONLY
	float edge = 1.0 - max(max(abs(local.x), abs(local.y)), abs(local.z));
#else
	float edge = box ? 1.0 - max(max(abs(local.x), abs(local.y)), abs(local.z)) : 1.0 - dot(local, local);
#endif
	if (edge <= 0.0) {
		return 0.0;
	}
	float profile = smoothstep(0.0, softness, edge);
#ifndef LFV_BOX_ONLY
	if (!box) {
		profile *= edge * edge;
	}
#endif
#ifndef LFV_NO_TERRAIN
	if (terrain && rect.z > 0.0) {
		vec2 uv = (world.xz - rect.xy) * rect.zw;
		if (all(greaterThanEqual(uv, vec2(0.0))) && all(lessThanEqual(uv, vec2(1.0)))) {
			base = heights.x + LFV_TERRAIN(uv) * heights.y;
		}
	}
#endif
	return medium.x * profile * exp2((-1.44269504 * medium.y) * max(0.0, world.y - base));
}

float lfv_turbulence_pre(vec3 world, float strength, float inv_scale, vec3 wind) {
	if (strength <= 0.0) {
		return 1.0;
	}
	vec3 uvw = (world - wind) * inv_scale;
	vec3 wind_phase = wind * 0.012;
#ifdef LFV_CURL
	// Precomputed static 32^3 RGBA8 curl (encoded in [-2,2] -> [0,1]) + base channel a.r in one 3D fetch.
	// 0.19 * (ca.xyz * 4.0 - 2.0) == ca.xyz * 0.76 - 0.38.
	vec4 ca = LFV_CURL(uvw);
	uvw += ca.xyz * 0.76 - 0.38;
	float noise = 0.20 * ca.w + 0.54 * LFV_NOISE(uvw).r + 0.26 * LFV_NOISE(uvw.zxy * 2.07 + wind_phase).g;
#else
	// Curl of a periodic three-component vector potential. Reuse the
	// center sample for all three forward differences and the broad lobe.
	vec3 step_x = vec3(1.0 / 32.0, 0, 0);
	vec3 a = LFV_NOISE(uvw).rgb;
	vec3 dx = LFV_NOISE(uvw + step_x).rgb - a;
	vec3 dy = LFV_NOISE(uvw + step_x.yxz).rgb - a;
	vec3 dz = LFV_NOISE(uvw + step_x.zyx).rgb - a;
	vec3 curl = vec3(dy.z - dz.y, dz.x - dx.z, dx.y - dy.x);
	uvw += 0.19 * curl;
	float noise = 0.20 * a.r + 0.54 * LFV_NOISE(uvw).r + 0.26 * LFV_NOISE(uvw.zxy * 2.07 + wind_phase).g;
#endif
	return mix(1.0, 2.15 * smoothstep(0.33, 0.69, noise), strength);
}

float lfv_turbulence(vec3 world, vec3 controls, float time_s, vec4 drift) {
	if (controls.x <= 0.0) {
		return 1.0;
	}
	vec3 wind = vec3(0.83, 0.055, 0.43) * (time_s * controls.z);
	if (drift.w > 0.0) {
		wind.xz = drift.xy * controls.z * 0.22;
	}
	return lfv_turbulence_pre(world, controls.x, controls.y * (1.0 / 24.0), wind);
}
