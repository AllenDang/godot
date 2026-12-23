/**************************************************************************/
/*  combine_lut.cpp                                                       */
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

#include "combine_lut.h"

#include "servers/rendering/renderer_rd/effects/aces2_display.h"
#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/texture_storage.h"
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"
#include "servers/rendering/storage/environment_storage.h"

using namespace RendererRD;
namespace {
class LutData : public RenderBufferCustomDataRD {
public:
	RID lut, aces_calibration;
	float calibrated_peak = 0;
	ACES2Display::LimitingPrimaries calibrated_primaries = ACES2Display::LimitingPrimaries::REC709;
	Array looks, weights;
	float peak_nits = 0, paper_white = 0, headroom = 0;
	float black_floor_nits = 0, custom_peak_nits = 0;
	RD::ColorSpace color_space = RD::COLOR_SPACE_MAX;
	bool hdr = false;
	bool all_graded = false;
	bool working_acescg = false;
	int mode = -1;
	uint32_t lut_size = 0, agx_look = 0;
	Vector4 parameters;
	void configure(RenderSceneBuffersRD *) override { free_data(); }
	void free_data() override {
		if (lut.is_valid()) {
			RD::get_singleton()->free_rid(lut);
		}
		lut = RID();
		if (aces_calibration.is_valid()) {
			RD::get_singleton()->free_rid(aces_calibration);
		}
		aces_calibration = RID();
	}
	~LutData() { free_data(); }
};

// CIE daylight locus for daylight temperatures, Planckian locus below D-series range.
// Normalize to the D65 anchor so neutral has an exactly identity adaptation.
Vector2 white_xy(float t) {
	float m = 1000.0f / t;
	float x, y;
	if (t < 4000) {
		x = -.2661239f * m * m * m - .2343580f * m * m + .8776956f * m + .179910f;
		y = t < 2222 ? -1.1063814f * x * x * x - 1.34811020f * x * x + 2.18555832f * x - .20219683f : -.9549476f * x * x * x - 1.37418593f * x * x + 2.09137015f * x - .16748867f;
	} else {
		x = t <= 7000 ? -4.6070f * m * m * m + 2.9678f * m * m + .09911f * m + .244063f : -2.0064f * m * m * m + 1.9018f * m * m + .24748f * m + .237040f;
		y = -3 * x * x + 2.87f * x - .275f;
	}
	return Vector2(x, y);
}

Vector2 white_uv(float t) {
	Vector2 xy = white_xy(t);
	return Vector2(4 * xy.x, 6 * xy.y) / (-2 * xy.x + 12 * xy.y + 3);
}

Vector3 bradford(float t, float tint) {
	if (t == 6500 && tint == 0) {
		return Vector3(1, 1, 1);
	}
	Vector2 tangent = (white_uv(t + 1) - white_uv(t - 1)).normalized();
	Vector2 uv = white_uv(t) - white_uv(6500) + Vector2(.1978300, .3122133);
	uv += Vector2(-tangent.y, tangent.x) * (tint * .025f);
	float x = 3 * uv.x / (2 * uv.x - 8 * uv.y + 4);
	float y = 2 * uv.y / (2 * uv.x - 8 * uv.y + 4);
	Vector3 xyz(x / y, 1, (1 - x - y) / y);
	Vector3 white(Vector3(.8951, .2664, -.1614).dot(xyz),
			Vector3(-.7502, 1.7135, .0367).dot(xyz), Vector3(.0389, -.0685, 1.0296).dot(xyz));
	return white / Vector3(.9414285, 1.0404175, 1.0895327);
}
struct LookUniform {
	float curve[4];
	float rgb[6][4];
	float bcs[4];
	float scale[3];
	float peak;
	float cdl_slope[4], cdl_offset[4], cdl_power[4];
	float hue_zones[6][4];
	float mastering[4];
};
static_assert(sizeof(LookUniform) == 304);
} //namespace

CombineLUT::CombineLUT() {
	shader.initialize({ "", "#define HDR_LUT", "#define PACKED_BUFFER" });
	version = shader.version_create();
}
CombineLUT::~CombineLUT() {
	for (RID pipeline : pipelines) {
		if (pipeline.is_valid()) {
			RD::get_singleton()->free_rid(pipeline);
		}
	}
	shader.version_free(version);
}

RID CombineLUT::get(const Ref<RenderSceneBuffersRD> &rb, uint32_t &r_size, bool &r_all_graded) {
	r_size = 0;
	r_all_graded = false;
	if (!rb->has_custom_data(SNAME("combined_lut"))) {
		return RID();
	}
	const auto *data = static_cast<LutData *>(rb->get_custom_data(SNAME("combined_lut")).ptr());
	r_size = data->lut_size;
	r_all_graded = data->all_graded;
	return data->lut;
}

void CombineLUT::prepare(const Ref<RenderSceneBuffersRD> &rb, RID env, const Vector3 &camera, bool hdr, float output_max_value) {
	const auto display = TextureStorage::get_singleton()->render_target_get_output(rb->get_render_target());
	if (display.format != RD::DATA_FORMAT_MAX) {
		hdr = display.extended();
		output_max_value = display.peak / MAX(display.paper_white, 1.f);
	}
	auto *storage = RendererEnvironmentStorage::get_singleton();
	const Dictionary &state = storage->environment_get_postfx_state(env);
	const bool working_acescg = bool(state.get("working_acescg", false));
	const float custom_peak_nits = float(state.get("display_peak_nits", 0.0f));
	const float black_floor_nits = CLAMP(float(state.get("black_floor_nits", 0.0f)), 0.0f, 1.0f);
	if (hdr && custom_peak_nits >= 100.0f) {
		output_max_value = CLAMP(custom_peak_nits, 100.0f, 4000.0f) / MAX(display.paper_white, 1.f);
	}
	const float peak_nits = (hdr && custom_peak_nits >= 100.0f) ? CLAMP(custom_peak_nits, 100.0f, 4000.0f)
																: (display.format == RD::DATA_FORMAT_MAX ? output_max_value * display.paper_white : display.peak);
	const float black_floor_rel = black_floor_nits / MAX(display.paper_white, 100.0f);
	int mode = env.is_valid() ? int(storage->environment_get_tone_mapper(env)) : 0;
	const bool aaa_lut = rb->get_postfx().profile == ViewportPostFX::AAA;
	const uint32_t lut_size = aaa_lut ? 64 : 32;
	const Variant look_token = state.get("tonemap_look", 0);
	uint32_t agx_look;
	if (look_token.get_type() == Variant::STRING) {
		const String name = look_token;
		agx_look = name == "punchy" ? 1 : (name == "golden" ? 2 : 0);
	} else {
		agx_look = uint32_t(look_token);
	}
	Dictionary base = state.get("grading", Dictionary());
	Array volumes = state.get("volumes", Array());
	Ref<LutData> data;
	if (rb->has_custom_data(SNAME("combined_lut"))) {
		data = static_cast<LutData *>(rb->get_custom_data(SNAME("combined_lut")).ptr());
	} else {
		data.instantiate();
		rb->set_custom_data(SNAME("combined_lut"), data);
	}
	Array looks, weights;
	float sum = 0;
	for (int i = 0; i < volumes.size(); i++) {
		Dictionary item = volumes[i];
		float r = item["radius"];
		float d = camera.distance_to(item["center"]);
		if (r <= 0 || d >= r) {
			continue;
		}
		float w = 1 - Math::smoothstep(0.0f, r, d);
		looks.push_back(base.merged(item["look"], true));
		weights.push_back(w);
		sum += w;
	}
	for (int i = 0; i < weights.size(); ++i) {
		weights[i] = float(weights[i]) / MAX(1.0f, sum);
	}
	if (sum < 1) {
		looks.push_back(base);
		weights.push_back(1 - sum);
	}
	auto curve = env.is_valid() ? storage->environment_get_tonemap_parameters(env,
										  rb->get_base_data_format() == RD::DATA_FORMAT_A2B10G10R10_UNORM_PACK32, output_max_value)
								: RendererEnvironmentStorage::TonemapParameters{};
	Vector4 params(curve.tonemapper_params[0], curve.tonemapper_params[1], curve.tonemapper_params[2], curve.tonemapper_params[3]);
	if (data->lut.is_valid() && data->mode == mode && data->lut_size == lut_size && data->agx_look == agx_look && data->looks == looks && data->weights == weights &&
			data->color_space == display.color_space && data->paper_white == display.paper_white && data->headroom == display.headroom &&
			data->peak_nits == peak_nits && data->hdr == hdr && data->working_acescg == working_acescg &&
			data->black_floor_nits == black_floor_nits && data->custom_peak_nits == custom_peak_nits && data->parameters == params) {
		return;
	}

	RD *rd = RD::get_singleton();
	RD::TextureFormat tf;
	const bool linear_lut = aaa_lut || hdr;
	tf.format = linear_lut ? RD::DATA_FORMAT_R16G16B16A16_SFLOAT : RD::DATA_FORMAT_A2B10G10R10_UNORM_PACK32;
	tf.texture_type = RD::TEXTURE_TYPE_3D;
	tf.width = tf.height = tf.depth = lut_size;
	tf.usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_STORAGE_BIT;
	int variant = linear_lut ? 1 : 0;
	if (!linear_lut && !rd->texture_is_format_supported_for_usage(tf.format, tf.usage_bits)) {
		tf.usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_CAN_COPY_TO_BIT;
		variant = 2;
	}
	ERR_FAIL_COND(!rd->texture_is_format_supported_for_usage(tf.format, tf.usage_bits) ||
			!rd->sampler_is_format_supported_for_filter(tf.format, RD::SAMPLER_FILTER_LINEAR));
	RID kernel = shader.version_get_shader(version, variant);
	ERR_FAIL_COND(kernel.is_null());
	if (pipelines[variant].is_null()) {
		pipelines[variant] = rd->compute_pipeline_create(kernel);
	}
	ERR_FAIL_COND(pipelines[variant].is_null());
	RID output = rd->texture_create(tf, RD::TextureView());
	ERR_FAIL_COND(output.is_null());
	rd->set_resource_name(output, "Combined display LUT");
	RID packed;
	if (variant == 2) {
		packed = rd->storage_buffer_create(256 * 32 * 32);
	}
	RID accum = rd->storage_buffer_create(looks.size() > 1 ? 16 * lut_size * lut_size * lut_size : 64);
	auto primaries = ACES2Display::LimitingPrimaries::REC709;
	if (display.color_space == RD::COLOR_SPACE_DISPLAY_P3_LINEAR || display.color_space == RD::COLOR_SPACE_DISPLAY_P3_SRGB) {
		primaries = ACES2Display::LimitingPrimaries::P3;
	} else if (display.color_space == RD::COLOR_SPACE_REC2020_PQ) {
		primaries = ACES2Display::LimitingPrimaries::REC2020;
	}
	if (mode == RSE::ENV_TONE_MAPPER_ACES2 && (data->aces_calibration.is_null() || data->calibrated_peak != peak_nits || data->calibrated_primaries != primaries)) {
		ACES2Display calibration = {};
		calibration.configure(peak_nits, primaries);
		if (data->aces_calibration.is_valid()) {
			rd->free_rid(data->aces_calibration);
		}
		data->aces_calibration = rd->storage_buffer_create(sizeof(calibration), Span(reinterpret_cast<const uint8_t *>(&calibration), sizeof(calibration)));
		data->calibrated_peak = peak_nits;
		data->calibrated_primaries = primaries;
	}
	auto *textures = TextureStorage::get_singleton();
	RID sampler = MaterialStorage::get_singleton()->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
	rd->draw_command_begin_label("CombineLUT");
	bool all_graded = false;
	for (int i = 0; i < looks.size(); i++) {
		Dictionary look = looks[i];
		LookUniform u = {};
		memcpy(u.curve, curve.tonemapper_params, sizeof(u.curve));
		const char *names[] = { "lift", "gamma", "gain", "shadows", "midtones", "highlights" };
		bool neutral_scene = true;
		for (int j = 0; j < 6; j++) {
			const Vector3 neutral = j == 0 ? Vector3() : Vector3(1, 1, 1);
			Vector3 v = look.get(names[j], neutral);
			neutral_scene &= v == neutral;
			for (int k = 0; k < 3; k++) {
				u.rgb[j][k] = v[k];
			}
		}
		const Vector3 slope = look.get("cdl_slope", Vector3(1, 1, 1));
		const Vector3 offset = look.get("cdl_offset", Vector3());
		const Vector3 power = look.get("cdl_power", Vector3(1, 1, 1));
		const bool neutral_cdl = slope == Vector3(1, 1, 1) && offset == Vector3() && power == Vector3(1, 1, 1);
		neutral_scene &= neutral_cdl;
		Vector3 scale = bradford(look.get("temperature", 6500), look.get("tint", 0));
		for (int j = 0; j < 3; j++) {
			u.scale[j] = scale[j];
			u.cdl_slope[j] = slope[j];
			u.cdl_offset[j] = offset[j];
			u.cdl_power[j] = power[j];
		}
		u.peak = output_max_value;
		u.bcs[0] = look.get("brightness", 1);
		u.bcs[1] = look.get("contrast", 1);
		u.bcs[2] = look.get("saturation", 1);
		RID asset = look.get("lut", RID());
		u.bcs[3] = asset.is_valid() ? float(look.get("lut_strength", 1)) : 0;
		uint32_t film_stock = 0;
		const Variant stock_token = look.get("film_stock", 0);
		if (stock_token.get_type() == Variant::STRING) {
			const String sname = stock_token;
			film_stock = sname == "kodak_2383" ? 1u : (sname == "fuji_3513" ? 2u : 0u);
		} else {
			film_stock = CLAMP(int(stock_token), 0, 2);
		}
		bool hue_curves_active = false;
		Array hue_zones = look.get("hue_curves", Array());
		for (int z = 0; z < 6; ++z) {
			Vector3 hz(0.0f, 1.0f, 1.0f);
			if (z < hue_zones.size() && hue_zones[z].get_type() == Variant::VECTOR3) {
				hz = hue_zones[z];
			}
			u.hue_zones[z][0] = Math::deg_to_rad(hz.x);
			u.hue_zones[z][1] = hz.y;
			u.hue_zones[z][2] = hz.z;
			u.hue_zones[z][3] = 0.0f;
			if (Math::abs(hz.x) > 1e-4f || Math::abs(hz.y - 1.0f) > 1e-4f || Math::abs(hz.z - 1.0f) > 1e-4f) {
				hue_curves_active = true;
			}
		}
		u.mastering[0] = float(film_stock);
		u.mastering[1] = working_acescg ? 1.0f : 0.0f;
		u.mastering[2] = black_floor_rel;
		u.mastering[3] = hue_curves_active ? 1.0f : 0.0f;
		RID external = asset.is_valid() ? textures->texture_get_rd_texture(asset) : textures->texture_rd_get_default(TextureStorage::DEFAULT_RD_TEXTURE_3D_WHITE);
		RID uniform = rd->uniform_buffer_create(sizeof(u), Span(reinterpret_cast<const uint8_t *>(&u), sizeof(u)));
		RD::Uniform block(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 0, uniform);
		RD::Uniform cube(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 1, { sampler, external });
		RD::Uniform scratch(RD::UNIFORM_TYPE_STORAGE_BUFFER, 2, accum);
		RD::Uniform target(variant == 2 ? RD::UNIFORM_TYPE_STORAGE_BUFFER : RD::UNIFORM_TYPE_IMAGE, 3, variant == 2 ? packed : output);
		RD::Uniform calibration_binding(RD::UNIFORM_TYPE_STORAGE_BUFFER, 4, data->aces_calibration.is_valid() ? data->aces_calibration : accum);
		RID set = UniformSetCacheRD::get_singleton()->get_cache(kernel, 0, block, cube, scratch, target, calibration_binding);
		auto list = rd->compute_list_begin();
		rd->compute_list_bind_compute_pipeline(list, pipelines[variant]);
		rd->compute_list_bind_uniform_set(list, set, 0);
		const bool scene_grading = !neutral_cdl || mode >= 5 || film_stock != 0u || hue_curves_active || working_acescg || bool(look.get("scene_grading", false));
		const bool identity = mode == RSE::ENV_TONE_MAPPER_LINEAR && !working_acescg && film_stock == 0u && !hue_curves_active && black_floor_rel <= 0.0f &&
				(!scene_grading || (neutral_scene && scale == Vector3(1, 1, 1))) &&
				u.bcs[0] == 1.f && u.bcs[1] == 1.f && u.bcs[2] == 1.f && u.bcs[3] == 0.f;
		struct Command {
			uint32_t mode, first, last, scene;
			float weight;
			uint32_t color_space;
			float aces_reference_scale;
			uint32_t identity;
			uint32_t lut_size, agx_look;
		} cmd = {
			uint32_t(mode), uint32_t(i == 0), uint32_t(i + 1 == looks.size()),
			uint32_t(scene_grading), float(weights[i]), uint32_t(display.color_space), 100.f / display.paper_white, uint32_t(identity),
			lut_size, agx_look
		};
		// combine_lut.glsl takes the same max of binary alpha across looks at every cell.
		all_graded |= !identity && cmd.weight > 0.0f;
		static_assert(sizeof(Command) <= 128);
		rd->compute_list_set_push_constant(list, &cmd, sizeof(cmd));
		rd->compute_list_dispatch(list, lut_size / 4, lut_size / 4, lut_size / 4);
		rd->compute_list_end();
		rd->free_rid(uniform);
	}
	if (variant == 2) {
		rd->buffer_copy_to_texture(packed, output, 256);
		rd->free_rid(packed);
	}
	rd->free_rid(accum);
	rd->draw_command_end_label();
	// Render-buffer diagnostics are scoped to the view and change only on dispatch.
	int64_t count = rb->get_meta(SNAME("_ange_lut_dispatches"), int64_t(0));
	rb->set_meta(SNAME("_ange_lut_dispatches"), count + looks.size());
	if (data->lut.is_valid()) {
		rd->free_rid(data->lut);
	}
	data->lut = output;
	rb->set_meta(SNAME("_ange_combined_lut"), output);
	data->looks = looks;
	data->weights = weights;
	data->parameters = params;
	data->color_space = display.color_space;
	data->paper_white = display.paper_white;
	data->headroom = display.headroom;
	data->peak_nits = peak_nits;
	data->black_floor_nits = black_floor_nits;
	data->custom_peak_nits = custom_peak_nits;
	data->hdr = hdr;
	data->working_acescg = working_acescg;
	data->mode = mode;
	data->lut_size = lut_size;
	data->all_graded = all_graded;
	data->agx_look = agx_look;
}
