/**************************************************************************/
/*  image_loader_libjpeg_turbo.cpp                                        */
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

#include "image_loader_libjpeg_turbo.h"

#include <turbojpeg.h>

// Decodes into p_image. When p_max_width/p_max_height are positive and the
// source is larger, libjpeg-turbo's IDCT produces a reduced-size image
// directly: the smallest DCT scaling factor whose output still covers the
// requested size is selected, so the result is never smaller than requested
// and callers can finish with a high-quality resample of their own. A
// non-positive limit means "no limit" on that axis.
static Error jpeg_turbo_decode(Image *p_image, const uint8_t *p_buffer, int p_buffer_len, int p_max_width, int p_max_height) {
	ERR_FAIL_NULL_V(p_image, ERR_INVALID_PARAMETER);
	ERR_FAIL_COND_V(p_buffer == nullptr || p_buffer_len <= 0, ERR_INVALID_PARAMETER);

	tjhandle tj_instance = tj3Init(TJINIT_DECOMPRESS);
	if (tj_instance == nullptr) {
		return FAILED;
	}

	if (tj3DecompressHeader(tj_instance, p_buffer, p_buffer_len) < 0) {
		tj3Destroy(tj_instance);
		return ERR_FILE_CORRUPT;
	}

	const int jpeg_width = tj3Get(tj_instance, TJPARAM_JPEGWIDTH);
	const int jpeg_height = tj3Get(tj_instance, TJPARAM_JPEGHEIGHT);
	const TJCS colorspace = (TJCS)tj3Get(tj_instance, TJPARAM_COLORSPACE);

	if (jpeg_width <= 0 || jpeg_height <= 0 || jpeg_width > Image::MAX_WIDTH || jpeg_height > Image::MAX_HEIGHT) {
		tj3Destroy(tj_instance);
		return ERR_FILE_CORRUPT;
	}

	if (tj3Get(tj_instance, TJPARAM_PRECISION) > 8) {
		// TODO: Proceed anyway and convert to rgb8?
		ERR_PRINT("JPEGTurbo: JPEG files with precision > 8 are not currently supported.");
		tj3Destroy(tj_instance);
		return ERR_UNAVAILABLE;
	}

	TJPF tj_pixel_format;
	Image::Format gd_pixel_format;
	if (colorspace == TJCS_GRAY) {
		tj_pixel_format = TJPF_GRAY;
		gd_pixel_format = Image::FORMAT_L8;
	} else if (colorspace == TJCS_CMYK || colorspace == TJCS_YCCK) {
		ERR_PRINT("JPEGTurbo: JPEG files with CMYK or YCCK colorspaces are not currently supported.");
		tj3Destroy(tj_instance);
		return ERR_UNAVAILABLE;
	} else {
		// Other color spaces should be RGB.
		tj_pixel_format = TJPF_RGB;
		gd_pixel_format = Image::FORMAT_RGB8;
	}

	int width = jpeg_width;
	int height = jpeg_height;
	const bool limit_w = p_max_width > 0 && jpeg_width > p_max_width;
	const bool limit_h = p_max_height > 0 && jpeg_height > p_max_height;
	if (limit_w || limit_h) {
		// Aspect-preserving fit inside the limits. The derived axis rounds up,
		// so the factor chosen below never undershoots the fitted size.
		int64_t target_w = jpeg_width;
		int64_t target_h = jpeg_height;
		if (limit_w) {
			target_w = p_max_width;
			target_h = ((int64_t)jpeg_height * p_max_width + jpeg_width - 1) / jpeg_width;
		}
		if (limit_h && target_h > p_max_height) {
			target_h = p_max_height;
			target_w = ((int64_t)jpeg_width * p_max_height + jpeg_height - 1) / jpeg_height;
		}
		// Scaling is a property of the IDCT, so it does not apply to lossless
		// JPEGs. Leave those at full size.
		int num_factors = 0;
		tjscalingfactor *factors = tj3GetScalingFactors(&num_factors);
		if (factors != nullptr && !tj3Get(tj_instance, TJPARAM_LOSSLESS)) {
			// Smallest output that still covers the requested size on both axes.
			int best = -1;
			for (int i = 0; i < num_factors; i++) {
				const int scaled_w = TJSCALED(jpeg_width, factors[i]);
				const int scaled_h = TJSCALED(jpeg_height, factors[i]);
				if (scaled_w < target_w || scaled_h < target_h) {
					continue;
				}
				if (best < 0 || (int64_t)scaled_w * scaled_h < (int64_t)width * height) {
					best = i;
					width = scaled_w;
					height = scaled_h;
				}
			}
			if (best >= 0 && tj3SetScalingFactor(tj_instance, factors[best]) < 0) {
				width = jpeg_width;
				height = jpeg_height;
			}
		}
	}

	const uint64_t datasize = (uint64_t)width * (uint64_t)height * (uint64_t)tjPixelSize[tj_pixel_format];
	if ((uint64_t)width * (uint64_t)height > (uint64_t)Image::MAX_PIXELS) {
		tj3Destroy(tj_instance);
		return ERR_FILE_CORRUPT;
	}

	Vector<uint8_t> data;
	if (data.resize((int64_t)datasize) != OK) {
		tj3Destroy(tj_instance);
		return ERR_OUT_OF_MEMORY;
	}

	if (tj3Decompress8(tj_instance, p_buffer, p_buffer_len, data.ptrw(), 0, tj_pixel_format) < 0) {
		if (tj3GetErrorCode(tj_instance) == TJERR_FATAL) {
			tj3Destroy(tj_instance);
			return ERR_FILE_CORRUPT;
		} else {
			WARN_PRINT(String::utf8(tj3GetErrorStr(tj_instance)));
		}
	}

	tj3Destroy(tj_instance);
	p_image->set_data(width, height, false, gd_pixel_format, data);
	return OK;
}

static Error jpeg_turbo_load_image_from_buffer(Image *p_image, const uint8_t *p_buffer, int p_buffer_len) {
	return jpeg_turbo_decode(p_image, p_buffer, p_buffer_len, 0, 0);
}

static Error jpeg_turbo_load_image_from_buffer_scaled(Image *p_image, const uint8_t *p_buffer, int p_buffer_len, int p_max_width, int p_max_height) {
	return jpeg_turbo_decode(p_image, p_buffer, p_buffer_len, p_max_width, p_max_height);
}

Error ImageLoaderLibJPEGTurbo::load_image(Ref<Image> p_image, Ref<FileAccess> f, BitField<ImageFormatLoader::LoaderFlags> p_flags, float p_scale) {
	Vector<uint8_t> src_image;
	uint64_t src_image_len = f->get_length();
	ERR_FAIL_COND_V(src_image_len == 0, ERR_FILE_CORRUPT);
	src_image.resize(src_image_len);

	uint8_t *w = src_image.ptrw();

	f->get_buffer(&w[0], src_image_len);

	Error err = jpeg_turbo_load_image_from_buffer(p_image.ptr(), w, src_image_len);

	return err;
}

void ImageLoaderLibJPEGTurbo::get_recognized_extensions(List<String> *p_extensions) const {
	p_extensions->push_back("jpg");
	p_extensions->push_back("jpeg");
}

static Ref<Image> _jpeg_turbo_mem_loader_func(const uint8_t *p_data, int p_size) {
	Ref<Image> img;
	img.instantiate();
	Error err = jpeg_turbo_load_image_from_buffer(img.ptr(), p_data, p_size);
	ERR_FAIL_COND_V(err, Ref<Image>());
	return img;
}

static Ref<Image> _jpeg_turbo_scaled_mem_loader_func(const uint8_t *p_data, int p_size, int p_max_width, int p_max_height) {
	Ref<Image> img;
	img.instantiate();
	Error err = jpeg_turbo_load_image_from_buffer_scaled(img.ptr(), p_data, p_size, p_max_width, p_max_height);
	ERR_FAIL_COND_V(err, Ref<Image>());
	return img;
}

static Vector<uint8_t> _jpeg_turbo_buffer_save_func(const Ref<Image> &p_img, float p_quality) {
	Vector<uint8_t> output;

	ERR_FAIL_COND_V(p_img.is_null() || p_img->is_empty(), output);

	Ref<Image> image = p_img->duplicate();
	if (image->is_compressed()) {
		Error error = image->decompress();
		ERR_FAIL_COND_V_MSG(error != OK, output, "Couldn't decompress image.");
	}

	if (image->get_format() != Image::FORMAT_RGB8) {
		// Allow grayscale L8?
		image = image->duplicate();
		image->convert(Image::FORMAT_RGB8);
	}

	tjhandle tj_instance = tj3Init(TJINIT_COMPRESS);
	ERR_FAIL_COND_V_MSG(tj_instance == nullptr, output, "Couldn't create tjhandle");

	if (tj3Set(tj_instance, TJPARAM_QUALITY, (int)(p_quality * 100)) < 0) {
		tj3Destroy(tj_instance);
		ERR_FAIL_V_MSG(output, "Couldn't set jpg quality");
	}

	if (tj3Set(tj_instance, TJPARAM_PRECISION, 8) < 0) {
		tj3Destroy(tj_instance);
		ERR_FAIL_V_MSG(output, "Couldn't set jpg precision");
	}

	if (tj3Set(tj_instance, TJPARAM_SUBSAMP, TJSAMP_420) < 0) {
		tj3Destroy(tj_instance);
		ERR_FAIL_V_MSG(output, "Couldn't set jpg subsamples");
	}

	// If the godot image format is `Image::FORMAT_L8` we could set the appropriate
	// color space here rather than defaulting to RGB.

	unsigned char *jpeg_buff = nullptr;
	size_t jpeg_size = 0;
	int code = tj3Compress8(
			tj_instance,
			image->get_data().ptr(),
			image->get_width(),
			0,
			image->get_height(),
			TJPF_RGB,
			&jpeg_buff,
			&jpeg_size);

	if (code < 0) {
		tj3Destroy(tj_instance);
		tj3Free(jpeg_buff);
		ERR_FAIL_V_MSG(output, "Couldn't compress jpg");
	}

	output.resize(jpeg_size);
	memcpy(output.ptrw(), jpeg_buff, jpeg_size);

	tj3Destroy(tj_instance);
	tj3Free(jpeg_buff);

	return output;
}

static Error _jpeg_turbo_save_func(const String &p_path, const Ref<Image> &p_img, float p_quality) {
	Error err;
	Ref<FileAccess> file = FileAccess::open(p_path, FileAccess::WRITE, &err);
	ERR_FAIL_COND_V_MSG(err, err, vformat("Can't save JPG at path: '%s'.", p_path));

	Vector<uint8_t> data = _jpeg_turbo_buffer_save_func(p_img, p_quality);
	ERR_FAIL_COND_V(data.size() == 0, FAILED);
	ERR_FAIL_COND_V_MSG(!file->store_buffer(data.ptr(), data.size()), FAILED, "Failed writing jpg to file");

	return OK;
}

ImageLoaderLibJPEGTurbo::ImageLoaderLibJPEGTurbo() {
	Image::_jpg_mem_loader_func = _jpeg_turbo_mem_loader_func;
	Image::_jpg_scaled_mem_loader_func = _jpeg_turbo_scaled_mem_loader_func;
	Image::save_jpg_func = _jpeg_turbo_save_func;
	Image::save_jpg_buffer_func = _jpeg_turbo_buffer_save_func;
}
