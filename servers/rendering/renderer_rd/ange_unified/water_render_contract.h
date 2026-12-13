#pragma once

#include <cstdint>

// Set 1 and std140 contract shared by the renderer and the offline water tests.
namespace WaterRenderContract {
constexpr int reflection = 47;
constexpr int caustics = 48;
constexpr int height_grid = 49;
constexpr int shafts = 50;
constexpr int bounds_offset = 928;
constexpr int caustic_offset = 944;
constexpr int reflection_offset = 960;
constexpr int flags_offset = 976;
constexpr int ubo_bytes = 992;

constexpr bool reflect(bool pyramid, int tier, uint32_t water_count) {
	return pyramid && tier >= 1 && water_count > 0;
}

constexpr bool use_history(bool camera_valid, uint64_t previous, uint64_t current) {
	return camera_valid && previous != 0 && previous + 1 == current;
}

constexpr int caustic_extent(int tier, int budget_level) {
	return tier < 1 || budget_level >= 2 ? 0 : (tier == 3 ? 512 : 256);
}
} // namespace WaterRenderContract
