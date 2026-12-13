#include "lens_flare.h"

#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/texture_storage.h"
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"

using namespace RendererRD;

LensFlare::LensFlare() {
	for (int i = 0; i < PASS_COUNT; ++i) {
		shaders[i]->initialize({ "" });
		versions[i] = shaders[i]->version_create();
		kernels[i] = shaders[i]->version_get_shader(versions[i], 0);
		pipelines[i] = RD::get_singleton()->compute_pipeline_create(kernels[i]);
	}
}

LensFlare::~LensFlare() {
	for (int i = 0; i < PASS_COUNT; ++i) {
		RD::get_singleton()->free_rid(pipelines[i]);
		shaders[i]->version_free(versions[i]);
	}
}

void LensFlare::process(const Ref<RenderSceneBuffersRD> &rb, uint32_t eye, RID source, float yaw, ToneMapper::TonemapSettings &settings) {
	const StringName scope = SNAME("cinema_optics");
	const Size2i size = settings.texture_size;
	auto extent = [&](int shift) { return Size2i(MAX(size.x >> shift, 1), MAX(size.y >> shift, 1)); };
	const Size2i half = extent(1), quarter = extent(2);
	if (eye == 0) {
		// All levels are derived from these two extents. Check inactive chains too.
		for (const StringName &name : { SNAME("halation"), SNAME("streak_0"), SNAME("flare") }) {
			if (rb->has_texture(scope, name) && rb->get_texture_slice_size(scope, name, 0) != (name == SNAME("halation") ? half : quarter)) {
				rb->clear_context(scope);
				break;
			}
		}
	}
	auto texture = [&](const StringName &name, Size2i dims) {
		if (!rb->has_texture(scope, name)) {
			rb->create_texture(scope, name, RD::DATA_FORMAT_R16G16B16A16_SFLOAT,
					RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT, RD::TEXTURE_SAMPLES_1, dims);
		}
		return rb->get_texture_slice(scope, name, eye, 0);
	};
	RD *rd = RD::get_singleton();
	auto *sets = UniformSetCacheRD::get_singleton();
	RID sampler = MaterialStorage::get_singleton()->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
	auto sample = [&](int binding, RID tex) { return RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, binding, { sampler, tex }); };
	auto image = [](int binding, RID tex) { return RD::Uniform(RD::UNIFORM_TYPE_IMAGE, binding, tex); };
	auto dispatch = [&](Pass pass, Size2i dims, const auto &params, const auto &...uniforms) {
		RID set = sets->get_cache(kernels[pass], 0, uniforms...);
		auto list = rd->compute_list_begin();
		rd->compute_list_bind_compute_pipeline(list, pipelines[pass]);
		rd->compute_list_bind_uniform_set(list, set, 0);
		rd->compute_list_set_push_constant(list, &params, sizeof(params));
		rd->compute_list_dispatch_threads(list, dims.x, dims.y, 1);
		rd->compute_list_end();
	};

	const bool metering = settings.histogram_exposure.is_valid();
	const RID meter = metering ? settings.histogram_exposure : TextureStorage::get_singleton()->texture_rd_get_default(TextureStorage::DEFAULT_RD_TEXTURE_2D_ARRAY_WHITE);
	// The histogram stores RGBA32F. Linear filtering of that format is optional.
	const RID nearest = MaterialStorage::get_singleton()->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
	auto exposure = [&](int binding) { return RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, binding, { nearest, meter }); };
	const int layer = metering ? int(eye) : 0;
	const float scale = settings.luminance_multiplier * (metering ? 1.0f : settings.exposure);
	if (settings.halation > 0.0f) {
		enum Mode { EXTRACT,
			BLUR,
			DOWNSAMPLE,
			COMBINE };
		struct Params {
			int32_t mode, eye;
			float scale, threshold;
			int32_t x, y;
			float sigma;
			int32_t working_acescg;
		};
		static_assert(sizeof(Params) == 32);
		auto run = [&](Mode mode, Size2i dims, RID src, RID dst, int x = 0, int y = 0, float sigma = 0, RID scatter = RID()) {
			Params params{ mode, layer, scale, settings.halation_threshold, x, y, sigma, settings.working_acescg ? 1 : 0 };
			dispatch(HALATION, dims, params, sample(0, src), sample(1, scatter.is_valid() ? scatter : src), exposure(2), image(3, dst));
		};
		const Size2i eighth = extent(3);
		RID core = texture(SNAME("core"), half);
		RID output = texture(SNAME("halation"), half);
		RID mid = texture(SNAME("quarter"), quarter);
		RID wide = texture(SNAME("scatter"), eighth);
		RID temp = texture(SNAME("scatter_h"), eighth);
		run(EXTRACT, half, source, core);
		run(BLUR, half, core, output, 1, 0, 2.0f);
		run(BLUR, half, output, core, 0, 1, 2.0f);
		run(DOWNSAMPLE, quarter, core, mid);
		run(DOWNSAMPLE, eighth, mid, wide);
		run(BLUR, eighth, wide, temp, 1, 0, 2.25f);
		run(BLUR, eighth, temp, wide, 0, 1, 2.25f);
		run(COMBINE, half, core, output, 0, 0, 0, wide);
		settings.halation_tex = rb->get_texture(scope, SNAME("halation"));
	}

	if (settings.anamorphic_ratio > 0.0f) {
		struct Params {
			int32_t stride;
			float weight;
		};
		static_assert(sizeof(Params) == 8);
		// Use independent levels so even a viewport smaller than 64px keeps all five convolutions.
		const StringName levels[] = { SNAME("streak_0"), SNAME("streak_1"), SNAME("streak_2"), SNAME("streak_3"), SNAME("streak_4") };
		const StringName scratch[] = { SNAME("quarter"), SNAME("streak_h1"), SNAME("streak_h2"), SNAME("streak_h3"), SNAME("streak_h4") };
		RID down[5], temp[5];
		RID src = rb->get_texture_slice(RB_SCOPE_GLOW, RB_TEX_GLOW_DOWN, eye, 0);
		for (int m = 0; m < 5; ++m) {
			Size2i dims = extent(m + 2);
			down[m] = texture(levels[m], dims);
			temp[m] = texture(scratch[m], dims);
			dispatch(ANAMORPHIC, dims, Params{ 1, 0 }, sample(0, src), sample(1, src), image(2, temp[m]));
			dispatch(ANAMORPHIC, dims, Params{ 4, 0 }, sample(0, temp[m]), sample(1, temp[m]), image(2, down[m]));
			src = down[m];
		}
		for (int m = 3; m >= 0; --m) {
			dispatch(ANAMORPHIC, extent(m + 2), Params{ 0, 1.0f / (5 - m) }, sample(0, down[m]), sample(1, src), image(2, temp[m]));
			src = temp[m];
		}
		settings.anamorphic_tex = rb->get_texture(scope, scratch[0]);
	}

	if (settings.lens_flare_intensity > 0.0f) {
		struct Extract {
			int32_t eye;
			float scale, threshold;
		};
		struct Ghosts {
			float dispersion, radius, aspect, yaw;
			int32_t x, y;
		};
		static_assert(sizeof(Extract) == 12 && sizeof(Ghosts) == 24);
		RID bright = texture(SNAME("bright"), quarter);
		RID flare = texture(SNAME("flare"), quarter);
		dispatch(THRESHOLD, quarter, Extract{ layer, scale, settings.lens_flare_threshold }, sample(0, source), exposure(1), image(2, bright));
		auto run = [&](RID src, RID dst, int x, int y) {
			Ghosts params{ settings.ghost_dispersion, settings.halo_radius, float(size.x) / size.y, yaw, x, y };
			dispatch(GHOSTS, quarter, params, sample(0, src), image(1, dst));
		};
		run(bright, flare, 0, 0);
		run(flare, bright, 1, 0);
		run(bright, flare, 0, 1);
		settings.lens_flare_tex = rb->get_texture(scope, SNAME("flare"));
	}
}
