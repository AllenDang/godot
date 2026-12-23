/**************************************************************************/
/*  water_textures_lut.cpp                                                */
/**************************************************************************/
/*                         This file is part of:                          */
/*                             GODOT ENGINE                               */
/*                        https://godotengine.org                         */
/**************************************************************************/
/* Copyright (c) 2014-present Godot Engine contributors (see AUTHORS.md). */
/* Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.                  */
/*                                                                        */
/* Permission is hereby granted, free of charge, to any person obtaining  */
/* a copy of this software and associated documentation files (the        */
/* "Software"), to deal in the Software without restriction, including    */
/* without limitation the rights to use, copy, modify, merge, publish,    */
/* distribute, sublicense, and/or sell copies of the Software, and to     */
/* permit persons to whom the Software is furnished to do so, subject to  */
/* the following conditions:                                              */
/*                                                                        */
/* The above copyright notice and this permission notice shall be         */
/* included in all copies or substantial portions of the Software.        */
/*                                                                        */
/* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,        */
/* EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF     */
/* MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. */
/* IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY   */
/* CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,   */
/* TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE      */
/* SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.                 */
/**************************************************************************/

#include "water_textures_lut.h"

#include "core/io/image.h"
#include "core/math/math_funcs.h"
#include "servers/rendering/rendering_device.h"

#include <algorithm>
#include <cmath>
#include <vector>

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

void bake_detail(uint8_t *dst) {
	// Share a periodic lattice across octaves. Only the lattice is hashed,
	// not the four corners of every warped sample at every output texel.
	std::vector<float> lattice(256 * 256);
	for (int i = 0; i < 256 * 256; ++i) {
		lattice[i] = random_unit(i & 255, i >> 8, 71);
	}
	auto noise = [&](float u, float v, int nx, int ny) {
		const float x = u * nx, y = v * ny;
		const int i = int(std::floor(x)), j = int(std::floor(y));
		const float a = ramp(0, 1, x - i), b = ramp(0, 1, y - j);
		const int left = i & (nx - 1), right = (i + 1) & (nx - 1);
		auto row = [&](int k) {
			const float *p = lattice.data() + (k & (ny - 1)) * 256;
			return (1 - a) * p[left] + a * p[right];
		};
		return (1 - b) * row(j) + b * row(j + 1);
	};
	for (int y = 0; y < 512; ++y) {
		for (int x = 0; x < 512; ++x) {
			const float u = (x + .5f) / 512, v = (y + .5f) / 512;
			const float a = noise(u, v, 4, 4);
			const float b = noise(v + .31f, u, 8, 8);
			const float c = noise(u + .08f * b, v + .06f * a, 16, 16);
			const float s = u + .085f * b + .033f * c;
			const float t = v + .11f * a + .023f * noise(v, u, 32, 32);
			const float clusters = noise(s, t, 32, 32);
			const float strands = noise(t, s, 64, 64);
			const float pores = noise(s, t, 128, 128);
			const float mist = noise(t, s, 256, 256);
			const float density = .44f * clusters + .28f * strands + .18f * pores + .10f * mist;
			const float holes = ramp(.56f, .84f, .7f * pores + .3f * mist);
			const float filament = u + .013f * noise(u, v, 16, 4);
			const float flow = .41f * noise(filament, v, 64, 4) + .34f * noise(filament, v, 128, 8) +
					.25f * noise(filament, v, 256, 16);
			*dst++ = unorm(ramp(.24f, .75f, density) * (1.f - .94f * holes));
			*dst++ = unorm(ramp(.23f, .79f, .50f * c + .29f * strands + .21f * mist));
			*dst++ = unorm(ramp(.25f, .75f, flow));
			*dst++ = unorm(ramp(.19f, .81f, .57f * a + .30f * b + .13f * c));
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
	// Traverse the back, crest, tip, underside, recessed face and finally
	// the toe. The two sides of the pitching lip must stay distinct in X/Y.
	static constexpr float barrel[][2] = {
		{ -.12f, -.04f }, { 0, 0 }, { .16f, .14f }, { .31f, .57f },
		{ .43f, .91f }, { .55f, 1.f }, { .66f, .88f }, { .715f, .61f },
		{ .71f, .45f }, { .66f, .61f }, { .58f, .73f }, { .50f, .62f },
		{ .47f, .37f }, { .51f, .13f }, { .64f, -.025f }, { .82f, -.04f },
		{ 1, 0 }, { 1.18f, .04f }
	};
	const float section = u * 14;
	const int i = std::clamp(int(section), 0, 13);
	const float f = section - i;
	auto curve = [&](int component) {
		const float a = barrel[i][component], b = barrel[i + 1][component];
		const float c = barrel[i + 2][component], d = barrel[i + 3][component];
		return b + .5f * f * (c - a + f * (2 * a - 5 * b + 4 * c - d + f * (3 * (b - c) + d - a)));
	};
	const float rise = ramp(0, .28f, t);
	const float roll = ramp(.28f, .53f, t);
	const float plunge = ramp(.53f, .64f, t);
	const float impact = ramp(.60f, .74f, t);
	const float sheet = ramp(.74f, .84f, t);
	const float retreat = 1 - ramp(.86f, 1, t);
	const float lip = ramp(.31f, .48f, u) * (1 - ramp(.50f, .68f, u));
	const float q = u - .41f;
	const float swell = std::exp(-q * q * (q < 0 ? 20 : 62) * (.58f + .42f * rise));
	const float barrel_y = curve(1) - plunge * .51f * lip;
	const float height = rise * (swell + roll * (barrel_y - swell));
	const float front = u - (.62f + .34f * sheet);
	const float bore = std::exp(-front * front * (25 + 470 * sheet));
	const float surge = (.48f - .445f * sheet) * bore;
	const float white = ramp(.45f, .64f, t) * ramp(.18f, .45f, u) * (1 - ramp(.78f, .97f, u));
	const float air = (.25f + .75f * roll) * rise * lip + white * (1 - sheet) + bore * impact;
	return { roll * (1 - impact) * (curve(0) - u + plunge * .071f * lip),
		(height * (1 - impact) + surge * impact) * retreat, std::min(1.f, air) * retreat };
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
	if (detail_atlas.is_valid()) {
		return;
	}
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
		if (texture.is_valid()) {
			RD::get_singleton()->free_rid(texture);
		}
	}
	detail_atlas = RID();
	rain_flipbook = RID();
	breaker_lut = RID();
}

} // namespace RendererSceneRenderImplementation
