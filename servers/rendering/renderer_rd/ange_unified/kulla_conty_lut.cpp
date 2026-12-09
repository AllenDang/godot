/**************************************************************************/
/*  kulla_conty_lut.cpp                                                   */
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

#include "kulla_conty_lut.h"

#include "core/math/math_funcs.h"
#include "servers/rendering/rendering_device.h"

namespace RendererSceneRenderImplementation {

namespace {

static float hammersley_radical_inverse(uint32_t p_bits) {
	p_bits = (p_bits << 16u) | (p_bits >> 16u);
	p_bits = ((p_bits & 0x55555555u) << 1u) | ((p_bits & 0xAAAAAAAAu) >> 1u);
	p_bits = ((p_bits & 0x33333333u) << 2u) | ((p_bits & 0xCCCCCCCCu) >> 2u);
	p_bits = ((p_bits & 0x0F0F0F0Fu) << 4u) | ((p_bits & 0xF0F0F0F0u) >> 4u);
	p_bits = ((p_bits & 0x00FF00FFu) << 8u) | ((p_bits & 0xFF00FF00u) >> 8u);
	return float(p_bits) * 2.3283064365386963e-10f;
}

static float integrate_directional_albedo(float p_ndotv, float p_roughness) {
	const float alpha = MAX(p_roughness * p_roughness, 0.001f);
	const float a2 = alpha * alpha;
	const float vx = Math::sqrt(MAX(0.0f, 1.0f - p_ndotv * p_ndotv));
	const float vz = p_ndotv;

	constexpr uint32_t SAMPLE_COUNT = 64;
	float sum = 0.0f;

	for (uint32_t i = 0; i < SAMPLE_COUNT; i++) {
		const float xi1 = (float(i) + 0.5f) / float(SAMPLE_COUNT);
		const float xi2 = hammersley_radical_inverse(i);

		const float phi = 2.0f * float(Math::PI) * xi1;
		const float cos_theta = Math::sqrt((1.0f - xi2) / (1.0f + (a2 - 1.0f) * xi2));
		const float sin_theta = Math::sqrt(MAX(0.0f, 1.0f - cos_theta * cos_theta));

		const float hx = sin_theta * Math::cos(phi);
		const float hz = cos_theta;

		const float vdoth = MAX(vx * hx + vz * hz, 0.0f);
		const float lz = 2.0f * vdoth * hz - vz;
		if (lz > 0.0f && hz > 1e-5f) {
			const float gv = lz * Math::sqrt(a2 + (1.0f - a2) * vz * vz);
			const float gl = vz * Math::sqrt(a2 + (1.0f - a2) * lz * lz);
			const float g_vis = (2.0f * vz * lz) / MAX(gv + gl, 1e-6f);
			const float weight = (g_vis * vdoth) / MAX(hz * vz, 1e-6f);
			sum += CLAMP(weight, 0.0f, 4.0f);
		}
	}

	return CLAMP(sum / float(SAMPLE_COUNT), 0.0f, 1.0f);
}

} // namespace

void KullaContyLut::initialize() {
	if (texture.is_valid()) {
		return;
	}

	float e_table[LUT_SIZE][LUT_SIZE];
	float e_avg[LUT_SIZE];

	for (uint32_t y = 0; y < LUT_SIZE; y++) {
		const float roughness = (float(y) + 0.5f) / float(LUT_SIZE);
		float avg = 0.0f;
		for (uint32_t x = 0; x < LUT_SIZE; x++) {
			const float mu = (float(x) + 0.5f) / float(LUT_SIZE);
			const float e = integrate_directional_albedo(mu, roughness);
			e_table[y][x] = e;
			// E_avg = 2 * integral_0^1 E(mu) * mu d(mu)
			avg += 2.0f * e * mu * (1.0f / float(LUT_SIZE));
		}
		e_avg[y] = CLAMP(avg, 0.01f, 1.0f);
	}

	Vector<uint8_t> raw_bytes;
	raw_bytes.resize(LUT_SIZE * LUT_SIZE * sizeof(uint16_t) * 2);
	uint16_t *dst = reinterpret_cast<uint16_t *>(raw_bytes.ptrw());

	for (uint32_t y = 0; y < LUT_SIZE; y++) {
		const uint16_t packed_avg = Math::make_half_float(e_avg[y]);
		for (uint32_t x = 0; x < LUT_SIZE; x++) {
			const uint32_t idx = (y * LUT_SIZE + x) * 2;
			dst[idx + 0] = Math::make_half_float(e_table[y][x]);
			dst[idx + 1] = packed_avg;
		}
	}

	RD::TextureFormat tf;
	tf.format = RD::DATA_FORMAT_R16G16_SFLOAT;
	tf.width = LUT_SIZE;
	tf.height = LUT_SIZE;
	tf.texture_type = RD::TEXTURE_TYPE_2D;
	tf.mipmaps = 1;
	tf.usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT;

	Vector<Vector<uint8_t>> init_data;
	init_data.push_back(raw_bytes);
	texture = RD::get_singleton()->texture_create(tf, RD::TextureView(), init_data);
}

void KullaContyLut::free() {
	if (texture.is_valid()) {
		RD::get_singleton()->free_rid(texture);
		texture = RID();
	}
}

} // namespace RendererSceneRenderImplementation
