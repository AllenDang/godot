#pragma once

namespace RendererRD {
// std430 packing shared with aces2_output_inc.glsl. This is display calibration
// (one row per hue), independent of scene grading and of the 32^3 voxel grid.
struct ACES2Display {
	enum class LimitingPrimaries { REC709, P3, REC2020 };
	float tone[4];
	float chroma[4];
	float gamut[4];
	int search[2];
	int padding[2];
	struct Hue {
		float reach, hue, cusp_j, cusp_m, cusp_gamma;
	} rows[362];
	void configure(float p_peak_nits, LimitingPrimaries p_primaries);
};
} // namespace RendererRD
