/**************************************************************************/
/*  webp_common.cpp                                                       */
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

#include "webp_common.h"

#include "core/config/project_settings.h"

#include <webp/decode.h>
#include <webp/encode.h>

#include <mutex>

namespace WebPCommon {
namespace {
// libwebp initializes its DSP function-pointer and lookup tables lazily, on
// first decode. Godot builds the library without WEBP_USE_THREAD, so that
// lazy init takes the unguarded branch of WEBP_DSP_INIT and races when two
// threads decode concurrently. Decoding these two 2x2 images once, under
// std::call_once, populates every table the decoder touches: VP8 (lossy),
// VP8L (lossless), the YUV->RGB samplers and upsamplers, alpha processing,
// and -- via the scaled path -- the rescaler. After that, the tables are only
// ever read, so concurrent decodes need no lock at all.
//
// Both buffers were produced by `cwebp` from one 2x2 RGBA PNG with a partly
// transparent pixel, so has_alpha is set and the alpha plane is exercised.

// 2x2 lossy VP8 with a separate alpha chunk, 110 bytes.
const uint8_t WARMUP_LOSSY[] = {
	0x52,
	0x49,
	0x46,
	0x46,
	0x66,
	0x00,
	0x00,
	0x00,
	0x57,
	0x45,
	0x42,
	0x50,
	0x56,
	0x50,
	0x38,
	0x58,
	0x0a,
	0x00,
	0x00,
	0x00,
	0x10,
	0x00,
	0x00,
	0x00,
	0x01,
	0x00,
	0x00,
	0x01,
	0x00,
	0x00,
	0x41,
	0x4c,
	0x50,
	0x48,
	0x05,
	0x00,
	0x00,
	0x00,
	0x00,
	0xff,
	0x80,
	0xff,
	0x00,
	0x00,
	0x56,
	0x50,
	0x38,
	0x20,
	0x3a,
	0x00,
	0x00,
	0x00,
	0xf0,
	0x01,
	0x00,
	0x9d,
	0x01,
	0x2a,
	0x02,
	0x00,
	0x02,
	0x00,
	0x00,
	0xc0,
	0x12,
	0x25,
	0x00,
	0x4e,
	0x97,
	0x40,
	0x00,
	0x61,
	0x1e,
	0x39,
	0xcc,
	0x00,
	0x00,
	0xfe,
	0xfb,
	0xa1,
	0xf1,
	0xf9,
	0xa7,
	0xa0,
	0x2f,
	0xeb,
	0x7f,
	0x17,
	0xb7,
	0xcd,
	0xc0,
	0xcd,
	0xc5,
	0xa7,
	0xff,
	0xaa,
	0xf8,
	0x82,
	0xb9,
	0x93,
	0xdf,
	0xff,
	0x8d,
	0xe3,
	0xc0,
	0xaf,
	0x25,
	0xd7,
	0x24,
	0x00,
};

// 2x2 lossless VP8L, 56 bytes.
const uint8_t WARMUP_LOSSLESS[] = {
	0x52,
	0x49,
	0x46,
	0x46,
	0x30,
	0x00,
	0x00,
	0x00,
	0x57,
	0x45,
	0x42,
	0x50,
	0x56,
	0x50,
	0x38,
	0x4c,
	0x23,
	0x00,
	0x00,
	0x00,
	0x2f,
	0x01,
	0x40,
	0x00,
	0x10,
	0x1f,
	0x30,
	0xff,
	0x02,
	0x82,
	0x22,
	0xff,
	0x47,
	0xdb,
	0x7f,
	0x81,
	0x00,
	0xc1,
	0xb9,
	0x73,
	0xc1,
	0x8d,
	0x2a,
	0x41,
	0x4d,
	0xdb,
	0x06,
	0x2c,
	0x7e,
	0x93,
	0x8e,
	0x88,
	0xfe,
	0xc7,
	0x01,
	0x00,
};

std::once_flag webp_dsp_once;

// Decodes one warm-up image, optionally through the rescaler, discarding the
// pixels. Failure here would mean a broken build rather than bad input, so
// there is nothing useful to report: a real decode would fail the same way.
void decode_warmup(const uint8_t *p_buffer, int p_buffer_len, bool p_scaled) {
	WebPDecoderConfig config;
	if (!WebPInitDecoderConfig(&config)) {
		return;
	}
	config.output.colorspace = MODE_RGBA;
	if (p_scaled) {
		config.options.use_scaling = 1;
		config.options.scaled_width = 1;
		config.options.scaled_height = 1;
	}
	if (WebPDecode(p_buffer, p_buffer_len, &config) == VP8_STATUS_OK) {
		WebPFreeDecBuffer(&config.output);
	}
}

void init_dsp_tables() {
	// Unscaled passes populate the samplers/upsamplers and alpha processing;
	// the scaled pass additionally populates the rescaler tables.
	decode_warmup(WARMUP_LOSSY, sizeof(WARMUP_LOSSY), false);
	decode_warmup(WARMUP_LOSSY, sizeof(WARMUP_LOSSY), true);
	decode_warmup(WARMUP_LOSSLESS, sizeof(WARMUP_LOSSLESS), false);
	decode_warmup(WARMUP_LOSSLESS, sizeof(WARMUP_LOSSLESS), true);
}

// Scales (p_width, p_height) down to fit inside the given limits, preserving
// aspect ratio. Returns false when the source already fits and no scaling is
// needed. Each output axis is at least 1.
bool fit_scaled_size(int p_width, int p_height, int p_max_width, int p_max_height, int *r_width, int *r_height) {
	const bool limit_w = p_max_width > 0 && p_width > p_max_width;
	const bool limit_h = p_max_height > 0 && p_height > p_max_height;
	if (!limit_w && !limit_h) {
		return false;
	}
	// Pick the tighter of the two ratios so both limits are respected, using
	// 64-bit math so a large source cannot overflow the product.
	const int64_t width = p_width;
	const int64_t height = p_height;
	int64_t scaled_w = width;
	int64_t scaled_h = height;
	if (limit_w) {
		scaled_w = p_max_width;
		scaled_h = MAX((int64_t)1, (height * p_max_width + width / 2) / width);
	}
	if (limit_h && scaled_h > p_max_height) {
		scaled_h = p_max_height;
		scaled_w = MAX((int64_t)1, (width * p_max_height + height / 2) / height);
	}
	*r_width = (int)MIN(scaled_w, width);
	*r_height = (int)MIN(scaled_h, height);
	return true;
}
} // namespace

void ensure_dsp_initialized() {
	std::call_once(webp_dsp_once, init_dsp_tables);
}

Vector<uint8_t> _webp_lossy_pack(const Ref<Image> &p_image, float p_quality) {
	ERR_FAIL_COND_V(p_image.is_null() || p_image->is_empty(), Vector<uint8_t>());

	return _webp_packer(p_image, CLAMP(p_quality * 100.0f, 0.0f, 100.0f), false);
}

Vector<uint8_t> _webp_lossless_pack(const Ref<Image> &p_image) {
	ERR_FAIL_COND_V(p_image.is_null() || p_image->is_empty(), Vector<uint8_t>());

	float compression_factor = GLOBAL_GET("rendering/textures/webp_compression/lossless_compression_factor");
	compression_factor = CLAMP(compression_factor, 0.0f, 100.0f);

	return _webp_packer(p_image, compression_factor, true);
}

Vector<uint8_t> _webp_packer(const Ref<Image> &p_image, float p_quality, bool p_lossless) {
	int compression_method = GLOBAL_GET("rendering/textures/webp_compression/compression_method");
	compression_method = CLAMP(compression_method, 0, 6);

	Ref<Image> img = p_image->duplicate();
	if (img->is_compressed()) {
		Error error = img->decompress();
		ERR_FAIL_COND_V_MSG(error != OK, Vector<uint8_t>(), "Couldn't decompress image.");
	}
	if (img->detect_alpha() != Image::ALPHA_NONE) {
		img->convert(Image::FORMAT_RGBA8);
	} else {
		img->convert(Image::FORMAT_RGB8);
	}

	Size2 s(img->get_width(), img->get_height());
	Vector<uint8_t> data = img->get_data();
	const uint8_t *r = data.ptr();

	// we need to use the more complex API in order to access specific flags...

	WebPConfig config;
	WebPPicture pic;
	if (!WebPConfigInit(&config) || !WebPPictureInit(&pic)) {
		ERR_FAIL_V(Vector<uint8_t>());
	}

	WebPMemoryWriter wrt;
	if (p_lossless) {
		config.lossless = 1;
		config.exact = 1;
	}
	config.method = compression_method;
	config.quality = p_quality;
	config.use_sharp_yuv = 1;
	pic.use_argb = 1;
	pic.width = s.width;
	pic.height = s.height;
	pic.writer = WebPMemoryWrite;
	pic.custom_ptr = &wrt;
	WebPMemoryWriterInit(&wrt);

	bool success_import = false;
	if (img->get_format() == Image::FORMAT_RGB8) {
		success_import = WebPPictureImportRGB(&pic, r, 3 * s.width);
	} else {
		success_import = WebPPictureImportRGBA(&pic, r, 4 * s.width);
	}
	bool success_encode = false;
	if (success_import) {
		success_encode = WebPEncode(&config, &pic);
	}
	WebPPictureFree(&pic);

	if (!success_encode) {
		WebPMemoryWriterClear(&wrt);
		ERR_FAIL_V_MSG(Vector<uint8_t>(), "WebP packing failed.");
	}

	// copy from wrt
	Vector<uint8_t> dst;
	dst.resize(wrt.size);
	uint8_t *w = dst.ptrw();
	memcpy(w, wrt.mem, wrt.size);
	WebPMemoryWriterClear(&wrt);
	return dst;
}

namespace {
// Shared decode path. p_max_width/p_max_height <= 0 means no limit, so the
// unscaled entry points pass (0, 0) and decode at the source size.
Error decode_to_image(Image *p_image, const uint8_t *p_buffer, int p_buffer_len, int p_max_width, int p_max_height) {
	ERR_FAIL_NULL_V(p_image, ERR_INVALID_PARAMETER);
	ERR_FAIL_COND_V(p_buffer == nullptr || p_buffer_len <= 0, ERR_INVALID_PARAMETER);
	ensure_dsp_initialized();

	WebPDecoderConfig config;
	ERR_FAIL_COND_V(!WebPInitDecoderConfig(&config), ERR_BUG);
	if (WebPGetFeatures(p_buffer, p_buffer_len, &config.input) != VP8_STATUS_OK) {
		ERR_FAIL_V(ERR_FILE_CORRUPT);
	}
	const int src_w = config.input.width;
	const int src_h = config.input.height;
	ERR_FAIL_COND_V(src_w <= 0 || src_h <= 0 || src_w > Image::MAX_WIDTH || src_h > Image::MAX_HEIGHT, ERR_FILE_CORRUPT);

	int out_w = src_w;
	int out_h = src_h;
	if (fit_scaled_size(src_w, src_h, p_max_width, p_max_height, &out_w, &out_h)) {
		config.options.use_scaling = 1;
		config.options.scaled_width = out_w;
		config.options.scaled_height = out_h;
	}

	const bool has_alpha = config.input.has_alpha;
	const uint64_t stride = (uint64_t)out_w * (has_alpha ? 4 : 3);
	const uint64_t datasize = stride * (uint64_t)out_h;
	ERR_FAIL_COND_V((uint64_t)out_w * (uint64_t)out_h > (uint64_t)Image::MAX_PIXELS, ERR_FILE_CORRUPT);

	Vector<uint8_t> dst_image;
	ERR_FAIL_COND_V(dst_image.resize((int64_t)datasize) != OK, ERR_OUT_OF_MEMORY);
	config.output.colorspace = has_alpha ? MODE_RGBA : MODE_RGB;
	config.output.is_external_memory = 1;
	config.output.u.RGBA.rgba = dst_image.ptrw();
	config.output.u.RGBA.stride = (int)stride;
	config.output.u.RGBA.size = (size_t)datasize;

	const VP8StatusCode status = WebPDecode(p_buffer, p_buffer_len, &config);
	WebPFreeDecBuffer(&config.output);
	ERR_FAIL_COND_V_MSG(status != VP8_STATUS_OK, ERR_FILE_CORRUPT, "Failed decoding WebP image.");

	p_image->set_data(out_w, out_h, false, has_alpha ? Image::FORMAT_RGBA8 : Image::FORMAT_RGB8, dst_image);
	return OK;
}
} // namespace

Ref<Image> _webp_unpack(const Vector<uint8_t> &p_buffer) {
	int size = p_buffer.size();
	ERR_FAIL_COND_V(size < 12, Ref<Image>());
	const uint8_t *r = p_buffer.ptr();

	// A WebP file uses a RIFF header, which starts with "RIFF____WEBP".
	ERR_FAIL_COND_V(r[0] != 'R' || r[1] != 'I' || r[2] != 'F' || r[3] != 'F' || r[8] != 'W' || r[9] != 'E' || r[10] != 'B' || r[11] != 'P', Ref<Image>());

	Ref<Image> img;
	img.instantiate();
	Error err = decode_to_image(img.ptr(), r, size, 0, 0);
	ERR_FAIL_COND_V_MSG(err != OK, Ref<Image>(), "Error unpacking WebP image.");
	return img;
}

Error webp_load_image_from_buffer(Image *p_image, const uint8_t *p_buffer, int p_buffer_len) {
	return decode_to_image(p_image, p_buffer, p_buffer_len, 0, 0);
}

Error webp_load_image_from_buffer_scaled(Image *p_image, const uint8_t *p_buffer, int p_buffer_len, int p_max_width, int p_max_height) {
	return decode_to_image(p_image, p_buffer, p_buffer_len, p_max_width, p_max_height);
}
} // namespace WebPCommon
