// RenderingDeviceCommons::ColorSpace, D65 primaries. Linear 1 is paper white.
const uint DISPLAY_P3_SRGB = 2u, DISPLAY_P3_LINEAR = 3u, DISPLAY_REC2020_PQ = 4u;
const mat3 REC709_TO_P3 = mat3(0.822462, 0.033194, 0.017083,
		0.177538, 0.966806, 0.072397, 0.0, 0.0, 0.910520);
const mat3 REC709_TO_REC2020 = mat3(0.627404, 0.069097, 0.016391,
		0.329283, 0.919540, 0.088013, 0.043313, 0.011363, 0.895596);
// CIE 1931 + Bradford D65 <-> D60 chromatic adaptation for ACEScg (AP1) working space.
const mat3 REC709_TO_AP1 = mat3(
		0.613097, 0.070194, 0.020616,
		0.339523, 0.916354, 0.109570,
		0.047379, 0.013452, 0.869815);
const mat3 AP1_TO_REC709 = mat3(
		1.705051, -0.130256, -0.024003,
		-0.621792, 1.140805, -0.128969,
		-0.083259, -0.010548, 1.152972);
const mat3 AP1_TO_P3_D65 = mat3(
		1.379214, -0.069335, -0.002159,
		-0.308864, 1.082297, -0.045459,
		-0.070350, -0.012962, 1.047618);
const mat3 AP1_TO_REC2020_D65 = mat3(
		1.025825, -0.002234, -0.005013,
		-0.020053, 1.004587, -0.025290,
		-0.005772, -0.002352, 1.030303);
const vec3 AP1_LUMA = vec3(0.2722287, 0.6740818, 0.0536895);

vec3 display_primaries(vec3 linear709, uint space) {
	if (space == DISPLAY_P3_SRGB || space == DISPLAY_P3_LINEAR) {
		return REC709_TO_P3 * linear709;
	}
	if (space == DISPLAY_REC2020_PQ) {
		return REC709_TO_REC2020 * linear709;
	}
	return linear709;
}
vec3 display_primaries_from_ap1(vec3 linear_ap1, uint space) {
	if (space == DISPLAY_P3_SRGB || space == DISPLAY_P3_LINEAR) {
		return AP1_TO_P3_D65 * linear_ap1;
	}
	if (space == DISPLAY_REC2020_PQ) {
		return AP1_TO_REC2020_D65 * linear_ap1;
	}
	return AP1_TO_REC709 * linear_ap1;
}
vec3 display_to_rec709(vec3 linear_target, uint space) {
	if (space == DISPLAY_P3_SRGB || space == DISPLAY_P3_LINEAR) {
		return inverse(REC709_TO_P3) * linear_target;
	}
	if (space == DISPLAY_REC2020_PQ) {
		return inverse(REC709_TO_REC2020) * linear_target;
	}
	return linear_target;
}
