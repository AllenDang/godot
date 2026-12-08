// Scene-linear target primaries -> log-shaped, texel-centred lattice.
vec3 sample_combined_lut(sampler3D lut, vec3 scene, bool tetrahedral) {
	vec3 u = clamp(log2(1.0 + max(scene, vec3(0.0)) * 4096.0) / log2(4194305.0), 0.0, 1.0);
	if (!tetrahedral) {
		return textureLod(lut, (31.0 * u + 0.5) / 32.0, 0.0).rgb;
	}
	vec3 cell = u * 31.0;
	ivec3 i = min(ivec3(cell), ivec3(30));
	vec3 f = cell - vec3(i);
	int hi = f.x >= f.y ? (f.x >= f.z ? 0 : 2) : (f.y >= f.z ? 1 : 2);
	int lo = f.x < f.y ? (f.x < f.z ? 0 : 2) : (f.y < f.z ? 1 : 2);
	int mid = 3 - hi - lo;
	ivec3 b = i, c = i + 1;
	b[hi]++;
	c[lo]--;
	return (1.0 - f[hi]) * texelFetch(lut, i, 0).rgb +
			(f[hi] - f[mid]) * texelFetch(lut, b, 0).rgb +
			(f[mid] - f[lo]) * texelFetch(lut, c, 0).rgb +
			f[lo] * texelFetch(lut, i + 1, 0).rgb;
}
