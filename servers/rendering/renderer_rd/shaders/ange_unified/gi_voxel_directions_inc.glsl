// Eight world-anchored rotations decorrelate neighbouring probes at small
// emitters. Both gather and environment radiance use the exact same directions.
struct SkyRay {
	vec4 direction;
	vec4 radiance;
};

vec3 voxel_direction(int i, int pattern) {
	float y = (float(i) + 0.5) / float(ANGE_WORLD_PROBE_RAYS / 2);
	float phi = float(i) * 2.39996323 + float(pattern) * 0.785398163;
	float radial = sqrt(1.0 - y * y);
	return vec3(cos(phi) * radial, y, sin(phi) * radial);
}
