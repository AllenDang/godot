#pragma once
#include <array>
#include <cmath>

namespace WaterAbsorption {
constexpr int width = 128;
constexpr double max_tau = 20.0;
// Fourth-root encoding preserves the full transmission range in normal fp16.
inline std::array<float, 2> sample(int index) {
	const double tau = index * (max_tau / (width - 1));
	return { float(std::exp(-tau * 0.25)), float(index ? -std::expm1(-tau) / tau : 1.0) };
}
}
