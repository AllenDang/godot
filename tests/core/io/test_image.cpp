/**************************************************************************/
/*  test_image.cpp                                                        */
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

TEST_FORCE_LINK(test_image)

#include "core/io/file_access.h"
#include "core/io/image.h"
#include "core/io/marshalls.h"
#include "core/os/thread.h"
#include "core/templates/local_vector.h"
#include "tests/test_utils.h"

#include "modules/modules_enabled.gen.h" // For bmp, jpg, svg, webp, tga.

namespace TestImage {

TEST_CASE("[Image] Instantiation") {
	Ref<Image> image = memnew(Image(8, 4, false, Image::FORMAT_RGBA8));
	CHECK_MESSAGE(
			!image->is_empty(),
			"An image created with specified size and format should not be empty at first.");
	CHECK_MESSAGE(
			image->is_invisible(),
			"A newly created image should be invisible.");
	CHECK_MESSAGE(
			!image->is_compressed(),
			"A newly created image should not be compressed.");
	CHECK(!image->has_mipmaps());

	PackedByteArray image_data = image->get_data();
	for (int i = 0; i < image_data.size(); i++) {
		CHECK_MESSAGE(
				image_data[i] == 0,
				"An image created without data specified should have its data zeroed out.");
	}

	Ref<Image> image_copy = memnew(Image());
	CHECK_MESSAGE(
			image_copy->is_empty(),
			"An image created without any specified size and format be empty at first.");
	image_copy->copy_internals_from(image);

	CHECK_MESSAGE(
			image->get_data() == image_copy->get_data(),
			"Duplicated images should have the same data.");

	image_data = image->get_data();
	Ref<Image> image_from_data = memnew(Image(8, 4, false, Image::FORMAT_RGBA8, image_data));
	CHECK_MESSAGE(
			image->get_data() == image_from_data->get_data(),
			"An image created from data of another image should have the same data of the original image.");
}

TEST_CASE("[Image] Saving and loading") {
	Ref<Image> image = memnew(Image(4, 4, false, Image::FORMAT_RGBA8));
	const String save_path_png = TestUtils::get_temp_path("image.png");
	const String save_path_exr = TestUtils::get_temp_path("image.exr");

	// Save PNG
	Error err;
	err = image->save_png(save_path_png);
	CHECK_MESSAGE(
			err == OK,
			"The image should be saved successfully as a .png file.");

	// Only available on editor builds.
#ifdef TOOLS_ENABLED
	// Save EXR
	err = image->save_exr(save_path_exr, false);
	CHECK_MESSAGE(
			err == OK,
			"The image should be saved successfully as an .exr file.");
#endif // TOOLS_ENABLED

	// Load using load()
	Ref<Image> image_load = memnew(Image());
	err = image_load->load(save_path_png);
	CHECK_MESSAGE(
			err == OK,
			"The image should load successfully using load().");
	CHECK_MESSAGE(
			image->get_data() == image_load->get_data(),
			"The loaded image should have the same data as the one that got saved.");

#ifdef MODULE_BMP_ENABLED
	// Load BMP
	Ref<Image> image_bmp = memnew(Image());
	Ref<FileAccess> f_bmp = FileAccess::open(TestUtils::get_data_path("images/icon.bmp"), FileAccess::READ, &err);
	REQUIRE(f_bmp.is_valid());
	PackedByteArray data_bmp;
	data_bmp.resize(f_bmp->get_length() + 1);
	f_bmp->get_buffer(data_bmp.ptrw(), f_bmp->get_length());
	CHECK_MESSAGE(
			image_bmp->load_bmp_from_buffer(data_bmp) == OK,
			"The BMP image should load successfully.");
#endif // MODULE_BMP_ENABLED

#ifdef MODULE_EXR_ENABLED
	// Load EXR
	Ref<Image> image_exr;
	image_exr.instantiate();
	Ref<FileAccess> f_exr = FileAccess::open(TestUtils::get_data_path("images/icon.exr"), FileAccess::READ, &err);
	REQUIRE(f_exr.is_valid());
	PackedByteArray data_exr;
	data_exr.resize(f_exr->get_length() + 1);
	f_exr->get_buffer(data_exr.ptrw(), f_exr->get_length());
	CHECK_MESSAGE(
			image_exr->load_exr_from_buffer(data_exr) == OK,
			"The EXR image should load successfully.");
#endif // MODULE_EXR_ENABLED

#ifdef MODULE_JPG_ENABLED
	// Load JPG
	Ref<Image> image_jpg = memnew(Image());
	Ref<FileAccess> f_jpg = FileAccess::open(TestUtils::get_data_path("images/icon.jpg"), FileAccess::READ, &err);
	REQUIRE(f_jpg.is_valid());
	PackedByteArray data_jpg;
	data_jpg.resize(f_jpg->get_length() + 1);
	f_jpg->get_buffer(data_jpg.ptrw(), f_jpg->get_length());
	CHECK_MESSAGE(
			image_jpg->load_jpg_from_buffer(data_jpg) == OK,
			"The JPG image should load successfully.");

	Ref<Image> image_grayscale_jpg = memnew(Image());
	Ref<FileAccess> f_grayscale_jpg = FileAccess::open(TestUtils::get_data_path("images/grayscale.jpg"), FileAccess::READ, &err);
	REQUIRE(f_grayscale_jpg.is_valid());
	PackedByteArray data_grayscale_jpg;
	data_grayscale_jpg.resize(f_grayscale_jpg->get_length() + 1);
	f_grayscale_jpg->get_buffer(data_grayscale_jpg.ptrw(), f_grayscale_jpg->get_length());
	CHECK_MESSAGE(
			image_jpg->load_jpg_from_buffer(data_grayscale_jpg) == OK,
			"The grayscale JPG image should load successfully.");

	// Save JPG
	const String save_path_jpg = TestUtils::get_temp_path("image.jpg");
	CHECK_MESSAGE(image->save_jpg(save_path_jpg) == OK,
			"The image should be saved successfully as a .jpg file.");

#ifdef MODULE_SVG_ENABLED
	// Load SVG with embedded jpg image
	Ref<Image> image_svg = memnew(Image());
	Ref<FileAccess> f_svg = FileAccess::open(TestUtils::get_data_path("images/embedded_jpg.svg"), FileAccess::READ, &err);
	REQUIRE(f_svg.is_valid());
	PackedByteArray data_svg;
	data_svg.resize(f_svg->get_length() + 1);
	f_svg->get_buffer(data_svg.ptrw(), f_svg->get_length());
	CHECK_MESSAGE(
			image_svg->load_svg_from_buffer(data_svg) == OK,
			"The SVG image should load successfully.");
#endif // MODULE_SVG_ENABLED
#endif // MODULE_JPG_ENABLED

#ifdef MODULE_WEBP_ENABLED
	// Load WebP
	Ref<Image> image_webp = memnew(Image());
	Ref<FileAccess> f_webp = FileAccess::open(TestUtils::get_data_path("images/icon.webp"), FileAccess::READ, &err);
	REQUIRE(f_webp.is_valid());
	PackedByteArray data_webp;
	data_webp.resize(f_webp->get_length() + 1);
	f_webp->get_buffer(data_webp.ptrw(), f_webp->get_length());
	CHECK_MESSAGE(
			image_webp->load_webp_from_buffer(data_webp) == OK,
			"The WebP image should load successfully.");
#endif // MODULE_WEBP_ENABLED

	// Load PNG
	Ref<Image> image_png = memnew(Image());
	Ref<FileAccess> f_png = FileAccess::open(TestUtils::get_data_path("images/icon.png"), FileAccess::READ, &err);
	REQUIRE(f_png.is_valid());
	PackedByteArray data_png;
	data_png.resize(f_png->get_length() + 1);
	f_png->get_buffer(data_png.ptrw(), f_png->get_length());
	CHECK_MESSAGE(
			image_png->load_png_from_buffer(data_png) == OK,
			"The PNG image should load successfully.");

#ifdef MODULE_TGA_ENABLED
	// Load TGA
	Ref<Image> image_tga = memnew(Image());
	Ref<FileAccess> f_tga = FileAccess::open(TestUtils::get_data_path("images/icon.tga"), FileAccess::READ, &err);
	REQUIRE(f_tga.is_valid());
	PackedByteArray data_tga;
	data_tga.resize(f_tga->get_length() + 1);
	f_tga->get_buffer(data_tga.ptrw(), f_tga->get_length());
	CHECK_MESSAGE(
			image_tga->load_tga_from_buffer(data_tga) == OK,
			"The TGA image should load successfully.");
#endif // MODULE_TGA_ENABLED
}

TEST_CASE("[Image] Basic getters") {
	Ref<Image> image = memnew(Image(8, 4, false, Image::FORMAT_LA8));
	CHECK(image->get_width() == 8);
	CHECK(image->get_height() == 4);
	CHECK(image->get_size() == Vector2(8, 4));
	CHECK(image->get_format() == Image::FORMAT_LA8);
	CHECK(image->get_used_rect() == Rect2i(0, 0, 0, 0));
	Ref<Image> image_get_rect = image->get_region(Rect2i(0, 0, 2, 1));
	CHECK(image_get_rect->get_size() == Vector2(2, 1));
}

TEST_CASE("[Image] Resizing") {
	Ref<Image> image = memnew(Image(8, 8, false, Image::FORMAT_RGBA8));
	// Crop
	image->crop(4, 4);
	CHECK_MESSAGE(
			image->get_size() == Vector2(4, 4),
			"get_size() should return the correct size after cropping.");
	image->set_pixel(0, 0, Color(1, 1, 1, 1));

	// Resize
	for (int i = 0; i < 5; i++) {
		Ref<Image> image_resized = memnew(Image());
		image_resized->copy_internals_from(image);
		Image::Interpolation interpolation = static_cast<Image::Interpolation>(i);
		image_resized->resize(8, 8, interpolation);
		CHECK_MESSAGE(
				image_resized->get_size() == Vector2(8, 8),
				"get_size() should return the correct size after resizing.");
		CHECK_MESSAGE(
				image_resized->get_pixel(1, 1).a > 0,
				"Resizing an image should also affect its content.");
	}

	// shrink_x2()
	image->shrink_x2();
	CHECK_MESSAGE(
			image->get_size() == Vector2(2, 2),
			"get_size() should return the correct size after shrink_x2().");

	// resize_to_po2()
	Ref<Image> image_po_2 = memnew(Image(14, 28, false, Image::FORMAT_RGBA8));
	image_po_2->resize_to_po2();
	CHECK_MESSAGE(
			image_po_2->get_size() == Vector2(16, 32),
			"get_size() should return the correct size after resize_to_po2().");
}

TEST_CASE("[Image] Modifying pixels of an image") {
	Ref<Image> image = memnew(Image(3, 3, false, Image::FORMAT_RGBA8));
	image->set_pixel(0, 0, Color(1, 1, 1, 1));
	CHECK_MESSAGE(
			!image->is_invisible(),
			"Image should not be invisible after drawing on it.");
	CHECK_MESSAGE(
			image->get_pixelv(Vector2(0, 0)).is_equal_approx(Color(1, 1, 1, 1)),
			"Image's get_pixel() should return the same color value as the one being set with set_pixel() in the same position.");
	CHECK_MESSAGE(
			image->get_used_rect() == Rect2i(0, 0, 1, 1),
			"Image's get_used_rect should return the expected value, larger than Rect2i(0, 0, 0, 0) if it's visible.");

	image->set_pixelv(Vector2(0, 0), Color(0.5, 0.5, 0.5, 0.5));
	Ref<Image> image2 = memnew(Image(3, 3, false, Image::FORMAT_RGBA8));

	// Fill image with color
	image2->fill(Color(0.5, 0.5, 0.5, 0.5));
	for (int m = 0; m < image2->get_mipmap_count(); m++) {
		Ref<Image> mip_image = image2->get_image_from_mipmap(m);

		for (int y = 0; y < mip_image->get_height(); y++) {
			for (int x = 0; x < mip_image->get_width(); x++) {
				CHECK_MESSAGE(
						mip_image->get_pixel(x, y).r > 0.49,
						"fill() should colorize all pixels of the image.");
			}
		}
	}

	// Fill rect with color
	{
		const int img_width = 3;
		const int img_height = 3;
		Vector<Rect2i> rects;
		rects.push_back(Rect2i());
		rects.push_back(Rect2i(-5, -5, 3, 3));
		rects.push_back(Rect2i(img_width, 0, 12, 12));
		rects.push_back(Rect2i(0, img_height, 12, 12));
		rects.push_back(Rect2i(img_width + 1, img_height + 2, 12, 12));
		rects.push_back(Rect2i(1, 1, 1, 1));
		rects.push_back(Rect2i(0, 1, 2, 3));
		rects.push_back(Rect2i(-5, 0, img_width + 10, 2));
		rects.push_back(Rect2i(0, -5, 2, img_height + 10));
		rects.push_back(Rect2i(-1, -1, img_width + 1, img_height + 1));

		for (const Rect2i &rect : rects) {
			Ref<Image> img = memnew(Image(img_width, img_height, false, Image::FORMAT_RGBA8));
			img->fill_rect(rect, Color(1, 1, 1, 1));
			for (int y = 0; y < img->get_height(); y++) {
				for (int x = 0; x < img->get_width(); x++) {
					if (rect.abs().has_point(Point2(x, y))) {
						CHECK_MESSAGE(
								img->get_pixel(x, y).is_equal_approx(Color(1, 1, 1, 1)),
								"fill_rect() should colorize all image pixels within rect bounds.");
					} else {
						CHECK_MESSAGE(
								!img->get_pixel(x, y).is_equal_approx(Color(1, 1, 1, 1)),
								"fill_rect() shouldn't colorize any image pixel out of rect bounds.");
					}
				}
			}
		}
	}

	// Blend two images together
	image->blend_rect(image2, Rect2i(Vector2i(0, 0), image2->get_size()), Vector2i(0, 0));
	CHECK_MESSAGE(
			image->get_pixel(0, 0).a > 0.7,
			"blend_rect() should blend the alpha values of the two images.");
	CHECK_MESSAGE(
			image->get_used_rect().size == image->get_size(),
			"get_used_rect() should return the expected value, its Rect size should be the same as get_size() if there are no transparent pixels.");

	Ref<Image> image3 = memnew(Image(2, 2, false, Image::FORMAT_RGBA8));
	image3->set_pixel(0, 0, Color(0, 1, 0, 1));

	//blit_rect() two images together
	image->blit_rect(image3, Rect2i(Vector2i(0, 0), image3->get_size()), Vector2i(0, 0));
	CHECK_MESSAGE(
			image->get_pixel(0, 0).is_equal_approx(Color(0, 1, 0, 1)),
			"blit_rect() should replace old colors and not blend them.");
	CHECK_MESSAGE(
			!image->get_pixel(2, 2).is_equal_approx(Color(0, 1, 0, 1)),
			"blit_rect() should not affect the area of the image that is outside src_rect.");

	// Flip image
	image3->flip_x();
	CHECK(image3->get_pixel(1, 0).is_equal_approx(Color(0, 1, 0, 1)));
	CHECK_MESSAGE(
			image3->get_pixel(0, 0).is_equal_approx(Color(0, 0, 0, 0)),
			"flip_x() should not leave old pixels behind.");
	image3->flip_y();
	CHECK(image3->get_pixel(1, 1).is_equal_approx(Color(0, 1, 0, 1)));
	CHECK_MESSAGE(
			image3->get_pixel(1, 0).is_equal_approx(Color(0, 0, 0, 0)),
			"flip_y() should not leave old pixels behind.");

	// Pre-multiply Alpha then Convert from RGBA to L8, checking alpha
	{
		Ref<Image> gray_image = memnew(Image(3, 3, false, Image::FORMAT_RGBA8));
		gray_image->fill_rect(Rect2i(0, 0, 3, 3), Color(1, 1, 1, 0));
		gray_image->set_pixel(1, 1, Color(1, 1, 1, 1));
		gray_image->set_pixel(1, 2, Color(0.5, 0.5, 0.5, 0.5));
		gray_image->set_pixel(2, 1, Color(0.25, 0.05, 0.5, 1.0));
		gray_image->set_pixel(2, 2, Color(0.5, 0.25, 0.95, 0.75));
		gray_image->premultiply_alpha();
		gray_image->convert(Image::FORMAT_L8);
		CHECK_MESSAGE(gray_image->get_pixel(0, 0).is_equal_approx(Color(0, 0, 0, 1)), "convert() RGBA to L8 should be black.");
		CHECK_MESSAGE(gray_image->get_pixel(0, 1).is_equal_approx(Color(0, 0, 0, 1)), "convert() RGBA to L8 should be black.");
		CHECK_MESSAGE(gray_image->get_pixel(0, 2).is_equal_approx(Color(0, 0, 0, 1)), "convert() RGBA to L8 should be black.");
		CHECK_MESSAGE(gray_image->get_pixel(1, 0).is_equal_approx(Color(0, 0, 0, 1)), "convert() RGBA to L8 should be black.");
		CHECK_MESSAGE(gray_image->get_pixel(1, 1).is_equal_approx(Color(1, 1, 1, 1)), "convert() RGBA to L8 should be white.");
		CHECK_MESSAGE(gray_image->get_pixel(1, 2).is_equal_approx(Color(0.250980407, 0.250980407, 0.250980407, 1)), "convert() RGBA to L8 should be around 0.250980407 (64).");
		CHECK_MESSAGE(gray_image->get_pixel(2, 0).is_equal_approx(Color(0, 0, 0, 1)), "convert() RGBA to L8 should be black.");
		CHECK_MESSAGE(gray_image->get_pixel(2, 1).is_equal_approx(Color(0.121568628, 0.121568628, 0.121568628, 1)), "convert() RGBA to L8 should be around 0.121568628 (31).");
		CHECK_MESSAGE(gray_image->get_pixel(2, 2).is_equal_approx(Color(0.266666681, 0.266666681, 0.266666681, 1)), "convert() RGBA to L8 should be around 0.266666681 (68).");
	}
}

TEST_CASE("[Image] Custom mipmaps") {
	Ref<Image> image = memnew(Image(100, 100, false, Image::FORMAT_RGBA8));

	REQUIRE(!image->has_mipmaps());
	image->generate_mipmaps();
	REQUIRE(image->has_mipmaps());

	const int mipmaps = image->get_mipmap_count() + 1;
	REQUIRE(mipmaps == 7);

	// Initialize reference mipmap data.
	// Each byte is given value "mipmap_index * 5".

	{
		PackedByteArray data = image->get_data();
		uint8_t *data_ptr = data.ptrw();

		for (int mip = 0; mip < mipmaps; mip++) {
			int64_t mip_offset = 0;
			int64_t mip_size = 0;
			image->get_mipmap_offset_and_size(mip, mip_offset, mip_size);

			for (int i = 0; i < mip_size; i++) {
				data_ptr[mip_offset + i] = mip * 5;
			}
		}
		image->set_data(image->get_width(), image->get_height(), image->has_mipmaps(), image->get_format(), data);
	}

	// Byte format conversion.

	for (int format = Image::FORMAT_L8; format <= Image::FORMAT_RGBA8; format++) {
		Ref<Image> image_bytes = memnew(Image());
		image_bytes->copy_internals_from(image);
		image_bytes->convert((Image::Format)format);
		REQUIRE(image_bytes->has_mipmaps());

		PackedByteArray data = image_bytes->get_data();
		const uint8_t *data_ptr = data.ptr();

		for (int mip = 0; mip < mipmaps; mip++) {
			int64_t mip_offset = 0;
			int64_t mip_size = 0;
			image_bytes->get_mipmap_offset_and_size(mip, mip_offset, mip_size);

			for (int i = 0; i < mip_size; i++) {
				if (data_ptr[mip_offset + i] != mip * 5) {
					REQUIRE_MESSAGE(false, "Byte format conversion error.");
				}
			}
		}
	}

	// Floating point format conversion.

	for (int format = Image::FORMAT_RF; format <= Image::FORMAT_RGBAF; format++) {
		Ref<Image> image_rgbaf = memnew(Image());
		image_rgbaf->copy_internals_from(image);
		image_rgbaf->convert((Image::Format)format);
		REQUIRE(image_rgbaf->has_mipmaps());

		PackedByteArray data = image_rgbaf->get_data();
		const uint8_t *data_ptr = data.ptr();

		for (int mip = 0; mip < mipmaps; mip++) {
			int64_t mip_offset = 0;
			int64_t mip_size = 0;
			image_rgbaf->get_mipmap_offset_and_size(mip, mip_offset, mip_size);

			for (int i = 0; i < mip_size; i += 4) {
				float value = *(float *)(data_ptr + mip_offset + i);
				if (!Math::is_equal_approx(value * 255.0f, mip * 5)) {
					REQUIRE_MESSAGE(false, "Floating point conversion error.");
				}
			}
		}
	}
}

TEST_CASE("[Image] Convert image") {
	for (int format = Image::FORMAT_RF; format < Image::FORMAT_RGBE9995; format++) {
		for (int new_format = Image::FORMAT_RF; new_format < Image::FORMAT_RGBE9995; new_format++) {
			Ref<Image> image = memnew(Image(4, 4, false, (Image::Format)format));
			image->convert((Image::Format)new_format);
			String format_string = Image::format_names[(Image::Format)format];
			String new_format_string = Image::format_names[(Image::Format)new_format];
			format_string = "Error converting from " + format_string + " to " + new_format_string + ".";
			CHECK_MESSAGE(image->get_format() == new_format, format_string);
		}
	}

	Ref<Image> image = memnew(Image(4, 4, false, Image::FORMAT_RGBA8));
	PackedByteArray image_data = image->get_data();
	ERR_PRINT_OFF;
	image->convert((Image::Format)-1);
	ERR_PRINT_ON;
	CHECK_MESSAGE(image->get_data() == image_data, "Image conversion to invalid type (-1) should not alter image.");
	Ref<Image> image2 = memnew(Image(4, 4, false, Image::FORMAT_RGBA8));
	image_data = image2->get_data();
	ERR_PRINT_OFF;
	image2->convert((Image::Format)(Image::FORMAT_MAX + 1));
	ERR_PRINT_ON;
	CHECK_MESSAGE(image2->get_data() == image_data, "Image conversion to invalid type (Image::FORMAT_MAX + 1) should not alter image.");
}

#if defined(MODULE_WEBP_ENABLED) || defined(MODULE_JPG_ENABLED)
// A horizontal/vertical gradient, so a downscale that lost a whole axis or
// transposed the image would be visible in the sampled pixels.
static Ref<Image> _make_gradient(int p_width, int p_height) {
	Ref<Image> image = memnew(Image(p_width, p_height, false, Image::FORMAT_RGB8));
	for (int y = 0; y < p_height; y++) {
		for (int x = 0; x < p_width; x++) {
			image->set_pixel(x, y, Color(float(x) / (p_width - 1), float(y) / (p_height - 1), 0.5f));
		}
	}
	return image;
}
#endif // MODULE_WEBP_ENABLED || MODULE_JPG_ENABLED

#ifdef MODULE_WEBP_ENABLED
TEST_CASE("[Image] Load WebP from buffer scaled") {
	const Ref<Image> source = _make_gradient(320, 240);
	const PackedByteArray webp = source->save_webp_to_buffer(false);
	REQUIRE(webp.size() > 0);

	SUBCASE("Downscales to fit while preserving aspect ratio") {
		Ref<Image> image = memnew(Image());
		REQUIRE(image->load_webp_from_buffer_scaled(webp, 160, 160) == OK);
		// 320x240 limited to 160x160 fits width first: 160x120.
		CHECK(image->get_width() == 160);
		CHECK(image->get_height() == 120);
	}

	SUBCASE("A single tight axis still constrains the other") {
		Ref<Image> image = memnew(Image());
		REQUIRE(image->load_webp_from_buffer_scaled(webp, 0, 60) == OK);
		CHECK(image->get_height() == 60);
		CHECK(image->get_width() == 80);
	}

	SUBCASE("Never upscales") {
		Ref<Image> image = memnew(Image());
		REQUIRE(image->load_webp_from_buffer_scaled(webp, 4096, 4096) == OK);
		CHECK(image->get_width() == 320);
		CHECK(image->get_height() == 240);
	}

	SUBCASE("Non-positive limits mean no limit") {
		Ref<Image> image = memnew(Image());
		REQUIRE(image->load_webp_from_buffer_scaled(webp, 0, 0) == OK);
		CHECK(image->get_width() == 320);
		CHECK(image->get_height() == 240);
	}

	SUBCASE("Preserves the alpha channel") {
		Ref<Image> rgba = memnew(Image(64, 64, false, Image::FORMAT_RGBA8));
		rgba->fill(Color(1, 0, 0, 0.25f));
		const PackedByteArray lossless = rgba->save_webp_to_buffer(false);
		REQUIRE(lossless.size() > 0);
		Ref<Image> image = memnew(Image());
		REQUIRE(image->load_webp_from_buffer_scaled(lossless, 16, 16) == OK);
		CHECK(image->get_format() == Image::FORMAT_RGBA8);
		CHECK(image->get_width() == 16);
		CHECK(image->get_pixel(8, 8).a == doctest::Approx(0.25f).epsilon(0.02));
	}

	SUBCASE("Rejects a corrupt buffer") {
		PackedByteArray corrupt = webp;
		// Keep the RIFF/WEBP signature, destroy the bitstream behind it.
		for (int i = 12; i < corrupt.size(); i++) {
			corrupt.set(i, 0x7f);
		}
		Ref<Image> image = memnew(Image());
		ERR_PRINT_OFF;
		CHECK(image->load_webp_from_buffer_scaled(corrupt, 32, 32) != OK);
		ERR_PRINT_ON;
	}
}

TEST_CASE("[Image] Concurrent WebP decoding is lock-free and race-free") {
	// libwebp initializes its DSP tables lazily on first decode, and Godot
	// builds it without WEBP_USE_THREAD, so that init is unguarded. The module
	// pre-initializes those tables once up front; this exercises many threads
	// decoding at the same time, which would race or produce torn output if the
	// tables were still being written concurrently.
	const Ref<Image> source = _make_gradient(64, 48);
	const PackedByteArray lossy = source->save_webp_to_buffer(true, 0.9f);
	const PackedByteArray lossless = source->save_webp_to_buffer(false);
	REQUIRE(lossy.size() > 0);
	REQUIRE(lossless.size() > 0);

	struct Decoder {
		const PackedByteArray *lossy = nullptr;
		const PackedByteArray *lossless = nullptr;
		SafeNumeric<uint32_t> failures;

		static void run(void *p_self) {
			Decoder *self = static_cast<Decoder *>(p_self);
			for (int i = 0; i < 200; i++) {
				Ref<Image> image = memnew(Image());
				const bool scaled = (i % 2) == 0;
				const PackedByteArray &buffer = (i % 3) == 0 ? *self->lossless : *self->lossy;
				const Error err = scaled
						? image->load_webp_from_buffer_scaled(buffer, 32, 32)
						: image->load_webp_from_buffer(buffer);
				const int expected_width = scaled ? 32 : 64;
				if (err != OK || image->get_width() != expected_width || image->is_empty()) {
					self->failures.increment();
				}
			}
		}
	};

	Decoder decoder;
	decoder.lossy = &lossy;
	decoder.lossless = &lossless;

	TightLocalVector<Thread> threads;
	threads.resize(4);
	for (uint32_t i = 0; i < threads.size(); i++) {
		threads[i].start(Decoder::run, &decoder);
	}
	for (uint32_t i = 0; i < threads.size(); i++) {
		threads[i].wait_to_finish();
	}
	CHECK_MESSAGE(decoder.failures.get() == 0, "Every concurrent WebP decode should succeed.");
}
#endif // MODULE_WEBP_ENABLED

#ifdef MODULE_JPG_ENABLED
TEST_CASE("[Image] Load JPEG from buffer scaled") {
	const Ref<Image> source = _make_gradient(512, 384);
	const PackedByteArray jpg = source->save_jpg_to_buffer(0.9f);
	REQUIRE(jpg.size() > 0);

	SUBCASE("DCT scaling covers the request without going below it") {
		Ref<Image> image = memnew(Image());
		REQUIRE(image->load_jpg_from_buffer_scaled(jpg, 100, 100) == OK);
		// Scaling factors are multiples of 1/8, so the result is the smallest
		// of those that still covers 100x75: 1/4 -> 128x96.
		CHECK(image->get_width() == 128);
		CHECK(image->get_height() == 96);
		CHECK_MESSAGE(image->get_width() < source->get_width(), "The decode should be smaller than the source.");
	}

	SUBCASE("An exact eighth is hit exactly") {
		Ref<Image> image = memnew(Image());
		REQUIRE(image->load_jpg_from_buffer_scaled(jpg, 256, 192) == OK);
		CHECK(image->get_width() == 256);
		CHECK(image->get_height() == 192);
	}

	SUBCASE("Never upscales and never crops") {
		Ref<Image> image = memnew(Image());
		REQUIRE(image->load_jpg_from_buffer_scaled(jpg, 4096, 4096) == OK);
		CHECK(image->get_width() == 512);
		CHECK(image->get_height() == 384);
	}

	SUBCASE("Scaled pixels still carry the source gradient") {
		Ref<Image> image = memnew(Image());
		REQUIRE(image->load_jpg_from_buffer_scaled(jpg, 64, 64) == OK);
		REQUIRE(image->get_width() >= 64);
		image->convert(Image::FORMAT_RGB8);
		const Color left = image->get_pixel(1, image->get_height() / 2);
		const Color right = image->get_pixel(image->get_width() - 2, image->get_height() / 2);
		const Color top = image->get_pixel(image->get_width() / 2, 1);
		const Color bottom = image->get_pixel(image->get_width() / 2, image->get_height() - 2);
		CHECK_MESSAGE(left.r < right.r, "Red should still increase left to right.");
		CHECK_MESSAGE(top.g < bottom.g, "Green should still increase top to bottom.");
	}

	SUBCASE("Rejects a corrupt buffer") {
		PackedByteArray corrupt = jpg;
		for (int i = 2; i < corrupt.size(); i++) {
			corrupt.set(i, 0x5a);
		}
		Ref<Image> image = memnew(Image());
		ERR_PRINT_OFF;
		CHECK(image->load_jpg_from_buffer_scaled(corrupt, 32, 32) != OK);
		ERR_PRINT_ON;
	}
}
#endif // MODULE_JPG_ENABLED

#ifdef MODULE_BMP_ENABLED
// Builds a 24-bit BMP. A negative height marks the rows as stored top-down.
static PackedByteArray _make_bmp(int p_width, int p_height, bool p_top_down) {
	const uint32_t row_bytes = ((uint32_t)p_width * 3 + 3) & ~3u;
	const uint32_t pixel_offset = 54;
	const uint32_t file_size = pixel_offset + row_bytes * (uint32_t)p_height;
	PackedByteArray bmp;
	bmp.resize(file_size);
	uint8_t *w = bmp.ptrw();
	memset(w, 0, file_size);
	w[0] = 'B';
	w[1] = 'M';
	encode_uint32(file_size, w + 2);
	encode_uint32(pixel_offset, w + 10);
	encode_uint32(40, w + 14); // Info header size.
	encode_uint32((uint32_t)p_width, w + 18);
	encode_uint32((uint32_t)(p_top_down ? -p_height : p_height), w + 22);
	encode_uint16(1, w + 26); // Planes.
	encode_uint16(24, w + 28); // Bit count.
	// Mark the first stored row red and the rest blue, so row order is visible.
	for (int row = 0; row < p_height; row++) {
		uint8_t *line = w + pixel_offset + row_bytes * (uint32_t)row;
		for (int x = 0; x < p_width; x++) {
			// BMP stores BGR.
			line[x * 3 + 0] = row == 0 ? 0 : 255;
			line[x * 3 + 1] = 0;
			line[x * 3 + 2] = row == 0 ? 255 : 0;
		}
	}
	return bmp;
}

TEST_CASE("[Image] BMP row order and malformed header rejection") {
	SUBCASE("Bottom-up rows are flipped into place") {
		Ref<Image> image = memnew(Image());
		REQUIRE(image->load_bmp_from_buffer(_make_bmp(4, 2, false)) == OK);
		CHECK(image->get_width() == 4);
		CHECK(image->get_height() == 2);
		// The first stored row is red and, being bottom-up, ends up last.
		CHECK(image->get_pixel(0, 1).r == doctest::Approx(1.0f));
		CHECK(image->get_pixel(0, 0).b == doctest::Approx(1.0f));
	}

	SUBCASE("Top-down rows (negative height) keep their order") {
		Ref<Image> image = memnew(Image());
		REQUIRE(image->load_bmp_from_buffer(_make_bmp(4, 2, true)) == OK);
		CHECK(image->get_width() == 4);
		CHECK(image->get_height() == 2);
		// The first stored row is red and stays first.
		CHECK(image->get_pixel(0, 0).r == doctest::Approx(1.0f));
		CHECK(image->get_pixel(0, 1).b == doctest::Approx(1.0f));
	}

	SUBCASE("A file size larger than the real file is rejected") {
		PackedByteArray bmp = _make_bmp(4, 2, false);
		// Claiming a gigabyte of pixels used to drive the allocation directly.
		encode_uint32(1u << 30, bmp.ptrw() + 2);
		Ref<Image> image = memnew(Image());
		ERR_PRINT_OFF;
		CHECK(image->load_bmp_from_buffer(bmp) != OK);
		ERR_PRINT_ON;
		CHECK(image->is_empty());
	}

	SUBCASE("A pixel offset outside the file is rejected") {
		PackedByteArray bmp = _make_bmp(4, 2, false);
		encode_uint32(1u << 24, bmp.ptrw() + 10);
		Ref<Image> image = memnew(Image());
		ERR_PRINT_OFF;
		CHECK(image->load_bmp_from_buffer(bmp) != OK);
		ERR_PRINT_ON;
	}

	SUBCASE("A pixel offset inside the headers is rejected") {
		PackedByteArray bmp = _make_bmp(4, 2, false);
		encode_uint32(20, bmp.ptrw() + 10);
		Ref<Image> image = memnew(Image());
		ERR_PRINT_OFF;
		CHECK(image->load_bmp_from_buffer(bmp) != OK);
		ERR_PRINT_ON;
	}

	SUBCASE("Oversized dimensions are rejected before allocating") {
		PackedByteArray bmp = _make_bmp(4, 2, false);
		encode_uint32(0x7fffffff, bmp.ptrw() + 18);
		Ref<Image> image = memnew(Image());
		ERR_PRINT_OFF;
		CHECK(image->load_bmp_from_buffer(bmp) != OK);
		ERR_PRINT_ON;
	}

	SUBCASE("INT32_MIN height has no positive counterpart and is rejected") {
		PackedByteArray bmp = _make_bmp(4, 2, false);
		encode_uint32(0x80000000, bmp.ptrw() + 22);
		Ref<Image> image = memnew(Image());
		ERR_PRINT_OFF;
		CHECK(image->load_bmp_from_buffer(bmp) != OK);
		ERR_PRINT_ON;
	}

	SUBCASE("A zero dimension is rejected") {
		PackedByteArray bmp = _make_bmp(4, 2, false);
		encode_uint32(0, bmp.ptrw() + 22);
		Ref<Image> image = memnew(Image());
		ERR_PRINT_OFF;
		CHECK(image->load_bmp_from_buffer(bmp) != OK);
		ERR_PRINT_ON;
	}

	SUBCASE("An unsupported bit count is rejected") {
		PackedByteArray bmp = _make_bmp(4, 2, false);
		encode_uint16(7, bmp.ptrw() + 28);
		Ref<Image> image = memnew(Image());
		ERR_PRINT_OFF;
		CHECK(image->load_bmp_from_buffer(bmp) != OK);
		ERR_PRINT_ON;
	}

	SUBCASE("A pixel array too short for the stated dimensions is rejected") {
		PackedByteArray bmp = _make_bmp(64, 64, false);
		// Keep the header consistent with the file, but truncate the pixels.
		bmp.resize(54 + 64 * 3 * 4);
		encode_uint32(bmp.size(), bmp.ptrw() + 2);
		Ref<Image> image = memnew(Image());
		ERR_PRINT_OFF;
		CHECK(image->load_bmp_from_buffer(bmp) != OK);
		ERR_PRINT_ON;
	}
}
#endif // MODULE_BMP_ENABLED

#ifdef MODULE_TGA_ENABLED
TEST_CASE("[Image] TGA malformed and truncated data rejection") {
	// 4x4 uncompressed 32-bit TGA, top-left origin.
	PackedByteArray tga;
	tga.resize(18 + 4 * 4 * 4);
	uint8_t *w = tga.ptrw();
	memset(w, 0, tga.size());
	w[2] = 2; // Uncompressed true-color.
	encode_uint16(4, w + 12); // Width.
	encode_uint16(4, w + 14); // Height.
	w[16] = 32; // Pixel depth.
	w[17] = 0x28; // Top-left origin, 8 alpha bits.
	for (int i = 18; i < tga.size(); i += 4) {
		w[i + 0] = 32; // B
		w[i + 1] = 64; // G
		w[i + 2] = 200; // R
		w[i + 3] = 255; // A
	}

	SUBCASE("A well-formed file still loads") {
		Ref<Image> image = memnew(Image());
		REQUIRE(image->load_tga_from_buffer(tga) == OK);
		CHECK(image->get_width() == 4);
		CHECK(image->get_height() == 4);
		CHECK(image->get_pixel(0, 0).r == doctest::Approx(200.0f / 255.0f));
	}

	SUBCASE("Truncated pixel data is rejected") {
		PackedByteArray truncated = tga;
		truncated.resize(18 + 4 * 4 * 4 / 2);
		Ref<Image> image = memnew(Image());
		ERR_PRINT_OFF;
		CHECK(image->load_tga_from_buffer(truncated) != OK);
		ERR_PRINT_ON;
	}

	SUBCASE("A truncated RLE stream is rejected") {
		PackedByteArray rle;
		rle.resize(18 + 1);
		uint8_t *rle_w = rle.ptrw();
		memset(rle_w, 0, rle.size());
		rle_w[2] = 10; // RLE true-color.
		encode_uint16(64, rle_w + 12);
		encode_uint16(64, rle_w + 14);
		rle_w[16] = 32;
		rle_w[17] = 0x28;
		// A single packet header byte, with none of the pixel data it promises.
		rle_w[18] = 0x80;
		Ref<Image> image = memnew(Image());
		ERR_PRINT_OFF;
		CHECK(image->load_tga_from_buffer(rle) != OK);
		ERR_PRINT_ON;
	}

	SUBCASE("A zero dimension is rejected") {
		PackedByteArray zero = tga;
		encode_uint16(0, zero.ptrw() + 14);
		Ref<Image> image = memnew(Image());
		ERR_PRINT_OFF;
		CHECK(image->load_tga_from_buffer(zero) != OK);
		ERR_PRINT_ON;
	}

	SUBCASE("An unsupported pixel depth is rejected") {
		PackedByteArray depth = tga;
		depth.ptrw()[16] = 7;
		Ref<Image> image = memnew(Image());
		ERR_PRINT_OFF;
		CHECK(image->load_tga_from_buffer(depth) != OK);
		ERR_PRINT_ON;
	}
}
#endif // MODULE_TGA_ENABLED

TEST_CASE("[Image] PNG malformed header rejection") {
	const Ref<Image> source = memnew(Image(8, 8, false, Image::FORMAT_RGBA8));
	const PackedByteArray png = source->save_png_to_buffer();
	REQUIRE(png.size() > 0);

	SUBCASE("A well-formed file still loads") {
		Ref<Image> image = memnew(Image());
		REQUIRE(image->load_png_from_buffer(png) == OK);
		CHECK(image->get_width() == 8);
		CHECK(image->get_height() == 8);
	}

	SUBCASE("A truncated file is rejected") {
		PackedByteArray truncated = png;
		truncated.resize(png.size() / 2);
		Ref<Image> image = memnew(Image());
		ERR_PRINT_OFF;
		CHECK(image->load_png_from_buffer(truncated) != OK);
		ERR_PRINT_ON;
	}
}

} // namespace TestImage
