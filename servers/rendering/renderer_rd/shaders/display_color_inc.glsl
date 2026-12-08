// RenderingDeviceCommons::ColorSpace, D65 primaries. Linear 1 is paper white.
const uint DISPLAY_P3_SRGB = 2u, DISPLAY_P3_LINEAR = 3u, DISPLAY_REC2020_PQ = 4u;
const mat3 REC709_TO_P3 = mat3(0.822462, 0.033194, 0.017083,
		0.177538, 0.966806, 0.072397, 0.0, 0.0, 0.910520);
const mat3 REC709_TO_REC2020 = mat3(0.627404, 0.069097, 0.016391,
		0.329283, 0.919540, 0.088013, 0.043313, 0.011363, 0.895596);
vec3 display_primaries(vec3 linear709, uint space) {
	if (space == DISPLAY_P3_SRGB || space == DISPLAY_P3_LINEAR) return REC709_TO_P3 * linear709;
	if (space == DISPLAY_REC2020_PQ) return REC709_TO_REC2020 * linear709;
	return linear709;
}
vec3 display_to_rec709(vec3 linear_target, uint space) {
	if (space == DISPLAY_P3_SRGB || space == DISPLAY_P3_LINEAR) return inverse(REC709_TO_P3) * linear_target;
	if (space == DISPLAY_REC2020_PQ) return inverse(REC709_TO_REC2020) * linear_target;
	return linear_target;
}
