#include "water_textures_lut.h"

#include "core/io/image.h"
#include "core/math/math_funcs.h"
#include "servers/rendering/rendering_device.h"

#include <algorithm>
#include <cmath>

namespace RendererSceneRenderImplementation {
namespace {

float random_unit(uint32_t x, uint32_t y, uint32_t seed) {
	uint32_t h = x * 0x9e3779b9u + y * 0x85ebca6bu + seed;
	h = (h ^ (h >> 16)) * 0x7feb352du;
	h = (h ^ (h >> 15)) * 0x846ca68bu;
	return float((h ^ (h >> 16)) >> 8) * (1.0f / 16777216.0f);
}

float ramp(float a, float b, float v) {
	const float t = std::clamp((v - a) / (b - a), 0.f, 1.f);
	return t * t * (3.f - 2.f * t);
}

uint8_t unorm(float v) {
	return uint8_t(std::clamp(v, 0.f, 1.f) * 255.f + 0.5f);
}

// Periods are powers of two. Wrap the lattice keys, never the displacements.
float noise(float u, float v, int nx, int ny) {
	const int x = int(std::floor(u * nx)), y = int(std::floor(v * ny));
	const float a = ramp(0, 1, u * nx - x), b = ramp(0, 1, v * ny - y);
	auto row = [&](int j) {
		return (1 - a) * random_unit(x & (nx - 1), j & (ny - 1), nx) +
				a * random_unit((x + 1) & (nx - 1), j & (ny - 1), nx);
	};
	return (1 - b) * row(y) + b * row(y + 1);
}

float foam(float u, float v, int n) {
	float d1 = 9, d2 = 9;
	const int x = int(std::floor(u * n)), y = int(std::floor(v * n));
	for (int j = y - 1; j <= y + 1; ++j) {
		for (int i = x - 1; i <= x + 1; ++i) {
			const int a = i & (n - 1), b = j & (n - 1);
			const float dx = i + 0.15f + 0.7f * random_unit(a, b, 17) - u * n;
			const float dy = j + 0.15f + 0.7f * random_unit(a, b, 23) - v * n;
			const float d = dx * dx + dy * dy;
			d2 = std::min(d2, std::max(d1, d));
			d1 = std::min(d1, d);
		}
	}
	return 1 - ramp(0.02f, 0.20f, std::sqrt(d2) - std::sqrt(d1));
}

void bake_detail(uint8_t *dst) {
	for (int y = 0; y < 512; ++y) {
		for (int x = 0; x < 512; ++x) {
			const float u = (x + .5f) / 512, v = (y + .5f) / 512;
			const float warp = noise(u, v, 16, 16) - .5f;
			const float cloud = noise(u + .09f * warp, v, 8, 8) * .55f +
					noise(u, v, 32, 32) * .3f + noise(u, v, 64, 64) * .15f;
			const float strand = u + .015f * noise(u, v, 16, 4);
			const float flow = .6f * noise(strand, v, 128, 4) + .4f * noise(strand, v, 256, 16);
			*dst++ = unorm(foam(u, v, 32) + foam(u, v, 64) * cloud);
			*dst++ = unorm(ramp(.16f, .84f, cloud));
			*dst++ = unorm(ramp(.26f, .76f, flow));
			*dst++ = unorm(ramp(.15f, .85f, noise(u + .035f * warp, v, 256, 64)));
		}
	}
}

void bake_rain(uint8_t *dst) {
	for (int frame = 0; frame < 16; ++frame) {
		for (int y = 0; y < 64; ++y) {
			for (int x = 0; x < 64; ++x) {
				float sx = 0, sy = 0;
				for (int i = 0; i < 8; ++i) {
					// Duplicate periodic endpoints for bilinear filtering within a cell.
					float dx = x / 63.f - random_unit(i, 0, 41);
					float dy = y / 63.f - random_unit(i, 1, 41);
					dx -= std::round(dx);
					dy -= std::round(dy);
					const float age = ((frame + 5 * i) & 15) / 16.f;
					const float r = std::sqrt(dx * dx + dy * dy);
					const float d = r - .32f * age;
					const float envelope = ramp(0, .1f, age) * (1 - age) * std::exp(-360.f * d * d);
					const float slope = envelope * std::cos(118.f * d) / std::max(.016f, r);
					sx += slope * dx;
					sy += slope * dy;
				}
				uint8_t *p = dst + 2 * ((64 * (frame / 4) + y) * 256 + 64 * (frame % 4) + x);
				p[0] = unorm(.5f + .5f * sx);
				p[1] = unorm(.5f + .5f * sy);
			}
		}
	}
}

struct Profile {
	float dx, dy, air;
};

Profile breaker(float u, float t) {
	const float rise = ramp(0, .36f, t);
	const float roll = ramp(.24f, .54f, t);
	const float impact = ramp(.54f, .72f, t);
	const float swash = ramp(.65f, .85f, t);
	const float drain = 1 - ramp(.83f, 1, t);
	const float q = u - .40f;
	const float crest = std::exp(-(24 + 38 * rise) * q * q) * rise * (1 - impact);
	// The upper lip advances over a recessed toe. The parametric front doubles
	// back (dX/du < 0), then plunges and spreads into a shallow returning sheet.
	const float lip = roll * crest * ramp(-.12f, .025f, q) * (1 - ramp(.035f, .15f, q));
	const float toe = std::exp(-190 * (q - .16f) * (q - .16f)) * roll * (1 - impact);
	const float front = .56f + .27f * swash - .18f * (1 - drain);
	const float sheet = impact * drain * std::exp(-58 * (u - front) * (u - front));
	return { .08f * crest + .16f * lip - .075f * toe + (.22f * drain - .09f) * sheet,
		.19f * crest - (.04f + .12f * impact) * lip - .022f * toe + (.09f - .065f * swash) * sheet,
		std::min(1.f, .65f * lip + (1.4f - .65f * swash) * sheet) };
}

void bake_breaker(uint16_t *dst) {
	constexpr float du = 1.f / 255;
	for (int y = 0; y < 128; ++y) {
		for (int x = 0; x < 256; ++x) {
			const float u = x * du, t = y / 127.f;
			const Profile p = breaker(u, t), l = breaker(u - du, t), r = breaker(u + du, t);
			const float tx = 1 + (r.dx - l.dx) / (2 * du), ty = (r.dy - l.dy) / (2 * du);
			const float compensation = 1 / std::max(.25f, std::sqrt(tx * tx + ty * ty));
			for (float value : { p.dx, p.dy, compensation, p.air }) {
				*dst++ = Math::make_half_float(value);
			}
		}
	}
}

RID upload(const Vector<uint8_t> &bytes, RD::DataFormat format, int width, int height, int levels = 1) {
	RD::TextureFormat desc;
	desc.format = format;
	desc.width = width;
	desc.height = height;
	desc.mipmaps = levels;
	desc.usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT;
	return RD::get_singleton()->texture_create(desc, RD::TextureView(), { bytes });
}
} // namespace

void WaterTexturesLut::initialize() {
	Vector<uint8_t> bytes;
	bytes.resize(512 * 512 * 4);
	bake_detail(bytes.ptrw());
	Ref<Image> detail = Image::create_from_data(512, 512, false, Image::FORMAT_RGBA8, bytes);
	detail->generate_mipmaps();
	detail_atlas = upload(detail->get_data(), RD::DATA_FORMAT_R8G8B8A8_UNORM, 512, 512, 1 + detail->get_mipmap_count());
	bytes.resize(256 * 256 * 2);
	bake_rain(bytes.ptrw());
	rain_flipbook = upload(bytes, RD::DATA_FORMAT_R8G8_UNORM, 256, 256);
	bytes.resize(256 * 128 * 4 * sizeof(uint16_t));
	bake_breaker(reinterpret_cast<uint16_t *>(bytes.ptrw()));
	breaker_lut = upload(bytes, RD::DATA_FORMAT_R16G16B16A16_SFLOAT, 256, 128);
}

void WaterTexturesLut::free() {
	for (RID texture : { detail_atlas, rain_flipbook, breaker_lut }) {
		RD::get_singleton()->free_rid(texture);
	}
}

} // namespace RendererSceneRenderImplementation
