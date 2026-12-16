#include "screen_volumetric_cloud.h"

#include "half_res_air_impl.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/lightning_ribbon.glsl.gen.h"
#include "servers/rendering/renderer_rd/environment/aerial_perspective.h"
#include "servers/rendering/renderer_rd/environment/hemioct_cloud_cache.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/screen_volumetric_cloud.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/screen_volumetric_cloud_reproject.glsl.gen.h"
#include "servers/rendering/storage/environment_storage.h"

struct ScreenVolumetricCloud::Programs : HalfRes::HalfResAir<ScreenVolumetricCloudShaderRD, ScreenVolumetricCloudReprojectShaderRD, true, 2, 16> {
	LightningRibbonShaderRD ribbon;
	RID ribbon_version;
	HashMap<RD::FramebufferFormatID, RID> additive;

	enum MarchFlags {
		STORM = 1,
		VIRGA = 2,
		PROC_DEEP = 4,
		NO_TERRAIN = 8,
	};

	static Vector<String> march_defines() {
		Vector<String> modes;
		for (int i = 0; i < 16; ++i) {
			String mode;
			if (i & STORM) mode += "#define CLOUD_HAS_STORM\n";
			if (i & VIRGA) mode += "#define CLOUD_HAS_VIRGA\n";
			if (i & PROC_DEEP) mode += "#define CLOUD_PROC_DEEP\n";
			if (i & NO_TERRAIN) mode += "#define CLOUD_NO_TERRAIN\n";
			modes.push_back(mode);
		}
		return modes;
	}

	Programs() : HalfResAir(march_defines()) {}

	~Programs() {
		if (ribbon_version.is_valid()) ribbon.version_free(ribbon_version);
	}

	void draw_bolt_into(RD::DrawListID draw, const RenderDataRD *data, RID depth, RID target, float gain, uint64_t frame, RID probe) {
		if (ribbon_version.is_null()) {
			ribbon.initialize(Vector<String>({ "" }));
			ribbon_version = ribbon.version_create();
		}
		RD *rd = RD::get_singleton();
		const RID shader = ribbon.version_get_shader(ribbon_version, 0);
		const auto format = rd->framebuffer_get_format(target);
		RID &pipeline = additive[format];
		if (pipeline.is_null()) {
			RD::PipelineMultisampleState msaa;
			msaa.sample_count = rd->framebuffer_format_get_texture_samples(format, 0);
			RD::PipelineColorBlendState blend;
			RD::PipelineColorBlendState::Attachment a;
			a.enable_blend = true;
			a.src_color_blend_factor = a.dst_color_blend_factor = RD::BLEND_FACTOR_ONE;
			a.write_a = false;
			blend.attachments.push_back(a);
			RD::PipelineRasterizationState raster;
			raster.cull_mode = RD::POLYGON_CULL_DISABLED;
			pipeline = rd->render_pipeline_create(shader, format, RD::INVALID_ID, RD::RENDER_PRIMITIVE_TRIANGLES,
					raster, msaa, RD::PipelineDepthStencilState(), blend);
		}
		const auto &rb = data->render_buffers;
		const RID color = rb->get_texture(SNAME("screen_cloud"), (frame & 1) ? SNAME("odd") : SNAME("even"));
		const RID distances = rb->get_texture(SNAME("screen_cloud"), (frame & 1) ? SNAME("depth_odd") : SNAME("depth_even"));
		using HalfRes::sampled;
		const RID set = UniformSetCacheRD::get_singleton()->get_cache(shader, 0,
				sampled(0, nearest, probe), sampled(1, nearest, depth), sampled(2, nearest, color), sampled(3, nearest, distances));
		struct {
			float view_projection[16], eye_gain[4];
		} push;
		const Transform3D camera = data->scene_data->cam_transform;
		RendererRD::MaterialStorage::store_camera(data->scene_data->get_cam_projection() * Projection(camera.affine_inverse()), push.view_projection);
		for (int i = 0; i < 3; ++i) push.eye_gain[i] = camera.origin[i];
		push.eye_gain[3] = gain;
		rd->draw_list_bind_render_pipeline(draw, pipeline);
		rd->draw_list_bind_uniform_set(draw, set, 0);
		rd->draw_list_set_push_constant(draw, &push, sizeof(push));
		rd->draw_list_draw(draw, false, 1, 128 * 6);
	}
};

ScreenVolumetricCloud::~ScreenVolumetricCloud() {
	if (programs) memdelete(programs);
}

HalfResAirComposite ScreenVolumetricCloud::compute(const RenderDataRD *data, History &history, RID depth, RID framebuffer, float multiplier, uint64_t frame) {
	if (!programs) programs = memnew(Programs);
	const auto &field = HemioctCloudCache::field(data->environment);
	const auto cfg = RendererEnvironmentStorage::get_singleton()->environment_get_cloud_plate(data->environment);
	const auto weather = RendererEnvironmentStorage::get_singleton()->environment_get_weather(data->environment);
	const bool has_storm = field.flashing || weather.effects.x > 0.0f;
	const bool has_virga = weather.effects.z > 0.0f;
	auto *ap = RendererRD::AerialPerspective::get_singleton();
	const Vector4 spectral = ap->get_extinction_and_start(data->environment);
	const auto &maps = ap->get_height_maps();
	const auto &relief = maps.relief;
	const float max_possible_ridge = MAX(relief.rect[2] > 0.0f ? relief.heights[0] + relief.heights[1] : 0.0f, relief.heights[3]);
	const bool no_terrain = max_possible_ridge <= 1000.0f * field.shell_km.x - 550.0f;
	const bool proc_deep = cfg.texture.is_null() && field.shell_km.y >= 0.75f;
	const int march_variant = (has_storm ? Programs::STORM : 0) | (has_virga ? Programs::VIRGA : 0) |
			(proc_deep ? Programs::PROC_DEEP : 0) | (no_terrain ? Programs::NO_TERRAIN : 0);
	auto bind = [&](RID shader, RID current, RID meta, const RD::Uniform &params, RID nearest) {
		using HalfRes::sampled;
		LocalVector<RD::Uniform> uniforms = {
			RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 0, current),
			sampled(1, field.repeat, field.base), sampled(2, field.repeat, field.erosion),
			sampled(3, field.repeat, field.weather), sampled(4, field.clamp, field.sky),
			sampled(5, field.clamp, field.transmittance), sampled(6, nearest, depth),
			RD::Uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 7, field.params), params,
			sampled(9, field.clamp, ap->get_texture(0)), RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 10, meta),
		};
		if (has_storm) {
			uniforms.push_back(sampled(11, nearest, field.probe));
		}
		if (!no_terrain) {
			uniforms.push_back(sampled(12, field.clamp, maps.terrain.is_valid() ? maps.terrain : field.weather));
			uniforms.push_back(sampled(13, field.clamp, maps.horizon.is_valid() ? maps.horizon : field.weather));
		}
		if (proc_deep && !has_virga) {
			uniforms.push_back(sampled(14, field.nearest_repeat, field.weather_max));
		}
		return UniformSetCacheRD::get_singleton()->get_cache_vec(shader, 0, uniforms);
	};
	if (field.reset_history) history.environment = RID();
	return programs->compute(data, history, depth, framebuffer, multiplier, frame, SNAME("screen_cloud"),
			"ScreenVolumetricCloud/begin", "ScreenVolumetricCloud/end", Vector2(field.drift.x, field.drift.y),
			spectral, ap->get_parameters().x, int(cfg.wind.w), no_terrain ? nullptr : &relief, no_terrain ? 0 : sizeof(relief), bind, march_variant);
}

void ScreenVolumetricCloud::draw_bolt_into(RD::DrawListID draw, const RenderDataRD *data, RID depth, RID target, float gain, uint64_t frame) {
	const auto &field = HemioctCloudCache::field(data->environment);
	if (field.flashing && programs) {
		programs->draw_bolt_into(draw, data, depth, target, gain, frame, field.probe);
	}
}
