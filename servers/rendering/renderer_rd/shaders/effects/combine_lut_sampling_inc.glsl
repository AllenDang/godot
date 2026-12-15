// Scene-linear Rec.709 -> log-shaped, texel-centred lattice.
vec4 sample_combined_lut(sampler3D lut, vec3 scene, bool tetrahedral) {
	const float INV_LOG2_RANGE = 0.04545453981; // 1.0 / log2(4194305.0)
	vec3 u = clamp(log2(1.0 + max(scene, vec3(0.0)) * 4096.0) * INV_LOG2_RANGE, 0.0, 1.0);
	int n = textureSize(lut, 0).x;
	float max_idx = float(n - 1);
	if (!tetrahedral) {
		return textureLod(lut, (max_idx * u + 0.5) / float(n), 0.0);
	}
	vec3 cell = u * max_idx;
	ivec3 i = min(ivec3(cell), ivec3(n - 2));
	vec3 f = cell - vec3(i);
	// Branchless 6-simplex tetrahedral lookup: zero wave64 divergence and zero dynamic vector
	// indexing (avoids Function-storage OpAccessChain QGLC miscompilation on Adreno 830).
	int ox = int(f.x >= f.y && f.x >= f.z);
	int oy = int(f.y > f.x && f.y > f.z);
	int oz = 1 - ox - oy;
	ivec3 o1 = ivec3(ox, oy, oz);
	int mx = int(f.x < f.y && f.x <= f.z);
	int my = int(f.y <= f.x && f.y < f.z);
	int mz = 1 - mx - my;
	ivec3 o2 = ivec3(1 - mx, 1 - my, 1 - mz);

#ifdef EXPLICIT_FP16
	hvec3 hf = hvec3(f);
	half s_max = max(hf.x, max(hf.y, hf.z));
	half s_min = min(hf.x, min(hf.y, hf.z));
	half s_mid = hf.x + hf.y + hf.z - s_max - s_min;
	half w0 = half(1.0) - s_max;
	half w1 = s_max - s_mid;
	half w2 = s_mid - s_min;
	half w3 = s_min;
	hvec4 c0 = hvec4(texelFetch(lut, i, 0));
	hvec4 c1 = hvec4(texelFetch(lut, i + o1, 0));
	hvec4 c2 = hvec4(texelFetch(lut, i + o2, 0));
	hvec4 c3 = hvec4(texelFetch(lut, i + ivec3(1), 0));
	return vec4(w0 * c0 + w1 * c1 + w2 * c2 + w3 * c3);
#else
	float s_max = max(f.x, max(f.y, f.z));
	float s_min = min(f.x, min(f.y, f.z));
	float s_mid = f.x + f.y + f.z - s_max - s_min;
	float w0 = 1.0 - s_max;
	float w1 = s_max - s_mid;
	float w2 = s_mid - s_min;
	float w3 = s_min;
	vec4 c0 = texelFetch(lut, i, 0);
	vec4 c1 = texelFetch(lut, i + o1, 0);
	vec4 c2 = texelFetch(lut, i + o2, 0);
	vec4 c3 = texelFetch(lut, i + ivec3(1), 0);
	return w0 * c0 + w1 * c1 + w2 * c2 + w3 * c3;
#endif
}
