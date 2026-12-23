/**************************************************************************/
/*  test_image_codecs.cpp                                                 */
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

#include "tests/test_macros.h"

TEST_FORCE_LINK(test_image_codecs)

#include "core/extension/gdextension.h"
#include "core/extension/gdextension_image_codecs.h"

#include <atomic>
#include <cstdint>
#include <thread>
#include <vector>

namespace TestImageCodecs {

static void *vec_alloc(void *p_ctx, uint64_t p_size) {
	std::vector<uint8_t> *out = static_cast<std::vector<uint8_t> *>(p_ctx);
	out->resize(static_cast<size_t>(p_size));
	return out->empty() ? nullptr : out->data();
}

static bool encode_png(
		AngeImageEncodePngV1Fn p_fn,
		uint32_t p_w,
		uint32_t p_h,
		const std::vector<uint8_t> &p_rgba,
		std::vector<uint8_t> &r_png,
		int32_t &r_err) {
	AngeImageEncodePngInputV1 in{};
	in.abi_version = ANGE_IMAGE_CODEC_ABI_VERSION_V1;
	in.struct_size = sizeof(in);
	in.rgba_ptr = p_rgba.data();
	in.rgba_size = p_rgba.size();
	in.width = p_w;
	in.height = p_h;
	in.alloc_fn = &vec_alloc;
	in.alloc_ctx = &r_png;

	AngeImageEncodePngOutputV1 out{};
	out.abi_version = ANGE_IMAGE_CODEC_ABI_VERSION_V1;
	out.struct_size = sizeof(out);

	r_err = p_fn(&in, &out);
	return r_err == int32_t(OK) && out.png_size == r_png.size() && !r_png.empty();
}

static bool decode_rgba8(
		AngeImageDecodeRgba8V1Fn p_fn,
		const std::vector<uint8_t> &p_encoded,
		uint32_t p_hint,
		std::vector<uint8_t> &r_rgba,
		AngeImageDecodeRgba8OutputV1 &r_out,
		int32_t &r_err) {
	AngeImageDecodeRgba8InputV1 in{};
	in.abi_version = ANGE_IMAGE_CODEC_ABI_VERSION_V1;
	in.struct_size = sizeof(in);
	in.encoded_ptr = p_encoded.data();
	in.encoded_size = p_encoded.size();
	in.format_hint = p_hint;
	in.alloc_fn = &vec_alloc;
	in.alloc_ctx = &r_rgba;

	r_out = {};
	r_out.abi_version = ANGE_IMAGE_CODEC_ABI_VERSION_V1;
	r_out.struct_size = sizeof(r_out);

	r_err = p_fn(&in, &r_out);
	return r_err == int32_t(OK) && r_out.rgba_size == r_rgba.size();
}

TEST_CASE("[ImageCodecs] Registration, round-trip, validation, and concurrency") {
	register_image_codec_interfaces();

	AngeImageDecodeRgba8V1Fn decode_fn = reinterpret_cast<AngeImageDecodeRgba8V1Fn>(
			GDExtension::get_interface_function(ANGE_IMAGE_DECODE_RGBA8_V1_PROC));
	AngeImageEncodePngV1Fn encode_fn = reinterpret_cast<AngeImageEncodePngV1Fn>(
			GDExtension::get_interface_function(ANGE_IMAGE_ENCODE_PNG_V1_PROC));
	REQUIRE(decode_fn != nullptr);
	REQUIRE(encode_fn != nullptr);

	constexpr uint32_t kW = 16;
	constexpr uint32_t kH = 12;
	std::vector<uint8_t> pixels(kW * kH * 4);
	for (uint32_t y = 0; y < kH; ++y) {
		for (uint32_t x = 0; x < kW; ++x) {
			const size_t i = (y * kW + x) * 4;
			pixels[i + 0] = static_cast<uint8_t>(x * 16);
			pixels[i + 1] = static_cast<uint8_t>(y * 20);
			pixels[i + 2] = static_cast<uint8_t>((x + y) * 8);
			pixels[i + 3] = static_cast<uint8_t>(255 - x * 8);
		}
	}

	std::vector<uint8_t> png;
	int32_t err = 0;
	REQUIRE(encode_png(encode_fn, kW, kH, pixels, png, err));

	std::vector<uint8_t> decoded;
	AngeImageDecodeRgba8OutputV1 out{};
	REQUIRE(decode_rgba8(decode_fn, png, ANGE_IMAGE_FORMAT_AUTO, decoded, out, err));
	CHECK(out.width == kW);
	CHECK(out.height == kH);
	CHECK(out.detected_format == ANGE_IMAGE_FORMAT_PNG);
	CHECK(decoded == pixels);

	// Validation: ABI version mismatch.
	AngeImageDecodeRgba8InputV1 bad_in{};
	bad_in.abi_version = 99u;
	bad_in.struct_size = sizeof(bad_in);
	AngeImageDecodeRgba8OutputV1 bad_out{};
	bad_out.abi_version = ANGE_IMAGE_CODEC_ABI_VERSION_V1;
	bad_out.struct_size = sizeof(bad_out);
	CHECK(decode_fn(&bad_in, &bad_out) == int32_t(ERR_INVALID_PARAMETER));

	// Validation: corrupt bytes.
	const std::vector<uint8_t> garbage = { 0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x01 };
	std::vector<uint8_t> unused;
	CHECK(!decode_rgba8(decode_fn, garbage, ANGE_IMAGE_FORMAT_PNG, unused, out, err));
	CHECK(err == int32_t(ERR_PARSE_ERROR));

	// 8-thread concurrent encode/decode stress test.
	std::atomic<int> failures{ 0 };
	std::vector<std::thread> workers;
	for (int t = 0; t < 8; ++t) {
		workers.emplace_back([&]() {
			for (int i = 0; i < 8; ++i) {
				std::vector<uint8_t> local_png;
				std::vector<uint8_t> local_rgba;
				AngeImageDecodeRgba8OutputV1 local_out{};
				int32_t local_err = 0;
				if (!encode_png(encode_fn, kW, kH, pixels, local_png, local_err)) {
					failures.fetch_add(1);
					return;
				}
				if (!decode_rgba8(decode_fn, local_png, ANGE_IMAGE_FORMAT_AUTO, local_rgba, local_out, local_err) ||
						local_rgba != pixels) {
					failures.fetch_add(1);
					return;
				}
			}
		});
	}
	for (std::thread &th : workers) {
		th.join();
	}
	CHECK(failures.load() == 0);
}

} // namespace TestImageCodecs
