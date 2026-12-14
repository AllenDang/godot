vec3 sky_radiance(vec3 dir) {
	if (p.gain.w == 0.0) {
		return vec3(0.49, 0.64, 0.88) * clamp(p.sun.y * 3.0 + 0.18, 0.025, 1.0);
	}
	// Same two squared elevation intervals and texel centres as sky_view_uv.
	float r = p.eye.w + p.extinction.w;
	float beta = acos(sqrt(max(0.0, r * r - p.eye.w * p.eye.w)) / r);
	float horizon = PI - beta;
	float theta = acos(clamp(dir.y, -1.0, 1.0));
	float v = theta <= horizon ? 1.0 - sqrt(max(0.0, 1.0 - theta / horizon)) : 1.0 + sqrt((theta - horizon) / beta);
	float u = dot(dir.xz, dir.xz) > 0.0 ? atan(dir.z, dir.x) / (2.0 * PI) + 0.5 : 0.5;
	vec2 size = vec2(textureSize(sky_view, 0));
	vec2 uv = (vec2(fract(u), v * 0.5) * size + 0.5) / (size + 1.0);
	float z = smoothstep(0.05, 0.65, dir.y);
	float h = pow(1.0 - clamp(abs(dir.y), 0.0, 1.0), p.horizon.w);
	float a = clamp(dot(dir.xz, p.sun.xz) / max(length(dir.xz) * length(p.sun.xz), 0.0001), 0.0, 1.0);
	vec3 grade = mix(vec3(1.0), p.zenith.xyz, z) * mix(vec3(1.0), p.horizon.xyz, h) *
			(vec3(1.0) + (p.azimuth.xyz - 1.0) * h * a * a * a);
	return textureLod(sky_view, uv, 0.0).rgb * p.gain.rgb * grade;
}
