/**************************************************************************/
/*  gdextension_image_codecs.h                                            */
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

#pragma once

// Stateless pure-C GDExtension image codec ABI.
// Must remain layout-identical to ANGE/thirdparty/godot_api/ange_image_codec_abi.h.
// Follows the BUG-215 alloc_fn + register_interface_function pattern so worker
// threads never create GDExtension BindingLifetime entries.

#ifndef __cplusplus
#include <stddef.h>
#include <stdint.h>
#else
#include <cstddef>
#include <cstdint>

extern "C" {
#endif

#define ANGE_IMAGE_CODEC_ABI_VERSION_V1 1u
#define ANGE_IMAGE_DECODE_RGBA8_V1_PROC "ange_image_decode_rgba8_v1"
#define ANGE_IMAGE_ENCODE_PNG_V1_PROC "ange_image_encode_png_v1"

typedef void *(*AngeImageAllocFnV1)(void *p_ctx, uint64_t p_size);

enum AngeImageFormatHintV1 {
	ANGE_IMAGE_FORMAT_AUTO = 0u,
	ANGE_IMAGE_FORMAT_PNG = 1u,
	ANGE_IMAGE_FORMAT_JPEG = 2u,
	ANGE_IMAGE_FORMAT_WEBP = 3u,
	ANGE_IMAGE_FORMAT_BMP = 4u,
	ANGE_IMAGE_FORMAT_TGA = 5u,
};

typedef struct AngeImageDecodeRgba8InputV1 {
	uint32_t abi_version;
	uint32_t struct_size;
	const uint8_t *encoded_ptr;
	uint64_t encoded_size;
	uint32_t format_hint;
	uint32_t max_width;
	uint32_t max_height;
	uint32_t max_output_dim; // 0 defaults to 8192
	AngeImageAllocFnV1 alloc_fn;
	void *alloc_ctx;
} AngeImageDecodeRgba8InputV1;

typedef struct AngeImageDecodeRgba8OutputV1 {
	uint32_t abi_version;
	uint32_t struct_size;
	int32_t native_error;
	uint32_t width;
	uint32_t height;
	uint32_t detected_format;
	void *rgba_ptr;
	uint64_t rgba_size;
} AngeImageDecodeRgba8OutputV1;

typedef struct AngeImageEncodePngInputV1 {
	uint32_t abi_version;
	uint32_t struct_size;
	const uint8_t *rgba_ptr;
	uint64_t rgba_size;
	uint32_t width;
	uint32_t height;
	AngeImageAllocFnV1 alloc_fn;
	void *alloc_ctx;
} AngeImageEncodePngInputV1;

typedef struct AngeImageEncodePngOutputV1 {
	uint32_t abi_version;
	uint32_t struct_size;
	int32_t native_error;
	uint32_t reserved;
	void *png_ptr;
	uint64_t png_size;
} AngeImageEncodePngOutputV1;

typedef int32_t (*AngeImageDecodeRgba8V1Fn)(
		const AngeImageDecodeRgba8InputV1 *p_input,
		AngeImageDecodeRgba8OutputV1 *p_output);

typedef int32_t (*AngeImageEncodePngV1Fn)(
		const AngeImageEncodePngInputV1 *p_input,
		AngeImageEncodePngOutputV1 *p_output);

#ifdef __cplusplus
} // extern "C"

#if UINTPTR_MAX == UINT64_MAX
static_assert(sizeof(AngeImageDecodeRgba8InputV1) == 56, "AngeImageDecodeRgba8InputV1 size mismatch");
static_assert(sizeof(AngeImageDecodeRgba8OutputV1) == 40, "AngeImageDecodeRgba8OutputV1 size mismatch");
static_assert(sizeof(AngeImageEncodePngInputV1) == 48, "AngeImageEncodePngInputV1 size mismatch");
static_assert(sizeof(AngeImageEncodePngOutputV1) == 32, "AngeImageEncodePngOutputV1 size mismatch");
#endif

void register_image_codec_interfaces();
#endif
