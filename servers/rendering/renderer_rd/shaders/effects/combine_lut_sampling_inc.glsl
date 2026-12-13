// Scene-linear Rec.709 -> log-shaped, texel-centred lattice.
vec4 sample_combined_lut(sampler3D lut, vec3 scene, bool tetrahedral) {
	vec3 u = clamp(log2(1.0 + max(scene, vec3(0.0)) * 4096.0) / log2(4194305.0), 0.0, 1.0);
	int n = textureSize(lut, 0).x;
	float max_idx = float(n - 1);
	if (!tetrahedral) {
		return textureLod(lut, (max_idx * u + 0.5) / float(n), 0.0);
	}
	vec3 cell = u * max_idx;
	ivec3 i = min(ivec3(cell), ivec3(n - 2));
	vec3 f = cell - vec3(i);
	int hi = f.x >= f.y ? (f.x >= f.z ? 0 : 2) : (f.y >= f.z ? 1 : 2);
	int lo = f.x < f.y ? (f.x < f.z ? 0 : 2) : (f.y < f.z ? 1 : 2);
	int mid = 3 - hi - lo;
	ivec3 b = i, c = i + 1;
	b[hi]++;
	c[lo]--;
	return (1.0 - f[hi]) * texelFetch(lut, i, 0) +
			(f[hi] - f[mid]) * texelFetch(lut, b, 0) +
			(f[mid] - f[lo]) * texelFetch(lut, c, 0) +
			f[lo] * texelFetch(lut, i + 1, 0);
}
