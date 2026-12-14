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
	// Explicit 6-simplex tetrahedral lookup avoids dynamic vector indexing (OpAccessChain on
	// Function storage), which Adreno 830 QGLC miscompiles for the f.y > f.x > f.z simplex.
	vec4 c0 = texelFetch(lut, i, 0);
	vec4 c3 = texelFetch(lut, i + ivec3(1), 0);
	ivec3 o1;
	ivec3 o2;
	float w0;
	float w1;
	float w2;
	float w3;
	if (f.x >= f.y) {
		if (f.y >= f.z) {
			o1 = ivec3(1, 0, 0);
			o2 = ivec3(1, 1, 0);
			w0 = 1.0 - f.x;
			w1 = f.x - f.y;
			w2 = f.y - f.z;
			w3 = f.z;
		} else if (f.x >= f.z) {
			o1 = ivec3(1, 0, 0);
			o2 = ivec3(1, 0, 1);
			w0 = 1.0 - f.x;
			w1 = f.x - f.z;
			w2 = f.z - f.y;
			w3 = f.y;
		} else {
			o1 = ivec3(0, 0, 1);
			o2 = ivec3(1, 0, 1);
			w0 = 1.0 - f.z;
			w1 = f.z - f.x;
			w2 = f.x - f.y;
			w3 = f.y;
		}
	} else {
		if (f.z >= f.y) {
			o1 = ivec3(0, 0, 1);
			o2 = ivec3(0, 1, 1);
			w0 = 1.0 - f.z;
			w1 = f.z - f.y;
			w2 = f.y - f.x;
			w3 = f.x;
		} else if (f.z >= f.x) {
			o1 = ivec3(0, 1, 0);
			o2 = ivec3(0, 1, 1);
			w0 = 1.0 - f.y;
			w1 = f.y - f.z;
			w2 = f.z - f.x;
			w3 = f.x;
		} else {
			o1 = ivec3(0, 1, 0);
			o2 = ivec3(1, 1, 0);
			w0 = 1.0 - f.y;
			w1 = f.y - f.x;
			w2 = f.x - f.z;
			w3 = f.z;
		}
	}
	return w0 * c0 + w1 * texelFetch(lut, i + o1, 0) + w2 * texelFetch(lut, i + o2, 0) + w3 * c3;
}
