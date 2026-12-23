/**************************************************************************/
/*  gdextension_image_codecs.cpp                                          */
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

#include "gdextension_image_codecs.h"

#include "core/error/error_list.h"
#include "core/extension/gdextension.h"
#include "core/io/image.h"

#include <climits>
#include <cstring>

namespace {

constexpr uint64_t kMaxEncodedBytesV1 = 64ULL * 1024ULL * 1024ULL;
constexpr uint32_t kDefaultMaxDimV1 = 8192u;

template <typename T>
static bool is_aligned_ptr(const T *p_ptr) {
	return p_ptr != nullptr && (reinterpret_cast<uintptr_t>(p_ptr) % alignof(T)) == 0u;
}

static uint32_t detect_image_format(const uint8_t *p_data, uint64_t p_size, uint32_t p_hint) {
	if (p_size >= 8u &&
			p_data[0] == 0x89u && p_data[1] == 0x50u && p_data[2] == 0x4eu && p_data[3] == 0x47u &&
			p_data[4] == 0x0du && p_data[5] == 0x0au && p_data[6] == 0x1au && p_data[7] == 0x0au) {
		return ANGE_IMAGE_FORMAT_PNG;
	}
	if (p_size >= 3u && p_data[0] == 0xffu && p_data[1] == 0xd8u && p_data[2] == 0xffu) {
		return ANGE_IMAGE_FORMAT_JPEG;
	}
	if (p_size >= 12u &&
			p_data[0] == 'R' && p_data[1] == 'I' && p_data[2] == 'F' && p_data[3] == 'F' &&
			p_data[8] == 'W' && p_data[9] == 'E' && p_data[10] == 'B' && p_data[11] == 'P') {
		return ANGE_IMAGE_FORMAT_WEBP;
	}
	if (p_size >= 2u && p_data[0] == 'B' && p_data[1] == 'M') {
		return ANGE_IMAGE_FORMAT_BMP;
	}
	if (p_hint != ANGE_IMAGE_FORMAT_AUTO) {
		return p_hint;
	}
	if (p_size >= 26u && memcmp(p_data + (p_size - 18u), "TRUEVISION-XFILE.", 17) == 0) {
		return ANGE_IMAGE_FORMAT_TGA;
	}
	return ANGE_IMAGE_FORMAT_AUTO;
}

// Stateless, pure-C, thread-safe image decode procedure.
// Uses Godot core Image C++ static memory loaders directly with zero GDExtension
// BindingLifetime wrappers so worker threads never trigger exit(86).
static int32_t ange_image_decode_rgba8_v1(
		const AngeImageDecodeRgba8InputV1 *p_input,
		AngeImageDecodeRgba8OutputV1 *p_output) {
	if (!is_aligned_ptr(p_output) ||
			p_output->abi_version != ANGE_IMAGE_CODEC_ABI_VERSION_V1 ||
			p_output->struct_size != sizeof(*p_output)) {
		return int32_t(ERR_INVALID_PARAMETER);
	}
	p_output->native_error = int32_t(OK);
	p_output->width = 0u;
	p_output->height = 0u;
	p_output->detected_format = ANGE_IMAGE_FORMAT_AUTO;
	p_output->rgba_ptr = nullptr;
	p_output->rgba_size = 0u;

	const auto fail = [&](Error p_err) -> int32_t {
		p_output->native_error = int32_t(p_err);
		return int32_t(p_err);
	};

	if (!is_aligned_ptr(p_input) ||
			p_input->abi_version != ANGE_IMAGE_CODEC_ABI_VERSION_V1 ||
			p_input->struct_size != sizeof(*p_input) ||
			p_input->encoded_ptr == nullptr ||
			p_input->encoded_size == 0u ||
			p_input->encoded_size > kMaxEncodedBytesV1 ||
			p_input->encoded_size > uint64_t(INT32_MAX) ||
			p_input->alloc_fn == nullptr ||
			p_input->format_hint > ANGE_IMAGE_FORMAT_TGA) {
		return fail(ERR_INVALID_PARAMETER);
	}

	const uint32_t fmt = detect_image_format(p_input->encoded_ptr, p_input->encoded_size, p_input->format_hint);
	if (fmt == ANGE_IMAGE_FORMAT_AUTO) {
		return fail(ERR_FILE_UNRECOGNIZED);
	}
	p_output->detected_format = fmt;

	const uint8_t *bytes = p_input->encoded_ptr;
	const int byte_len = int(p_input->encoded_size);
	const bool want_scaled = (p_input->max_width > 0u || p_input->max_height > 0u);
	const int max_w = (p_input->max_width > uint32_t(INT32_MAX)) ? INT32_MAX : int(p_input->max_width);
	const int max_h = (p_input->max_height > uint32_t(INT32_MAX)) ? INT32_MAX : int(p_input->max_height);

	Ref<Image> img;
	switch (fmt) {
		case ANGE_IMAGE_FORMAT_PNG:
			if (Image::_png_mem_loader_func == nullptr) {
				return fail(ERR_UNAVAILABLE);
			}
			img = Image::_png_mem_loader_func(bytes, byte_len);
			break;
		case ANGE_IMAGE_FORMAT_JPEG:
			if (want_scaled && Image::_jpg_scaled_mem_loader_func != nullptr) {
				img = Image::_jpg_scaled_mem_loader_func(bytes, byte_len, max_w, max_h);
			} else if (Image::_jpg_mem_loader_func != nullptr) {
				img = Image::_jpg_mem_loader_func(bytes, byte_len);
			} else {
				return fail(ERR_UNAVAILABLE);
			}
			break;
		case ANGE_IMAGE_FORMAT_WEBP:
			if (want_scaled && Image::_webp_scaled_mem_loader_func != nullptr) {
				img = Image::_webp_scaled_mem_loader_func(bytes, byte_len, max_w, max_h);
			} else if (Image::_webp_mem_loader_func != nullptr) {
				img = Image::_webp_mem_loader_func(bytes, byte_len);
			} else {
				return fail(ERR_UNAVAILABLE);
			}
			break;
		case ANGE_IMAGE_FORMAT_BMP:
			if (Image::_bmp_mem_loader_func == nullptr) {
				return fail(ERR_UNAVAILABLE);
			}
			img = Image::_bmp_mem_loader_func(bytes, byte_len);
			break;
		case ANGE_IMAGE_FORMAT_TGA:
			if (Image::_tga_mem_loader_func == nullptr) {
				return fail(ERR_UNAVAILABLE);
			}
			img = Image::_tga_mem_loader_func(bytes, byte_len);
			break;
		default:
			return fail(ERR_FILE_UNRECOGNIZED);
	}

	if (img.is_null() || img->is_empty()) {
		return fail(ERR_PARSE_ERROR);
	}

	const uint32_t dim_limit = (p_input->max_output_dim > 0u) ? p_input->max_output_dim : kDefaultMaxDimV1;
	const int w = img->get_width();
	const int h = img->get_height();
	if (w <= 0 || h <= 0 || uint32_t(w) > dim_limit || uint32_t(h) > dim_limit) {
		return fail(ERR_PARAMETER_RANGE_ERROR);
	}

	if (img->is_compressed() && img->decompress() != OK) {
		return fail(ERR_PARSE_ERROR);
	}
	if (img->has_mipmaps()) {
		img->clear_mipmaps();
	}
	if (img->get_format() != Image::FORMAT_RGBA8) {
		img->convert(Image::FORMAT_RGBA8);
	}

	const uint64_t expected_bytes = uint64_t(w) * uint64_t(h) * 4ull;
	const Vector<uint8_t> data = img->get_data();
	if (uint64_t(data.size()) != expected_bytes) {
		return fail(ERR_PARSE_ERROR);
	}

	void *dst = p_input->alloc_fn(p_input->alloc_ctx, expected_bytes);
	if (dst == nullptr) {
		return fail(ERR_OUT_OF_MEMORY);
	}
	memcpy(dst, data.ptr(), size_t(expected_bytes));
	p_output->width = uint32_t(w);
	p_output->height = uint32_t(h);
	p_output->rgba_ptr = dst;
	p_output->rgba_size = expected_bytes;
	return int32_t(OK);
}

// Stateless, pure-C, thread-safe RGBA8 -> PNG encode procedure.
static int32_t ange_image_encode_png_v1(
		const AngeImageEncodePngInputV1 *p_input,
		AngeImageEncodePngOutputV1 *p_output) {
	if (!is_aligned_ptr(p_output) ||
			p_output->abi_version != ANGE_IMAGE_CODEC_ABI_VERSION_V1 ||
			p_output->struct_size != sizeof(*p_output)) {
		return int32_t(ERR_INVALID_PARAMETER);
	}
	p_output->native_error = int32_t(OK);
	p_output->reserved = 0u;
	p_output->png_ptr = nullptr;
	p_output->png_size = 0u;

	const auto fail = [&](Error p_err) -> int32_t {
		p_output->native_error = int32_t(p_err);
		return int32_t(p_err);
	};

	if (!is_aligned_ptr(p_input) ||
			p_input->abi_version != ANGE_IMAGE_CODEC_ABI_VERSION_V1 ||
			p_input->struct_size != sizeof(*p_input) ||
			p_input->rgba_ptr == nullptr ||
			p_input->alloc_fn == nullptr ||
			p_input->width == 0u || p_input->width > kDefaultMaxDimV1 ||
			p_input->height == 0u || p_input->height > kDefaultMaxDimV1 ||
			p_input->rgba_size != uint64_t(p_input->width) * uint64_t(p_input->height) * 4ull) {
		return fail(ERR_INVALID_PARAMETER);
	}

	if (Image::save_png_buffer_func == nullptr) {
		return fail(ERR_UNAVAILABLE);
	}

	Vector<uint8_t> pixels;
	if (pixels.resize(int64_t(p_input->rgba_size)) != OK) {
		return fail(ERR_OUT_OF_MEMORY);
	}
	memcpy(pixels.ptrw(), p_input->rgba_ptr, size_t(p_input->rgba_size));

	Ref<Image> img = Image::create_from_data(int(p_input->width), int(p_input->height), false, Image::FORMAT_RGBA8, pixels);
	if (img.is_null() || img->is_empty()) {
		return fail(FAILED);
	}

	const Vector<uint8_t> png = Image::save_png_buffer_func(img);
	if (png.is_empty()) {
		return fail(FAILED);
	}

	const uint64_t png_size = uint64_t(png.size());
	void *dst = p_input->alloc_fn(p_input->alloc_ctx, png_size);
	if (dst == nullptr) {
		return fail(ERR_OUT_OF_MEMORY);
	}
	memcpy(dst, png.ptr(), size_t(png_size));
	p_output->png_ptr = dst;
	p_output->png_size = png_size;
	return int32_t(OK);
}

} // namespace

void register_image_codec_interfaces() {
	GDExtension::register_interface_function(
			ANGE_IMAGE_DECODE_RGBA8_V1_PROC,
			reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&ange_image_decode_rgba8_v1));
	GDExtension::register_interface_function(
			ANGE_IMAGE_ENCODE_PNG_V1_PROC,
			reinterpret_cast<GDExtensionInterfaceFunctionPtr>(&ange_image_encode_png_v1));
}
